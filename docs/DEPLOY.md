# 147-smart-bin: database server plan

Status (2026-11-30): built and tested; SSH takes keys only. Left: the
ingest flows (step 5) and the EMQX integration (step 6). The team's how-to
is `docs/INTEGRATION.md`. Owner: Stanley. Steps are marked
**You** (needs your accounts, money or a decision), **Claude** (done over
SSH), or **Team** (the teammates' side).

## Settled

- The server is a rented VPS. Its public name is a free DuckDNS subdomain,
  `<name>.duckdns.org`.
- The bin keeps the current EMQX Cloud Serverless broker. The firmware does
  not change: no reflash, no new certificate, no new login.
- Messages reach the server through EMQX's HTTP integration, as in the team's
  write-up: EMQX → HTTPS → Node-RED HTTP endpoints → PostgreSQL.
- PostgreSQL 17, Node-RED from its official Docker image, Caddy for HTTPS.
- Credentials are shared only within the team (see *Credentials*).
- Accepted risks (2026-11-30): downtime of the VPS or DuckDNS, and no
  backups. Neither gets a mitigation (see *Risks*).
- Claude's work ends with a single document for the team that tells them how
  to integrate it (step 10).

## Architecture

```
bin (ESP32) ──MQTT/TLS 8883──▶ EMQX Cloud Serverless ──MQTT──▶ Node-RED dashboard (laptop, unchanged)
                                       │
                                       │ HTTP integration: POST + secret header
                                       ▼
            VPS  https://<name>.duckdns.org
            ┌──────────────────────────────────────────────────────────────┐
            │ Caddy :443 (:80 for the certificate)                         │
            │   /ingest/* with the right secret header → Node-RED          │
            │   /editor/* → Node-RED editor (its own login)                │
            │   anything else → 404                                        │
            │ Node-RED 127.0.0.1:1880 (Docker, host network)               │
            │   POST /ingest/{telemetry,signature,status,pubkey} → INSERT  │
            │ PostgreSQL 17 127.0.0.1:5432, database smartbin              │
            │   tables telemetry, signatures, status, other_messages       │
            └──────────────────────────────────────────────────────────────┘
```

Each component's job:

| Component | Job |
|---|---|
| Bin | Detects an item, classifies it, publishes telemetry, signatures, status and its public key over MQTT. Unchanged. |
| EMQX | The broker, as today: logins, TLS, sends messages to subscribers, keeps retained messages, publishes the bin's Last Will. New: one rule per topic posts each message to the server, with the publisher's client ID and username. |
| DuckDNS | Gives the VPS a name, so Let's Encrypt can issue it a certificate. |
| Caddy | The only public service apart from SSH. Gets and renews the certificate itself, checks EMQX's secret header, and passes requests to Node-RED. |
| Node-RED | Four HTTP endpoints, one per message kind. Each turns a request into one `INSERT`. The editor is where the team builds and changes the flows. |
| PostgreSQL | Stores every message (`firmware/db/schema.sql`). Reachable only from the server itself. |

Ports: open to the internet 22 (SSH), 80 and 443 (Caddy). Bound to
127.0.0.1 only: 1880 (Node-RED), 5432 (PostgreSQL).

## Steps

### 0. Before anything is built (You)

1. Rent the VPS: US East (the EMQX deployment is in AWS us-east-1), about
   1 vCPU, 1–2 GB RAM, 20 GB disk (an estimate for this load), Debian 13 (it
   comes with PostgreSQL 17). Add your SSH public key at creation.
2. DuckDNS: sign in, create `<name>.duckdns.org`, set it to the VPS's IPv4
   address. Keep the DuckDNS token team-only (it can move the name).
3. If the provider has a cloud firewall: allow 22, 80, 443 inbound.
4. Access for Claude: you open an SSH ControlMaster socket in a folder
   Claude's sandbox can see (`ssh -fNM -S ~/Desktop/work/cam/.sb.sock ...`),
   and Claude runs its commands through it. The sandbox hides `~/.ssh`, the
   ssh-agent socket and `/etc/passwd`; Claude's `ssh` needs a small
   `getpwuid` preload shim for the last one.
5. Decide the items under *Open decisions*.

### 1. Base server (Claude): done 2026-11-30

Updates; a sudo user; SSH by key only, no root login; automatic security
updates; host firewall allowing only 22, 80, 443.

Done: Vultr VC2 (1 vCPU, 1 GB RAM, 23 GB disk), Debian 13, `linuxuser` with
your key and sudo without a password, `ufw` 22/80/443, `unattended-upgrades`
on. The VPS came with no key and with password and root login on, and Claude
cannot test your key (the sandbox does not see your ssh-agent), so the
key-only switch (`/etc/ssh/sshd_config.d/10-smartbin.conf`) went live only
after you had logged in as `linuxuser` with the key. Checked from outside:
root and `linuxuser` are both offered `publickey` only.

### 2. PostgreSQL (Claude): done 2026-11-30

1. Update `firmware/db/schema.sql` for the HTTP route (see *Schema changes*)
   and commit it.
2. Install PostgreSQL 17, listening on 127.0.0.1 only, `scram-sha-256` logins.
3. Database `smartbin`, owned by `smartbin_owner`. Role `smartbin_writer` for
   Node-RED, `INSERT` only. Role `smartbin_reader` for analysis, `SELECT` only.
4. Load the schema, check it with a test insert per table.

### 3. Node-RED (Claude, Team): Claude's part done 2026-11-30

Node-RED 5.0.9. Editor logins are made with `sudo smartbin-editor-user add
<name>`; the login `stanley` exists. The PostgreSQL node is the team's
palette install (decision 2).

1. Claude: the official `nodered/node-red` image (no npm on the server
   itself), data on a volume, host network, listening on 127.0.0.1:1880.
   `httpNodeRoot` = `/ingest`, `httpAdminRoot` = `/editor`, a
   `credentialSecret`, and one editor login per teammate (`adminAuth`).
2. The database login reaches Node-RED as environment variables from a
   root-only file, not typed into a flow.
3. The PostgreSQL node (`node-red-contrib-postgresql`): see *Open decisions*.

### 4. HTTPS (Claude): done 2026-11-30

Caddy with `<name>.duckdns.org`: the Let's Encrypt certificate is automatic
once DuckDNS points at the VPS and port 80 is open. Rules: `/ingest/*` only
with the right `X-Smartbin-Secret` header, `/editor/*` to Node-RED's login,
everything else 404.

As built: `147smartbinuci.duckdns.org`. `/ingest/*` without the right header
answers 403 (not 404), so a wrong secret is easy to tell from a wrong path.
Caddy removes the header before passing a request on and caps bodies at
64 KB (Caddy 2.6 reports that as 502). It starts without `--environ`, which
would print the secret to the journal.

### 5. Ingest flows (Team, or Claude on request): instructions ready

Step-by-step, with Function code and SQL tested against the server:
`docs/INTEGRATION.md` section 3.

Four flows, each an HTTP-in node, then an `INSERT`, then a reply:

| Endpoint | Topic | Table |
|---|---|---|
| `POST /ingest/telemetry` | `iot/T20/telemetry` | `telemetry` |
| `POST /ingest/signature` | `iot/T20/telemetry/sig` | `signatures` |
| `POST /ingest/status` | `iot/T20/status` | `status` |
| `POST /ingest/pubkey` | `iot/T20/pubkey` | `other_messages` |

Reply 200 after the row is stored and 500 if the insert fails, so EMQX can
see the failure. The payload goes into `raw_payload` exactly as received,
never parsed and written back out (the signature covers those bytes).
Telemetry fields are read from a parsed copy.

### 6. EMQX HTTP integration (Team): instructions ready

`docs/INTEGRATION.md` section 4.

1. A connector to `https://<name>.duckdns.org`, with the header
   `X-Smartbin-Secret: <secret>`.
2. One rule per topic above, posting to its endpoint. The body includes
   `payload` as a string, plus `topic`, `qos`, `flags.retain`, `clientid`,
   `username` and `publish_received_at`. Check the exact field names in the
   console.
3. Load: about 20,000 messages a month (from the 72 h logs), against the
   free quota of 1 million rule actions a month in EMQX's docs (older docs;
   check the console).

### 7. Backups: skipped (decided 2026-11-30)

No backups. Their absence is an accepted risk (see *Risks*). If that changes:
nightly `pg_dump`, kept 14 days on the VPS and copied off it, and one restore
test into a scratch database.

### 8. End-to-end check (Claude, Team): partly done 2026-11-30

Done: the routes from outside (404, 403 with no or a wrong secret, the
editor's login, the redirect to HTTPS, a valid certificate); with the secret
a request reaches Node-RED. Item 3: both runs imported. Item 2 on that data:
1,553 of 1,553 telemetry rows paired with their signature, none twice, all
1,553 signatures verified against `device_pubkey`, `raw_payload` identical to
the CSV. Waiting for steps 5 and 6: the one-row test per endpoint and the
live bin.

1. A test `POST` with the secret to each endpoint lands one row. Without the
   secret, Caddy refuses it.
2. With the bin running: rows arrive, and `telemetry_signed` pairs every
   telemetry row with its signature. The signatures verify against the key
   in `device_pubkey`.
3. Optional: import the two 72 h CSV runs (`received_via = 'csv-import'`).

### 9. Running it (You, Team)

Security patches and certificate renewals are automatic. Someone pays the
VPS bill, watches disk space, and reboots after kernel updates. DuckDNS
promises no uptime, which is accepted (see *Risks*); a domain of your own
(about $10 a year) is the upgrade if that changes.

### 10. Team integration document (Claude, last): done 2026-11-30, `docs/INTEGRATION.md`

Claude's last deliverable, written once its own steps are done: one
document, `docs/INTEGRATION.md`, that tells the team how to integrate
Claude's work. It is a single file, not several. It holds no secrets: for
each credential it says where it lives and that it comes from You. It
covers:

1. What runs on the VPS: services, ports, config and env files, and how to
   restart each.
2. Access: SSH keys, Node-RED editor logins, the `smartbin_reader` role.
3. The PostgreSQL palette node (decision 2) and the four ingest flows
   (step 5): how to build them, or what Claude built if asked to.
4. The EMQX connector and rules (step 6), with the exact header and body.
5. The end-to-end check (step 8) and the running duties (step 9).

## Schema changes for the HTTP route

To apply in step 2.1:

1. `logger_username` (`NOT NULL`, the logger's MQTT login) no longer has a
   value, because no subscriber logs in. Replace it with `received_via`
   (`'emqx-http'`, or `'csv-import'` for the old logs).
2. `publisher_clientid` and `publisher_username` come from the EMQX rule
   (`clientid`, `username`). They stay nullable for imported CSV rows.
3. `received_at` comes from EMQX's `publish_received_at` (the broker's
   clock), not from Node-RED's.
4. The `retain` and `qos` comments change: the rule sees the flags the bin
   published with, and there are no replays at subscribe time.

## Credentials

Shared only within the team: never in the repository (not even a private
one; a Discord webhook already had to be scrubbed from its history once), not
in issues, chat logs or screenshots, and not shown to Claude. Claude generates
them on the server into root-only files and never prints them. You take them
from there and share them through a private channel the team picks.

| Credential | Lives in | Used by |
|---|---|---|
| VPS SSH keys | each person's machine; public halves on the VPS | You, Claude, teammates who need shell access |
| DuckDNS token | DuckDNS account | whoever owns the account |
| `smartbin_owner` password | root-only file on the VPS | admin work |
| `smartbin_writer` password | root-only env file for Node-RED | Node-RED |
| `smartbin_reader` password | root-only file on the VPS | analysis |
| Node-RED editor logins (one each) | Node-RED settings, password hashes only | teammates |
| Node-RED `credentialSecret` | root-only env file | Node-RED (encrypts stored node credentials) |
| `X-Smartbin-Secret` | root-only env file for Caddy; EMQX connector | Caddy, EMQX |
| EMQX MQTT logins | EMQX console; the bin's NVS | unchanged |

## Open decisions

| # | Question | Default if nobody objects |
|---|---|---|
| 1 | The schema changes above | Applied 2026-11-30 (`received_via` defaults to `'emqx-http'`) |
| 2 | The PostgreSQL node needs npm. Install it from the editor's palette (npm runs in the container on the VPS), or bake it into a custom image? | Palette install by the team |
| 3 | Editor reachable at `/editor/` behind Node-RED's login, or only through an SSH tunnel? | `/editor/` with per-person logins |
| 4 | Off-server backup destination: provider snapshots or a storage bucket | Decided 2026-11-30: no backups (accepted risk, step 7 skipped) |
| 5 | VPS provider, and who owns the DuckDNS account | Vultr (VC2, US East); DuckDNS `147smartbinuci.duckdns.org`, yours |

## Risks

Accepted on 2026-11-30 and ignored, with no mitigation planned:

- A server outage: messages sent while the VPS is down may be lost. EMQX's
  HTTP action may retry; this is not checked for Serverless.
- DuckDNS is free with no uptime promise. If its DNS fails, EMQX cannot reach
  the server. The bin and the dashboard keep working.
- No backups: if the VPS or its disk is lost, the stored data is lost with it.

Still open:

- The editor is a public login page if decision 3 stays at its default:
  strong passwords, one per person.
