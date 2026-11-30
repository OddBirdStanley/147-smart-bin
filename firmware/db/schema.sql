-- 147-smart-bin: database for the MQTT messages that the logger
-- (firmware/src/mqtt_logger.py) receives. There is one table for each CSV
-- file the logger writes today.
--
-- Dialect: PostgreSQL 13 or newer. Hosted PostgreSQL (Supabase, Neon, RDS
-- and so on) works the same way. Tested on PostgreSQL 17 with both 72 h
-- test logs (1,553 telemetry messages). The logger does not write here yet.
--
-- To create the tables in an empty database:
--   psql -d <database> -v ON_ERROR_STOP=1 -f firmware/db/schema.sql
--
-- Columns shared by all four tables:
--   id                  the primary key, numbered by the database. seq cannot
--                       be the key: the bin keeps its counter in RAM, so it
--                       starts again at 1 on every boot (main.cpp:
--                       uint32_t seqNo = 0), and the two 72 h runs already
--                       share seq 1..578. Status and pubkey messages carry no
--                       seq at all.
--   received_at         when the logger received the message. TIMESTAMPTZ
--                       stores the moment itself; to show California time use
--                       received_at AT TIME ZONE 'America/Los_Angeles'. The
--                       logger can pass its ISO string, offset included
--                       ('2026-11-22T23:52:03-08:00').
--   logger_username     the MQTT login of the subscriber that stored the row,
--                       for example 'PythonLoggerCredential'. This is NOT the
--                       publisher: MQTT 3.1.1 does not tell a subscriber who
--                       published a message.
--   publisher_clientid  the publisher, when the writer knows it. The bin
--   publisher_username  connects as 'smartbin-XXXXXXXX'. Only something on
--                       the broker side (an EMQX rule) can fill these; the
--                       Python logger leaves them NULL.
--   topic, qos, retain  as delivered to the logger. qos is the lower of the
--                       publish QoS and the logger's subscription (0 today).
--                       retain = true means the broker replayed a stored
--                       message when the logger subscribed. Live messages
--                       always arrive with retain = false, even the ones the
--                       bin publishes as retained.
--   raw_payload         the payload exactly as received. TEXT rather than
--                       JSONB, because the signature covers these exact
--                       bytes and JSONB would reformat them.
--
-- Columns that can be missing from a payload are nullable. A message that
-- breaks a constraint would be lost, so no constraint depends on the payload.

BEGIN;

-- iot/<team>/telemetry: one JSON object per heartbeat or event.
CREATE TABLE telemetry (
    id                    BIGINT GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    received_at           TIMESTAMPTZ NOT NULL DEFAULT now(),
    logger_username       TEXT        NOT NULL,
    publisher_clientid    TEXT,
    publisher_username    TEXT,
    topic                 TEXT        NOT NULL,
    qos                   SMALLINT    NOT NULL CHECK (qos BETWEEN 0 AND 2),
    retain                BOOLEAN     NOT NULL,
    seq                   BIGINT,       -- per boot, from 1; uint32 on the bin
    rssi                  SMALLINT,     -- dBm
    uptime_s              BIGINT,       -- seconds since boot
    -- The bin's own fields. Today they exist only inside raw_payload.
    event                 TEXT,         -- heartbeat | item_detected | classification_complete | item_removed | manual
    distance_cm           REAL,
    item_detected         BOOLEAN,
    led_on                BOOLEAN,
    classification        TEXT,         -- trash | recyclable | unknown
    trash_probability     REAL,         -- 0..1, 4 decimals on the wire
    classify_error        TEXT,         -- only when a classification failed
    classify_error_detail TEXT,
    raw_payload           TEXT        NOT NULL
);
CREATE INDEX telemetry_received_at_idx ON telemetry (received_at);
CREATE INDEX telemetry_seq_idx         ON telemetry (seq);

-- iot/<team>/telemetry/sig: {"seq":N,"alg":"ES256","sig":"<128 hex>"}, sent
-- right after the telemetry message with the same seq.
CREATE TABLE signatures (
    id                 BIGINT GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    received_at        TIMESTAMPTZ NOT NULL DEFAULT now(),
    logger_username    TEXT        NOT NULL,
    publisher_clientid TEXT,
    publisher_username TEXT,
    topic              TEXT        NOT NULL,
    qos                SMALLINT    NOT NULL CHECK (qos BETWEEN 0 AND 2),
    retain             BOOLEAN     NOT NULL,
    seq                BIGINT,
    algorithm          TEXT,          -- 'ES256'
    signature          TEXT,          -- hex r||s, ECDSA P-256 over SHA-256 of the telemetry raw_payload
    raw_payload        TEXT        NOT NULL
);
CREATE INDEX signatures_seq_idx ON signatures (seq);

-- iot/<team>/status: the bare word "online", or "offline" (the Last Will).
-- Neither carries a seq.
CREATE TABLE status (
    id                 BIGINT GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    received_at        TIMESTAMPTZ NOT NULL DEFAULT now(),
    logger_username    TEXT        NOT NULL,
    publisher_clientid TEXT,
    publisher_username TEXT,
    topic              TEXT        NOT NULL,
    qos                SMALLINT    NOT NULL CHECK (qos BETWEEN 0 AND 2),
    retain             BOOLEAN     NOT NULL,
    status             TEXT        NOT NULL,   -- equal to raw_payload
    raw_payload        TEXT        NOT NULL
);
CREATE INDEX status_received_at_idx ON status (received_at);

-- Any other topic. Today that is only iot/<team>/pubkey: 128 hex digits
-- (X||Y of the ATECC608A's P-256 key, slot 0), published retained on each
-- connect, with no seq.
CREATE TABLE other_messages (
    id                 BIGINT GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    received_at        TIMESTAMPTZ NOT NULL DEFAULT now(),
    logger_username    TEXT        NOT NULL,
    publisher_clientid TEXT,
    publisher_username TEXT,
    topic              TEXT        NOT NULL,
    qos                SMALLINT    NOT NULL CHECK (qos BETWEEN 0 AND 2),
    retain             BOOLEAN     NOT NULL,
    seq                BIGINT,                 -- only if the payload is JSON with a seq
    raw_payload        TEXT        NOT NULL
);
CREATE INDEX other_messages_topic_idx ON other_messages (topic, received_at);

-- Each telemetry row with its signature (NULL if none arrived). seq alone is
-- ambiguous across boots, so the match also requires the signature to arrive
-- within 10 s of the telemetry, on the matching /sig topic. A rebooted bin
-- needs about 28 s before its first message (seq 1 came at uptime_s 28 in the
-- second run), so two boots cannot both have the same seq inside that window.
CREATE VIEW telemetry_signed AS
SELECT t.*,
       s.id        AS signature_id,
       s.algorithm,
       s.signature
FROM telemetry t
LEFT JOIN LATERAL (
    SELECT s.id, s.algorithm, s.signature
    FROM signatures s
    WHERE s.topic = t.topic || '/sig'
      AND s.seq = t.seq
      AND s.received_at BETWEEN t.received_at AND t.received_at + INTERVAL '10 seconds'
    ORDER BY s.received_at, s.id
    LIMIT 1
) s ON true;

-- The latest public key for each bin, for checking signatures.
CREATE VIEW device_pubkey AS
SELECT DISTINCT ON (topic)
       topic,
       raw_payload AS pubkey_hex,
       received_at
FROM other_messages
WHERE topic LIKE 'iot/%/pubkey'
ORDER BY topic, received_at DESC, id DESC;

COMMIT;

-- Suggested login for the logger: it can add rows but cannot read or change
-- them. Run as the database owner and choose your own password:
--   CREATE ROLE smartbin_logger LOGIN PASSWORD '...';
--   GRANT INSERT ON telemetry, signatures, status, other_messages TO smartbin_logger;
