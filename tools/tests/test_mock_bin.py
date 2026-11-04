import http.client
import json
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import mock_bin  # noqa: E402


def serve(**kw):
    srv = mock_bin.make_server("127.0.0.1", 0, **kw)
    import threading
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def stop(srv):
    srv.smartbin.shutdown()
    srv.shutdown()
    srv.server_close()


def read_part(f):
    line = f.readline()
    assert line.strip() == b"--smartbinframe", line
    hdr = {}
    while True:
        l = f.readline().strip()
        if not l:
            break
        k, v = l.decode().split(":", 1)
        hdr[k.strip()] = v.strip()
    data = f.read(int(hdr["Content-Length"]))
    assert f.read(2) == b"\r\n"
    return hdr, data


class Base(unittest.TestCase):
    kw = {}

    def setUp(self):
        self.srv = serve(fps=50, **self.kw)
        self.port = self.srv.server_address[1]

    def tearDown(self):
        stop(self.srv)

    def conn(self):
        return http.client.HTTPConnection("127.0.0.1", self.port, timeout=5)

    def get(self, path):
        c = self.conn()
        c.request("GET", path)
        r = c.getresponse()
        body = r.read()
        c.close()
        return r, body

    def status(self):
        return json.loads(self.get("/api/status")[1])


class TestMock(Base):
    def test_index(self):
        r, body = self.get("/")
        self.assertEqual(r.status, 200)
        self.assertEqual(r.getheader("Content-Type"), "text/html; charset=utf-8")
        self.assertIn(b"<html", body.lower())

    def test_status_fields(self):
        r, body = self.get("/api/status")
        self.assertEqual(r.getheader("Content-Type"), "application/json")
        self.assertEqual(r.getheader("Cache-Control"), "no-store")
        s = json.loads(body)
        spec = {
            "device": {"name": str, "fw_version": str, "idf_version": str,
                       "chip": str, "uptime_s": int, "free_heap": int},
            "wifi": {"mode": str, "ssid": str, "ip": str, "rssi": int},
            "camera": {"model": str, "ok": bool, "width": int, "height": int,
                       "fps": (int, float), "frames": int, "dropped": int,
                       "last_frame_bytes": int},
            "stream": {"clients": int, "max_clients": int},
            "se": {"enabled": bool, "present": bool, "i2c_addr": str,
                   "revision": str, "serial": str, "config_locked": bool,
                   "data_locked": bool, "variant": str},
        }
        for sec, fields in spec.items():
            for k, t in fields.items():
                self.assertIn(k, s[sec], f"{sec}.{k}")
                self.assertIsInstance(s[sec][k], t, f"{sec}.{k}")
        self.assertIn("error", s["camera"])
        self.assertIsNone(s["camera"]["error"])

    def test_stream_parts(self):
        c = self.conn()
        c.request("GET", "/stream")
        r = c.getresponse()
        self.assertEqual(r.status, 200)
        self.assertEqual(r.getheader("Content-Type"),
                         "multipart/x-mixed-replace; boundary=smartbinframe")
        self.assertEqual(r.getheader("Cache-Control"), "no-store")
        seqs = []
        for _ in range(4):
            hdr, data = read_part(r)
            self.assertEqual(hdr["Content-Type"], "image/jpeg")
            self.assertEqual(int(hdr["Content-Length"]), len(data))
            self.assertEqual(data[:2], b"\xff\xd8")
            self.assertEqual(data[-2:], b"\xff\xd9")
            int(hdr["X-Timestamp-Us"])
            seqs.append(int(hdr["X-Frame-Seq"]))
        self.assertEqual(seqs, sorted(set(seqs)))
        self.assertEqual(len(seqs), 4)
        c.close()
        s = self.status()
        self.assertGreaterEqual(s["camera"]["frames"], seqs[-1])

    def test_capture(self):
        import time
        time.sleep(0.2)
        r, body = self.get("/capture")
        self.assertEqual(r.status, 200)
        self.assertEqual(r.getheader("Content-Type"), "image/jpeg")
        self.assertEqual(r.getheader("Cache-Control"), "no-store")
        self.assertEqual(body[:2], b"\xff\xd8")

    def test_404(self):
        self.assertEqual(self.get("/nope")[0].status, 404)


class TestCap(Base):
    kw = {"max_clients": 1}

    def test_over_cap(self):
        c1 = self.conn()
        c1.request("GET", "/stream")
        r1 = c1.getresponse()
        read_part(r1)
        self.assertEqual(self.status()["stream"]["clients"], 1)
        c2 = self.conn()
        c2.request("GET", "/stream")
        r2 = c2.getresponse()
        self.assertEqual(r2.status, 503)
        self.assertEqual(r2.getheader("Retry-After"), "2")
        self.assertIn(b"viewer limit reached", r2.read())
        c2.close()
        c1.close()


class TestCameraError(Base):
    kw = {"camera_error": True}

    def test_error(self):
        for p in ("/stream", "/capture"):
            self.assertEqual(self.get(p)[0].status, 503, p)
        cam = self.status()["camera"]
        self.assertFalse(cam["ok"])
        self.assertIsInstance(cam["error"], str)


class TestNoSe(Base):
    kw = {"se": False}

    def test_no_se(self):
        self.assertIs(self.status()["se"]["enabled"], False)


class TestPageScript(unittest.TestCase):
    def test_node_check(self):
        node = shutil.which("node")
        if not node:
            self.skipTest("node not installed")
        html = mock_bin.INDEX.read_text()
        a = html.index("<script>") + 8
        js = html[a:html.index("</script>", a)]
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "page.js"
            p.write_text(js)
            r = subprocess.run([node, "--check", str(p)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)


if __name__ == "__main__":
    unittest.main()
