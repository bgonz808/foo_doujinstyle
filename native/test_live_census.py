import unittest
from e2e.host.live_census import robots_allowed

class LiveCensusPolicy(unittest.TestCase):
    def test_policy(self):
        def r(text): return {"status":200,"body":text.encode().hex()}
        self.assertTrue(robots_allowed(r("User-agent: *\nDisallow: /private"),[1]))
        self.assertFalse(robots_allowed(r("User-agent: *\nDisallow: /"),[1]))
        self.assertFalse(robots_allowed(r("User-agent: *\nCrawl-delay: 10"),[1]))
        self.assertFalse(robots_allowed(r("User-agent: *\nDisallow: /*?foo"),[1]))
        self.assertFalse(robots_allowed({"status":429},[1]))
        self.assertTrue(robots_allowed({"status":404},[1]))
