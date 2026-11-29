"""Receiving-server WinHTTP URL regression; standard library only."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
import subprocess
import threading
import unittest


class WireTargetHandler(BaseHTTPRequestHandler):
    target = "/file/fixture/Album+%5Brmz-015%EF%BC%8F6%5D.rar/file/"
    query = "?action=check&dkey=one&r=504&dkey=two&x=%2f&y=%252F&z=a+b"

    def do_GET(self):
        self.server.observed.append((self.path, self.headers.get("Cookie")))
        if self.path == "/start":
            self.send_response(302)
            self.send_header("Location", self.target + self.query)
            self.send_header("Set-Cookie", "fixture=redirect; Path=/")
        elif self.path == self.target + self.query:
            self.send_response(302)
            self.send_header("Location", "?again=%2B&key=a&key=b")
        elif self.path == self.target + "?again=%2B&key=a&key=b":
            self.send_response(200)
            self.end_headers()
            self.wfile.write(b'{"wire":"ok"}')
            return
        else:
            self.send_response(403)
        self.end_headers()

    def log_message(self, *_):
        pass


class WinHttpWireTargetTests(unittest.TestCase):
    @unittest.skipUnless(os.getenv("DOUJINSTYLE_TEST_SITE_SESSION"), "Set the compiled Windows offer fixture")
    def test_exact_wire_path_query_and_redirect_cookie(self):
        with ThreadingHTTPServer(("127.0.0.1", 0), WireTargetHandler) as server:
            server.observed = []
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                executable = os.environ["DOUJINSTYLE_TEST_SITE_SESSION"]
                wine = os.getenv("DOUJINSTYLE_TEST_WINE")
                command = ([wine] if wine else []) + [executable, "--wire-url",
                    f"http://127.0.0.1:{server.server_port}/start"]
                run = subprocess.run(command, capture_output=True, encoding="utf-8", timeout=30)
                self.assertEqual(run.returncode, 0, run.stderr)
                self.assertEqual(json.loads(run.stdout), {"wire":"ok"})
                self.assertEqual(server.observed, [
                    ("/start", None),
                    (WireTargetHandler.target + WireTargetHandler.query, "fixture=redirect"),
                    (WireTargetHandler.target + "?again=%2B&key=a&key=b", "fixture=redirect"),
                ])
            finally:
                server.shutdown()
                thread.join()

if __name__ == "__main__":
    # Explicit qualification entry point: a skipped or undiscovered test is a failure.
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(WinHttpWireTargetTests)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    if not result.wasSuccessful() or result.testsRun != 1 or result.skipped:
        raise SystemExit(1)
