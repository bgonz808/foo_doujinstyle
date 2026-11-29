import unittest
from e2e.host.native_index_census import should_pause, combine, failure_class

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
