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


class ClassifyBase(Base):
    kw = {"classify_delay": 0}

    def post(self, path="/api/classify", method="POST"):
        c = self.conn()
        c.request(method, path)
        r = c.getresponse()
        body = r.read()
        c.close()
        return r, body


class TestClassify(ClassifyBase):
    def test_success(self):
        import time
        time.sleep(0.2)
        seq0 = self.status()["camera"]["frames"]
        r, body = self.post()
        self.assertEqual(r.status, 200)
        self.assertEqual(r.getheader("Content-Type"), "application/json")
        self.assertEqual(r.getheader("Cache-Control"), "no-store")
        j = json.loads(body)
        self.assertIs(j["mock"], True)
        p = j["trash_probability"]
        self.assertTrue(0 <= p <= 1)
        self.assertEqual(p * 256, int(p * 256))
        self.assertEqual(j["threshold"], 0.5)
        self.assertEqual(j["label"], "trash" if p >= j["threshold"] else "recyclable")
        for k in ("seq", "timestamp_us", "bytes", "width", "height"):
            self.assertIsInstance(j["frame"][k], int, k)
        for k in ("decode", "invoke", "total"):
            self.assertIsInstance(j["timing_ms"][k], int, k)
        # Fresh-frame rule: a frame captured after the request arrived.
        self.assertGreater(j["frame"]["seq"], seq0)
        self.assertEqual(p, mock_bin.Bin.trash_probability(j["frame"]["seq"]))
        self.assertEqual(self.status()["classifier"]["runs"], 1)

    def test_both_labels_occur(self):
        labels = {("trash" if mock_bin.Bin.trash_probability(n) >= 0.5 else "recyclable")
                  for n in range(1, 40)}
        self.assertEqual(labels, {"trash", "recyclable"})

    def test_consecutive_fresh(self):
        a = json.loads(self.post()[1])["frame"]["seq"]
        b = json.loads(self.post()[1])["frame"]["seq"]
        self.assertGreater(b, a)

    def test_405s(self):
        r, _ = self.get("/api/classify")
        self.assertEqual((r.status, r.getheader("Allow")), (405, "POST"))
        for m in ("PUT", "DELETE"):
            r, _ = self.post(method=m)
            self.assertEqual((r.status, r.getheader("Allow")), (405, "POST"), m)
        for path in ("/capture", "/api/status", "/", "/nope"):
            r, _ = self.post(path)
            self.assertEqual((r.status, r.getheader("Allow")), (405, "GET"), path)

    def test_status(self):
        c = self.status()["classifier"]
        self.assertEqual(c, {"enabled": True, "ready": True, "error": None,
                             "model_bytes": 306952, "arena_bytes": 81920, "runs": 0})


class TestClassifyDelay(ClassifyBase):
    kw = {"classify_delay": 0.3}

    def test_delay_and_serial(self):
        import threading
        import time
        t0 = time.monotonic()
        out = []
        ts = [threading.Thread(target=lambda: out.append(self.post())) for _ in range(2)]
        for t in ts:
            t.start()
        for t in ts:
            t.join()
        self.assertGreaterEqual(time.monotonic() - t0, 0.55)  # one at a time
        seqs = sorted(json.loads(b)["frame"]["seq"] for _, b in out)
        self.assertEqual(len(set(seqs)), 2)
        self.assertGreaterEqual(json.loads(out[0][1])["timing_ms"]["invoke"], 300)


class TestClassifyCameraError(ClassifyBase):
    kw = {"camera_error": True, "classify_delay": 0}

    def test_error(self):
        r, body = self.post()
        self.assertEqual((r.status, body), (503, b"camera error"))
        self.assertEqual(r.getheader("Content-Type"), "text/plain")


class TestClassifyStarting(ClassifyBase):
    kw = {"start_delay": 60, "classify_delay": 0}

    def test_starting(self):
        r, body = self.post()
        self.assertEqual((r.status, body), (503, b"no frame yet"))


class TestClassifyFail(ClassifyBase):
    kw = {"classify_fail": True, "classify_delay": 0}

    def test_fail(self):
        r, body = self.post()
        self.assertEqual((r.status, body), (500, b"classify failed"))
        self.assertEqual(r.getheader("Content-Type"), "text/plain")


class TestClassifierOff(ClassifyBase):
    kw = {"classifier": "off"}

    def test_off(self):
        self.assertEqual(self.status()["classifier"], {"enabled": False})
        r, body = self.post()
        self.assertEqual((r.status, body), (404, b"not found"))


class TestClassifierError(ClassifyBase):
    kw = {"classifier": "error"}

    def test_error(self):
        c = self.status()["classifier"]
        self.assertIs(c["enabled"], True)
        self.assertIs(c["ready"], False)
        self.assertEqual(c["error"], "ESP_ERR_NO_MEM")
        r, body = self.post()
        self.assertEqual((r.status, body), (503, b"classifier error"))


class TestBadClassifier(unittest.TestCase):
    def test_bad_mode(self):
        with self.assertRaises(ValueError):
            mock_bin.Bin(classifier="maybe")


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

    def test_classify_button(self):
        """The Classify button sits right after Snapshot and posts to the contract path."""
        html = mock_bin.INDEX.read_text(encoding="utf-8")
        self.assertRegex(html, r'id="bs"[^>]*>Snapshot</button>\s*<button id="bc"[^>]*>Classify</button>')
        js = self.script()
        for needle in ('"/api/classify"', 'method:"POST"', "20000", "Classifying", "Classify failed: "):
            self.assertIn(needle, js)
        # The Label menu is unrelated to the classifier.
        self.assertNotIn("classify", html[html.index('<select id="lb">'):html.index("</select>")])

    def test_classify_helpers(self):
        """Result formatting, confidence, error text and button state."""
        node = shutil.which("node")
        if not node:
            self.skipTest("node not installed")
        js = self.script()
        a = js.index("function cap(")
        helpers = js[a:js.index("function applyC(", a)]
        checks = """
const eq = (got, want) => { if (JSON.stringify(got) !== JSON.stringify(want)) throw new Error(JSON.stringify([got, want])); };
const res = (label, p, extra) => Object.assign({label, trash_probability: p, frame: {seq: 1234}, timing_ms: {total: 530}}, extra);
eq(fmtRes(res("trash", 0.83)), {main: "Trash \\u00b7 83 %", detail: "frame 1234 \\u00b7 0.53 s"});
eq(fmtRes(res("recyclable", 0.09)).main, "Recyclable \\u00b7 91 %");
eq(fmtRes(res("trash", 0.5)).main, "Trash \\u00b7 50 %");
eq(fmtRes(res("recyclable", 0)).main, "Recyclable \\u00b7 100 %");
eq(fmtRes({label: "trash", trash_probability: 1}).detail, "");
eq(fmtRes({label: "trash", trash_probability: 0.7, frame: {seq: 5}}).detail, "frame 5");
for (const bad of [{label: "x", trash_probability: 0.5}, {label: "trash"}, {label: "trash", trash_probability: 2}, {trash_probability: 0.5}, null, "trash"]) {
  let ok = false; try { fmtRes(bad); } catch (e) { ok = e.name === "SyntaxError"; }
  if (!ok) throw new Error("accepted " + JSON.stringify(bad));
}
eq(errText({name: "AbortError"}), "timed out");
eq(errText(new TypeError("Failed to fetch")), "network error");
eq(errText(new SyntaxError("x")), "bad reply");
eq(errText(new Error("camera error")), "camera error");
eq(errText(new Error("x".repeat(500))).length, 80);
eq(cstate(undefined), {hide: false, off: false, title: ""});
eq(cstate({enabled: false}).hide, true);
eq(cstate({enabled: true, ready: true, error: null}), {hide: false, off: false, title: ""});
eq(cstate({enabled: true, ready: false, error: "ESP_ERR_NO_MEM"}),
   {hide: false, off: true, title: "Classifier unavailable: ESP_ERR_NO_MEM"});
eq(cstate({enabled: true, ready: false}).off, true);
"""
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "classify.js"
            p.write_text(helpers + checks, encoding="utf-8")
            r = subprocess.run([node, str(p)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)


if __name__ == "__main__":
    unittest.main()
