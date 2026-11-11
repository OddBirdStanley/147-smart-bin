import http.client
import json
import re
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
        }
        for sec, fields in spec.items():
            for k, t in fields.items():
                self.assertIn(k, s[sec], f"{sec}.{k}")
                self.assertIsInstance(s[sec][k], t, f"{sec}.{k}")
        self.assertIn("error", s["camera"])
        self.assertIsNone(s["camera"]["error"])
        # Default matches the firmware default: built without the SE.
        self.assertEqual(s["se"], {"enabled": False})
        # Extras the firmware also sends.
        for k in ("min_free_heap", "largest_free_block"):
            self.assertIsInstance(s["device"][k], int, k)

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
        self.assertGreater(int(r.getheader("X-Frame-Seq")), 0)
        self.assertGreater(int(r.getheader("X-Timestamp-Us")), 0)
        self.assertEqual(int(r.getheader("Content-Length")), len(body))

    def test_camera_error_mid_stream(self):
        c = self.conn()
        c.request("GET", "/stream")
        r = c.getresponse()
        read_part(r)
        self.srv.smartbin.set_camera_error(True)
        # Parts already in flight may follow; then the closing delimiter.
        for _ in range(100):
            line = r.fp.readline()
            if line.startswith(b"--smartbinframe--"):
                break
            if line.strip() == b"--smartbinframe":
                hdr = {}
                while True:
                    h = r.fp.readline().strip()
                    if not h:
                        break
                    k, v = h.decode().split(":", 1)
                    hdr[k.strip()] = v.strip()
                r.fp.read(int(hdr["Content-Length"]) + 2)
        else:
            self.fail("no closing delimiter")
        self.assertEqual(line, b"--smartbinframe--\r\n")
        c.close()
        r2, body = self.get("/stream")
        self.assertEqual((r2.status, body), (503, b"camera error"))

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
        self.assertEqual(r2.getheader("Content-Type"), "text/plain")
        self.assertEqual(r2.read(), b"viewer limit reached")
        c2.close()
        c1.close()


class TestCameraError(Base):
    kw = {"camera_error": True}

    def test_error(self):
        for p in ("/stream", "/capture"):
            r, body = self.get(p)
            self.assertEqual(r.status, 503, p)
            self.assertEqual(body, b"camera error", p)
            self.assertEqual(r.getheader("Content-Type"), "text/plain", p)
            # The firmware sends Retry-After only with the viewer limit.
            self.assertIsNone(r.getheader("Retry-After"), p)
        cam = self.status()["camera"]
        self.assertFalse(cam["ok"])
        self.assertIsInstance(cam["error"], str)


class TestStarting(Base):
    kw = {"start_delay": 60}

    def test_starting(self):
        r, body = self.get("/capture")
        self.assertEqual((r.status, body), (503, b"no frame yet"))
        self.assertIsNone(r.getheader("Retry-After"))
        cam = self.status()["camera"]
        self.assertIs(cam["ok"], False)
        self.assertEqual(cam["error"], "starting")
        self.assertEqual(cam["frames"], 0)


class TestNoSe(Base):
    kw = {"se": False}

    def test_no_se(self):
        self.assertEqual(self.status()["se"], {"enabled": False})


class TestSeAbsent(Base):
    kw = {"se": "absent"}

    def test_se_absent(self):
        se = self.status()["se"]
        self.assertIs(se["enabled"], True)
        self.assertIs(se["present"], False)
        for k in ("i2c_addr", "revision", "serial", "config_locked",
                  "data_locked", "variant"):
            self.assertIn(k, se)
            self.assertIsNone(se[k], k)


class TestSePresent(Base):
    kw = {"se": "present"}

    def test_se_present(self):
        se = self.status()["se"]
        spec = {"enabled": bool, "present": bool, "i2c_addr": str,
                "revision": str, "serial": str, "config_locked": bool,
                "data_locked": bool, "variant": str}
        for k, t in spec.items():
            self.assertIsInstance(se[k], t, k)
        self.assertIs(se["present"], True)
        # Hex with no separators; the firmware prints upper case.
        for k in ("revision", "serial"):
            self.assertRegex(se[k], r"^[0-9A-F]+$", k)
        self.assertRegex(se["i2c_addr"], r"^0x[0-9A-F]{2}$")


class TestPortInUse(unittest.TestCase):
    def test_second_server_fails(self):
        """A second mock on a port in use fails (on Windows only with SO_REUSEADDR off)."""
        srv = serve()
        try:
            with self.assertRaises(OSError):
                mock_bin.make_server("127.0.0.1", srv.server_address[1])
        finally:
            stop(srv)


class TestBadSe(unittest.TestCase):
    def test_bad_mode(self):
        with self.assertRaises(ValueError):
            mock_bin.Bin(se="maybe")


class TestPageScript(unittest.TestCase):
    def script(self):
        html = mock_bin.INDEX.read_text(encoding="utf-8")
        a = html.index("<script>") + 8
        return html[a:html.index("</script>", a)]

    def test_contract_strings(self):
        """The page matches the API's body and error strings (docs/API.md)."""
        js = self.script()
        for needle in ("/viewer limit reached/", "/camera error/",
                       '"starting"', "/capture", "/stream", "/api/status"):
            self.assertIn(needle, js)

    def test_node_check(self):
        node = shutil.which("node")
        if not node:
            self.skipTest("node not installed")
        js = self.script()
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "page.js"
            p.write_text(js, encoding="utf-8")
            r = subprocess.run([node, "--check", str(p)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)

    def test_label_options(self):
        """The snapshot label selector offers bottle, can and other, in that order."""
        html = mock_bin.INDEX.read_text(encoding="utf-8")
        a = html.index('<select id="lb">')
        sel = html[a:html.index("</select>", a)]
        self.assertEqual(re.findall(r'<option value="([^"]*)"', sel), ["bottle", "can", "other"])

    def test_snapshot_name(self):
        """Snapshots are named LABEL-YYYYMMDDTHHMMSS.EXT in local time."""
        node = shutil.which("node")
        if not node:
            self.skipTest("node not installed")
        js = self.script()
        a = js.index("function stamp(")
        helpers = js[a:js.index('$("lb").onchange', a)]
        checks = """
const eq = (got, want) => { if (got !== want) throw new Error(JSON.stringify([got, want])); };
eq(stamp(new Date(2026, 10, 9, 7, 3, 5)), "20261109T070305");
eq(stamp(new Date(2026, 0, 31, 23, 59, 59)), "20260131T235959");
eq(ext("image/jpeg"), "jpg");
eq(ext("image/JPEG; q=1"), "jpg");
eq(ext("image/png"), "png");
eq(ext(""), "jpg");
eq(ext(undefined), "jpg");
eq(("can-" + stamp(new Date()) + ".jpg").split("-").length, 2);
"""
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "name.js"
            p.write_text(helpers + checks, encoding="utf-8")
            r = subprocess.run([node, str(p)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)


if __name__ == "__main__":
    unittest.main()
