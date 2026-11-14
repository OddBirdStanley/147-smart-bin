# Bin API (contract): HTTP and MQTT

The bin has two interfaces:

- **MQTT** ([below](#mqtt)): what the default build uses. The bin publishes
  telemetry to a cloud broker over TLS, and the Node-RED dashboard
  (`firmware/nodered/flows.json`) subscribes.
- **HTTP** (`GET /` to `POST /api/classify`): the viewer page, the MJPEG
  stream, snapshots, status and classification on request. **The firmware
  has it only when built with `-DSMARTBIN_HTTP_ENABLE=1`.** The default (0,
  since 2026-11-13) leaves the server off: on a board without PSRAM there is
  not enough heap for it next to the classifier and MQTT
  (`firmware/README.md`, *Classifier* → *Memory*). The PC mock
  (`tools/mock_bin.py`) always serves it.

The firmware (in an HTTP build) and the PC mock serve the same HTTP API. The
viewer page uses only relative URLs, so it works from either one.

HTTP is plain HTTP on port 80 (the mock uses any port), with no TLS and no
authentication (`docs/security.md`).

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
  `SMARTBIN_STREAM_MAX_CLIENTS` in `firmware/include/config.h`, default 1). A
  client over the cap gets `503` with `Retry-After: 2` and the `text/plain` body
  `viewer limit reached`.
- While a stream is open, the other endpoints must keep answering. The firmware
  can serve the stream from a second port, and `/stream` then answers `302` to it.
  The viewer always requests `/stream` and follows the redirect. (The current
  firmware serves the stream on port 80 and never redirects.)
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
  "device":  { "name": "smartbin", "fw_version": "0.2.0", "idf_version": "v4.4.7-dirty",
               "chip": "esp32", "uptime_s": 123, "free_heap": 123456 },
  "wifi":    { "mode": "sta", "ssid": "home", "ip": "192.168.1.50", "rssi": -61 },
  "camera":  { "model": "Test pattern", "ok": true, "error": null,
               "width": 320, "height": 240, "fps": 9.8,
               "frames": 1234, "dropped": 0, "last_frame_bytes": 7100 },
  "stream":  { "clients": 1, "max_clients": 1 },
  "se":      { "enabled": true, "present": true, "i2c_addr": "0x35",
               "revision": "00006002", "serial": "0123xxxxxxxxxxxxEE",
               "config_locked": true, "data_locked": true, "variant": "TNGTLS" },
  "classifier": { "enabled": true, "ready": true, "error": null,
                  "model_bytes": 306952, "arena_bytes": 104448, "runs": 3 }
}
```

- `wifi.mode` is `"sta"` (joined a network) or `"ap"` (the bin's own access point).
  `ssid` is the joined network's name in STA mode, or the bin's own AP name in AP mode.
  `rssi` is `null` in AP mode. (Firmware: since the hotspot credentials moved to
  NVS, STA mode reports the build's `SMARTBIN_WIFI_STA_SSID`, empty by default,
  instead of the joined network; a known gap, `firmware/README.md` *WiFi*.)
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

Runs one classification on the bin and answers with the result. (The bin also
runs one by itself for each item its ultrasonic sensor detects, and reports it over
MQTT as `classification_complete`.) The request has no body. The bin takes the first frame whose capture **finishes** after the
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

- `POST /api/event`: scan result → action, once the actions are defined
  (`docs/QUESTIONS.md` Q16).

## MQTT

The bin is an MQTT client of a cloud broker, and Node-RED subscribes to the
same topics. Code: `firmware/src/main.cpp` (PubSubClient 2.8 over ArduinoBearSSL).
How to provision the bin and run the dashboard: `firmware/README.md`,
*Provisioning over Serial* and *Cloud (MQTT over TLS)*.

### Connection

| | |
|---|---|
| Broker | an EMQX Cloud deployment. Its host name is typed into the bin over Serial (`PROVISION`); the Node-RED flow names `pea88981.ala.us-east-1.emqxsl.com`. |
| Port | 8883, MQTT over TLS. The bin does not verify the broker by default (`SMARTBIN_MQTT_TLS_VERIFY=0`, `docs/security.md`). |
| Login | the MQTT username and password stored in the bin's NVS by `PROVISION` |
| Client ID | `smartbin-` and the low 32 bits of the chip's eFuse MAC as 8 upper-case hex digits, e.g. `smartbin-1A2B3C4D` |
| Keepalive | 15 s |
| Reconnect | only while WiFi is up (with verification on, also only once SNTP has set the clock). After a failed attempt the wait doubles, from about 2 s up to 30 s, plus up to 0.5 s of jitter; each attempt is capped at 10 s. |
| Team ID | `T20` (`TEAM_ID` in `main.cpp`), in every topic |

### Topics

| Topic | Payload | QoS | Retained | Sent |
|---|---|---|---|---|
| `iot/T20/status` | `online` | 0 | yes | by the bin, after each successful connect |
| `iot/T20/status` | `offline` | 1 | yes | by the broker, as the bin's Last Will (set in CONNECT): when the bin vanishes without a clean disconnect, about 1.5 × the keepalive after its last traffic |
| `iot/T20/status` | `offline` | 0 | yes | by the bin, before a planned disconnect (Serial `PROVISION` or `FORGET`, which then reboot), because a clean DISCONNECT suppresses the Last Will |
| `iot/T20/telemetry` | the JSON object below | 0 | no | on each bin event, every 5 minutes, and on Serial `PUB` |

Telemetry is sent:

- on the bin's events, from its state machine (`firmware/README.md`, *Item
  detection*): `item_detected`, `classification_complete`, `item_removed`;
- as a `heartbeat` every `PERIOD_MS` = 300,000 ms (5 min, 288 a day). The
  period counts from boot, not from the connect: the first heartbeat comes
  about 5 minutes after boot, and one that falls due while the bin is
  disconnected is skipped, not sent later;
- as `manual` on the Serial command `PUB`.

Nothing is queued. An event while the bin is disconnected is dropped (the log
says `MQTT: cannot publish event <name>; disconnected`).

### Telemetry payload

One JSON object, fields in this order (the last two only when set):

| Field | Type | Meaning |
|---|---|---|
| `seq` | integer | message counter, from 1 after each boot. It counts every message built while connected, so a gap means a publish failed; events dropped while disconnected leave no gap. |
| `distance_cm` | number, 2 decimals | the latest ultrasonic reading: every 100 ms while waiting for an item, every 300 ms while waiting for its removal, none while classifying. -1 when the echo timed out (no echo within 30 ms), and in `item_removed`. |
| `item_detected` | boolean | true from `item_detected` until `item_removed` |
| `led_on` | boolean | true from `item_detected` until the classification ends; `classification_complete` already says false |
| `classification` | string | `trash` or `recyclable` after a successful classification, until the item is removed; otherwise `unknown` |
| `trash_probability` | number, 4 decimals | the model's output, 0 to 1, with `trash` at 0.5 or more; 0 while `classification` is `unknown` |
| `rssi` | integer | the WiFi signal in dBm |
| `uptime_s` | integer | seconds since boot |
| `event` | string | `heartbeat`, `item_detected`, `classification_complete`, `item_removed` or `manual` |
| `classify_error` | string, optional | after a failed classification, until the item is removed: `NOT_READY` (the classifier could not start), `CAMERA_ERROR`, `NO_FRAME` (no fresh frame in time), `FAILED` (decode or model failed), or `DISABLED` in a build without the classifier |
| `classify_error_detail` | string, optional | with `NOT_READY` only: the classifier's own reason, e.g. `ESP_ERR_NO_MEM` or `ESP_ERR_INVALID_STATE` (the same string as HTTP `/api/status` `classifier.error`) |

So only `classification_complete` marks a new prediction; the other messages
repeat the current item's result, or `unknown`. One item, then the
`classification_complete` of a later item whose classification failed (its
`item_detected`, seq 10, left out):

```json
{"seq":7,"distance_cm":8.47,"item_detected":true,"led_on":true,"classification":"unknown","trash_probability":0.0000,"rssi":-61,"uptime_s":412,"event":"item_detected"}
{"seq":8,"distance_cm":8.47,"item_detected":true,"led_on":false,"classification":"trash","trash_probability":0.8828,"rssi":-61,"uptime_s":413,"event":"classification_complete"}
{"seq":9,"distance_cm":-1.00,"item_detected":false,"led_on":false,"classification":"unknown","trash_probability":0.0000,"rssi":-60,"uptime_s":431,"event":"item_removed"}
{"seq":11,"distance_cm":8.53,"item_detected":true,"led_on":false,"classification":"unknown","trash_probability":0.0000,"rssi":-61,"uptime_s":502,"event":"classification_complete","classify_error":"NOT_READY","classify_error_detail":"ESP_ERR_NO_MEM"}
```

The code bounds the longest message at 277 bytes. The bin formats it in a
384-byte buffer, and PubSubClient's 512-byte buffer also holds the topic and
header; a message that does not fit is logged and not sent. Consumers should
ignore fields they do not know: the payload has grown before (`event` and the
error fields came on 2026-11-13).
