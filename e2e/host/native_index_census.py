"""Owner-initiated CI exercise of the production native indexer.

One release at a time, ten seconds after the previous operation completes.
Real worker retains its normal identity, GET/POST cookies and referrers.
No alternate routes, retries, media acquisition, or new scheduler.
"""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import time
from urllib.robotparser import RobotFileParser

from native.reference_publisher import ReferencePublisher
from tools.catalog_census import report, host_label, classify, file_digest

ROOT=Path(__file__).resolve().parents[2]
COHORT=ROOT/"quality/census-pilot-public-ids.json"
SITE="https://doujinstyle.com"
PACE_SECONDS=10


def require(ok,message):
    if not ok: raise ValueError(message)


def public_url(i):
    return f"{SITE}/?p=page&type=1&id={i}"


def authorized():
    return (sys.platform=="win32" and os.environ.get("GITHUB_ACTIONS")=="true"
        and os.environ.get("RUNNER_ENVIRONMENT")=="github-hosted"
        and os.environ.get("GITHUB_REPOSITORY")=="bgonz808/foo_doujinstyle"
        and os.environ.get("GITHUB_ACTOR")=="bgonz808"
        and os.environ.get("GITHUB_EVENT_NAME")=="pull_request"
        and os.environ.get("GITHUB_HEAD_REF")=="test/native-index-census-349"
        and os.environ.get("GITHUB_RUN_ATTEMPT")=="1"
        and (ROOT/"REVISION").read_text().strip()=="349")


def should_pause(result):
    if result.get("rate_limited") or result.get("cancelled"): return True
    for event in result.get("events",[]):
        error=event.get("error") or ""
        if any(f"HTTP {status}" in error for status in (401,403,429,503)):
            return True
    return False


def projection(db,ids):
    # Never export source, filename, paths, raw URLs, tokens, error messages
    # or arbitrary archive JSON. Distinct copy identity is a one-way digest.
    x=report(db)
    keep=("release_status","current_distinct_copies","historical_release_copy_pairs",
          "current_release_copy_pairs","hosts","archive_formats","archive_evidence_grades",
          "copy_check_status","copy_interactions","member_interactions","observed_gap_rankings")
    out={k:x[k] for k in keep}
    with sqlite3.connect(db.as_uri()+"?mode=ro",uri=True) as con:
        releases=[]
        for ident in ids:
            checked,error=con.execute("SELECT offer_checked,offer_error FROM releases WHERE id=?",(ident,)).fetchone()
            copies=[]
            for destination,host,archive,archive_checked,archive_error in con.execute(
                "SELECT DISTINCT c.destination,c.host,c.archive,c.archive_checked,c.archive_error "
                "FROM copies c JOIN release_copies rc ON c.id=rc.copy_id WHERE rc.release_id=? AND rc.current=1",(ident,)):
                try:
                    grade,fmt,members,gaps,candidate=classify(archive)
                except (ValueError,TypeError,OverflowError):
                    grade,fmt,members,gaps,candidate="invalid-record",None,{},set(),False
                copies.append({"copy_sha256":sha256(destination.encode()).hexdigest(),"host":host_label(host),
                    "archive":fmt or "unknown","evidence_grade":grade,
                    "inspection_status":"not-run" if archive_checked is None else "failed" if archive_error is not None else "observed",
                    "members":[{"method":m,"suffix":s,"encryption":e,"count":n} for (m,s,e),n in sorted(members.items())],
                    "gaps":sorted(gaps),"structural_candidate":candidate})
            releases.append({"id":ident,"offer_status":"not-run" if checked is None else "failed" if error is not None else "observed",
                             "copies":sorted(copies,key=lambda c:c["copy_sha256"])})
        out["releases"]=releases
        out["unresolved_post_count"]=con.execute("SELECT COUNT(*) FROM catalog_post_attempts").fetchone()[0]
        if con.execute("SELECT 1 FROM sqlite_master WHERE name='catalog_census_steps'").fetchone():
            out["ledger"]=[{"phase":phase,"target":target,"state":state,"outcome":outcome,
                "reserved_requests":rr,"reserved_bytes":rb,"actual_requests":ar,"actual_bytes":ab}
                for phase,target,state,outcome,rr,rb,ar,ab in con.execute(
                    "SELECT phase,target,state,outcome,reserved_requests,reserved_bytes,actual_requests,actual_bytes "
                    "FROM catalog_census_steps ORDER BY id")]
    return out


def execute(a):
    require(authorized(),"authorization")
    worker=a.worker.resolve(strict=True)
    zlib=a.zlib.resolve(strict=True)
    require(file_digest(worker)==a.worker_sha256,"worker-pin")
    require(zlib.is_file(),"zlib")
    ids=json.loads(COHORT.read_text())["release_ids"]
    require(len(ids)==25 and len(set(ids))==25 and all(type(i) is int and i>0 for i in ids),"cohort")
    a.scratch.mkdir(parents=True,exist_ok=False)
    a.output.parent.mkdir(parents=True,exist_ok=False)
    db=(a.scratch/"catalog.sqlite").resolve()
    identity=subprocess.run([str(worker),"--version"],capture_output=True,check=True,timeout=10).stdout.decode("ascii").splitlines()
    require(len(identity)==3 and identity[2]=="commit="+os.environ["GITHUB_SHA"],"identity")
    evidence={"schema_version":1,"status":"started","commit":os.environ["GITHUB_SHA"],
              "run_id":os.environ["GITHUB_RUN_ID"],"worker_sha256":a.worker_sha256,
              "worker_identity":identity,"zlib_sha256":file_digest(zlib),
              "cohort_sha256":file_digest(COHORT),"cohort":ids,"pace_seconds":PACE_SECONDS,
              "steps":[],"policy":{"mode":"existing-user-initiated-advisory"}}
    def save():
        if db.exists(): evidence["census"]=projection(db,ids)
        tmp=a.output.with_suffix(".tmp")
        tmp.write_text(json.dumps(evidence,sort_keys=True,indent=2)+"\n",encoding="utf-8")
        tmp.replace(a.output)
    save()
    publisher=ReferencePublisher(worker,host_zlib=zlib)
    try:
        publisher.request(db,"initialize",wal=False,legacy=[])
        with sqlite3.connect(db) as con:
            con.executemany("INSERT INTO releases(id,listing,seen) VALUES(?,?,?)",
                [(i,json.dumps({"id":i,"url":public_url(i)}),int(time.time())) for i in ids])
        save()
        robots=publisher.request(db,"site_resource",kind="robots",url=SITE+"/robots.txt",cap=65536)
        status=robots["status"]
        evidence["policy"]["http_status"]=status
        delay=PACE_SECONDS
        if status==200:
            raw=bytes.fromhex(robots["body"])
            text=raw.decode("utf-8-sig")
            parser=RobotFileParser()
            parser.parse(text.splitlines())
            evidence["policy"]["excluded_paths"]=sum(not parser.can_fetch("foobar2000 DoujinStyle",public_url(i)) for i in ids)
            evidence["policy"]["body_sha256"]=sha256(raw).hexdigest()
            # The production backfill treats robots as advisory for an
            # explicitly user-initiated operation. Keep its identity and
            # record exclusions, rather than claiming permission. Honor
            # every advertised crawl-delay conservatively.
            import math
            for line in text.splitlines():
                key,sep,value=line.split("#",1)[0].partition(":")
                if sep and key.strip().lower()=="crawl-delay":
                    d=float(value.strip())
                    require(math.isfinite(d) and 0<=d<=60,"delay-outside-pilot")
                    delay=max(delay,math.ceil(d))
                if sep and key.strip().lower()=="request-rate":
                    raise ValueError("unimplemented-rate-directive")
        elif status not in (404,410):
            evidence["status"]="policy-http-paused";save();return 2
        evidence["pace_seconds"]=delay
        save()
        deadline=time.monotonic()+20*60
        jobs={}
        for ident in ids:
            if time.monotonic()+delay+30>deadline: break
            time.sleep(delay)
            result=publisher.request(db,"catalog_index_dispatch",ids=[ident],workers=1,all_forms=True)
            require(isinstance(result.get("events"),list),"native-result")
            evidence["steps"].append({"phase":"offers","release_id":ident,
                "events":len(result["events"]),"elapsed_policy_seconds":delay})
            for job in result.get("archives",[]):
                jobs[job["id"]]=job
            save()
            if should_pause(result) or evidence["census"]["unresolved_post_count"]:
                evidence["status"]="paused";save();return 2
        # Reuse actual production archive plan, never create a new one.
        for copy,job in jobs.items():
            if time.monotonic()+delay+30>deadline: break
            time.sleep(delay)
            result=publisher.request(db,"catalog_archive_dispatch",
                jobs=[job],ids=ids,workers=1,headers=False,cover=False,host_zlib=str(zlib))
            evidence["steps"].append({"phase":"archives","copy_id":copy,
                "events":len(result.get("events",[]))})
            save()
            if should_pause(result):
                evidence["status"]="paused";save();return 2
        evidence["status"]="completed" if evidence["census"]["release_status"]["offer_unchecked"]==0 and len([s for s in evidence["steps"] if s["phase"]=="archives"])==len(jobs) else "partial"
        save()
        return 0
    except (OSError,ValueError,KeyError,TypeError,sqlite3.Error,subprocess.SubprocessError):
        evidence["status"]="interrupted-or-refused"
        try: save()
        except (OSError,ValueError,KeyError,TypeError,sqlite3.Error): pass
        return 2
    finally:
        publisher.close()


def main():
    p=argparse.ArgumentParser(description=__doc__)
    for name in ("worker","zlib","scratch","output"):
        p.add_argument("--"+name,type=Path,required=True)
    p.add_argument("--worker-sha256",required=True)
    try: return execute(p.parse_args())
    except (OSError,ValueError,KeyError,TypeError,sqlite3.Error,subprocess.SubprocessError): return 2


if __name__=="__main__":
    raise SystemExit(main())
