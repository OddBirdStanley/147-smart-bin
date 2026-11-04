# tools: PC mock of the bin

`mock_bin.py` implements the HTTP API in `docs/API.md` (`/`, `/stream`,
`/capture`, `/api/status`) with the test frames, so the viewer page
(`firmware/main/www/index.html`) can be used with no ESP32. Python 3.10+, stdlib only.

## Run

    python3 tools/mock_bin.py                 # http://127.0.0.1:8080/
    python3 tools/mock_bin.py --fps 5 --max-clients 1
    python3 tools/mock_bin.py --no-se         # se.enabled = false
    python3 tools/mock_bin.py --camera-error  # /stream and /capture answer 503

Options: `--host` (127.0.0.1), `--port` (8080), `--fps` (10), `--max-clients` (2),
`--no-se`, `--camera-error`. Stop with Ctrl-C.

## View from a phone

Start with `--host 0.0.0.0`, then open `http://<this PC's LAN IP>:8080/` on a phone
on the same WiFi. A firewall on the PC may block the port. The mock has no
authentication, so only do this on a network you trust.

## Tests

    python3 -m unittest discover -s tools/tests -v

The tests bind 127.0.0.1 on an ephemeral port. If `node` is installed, one test also
runs `node --check` on the page's inline script (skipped otherwise).

## What is not verified

The viewer page has not been tried on a real phone (iOS Safari, Android Chrome) or in
any browser by this lane. Only the mock and the page's JavaScript syntax are tested.
Untested: rotation layout, fullscreen, snapshot download, the stall and
reconnect behaviour, and following a `302` from `/stream` to another port
(a cross-port redirect may make the 503 message probe fall back to a generic message).
