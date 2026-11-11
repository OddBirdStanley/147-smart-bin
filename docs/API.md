# HTTP API (contract)

The ESP32 firmware and the PC mock (`tools/mock_bin.py`) serve the same API.
The viewer page uses only relative URLs, so it works from either one.

Transport for the MVP is plain HTTP on port 80 (the mock uses any port). TLS is
being explored separately (`docs/security.md`). It is not part of this contract yet.

## `GET /`

The viewer page (`firmware/www/index.html`), `text/html; charset=utf-8`.
It is one self-contained file with no external resources, because the phone may be
on the bin's own access point with no internet.

## `GET /stream`

Live MJPEG.

```
Content-Type: multipart/x-mixed-replace; boundary=smartbinframe
Cache-Control: no-store
```

Each part is:

```
--smartbinframe\r\n
Content-Type: image/jpeg\r\n
Content-Length: <bytes>\r\n
X-Frame-Seq: <frame counter, decimal>\r\n
X-Timestamp-Us: <capture time, µs since boot, decimal>\r\n
\r\n
<JPEG bytes>\r\n
```

- The body is raw multipart, not `Transfer-Encoding: chunked`.
- A client gets each new frame once. It never gets the same frame twice in a row.
- The number of concurrent stream clients has a cap (firmware:
  `SMARTBIN_STREAM_MAX_CLIENTS` in `firmware/include/config.h`, default 2). A
  client over the cap gets `503` with `Retry-After: 2` and the `text/plain` body
  `viewer limit reached`.
- While a stream is open, the other endpoints must keep answering. The firmware
  can serve the stream from a second port, and `/stream` then answers `302` to it.
  The viewer always requests `/stream` and follows the redirect.
- If the camera is in error, the response is `503` with the `text/plain` body
  `camera error`, and `/api/status` says why. If the camera fails during an open
  stream, the stream ends with the closing boundary `--smartbinframe--`.
- Only the `viewer limit reached` 503 sends `Retry-After`.
- The viewer matches on these two body strings, so they are part of the contract.

## `GET /capture`

The latest frame as a single `image/jpeg`, with `Cache-Control: no-store`, plus
the same `X-Frame-Seq` and `X-Timestamp-Us` headers as a stream part. If no frame has
been captured yet, the response is `503` with the `text/plain` body `no frame yet`.
If the camera is in error, the response is `503` with the body `camera error`.

## `GET /api/status`

`application/json`, `Cache-Control: no-store`. These fields are guaranteed.
Implementations may add more.

```json
{
  "device":  { "name": "smartbin", "fw_version": "0.1.0", "idf_version": "v4.4.7-dirty",
               "chip": "esp32", "uptime_s": 123, "free_heap": 123456 },
  "wifi":    { "mode": "sta", "ssid": "home", "ip": "192.168.1.50", "rssi": -61 },
  "camera":  { "model": "Test pattern", "ok": true, "error": null,
               "width": 320, "height": 240, "fps": 9.8,
               "frames": 1234, "dropped": 0, "last_frame_bytes": 7100 },
  "stream":  { "clients": 1, "max_clients": 2 },
  "se":      { "enabled": true, "present": true, "i2c_addr": "0x35",
               "revision": "00006002", "serial": "0123xxxxxxxxxxxxEE",
               "config_locked": true, "data_locked": true, "variant": "TNGTLS" },
  "classifier": { "enabled": true, "ready": true, "error": null,
                  "model_bytes": 306952, "arena_bytes": 81920, "runs": 3 }
}
```

- `wifi.mode` is `"sta"` (joined a network) or `"ap"` (the bin's own access point).
  `ssid` is the joined network's name in STA mode, or the bin's own AP name in AP mode.
  `rssi` is `null` in AP mode.
- `camera.error` is `null` or a short string, e.g. `"ESP_ERR_NOT_FOUND"`. Until the
  driver is up it is `"starting"`, with `ok: false`.
- `camera.fps` is measured over the last few seconds, not configured.
- Optional extra fields from the firmware: `device.min_free_heap`,
  `device.largest_free_block`, `camera.frame_buf_bytes`, `camera.frame_buf_psram`.
- The default build has the secure element off (the chip is not fitted), so it
  reports `"se": {"enabled": false}`.
- `se.enabled` is `false` when the firmware is built without the secure element. In
  that case the other `se` fields may be missing. When it is enabled but no chip
  answers, `present` is `false` and the chip fields are `null`. `revision` and `serial` are hex
  strings with no separators.
- `classifier.enabled` is `false` when the firmware is built without the classifier
  (`SMARTBIN_CLASSIFIER_ENABLE=0`). The other `classifier` fields may then be missing.
  `ready` is `false` when the classifier could not start, and `error` then says why
  (a short string such as `"ESP_ERR_NO_MEM"`); otherwise `error` is `null`.
  `arena_bytes` is the model's tensor arena, `runs` the classifications completed
  since boot.

## `POST /api/classify`

Runs one classification on the bin and answers with the result. The request has
no body. The bin takes the first frame whose capture **finishes** after the
request arrives, so the result is about what is in front of the camera now. (Its
exposure may have started up to one frame earlier.) It decodes that JPEG,
resizes the whole frame to the model's input, and runs the model
(`tinyML/README.md` has the input contract). This takes a moment. Requests are
handled one at a time, and other requests may be answered late while a
classification runs. Open streams keep going.

`200`, `application/json`, `Cache-Control: no-store`:

```json
{
  "label": "trash",
  "trash_probability": 0.83,
  "threshold": 0.5,
  "frame":     { "seq": 1234, "timestamp_us": 123456789, "bytes": 7100,
                 "width": 320, "height": 240 },
  "timing_ms": { "decode": 95, "invoke": 420, "total": 530 }
}
```

- `label` is `"recyclable"` or `"trash"`. It is `"trash"` when
  `trash_probability >= threshold`.
- `trash_probability` is the model's dequantized output, 0 to 1. (The current
  model's output is quantized in steps of 1/256.)
- `frame` is the frame that was classified. `seq` and `timestamp_us` mean the same
  as `X-Frame-Seq` and `X-Timestamp-Us`.
- `timing_ms` holds whole milliseconds measured on the bin. `decode` covers JPEG
  decoding, resizing, and quantizing. `invoke` is the model alone. `total` runs
  from the request to the answer, including the wait for a fresh frame.
- Implementations may add fields. The PC mock adds `"mock": true`.

Errors are `text/plain` with the exact bodies below and no trailing newline:

- `503` `camera error` or `no frame yet`, as for `/capture`. `no frame yet` also
  covers a camera that produced no fresh frame within its capture timeout.
- `503` `classifier error`: the classifier could not start. `/api/status`
  `classifier.error` says why.
- `500` `classify failed`: this frame could not be decoded or classified, for
  example because of a corrupt JPEG. The next request may work.
- `404` `not found`: the firmware was built without the classifier.
- `405` with `Allow: POST` for any other method on this path. The other paths
  answer a `POST` with `405` and `Allow: GET`.

## Reserved (not in the MVP)

- `POST /api/event`: scan result → action, once the actions are defined.
