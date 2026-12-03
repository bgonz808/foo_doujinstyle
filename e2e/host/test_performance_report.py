import unittest
from copy import deepcopy
from e2e.host.performance_report import compare,ratio,gate,sign_test_p

IDENTITY=("host_sha256","foobar_version","playback_method","cache_state","output_backend","execution_environment")
POLICY={"pairs":5,"alpha":0.05,"max_ratio":1.5,"min_abs_ns":5_000_000,
        "arms":["fixture-zip-store","fixture-zip-deflate"],
        "metrics":["first_pcm_sdk_ns","seek_1.sdk_to_matched_pcm_ns"],
        "positive_controls":[["fixture-zip-store","fixture-zip-store-delay20"]]}
NOISE=(1.00,1.07,0.94,1.12,0.97,1.03,0.91)

def arm(run,first,seek):
    return {"run_id":run,"first_pcm_intent_ns":first+1,"first_pcm_sdk_ns":first,
            "total":{"body_bytes":100,"request_count":2},"phases":{"play_to_pcm":{"body_bytes":50,"request_count":1}},
            "seeks":[{"sdk_to_matched_pcm_ns":seek,"intent_to_matched_pcm_ns":seek+1}],"normalized":{}}

def extracted(tag,i,package,slow=None,control_delay=60_000_000):
    n=NOISE[i%len(NOISE)]
    arms={"fixture-zip-store":arm(f"{tag}{i}a",int(30e6*n),int(20e6*n)),
          "fixture-zip-deflate":arm(f"{tag}{i}b",int(27e6*n),int(60e6*n)),
          "fixture-zip-store-delay20":arm(f"{tag}{i}c",int(30e6*n)+control_delay,int(40e6*n))}
    if slow: arms[slow]["first_pcm_sdk_ns"]*=3
    return {"schema_version":1,"protocol":"p","fixtures":{"audio_sha256":"same"},"archive_template_inventory":[],
            "status":"passed","identity":{**{k:"same" for k in IDENTITY},"component_sha256":package},
            "build":{"package_sha256":package},"arms":arms}

def groups(k=5,slow=None,control_delay=60_000_000):
    return ([extracted("b",i,"A",control_delay=control_delay) for i in range(k)],
            [extracted("c",i,"B",slow,control_delay) for i in range(k)])


class RegressionGateTests(unittest.TestCase):
    def test_exact_sign_tail(self):
        self.assertEqual(sign_test_p(5,5),1/32)
        self.assertEqual(sign_test_p(0,7),1.0)
        self.assertEqual(sign_test_p(6,7),8/128)

    def test_equivalent_builds_pass(self):
        out=gate(*groups(7),{**POLICY,"pairs":7})
        self.assertEqual(out["status"],"pass")
        self.assertFalse(any(c["regression"] for c in out["cells"]))
        self.assertTrue(all(c["detected"] for c in out["positive_controls"]))

    def test_threefold_startup_regression_is_attributed(self):
        out=gate(*groups(7,slow="fixture-zip-deflate"),{**POLICY,"pairs":7})
        self.assertEqual(out["status"],"regression")
        flagged=[(c["arm"],c["metric"]) for c in out["cells"] if c["regression"]]
        self.assertEqual(flagged,[("fixture-zip-deflate","first_pcm_sdk_ns")])

    def test_underpowered_sample_is_inconclusive_not_pass(self):
        # Four tests at alpha .05 need 0.5**K <= .0125: K=5 can never reject.
        out=gate(*groups(5,slow="fixture-zip-deflate"),POLICY)
        self.assertEqual(out["status"],"inconclusive")
        self.assertFalse(out["detectable"])

    def test_missing_samples_keep_denominator(self):
        b,c=groups(7)
        out=gate(b,c[:6],{**POLICY,"pairs":7})
        self.assertEqual(out["status"],"incomplete")
        self.assertEqual((out["planned_pairs"],out["baseline_samples"],out["candidate_samples"]),(7,7,6))

    def test_insensitive_host_fails_positive_control(self):
        out=gate(*groups(7,control_delay=0),{**POLICY,"pairs":7})
        self.assertEqual(out["status"],"insensitive")

    def test_mixed_builds_and_repeated_runs_refused(self):
        b,c=groups(7)
        c[3]["build"]["package_sha256"]="other"
        with self.assertRaises(ValueError): gate(b,c,{**POLICY,"pairs":7})
        b,c=groups(7)
        c[2]["arms"]["fixture-zip-store"]["run_id"]=b[2]["arms"]["fixture-zip-store"]["run_id"]
        with self.assertRaises(ValueError): gate(b,c,{**POLICY,"pairs":7})
        b,c=groups(7)
        c[0]["fixtures"]["audio_sha256"]="different"
        with self.assertRaises(ValueError): gate(b,c,{**POLICY,"pairs":7})


class PerformanceReportTests(unittest.TestCase):
    def test_zero_denominator_and_missing(self):
        self.assertIsNone(ratio(5,0))
        self.assertIsNone(ratio(None,3))
        self.assertEqual(ratio(0,3),0)
    def test_comparison_preserves_counts_and_unmeasured_ratios(self):
        arm={"first_pcm_intent_ns":20,"first_pcm_sdk_ns":10,"total":{"body_bytes":100,"request_count":2},
             "phases":{"play_to_pcm":{"body_bytes":50,"request_count":1}},
             "seeks":[{"sdk_to_matched_pcm_ns":3,"intent_to_matched_pcm_ns":4}],
             "normalized":{"body_amplification":None}}
        a={"schema_version":1,"protocol":"p","fixtures":{"audio_sha256":"same"},
           "archive_template_inventory":[],"status":"passed","build":{"version":"1"},
           "identity":{k:"same" for k in ("host_sha256","foobar_version","playback_method","cache_state","output_backend","execution_environment")},
           "arms":{"test":arm}}
        b=deepcopy(a);b["arms"]["test"]["total"]["request_count"]=3
        c=compare(a,b)
        self.assertEqual(c["arms"]["test"]["total.request_count"]["delta"],1)
        self.assertEqual(c["arms"]["test"]["total.request_count"]["ratio"],1.5)
        self.assertFalse(c["statistical_regression_qualified"])
        b["fixtures"]["audio_sha256"]="different"
        with self.assertRaises(ValueError):compare(a,b)
