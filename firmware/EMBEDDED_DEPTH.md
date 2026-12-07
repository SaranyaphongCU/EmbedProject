# Embedded Engineering Depth: what is in `firmware/`

Written without access to the boards. **Nothing here has been run on hardware.**
What was actually run:

- Host tests in `tests/` (g++ on a PC): protocol, CRC, sequence, token, echo conversion.
- **Real compile** with arduino-cli 1.6.0, esp32 core 2.0.17, ESP-Google-Sheet-Client 1.4.13, DHT sensor library 1.4.7,
  using dummy `secrets.h` values: `gateway` and `gateway_baseline` (esp32s3, PSRAM=opi), `camera` (esp32cam) and
  `node` (esp32) all build, with encryption on and off for gateway and node. The compile found and fixed three
  bugs that the PC checks missed: the ISR as an inline class member (linker error on Xtensa), `capture.cpp` missing
  `secrets.h` (the IDE also builds it as its own file), and a wrong certificate-bundle symbol name.
- Size: the gateway uses 93 % of the default 1.25 MB app slot (the full 64 KB root bundle is part of that), so
  there is little room left for new code with a two-slot OTA partition table.

Anything marked *not run on a board* must be checked before it is claimed.

## Layout

| Folder | What it is |
|---|---|
| `gateway/` | ESP32-S3 gateway, hardened and split into FreeRTOS tasks (`gateway.ino`, `capture.cpp`) |
| `gateway_baseline/` | `gateway_v1` as it was, with only the secrets moved to `secrets.h`. Roll-back build |
| `camera/` | ESP32-CAM: token, OTA, Wi-Fi timeout, no secrets in source |
| `node/` | Sensor node (from `sensor_v1.ino`): unicast + encrypted ESP-NOW, framed packets, interrupt-driven HC-SR04, OTA window |
| `tests/` | `run_tests.sh`: protocol/CRC/sequence/token/echo-conversion tests, copy-identical check, secret scan |

`protocol.h` exists in `gateway/`, `node/` and `camera/` (Arduino needs it inside each sketch folder);
`tests/run_tests.sh` fails if the copies differ. Edit `gateway/protocol.h`, then copy it.

## First-time setup

1. In each of `gateway/`, `camera/`, `node/`: copy `secrets.h.example` to `secrets.h` and fill it in.
   Values marked *(shared)* must be equal on every device. `secrets.h` is git-ignored.
2. **Rotate what leaked.** The service-account private key, the Apps Script secret and the SoftAP password
   were in the v1 source and were shown in a chat session. Create a new service-account key, delete the old one,
   pick a new `GAS_API_SECRET` (change it in the Apps Script too) and a new AP password.
3. Flash the node once, read its MAC from the serial log (`Node MAC ...`), put it in `NODE_MAC_LIST` on the gateway.
4. Requirements: arduino-esp32 **2.0.x**, libraries ESP-Google-Sheet-Client, DHT sensor library + Adafruit Unified Sensor.
   Partition scheme with two app slots (e.g. "Default 4MB with spiffs"); not "Huge APP".

## 1. Security

| Item | Where | Status |
|---|---|---|
| Secrets out of source (Wi-Fi, AP password, API secret, service-account key, IDs, tokens) | `*/secrets.h.example`, `.gitignore` | Done. `run_tests.sh` greps the sources for key/URL patterns. *Compile not run.* |
| Shared token on the gateway's `/upload` and `/trigger-snapshot` and the camera's `/snapshot`, `/status` (header `X-MS-Token`, checked before the body is read; an empty configured token never matches) | `capture.cpp`, `camera.ino`, `ms_token_ok()` in `protocol.h` | Token check **unit-tested on a PC**. HTTP wiring *not run on a board* |
| TLS certificate verification (arduino-esp32 certificate bundle) instead of `setInsecure()` | `capture.cpp` `msUseVerifiedTls()`, used for the Drive upload and backend poll | Compiles and links against core 2.0.17 (bundle symbol `_binary_x509_crt_bundle_start`). *Handshake not run on a board.* Needs NTP time; tasks wait for it |
| ESP-NOW encryption (PMK/LMK) plus a node-MAC filter in the receive callback (a filter only: MACs can be spoofed, the key is what authenticates) | `gateway.ino` `setupESPNow()`, `node.ino` `registerPeer()` | *Not run on a board.* See risks |
| Input validation: frame length/magic/version/CRC, `node_id` forced to end in NUL, upload size cap, JPEG check | `protocol.h`, `capture.cpp` | Frame checks **unit-tested** (every single-bit flip is rejected) |
| OTA protected by a password | all three | *Not run on a board* |

Not done / limits: the ESP-Google-Sheet-Client library opens its own TLS connection and does its own certificate
handling; this code does not change that. The Apps Script still receives its secret as a `?token=` URL parameter
(the existing contract; TLS protects it in transit). The Wi-Fi AP is WPA2 with a shared password.

## 2. Low-level protocol

`gateway/protocol.h`: 42-byte frame = magic `MS`, version, 16-bit sequence number, payload length,
34-byte telemetry payload, CRC-16/CCITT-FALSE. Payload: node id, RSSI, temperature, humidity, distance,
smoke, LDR, status flags (`DHT_FAIL`, `DIST_FAIL`). A node whose DHT22 fails still sends, with the flag set, and the
gateway writes `null` instead of 0.

- Retries: the node retries a failed send up to 3 times with the **same** sequence number; the gateway drops a repeat
  (`ms_seq_check`) so a delivered-but-unacknowledged frame is not stored twice; gaps are counted.
- Tests (`tests/protocol_test.cpp`): CRC check value `0x29B1`, round trip, every byte and every bit flipped, wrong
  length / magic / version / payload length, unterminated node id, NaN and failure flags, duplicates, wrap-around,
  node reboot not locked out, table full, token compare. Three mutations of `protocol.h` (CRC polynomial, duplicate
  rule, empty-token rule) were each caught.

## 3. Interrupt-driven I/O

`node/ultrasonic_isr.h`: a pin-change interrupt on the HC-SR04 ECHO pin (GPIO17) records rising/falling edge times with
`esp_timer_get_time()`; `trigger()` starts a measurement and returns; `poll()` returns the distance or a timeout. It
replaces `pulseIn()`, which blocked the loop for up to 30 ms. The DHT22 read runs while the echo is in flight.
The echo-width-to-cm conversion is **unit-tested**; the ISR itself is *not run on a board*.

Also fixed: in v1 the ESP-NOW receive callback called `xQueueSendFromISR`, but that callback runs in the Wi-Fi task,
not in an interrupt; it now uses `xQueueSend` with no wait. (So the ESP-NOW path is **not** an interrupt example; the
HC-SR04 echo is.)

## 4. RTOS multitasking (gateway)

`gateway/gateway.ino`, tasks pinned to core 1: `decode` (prio 5), `web` (4), `sheets` (3), `backend` (3), `camera` (2),
`monitor` (1). Two queues (raw frames 32, validated samples 500). `netMutex` serialises everything that opens a TLS
connection, because two concurrent TLS sessions do not fit in the heap. The camera frame buffer has its own mutex
(`/upload` runs in `web`, the Drive upload in `camera`). `monitor` logs every 30 s the stack high-water mark of each
task, free/min heap, queue depths and counters, which gives evidence for the report once it runs.
Store-and-forward: rows stay in the pending batch until the Sheets append succeeds (v1 dropped them).
*Not run on a board*: stack sizes are estimates; check the `monitor` output and adjust.

## 5. OTA update over Wi-Fi

- Gateway and camera: `ArduinoOTA` with a password, handled in the `web` task / main loop (Arduino IDE: network port).
- Node: it is not on Wi-Fi while running. After reset it prints "Press BOOT now"; pressing BOOT (GPIO0) in the next
  4 seconds makes it join the gateway AP and accept an upload for 5 minutes, then it restarts.
  *Deviation from the plan:* holding BOOT **at power-up** would put an ESP32 into its serial bootloader, so the button is
  read just after start instead.
- Failed transfers leave the old firmware running (the new image is written to the other slot and only selected
  after it verifies). There is **no automatic rollback** of a bad but valid image; use `gateway_baseline/` for that.

## Backend commands (Firebase)

`taskBackend` reads `<db>/command.json` every 1.8 s (`FIREBASE_COMMAND_URL` in `secrets.h`). Parser: `gateway/command_parse.h`
(unit-tested). `{"action":"capture","timestamp":...}` triggers the camera; `{"action":"move","percent":..,"timestamp":...}` queues a move for `taskMotor`. A command runs once: its timestamp is
stored when read, and the command already stored at boot is recorded and skipped. TLS is verified, not `setInsecure()`.
*Not run on a board.*

### Motor (gateway)

`taskMotor` (core 1, priority 2) takes one move at a time: stepper to the target, 300 ms pause, servo push (20 deg) 800 ms, servo rest (140 deg) 500 ms, stepper back to 0.
Pins: STEP 5, DIR 6, ENABLE 7 (DRV8825, from the motor test on `main`); servo on **GPIO4** (the reference used GPIO6, which is DIR). Libraries: AccelStepper, ESP32Servo.
Microstepping is one setting, `MOTOR_MICROSTEP` in `gateway.ino` (now 1 = full step, DRV8825 M0/M1/M2 all LOW): 5 steps/mm, so the full 300 mm is 1500 steps. Speed and
acceleration are defined in mm/s (20 mm/s, 10 mm/s^2, the same as the 1600 steps/s and 800 steps/s^2 of the motor test at 1/16), so a full stroke takes about 15 s each way. Full steps are noisier and
can resonate at low step rates; if the carriage stalls or buzzes, raise `MOTOR_MAX_SPEED_MM_S` a little or go back to a finer setting.
Assumes the carriage is at the home end when the gateway powers up (no homing switch). A command that arrives during a move is dropped with a log line.
UART from the old sensor protocol is not used. *Not run on a board.*

## Not done

Low-power modes (not requested for this round). The ultrasonic part of the old motor/ultrasonic gateway (the node does that now).

## Things to check on the first board test

1. Encrypted unicast reaches the gateway. If nothing arrives, set `MS_ESPNOW_ENCRYPT 0` on both sides to separate an
   encryption problem from a channel problem (the gateway registers nodes as peers on the AP interface; if the
   library needs the STA interface, change `peer.ifidx` in `gateway.ino`).
2. The Apps Script POST still works with verified TLS (the bundle symbol links; the handshake itself is untested). If the script answers with a
   redirect the code accepts HTTP 302 as success (kept from v1) and logs a warning.
3. Sheet columns: A..J as before (J is the raw JSON), new **K temperature, L humidity, M distance, N smoke, O LDR (0/1), P status_flags** (K-M are empty when that sensor failed). Add the headers by hand.
4. `monitor` output: stack minimums above a few hundred bytes, heap not shrinking over an hour.
5. Camera OTA needs a partition scheme with two app slots.
