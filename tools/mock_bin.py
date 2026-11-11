#!/usr/bin/env python3
"""PC-side mock of the smart bin HTTP API (docs/API.md). Stdlib only."""
import argparse
import json
import os
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
INDEX = ROOT / "firmware" / "www" / "index.html"
FRAMES = ROOT / "firmware" / "testpattern"
BOUNDARY = "smartbinframe"
SE_MODES = ("off", "absent", "present")
CLASSIFIER_MODES = ("on", "off", "error")
THRESHOLD = 0.5


class Bin:
    """Shared state: a producer thread plays the role of the frame broker."""

    def __init__(self, fps=10.0, max_clients=2, se="off", camera_error=False,
                 start_delay=0.0, classifier="on", classify_delay=0.4,
                 classify_fail=False):
        self.fps = float(fps)
        self.max_clients = max_clients
        # se: "off" (built without it, the firmware default), "absent"
        # (enabled, no chip answers) or "present". True/False still mean
        # "present"/"off".
        if se is True:
            se = "present"
        elif se is False or se is None:
            se = "off"
        if se not in SE_MODES:
            raise ValueError(f"se must be one of {SE_MODES}")
        self.se = se
        if classifier not in CLASSIFIER_MODES:
            raise ValueError(f"classifier must be one of {CLASSIFIER_MODES}")
        self.classifier = classifier
        self.classify_delay = float(classify_delay)
        self.classify_fail = classify_fail
        self.classify_lock = threading.Lock()  # one classification at a time
        self.runs = 0
        self.camera_error = camera_error
        # Seconds before the first frame; until then camera.error is
        # "starting", as on the firmware before the camera driver is up.
        self.start_delay = float(start_delay)
        self.frames = [p.read_bytes() for p in sorted(FRAMES.glob("frame_*.jpg"))]
        if not self.frames:
            raise SystemExit(f"no frames found in {FRAMES}")
        self.cond = threading.Condition()
        self.seq = 0
        self.latest = None
        self.stamps = []
        self.clients = 0
        self.t0 = time.monotonic()
        self.stop = threading.Event()
        self.thread = threading.Thread(target=self._produce, daemon=True)

    def start(self):
        self.thread.start()

    def shutdown(self):
        self.stop.set()
        with self.cond:
            self.cond.notify_all()

    def starting(self):
        return time.monotonic() - self.t0 < self.start_delay

    def set_camera_error(self, on):
        """Switch the simulated camera error on or off while running."""
        with self.cond:
            self.camera_error = bool(on)
            self.cond.notify_all()

    def now_us(self):
        return int((time.monotonic() - self.t0) * 1e6) + 1_000_000

    def _produce(self):
        period = 1.0 / max(self.fps, 0.1)
        nxt = time.monotonic()
        while not self.stop.is_set():
            nxt += period
            if not self.camera_error and not self.starting():
                with self.cond:
                    self.seq += 1
                    self.latest = (self.seq, self.now_us(),
                                   self.frames[(self.seq - 1) % len(self.frames)])
                    t = time.monotonic()
                    self.stamps = [s for s in self.stamps if t - s < 5] + [t]
                    self.cond.notify_all()
            self.stop.wait(max(0.0, nxt - time.monotonic()))

    def wait_frame(self, last_seq, timeout=1.0):
        """Return the newest frame with seq > last_seq, or None on timeout."""
        with self.cond:
            self.cond.wait_for(lambda: self.stop.is_set() or self.camera_error
                               or (self.latest and self.latest[0] > last_seq), timeout)
            if self.camera_error or self.stop.is_set():
                return None
            if self.latest and self.latest[0] > last_seq:
                return self.latest
            return None

    @staticmethod
    def trash_probability(seq):
        """Deterministic 0..1 from the frame seq, in steps of 1/256."""
        return ((seq * 2654435761 & 0xFFFFFFFF) >> 24) / 256

    def classify(self):
        """Return (code, content_type, body) for one POST /api/classify."""
        t0 = time.monotonic()
        if self.classifier == "off":
            return 404, "text/plain", b"not found"
        if self.classifier == "error":
            return 503, "text/plain", b"classifier error"
        with self.cond:
            seq0 = self.seq
        with self.classify_lock:
            if self.camera_error:
                return 503, "text/plain", b"camera error"
            if self.latest is None and self.starting():
                return 503, "text/plain", b"no frame yet"
            fr = self.wait_frame(seq0)
            if fr is None:
                if self.camera_error:
                    return 503, "text/plain", b"camera error"
                return 503, "text/plain", b"no frame yet"
            time.sleep(self.classify_delay)
            if self.classify_fail:
                return 500, "text/plain", b"classify failed"
            with self.cond:
                self.runs += 1
            seq, ts, data = fr
            p = self.trash_probability(seq)
            decode, invoke = 8, round(self.classify_delay * 1000)
            total = max(decode + invoke, int((time.monotonic() - t0) * 1000))
            d = {"label": "trash" if p >= THRESHOLD else "recyclable",
                 "trash_probability": p, "threshold": THRESHOLD,
                 "frame": {"seq": seq, "timestamp_us": ts, "bytes": len(data),
                           "width": 320, "height": 240},
                 "timing_ms": {"decode": decode, "invoke": invoke,
                               "total": total},
                 "mock": True}
            return 200, "application/json", json.dumps(d).encode()

    def classifier_status(self):
        if self.classifier == "off":
            return {"enabled": False}
        if self.classifier == "error":
            return {"enabled": True, "ready": False, "error": "ESP_ERR_NO_MEM",
                    "model_bytes": 306952, "arena_bytes": 0, "runs": 0}
        return {"enabled": True, "ready": True, "error": None,
                "model_bytes": 306952, "arena_bytes": 81920, "runs": self.runs}

    def try_acquire(self):
        with self.cond:
            if self.clients >= self.max_clients:
                return False
            self.clients += 1
            return True

    def release(self):
        with self.cond:
            self.clients -= 1

    def status(self):
        with self.cond:
            st = self.stamps
            fps = 0.0
            # st[-1] > st[0]: before Python 3.13, Windows' monotonic clock
            # moved in steps of about 16 ms.
            if len(st) >= 2 and st[-1] > st[0] and not self.camera_error:
                fps = round((len(st) - 1) / (st[-1] - st[0]), 1)
            if self.camera_error:
                err = "ESP_ERR_NOT_FOUND"
            elif self.latest is None and self.starting():
                err = "starting"
            else:
                err = None
            frames = self.seq
            last = len(self.latest[2]) if self.latest else 0
            clients = self.clients
        d = {
            "device": {"name": "smartbin-mock", "fw_version": "0.1.0-mock",
                       "idf_version": "mock", "chip": "pc",
                       "uptime_s": int(time.monotonic() - self.t0),
                       "free_heap": 123456,
                       # extras the firmware also sends (not in the contract)
                       "min_free_heap": 101234, "largest_free_block": 90112},
            "wifi": {"mode": "sta", "ssid": "mock", "ip": "127.0.0.1", "rssi": -61},
            "camera": {"model": "Test pattern", "ok": err is None, "error": err,
                       "width": 320, "height": 240, "fps": fps,
                       "frames": frames, "dropped": 0, "last_frame_bytes": last,
                       "frame_buf_bytes": 32768, "frame_buf_psram": False},
            "stream": {"clients": clients, "max_clients": self.max_clients},
            "se": {"enabled": False},
            "classifier": self.classifier_status(),
        }
        if self.se == "absent":
            d["se"] = {"enabled": True, "present": False, "i2c_addr": None,
                       "revision": None, "serial": None, "config_locked": None,
                       "data_locked": None, "variant": None}
        elif self.se == "present":
            d["se"] = {"enabled": True, "present": True, "i2c_addr": "0x35",
                       "revision": "00006002", "serial": "0123456789ABCDEFEE",
                       "config_locked": True, "data_locked": True,
                       "variant": "TNGTLS"}
        return d


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    bin: Bin = None

    def log_message(self, fmt, *args):
        pass

    def _send(self, code, ctype, body, extra=()):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        for k, v in extra:
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)

    def _drain(self):
        # Requests carry no body; read any anyway so keep-alive stays in sync.
        n = int(self.headers.get("Content-Length") or 0)
        if n:
            self.rfile.read(n)

    def _405(self, allow):
        self._send(405, "text/plain", b"method not allowed", [("Allow", allow)])

    def do_POST(self):
        path = self.path.split("?", 1)[0]
        try:
            self._drain()
            if path == "/api/classify":
                code, ctype, body = self.bin.classify()
                self._send(code, ctype, body)
            else:
                self._405("GET")
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            self.close_connection = True

    def do_PUT(self):
        self._other()

    do_DELETE = do_PATCH = do_PUT

    def _other(self):
        path = self.path.split("?", 1)[0]
        try:
            self._drain()
            self._405("POST" if path == "/api/classify" else "GET")
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            self.close_connection = True

    def do_GET(self):
        path = self.path.split("?", 1)[0]
        b = self.bin
        try:
            if path == "/":
                self._send(200, "text/html; charset=utf-8", INDEX.read_bytes())
            elif path == "/api/status":
                self._send(200, "application/json",
                           json.dumps(b.status()).encode())
            elif path == "/capture":
                fr = b.latest
                if b.camera_error:
                    self._send(503, "text/plain", b"camera error")
                elif fr is None:
                    self._send(503, "text/plain", b"no frame yet")
                else:
                    self._send(200, "image/jpeg", fr[2],
                               [("X-Frame-Seq", str(fr[0])),
                                ("X-Timestamp-Us", str(fr[1]))])
            elif path == "/stream":
                self._stream()
            elif path == "/api/classify":
                self._405("POST")
            else:
                self._send(404, "text/plain", b"not found")
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            self.close_connection = True

    def _stream(self):
        b = self.bin
        # The 503 bodies are exact strings with no newline, as the firmware
        # sends them; only the viewer limit carries Retry-After.
        if b.camera_error:
            self._send(503, "text/plain", b"camera error")
            return
        if not b.try_acquire():
            self._send(503, "text/plain", b"viewer limit reached",
                       [("Retry-After", "2")])
            return
        try:
            self.send_response(200)
            self.send_header("Content-Type",
                             f"multipart/x-mixed-replace; boundary={BOUNDARY}")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Connection", "close")
            self.end_headers()
            self.close_connection = True
            last = 0
            while not b.stop.is_set():
                fr = b.wait_frame(last)
                if fr is None:
                    if b.camera_error:
                        # Like the firmware: close the multipart body.
                        self.wfile.write(f"--{BOUNDARY}--\r\n".encode())
                        self.wfile.flush()
                        break
                    continue
                last, ts, data = fr
                head = (f"--{BOUNDARY}\r\nContent-Type: image/jpeg\r\n"
                        f"Content-Length: {len(data)}\r\nX-Frame-Seq: {last}\r\n"
                        f"X-Timestamp-Us: {ts}\r\n\r\n").encode()
                self.wfile.write(head + data + b"\r\n")
                self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass
        finally:
            b.release()


class Server(ThreadingHTTPServer):
    # http.server sets SO_REUSEADDR. On Windows that lets a second server bind
    # a port already in use, so a second mock on 8080 would start silently;
    # keep it on POSIX only, where it just allows a quick restart.
    allow_reuse_address = os.name == "posix"
    daemon_threads = True


def make_server(host="127.0.0.1", port=8080, **kw):
    b = Bin(**kw)
    handler = type("H", (Handler,), {"bin": b})
    srv = Server((host, port), handler)
    srv.smartbin = b
    b.start()
    return srv


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--fps", type=float, default=10)
    ap.add_argument("--max-clients", type=int, default=2)
    ap.add_argument("--se", choices=SE_MODES, default="off",
                    help="secure element: off (not built, the firmware "
                         "default), absent (enabled, no chip) or present")
    ap.add_argument("--no-se", action="store_true",
                    help="same as --se off (kept for old scripts)")
    ap.add_argument("--camera-error", action="store_true",
                    help="simulate a camera error (/stream and /capture 503)")
    ap.add_argument("--start-delay", type=float, default=0.0,
                    help="seconds before the first frame (camera.error "
                         "\"starting\" until then)")
    ap.add_argument("--classifier", choices=CLASSIFIER_MODES, default="on",
                    help="on, off (built without it: status enabled=false, "
                         "POST 404) or error (ready=false, POST 503)")
    ap.add_argument("--classify-delay", type=float, default=0.4,
                    help="seconds a classification takes (0.4)")
    ap.add_argument("--classify-fail", action="store_true",
                    help="POST /api/classify answers 500 \"classify failed\"")
    a = ap.parse_args()
    srv = make_server(a.host, a.port, fps=a.fps, max_clients=a.max_clients,
                      se="off" if a.no_se else a.se,
                      camera_error=a.camera_error, start_delay=a.start_delay,
                      classifier=a.classifier, classify_delay=a.classify_delay,
                      classify_fail=a.classify_fail)
    shown = "127.0.0.1" if a.host in ("0.0.0.0", "") else a.host
    print(f"Mock bin on http://{shown}:{srv.server_address[1]}/")
    print("Note: to open it from a phone on the same WiFi, start with "
          "--host 0.0.0.0 and use this PC's LAN IP; a firewall may block the port.")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.smartbin.shutdown()
        srv.server_close()


if __name__ == "__main__":
    main()
