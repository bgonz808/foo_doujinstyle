"""One-shot owner-authorized hosted Windows census, no raw data artifacts.

The same-run native worker performs all network access and commits. Only a
sanitized projection leaves scratch. Never rerun a failed live attempt.
"""
import argparse
from hashlib import sha256
import json
import math
import re
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import time
from urllib.robotparser import RobotFileParser

from tools.catalog_census import report, host_label, classify, file_digest
from tools.catalog_census_run import receipt

ROOT=Path(__file__).resolve().parents[2]
SITE="https://doujinstyle.com"
COHORT=ROOT/"quality/census-pilot-public-ids.json"
MAX_OFFERS=25
MAX_ARCHIVES=40


def require(ok,message):
    if not ok:
        raise ValueError(message)


def authorized():
    return (sys.platform=="win32" and os.environ.get("GITHUB_ACTIONS")=="true"
            and os.environ.get("RUNNER_ENVIRONMENT")=="github-hosted"
            and os.environ.get("GITHUB_REPOSITORY")=="bgonz808/foo_doujinstyle"
            and os.environ.get("GITHUB_ACTOR")=="bgonz808"
            and os.environ.get("GITHUB_EVENT_NAME")=="pull_request"
            and os.environ.get("GITHUB_HEAD_REF")=="test/live-census-345"
            and os.environ.get("GITHUB_RUN_ATTEMPT")=="1"
            and (ROOT/"REVISION").read_text().strip()=="347")


def rpc(worker,command,env):
    p=subprocess.run([str(worker),"--serve"],input=(json.dumps(command)+"\n").encode(),
        capture_output=True,env=env,timeout=120)
    require(p.returncode==0,"native-process-failed")
    lines=p.stdout.splitlines()
    require(len(lines)==2 and lines[0]==b"DoujinStyle catalog 1","native-protocol-failed")
    result=json.loads(lines[1])
    require(isinstance(result,dict) and "result" in result and "error" not in result,"native-refused")
    return result["result"]


def public_url(ident):
    return f"{SITE}/?p=page&type=1&id={ident}"


def robots_decision(result,ids):
    status=result.get("status")
    out={"http_status":status if type(status) is int else None,"allowed":False,
         "reason":"http-unavailable","body_bytes":0,"body_sha256":None,
         "pattern_rules":0,"delay_directives":0,"request_rate_directives":0,
         "blocked_paths":None,"crawl_delay_seconds":1}
    if status in (404,410):
        out.update(allowed=True,reason="policy-not-found")
        return out
    if status!=200:
        out["reason"]="http-rate-limit" if status==429 else "http-access-denied" if status in (401,403) else "http-unavailable"
        return out
    try:
        raw=bytes.fromhex(result.get("body",""))
        require(len(raw)<=64*1024,"robots-size")
        out.update(body_bytes=len(raw),body_sha256=sha256(raw).hexdigest())
        text=raw.decode("utf-8-sig",errors="strict")
    except (ValueError,TypeError):
        out["reason"]="invalid-policy-document"
        return out
    # Preserve the previous fail-closed rule policy. Diagnose rather than
    # ignoring unsupported directives or attempting different origins.
    for line in text.splitlines():
        line=line.split("#",1)[0].strip()
        key,sep,value=line.partition(":")
        key=key.strip().lower()
        if not sep:
            continue
        if key=="crawl-delay":
            out["delay_directives"]+=1
            # Conservative maximum across all groups, not a reduced limit
            # inferred from incomplete agent-group matching.
            if not re.fullmatch(r"[0-9]+(?:\.[0-9]+)?",value.strip()):
                out["reason"]="invalid-crawl-delay";return out
            delay=float(value.strip())
            if not math.isfinite(delay) or delay>60:
                out["reason"]="crawl-delay-exceeds-pilot";return out
            out["crawl_delay_seconds"]=max(out["crawl_delay_seconds"],math.ceil(delay))
        if key=="request-rate": out["request_rate_directives"]+=1
        if key in ("allow","disallow") and any(c in value for c in "*$"):
            out["pattern_rules"]+=1
    if out["pattern_rules"] or out["request_rate_directives"]:
        out["reason"]="unsupported-policy-directives"
        return out
    if not any(line.partition(":")[0].strip().lower()=="user-agent" for line in text.splitlines()) and text.strip() and any(not line.lstrip().startswith("#") and line.strip() for line in text.splitlines()):
        out["reason"]="unrecognized-policy-document"
        return out
    robot=RobotFileParser()
    robot.parse(text.splitlines())
    out["blocked_paths"]=sum(not robot.can_fetch("foobar2000 DoujinStyle",public_url(i)) for i in ids)
    out.update(allowed=out["blocked_paths"]==0,reason="allowed" if out["blocked_paths"]==0 else "paths-disallowed")
    return out


def robots_allowed(result,ids):
    return robots_decision(result,ids)["allowed"]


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
    require(authorized(),"authorization-denied")
    worker=a.worker.resolve(strict=True)
    zlib=a.zlib.resolve(strict=True)
    require(file_digest(worker)==a.worker_sha256,"worker-pin")
    require(zlib.is_file(),"missing-zlib")
    cfg=json.loads(COHORT.read_text(encoding="utf-8"))
    ids=cfg["release_ids"]
    require(len(ids)==MAX_OFFERS and len(set(ids))==len(ids) and all(type(i) is int and i>0 for i in ids),"invalid-cohort")
    a.scratch.mkdir(parents=True,exist_ok=False)
    a.output.parent.mkdir(parents=True,exist_ok=False)
    db=(a.scratch/"catalog.sqlite").resolve()
    env=dict(os.environ)
    require(not any(env.get(k) for k in ("DOUJIN_LIVE_PROVIDER_SMOKE","DOUJIN_LIVE_CAPTURE_DOWNLOAD")),"mixed-live-mode")
    env["DOUJIN_CENSUS_APPROVED"]="1"
    identity=subprocess.run([str(worker),"--version"],capture_output=True,check=True,timeout=10,env=env).stdout.decode("ascii").splitlines()
    require(len(identity)==3 and identity[2]=="commit="+os.environ["GITHUB_SHA"],"worker-commit")
    evidence={"schema_version":1,"scope":"one-shot hosted pilot; no private seed or cross-run raw catalog",
        "commit":os.environ["GITHUB_SHA"],"run_id":os.environ["GITHUB_RUN_ID"],"run_attempt":1,
        "worker_sha256":a.worker_sha256,"zlib_sha256":file_digest(zlib),"worker_identity":identity,
        "cohort_sha256":file_digest(COHORT),"cohort":ids,"steps":[],"status":"started",
        "policy":{"robots_preflight":"not-run","external_egress_verified":False}}
    def save():
        if db.exists():
            evidence["census"]=projection(db,ids)
        tmp=a.output.with_suffix(".tmp")
        tmp.write_text(json.dumps(evidence,sort_keys=True,indent=2)+"\n",encoding="utf-8")
        tmp.replace(a.output)
    save()
    try:
        rpc(worker,{"operation":"initialize","db":str(db),"wal":False,"legacy":[]},env)
        with sqlite3.connect(db) as con:
            con.executemany("INSERT INTO releases(id,listing,seen) VALUES(?,?,?)",
                [(i,json.dumps({"id":i,"url":public_url(i)}),int(time.time())) for i in ids])
        save()
        # One bounded, read-only preflight using existing approved native
        # site-resource allowlist. Separate from census exchange accounting.
        robots=rpc(worker,{"operation":"site_resource","kind":"robots","url":SITE+"/robots.txt","cap":65536},env)
        decision=robots_decision(robots,ids)
        evidence["policy"]["decision"]=decision
        evidence["policy"]["robots_preflight"]="allowed" if decision["allowed"] else "denied-or-ambiguous"
        save()
        if evidence["policy"]["robots_preflight"]!="allowed":
            evidence["status"]="policy-paused";save();return 2
        # Stop early enough to persist an explicit partial report before CI
        # timeout. Individual RPCs have their own 120s subprocess watchdog.
        delay=decision["crawl_delay_seconds"]
        site_policy=bytes.fromhex(robots.get("body","")).decode("utf-8-sig") if decision["http_status"]==200 else ""
        # Includes the interval after the robots request and between native
        # processes. Do not start a new site exchange before the full delay.
        time.sleep(delay+1)
        deadline=time.monotonic()+17*60
        for phase,limit in (("offers",MAX_OFFERS),("archives",MAX_ARCHIVES)):
            for _ in range(limit):
                if time.monotonic()+125>deadline:
                    evidence["status"]="partial-time-budget";save();return 0
                require(file_digest(worker)==a.worker_sha256,"worker-changed")
                require(file_digest(zlib)==evidence["zlib_sha256"],"zlib-changed")
                row=receipt(rpc(worker,{"operation":"catalog_census_step","db":str(db),
                    "phase":phase,"ids":ids,"policy_reviewed":True,"host_zlib":str(zlib),
                    "crawl_delay_seconds":delay if phase=="offers" else 1,
                    "site_policy":site_policy if phase=="offers" else ""},env))
                evidence["steps"].append(row)
                save()
                if row["status"]=="no-fresh-job": break
                if row["status"]=="paused" or evidence["census"]["unresolved_post_count"]:
                    evidence["status"]="paused";save();return 2
                # Failed observations stay in the denominator. No retries.
                time.sleep(max(3,delay+1) if phase=="offers" else 3)
        evidence["status"]="completed-bounded-pilot" if evidence["census"]["release_status"]["offer_unchecked"]==0 else "partial-bounded-pilot"
        save()
        return 0
    except (OSError,ValueError,KeyError,TypeError,sqlite3.Error,subprocess.SubprocessError):
        evidence["status"]="interrupted-or-refused"
        # Keep last safe checkpoint even if the DB is not queryable.
        try: save()
        except (OSError,ValueError,KeyError,TypeError,sqlite3.Error):
            pass
        return 2


def main():
    p=argparse.ArgumentParser(description=__doc__)
    for name in ("worker","zlib","scratch","output"):
        p.add_argument("--"+name,type=Path,required=True)
    p.add_argument("--worker-sha256",required=True)
    a=p.parse_args()
    try: return execute(a)
    except (OSError,ValueError,KeyError,TypeError,sqlite3.Error,subprocess.SubprocessError):
        return 2


if __name__=="__main__":
    raise SystemExit(main())
