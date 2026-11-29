"""Owner-initiated CI exercise of the production native indexer.

One release at a time, ten seconds after the previous operation completes.
Real worker retains its normal identity, GET/POST cookies and referrers.
No alternate routes, retries, media acquisition, or new scheduler.
"""
import argparse
from collections import Counter, defaultdict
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
PRIOR_REPORT_SHA256="7d3596ebd8762466fade9c6a476e150804cb60b587b193eb8bc17837114f6534"
COHORT_IDS_SHA256="28b2c7711b6e94ce194ce71db870e70ae7d4e651edb7e169a4db112ebf77eee0"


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
        and os.environ.get("GITHUB_HEAD_REF")=="test/native-index-census-351"
        and os.environ.get("GITHUB_RUN_ATTEMPT")=="1"
        and (ROOT/"REVISION").read_text().strip()=="351")


def failure_class(error):
    # Never export arbitrary provider messages, URLs or credentials.
    if not error: return "none"
    for code in (401,403,429,503):
        if f"HTTP {code}" in error: return f"http-{code}"
    if "No download offer was found" in error: return "no-offer"
    if "did not return a host redirect" in error: return "missing-redirect"
    if "Unexpected download offer destination" in error or "Unexpected download offer form" in error:
        return "unsupported-destination"
    if "HTTP 404" in error or "HTTP 410" in error: return "not-found"
    return "other-error"


def should_pause(result):
    if result.get("rate_limited") or result.get("cancelled"): return True
    return any(failure_class(e.get("error")) in ("http-401","http-403","http-429","http-503")
               for e in result.get("events",[]))


def host_family(host):
    return "bandcamp.com" if host=="bandcamp.com" or host.endswith(".bandcamp.com") else host


def combine(prior,current,ids):
    require(len({r["id"] for r in prior})==len(prior),"prior-duplicate")
    rows={r["id"]:r for r in prior}
    for row in current:
        require(row["id"] not in rows,"replayed-prior")
        rows[row["id"]]=row
    require(set(rows)==set(ids),"cohort-mismatch")
    unique={}
    conflicts=set()
    hosts=defaultdict(set)
    statuses=Counter()
    for row in rows.values():
        statuses[row["offer_status"]]+=1
        for c in row["copies"]:
            key=c["copy_sha256"]
            hosts[host_family(c["host"])].add(row["id"])
            old=unique.get(key)
            if old:
                require(old["host"]==c["host"],"copy-identity-conflict")
                if old["inspection_status"]=="observed":
                    if c["inspection_status"]=="observed" and old!=c:
                        conflicts.add(key)
                    continue
            unique[key]=c
    hc=Counter(host_family(c["host"]) for c in unique.values())
    archives=Counter(c["archive"] for c in unique.values())
    checked=Counter(c["inspection_status"] for c in unique.values())
    members=Counter()
    for c in unique.values():
        for m in c["members"]:
            members[(host_family(c["host"]),c["archive"],m["method"],m["suffix"],m["encryption"])]+=m["count"]
    return {"cohort_size":len(ids),"release_status":dict(statuses),"distinct_copies":len(unique),
        "hosts":[{"host":h,"copies":n,"releases":len(hosts[h])} for h,n in sorted(hc.items(),key=lambda kv:(-kv[1],kv[0]))],
        "archives":dict(archives),"inspection_status":dict(checked),"conflicting_copy_observations":len(conflicts),
        "member_interactions":[{"host":h,"archive":a,"method":m,"suffix":s,"encryption":e,"members":n}
            for (h,a,m,s,e),n in sorted(members.items())],
        "releases":[rows[i] for i in ids]}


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
    require(len(ids)==1000 and len(set(ids))==1000 and all(type(i) is int and i>0 for i in ids),"cohort")
    require(sha256(json.dumps(ids,separators=(",",":")).encode()).hexdigest()==COHORT_IDS_SHA256,"frozen-cohort-digest")
    require(file_digest(a.prior)==PRIOR_REPORT_SHA256,"prior-report-digest")
    previous=json.loads(a.prior.read_text(encoding="utf-8"))
    require(previous["status"]=="completed" and previous["commit"]=="4321e65a302caf6376aa97db5d09245781698514","prior-run")
    prior=previous["cumulative"]["releases"]
    require([r["id"] for r in prior]==ids[:100] and all(r["offer_status"] in ("observed","failed") for r in prior),"prior-prefix")
    pending=ids[len(prior):]
    quarantined=set(previous.get("quarantined_release_ids",[]))|{2472}
    a.scratch.mkdir(parents=True,exist_ok=False)
    a.output.parent.mkdir(parents=True,exist_ok=False)
    db=(a.scratch/"catalog.sqlite").resolve()
    identity=subprocess.run([str(worker),"--version"],capture_output=True,check=True,timeout=10).stdout.decode("ascii").splitlines()
    require(len(identity)==3 and identity[2]=="commit="+os.environ["GITHUB_SHA"],"identity")
    evidence={"schema_version":1,"status":"started","commit":os.environ["GITHUB_SHA"],
              "run_id":os.environ["GITHUB_RUN_ID"],"worker_sha256":a.worker_sha256,
              "worker_identity":identity,"zlib_sha256":file_digest(zlib),
              "cohort_sha256":file_digest(COHORT),"cohort":ids,"pace_seconds":PACE_SECONDS,
              "steps":[],"policy":{"mode":"existing-user-initiated-advisory"},
              "prior_artifact_id":15293066117,"prior_zip_sha256":"00fb5d86f7026c1ed776c413ca8476fbf61329212a0bfa4278bdc88b19129816",
              "prior_receipt_sha256":PRIOR_REPORT_SHA256,"quarantined_release_ids":sorted(quarantined)}
    started=time.monotonic()
    last_report=started-60
    last_count=0
    def save():
        nonlocal last_report,last_count
        if db.exists():
            evidence["census"]=projection(db,pending)
            evidence["cumulative"]=combine(prior,evidence["census"]["releases"],ids)
        tmp=a.output.with_suffix(".tmp")
        tmp.write_text(json.dumps(evidence,sort_keys=True,indent=2)+"\n",encoding="utf-8")
        tmp.replace(a.output)
        if "cumulative" in evidence:
            now=time.monotonic()
            cumulative=evidence["cumulative"]
            statuses=cumulative["release_status"]
            attempted=statuses.get("observed",0)+statuses.get("failed",0)
            if attempted-last_count>=10 or now-last_report>=60 or evidence["status"]!="started":
                elapsed=max(now-started,1)
                rate=max(0,attempted-len(prior))/elapsed
                reading={"attempted":attempted,"target":len(ids),"elapsed_seconds":round(elapsed),
                    "releases_per_minute":round(rate*60,2),"estimated_remaining_seconds":round((len(ids)-attempted)/rate) if rate else None,
                    "release_status":statuses,"distinct_copies":cumulative["distinct_copies"],
                    "hosts":cumulative["hosts"],"archives":cumulative["archives"],
                    "inspection_status":cumulative["inspection_status"],
                    "member_interactions":cumulative["member_interactions"],
                    "quarantined_count":len(evidence.get("quarantined_release_ids",[])),
                    "failure_classes":dict(Counter(x["failure_class"] for x in evidence["steps"] if x.get("failure_class") not in ("none",None))),
                    "status":evidence["status"]}
                print("CENSUS-PROGRESS "+json.dumps(reading,sort_keys=True,separators=(",",":")),flush=True)
                last_report,last_count=now,attempted
    save()
    publisher=ReferencePublisher(worker,host_zlib=zlib)
    try:
        publisher.request(db,"initialize",wal=False,legacy=[])
        with sqlite3.connect(db) as con:
            con.executemany("INSERT INTO releases(id,listing,seen) VALUES(?,?,?)",
                [(i,json.dumps({"id":i,"url":public_url(i)}),int(time.time())) for i in pending])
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
        deadline=time.monotonic()+300*60
        inspected=set()
        for ident in pending:
            if time.monotonic()+delay+30>deadline: break
            time.sleep(delay)
            result=publisher.request(db,"catalog_index_dispatch",ids=[ident],workers=1,all_forms=True)
            events=result.get("events")
            require(isinstance(events,list) and len(events)==1 and events[0]["id"]==ident,"native-result")
            reason=failure_class(events[0].get("error"))
            evidence["steps"].append({"phase":"offers","release_id":ident,"events":1,"failure_class":reason})
            pending_posts=publisher.request(db,"catalog_post_attempts")
            unresolved={p["id"] for p in pending_posts}
            quarantined.update(unresolved)
            evidence["quarantined_release_ids"]=sorted(quarantined)
            save()
            if should_pause(result) or (ident in unresolved and reason not in ("missing-redirect","unsupported-destination","not-found")):
                evidence["status"]="paused";save();return 2
            # Interleave directory probes so a later site pause does not
            # discard the archive plans already discovered. Per-copy dedup
            # within the run; no full downloads or header/artwork reads.
            for job in result.get("archives",[]):
                copy=job["id"]
                if copy in inspected: continue
                if time.monotonic()+delay+30>deadline: break
                time.sleep(delay)
                response=publisher.request(db,"catalog_archive_dispatch",
                    jobs=[job],ids=pending,workers=1,headers=False,cover=False,host_zlib=str(zlib))
                records=response.get("events",[])
                require(len(records)==1 and records[0]["id"]==copy,"archive-event")
                inspected.add(copy)
                evidence["steps"].append({"phase":"archives","copy_id":copy,"events":1,
                    "failure_class":failure_class(records[0].get("error"))})
                save()
                if should_pause(response):
                    evidence["status"]="paused";save();return 2
        evidence["status"]="completed" if evidence["census"]["release_status"]["offer_unchecked"]==0 else "partial"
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
    for name in ("worker","zlib","scratch","output","prior"):
        p.add_argument("--"+name,type=Path,required=True)
    p.add_argument("--worker-sha256",required=True)
    try: return execute(p.parse_args())
    except (OSError,ValueError,KeyError,TypeError,sqlite3.Error,subprocess.SubprocessError): return 2


if __name__=="__main__":
    raise SystemExit(main())
