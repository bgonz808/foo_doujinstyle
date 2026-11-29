import unittest
from e2e.host.native_index_census import authorized, resume_prefix
from e2e.host.native_index_census import should_pause, combine, failure_class, failure_detail, url_subtype, safe_form_diagnostics, archive_defer_reason, provider_stop, event_diagnostic, acquisition_outcome, CircuitBreaker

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
