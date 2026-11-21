
import pandas as pd
import json
from pathlib import Path

# ==========================================
# CONFIGURATION
# ==========================================

CSV_FILE = Path("mqtt_logs/telemetry.csv")
OUTPUT_DIR = Path("mqtt_logs")
SUMMARY_FILE = OUTPUT_DIR / "summary.csv"

print("\n===================================")
print("       SMART BIN LOG ANALYSIS")
print("===================================\n")

# ==========================================
# LOAD CSV
# ==========================================

if not CSV_FILE.exists():
    raise FileNotFoundError(f"Cannot find {CSV_FILE}")

df = pd.read_csv(CSV_FILE)

# ==========================================
# PARSE RAW JSON PAYLOAD
# ==========================================

def parse_payload(payload):
    try:
        return json.loads(payload)
    except (json.JSONDecodeError, TypeError):
        return {}

parsed = df["raw_payload"].apply(parse_payload)

# Extract actual telemetry fields
fields = [
    "distance_cm",
    "item_detected",
    "led_on",
    "classification",
    "trash_probability",
    "event",
    "classify_error"
]

for field in fields:
    df[field] = parsed.apply(lambda x: x.get(field, None))

# Convert numeric fields
numeric_fields = [
    "seq",
    "distance_cm",
    "trash_probability",
    "rssi",
    "uptime_s"
]

for field in numeric_fields:
    if field in df.columns:
        df[field] = pd.to_numeric(df[field], errors="coerce")

# Convert Boolean fields
for field in ["item_detected", "led_on"]:
    df[field] = df[field].astype("boolean")

# ==========================================
# 1. MESSAGE STATISTICS
# ==========================================

print("[1] MESSAGE STATISTICS")

print("Total received messages:", len(df))

seq = df["seq"].dropna().astype(int)

if len(seq):
    print("First sequence:", seq.min())
    print("Last sequence:", seq.max())

    # Detect device reboot boundaries.
    # Sequence numbers can restart after a reboot.
    reboot_positions = df.index[
        df["uptime_s"].diff() < 0
    ].tolist()

    print("Possible device reboots:", len(reboot_positions))

    # Identify sequence gaps within each boot session
    df["boot_session"] = (
        df["uptime_s"].diff().lt(0).cumsum()
    )

    missing = []

    for session, group in df.groupby("boot_session"):
        s = group["seq"].dropna().astype(int)

        if len(s) > 1:
            expected = set(range(s.min(), s.max() + 1))
            actual = set(s)
            missing.extend(
                (session, n)
                for n in sorted(expected - actual)
            )

    print("Missing sequence count:", len(missing))
    print("Missing sequence numbers:", missing[:50])

    # Duplicates within a boot session only
    duplicate_mask = df.duplicated(
        subset=["boot_session", "seq"],
        keep="first"
    )

    print("Duplicate message count:", duplicate_mask.sum())

print()

# ==========================================
# 2. COLLECTION TIME
# ==========================================

print("[2] COLLECTION TIME")

time_column = "received_at_california"

if time_column in df.columns:
    timestamps = pd.to_datetime(
        df[time_column],
        errors="coerce"
    ).dropna()

    if len(timestamps):
        first_time = timestamps.min()
        last_time = timestamps.max()

        print("First received:", first_time)
        print("Last received:", last_time)
        print("Collection duration:", last_time - first_time)

print()

# ==========================================
# 3. ITEM DETECTION
# ==========================================

print("[3] ITEM DETECTION")

detected = df["item_detected"].dropna()

print("Total detection events:", 
      (df["event"] == "item_detected").sum())

print("Total removal events:",
      (df["event"] == "item_removed").sum())

print("Messages with item detected:",
      (df["item_detected"] == True).sum())

print("Messages with no item:",
      (df["item_detected"] == False).sum())

print("LED ON messages:",
      (df["led_on"] == True).sum())

print("LED OFF messages:",
      (df["led_on"] == False).sum())

print()

# ==========================================
# 4. CLASSIFICATION RESULTS
# ==========================================

print("[4] CLASSIFICATION RESULTS")

completed = df[
    df["event"] == "classification_complete"
]

print("Total classification attempts:", len(completed))

print("\nClassification breakdown:")

print(
    completed["classification"]
    .value_counts(dropna=False)
)

print("\nClassification errors:")

errors = completed["classify_error"].dropna()

print("Total classification errors:", len(errors))

if len(errors):
    print(errors.value_counts())

print()

# ==========================================
# 5. DISTANCE SENSOR
# ==========================================

print("[5] DISTANCE SENSOR")

distance = df["distance_cm"].dropna()

if len(distance):
    # -1 indicates no item detected, not a valid distance.
    valid_distance = distance[distance >= 0]

    print("Valid distance measurements:", len(valid_distance))
    print("Minimum distance:", valid_distance.min(), "cm")
    print("Maximum distance:", valid_distance.max(), "cm")
    print("Average distance:", round(valid_distance.mean(), 2), "cm")

    print("\nDistance statistics:")
    print(valid_distance.describe())

else:
    print("No distance measurements available.")

print()

# ==========================================
# 6. TRASH PROBABILITY
# ==========================================

print("[6] TRASH PROBABILITY")

probability = pd.to_numeric(
    completed["trash_probability"],
    errors="coerce"
).dropna()

if len(probability):
    print("Classification samples:", len(probability))
    print("Average trash probability:",
          round(probability.mean() * 100, 2), "%")

    print("Minimum probability:",
          round(probability.min() * 100, 2), "%")

    print("Maximum probability:",
          round(probability.max() * 100, 2), "%")

    print("\nProbability statistics:")
    print(probability.describe())

else:
    print("No probability measurements available.")

print()

# ==========================================
# 7. WIFI SIGNAL
# ==========================================

print("[7] WIFI SIGNAL (RSSI)")

print(df["rssi"].describe())

print()

# ==========================================
# 8. DEVICE UPTIME
# ==========================================

print("[8] DEVICE UPTIME")

uptime = df["uptime_s"].dropna()

if len(uptime):
    print("First uptime:", uptime.iloc[0], "seconds")
    print("Maximum uptime:", uptime.max(), "seconds")

    reboot_positions = df.index[
        df["uptime_s"].diff() < 0
    ].tolist()

    print("Possible device reboots:", len(reboot_positions))
    print("Reboot row indices:", reboot_positions)

print()

# ==========================================
# 9. EVENT COUNTS
# ==========================================

print("[9] EVENT COUNTS")

print("\nEvent breakdown:")

print(df["event"].value_counts(dropna=False))

print()

# ==========================================
# 10. SAVE SUMMARY
# ==========================================

summary = {
    "total_messages": len(df),
    "total_classifications": len(completed),
    "classification_errors": len(errors),
    "item_detected_events": int(
        (df["event"] == "item_detected").sum()
    ),
    "item_removed_events": int(
        (df["event"] == "item_removed").sum()
    ),
    "average_distance_cm": (
        valid_distance.mean() if len(distance) else None
    ),
    "average_trash_probability": (
        probability.mean() if len(probability) else None
    ),
    "average_rssi": df["rssi"].mean(),
    "maximum_uptime_s": uptime.max() if len(uptime) else None,
    "missing_sequence_count": len(missing) if len(seq) else None,
    "duplicate_message_count": int(duplicate_mask.sum()) if len(seq) else None
}

pd.DataFrame(
    [summary]
).to_csv(SUMMARY_FILE, index=False)

print("===================================")
print("Analysis complete!")
print("Summary saved to:", SUMMARY_FILE)
print("===================================")
