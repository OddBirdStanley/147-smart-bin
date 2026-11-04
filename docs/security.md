# Secure element and secure connections

Lane L3 (`lane/se`). This file covers two things: how the firmware talks to the
ATECC608A today (read-only), and the options for making the phone↔bin connection
secure later. It answers no owner question by itself. Q4, Q5 and Q7 in
`QUESTIONS.md` decide which option fits.

**Status, 2026-11-04.** Nothing here has been compiled with ESP-IDF or run on
hardware. The C code passes host tests only: gcc, plus a simulated chip that I
wrote from the cryptoauthlib source. Timing and performance figures marked
*(est.)* are estimates. Phone-side steps are marked *(unverified)*. No TLS is
implemented in this lane.

Contents:

1. [What the firmware sends to the chip](#1-what-the-firmware-sends-to-the-chip)
2. [Factory default I2C addresses](#2-factory-default-i2c-addresses)
3. [Driver choice](#3-driver-choice)
4. [Protocol details the driver relies on](#4-protocol-details-the-driver-relies-on)
5. [Variant heuristic](#5-variant-heuristic)
6. [What the ATECC608A offers](#6-what-the-atecc608a-offers)
7. [Threat models (Q7)](#7-threat-models-q7)
8. [Ways to secure the phone↔bin link](#8-ways-to-secure-the-phonebin-link)
9. [Recommendation and phased plan](#9-recommendation-and-phased-plan)
10. [Unverified, and what only the owner can answer](#10-unverified-and-what-only-the-owner-can-answer)
11. [Sources](#11-sources)

---

## 1. What the firmware sends to the chip

This is the complete list. `firmware/components/secure_element/` can put
nothing else on the bus.

| # | Bus action | Bytes | When | Effect on the chip |
|---|---|---|---|---|
| 1 | Wake pulse: `i2c_master_probe()` of address 0x00 | START, `00`, STOP | start of every session | Wakes it from sleep. Volatile only. |
| 2 | Presence and busy poll: `i2c_master_probe()` of the chip address | START, `addr<<1`, STOP | after a wake; while a command runs | None. A busy or sleeping chip NACKs. |
| 3 | Read a response packet | count byte, then the rest | after a wake; after each command | None |
| 4 | Word address **Reset** | `00` | before reading each command response | Resets the I/O buffer pointer (volatile) |
| 5 | Word address **Sleep** | `01` | end of every session | Sleep. Clears volatile state such as TempKey. |
| 6 | **Info**, mode 0x00 (Revision) | `03 07 30 00 00 00 03 5D` | `se_init()` | None |
| 7 | **Read** 32 bytes, config zone, blocks 0–3 | `03 07 02 80 <08·b> 00 <crc>` | `se_init()` | None. The config zone is readable in every lock state. |
| 8 | **Read** 32 bytes, OTP zone, block 0 | `03 07 02 81 00 00 <crc>` | `se_init()`, only when the data zone is locked | None |
| 9 | **GenKey**, mode 0x00 (public-key computation) | `03 07 40 00 <slot> 00 <crc>` | `se_get_pubkey()`, slot 0–15, only when the config zone is locked and KeyConfig[slot] says P-256 private key with PubInfo = 1 | Computes the public key of an existing private key. Nothing is stored. |

Never sent, even behind a Kconfig option: Write (0x12), Lock (0x17), GenKey in
private-key mode (0x04, which writes a slot), UpdateExtra (0x20, which can
permanently change the I2C address on TNGTLS/TFLXTLS parts, see §2), Random
(0x1B), Nonce (0x16), Sign (0x41), ECDH, Verify, KDF, AES, SelfTest, Read of the
data zone, word address Idle (0x02), and every Info mode except 0x00. Two of
these deserve a note:

- **Info mode 0x04 with a set-latch parameter changes a persistent latch.** See
  `calib_info_set_latch()` in cryptoauthlib `calib/calib_info.c`. That is why
  only mode 0x00 is allowed.
- **Random in its default mode may refresh an RNG seed stored in EEPROM.** I
  recall this from the public ATECC508A datasheet and have not checked it for
  the 608A, whose complete datasheet Microchip gives out only under NDA. The
  firmware has no use for Random, so it never sends it.

How this is enforced:

- `se_proto.c` builds commands from a closed enum (`se_cmd_t`). Callers pass only
  a block or slot number. Opcode and mode bytes are constants.
- `se_write()` in `secure_element.c` is the only code that writes bytes to the
  chip. It refuses anything for which `se_tx_is_permitted()` (the whitelist) is
  false.
- Compile-time assertions in `se_proto.c` pin GenKey to mode 0x00, Info to mode
  0x00 and Read to the config and OTP zones. An edit that changes one of those
  macros stops the build.
- `test_host/run.sh` builds every command for every 16-bit argument and checks
  each output against the whitelist and against literal opcode and mode bytes.
  It also runs `secure_element.c` against a simulated chip and checks two
  things in every scenario: only whitelisted writes happen, and nothing is
  written to a probed address before it has answered with a CRC-valid
  CryptoAuth packet. If some other device sits on one of the probed addresses,
  it only ever sees probes and reads.

## 2. Factory default I2C addresses

| Part | 7-bit | 8-bit form (as Microchip/Espressif write it) | Source |
|---|---|---|---|
| Blank ATECC608A (e.g. ATECC608A-MAHDA, "TrustCUSTOM" before configuration) | **0x60** | 0xC0 | cryptoauthlib `lib/atca_cfgs.c` (`cfg_ateccx08a_i2c_default`, `.address = 0xC0`); esp-cryptoauthlib `Kconfig` (`ATCA_I2C_ADDRESS` default 0xC0 for TrustCustom) |
| Trust&GO, ATECC608A/B-TNGTLS | **0x35** | 0x6A | Microchip *ATECC608B-TNGTLS CryptoAuthentication Data Sheet*, §2.1: "The default 7-bit I2C address is 0x35. The I2C address can be overwritten using the `UpdateExtra` command."; esp-cryptoauthlib `Kconfig` (0x6A for TNG) |
| TrustFLEX, ATECC608A/B-TFLXTLS | **0x36** | 0x6C | Microchip *ATECC608B-TFLXTLS CryptoAuthentication Data Sheet*, §2.1: "The default 7-bit I2C address is 0x36. The I2C address can be overwritten using the `UpdateExtra` command."; esp-cryptoauthlib `Kconfig` (0x6C for TFLEX) |
| TrustMANAGER (ECC608-TMNGTLS) | 0x38 | 0x70 | Only Espressif's `esp_cryptoauth_utility/firmware/main/handlers.c` (address list `{0x6A, 0x6C, 0xC0, 0x70}`). Not checked against Microchip documents. |
| ESP32-WROOM-32SE | depends on the ATECC608A variant inside | one of the above | Espressif's provisioning utility treats the WROOM-32SE chip as Trust&GO, TrustFLEX or TrustCUSTOM and probes the four 8-bit addresses above (`handlers.c`, `commands.c` "Initialize the ATECC chip on WROOM32SE"). I could not fetch the module datasheet: the URL redirects to a script-only portal. |

Notes:

- `SMARTBIN_SE_I2C_ADDR = 0` probes 0x35, 0x36, 0x60, 0x38 in that order and
  takes the first one that answers like an ATECC. Set it to a fixed 7-bit value,
  in decimal, to probe only that address.
- **There is no clash with the camera.** The OV2640 SCCB address is 7-bit 0x30
  (8-bit 0x60/0x61). The blank ATECC608A is 7-bit 0x60 (8-bit 0xC0). Watch for
  the mix of 7-bit and 8-bit notation.
- Addresses are product-specific. Microchip's page for the TFLXTLS embedded in
  the PIC32CM LS60 gives 0x60, which is one reason the auto-probe tries every
  known default.
- **WROOM-32SE pins (unverified).** A search-engine summary of an early
  WROOM-32SE preliminary datasheet put the internal ATECC608A on IO16 (SDA) and
  IO17 (SCL). If that is right, the chip is not on the board bus at the
  DevKitC defaults (21/22), and the probe will not find it. See §10.

## 3. Driver choice

### The ESP-IDF conflict, checked in the source

The claim is that the legacy and new I2C drivers abort at startup when both are
linked. It is true. ESP-IDF tag v5.3 (`e0991fac`),
`components/driver/i2c/i2c.c:1708-1719`, and tag v5.5.6 (`880a203a`),
`components/driver/i2c/i2c.c:1726-1742`, both contain
`__attribute__((constructor)) check_i2c_driver_conflict()`. It calls `abort()`
when `i2c_acquire_bus_handle` (from the new driver, `esp_driver_i2c`) is linked
next to the legacy driver. v5.5.6 lets you skip the check with
`CONFIG_I2C_SKIP_LEGACY_CONFLICT_CHECK` (`components/driver/Kconfig:158`). v5.3
has no such option.

### What esp-cryptoauthlib does today

I read version 3.7.9~2 (commit `431b850a`, 2026-07-29), which bundles
cryptoauthlib v3.7.9.

- Its ESP32 HAL, `cryptoauthlib/third_party/hal/esp32/hal_esp32_i2c.c`, is
  always compiled (`CMakeLists.txt:38`, `target_sources` at `:93`). It is also
  always linked, because cryptoauthlib's HAL table references it
  (`lib/hal/atca_hal.c:42-52` and `:156-158`, with `ATCA_HAL_I2C` defined in
  `port/atca_config.h`).
- With `CONFIG_ATCA_I2C_USE_LEGACY_DRIVER=y`, or on ESP-IDF older than 5.2, it
  uses `driver/i2c.h`. Next to board's new-driver bus, that is the abort above.
- By default on 5.2 and later it uses the new driver, but it **creates its own
  bus**. `hal_i2c_init()` calls `i2c_new_master_bus()` (`:373`) on port 0, with
  its own Kconfig pins and internal pull-ups. When board already owns port 0,
  that call fails: `esp_driver_i2c/i2c_common.c` logs "I2C bus id(0) has
  already been acquired" and returns `ESP_ERR_INVALID_STATE` (v5.5.6 `:136`,
  v5.3 `:115`). So it does not abort, but `atcab_init()` fails.
- It defines a non-static global `const char* TAG` (`hal_esp32_i2c.c:67`). Any
  other non-static `TAG` in the image would then cause a duplicate-symbol link
  error. Small, but real.
- Wake, as I read the code (untested): cryptoauthlib's `calib_wakeup_i2c()`
  switches the interface address to 0 and sends. The new-driver HAL ignores that
  address and sends through the device handle made for the chip's own address.
  Espressif's own provisioning firmware does not rely on it: it bit-bangs SDA
  low through GPIO before creating its bus (`handlers.c:164-190`).

### Option (a): esp-cryptoauthlib with our HAL on `board_i2c_bus()`

- This is feasible. `hal_iface_register_hal()` (`lib/hal/atca_hal.c:278`)
  replaces the I2C HAL at run time, before `atcab_init()`. The other route,
  `ATCA_HAL_CUSTOM`, is off in esp-cryptoauthlib's `port/atca_config.h`, so
  replacing the HAL is the only way in without patching the component.
- Their HAL **cannot be kept out of the build** without patching or forking the
  component. It would be linked but never called. With the legacy option off it
  references only new-driver symbols, so nothing aborts, but the `TAG` global
  stays.
- Our HAL would have to turn "address 0" into the wake probe. It also must not
  delete board's bus on release, because esp-tls calls `atcab_release()` after
  every TLS session (see §8 A).
- The image would contain the whole library, including every write, lock and
  key-generation function. The hard rule would then rest on reviewing every
  caller rather than on what the build contains.
- It is a managed dependency, so the first build needs network access.

### Option (b): a minimal in-house driver. **Chosen.**

- About 980 lines with comments (`se_proto.c`, `se_proto.h`, `secure_element.c`). It implements only the
  commands in §1, behind a whitelist, compile-time assertions and an exhaustive
  host test.
- It uses `board_i2c_bus()` with the new `i2c_master` driver only: no second
  bus, no legacy driver, nothing from esp-cryptoauthlib. Device clock is
  `CONFIG_SMARTBIN_I2C_FREQ_HZ`.
- CRC, framing and parsing are pure C and tested on the host. The session logic
  is tested against a simulated chip.
- **Cost:** the TLS phase still needs esp-cryptoauthlib, because esp-tls's
  secure-element support is written against it (§8). In that phase we add
  esp-cryptoauthlib with a replacement I2C HAL in this component (est. ~100
  lines). It uses `board_i2c_bus()` and the same session mutex as `se_*`, so the
  two drivers never interleave on the chip. Then we either keep the in-house
  probe or move it onto `atcab_*` calls.

Why (b): the hard rule is easiest to guarantee and to audit when the image
contains no code that can send a write. The stock HAL cannot share board's bus
anyway. The esp-cryptoauthlib integration does not disappear. It moves to the
TLS phase as a known, bounded task.

## 4. Protocol details the driver relies on

All of these come from reading cryptoauthlib v3.7.9 as bundled in
esp-cryptoauthlib 3.7.9~2. None of that code was executed. The paths below are
under `cryptoauthlib/lib/`.

- **Command packet.** `[0x03][count][opcode][param1][param2 LE][data][CRC16 LE]`,
  where count = 7 + data length. The CRC covers count through data, with
  polynomial 0x8005, initial value 0 and input bits taken LSB first.
  `calib/calib_command.c:706-755` (`atCRC`, `atCalcCrc`). Our port reproduces
  the wake reply's CRC (`04 11` → `33 43`). It also reproduces the commonly
  quoted Info packet `07 30 00 00 00 03 5D`.
- **Response.** `[count][data][CRC]`. A 4-byte packet carries a status byte:
  0x00 ok, 0x03 parse error, 0x0F execution error, 0x11 woke up, 0xFF bad CRC,
  and so on. `calib/calib_command.c:838-877`.
- **Word addresses.** 0x00 reset, 0x01 sleep, 0x02 idle, 0x03 command
  (`calib/calib_basic.c:143-190`; `calib/calib_execution.c`). Responses are
  read in two transactions, the count byte first and then the rest, after a
  0x00 reset, as `calib_execute_receive()` does.
- **Wake.** Hold SDA low for at least 60 µs (tWLO), then wait 1500 µs (tWHI).
  Sources: the comments in `esp_cryptoauth_utility/firmware/main/handlers.c`,
  and `wake_delay = 1500` in esp-cryptoauthlib `port/atca_cfgs_port.c`. Add
  25 ms if the power-on self test delays the reply (`ATCA_POST_DELAY_MSEC`,
  `port/atca_config.h`). The firmware makes the pulse with
  `i2c_master_probe(bus, 0x00)`. The probe has no device handle and always
  clocks at a fixed 100 kHz (`esp_driver_i2c/i2c_master.c:1152` at v5.3,
  `:1393` at v5.5.6), whatever `CONFIG_SMARTBIN_I2C_FREQ_HZ` is. It puts
  address byte 0x00 on the wire, which holds SDA low for 8 bit times, about
  80 µs. So **no slower clock and no separate device handle are needed.**
  Fallback, if a later ESP-IDF drops that fixed probe clock: a device at
  address 0x00 with `scl_speed_hz` ≤ 100 kHz and `disable_ack_check`.
- **Wake reply** `04 11 33 43` (`hal/atca_hal.c:372-390`). **Open
  discrepancy:** the same function hard-codes the self-test-failure reply as
  `04 07 C4 40`, but cryptoauthlib's own `atCRC()` gives `40 C2` for `04 07`.
  Which one a real chip sends needs hardware. The firmware accepts both.
- **Busy polling with `i2c_master_probe()`.** In v5.3, a NACK during
  `i2c_master_transmit`/`receive` is logged at error level
  (`i2c_master.c:124`). The probe suppresses that log (`:1135`). v5.5.6 logs
  NACKs at debug level (`:163`). Espressif's utility also probes the chip
  address-only. That the ATECC608A ignores an address-only write is my reading,
  not tested.
- **Execution times** (608, clock divider M0/M1/M2, in ms;
  `calib/calib_execution.c:118-200`): Info 5, Read 5, GenKey 115/215/653,
  Sign 115/220/665, ECDH 75/172/531, Verify 105/295/1085. cryptoauthlib polls
  first after 1 ms, then every 2 ms, up to 2500 ms (`hal/atca_hal.h:181-189`).
  The firmware waits 1 ms (Info/Read) or 20 ms (GenKey), then polls once per
  FreeRTOS tick, up to 50 ms or 1000 ms.
- **Watchdog.** About 1.3 s after wake the chip goes back to sleep (about 13 s
  with ChipMode bit 2; `calib/calib_command.h:281-283`). In the host model one
  `se_init()` session takes well under that *(est. for real hardware: tens of
  ms)*.
- **Config-zone layout** (`calib/calib_helpers.c:77-107`,
  `calib/calib_device.h:246-253`, `calib/calib_command.h:278-287`):
  - SN at bytes 0–3 and 8–12; RevNum 4–7; I2C_Address 16; ChipMode 19;
    SlotConfig 20–51.
  - LockValue (data/OTP zone) at 86, LockConfig at 87. 0x55 means unlocked;
    anything else counts as locked.
  - KeyConfig at 96 + 2·slot: bit 0 Private, bit 1 PubInfo, bits 2–4 KeyType,
    where 4 = P-256 (`pkcs11/pkcs11_key.c:570`).
- **Device family.** Revision byte 2 = 0x60 means ATECC608
  (`calib_get_devicetype`). The firmware reads nothing past Info on any other
  family.
- **Serial number.** The fixed bytes `01 23 … EE` come from the public
  ATECC508A datasheet, as I recall it. The firmware only logs a warning when
  they differ.

## 5. Variant heuristic

`se_info_t.variant` is a **guess**, made in `se_guess_variant()`. The rules are
applied in order:

1. Config zone unlocked (LockConfig = 0x55) → `"unprovisioned"`.
2. Config locked, data zone unlocked → `"unknown"` (a custom setup someone did
   not finish).
3. Both locked, and OTP bytes 0–7 match a Microchip OTP code → `"TNGTLS"` for
   `wdNxAjae`, `Rsuy5YJh`, `KQp2ZkD8` or `x6tjuZMy`; `"TFLXTLS"` for `MKMwyhP1`.
   cryptoauthlib uses these codes to choose a certificate definition
   (`app/tng/tng_atca.c:46`, `g_tng_cert_def_map`).
4. Both locked, no OTP match → by address: 0x35 → `"TNGTLS"`, 0x36 →
   `"TFLXTLS"`.
5. Otherwise → `"unknown"`.

Limits:

- The OTP codes identify certificate formats, not product names. A Trust&GO for
  LoRa part (`BxZvm6q2` and similar) is reported as `"unknown"`.
- A custom-configured chip that someone moved to 0x35 would be reported as
  TNGTLS by rule 4.
- An Espressif-provisioned WROOM-32SE TrustCUSTOM chip shows up as `"unknown"`
  if it is locked, or `"unprovisioned"` if not.
- `variant` is never NULL.

## 6. What the ATECC608A offers

From Microchip's ATECC608A summary datasheet (DS40001977B; the complete
datasheet is under NDA, according to search results) and the command set
implemented in cryptoauthlib (`calib/calib_*.c`):

- **Protected storage.** 16 slots for keys, certificates or data. Each slot has
  an access policy (SlotConfig/KeyConfig) that is fixed once the config zone is
  locked.
- **Asymmetric crypto.** ECDSA P-256 sign and verify, and ECDH. Private keys are
  generated inside the chip and cannot be read out.
- **Other crypto.** SHA-256 and HMAC, AES-128 (ECB in hardware, plus a GCM
  helper), KDF, a random number generator, two monotonic counters, a unique
  72-bit serial number and secure-boot support. I2C up to 1 MHz.
- **Pre-provisioned variants:**
  - Trust&GO (TNGTLS): fully locked at Microchip. The slot-0 key was generated
    in the chip, and a device certificate plus signer certificate chaining to
    a Microchip root are stored compressed in the chip.
  - TrustFLEX (TFLXTLS): locked at Microchip, with Microchip keys and
    certificates. Some slots are left for the customer.
  - TrustCUSTOM / blank: unconfigured. The owner writes the config zone and
    locks it, which is irreversible (Q5).
- **What it does not do: TLS.** The ESP32 runs TLS (mbedTLS). The chip only
  performs the private-key operation (one ECDSA sign per handshake) and keeps
  the key from ever reaching flash.

## 7. Threat models (Q7)

| Threat | What is at risk | What counters it | Options (§8) |
|---|---|---|---|
| **T1. LAN eavesdropper.** Someone else on the same WiFi, or within range of the bin's AP. | They see the video and capture any password sent in clear. | Encryption. WPA2 on the bin's own AP already stops outsiders who lack the passphrase, but not people who know it, and not anyone on the home network. | A, B (C2 alone is not enough) |
| **T2. Fake bin.** A device that answers as `smartbin.local`, takes over the IP, or copies the AP's SSID. | The phone shows the wrong video, or hands its viewer password to the attacker. | Server authentication that the phone checks: TLS with a certificate the phone trusts. | A, B. Not C1 in a browser (see there). |
| **T3. Stranger viewing.** Someone on the network opens the stream. | Privacy of the camera view. | Access control: password or token. Without TLS the password is visible to T1. | C2 on top of A, or B |
| **T4. Remote access over the internet.** | Reachability. The bin sits behind NAT. | An outbound connection from the bin to a relay, or a VPN or port forward (not covered here). | B |

A physical attacker holding the bin is out of scope. The chip stops them from
copying the key, but not from using it while they control the ESP32. Secure
boot and flash encryption would matter there, and they are separate work.

## 8. Ways to secure the phone↔bin link

### (A) HTTPS server on the ESP32, key in the SE, private CA on the phone

**What it needs.**

- On the bin: `esp_https_server` and esp-tls with
  `CONFIG_ESP_TLS_USE_SECURE_ELEMENT`, esp-cryptoauthlib, and our replacement
  HAL (§3).
- A certificate for the chip's slot-0 public key, with SAN = `smartbin.local`
  and the IP addresses phones will use: the AP address (ESP-IDF's default softAP
  IP is 192.168.4.1) and a DHCP-reserved STA address.
- A project-private CA, kept offline on a PC, signs that certificate. Its CA
  certificate is installed on every phone.

**Provisioning, by chip variant.**

- **TNGTLS: no chip writes.**
  1. Read the slot-0 public key (`se_get_pubkey(0)`, already implemented).
  2. On the PC, the CA issues a certificate for that key. No CSR is needed,
     because the CA is ours. Proof of possession can be a signed challenge in
     a later phase.
  3. Store the certificate in ESP32 flash (embedded or NVS), not in the chip.
  Every step is reversible. The Microchip certificate already in the chip is
  of no use to a browser: its subject is not our hostname and phones do not
  trust Microchip's root.
- **TFLXTLS.** Expected to work the same way for slot 0. Confirm by reading
  KeyConfig[0]: `se_get_pubkey(0)` reports whether the slot qualifies. No
  writes.
- **Blank / TrustCUSTOM.** ⚠ Every step is **irreversible**: write the config
  zone, lock it, generate the slot-0 key (GenKey private), lock the data zone.
  This needs Q5 = yes. The alternative without the chip is a TLS key in ESP32
  flash, which can be extracted unless flash encryption is on.

**ESP-IDF support today, checked in the source.**

- **v5.3 and v5.5.6: yes, nominally.** The chain is:
  - `esp_https_server.h` `use_secure_element` (v5.5.6
    `include/esp_https_server.h:130`; v5.3 `:117`), passed on in
    `src/https_server.c:336-337` (v5.3 `:322`);
  - esp-tls `set_server_config()` (v5.5.6
    `components/esp-tls/esp_tls_mbedtls.c:762`, SE branch `:805-825`; v5.3
    `:547`, `:591-610`);
  - `esp_set_atecc608a_pki_context()` (v5.5.6 `:1332-1403`; v5.3 `:1025`).
- **Caveats** (my reading of the code; none of it has been tried):
  1. **Certificate source.** With esp-cryptoauthlib's chip type set to TNG or
     TFLEX, it ignores the server certificate we pass and serves the chip's
     Microchip certificate (`tng_get_device_cert_def` + `atca_mbedtls_cert_add`,
     v5.5.6 `:1352-1364`). That is useless for a phone. With the type set to
     **TCUSTOM** it serves the PEM we pass, with the key in slot 0
     (`:1365-1386`). So on a TNGTLS chip, build with `CONFIG_ATECC608A_TCUSTOM`
     (a build setting, not a chip write) and pass our own certificate.
  2. **Slot 0 is hard-coded:** `atca_mbedtls_pk_init(&tls->clientkey, 0)`
     (`:1386`).
  3. **Per-session init and release.** Every TLS session runs `atcab_init()`
     (`:1321-1330`) and reads the key again. That costs a Read and a GenKey,
     because `atca_mbedtls_pk_init` calls `atcab_is_private` and
     `atcab_get_pubkey`, esp-cryptoauthlib
     `lib/mbedtls/atca_mbedtls_wrap.c:1520-1527`. Every session cleanup runs
     `atcab_release()` (`esp_mbedtls_cleanup`, `:534`, call at `:573`). Our HAL
     must keep those cheap and must never free board's bus. Two `httpd`
     instances, such as L1's stream on a second port, could handshake at the
     same time on cryptoauthlib's single global device. Use one HTTPS instance
     or add a lock *(unverified)*.
  4. **Init result not checked.**
     `esp_ret = esp_init_atecc608a(...); if (ret != ESP_OK)` tests the wrong
     variable (v5.5.6 `:1341-1349`, v5.3 `:1034-1035`). A failed init is only
     noticed later.
  5. **Kconfig names don't match.** `ESP_TLS_USE_SECURE_ELEMENT` selects
     `ATCA_MBEDTLS_ECDSA_SIGN`/`_VERIFY` (`components/esp-tls/Kconfig:16-24`).
     Neither symbol exists in v5.5.6 or in esp-cryptoauthlib 3.7.9~2; the
     mbedTLS options are called `MBEDTLS_ATCA_HW_ECDSA_SIGN`/`_VERIFY`
     (`components/mbedtls/Kconfig:665-678`). Without `SIGN_ALT`,
     `atca_mbedtls_wrap.c` gives the slot key its own pk callbacks
     (`:1501-1505`), so signing should still go to the chip.
  6. The server certificate and key are stored in esp-tls's `clientcert` and
     `clientkey` fields (`:1394`). Odd, but harmless.
- **v6.x: changed.** `use_secure_element` is deprecated and returns
  `ESP_ERR_NOT_SUPPORTED` (v6.1 `fff9895c`, `esp_tls_mbedtls.c:755-762`,
  `esp_https_server/src/https_server.c:355-359`). The replacement is
  `server_key` (`esp_key_config_t`) with `ESP_KEY_SOURCE_PSA` and
  `CONFIG_MBEDTLS_SECURE_ELEMENT_DRIVER_ENABLED`, backed by esp-cryptoauthlib's
  PSA driver (`port/esp_atca_psa.c:115`, which calls `atcab_init()` once). The
  design is cleaner, but D1 pins v5.x, so this path depends on that decision.

**Phone-side trust steps** *(all unverified)*:

- **iOS (Safari).**
  1. Install the CA certificate as a profile: send it by AirDrop, mail, or a
     Safari download.
  2. Settings → General → VPN & Device Management → install.
  3. Settings → General → About → Certificate Trust Settings → turn on full
     trust for the root.
  Apple's rules for TLS server certificates (SAN required, serverAuth EKU, a
  validity limit of about 825 days) are believed to apply to private roots as
  well, so issue certificates for 825 days or less. Safari resolves `.local`
  names through mDNS.
- **Android (Chrome).**
  1. Settings → Security → Encryption & credentials → Install a certificate →
     CA certificate. The menu path varies by vendor and version.
  2. Chrome is believed to honour user-installed CAs for websites (apps
     generally do not).
  `.local` resolution in Chrome on Android is not reliable, so include IP SANs,
  and reserve the bin's STA address in DHCP.

**Performance** *(all est.)*:

- **Handshake (ECDHE-ECDSA P-256).** One chip Sign (115 ms at most at M0),
  plus esp-tls's per-session init and GenKey (115 ms at most), plus ECDHE in
  software on a classic ESP32, which has no ECC accelerator (est. 100–300 ms).
  That is about 0.3–1 s per new connection. Session tickets
  (`httpd_ssl_config_t.session_tickets`) avoid repeating it.
- **Bulk traffic.** AES runs on the ESP32's hardware accelerator. At 320x240 the
  stream is about 7 KB × 10 fps ≈ 70 KB/s, which should be fine.
- **RAM is the main risk.** Est. 30–40 KB of heap per TLS session with default
  mbedTLS buffers. Two stream clients plus the page is about 100 KB, which is
  tight on a classic ESP32 without PSRAM (Q1).
- **Flash.** Est. +100–200 KB for the mbedTLS server plus cryptoauthlib.

### (B) The bin as an mTLS client to a relay; the phone views through the relay

**What it needs.**

- A server you run: a cloud VM or a home server running a relay (an HTTPS or
  WebSocket relay, or MQTT).
- The bin keeps one outbound TLS connection to it and authenticates with the
  chip's key (mutual TLS).
- The phone opens the relay's HTTPS site, which has a public certificate
  (e.g. Let's Encrypt), and logs in there.

**Provisioning.**

- **TNGTLS or TFLXTLS: no chip writes.** The chip already holds a Microchip
  device certificate and signer certificate. The relay either trusts Microchip's
  root or registers the device from a manifest. Espressif's utility generates
  manifests for these parts (`esp_cryptoauth_utility/README.md`). Our own CA
  could also issue a client certificate for the slot-0 key, as in (A).
- **Blank / TrustCUSTOM.** ⚠ **Irreversible.** Espressif's TrustCustom flow
  writes the config, locks, generates the slot-0 key and stores a certificate
  (utility README). Needs Q5 = yes.

**ESP-IDF support.** This is esp-tls's main secure-element path: client side,
`esp_tls_cfg_t.use_secure_element` (v5.5.6 `esp_tls.h:192`), with TNG and TFLEX
certificates read straight from the chip (`esp_tls_mbedtls.c:1036-1055`,
`:1339-1364`). The bus and HAL points from §3 still apply. In v6.x it becomes
`client_key` with a PSA key source.

**Phone side.** An ordinary public HTTPS site with an account. No certificate
to install.

**Performance** *(est.)*:

- One long-lived connection: about 1 s of handshake at connect, then nothing
  more.
- Uplink of about 70 KB/s per stream at 320x240. The relay fans that out to
  viewers.
- Adds an internet dependency and latency (about 100–500 ms), and a server to
  run and pay for.

This is the only option that covers T4 without opening the home network.

### (C) Application-level options

- **C1. Signed challenge for device authenticity.** The phone sends a nonce, the
  bin signs it with the chip, and the phone checks the signature against a
  pinned public key.
  - **Chip commands.** It needs Nonce (TempKey, volatile) and Sign, which this
    lane does not send. Before enabling them, read the slot's SlotConfig and
    KeyConfig to rule out a limited-use key or one attached to a counter
    *(unverified)*.
  - **Why it fails in a browser.** The code that checks the signature comes from
    the same device being checked, so a fake bin simply serves a page that
    skips the check. WebCrypto's `crypto.subtle` also exists only in secure
    contexts (HTTPS or localhost), so on `http://smartbin.local` it is not
    available at all.
  - **Where it would work.** Only inside a native app, or a page whose origin
    the phone already trusts.
  - **Performance.** One Sign per check: 115 ms at most at M0.
- **C2. Viewer token or password.** HTTP Basic auth, or a token in a cookie or
  the URL, checked in our handlers with `httpd_req_get_hdr_value_str()`.
  `esp_http_server` has no auth of its own.
  - It counters T3.
  - Over plain HTTP, Basic auth sends the password in clear (T1), and the video
    is visible anyway.
  - No secure element needed, negligible cost.
  - Phone side: the browser's own password prompt. Whether the `<img>` stream
    reuses the credentials needs a check *(unverified)*.
- **C3. WPA2 on the bin's own AP.** Standard in ESP-IDF softAP. It keeps out
  outsiders who lack the passphrase. No secure element involved.

## 9. Recommendation and phased plan

**Recommendation.** This depends on Q4, Q5 and Q7.

- **For a home bin whose concerns are T1 + T3** (the likely answer to Q7): use
  **(A) on a TNGTLS or TFLXTLS chip, with C2 on top.** It needs zero chip
  writes, a private CA on a PC, and a one-time trust step per phone.
- **If the chip turns out to be blank and Q5 stays "no":** use (A) with the key
  in ESP32 flash (flash encryption later), or stay on HTTP with C2 and a WPA2
  AP, accepting T1 on the home network.
- **If remote access (T4) is wanted:** use **(B)**. ESP-IDF supports
  secure-element TLS best on the client side, but you have to run a server.
- **Do not build C1 for a browser.** The trust is circular, and it needs a
  secure context anyway.

**Phased plan.**

0. **Done in this lane.** A read-only probe whose results appear in
   `/api/status`: address, revision, serial, locks, variant guess.
1. **Hardware bring-up of the probe** (no writes).
   - Check wake, probe, Info and Read on the real chip, with a logic analyser
     if one is available.
   - Check `se_get_pubkey(0)`.
   - Keep the config-zone dump (not secret) to confirm the variant and
     KeyConfig[0].
   - Settle the open points in §10. The owner then answers Q4, Q5 and Q7.
2. **If (A).**
   - PC: a private CA script (openssl) that issues a certificate for the slot-0
     key with the SANs above.
   - Firmware: esp-cryptoauthlib plus our replacement HAL on `board_i2c_bus()`
     (shared mutex), and `esp_https_server` with `use_secure_element` and the
     TCUSTOM type. Port 443, HTTP redirecting to HTTPS.
   - Measure handshake time, heap and fps to replace the estimates. Walk
     through the iOS and Android trust steps on real phones.
3. Add C2 over HTTPS and session tickets. Consider serving the page and the
   stream from one HTTPS instance (caveat 3).
4. **If (B).** Design the relay and how devices are registered. ⚠ Irreversible
   steps appear only on the blank-chip branches, and only after Q5.

## 10. Unverified, and what only the owner can answer

**Unverified:**

- Everything on hardware: the wake pulse via probe, ACK polling, two-part
  response reads, timings, `se_get_pubkey()`.
- The self-test reply bytes (§4).
- How PubInfo works, as used in `se_pubkey_allowed()`. It only stops us sending
  a GenKey the chip would reject anyway.
- The WROOM-32SE pin routing and which variant it ships with.
- The TCUSTOM workaround in esp-tls, and its behaviour with two concurrent
  handshakes.
- All phone steps and all performance figures.

**Only the owner can answer:**

- Q4: which part, and whether it is a WROOM-32SE. If it is, also which pins the
  SE uses.
- Q5: whether irreversible writes are ever allowed.
- Q7: which of T1–T4 matter.
- Q1: PSRAM or not. It decides whether (A) fits in RAM.
- D1: whether a later move to ESP-IDF v6 is acceptable for the TLS phase.

## 11. Sources

Read-only clones, not executed:

- espressif/esp-cryptoauthlib, master `431b850a` (version 3.7.9~2, cryptoauthlib
  v3.7.9): `CMakeLists.txt`, `Kconfig`, `port/`,
  `cryptoauthlib/lib/{calib,hal,mbedtls,pkcs11,atca_cfgs.c}`,
  `cryptoauthlib/app/tng/tng_atca.c`,
  `cryptoauthlib/third_party/hal/esp32/hal_esp32_i2c.c`,
  `esp_cryptoauth_utility/`.
- espressif/esp-idf, tag v5.3 (`e0991fac`):
  `components/{driver/i2c,esp_driver_i2c,esp-tls,esp_https_server,mbedtls}`.
- espressif/esp-idf, tag v5.5.6 (`880a203a`): the same components.
- espressif/esp-idf, tag v6.1 (`fff9895c`): `components/{esp-tls,esp_https_server}`.

Web pages:

- Microchip, *ATECC608B-TNGTLS CryptoAuthentication Data Sheet*, §2.1
  Configuration Zone:
  https://onlinedocs.microchip.com/oxy/GUID-59F7F830-64CA-4EE1-A21D-C5745DEC9509-en-US-2/GUID-FED15817-0399-4A58-AE2A-37A7BE3FDADC.html
- Microchip, *ATECC608B-TFLXTLS CryptoAuthentication Data Sheet*, §2.1
  Configuration Zone:
  https://onlinedocs.microchip.com/oxy/GUID-8F01540E-14A9-479E-9D27-FFFB14DE474E-en-US-2/GUID-FED15817-0399-4A58-AE2A-37A7BE3FDADC.html
- Microchip, ATECC608A summary datasheet DS40001977B (features; complete
  datasheet under NDA), as reported by web search results; not read directly.
- Espressif, ESP32-WROOM-32SE datasheet:
  https://www.espressif.com/sites/default/files/documentation/esp32-wroom-32se_datasheet_en.pdf
  (could not be fetched; pin and NRND claims come from search summaries and are
  unverified).
- Espressif, ESP-IDF "ESP32-WROOM-32SE (Secure Element)" page, v5.1.3:
  https://docs.espressif.com/projects/esp-idf/en/v5.1.3/api-reference/peripherals/secure_element.html
