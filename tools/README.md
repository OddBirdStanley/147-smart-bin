# tools: PC mock of the bin

`mock_bin.py` implements the HTTP API in `docs/API.md` (`/`, `/stream`,
`/capture`, `/api/status`, `POST /api/classify`) with the test frames, so the viewer page
(`firmware/www/index.html`) can be used with no ESP32. Python 3.10+, stdlib only.

On the bin itself, the HTTP API and this viewer page exist only in a firmware built
with `-DSMARTBIN_HTTP_ENABLE=1`; the default build has the server off since
2026-11-13, to leave heap for the classifier and MQTT (`firmware/README.md`). The
mock always serves it. Nothing here covers the MQTT side (`docs/API.md`, *MQTT*).

## Run

    python3 tools/mock_bin.py                 # http://127.0.0.1:8080/
    python3 tools/mock_bin.py --fps 5 --max-clients 1
    python3 tools/mock_bin.py --se present    # secure element fields filled in
    python3 tools/mock_bin.py --se absent     # enabled, no chip: present=false, nulls
    python3 tools/mock_bin.py --camera-error  # /stream and /capture answer 503 "camera error"
    python3 tools/mock_bin.py --start-delay 10  # camera.error "starting", /capture "no frame yet"
    python3 tools/mock_bin.py --classifier off  # no classifier: Classify button hidden, POST 404
    python3 tools/mock_bin.py --classifier error  # ready=false: button disabled, POST 503
    python3 tools/mock_bin.py --classify-delay 2 --classify-fail  # slow, then 500

Options: `--host` (127.0.0.1), `--port` (8080), `--fps` (10), `--max-clients` (1, like the firmware),
`--se off|absent|present` (off, like the firmware's default build without the
secure element), `--no-se` (same as `--se off`), `--camera-error`,
`--start-delay` seconds (0), `--classifier on|off|error` (on),
`--classify-delay` seconds (0.4), `--classify-fail`. Stop with Ctrl-C.

On Windows (not yet tested there), use `py` and backslashes, with the same
options:

    py tools\mock_bin.py

The mock follows the firmware where the contract leaves room: the 503 bodies
are the exact strings with no newline, only `viewer limit reached` has
`Retry-After: 2`, `/capture` carries `X-Frame-Seq` and `X-Timestamp-Us`, a
stream ends with the closing delimiter `--smartbinframe--` when the camera
fails, hex is upper case, and `/api/status` has the firmware's extra fields
(`device.min_free_heap`, `device.largest_free_block`,
`camera.frame_buf_bytes`, `camera.frame_buf_psram`) with made-up values.

## Classify

`POST /api/classify` (no body) waits for the next frame, sleeps `--classify-delay`,
then answers 200 JSON with every field of `docs/API.md` plus `"mock": true`.
`trash_probability` is a fixed function of the frame seq, in steps of 1/256, and
`label` is `trash` at 0.5 or above. The mock has no model: the result says
nothing about what the camera sees. Requests are handled one at a time.

- `--camera-error`: 503 `camera error`. In the `--start-delay` window: 503 `no frame yet`.
- `--classifier off`: status `{"enabled": false}`, POST 404 `not found`.
- `--classifier error`: status `ready: false, error: "ESP_ERR_NO_MEM"`, POST 503
  `classifier error`.
- `--classify-fail`: 500 `classify failed`.
- `GET /api/classify` is 405 with `Allow: POST`; a `POST` to any other path is 405
  with `Allow: GET`.

The page's **Classify** button (next to Snapshot) sends one request per tap, with a
20 s timeout, and shows for example `Trash · 83 %` (confidence in the shown label)
and `frame 1234 · 0.53 s`. Errors read `Classify failed: <body text>`, `timed out`
or `network error`. The button is hidden when `classifier.enabled` is false and
disabled when `classifier.ready` is false; a status with no `classifier` object
leaves it as is. The Label menu only names snapshots; it is not the classifier's
class.

## View from a phone

Start with `--host 0.0.0.0`, then open `http://<this PC's LAN IP>:8080/` on a phone
on the same WiFi. A firewall on the PC may block the port; Windows may ask
whether to let Python on the network (allow private networks only). The
mock has no authentication, so only do this on a network you trust.

## Snapshot file names

The page's **Label** menu (Bottle, Can, Other) names each snapshot
`LABEL-YYYYMMDDTHHMMSS.EXT`, for example `bottle-20261109T153012.jpg`. The time is
the phone's local time at the tap; `EXT` comes from the `/capture` Content-Type (`jpg`
for `image/jpeg`, the only type the firmware sends). The stamp has no `-`, so the
label is everything before the first one. The label is remembered in the browser's
local storage. Two snapshots in the same second get the same name; what happens to
the second file is up to the browser (desktop Chrome adds ` (1)`; not checked on
phones).

## Tests

    python3 -m unittest discover -s tools/tests -v
    py -m unittest discover -s tools\tests -v      # Windows (not yet tested there)

The tests bind 127.0.0.1 on an ephemeral port. If `node` is installed, one test also
runs `node --check` on the page's inline script and another runs the snapshot
naming helpers and the Classify helpers (result text, confidence, error text,
button state; all skipped otherwise). Others check that the page's script
contains the contract strings it matches on, and the Label menu's options.

## What is not verified

The viewer page has not been tried on a real phone (iOS Safari, Android Chrome) or in
any browser by this lane. Only the mock and the page's JavaScript syntax are tested.
Untested: the Classify button's look and layout, its disabled and hidden states, and the
timeout path in a browser; rotation layout, fullscreen, snapshot download, its file name and error text,
the "Camera starting" and camera error messages, the stall and
reconnect behaviour, and following a `302` from `/stream` to another port
(a cross-port redirect may make the 503 message probe fall back to a generic message;
the current firmware serves the stream on port 80 and never redirects).
