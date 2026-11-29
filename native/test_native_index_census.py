import unittest
from e2e.host.native_index_census import should_pause

class NativeCensusPauseTests(unittest.TestCase):
    def test_pause(self):
        for code in (401,403,429,503):
            self.assertTrue(should_pause({"events":[{"error":f"DoujinStyle release returned HTTP {code}"}]}))
        self.assertTrue(should_pause({"rate_limited":True}))
        self.assertFalse(should_pause({"events":[{"error":"No download offer was found"}]}))
