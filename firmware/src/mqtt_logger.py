
import os
import csv
import json
import ssl
import time
from pathlib import Path
from datetime import datetime
from zoneinfo import ZoneInfo

import certifi
import paho.mqtt.client as mqtt


# ==========================================
# EMQX CLOUD CONFIGURATION
# ==========================================

MQTT_BROKER = "pea88981.ala.us-east-1.emqxsl.com"
MQTT_PORT = 8883

MQTT_USERNAME = os.environ.get("MQTT_USERNAME", "")
MQTT_PASSWORD = os.environ.get("MQTT_PASSWORD", "")

MQTT_CLIENT_ID = "T20-python-audit-logger"
MQTT_TOPIC = "iot/#"
MQTT_QOS = 0


# ==========================================
# CSV CONFIGURATION
# ==========================================

LOG_DIR = Path("mqtt_logs")
LOG_DIR.mkdir(exist_ok=True)

TELEMETRY_FILE = LOG_DIR / "telemetry.csv"
SIGNATURE_FILE = LOG_DIR / "signatures.csv"
STATUS_FILE = LOG_DIR / "status.csv"
OTHER_FILE = LOG_DIR / "other_messages.csv"

CSV_FIELDS = [
    "received_at_california",
    "topic",
    "qos",
    "retain",
    "seq",
    "temp_c",
    "press_hpa",
    "pot_pct",
    "rssi",
    "uptime_s",
    "algorithm",
    "signature",
    "status",
    "raw_payload"
]


def get_csv_file(topic):
    if topic.endswith("/telemetry"):
        return TELEMETRY_FILE

    if topic.endswith("/telemetry/sig"):
        return SIGNATURE_FILE

    if topic.endswith("/status"):
        return STATUS_FILE

    return OTHER_FILE


def write_csv(topic, payload, qos, retain):

    filename = get_csv_file(topic)

    # Timestamp when the laptop receives the message
    california_tz = ZoneInfo("America/Los_Angeles")

    received_at = datetime.now(california_tz).isoformat(
        timespec="seconds"
    )

    # Decode JSON payload
    try:
        data = json.loads(payload.decode("utf-8"))
    except (json.JSONDecodeError, UnicodeDecodeError):
        data = {}

    # Prepare one CSV row
    row = {
        "received_at_california": received_at,
        "topic": topic,
        "qos": qos,
        "retain": retain,
        "seq": data.get("seq", ""),
        "temp_c": data.get("temp_c", ""),
        "press_hpa": data.get("press_hpa", ""),
        "pot_pct": data.get("pot_pct", ""),
        "rssi": data.get("rssi", ""),
        "uptime_s": data.get("uptime_s", ""),
        "algorithm": data.get("alg", ""),
        "signature": data.get("sig", ""),
        "status": payload.decode("utf-8", errors="replace")
                    if topic.endswith("/status") else "",
        "raw_payload": payload.decode("utf-8", errors="replace")
    }

    # Append to CSV
    file_exists = filename.exists()

    with open(filename, "a", newline="", encoding="utf-8") as f:

        writer = csv.DictWriter(
            f,
            fieldnames=CSV_FIELDS
        )

        if not file_exists or filename.stat().st_size == 0:
            writer.writeheader()

        writer.writerow(row)

        # Flush data immediately to disk
        f.flush()
        os.fsync(f.fileno())

    print(
        f"[{received_at}] "
        f"{topic} | "
        f"seq={data.get('seq', 'N/A')}"
    )


# ==========================================
# MQTT CALLBACKS
# ==========================================

def on_connect(client, userdata, flags, reason_code, properties):

    if reason_code.is_failure:
        print(f"[ERROR] MQTT connection failed: {reason_code}")
        return

    print("[CONNECTED] Successfully connected to EMQX Cloud")

    result, mid = client.subscribe(
        MQTT_TOPIC,
        qos=MQTT_QOS
    )

    print(f"[SUBSCRIBE] Topic: {MQTT_TOPIC}, result: {result}")


def on_message(client, userdata, msg):

    try:
        write_csv(
            topic=msg.topic,
            payload=msg.payload,
            qos=msg.qos,
            retain=msg.retain
        )

    except Exception as e:
        print(f"[ERROR] Failed to save message: {e}")


def on_disconnect(client, userdata, flags, reason_code, properties):

    print(
        f"[DISCONNECTED] Reason: {reason_code}. "
        "Paho will attempt to reconnect."
    )


# ==========================================
# MAIN PROGRAM
# ==========================================

def main():

    if MQTT_BROKER == "YOUR_EMQX_HOSTNAME":
        raise ValueError("Please configure your EMQX hostname.")

    if not MQTT_USERNAME or not MQTT_PASSWORD:
        raise ValueError("MQTT_USERNAME and MQTT_PASSWORD are required.")

    client = mqtt.Client(
        mqtt.CallbackAPIVersion.VERSION2,
        client_id=MQTT_CLIENT_ID,
        protocol=mqtt.MQTTv311
    )

    client.username_pw_set(
        MQTT_USERNAME,
        MQTT_PASSWORD
    )

    # Enable TLS with certificate verification
    client.tls_set(
        ca_certs=certifi.where(),
        cert_reqs=ssl.CERT_REQUIRED,
        tls_version=ssl.PROTOCOL_TLS_CLIENT
    )

    client.on_connect = on_connect
    client.on_message = on_message
    client.on_disconnect = on_disconnect

    # Automatically reconnect after connection failures
    client.reconnect_delay_set(
        min_delay=1,
        max_delay=60
    )

    print("===================================")
    print(" T20 MQTT CSV LOGGER")
    print("===================================")
    print(f"Broker: {MQTT_BROKER}")
    print(f"Topic: {MQTT_TOPIC}")
    print(f"Log directory: {LOG_DIR.resolve()}")
    print("Press Ctrl+C to stop.")
    print("===================================")

    try:
        client.connect(
            MQTT_BROKER,
            MQTT_PORT,
            keepalive=60
        )

        client.loop_forever()

    except KeyboardInterrupt:
        print("\n[STOP] Stopping MQTT logger...")

    finally:
        client.disconnect()
        print("[STOP] Logger stopped.")


if __name__ == "__main__":
    main()
