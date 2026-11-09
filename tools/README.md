# tools: PC mock of the bin

`mock_bin.py` implements the HTTP API in `docs/API.md` (`/`, `/stream`,
`/capture`, `/api/status`) with the test frames, so the viewer page
(`firmware/www/index.html`) can be used with no ESP32. Python 3.10+, stdlib only.

## Run

    python3 tools/mock_bin.py                 # http://127.0.0.1:8080/
    python3 tools/mock_bin.py --fps 5 --max-clients 1
    python3 tools/mock_bin.py --se present    # secure element fields filled in
    python3 tools/mock_bin.py --se absent     # enabled, no chip: present=false, nulls
    python3 tools/mock_bin.py --camera-error  # /stream and /capture answer 503 "camera error"
    python3 tools/mock_bin.py --start-delay 10  # camera.error "starting", /capture "no frame yet"

Options: `--host` (127.0.0.1), `--port` (8080), `--fps` (10), `--max-clients` (2),
`--se off|absent|present` (off, like the firmware's default build without the
secure element), `--no-se` (same as `--se off`), `--camera-error`,
`--start-delay` seconds (0). Stop with Ctrl-C.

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
naming helpers (both skipped otherwise). Others check that the page's script
contains the contract strings it matches on, and the Label menu's options.

## What is not verified

The viewer page has not been tried on a real phone (iOS Safari, Android Chrome) or in
any browser by this lane. Only the mock and the page's JavaScript syntax are tested.
Untested: rotation layout, fullscreen, snapshot download, its file name and error text,
the "Camera starting" and camera error messages, the stall and
reconnect behaviour, and following a `302` from `/stream` to another port
(a cross-port redirect may make the 503 message probe fall back to a generic message;
the current firmware serves the stream on port 80 and never redirects).
