"""Private operator harness; all scheduling/traffic decisions are native.

Only a dedicated Windows host with reviewed policy and exact approved worker
may run live. Not shipped, not a CI workflow, not an HTTP implementation.
"""
import argparse
import json
import os
from pathlib import Path
import re
import sqlite3
import subprocess
import time

from tools.catalog_census import cohort, file_digest

HEX=re.compile(r"^[0-9a-f]{64}$")
COMMIT=re.compile(r"^[0-9a-f]{40}$")


def require(ok,message):
    if not ok:
        raise ValueError(message)


def pinned(path,digest):
    path=path.resolve(strict=True)
    require(path.is_file() and isinstance(digest,str) and HEX.fullmatch(digest)
            and file_digest(path)==digest,"Input identity mismatch")
    return path


def invoke(worker,request,env,timeout=120):
    result=subprocess.run([str(worker),"--serve"],input=(json.dumps(request)+"\n").encode("utf-8"),
        stdout=subprocess.PIPE,stderr=subprocess.PIPE,env=env,timeout=timeout)
    require(result.returncode==0,"Native census process failed; review ledger")
    lines=result.stdout.splitlines()
    require(len(lines)==2 and lines[0]==b"DoujinStyle catalog 1","Native census protocol mismatch")
    row=json.loads(lines[1])
    require(isinstance(row,dict) and "result" in row and "error" not in row,
            "Native census refused; review private ledger")
    value=row["result"]
    require(isinstance(value,dict),"Invalid native census receipt")
    return value


def receipt(value):
    status=value.get("status")
    require(status in ("observed","failed","paused","no-fresh-job"),"Invalid census disposition")
    campaign=value.get("campaign")
    require(isinstance(campaign,dict) and type(campaign.get("blocked")) is bool,
            "Missing campaign status")
    allowed={"steps","requests_charged","bytes_charged"}
    require(all(type(campaign.get(k)) is int and campaign[k]>=0 for k in allowed),"Invalid campaign counters")
    out={"status":status,"campaign":{k:campaign[k] for k in sorted(allowed|{"blocked"})}}
    if status!="no-fresh-job":
        job=value.get("job")
        transport=value.get("transport")
        require(isinstance(job,dict) and isinstance(transport,dict),"Missing step evidence")
        require(job.get("phase") in ("offers","archives") and job.get("family") in ("site","mediafire","mega"),
                "Invalid native step class")
        for k in ("target","release_id","step_id"):
            require(type(job.get(k)) is int and job[k]>0,"Invalid native step identity")
        counters=("requests","request_body_bytes","response_body_bytes")
        require(all(type(transport.get(k)) is int and transport[k]>=0 for k in counters),"Invalid transport counters")
        require(transport["requests"]<=24 and transport["request_body_bytes"]+transport["response_body_bytes"]<=4*1024*1024,
                "Native transport exceeded reservation")
        require((status=="paused")==campaign["blocked"],"Inconsistent native pause state")
        out["job"]={k:job[k] for k in ("phase","family","target","release_id","step_id")}
        out["transport"]={k:transport[k] for k in counters}
    return out


def execute(a):
    require(os.name=="nt","Dedicated Windows host required")
    require(a.policy_reviewed,"Explicit policy review required")
    require(1<=a.steps<=10,"One to ten steps per operator invocation")
    require(COMMIT.fullmatch(a.commit),"Exact worker commit required")
    require(1<=a.size<=100,"Pilot limited to first 100 frozen releases")
    worker=pinned(a.worker,a.worker_sha256)
    manifest=pinned(a.manifest,a.manifest_sha256)
    ids=cohort(json.loads(manifest.read_text(encoding="utf-8")),a.size)
    db=a.catalog.resolve(strict=True)
    require(db.is_file() and db!=manifest and db!=worker,"Invalid catalog path")
    with sqlite3.connect(db.as_uri()+"?mode=ro",uri=True,timeout=3) as connection:
        require(connection.execute("PRAGMA user_version").fetchone()[0]==2,"Migrated v2 catalog required")
        require(connection.execute("PRAGMA quick_check").fetchone()[0]=="ok","Catalog integrity failure")
    if a.phase=="archives":
        require(a.zlib is not None and a.zlib_sha256 is not None,"Pinned host zlib required")
        zlib=pinned(a.zlib,a.zlib_sha256)
    else:
        zlib=None
    env=dict(os.environ)
    require(not any(env.get(k) for k in ("DOUJIN_LIVE_PROVIDER_SMOKE","DOUJIN_LIVE_CAPTURE_DOWNLOAD")),
            "Do not mix census and live smoke environments")
    env["DOUJIN_CENSUS_APPROVED"]="1"
    identity=subprocess.run([str(worker),"--version"],capture_output=True,check=True,timeout=10,env=env).stdout.decode("ascii").splitlines()
    require(len(identity)==3 and identity[2]=="commit="+a.commit,"Worker commit mismatch")
    require(not a.output.exists(),"Refuse to overwrite private receipts")
    with a.output.open("x",encoding="utf-8") as out:
        def save(row):
            out.write(json.dumps(row,sort_keys=True)+"\n");out.flush();os.fsync(out.fileno())
        save({"kind":"census-session","worker_sha256":a.worker_sha256,"commit":a.commit,
              "manifest_sha256":a.manifest_sha256,"size":a.size,"phase":a.phase,
              "host_zlib_sha256":a.zlib_sha256 if zlib else None})
        for i in range(a.steps):
            pinned(worker,a.worker_sha256)
            if zlib: pinned(zlib,a.zlib_sha256)
            request={"operation":"catalog_census_step","db":str(db),"phase":a.phase,"ids":ids,"policy_reviewed":True}
            if zlib: request["host_zlib"]=str(zlib)
            try:
                result=receipt(invoke(worker,request,env))
            except (ValueError,OSError,KeyError,TypeError,subprocess.SubprocessError):
                save({"status":"interrupted-or-refused","review_ledger":True})
                return 2
            save(result)
            if result["status"]=="no-fresh-job": return 0
            if result["status"]!="observed": return 2
            if i+1<a.steps: time.sleep(3)
    return 0


def main():
    p=argparse.ArgumentParser(description=__doc__)
    for name in ("worker","manifest","catalog","output"):
        p.add_argument("--"+name,type=Path,required=True)
    for name in ("worker-sha256","manifest-sha256","commit"):
        p.add_argument("--"+name,required=True)
    p.add_argument("--phase",choices=("offers","archives"),required=True)
    p.add_argument("--zlib",type=Path)
    p.add_argument("--zlib-sha256")
    p.add_argument("--size",type=int,default=100)
    p.add_argument("--steps",type=int,default=1)
    p.add_argument("--policy-reviewed",action="store_true")
    a=p.parse_args()
    try: return execute(a)
    except (OSError,ValueError,KeyError,TypeError,subprocess.SubprocessError):
        print("Census preflight or execution refused; inspect private ledger.")
        return 2


if __name__=="__main__":
    raise SystemExit(main())
