"""Owner-initiated CI exercise of the production native indexer.

One release at a time, ten seconds after the previous operation completes.
Real worker retains its normal identity, GET/POST cookies and referrers.
No alternate routes, retries, media acquisition, or new scheduler.
"""
import argparse
from collections import Counter, defaultdict
from contextlib import closing
from hashlib import sha256
import json
import os
import re
from urllib.parse import urlsplit
from pathlib import Path
import sqlite3
import subprocess
import sys
import time
import traceback
from urllib.robotparser import RobotFileParser

from native.reference_publisher import ReferencePublisher
from tools.catalog_census import report, host_label, classify, file_digest

ROOT=Path(__file__).resolve().parents[2]
COHORT=ROOT/"quality/census-pilot-public-ids.json"
SITE="https://doujinstyle.com"
PACE_SECONDS=10
PRIOR_REPORT_SHA256="39b699650a7ad31a7b765393995b46aca20b7d4e9ac3419444a06cacb85213e6"
COHORT_IDS_SHA256="28b2c7711b6e94ce194ce71db870e70ae7d4e651edb7e169a4db112ebf77eee0"


def require(ok,message):
    if not ok: raise ValueError(message)


def public_url(i):
    return f"{SITE}/?p=page&type=1&id={i}"


def authorized(env=None, platform=None):
    env = os.environ if env is None else env
    platform = sys.platform if platform is None else platform
    return (platform=="win32" and env.get("GITHUB_ACTIONS")=="true"
        and env.get("RUNNER_ENVIRONMENT")=="github-hosted"
        and env.get("GITHUB_REPOSITORY")=="bgonz808/foo_doujinstyle"
        and env.get("GITHUB_ACTOR")=="bgonz808"
        and env.get("GITHUB_EVENT_NAME")=="workflow_dispatch"
        and env.get("GITHUB_REF")=="refs/heads/main"
        and env.get("GITHUB_RUN_ATTEMPT")=="1"
        and env.get("DOUJIN_CENSUS_APPROVED")=="1")


def resume_prefix(previous, ids, prior_run, prior_sha):
    require(str(previous["run_id"])==prior_run,"prior-run")
    require(previous["cohort"]==ids[:len(previous["cohort"])],"prior-prefix")
    prior=[r for r in previous["cumulative"]["releases"] if r["offer_status"]!="not-run"]
    require([r["id"] for r in prior]==ids[:len(prior)] and
            all(r["offer_status"] in ("observed","failed") for r in prior),"prior-prefix")
    if prior_run=="46220612602":
        require(prior_sha==PRIOR_REPORT_SHA256 and previous["status"]=="paused" and
                previous["commit"]=="0b06eb0df180c95a87dcd0f1ae25bd2d1a7f391e" and
                len(prior)==166,"prior-run")
        require(previous["steps"][-1]["phase"]=="archives" and previous["steps"][-1]["failure_class"]=="http-403","prior-provider-stop")
        denied=[c for c in prior[-1]["copies"] if c["inspection_status"]=="failed" and c.get("archive_diagnostic",{}).get("http_status")==403]
        require(len(denied)==1 and denied[0]["host"]=="mediafire.com","prior-provider-identity")
        pauses={"mediafire.com":{"reason":"http-403","release_id":prior[-1]["id"],"copy_sha256":denied[0]["copy_sha256"],"source_run_id":previous["run_id"]}}
    else:
        # Only a clean, explicitly bounded continuation is automatically eligible.
        # Policy stops, interrupted runs, ambiguous POSTs and open breakers require review.
        require(previous["status"]=="partial" and previous.get("launch_mode")=="manual-main-v1"
                and previous.get("cohort")==ids and len(prior)>=166,"prior-run")
        require(previous.get("circuit_breaker",{}).get("open")==False,"prior-run")
        require(not previous.get("census",{}).get("unresolved_post_count"),"prior-run")
        require(all(row.get("acquisition_outcome")!="acquisition-failed" for row in prior),"prior-run")
        pauses=previous["paused_providers"]
        require("mediafire.com" in pauses,"prior-provider-identity")
    return prior,pauses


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


def failure_detail(error,phase):
    reason=failure_class(error)
    stage="none" if not error else "unclassified"
    status=None
    if error:
        match=re.search(r"\bHTTP ([1-5][0-9]{2})\b",error)
        if match: status=int(match.group(1))
        low=error.lower()
        if "release returned http" in low: stage="release-get"
        elif "offer returned http" in low or "host redirect" in low: stage="offer-redirect"
        elif "form destination" in low: stage="form-validation"
        elif "offer destination" in low: stage="offer-redirect"
        elif "no download offer" in low: stage="form-discovery"
        elif "previous post" in low: stage="post-ledger";reason="unresolved-post"
        elif "mega" in low and ("public file" in low or "public-file" in low or "download quota" in low):
            stage="mega-api"
            for word,kind in (("quota","quota"),("blocked","blocked"),("temporarily unavailable","temporary-unavailable"),("unavailable","unavailable")):
                if word in low: reason=kind;break
        elif "mega" in low and ("attribute" in low or "cipher" in low): stage="mega-decrypt"
        elif "link resolution" in low: stage="provider-resolve"
        elif "winhttp" in low:
            stage="transport"
            reason="winhttp-error" if reason=="other-error" else reason
        elif "budget" in low or "byte limit" in low or "request limit" in low: stage="probe-budget";reason="budget-exhausted" if reason=="other-error" else reason
        elif "zlib unavailable" in low: stage="reader-init";reason="zlib-unavailable"
        elif "32-bit inflate limit" in low: stage="archive-directory";reason="zip-member-size-limit"
        elif "range" in low or "content-length" in low or "content-encoding" in low:
            stage="provider-range"
            if reason=="other-error": reason="range-contract" if status is None else "range-http"
        elif "zip" in low or "directory" in low: stage="archive-directory"
    result={"reason":reason,"stage":stage,"http_status":status}
    if error and stage=="transport":
        match=re.search(r"\(([0-9]{1,6})\)$",error)
        if match: result["winhttp_code"]=int(match.group(1))
    return result


def url_subtype(url,host):
    try: p=urlsplit(url)
    except ValueError: return "malformed"
    path=p.path
    if host=="mega.nz":
        if path.startswith("/folder/") or p.fragment.startswith("F!"): return "mega-folder"
        if path.startswith("/file/") or p.fragment.startswith("!"):
            return "mega-file-with-key" if p.fragment else "mega-file-no-key"
        return "mega-other"
    if host=="mediafire.com":
        if path.startswith("/folder/"): return "mediafire-folder"
        if path.startswith("/file/"): return "mediafire-file"
        if (p.hostname or "").startswith("download"): return "mediafire-direct"
        return "mediafire-other"
    if host=="bandcamp.com" or host.endswith(".bandcamp.com"):
        return "bandcamp-album" if path.startswith("/album/") else "bandcamp-track" if path.startswith("/track/") else "bandcamp-other"
    if host=="drive.google.com":
        return "drive-folder" if "/folders/" in path else "drive-file" if "/file/" in path else "drive-other"
    return "other-provider"


def safe_form_diagnostics(listing):
    out=[]
    for item in listing.get("offer_diagnostics",[])[:32]:
        if not isinstance(item,dict): continue
        slot=item.get("slot")
        if type(slot) is not int or not 0<=slot<=999999: continue
        stage=item.get("stage")
        shape=item.get("redirect_shape")
        status=item.get("http_status")
        out.append({"slot":slot,"stage":stage if stage in ("form-validation","post","redirect","resolved") else "unclassified",
                    "outcome":"resolved" if item.get("outcome")=="resolved" else "failed",
                    "http_status":status if type(status) is int and 100<=status<=599 else None,
                    "redirect_shape":shape if shape in ("absent","https","http","scheme-relative","relative","other-scheme-or-invalid") else None,
                    "same_site":item.get("same_site") if type(item.get("same_site")) is bool else None})
    return out


def event_diagnostic(event,phase):
    error=event.get("error")
    detail=failure_detail(error,phase)
    native=event.get("diagnostics") or {}
    allowed_stages=("post-ledger","post-owner","session-init","release-get","form-discovery","offer-resolution","archive-probe")
    stage=native.get("stage")
    detail["native_stage"]=stage if stage in allowed_stages else "unrecorded"
    hops=[]
    for hop in native.get("http",[])[:128]:
        if not isinstance(hop,dict): continue
        status=hop.get("http_status")
        code=hop.get("winhttp_code")
        hop_stage=hop.get("stage")
        hops.append({"method":hop.get("method") if hop.get("method") in ("GET","POST") else "unknown",
            "http_status":status if type(status) is int and 100<=status<=599 else None,
            "stage":hop_stage if hop_stage in ("request-construction","send-receive","response-headers","complete") else "unknown",
            "winhttp_code":code if type(code) is int and 0<=code<=0xffffffff else None,
            "winhttp_stage":hop.get("winhttp_stage") if hop.get("winhttp_stage") in ("URL parsing","text conversion","connection","request","redirect configuration","credential policy","response","status","header","body read","timeout configuration","session") else None})
    detail["http_hops"]=hops
    if detail["http_status"] is None and hops: detail["http_status"]=hops[-1]["http_status"]
    if error: detail["error_fingerprint"]=sha256(error.encode("utf-8","replace")).hexdigest()
    return detail


def acquisition_outcome(event,detail):
    if not event.get("error"): return "observed"
    if detail["reason"]=="no-offer" and event.get("had_observation") and detail.get("http_status")==200:
        return "observed-no-offer"
    if event.get("offers"): return "partial-observation"
    if detail["reason"] in ("unsupported-destination","missing-redirect") and event.get("had_observation") and detail.get("http_hops"):
        return "observed-unresolved"
    return "acquisition-failed"


class CircuitBreaker:
    # No automatic reset after an open circuit, and no retry of an uncertain POST.
    def __init__(self, consecutive=3, window=10, maximum=5):
        self.consecutive=consecutive
        self.window=window
        self.maximum=maximum
        self.history=[]
        self.streak=0
        self.open=False

    def record(self, outcome):
        failed=outcome=="acquisition-failed"
        self.streak=self.streak+1 if failed else 0
        self.history=(self.history+[failed])[-self.window:]
        self.open=self.open or self.streak>=self.consecutive or (len(self.history)==self.window and sum(self.history)>=self.maximum)
        return self.open

    def state(self):
        return {"open":self.open,"consecutive_acquisition_failures":self.streak,
            "window_count":len(self.history),"window_failures":sum(self.history),
            "consecutive_limit":self.consecutive,"window_limit":self.maximum,"window_size":self.window}


def should_pause(result):
    if result.get("rate_limited") or result.get("cancelled"): return True
    return any(failure_class(e.get("error")) in ("http-401","http-403","http-429","http-503") or
               any(h.get("http_status") in (401,403,429,503) for h in event_diagnostic(e,"offers")["http_hops"])
               for e in result.get("events",[]))


def archive_defer_reason(host, digest, paused_providers, historical_copies):
    if host in paused_providers: return "provider-paused"
    if digest in historical_copies: return "prior-copy-no-replay"
    return None


def provider_stop(result):
    if should_pause(result): return True
    return any(failure_detail(e.get("error"),"archives")["reason"] in ("quota","blocked","temporary-unavailable") for e in result.get("events",[]))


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
    with closing(sqlite3.connect(db.as_uri()+"?mode=ro",uri=True)) as con:
        releases=[]
        for ident in ids:
            checked,error,listing=con.execute("SELECT offer_checked,offer_error,listing FROM releases WHERE id=?",(ident,)).fetchone()
            forms=safe_form_diagnostics(json.loads(listing)) if listing else []
            copies=[]
            for destination,host,archive,archive_checked,archive_error,url in con.execute(
                "SELECT DISTINCT c.destination,c.host,c.archive,c.archive_checked,c.archive_error,c.share_url "
                "FROM copies c JOIN release_copies rc ON c.id=rc.copy_id WHERE rc.release_id=? AND rc.current=1",(ident,)):
                try:
                    grade,fmt,members,gaps,candidate=classify(archive)
                except (ValueError,TypeError,OverflowError):
                    grade,fmt,members,gaps,candidate="invalid-record",None,{},set(),False
                raw=json.loads(archive) if archive and grade!="invalid-record" else {}
                detail=failure_detail(archive_error,"archives")
                if archive_checked is None:
                    detail={"stage":"selection","reason":"not-selected-or-not-yet-probed"}
                elif not archive_error and fmt not in ("zip","zip64"):
                    detail={"stage":"signature","reason":"zip-invalid-or-incomplete" if raw.get("format")=="zip_invalid_or_incomplete" else "signature-only" if fmt not in (None,"unknown") else "unrecognized-signature"}
                http=raw.get("archive_http",{})
                counters={k:http[k] for k in ("requests","body_bytes") if type(http.get(k)) is int and http[k]>=0}
                copies.append({"copy_sha256":sha256(destination.encode()).hexdigest(),"host":host_label(host),
                    "url_subtype":url_subtype(url,host_label(host)),"archive_diagnostic":detail,"probe_counters":counters,
                    "archive":fmt or "unknown","evidence_grade":grade,
                    "inspection_status":"not-run" if archive_checked is None else "failed" if archive_error is not None else "observed",
                    "members":[{"method":m,"suffix":s,"encryption":e,"count":n} for (m,s,e),n in sorted(members.items())],
                    "gaps":sorted(gaps),"structural_candidate":candidate})
            releases.append({"id":ident,"offer_diagnostic":failure_detail(error,"offers") if checked is not None else {"stage":"selection","reason":"not-run"},"form_diagnostics":forms,"offer_status":"not-run" if checked is None else "failed" if error is not None else "observed",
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
    require(1<=a.max_new<=834,"batch-limit")
    require(re.fullmatch(r"[1-9][0-9]{0,19}",a.prior_run) is not None,"prior-run")
    require(re.fullmatch(r"[0-9a-f]{64}",a.prior_sha256) is not None,"prior-report-digest")
    require(file_digest(a.prior)==a.prior_sha256,"prior-report-digest")
    previous=json.loads(a.prior.read_text(encoding="utf-8"))
    prior,paused_providers=resume_prefix(previous,ids,a.prior_run,a.prior_sha256)
    historical_copies={c["copy_sha256"] for row in prior for c in row["copies"]}
    pending=ids[len(prior):]
    require(bool(pending),"cohort-complete")
    selected=pending[:a.max_new]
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
              "launch_mode":"manual-main-v1","max_new_releases":a.max_new,
              "prior_run_id":a.prior_run,"prior_receipt_sha256":a.prior_sha256,"quarantined_release_ids":sorted(quarantined),
              "paused_providers":paused_providers,"deferred_copies":{}}
    breaker=CircuitBreaker()
    offer_evidence={}
    archive_evidence={}
    evidence["circuit_breaker"]=breaker.state()
    started=time.monotonic()
    last_report=started-60
    last_count=0
    def save():
        nonlocal last_report,last_count
        if db.exists():
            evidence["census"]=projection(db,pending)
            for row in evidence["census"]["releases"]:
                if row["id"] in offer_evidence: row.update(offer_evidence[row["id"]])
                for copy in row["copies"]:
                    if copy["copy_sha256"] in archive_evidence: copy["archive_diagnostic"]=archive_evidence[copy["copy_sha256"]]
                    deferred=evidence["deferred_copies"].get(copy["copy_sha256"])
                    if deferred and copy["inspection_status"]=="not-run":
                        copy["archive_diagnostic"]={"stage":"selection","reason":deferred}
            evidence["cumulative"]=combine(prior,evidence["census"]["releases"],ids)
            evidence["acquisition_outcomes"]=dict(Counter(row.get("acquisition_outcome","historical-"+row["offer_status"]) for row in evidence["cumulative"]["releases"]))
            evidence["circuit_breaker"]=breaker.state()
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
                    "release_status":statuses,"acquisition_outcomes":evidence["acquisition_outcomes"],"circuit_breaker":breaker.state(),"distinct_copies":cumulative["distinct_copies"],
                    "hosts":cumulative["hosts"],"archives":cumulative["archives"],
                    "inspection_status":cumulative["inspection_status"],
                    "member_interactions":cumulative["member_interactions"],
                    "quarantined_count":len(evidence.get("quarantined_release_ids",[])),
                    "paused_providers":sorted(paused_providers),
                    "deferred_distinct_copies":dict(Counter(evidence["deferred_copies"].values())),
                    "unknown_archive_reasons":dict(Counter(c.get("archive_diagnostic",{}).get("reason","historical-unrecorded") for c in {c["copy_sha256"]:c for row in cumulative["releases"] for c in row["copies"]}.values() if c["archive"]=="unknown")),
                    "failure_classes":dict(Counter(x["failure_class"] for x in evidence["steps"] if x.get("failure_class") not in ("none",None))),
                    "status":evidence["status"]}
                print("CENSUS-PROGRESS "+json.dumps(reading,sort_keys=True,separators=(",",":")),flush=True)
                last_report,last_count=now,attempted
    save()
    publisher=ReferencePublisher(worker,host_zlib=zlib)
    try:
        publisher.request(db,"initialize",wal=False,legacy=[])
        with closing(sqlite3.connect(db)) as con, con:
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
        for ident in selected:
            if time.monotonic()+delay+30>deadline: break
            time.sleep(delay)
            result=publisher.request(db,"catalog_index_dispatch",ids=[ident],workers=1,all_forms=True)
            events=result.get("events")
            require(isinstance(events,list) and len(events)==1 and events[0]["id"]==ident,"native-result")
            detail=event_diagnostic(events[0],"offers")
            reason=detail["reason"]
            outcome=acquisition_outcome(events[0],detail)
            offer_evidence[ident]={"offer_diagnostic":detail,"acquisition_outcome":outcome}
            opened=breaker.record(outcome)
            evidence["steps"].append({"phase":"offers","release_id":ident,"events":1,"failure_class":reason,"diagnostic":detail,"acquisition_outcome":outcome})
            pending_posts=publisher.request(db,"catalog_post_attempts")
            unresolved={p["id"] for p in pending_posts}
            quarantined.update(unresolved)
            evidence["quarantined_release_ids"]=sorted(quarantined)
            save()
            if should_pause(result) or (ident in unresolved and reason not in ("missing-redirect","unsupported-destination","not-found")):
                evidence["status"]="paused";save();return 2
            if opened:
                evidence["status"]="circuit-open";save();return 2
            # Interleave directory probes so a later site pause does not
            # discard the archive plans already discovered. Per-copy dedup
            # within the run; no full downloads or header/artwork reads.
            for job in result.get("archives",[]):
                copy=job["id"]
                if copy in inspected: continue
                with closing(sqlite3.connect(db.as_uri()+"?mode=ro",uri=True)) as con:
                    record=con.execute("SELECT host,destination FROM copies WHERE id=?",(copy,)).fetchone()
                require(record is not None,"archive-copy-identity")
                host,destination=record
                digest=sha256(destination.encode()).hexdigest()
                defer=archive_defer_reason(host,digest,paused_providers,historical_copies)
                if defer:
                    evidence["deferred_copies"][digest]=defer
                    inspected.add(copy)
                    save()
                    continue
                if time.monotonic()+delay+30>deadline: break
                time.sleep(delay)
                response=publisher.request(db,"catalog_archive_dispatch",
                    jobs=[job],ids=[ident],workers=1,headers=False,cover=False,host_zlib=str(zlib))
                records=response.get("events",[])
                require(len(records)==1 and records[0]["id"]==copy,"archive-event")
                inspected.add(copy)
                detail=event_diagnostic(records[0],"archives")
                archive_evidence[digest]=detail
                evidence["steps"].append({"phase":"archives","copy_id":copy,"events":1,
                    "failure_class":detail["reason"],"diagnostic":detail})
                if provider_stop(response):
                    detail=failure_detail(records[0].get("error"),"archives")
                    paused_providers[host]={"reason":detail["reason"],"release_id":ident,"copy_sha256":digest,"source_run_id":evidence["run_id"]}
                save()
        evidence["status"]="completed" if evidence["census"]["release_status"]["offer_unchecked"]==0 else "partial"
        if evidence["acquisition_outcomes"].get("acquisition-failed",0): evidence["status"]="completed-with-acquisition-failures" if evidence["status"]=="completed" else "partial-with-acquisition-failures"
        save()
        return 0
    except (OSError,ValueError,KeyError,TypeError,sqlite3.Error,subprocess.SubprocessError) as exc:
        evidence["status"]="interrupted-or-refused"
        evidence["interruption"]=failure_detail(str(exc),"runner")
        evidence["interruption"]["exception_type"]=type(exc).__name__
        try: save()
        except (OSError,ValueError,KeyError,TypeError,sqlite3.Error): pass
        return 2
    finally:
        publisher.close()


def batch_limit(text):
    # GitHub rendered the workflow_dispatch number input as "834.0" in run
    # 46319886949. Accept only an integral ASCII decimal; range is enforced
    # by execute().
    match=re.fullmatch(r"([1-9][0-9]{0,3})(?:\.0+)?",text)
    if match is None: raise ValueError("batch-limit")
    return int(match.group(1))


class ArgumentRefusal(Exception):
    pass


class PreflightParser(argparse.ArgumentParser):
    # stderr is retained only in the private log; argparse would also echo
    # raw values. Publish a fixed option name instead.
    def error(self, message):
        match=re.match(r"argument (--[a-z0-9-]+)",message)
        known=match is not None and any(match.group(1) in a.option_strings for a in self._actions)
        print("CENSUS-PREFLIGHT "+("argument:"+match.group(1) if known else "arguments"),flush=True)
        raise ArgumentRefusal()


def main():
    p=PreflightParser(description=__doc__)
    for name in ("worker","zlib","scratch","output","prior"):
        p.add_argument("--"+name,type=Path,required=True)
    p.add_argument("--worker-sha256",required=True)
    p.add_argument("--prior-run",required=True)
    p.add_argument("--prior-sha256",required=True)
    p.add_argument("--max-new",type=batch_limit,required=True)
    try: return execute(p.parse_args())
    except ArgumentRefusal:
        return 2
    except (OSError,ValueError,KeyError,TypeError,sqlite3.Error,subprocess.SubprocessError) as exc:
        safe=str(exc) if type(exc) is ValueError and str(exc) in ("authorization","worker-pin","zlib","cohort","frozen-cohort-digest","prior-report-digest","prior-run","prior-prefix","prior-provider-stop","prior-provider-identity","identity","batch-limit","cohort-complete") else type(exc).__name__
        print("CENSUS-PREFLIGHT "+safe,flush=True)
        return 2
    except Exception as exc:
        # Traceback stays in the private stderr log; the public line names
        # only the exception type.
        traceback.print_exc()
        print("CENSUS-PREFLIGHT unexpected:"+type(exc).__name__,flush=True)
        return 2


if __name__=="__main__":
    raise SystemExit(main())
