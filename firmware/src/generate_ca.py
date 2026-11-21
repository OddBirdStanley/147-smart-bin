
from pathlib import Path
from cryptography import x509
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import rsa

INPUT = Path(__file__).with_name("DigiCert_Global_Root_G2.pem")
OUTPUT = Path(__file__).resolve().parent.parent / "include" / "mqtt_ca.h"

EXPECTED_SHA256 = (
    "CB3CCBB76031E5E0138F8DD39A23F9DE"
    "47FFC35E43C1144CEA27D46A5AB1CB5F"
)

def c_array(name, data):
    lines = []
    for i in range(0, len(data), 12):
        chunk = data[i:i + 12]
        lines.append("    " + ", ".join(
            f"0x{b:02X}" for b in chunk
        ) + ",")
    return (
        f"static const unsigned char {name}[] = {{\n"
        + "\n".join(lines)
        + "\n};\n"
    )

cert = x509.load_pem_x509_certificate(INPUT.read_bytes())

fingerprint = cert.fingerprint(hashes.SHA256()).hex().upper()

if fingerprint != EXPECTED_SHA256:
    raise SystemExit(
        "ERROR: Certificate fingerprint mismatch!\n"
        f"Expected: {EXPECTED_SHA256}\n"
        f"Received: {fingerprint}"
    )

key = cert.public_key()

if not isinstance(key, rsa.RSAPublicKey):
    raise SystemExit("ERROR: Expected an RSA root certificate.")

# BearSSL expects the DER-encoded X.500 subject name.
dn = cert.subject.public_bytes()

# BearSSL RSA public-key components use unsigned big-endian integers.
numbers = key.public_numbers()
modulus = numbers.n.to_bytes((numbers.n.bit_length() + 7) // 8, "big")
exponent = numbers.e.to_bytes((numbers.e.bit_length() + 7) // 8, "big")

header = """#pragma once

#include <ArduinoBearSSL.h>

// DigiCert Global Root G2
// SHA-256: CB3CCBB76031E5E0138F8DD39A23F9DE
//          47FFC35E43C1144CEA27D46A5AB1CB5F
//
// Generated from the verified PEM certificate.
// Do not modify the generated key or DN arrays.

"""

header += c_array("MQTT_CA_DN", dn)
header += "\n"
header += c_array("MQTT_CA_RSA_N", modulus)
header += "\n"
header += c_array("MQTT_CA_RSA_E", exponent)

header += """
static const br_x509_trust_anchor MQTT_CA_TAs[] = {
    {
        {
            (unsigned char *)MQTT_CA_DN,
            sizeof(MQTT_CA_DN)
        },
        BR_X509_TA_CA,
        {
            BR_KEYTYPE_RSA,
            {
                {
                    (unsigned char *)MQTT_CA_RSA_N,
                    sizeof(MQTT_CA_RSA_N),
                    (unsigned char *)MQTT_CA_RSA_E,
                    sizeof(MQTT_CA_RSA_E)
                }
            }
        }
    }
};

#define MQTT_CA_TAs_NUM \\
    (sizeof(MQTT_CA_TAs) / sizeof(MQTT_CA_TAs[0]))

"""

OUTPUT.parent.mkdir(parents=True, exist_ok=True)
OUTPUT.write_text(header, encoding="utf-8")

print("Certificate verified:", fingerprint)
print("Subject:", cert.subject.rfc4514_string())
print("RSA modulus:", len(modulus), "bytes")
print("Trust anchors:", 1)
print("Generated:", OUTPUT)
