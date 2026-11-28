import unittest
from tools.catalog_census_run import receipt


class CensusOperatorReceiptTests(unittest.TestCase):
    def row(self):
        return {"status":"observed","campaign":{"blocked":False,"steps":1,"requests_charged":2,"bytes_charged":123},
                "job":{"phase":"offers","family":"site","target":1,"release_id":1,"step_id":1,"secret":"private"},
                "transport":{"requests":2,"request_body_bytes":23,"response_body_bytes":100,"secret":"private"},
                "url":"https://private.invalid/secret"}
    def test_private_projection(self):
        x=receipt(self.row())
        self.assertNotIn("secret",str(x))
        self.assertNotIn("private",str(x))
        self.assertEqual(x["transport"]["requests"],2)
    def test_overbudget_and_pause_fail_closed(self):
        x=self.row()
        x["transport"]["requests"]=25
        with self.assertRaisesRegex(ValueError,"exceeded reservation"): receipt(x)
        x=self.row();x["campaign"]["blocked"]=True
        with self.assertRaisesRegex(ValueError,"pause state"): receipt(x)
        x["status"]="paused"
        self.assertEqual(receipt(x)["status"],"paused")
