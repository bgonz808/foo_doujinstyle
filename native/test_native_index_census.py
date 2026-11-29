import unittest
from e2e.host.native_index_census import should_pause, combine, failure_class, failure_detail, url_subtype, safe_form_diagnostics, archive_defer_reason, provider_stop

class NativeCensusPauseTests(unittest.TestCase):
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
