import unittest
from e2e.host.live_census import robots_allowed, robots_decision

class LiveCensusPolicy(unittest.TestCase):
    def test_policy(self):
        def r(text): return {"status":200,"body":text.encode().hex()}
        self.assertTrue(robots_allowed(r("User-agent: *\nDisallow: /private"),[1]))
        self.assertFalse(robots_allowed(r("User-agent: *\nDisallow: /"),[1]))
        self.assertTrue(robots_allowed(r("User-agent: *\nCrawl-delay: 10"),[1]))
        self.assertFalse(robots_allowed(r("User-agent: *\nDisallow: /*?foo"),[1]))
        self.assertFalse(robots_allowed({"status":429},[1]))
        self.assertTrue(robots_allowed({"status":404},[1]))

    def test_policy_diagnostics(self):
        def r(text): return {"status":200,"body":text.encode().hex()}
        x=robots_decision(r("User-agent: *\nDisallow: /"),[1,2])
        self.assertEqual(x["reason"],"paths-disallowed")
        self.assertEqual(x["blocked_paths"],2)
        self.assertEqual(robots_decision({"status":403},[1])["reason"],"http-access-denied")
        self.assertEqual(robots_decision({"status":429},[1])["reason"],"http-rate-limit")
        self.assertEqual(robots_decision({"status":302},[1])["reason"],"http-unavailable")
        x=robots_decision(r("User-agent: *\nDisallow: /*?foo\nCrawl-delay: 10"),[1])
        self.assertEqual(x["reason"],"unsupported-policy-directives")
        self.assertEqual(x["pattern_rules"],1)
        self.assertEqual(x["delay_directives"],1)
        self.assertFalse(x["allowed"])
        self.assertNotIn("Disallow",str(x))
        self.assertFalse(robots_allowed(r("<html>access denied</html>"),[1]))

    def test_delay_conservative_max(self):
        r=lambda text:{"status":200,"body":text.encode().hex()}
        x=robots_decision(r("User-agent: *\nCrawl-delay: 2.5\n\nUser-agent: other\nCrawl-delay: 10"),[1])
        self.assertTrue(x["allowed"])
        self.assertEqual(x["crawl_delay_seconds"],10)
        self.assertFalse(robots_allowed(r("User-agent: *\nCrawl-delay: 120"),[1]))
        self.assertFalse(robots_allowed(r("User-agent: *\nCrawl-delay: nonsense"),[1]))
        self.assertFalse(robots_allowed(r("User-agent: *\nDisallow: /\nCrawl-delay: 2"),[1]))
