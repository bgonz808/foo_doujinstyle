import contextlib
import gc
from hashlib import sha256
import io
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import tempfile
import unittest
from unittest import mock
import warnings
from e2e.host import native_index_census
from e2e.host.native_index_census import authorized, resume_prefix
from e2e.host.native_index_census import should_pause, combine, failure_class, failure_detail, url_subtype, safe_form_diagnostics, archive_defer_reason, provider_stop, event_diagnostic, acquisition_outcome, CircuitBreaker


def run_main(max_new, execute=None):
    argv=["native_index_census","--worker","w.exe","--zlib","z.dll","--scratch","s","--output","o.json",
          "--prior","p.json","--worker-sha256","a"*64,"--prior-run","1","--prior-sha256","b"*64]
    if max_new is not None: argv+=["--max-new",max_new]
    out,err=io.StringIO(),io.StringIO()
    patches=[mock.patch("sys.argv",argv),mock.patch.dict(os.environ,{"DOUJIN_CENSUS_APPROVED":"0"})]
    if execute: patches.append(mock.patch.object(native_index_census,"execute",execute))
    with contextlib.ExitStack() as stack:
        for p in patches: stack.enter_context(p)
        stack.enter_context(contextlib.redirect_stdout(out))
        stack.enter_context(contextlib.redirect_stderr(err))
        try: code=native_index_census.main()
        except SystemExit as exc: code=("SystemExit",exc.code)
    return code,out.getvalue(),err.getvalue()


class NativeCensusLaunchTests(unittest.TestCase):
    # Run 46319886949: GitHub rendered the workflow_dispatch number input as
    # "834.0"; argparse int() rejected it before any census code ran and the
    # only explanation went to the private stderr log.
    def test_dispatch_rendered_number_reaches_preflight(self):
        for rendered in ("834.0","834","20","20.0","1.00"):
            with self.subTest(rendered=rendered):
                code,out,_=run_main(rendered)
                self.assertEqual(code,2)
                self.assertEqual(out.strip(),"CENSUS-PREFLIGHT authorization")

    def test_batch_limit_accepts_only_integral_decimal(self):
        self.assertEqual(native_index_census.batch_limit("834.0"),834)
        self.assertEqual(native_index_census.batch_limit("20"),20)
        for bad in ("834.5","8.34e2","1e3","-1","+5"," 20","20 ","0x10","","inf","nan","0","00","012","１２"):
            with self.subTest(bad=bad):
                with self.assertRaises(ValueError):
                    native_index_census.batch_limit(bad)

    def test_argument_refusal_is_public_and_sanitized(self):
        for value,expected in (("834.5","CENSUS-PREFLIGHT argument:--max-new"),(None,"CENSUS-PREFLIGHT arguments")):
            with self.subTest(value=value):
                code,out,_=run_main(value)
                self.assertEqual(code,2)
                self.assertEqual(out.strip(),expected)

    def test_unexpected_failure_is_public_and_sanitized(self):
        def explode(_):
            raise AttributeError("D:/private/path https://secret")
        code,out,err=run_main("20",explode)
        self.assertEqual(code,2)
        self.assertEqual(out.strip(),"CENSUS-PREFLIGHT unexpected:AttributeError")
        self.assertIn("AttributeError",err)


SCHEMA=Path(__file__).resolve().parent/"catalog_schema.sql"
ZIP_RECORD=json.dumps({"format":"zip","inventory":[{"path":"01.flac","kind":"audio_candidate",
    "zip_header_offset":0,"zip_method":8,"encrypted":False}]})


class StubPublisher:
    """Stands in for the native worker over the real catalog schema.

    Contract stub only: exercises the runner's checkpoint, pause, breaker and
    projection logic, not native HTTP or catalog semantics.
    """
    def __init__(self, script):
        self.script=script
        self.calls=[]

    def __call__(self, worker, host_zlib=None):
        return self

    def connect(self, db):
        return contextlib.closing(sqlite3.connect(db))

    def request(self, db, op, **kw):
        self.calls.append((op,kw.get("ids")))
        if op=="initialize":
            with self.connect(db) as con:
                con.executescript(SCHEMA.read_text()); con.execute("PRAGMA user_version=2"); con.commit()
            return {}
        if op=="site_resource":
            return {"status":404}
        if op=="catalog_post_attempts":
            return []
        if op=="catalog_index_dispatch":
            ident=kw["ids"][0]
            kind,destination,host=self.script(ident)
            error={"fail":"Unexpected private failure detail","site-403":"DoujinStyle release returned HTTP 403"}.get(kind)
            event={"id":ident,"error":error,"had_observation":kind=="ok","offers":[],"diagnostics":{"stage":"release-get","http":[]}}
            archives=[]
            with self.connect(db) as con:
                con.execute("UPDATE releases SET offer_checked=1,offer_error=? WHERE id=?",(error,ident))
                if kind=="ok":
                    con.execute("INSERT OR IGNORE INTO copies(destination,share_url,host,offer) VALUES(?,?,?,?)",
                        (destination,"https://"+host+"/file/x",host,"doujinstyle"))
                    copy=con.execute("SELECT id FROM copies WHERE destination=?",(destination,)).fetchone()[0]
                    con.execute("INSERT INTO release_copies VALUES(?,?,?,?,?,1)",(ident,copy,"doujinstyle",1,1))
                    event["offers"]=[["doujinstyle",{"host":host},"https://"+host+"/file/x"]]
                    archives.append({"id":copy,"release_id":ident})
                con.commit()
            return {"events":[event],"archives":archives}
        if op=="catalog_archive_dispatch":
            copy=kw["jobs"][0]["id"]
            with self.connect(db) as con:
                con.execute("UPDATE copies SET archive=?,archive_checked=1 WHERE id=?",(ZIP_RECORD,copy)); con.commit()
            return {"events":[{"id":copy,"error":None}]}
        raise AssertionError(op)

    def close(self):
        pass


class NativeCensusExecuteTests(unittest.TestCase):
    # End-to-end runner control flow (r356 diagnostics, breaker and r359
    # resume) offline. The live path has not executed since r353.
    def setUp(self):
        self.tmp=Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree,self.tmp,True)
        self.worker=self.tmp/"worker.exe"; self.worker.write_bytes(b"worker")
        self.zlib=self.tmp/"zlib1.dll"; self.zlib.write_bytes(b"zlib")
        self.ids=json.loads(native_index_census.COHORT.read_text())["release_ids"]
        prior_copy=sha256(b"https://mega.nz/file/prior").hexdigest()
        rows=[{"id":i,"offer_status":"observed","acquisition_outcome":"observed","copies":
               [{"copy_sha256":prior_copy,"host":"mega.nz","archive":"zip","inspection_status":"observed","members":[]}] if n==0 else []}
              for n,i in enumerate(self.ids[:166])]
        self.prior=self.receipt({"run_id":"777","status":"partial","launch_mode":"manual-main-v1","cohort":self.ids,
            "circuit_breaker":{"open":False},"census":{"unresolved_post_count":0},"quarantined_release_ids":[2472],
            "paused_providers":{"mediafire.com":{"reason":"http-403"}},"cumulative":{"releases":rows}},"prior")

    def receipt(self, value, name):
        path=self.tmp/name/"report.json"
        path.parent.mkdir()
        path.write_text(json.dumps(value),encoding="utf-8")
        return path

    def run_census(self, prior, prior_run, script, max_new, run_id):
        stub=StubPublisher(script)
        out=self.tmp/("out-"+run_id)/"report.json"
        argv=["native_index_census","--worker",str(self.worker),"--zlib",str(self.zlib),
              "--scratch",str(self.tmp/("scratch-"+run_id)),"--output",str(out),"--prior",str(prior),
              "--worker-sha256",sha256(b"worker").hexdigest(),"--prior-run",prior_run,
              "--prior-sha256",sha256(prior.read_bytes()).hexdigest(),"--max-new",max_new]
        identity=subprocess.CompletedProcess([],0,stdout=b"a\nb\ncommit=c0ffee\n")
        stdout=io.StringIO()
        with mock.patch("sys.argv",argv), mock.patch.dict(os.environ,{"GITHUB_SHA":"c0ffee","GITHUB_RUN_ID":run_id}), \
             mock.patch.object(native_index_census,"authorized",lambda:True), \
             mock.patch.object(native_index_census,"ReferencePublisher",stub), \
             mock.patch.object(native_index_census.subprocess,"run",lambda *a,**k:identity), \
             mock.patch.object(native_index_census.time,"sleep",lambda s:None), \
             contextlib.redirect_stdout(stdout), warnings.catch_warnings(record=True) as caught:
            warnings.simplefilter("always",ResourceWarning)
            code=native_index_census.main()
            gc.collect()
        # Windows keeps the catalog file open until a leaked handle is collected.
        self.assertEqual([str(w.message) for w in caught if w.category is ResourceWarning],[])
        dispatched=[ids[0] for op,ids in stub.calls if op=="catalog_index_dispatch"]
        archived=sum(op=="catalog_archive_dispatch" for op,_ in stub.calls)
        return code,json.loads(out.read_text(encoding="utf-8")),dispatched,archived,stdout.getvalue()

    def test_clean_continuation_defers_paused_and_prior_copies_then_chains(self):
        new=self.ids[166:169]
        plan={new[0]:("ok","https://mega.nz/file/new","mega.nz"),
              new[1]:("ok","https://www.mediafire.com/file/new","mediafire.com"),
              new[2]:("ok","https://mega.nz/file/prior","mega.nz")}
        code,report,dispatched,archived,stdout=self.run_census(self.prior,"777",plan.__getitem__,"3.0","888")
        self.assertEqual(code,0,stdout)
        self.assertEqual(report["status"],"partial")
        self.assertEqual(dispatched,new)
        self.assertEqual(archived,1)
        self.assertEqual(sorted(report["deferred_copies"].values()),["prior-copy-no-replay","provider-paused"])
        self.assertEqual(report["cumulative"]["release_status"],{"observed":169,"not-run":831})
        self.assertEqual(report["cumulative"]["distinct_copies"],3)
        self.assertEqual(report["circuit_breaker"]["open"],False)
        self.assertIn("CENSUS-PROGRESS",stdout)
        # Chain: the new receipt is itself a valid checkpoint; nothing replays.
        chained=self.receipt(report,"chained")
        nxt=self.ids[169:171]
        code,report,dispatched,_,stdout=self.run_census(chained,"888",
            lambda i:("ok","https://mega.nz/file/%d"%i,"mega.nz"),"2","999")
        self.assertEqual(code,0,stdout)
        self.assertEqual(dispatched,nxt)
        self.assertEqual(report["cumulative"]["release_status"],{"observed":171,"not-run":829})

    def test_consecutive_acquisition_failures_open_breaker(self):
        code,report,dispatched,_,stdout=self.run_census(self.prior,"777",lambda i:("fail",None,None),"20","888")
        self.assertEqual(code,2,stdout)
        self.assertEqual(report["status"],"circuit-open")
        self.assertEqual(dispatched,self.ids[166:169])
        self.assertEqual(report["acquisition_outcomes"]["acquisition-failed"],3)
        self.assertNotIn("private failure detail",json.dumps(report))
        with self.assertRaises(ValueError):
            resume_prefix(report,self.ids,"888",sha256(b"x").hexdigest())

    def test_windowed_acquisition_failures_open_breaker(self):
        pattern=dict(zip(self.ids[166:176],["fail","fail","ok","fail","fail","ok","fail","ok","ok","ok"]))
        code,report,dispatched,_,_=self.run_census(self.prior,"777",
            lambda i:(pattern[i],"https://mega.nz/file/%d"%i,"mega.nz"),"20","888")
        self.assertEqual(code,2)
        self.assertEqual(report["status"],"circuit-open")
        # The 5/10 rule is evaluated only on a full window (r356 contract).
        self.assertEqual(dispatched,self.ids[166:176])
        self.assertEqual(report["circuit_breaker"]["window_failures"],5)

    def test_site_denial_stops_immediately(self):
        code,report,dispatched,_,_=self.run_census(self.prior,"777",lambda i:("site-403",None,None),"20","888")
        self.assertEqual(code,2)
        self.assertEqual(report["status"],"paused")
        self.assertEqual(dispatched,self.ids[166:167])


class NativeCensusPauseTests(unittest.TestCase):
    def test_manual_authorization(self):
        env={"GITHUB_ACTIONS":"true","RUNNER_ENVIRONMENT":"github-hosted",
             "GITHUB_REPOSITORY":"bgonz808/foo_doujinstyle","GITHUB_ACTOR":"bgonz808",
             "GITHUB_EVENT_NAME":"workflow_dispatch","GITHUB_REF":"refs/heads/main",
             "GITHUB_RUN_ATTEMPT":"1","DOUJIN_CENSUS_APPROVED":"1"}
        self.assertTrue(authorized(env,"win32"))
        for key in env:
            with self.subTest(key=key):
                self.assertFalse(authorized({**env,key:"wrong"},"win32"))
        self.assertFalse(authorized(env,"linux"))

    def test_manual_checkpoint_prefix(self):
        ids=list(range(1,1001))
        rows=[{"id":i,"offer_status":"observed" if i<=186 else "not-run",
               "acquisition_outcome":"observed","copies":[]} for i in ids]
        previous={"run_id":"1234","cohort":ids,"status":"partial","launch_mode":"manual-main-v1",
                  "circuit_breaker":{"open":False},"census":{"unresolved_post_count":0},
                  "paused_providers":{"mediafire.com":{}},"cumulative":{"releases":rows}}
        prior,pauses=resume_prefix(previous,ids,"1234","a"*64)
        self.assertEqual(len(prior),186)
        self.assertIn("mediafire.com",pauses)
        for change in ({"status":"circuit-open"},{"circuit_breaker":{"open":True}},
                       {"census":{"unresolved_post_count":1}},{"paused_providers":{}}):
            with self.assertRaises(ValueError):
                resume_prefix({**previous,**change},ids,"1234","a"*64)
        with self.assertRaises(ValueError):
            resume_prefix(previous,ids,"1235","a"*64)

    def test_pause(self):
        for code in (401,403,429,503):
            self.assertTrue(should_pause({"events":[{"error":f"DoujinStyle release returned HTTP {code}"}]}))
        self.assertTrue(should_pause({"rate_limited":True}))
        self.assertFalse(should_pause({"events":[{"error":"No download offer was found"}]}))

    def test_cumulative(self):
        def r(i,status,copies): return {"id":i,"offer_status":status,"copies":copies}
        c={"copy_sha256":"a"*64,"host":"artist.bandcamp.com","archive":"unknown","inspection_status":"not-run","members":[]}
        out=combine([r(1,"observed",[c])],[r(2,"observed",[c]),r(3,"not-run",[])],[1,2,3])
        self.assertEqual(out["distinct_copies"],1)
        self.assertEqual(out["hosts"],[{"host":"bandcamp.com","copies":1,"releases":2}])
        with self.assertRaises(ValueError):
            combine([r(1,"observed",[c])],[r(1,"observed",[c])],[1])
        self.assertEqual(failure_class("The download form did not return a host redirect"),"missing-redirect")

    def test_diagnostics(self):
        self.assertEqual(failure_detail("MediaFire archive range returned HTTP 416; response body skipped","archives")["http_status"],416)
        self.assertEqual(failure_detail("MEGA download quota reached","archives")["reason"],"quota")
        self.assertEqual(failure_detail("Native archive ZIP member exceeds 32-bit inflate limit","archives")["reason"],"zip-member-size-limit")
        self.assertEqual(url_subtype("https://mega.nz/folder/abc#secret","mega.nz"),"mega-folder")
        self.assertEqual(url_subtype("https://artist.bandcamp.com/album/secret","artist.bandcamp.com"),"bandcamp-album")
        value=safe_form_diagnostics({"offer_diagnostics":[{"slot":1,"stage":"redirect","http_status":302,"redirect_shape":"http","location":"https://secret"}]})
        self.assertEqual(value[0]["redirect_shape"],"http")
        self.assertNotIn("secret",str(value))

    def test_provider_isolation(self):
        denied={"events":[{"error":"MediaFire archive link resolution failed: HTTP 403"}]}
        self.assertTrue(provider_stop(denied))
        self.assertTrue(provider_stop({"events":[{"error":"MEGA download quota reached"}]}))
        self.assertFalse(provider_stop({"events":[{"error":"Native archive ZIP member exceeds 32-bit inflate limit"}]}))
        self.assertEqual(archive_defer_reason("mediafire.com","a",{"mediafire.com":{}},set()),"provider-paused")
        self.assertIsNone(archive_defer_reason("mega.nz","b",{"mediafire.com":{}},set()))
        self.assertEqual(archive_defer_reason("mega.nz","b",{},{"b"}),"prior-copy-no-replay")

    def test_systemic_failure_breaker(self):
        b=CircuitBreaker()
        for i in range(3):
            event={"error":"unexpected private detail","had_observation":False}
            detail=event_diagnostic(event,"offers")
            self.assertNotIn("private detail",str(detail))
            self.assertEqual(acquisition_outcome(event,detail),"acquisition-failed")
            self.assertEqual(b.record("acquisition-failed"),i==2)
        self.assertTrue(b.record("observed"))
        c=CircuitBreaker()
        for i in range(10):
            self.assertEqual(c.record("acquisition-failed" if i%2==0 else "observed"),i==9)
        d=CircuitBreaker()
        for _ in range(1000): self.assertFalse(d.record("observed-no-offer"))

    def test_native_status_hops(self):
        event={"error":"Unexpected catalog request destination","diagnostics":{"stage":"release-get","http":[{"method":"GET","http_status":302,"stage":"complete","url":"private"},{"method":"GET","http_status":403,"stage":"complete"}]}}
        detail=event_diagnostic(event,"offers")
        self.assertEqual(detail["http_status"],403)
        self.assertEqual(detail["native_stage"],"release-get")
        self.assertNotIn("private",str(detail))
        self.assertTrue(should_pause({"events":[event]}))
        negative={"error":"No download offer was found","had_observation":True,"diagnostics":{"stage":"form-discovery","http":[{"method":"GET","http_status":200,"stage":"complete"}]}}
        self.assertEqual(acquisition_outcome(negative,event_diagnostic(negative,"offers")),"observed-no-offer")
