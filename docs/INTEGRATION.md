# 147-smart-bin: integrating the database server

Status 2026-11-30: the server is built and tested, and SSH takes keys only.
Still to do, both the team's: the ingest flows (section 3) and the EMQX
integration (section 4).

This is the team's how-to. The plan and its decisions are in
`docs/DEPLOY.md`; the tables are in `firmware/db/schema.sql`. This file holds
no secrets: for each one it says where it lives on the server, and Stanley
hands it out over a private channel.

The bin, its firmware, the EMQX broker and the laptop dashboard do not
change. The new part is one extra path for every message:

```
bin ──MQTT──▶ EMQX Cloud ──HTTP rule──▶ https://147smartbinuci.duckdns.org/ingest/<kind>
                                         Caddy (checks X-Smartbin-Secret)
                                           └▶ Node-RED 127.0.0.1:1880 (one flow per kind)
                                                └▶ PostgreSQL 127.0.0.1:5432, database smartbin
```

## 1. What runs on the server

| | |
|---|---|
| Name | `147smartbinuci.duckdns.org` (DuckDNS) |
| Address | `108.61.86.86` (IPv4 only) |
| Machine | Vultr VC2, US East: 1 vCPU, 1 GB RAM + 2.3 GB swap, 23 GB disk |
| System | Debian 13; security updates install themselves |
| Admin login | `linuxuser` over SSH, by key, sudo without a password |

Measured after setup, before the team's flows: 438 MiB of 961 MiB RAM in
use, 6.8 GB of 23 GB disk.

### Services

| Service | Listens on | Job | Restart | Logs |
|---|---|---|---|---|
| Caddy 2.6 (Debian package) | public 80, 443 | HTTPS with an automatic Let's Encrypt certificate; checks the secret header; passes `/ingest/*` and `/editor/*` to Node-RED | `sudo systemctl reload caddy` after a Caddyfile edit; `restart` after a `caddy.env` edit | `sudo journalctl -u caddy -n 100` |
| Node-RED 5.0.9 (Docker image `nodered/node-red:5.0.9`) | 127.0.0.1:1880 | the ingest flows, and the editor | `sudo docker restart node-red`; after an env file or image change `sudo docker compose -f /opt/smartbin/compose.yaml up -d --force-recreate` | `sudo docker logs --tail 100 node-red` |
| PostgreSQL 17 (Debian package) | 127.0.0.1:5432 | database `smartbin` | `sudo systemctl restart postgresql` | `sudo tail -n 100 /var/log/postgresql/postgresql-17-main.log` |
| OpenSSH | public 22 | admin access and database tunnels | `sudo systemctl reload ssh` | `sudo journalctl -u ssh -n 100` |

The firewall (`ufw`) lets in 22, 80 and 443 only. Every service is set to
start at boot (a reboot after setup has not been tried yet). Caddy writes no access log, so requests and their
headers are not recorded anywhere.

### What the public address answers

| Request | Answer |
|---|---|
| `POST /ingest/<kind>` with the right `X-Smartbin-Secret` | passed to Node-RED; Caddy removes the header first, so flows never see it |
| `/ingest/...` without the header, or with a wrong one | `403 missing or wrong X-Smartbin-Secret` |
| a body over 64 KB with the secret | refused; Caddy 2.6 reports this as `502` |
| `/editor/` | the Node-RED editor, behind its login |
| anything else | `404` |
| `http://...` | redirected to `https://` |

### Files

| Path | What it is |
|---|---|
| `/etc/smartbin/` | every secret, root only (section 2) |
| `/opt/smartbin/compose.yaml` | the Node-RED container: image, host network, env file, data folder |
| `/opt/smartbin/node-red/data/` | Node-RED's data: `settings.js`, `flows.json`, `flows_cred.json` (encrypted), installed palette nodes, `editor-users.json` (password hashes) |
| `/usr/local/sbin/smartbin-editor-user` | adds, resets, removes and lists editor logins |
| `/etc/caddy/Caddyfile` | the routes above; the secret comes in as `{$SMARTBIN_INGEST_SECRET}` |
| `/etc/systemd/system/caddy.service.d/smartbin.conf` | loads `caddy.env`, refuses to start Caddy with an empty secret, and starts Caddy without `--environ` (which would print the secret to the journal) |
| `/etc/postgresql/17/main/conf.d/10-smartbin.conf` | `listen_addresses = '127.0.0.1'`, `scram-sha-256` passwords |
| `/opt/smartbin/db/schema.sql` | the copy of `firmware/db/schema.sql` that was loaded |
| `/opt/smartbin/db/import-csv.sh`, `/opt/smartbin/db/import/` | the CSV importer and the two 72 h runs it loaded (section 6) |
| `/etc/docker/daemon.json` | container logs capped at 3 × 10 MB |
| `/etc/ssh/sshd_config.d/10-smartbin.conf` | SSH by key only, no root login |
| `/etc/sudoers.d/90-smartbin-linuxuser` | sudo without a password for `linuxuser` |

## 2. Access

### Credentials

| Credential | Lives in (on the server) | Who needs it | How to get it |
|---|---|---|---|
| SSH key | your own laptop; the public half in `/home/linuxuser/.ssh/authorized_keys` | admins; analysts (tunnel only) | send Stanley your **public** key (below) |
| Node-RED editor login | `/etc/smartbin/editor-logins/<name>.pass`; the hash in `editor-users.json` | whoever builds flows | Stanley runs `sudo smartbin-editor-user add <name>` |
| `X-Smartbin-Secret` | `/etc/smartbin/caddy.env` | whoever sets up EMQX (section 4) | Stanley: `sudo sed -n 's/^SMARTBIN_INGEST_SECRET=//p' /etc/smartbin/caddy.env` |
| `smartbin_reader` password | `/etc/smartbin/db-reader.pass` | analysts | Stanley: `sudo cat /etc/smartbin/db-reader.pass` |
| `smartbin_writer` password | `PGPASSWORD` in `/etc/smartbin/nodered.env` | Node-RED only | nobody needs to read it |
| `NODE_RED_CREDENTIAL_SECRET` | `/etc/smartbin/nodered.env` | Node-RED only (encrypts `flows_cred.json`) | nobody needs to read it |
| `smartbin_owner` password | `/etc/smartbin/db-owner.pass` | schema changes and deletes | admins use `sudo -u postgres psql -d smartbin` and `SET ROLE smartbin_owner;` instead |
| DuckDNS token | the DuckDNS account | the account owner | not on the server |
| Vultr root password | the Vultr dashboard | recovery through Vultr's web console only | not usable over SSH |

Never put any of these in the repository (not even this private one; a
Discord webhook already had to be scrubbed from its history once), in issues,
in chat logs or in screenshots.

### SSH keys

Make a key pair on your laptop if you have none:
`ssh-keygen -t ed25519 -C "<your name>-laptop"` (keep the passphrase). Send
Stanley the one line in `~/.ssh/id_ed25519.pub`. Never send the file
without `.pub`.

Stanley adds it to `/home/linuxuser/.ssh/authorized_keys` as one of two kinds
of line (`sudo nano /home/linuxuser/.ssh/authorized_keys`):

```
# admin: full shell with sudo
ssh-ed25519 AAAA...rest-of-key alice-laptop

# analyst: a tunnel to PostgreSQL and nothing else (no shell, no other ports)
restrict,port-forwarding,permitopen="127.0.0.1:5432",command="/usr/sbin/nologin" ssh-ed25519 AAAA...rest-of-key bob-laptop
```

The analyst line was tested on this server: a shell login gets "This
account is currently not available", a tunnel to 5432 works, and a tunnel
to 1880 is refused. An admin line gives full root through sudo. To remove
someone, delete their line.

### Node-RED editor logins

One login per person, at https://147smartbinuci.duckdns.org/editor/. On the
server:

```
sudo smartbin-editor-user add alice      # random password into /etc/smartbin/editor-logins/alice.pass
sudo cat /etc/smartbin/editor-logins/alice.pass
sudo smartbin-editor-user reset alice    # new password
sudo smartbin-editor-user remove alice
sudo smartbin-editor-user list
```

Each change restarts Node-RED, which pauses ingest for a few seconds. The
login `stanley` exists already. Anyone with an editor login can read
Node-RED's environment from a Function node (`env.get("PGPASSWORD")`), so
give logins only to people who may hold the team's credentials.

### Reading the database

PostgreSQL is not reachable from the internet. Open a tunnel and leave it
running:

```
ssh -N -L 5433:127.0.0.1:5432 linuxuser@147smartbinuci.duckdns.org
```

Then connect any client (psql, DBeaver, pgAdmin, pandas) to host `127.0.0.1`,
port `5433`, database `smartbin`, user `smartbin_reader`, with the reader
password. `smartbin_reader` can only read; `smartbin_writer` (Node-RED) can
only add rows.

```sql
-- the latest 20 messages, in California time
SELECT received_at AT TIME ZONE 'America/Los_Angeles' AS ca_time,
       event, classification, trash_probability, distance_cm
FROM telemetry ORDER BY received_at DESC LIMIT 20;

-- classifications per day
SELECT (received_at AT TIME ZONE 'America/Los_Angeles')::date AS day, classification, count(*)
FROM telemetry WHERE event = 'classification_complete'
GROUP BY 1, 2 ORDER BY 1, 2;

-- telemetry that arrived without its signature (should be 0)
SELECT count(*) FROM telemetry_signed WHERE signature IS NULL;
```

## 3. Ingest flows in Node-RED (DEPLOY.md step 5)

Four endpoints, one per message kind. Each is the same chain of four nodes.

| Endpoint (EMQX posts here) | `http in` URL | Topic | Table |
|---|---|---|---|
| `/ingest/telemetry` | `/telemetry` | `iot/T20/telemetry` | `telemetry` |
| `/ingest/signature` | `/signature` | `iot/T20/telemetry/sig` | `signatures` |
| `/ingest/status` | `/status` | `iot/T20/status` | `status` |
| `/ingest/pubkey` | `/pubkey` | `iot/T20/pubkey` | `other_messages` |

Node-RED adds the `/ingest` part itself (`httpNodeRoot`), so the `http in`
URL is `/telemetry`, not `/ingest/telemetry`.

### 3.1 Install the PostgreSQL node

In the editor: menu (☰) → Manage palette → Install → search
`node-red-contrib-postgresql` → Install. npm runs inside the container on the
server; on 1 GB of RAM this can take a minute or two. This document was
written against version 0.16.2 (its editor and runtime files were read; it
was not installed or run).

### 3.2 One database connection for all four flows

Drag in a `postgresql` node, open it, and next to Server choose to add a
new server, then the pencil. Set every field to read an environment
variable (the type selector to the left of each field). Do not type the real
values; they are already in Node-RED's environment, from
`/etc/smartbin/nodered.env`.

| Field | Type | Value |
|---|---|---|
| Name | | `smartbin writer` |
| Host | env variable | `PGHOST` |
| Port | env variable | `PGPORT` |
| Database | env variable | `PGDATABASE` |
| SSL | | `false` (the database is on the same machine) |
| User (Security tab) | env variable | `PGUSER` |
| Password (Security tab) | env variable | `PGPASSWORD` |

### 3.3 Wiring

For each row of the table above:

```
[http in] ──▶ [function] ──▶ [postgresql] ──▶ [http response]
 POST          the code       Server: smartbin writer         Status code: 200
 /telemetry    in 3.4         Query: the SQL in 3.4
```

And once on the same tab, for all four:

```
[catch] ──▶ [http response]
 Catch errors from: all nodes      Status code: 500
```

Then Deploy. The 200 goes out only after the row is stored. If the insert
fails, the PostgreSQL node raises an error, the Catch node picks up the
message, and EMQX gets a 500 with the error text. A message whose body is not
what the EMQX rule should send also ends in a 500 (the Function code calls
`node.error`).

Leave the PostgreSQL node's other options at their defaults, and leave
mustache templates out of the query: values travel as `msg.params`
(`$1`, `$2`, ...), never pasted into the SQL text.

### 3.4 Code and SQL for each endpoint

The code and SQL below were tested as they stand: the Function bodies ran
on bodies shaped like the EMQX rule output (normal messages, a classifier
error, a payload that is not JSON, wrong field types, a nested
`flags.retain`, a payload decoded by mistake), and the resulting
`msg.params` went through these exact INSERTs as `smartbin_writer` on the
server, in a transaction that was rolled back.

What the code relies on, from the EMQX rule (section 4): a JSON body with
`clientid`, `username`, `topic`, `qos`, `retain`, `payload` and
`publish_received_at`, where `payload` is a JSON **string** holding the
bytes the bin sent. The code stores that string untouched in `raw_payload`,
because the bin's ES256 signature covers those exact bytes; it reads the
typed columns from a parsed copy. A payload that does not parse is still
stored, with the typed columns left NULL.

**telemetry**: Function

```javascript
// Telemetry: EMQX rule output -> msg.params for the INSERT.
const b = msg.payload;
if (!b || typeof b !== "object" || typeof b.payload !== "string") {
    node.error("not the EMQX rule output (payload must be a string; check the rule and the Content-Type)", msg);
    return null;
}
const raw = b.payload;   // stored exactly as received: never JSON.stringify it again
const num = v => (typeof v === "number" && Number.isFinite(v)) ? v : null;
const str = v => (typeof v === "string") ? v : null;
const base = [
    num(b.publish_received_at),  // $1 ms since 1970, the broker clock
    str(b.clientid),             // $2
    str(b.username),             // $3
    b.topic,                     // $4
    b.qos,                       // $5
    b.retain === true || b.retain === "true" || (b.flags != null && b.flags.retain === true)  // $6
];
let p = null;
try { p = JSON.parse(raw); } catch (e) { }   // a bad payload is still stored in raw_payload
if (p === null || typeof p !== "object") p = {};
const int = v => Number.isSafeInteger(v) ? v : null;
const small = v => (Number.isInteger(v) && v >= -32768 && v <= 32767) ? v : null;
const bool = v => (typeof v === "boolean") ? v : null;
msg.params = base.concat([
    int(p.seq),                    // $7
    small(p.rssi),                 // $8
    int(p.uptime_s),               // $9
    str(p.event),                  // $10
    num(p.distance_cm),            // $11
    bool(p.item_detected),         // $12
    bool(p.led_on),                // $13
    str(p.classification),         // $14
    num(p.trash_probability),      // $15
    str(p.classify_error),         // $16
    str(p.classify_error_detail),  // $17
    raw                            // $18
]);
return msg;
```

**telemetry**: Query

```sql
INSERT INTO telemetry (received_at, publisher_clientid, publisher_username, topic, qos, retain, seq, rssi, uptime_s, event, distance_cm, item_detected, led_on, classification, trash_probability, classify_error, classify_error_detail, raw_payload)
VALUES (COALESCE(to_timestamp($1::float8 / 1000), now()), $2, $3, $4, $5, $6, $7, $8, $9, $10, $11, $12, $13, $14, $15, $16, $17, $18);
```

**signature**: Function

```javascript
// Signature: EMQX rule output -> msg.params for the INSERT.
const b = msg.payload;
if (!b || typeof b !== "object" || typeof b.payload !== "string") {
    node.error("not the EMQX rule output (payload must be a string; check the rule and the Content-Type)", msg);
    return null;
}
const raw = b.payload;   // stored exactly as received: never JSON.stringify it again
const num = v => (typeof v === "number" && Number.isFinite(v)) ? v : null;
const str = v => (typeof v === "string") ? v : null;
const base = [
    num(b.publish_received_at),  // $1 ms since 1970, the broker clock
    str(b.clientid),             // $2
    str(b.username),             // $3
    b.topic,                     // $4
    b.qos,                       // $5
    b.retain === true || b.retain === "true" || (b.flags != null && b.flags.retain === true)  // $6
];
let p = null;
try { p = JSON.parse(raw); } catch (e) { }   // a bad payload is still stored in raw_payload
if (p === null || typeof p !== "object") p = {};
const int = v => Number.isSafeInteger(v) ? v : null;
msg.params = base.concat([
    int(p.seq),   // $7
    str(p.alg),   // $8
    str(p.sig),   // $9
    raw           // $10
]);
return msg;
```

**signature**: Query

```sql
INSERT INTO signatures (received_at, publisher_clientid, publisher_username, topic, qos, retain, seq, algorithm, signature, raw_payload)
VALUES (COALESCE(to_timestamp($1::float8 / 1000), now()), $2, $3, $4, $5, $6, $7, $8, $9, $10);
```

**status** and **pubkey**: the same Function for both

```javascript
// Status and pubkey: EMQX rule output -> msg.params for the INSERT.
const b = msg.payload;
if (!b || typeof b !== "object" || typeof b.payload !== "string") {
    node.error("not the EMQX rule output (payload must be a string; check the rule and the Content-Type)", msg);
    return null;
}
const raw = b.payload;   // stored exactly as received: never JSON.stringify it again
const num = v => (typeof v === "number" && Number.isFinite(v)) ? v : null;
const str = v => (typeof v === "string") ? v : null;
const base = [
    num(b.publish_received_at),  // $1 ms since 1970, the broker clock
    str(b.clientid),             // $2
    str(b.username),             // $3
    b.topic,                     // $4
    b.qos,                       // $5
    b.retain === true || b.retain === "true" || (b.flags != null && b.flags.retain === true)  // $6
];
msg.params = base.concat([raw]);   // $7
return msg;
```

**status**: Query (the status word is stored twice: as `status` and as `raw_payload`)

```sql
INSERT INTO status (received_at, publisher_clientid, publisher_username, topic, qos, retain, status, raw_payload)
VALUES (COALESCE(to_timestamp($1::float8 / 1000), now()), $2, $3, $4, $5, $6, $7, $7);
```

**pubkey**: Query

```sql
INSERT INTO other_messages (received_at, publisher_clientid, publisher_username, topic, qos, retain, raw_payload)
VALUES (COALESCE(to_timestamp($1::float8 / 1000), now()), $2, $3, $4, $5, $6, $7);
```

`received_via` is left out on purpose: it defaults to `'emqx-http'`.

### 3.5 After it works

Node-RED's data has no backup (an accepted risk, DEPLOY.md). Export the four
flows (☰ → Export → All flows → Download) and commit the file to the repo,
for example as `firmware/nodered/ingest-flows.json`. With the connection set
to environment variables, the export holds no secret. Check it for
`password` before committing anyway.

## 4. EMQX HTTP integration (DEPLOY.md step 6)

Done in the EMQX Cloud console of the deployment the bin uses
(`*.ala.us-east-1.emqxsl.com`). The labels below follow EMQX's own docs and
have not been tried on this deployment, so expect small differences in the
console.

1. **Connector** (Data Integration → HTTP Server):
   - URL: `https://147smartbinuci.duckdns.org`
   - Headers: `X-Smartbin-Secret` = the secret from Stanley, and
     `Content-Type` = `application/json`
   - TLS: on, with server certificate verification on, and the CA
     certificate set to `docs/emqx-ca.pem` (upload the file, or paste its
     whole text: both certificates, BEGIN and END lines included). EMQX has
     no built-in list of trusted roots, so with verification on and no CA
     the connector fails with `options incompatible`,
     `{verify,verify_peer}`, `{cacerts,undefined}`. If there is an SNI
     field, set it to `147smartbinuci.duckdns.org`. Do not switch
     verification off instead: the connector would then send the secret to
     anyone who manages to answer for the name.

   `docs/emqx-ca.pem` holds Let's Encrypt's two roots, both public:

   | Root | SHA-256 fingerprint | Expires |
   |---|---|---|
   | ISRG Root X1 | `96:BC:EC:06:26:49:76:F3:74:60:77:9A:CF:28:C5:A7:CF:E8:A3:C0:AA:E1:1A:8F:FC:EE:05:C0:BD:DF:08:C6` | 2035-06-04 |
   | ISRG Root X2 | `69:72:9B:8E:15:A8:6E:FC:17:7A:57:AF:B7:17:1D:FC:64:AD:D2:8C:2F:CA:8C:F1:50:7E:34:45:3C:CB:14:70` | 2040-09-17 |

   The server's chain today: our certificate ← YE1 ← Root YE ← ISRG Root X2
   ← ISRG Root X1. With only this file trusted, `openssl verify` accepts the
   chain and curl connects (checked 2026-11-30); EMQX's own TLS library was
   not tried.
2. **One rule per topic**, four in all. The rule for telemetry:

   ```sql
   SELECT clientid, username, topic, qos, flags.retain AS retain, payload, publish_received_at
   FROM "iot/T20/telemetry"
   ```

   The other three are the same with `FROM "iot/T20/telemetry/sig"`,
   `FROM "iot/T20/status"` and `FROM "iot/T20/pubkey"`. A topic in `FROM`
   matches only itself, so the telemetry rule does not catch `/sig`.
3. **Action** for each rule: the connector above, method `POST`, URL path
   `/ingest/telemetry` (or `/signature`, `/status`, `/pubkey`), and the
   **body left empty**. EMQX's docs say an empty body sends every field the
   rule selects as one JSON object, `payload` included as a string, which is
   what the Function code expects. Do not write a body template by hand: a
   `${payload}` placed inside JSON breaks on the first quote in the payload.
   Never select `payload.something` either: that makes EMQX decode the
   payload, and then the stored bytes no longer match the signature.

Load: about 20,000 messages a month (from the 72 h logs), against the free
quota of 1 million rule actions a month in EMQX's docs (older docs; check the
console).

If the server is down, EMQX may retry for a while; whether Serverless retries
is not checked. Messages lost during an outage are an accepted risk.

## 5. End-to-end check (DEPLOY.md step 8)

### 5.1 Without the bin

From any machine, with the secret in a shell variable (`read -rs SECRET`,
then paste; it is not echoed):

```
curl -i https://147smartbinuci.duckdns.org/ingest/status \
  -H "X-Smartbin-Secret: $SECRET" -H 'Content-Type: application/json' \
  -d '{"clientid":"curl-test","username":"curl","topic":"iot/T20/status","qos":0,"retain":false,"payload":"online","publish_received_at":1764570000000}'
```

Expect `HTTP/2 200` and one new row in `status` with
`publisher_clientid = 'curl-test'`. Without the `X-Smartbin-Secret` line,
expect `403`. Do the same for the other three endpoints with their topics.
Remove the test rows afterwards (Node-RED and the reader cannot delete; an
admin can):

```
sudo -u postgres psql -d smartbin -c "SET ROLE smartbin_owner; DELETE FROM telemetry WHERE publisher_clientid = 'curl-test'; DELETE FROM signatures WHERE publisher_clientid = 'curl-test'; DELETE FROM status WHERE publisher_clientid = 'curl-test'; DELETE FROM other_messages WHERE publisher_clientid = 'curl-test';"
```

### 5.2 With the bin running

```sql
-- rows arriving through EMQX, newest first
SELECT received_at, publisher_clientid, event, seq FROM telemetry
WHERE received_via = 'emqx-http' ORDER BY id DESC LIMIT 10;

-- each telemetry row paired with its signature (signature should never be NULL)
SELECT id, seq, signature IS NOT NULL AS signed FROM telemetry_signed
WHERE received_via = 'emqx-http' ORDER BY id DESC LIMIT 10;
```

`publisher_clientid` should read `smartbin-XXXXXXXX`. `retain` should be
true on status and pubkey rows: the bin publishes `online`, `offline` (also
its Last Will, at QoS 1) and its key as retained (`main.cpp`).

### 5.3 Checking the signatures

With the tunnel from section 2 open, export the signed telemetry and check
each signature against the bin's published key. This is the check that ran
on the imported 72 h data (1,553 of 1,553 verified).

```
psql "host=127.0.0.1 port=5433 dbname=smartbin user=smartbin_reader" -c "\copy (SELECT t.id, t.raw_payload, t.signature, k.pubkey_hex FROM telemetry_signed t JOIN device_pubkey k ON k.topic = regexp_replace(t.topic, '/telemetry\$', '/pubkey') WHERE t.signature IS NOT NULL ORDER BY t.id) TO 'signed.csv' WITH (FORMAT csv)"
```

```python
# pip install cryptography
import csv
from cryptography.hazmat.primitives.asymmetric import ec, utils
from cryptography.hazmat.primitives import hashes
from cryptography.exceptions import InvalidSignature

ok = bad = 0
keys = {}
with open("signed.csv", newline="") as fh:
    for row_id, raw, sig, pub in csv.reader(fh):
        if pub not in keys:   # 128 hex digits: X||Y of the ATECC608A's P-256 key
            keys[pub] = ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(), b"\x04" + bytes.fromhex(pub))
        r, s = int(sig[:64], 16), int(sig[64:], 16)   # the bin sends r||s in hex
        try:
            keys[pub].verify(utils.encode_dss_signature(r, s), raw.encode(), ec.ECDSA(hashes.SHA256()))
            ok += 1
        except InvalidSignature:
            bad += 1
            print("bad signature on telemetry id", row_id)
print(f"verified {ok}, failed {bad}")
```

## 6. Running it (DEPLOY.md step 9)

Already in the database: the two 72 h test runs, imported with
`received_via = 'csv-import'` (telemetry 1,553, signatures 1,553, status 6,
other_messages 5; 2026-11-21 06:39 to 2026-11-26 08:07 UTC). They have no
`publisher_*` values, and their `retain`/`qos` are the logger's view (see the
schema comments). Leave them out with `WHERE received_via = 'emqx-http'`.
Re-running `sudo /opt/smartbin/db/import-csv.sh /opt/smartbin/db/import/*/`
replaces them.

Automatic:
- Debian security updates, for the system, PostgreSQL, Caddy and Docker
  (`unattended-upgrades`).
- The HTTPS certificate: Caddy renews it before it expires (the first one
  runs to 2027-02-28). Let's Encrypt can change the chain at a renewal. If
  the EMQX connector then fails with an unknown-CA error, list the chain:
  ```
  echo | openssl s_client -showcerts -connect 147smartbinuci.duckdns.org:443 -servername 147smartbinuci.duckdns.org 2>/dev/null | grep -E '^ *[0-9]+ s:|^ +i:'
  ```
  The root named on the last `i:` line must be in `docs/emqx-ca.pem`, and
  the connector's CA field must hold the updated file.

Someone's job:
- **Reboot after kernel updates.** When `/var/run/reboot-required` exists,
  run `sudo reboot`. Every service is set to start at boot (not yet tried
  after setup, so check the editor and a test POST afterwards).
- **Node-RED updates.** The image is pinned to `5.0.9` and does not update
  itself. To upgrade, change the tag in `/opt/smartbin/compose.yaml`, then
  `sudo docker compose -f /opt/smartbin/compose.yaml pull` and
  `sudo docker compose -f /opt/smartbin/compose.yaml up -d`. Palette nodes
  and flows stay, because they live in the data folder.
- **Disk:** `df -h /` now and then.
- **The VPS bill**, and the DuckDNS name: it has to keep pointing at
  `108.61.86.86`.
- **Accepted risks** (DEPLOY.md): no backups; messages lost while the VPS or
  DuckDNS is down; the editor login page is public.

Changing a secret:
- **Ingest secret:** write a new one, restart Caddy, then put it in the EMQX
  connector. Messages in between get 403.
  ```
  sudo sh -c 'umask 077; printf "SMARTBIN_INGEST_SECRET=%s\n" "$(od -An -tx1 -N24 /dev/urandom | tr -d " \n")" > /etc/smartbin/caddy.env'
  sudo systemctl restart caddy
  ```
- **Writer password:** in `sudo -u postgres psql`, run
  `\password smartbin_writer` and enter a new password; put the same value in
  `PGPASSWORD` with `sudoedit /etc/smartbin/nodered.env`; then
  `sudo docker compose -f /opt/smartbin/compose.yaml up -d --force-recreate`.
  A plain `docker restart` does not reread the env file.
- **Reader password:** `\password smartbin_reader` in the same way, then
  update `/etc/smartbin/db-reader.pass` and tell the analysts.
- **Editor password:** `sudo smartbin-editor-user reset <name>`.
