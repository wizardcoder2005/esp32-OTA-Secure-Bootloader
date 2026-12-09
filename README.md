# 🚀 ESP32 Secure OTA & Safety Rollback Pipeline

![Status](https://img.shields.io/badge/Status-Active-brightgreen?style=for-the-badge)
![Platform](https://img.shields.io/badge/Hardware-ESP32-blue?style=for-the-badge)
![Firmware](https://img.shields.io/badge/Firmware-ESP--IDF%20v6.0%20%7C%20FreeRTOS-orange?style=for-the-badge)
![Protocol](https://img.shields.io/badge/Control-MQTT%20%7C%20HTTPS%20OTA-red?style=for-the-badge)
![Flash](https://img.shields.io/badge/Flash-4MB%20Dual--Bank%20A%2FB-informational?style=for-the-badge)

**Author:** Souvick Maity

Welcome to the **ESP32 Secure OTA & Safety Rollback Pipeline**—a fault-tolerant, targeted Over-The-Air firmware delivery system built on **ESP-IDF** and **FreeRTOS**. Instead of blindly polling a hardcoded URL at startup, each ESP32 identifies itself from hardware eFuse, checks in over MQTT, receives device- or group-targeted update commands, streams firmware over HTTPS/HTTP into an inactive A/B partition, and self-verifies connectivity after rebooting.

To protect deployed hardware against bad updates or field faults, the firmware pairs **bootloader A/B rollback** with an **NVS 3-boot verification counter** and a **hardware emergency breakdown GPIO interrupt (ISR)** capable of aborting active downloads, locking updates, and reverting directly to the golden `factory` partition.

---

## 🌟 Core Features

- 🔁 **Dual-Bank A/B OTA + Golden Factory Fallback**: Streams incoming images into the passive `ota_0` or `ota_1` slot while running from the active partition, keeping `factory` untouched as an emergency recovery baseline.
- 🎯 **Targeted Fleet Control via MQTT**: Supports per-device commands (`ota/device/<id>/cmd`), group rollouts (`ota/group/<group>/cmd`), optional `target` filtering, retained-command replay protection, live status telemetry, and retained Last Will (`offline`) detection.
- 🪪 **Hardware-Derived Identity & Allowlisting**: Reads the eFuse STA MAC to build a 12-character hex `device_id`, attaches `X-Device-*` headers to every OTA HTTP/HTTPS fetch, and enforces optional JSON device allowlists (`403 Forbidden` for unauthorized nodes) on the host server.
- 🛡️ **3-Boot Self-Check & Automatic Rollback**: Newly flashed firmware boots in `ESP_OTA_IMG_PENDING_VERIFY` and confirms validity only once Wi-Fi and MQTT connect cleanly; 3 failed boots or an emergency trigger automatically roll back to the previous working slot.
- 🚨 **Hardware Emergency Breakdown ISR**: A debounced falling-edge GPIO interrupt (`GPIO 0` by default) immediately aborts any in-flight OTA download, locks future updates, drives an optional fault output pin, and reverts `otadata` to `factory`.
- 🖥️ **Emulator & Local Dev Ready**: Includes a multi-threaded Python HTTP/HTTPS firmware server, an MQTT monitor/trigger CLI, and a Renode script (`esp32_ota.resc`) for hardware-free testing.

---

## 🏗️ System Architecture

The pipeline separates fleet orchestration on the host from real-time networking, flash streaming, and hardware safety tasks on the ESP32:

```mermaid
graph TD
    subgraph Host["Host & Fleet Control"]
        CLI["ota_trigger.py (MQTT CLI)"] -->|"QoS 1 JSON Command"| BROKER["MQTT Broker (1883 / 8883)"]
        SRV["host_server.py (HTTP/HTTPS :8070)"] -->|"Stream .bin + Allowlist Check"| OTA
    end

    subgraph ESP32["ESP32 Firmware Node (FreeRTOS)"]
        BROKER <-->|"Cmd Sub & Status/LWT Pub"| MQTT["mqtt_ota.c (MQTT Client)"]
        ID["device_identity.c (eFuse MAC + App Desc)"] --> MQTT
        ID --> OTA["ota_manager.c (esp_https_ota Task)"]
        MQTT -->|"Start Update"| OTA
        ISR["emergency_isr.c (GPIO ISR + Priority-10 Task)"] -->|"Abort & Lock OTA"| OTA
        MAIN["main.c (app_main + NVS 3-Boot Verify + net_mon)"] --> MQTT
        MAIN --> ISR
    end

    subgraph FLASH["4 MB SPI Flash (partitions.csv)"]
        OTADATA["otadata (0xd000)"]
        FACTORY["factory (0x10000, 1MB)"]
        OTAA["ota_0 (0x110000, 1MB)"]
        OTAB["ota_1 (0x210000, 1MB)"]
    end

    OTA -->|"Write Passive Slot + Update Boot"| FLASH
    ISR -->|"Revert Boot Slot"| FACTORY
```

### 1. Boot, Network Monitor & Self-Check (`main/main.c`)
Drives system startup, Wi-Fi STA connectivity, and post-OTA verification.
- **NVS Recovery**: Initializes `nvs_flash` and automatically erases/re-initializes on `ESP_ERR_NVS_NO_FREE_PAGES` or `ESP_ERR_NVS_NEW_VERSION_FOUND`.
- **3-Boot Verification**: On `ESP_OTA_IMG_PENDING_VERIFY`, confirms the firmware (`esp_ota_mark_app_valid_cancel_rollback()`) once Wi-Fi and MQTT connect without an emergency latch. Otherwise increments `ota_verify/boot_cnt` in NVS and rolls back after `OTA_VERIFY_MAX_BOOTS` (`3`).
- **Background Recovery**: `network_monitor_task` polls every 10 seconds to reconnect dropped Wi-Fi, start MQTT if needed, and complete pending verification.

### 2. Device Identity Subsystem (`main/device_identity.c`, `main/device_identity.h`)
Provides consistent hardware and firmware identity across MQTT and HTTP/HTTPS.
- **MAC-Derived ID**: Reads `ESP_MAC_WIFI_STA` from eFuse to format a 12-char uppercase hex `device_id` (e.g., `246F28ABCDEF`) and colon-separated MAC string.
- **Image & Slot Metadata**: Exposes `CONFIG_OTA_DEVICE_GROUP`, `project_name`, running firmware `version` from `esp_app_desc_t`, and the active partition label (`factory`, `ota_0`, or `ota_1`).

### 3. Targeted MQTT Command & Telemetry (`main/mqtt_ota.c`, `main/mqtt_ota.h`)
Maintains the control plane with the broker using `espressif/mqtt`.
- **Topics & LWT**: Connects as `esp32-<device_id>`, registers a retained QoS 1 Last Will (`{"device_id":"...","state":"offline"}`) on `ota/device/<id>/status`, and subscribes to `ota/device/<id>/cmd` and `ota/group/<group>/cmd`.
- **Replay Protection & Parsing**: Ignores retained MQTT commands (`event->retain`), rejects fragmented/oversized payloads (`>= 768` bytes), and parses `target`, `url`, `version`, and `force` fields with a lightweight custom JSON parser.

### 4. OTA Download & Flash Engine (`main/ota_manager.c`, `main/ota_manager.h`)
Executes asynchronous firmware downloads and pre-flash validation in `advanced_ota_task` (10 KB stack, priority 5).
- **Identity Headers**: Injects `X-Device-Id`, `X-Device-MAC`, `X-Device-Group`, `X-Current-Version`, and `X-Running-Partition` via `ota_http_client_init_cb`.
- **Pre-Flash Guards**: Inspects the incoming `esp_app_desc_t` before flashing—rejecting `project_name` mismatches (must be `"OTA"`), rejecting `expected_version` mismatches (unless `force` is true), and skipping identical versions with status `up_to_date`.
- **Interruptible Streaming**: Checks `is_abort_requested()` on every `esp_https_ota_perform()` chunk, logs progress every 64 KB, commits `otadata` via `esp_https_ota_finish()`, publishes `rebooting`, and calls `esp_restart()`.

### 5. Emergency Breakdown ISR (`main/emergency_isr.c`, `main/emergency_isr.h`)
Provides deterministic hardware fault recovery independent of network tasks.
- **IRAM ISR + Debounce**: A falling-edge interrupt wakes `emergency_task` (priority 10) via `vTaskNotifyGiveFromISR()`. The task waits `CONFIG_OTA_EMERGENCY_DEBOUNCE_MS` (default `100 ms`) and verifies the pin remains low.
- **Safe State & Revert**: Atomically latches `s_emergency_triggered`, drives an optional output pin HIGH, calls `ota_manager_request_abort(true)` + `ota_manager_wait_idle(3000)`, publishes `emergency_breakdown`, and—when `CONFIG_OTA_EMERGENCY_REVERT_TO_FACTORY` is enabled—switches the boot partition back to `factory` and reboots.

### 6. Host Artifact Server & Fleet CLI (`server/`)
- **`server/host_server.py`**: Multi-threaded Python HTTP/HTTPS server (default port `8070`, directory `build/`) that logs `X-Device-*` headers and validates `X-Device-Id` against an optional `--allow-file` JSON list.
- **`server/ota_trigger.py`**: `paho-mqtt` CLI supporting `monitor` (`ota/device/+/status`) and `trigger` (single `--device` or `--group`, optional `--target`, `--version`, `--force`, `--wait-status`, TLS, and auth).

---

## 🔌 Hardware Pinouts, Flash Map & Protocols

### Emergency GPIO Configuration (`main/Kconfig.projbuild`)
| Signal | Kconfig Symbol | Default Pin / Value | Notes |
| :--- | :--- | :--- | :--- |
| **Emergency Trigger Input** | `CONFIG_OTA_EMERGENCY_GPIO` | `GPIO 0` (`-1` disables) | Active-low input with internal pull-up, falling-edge ISR (`100 ms` default debounce) |
| **Safe-State Output** | `CONFIG_OTA_EMERGENCY_OUTPUT_GPIO` | `-1` (disabled, `0–33`) | Driven HIGH when emergency is latched (e.g., fault LED, buzzer, or relay cutoff) |

*(Note: GPIO 0 is a boot strapping pin on ESP32—use a momentary active-low trigger so the chip does not enter download mode on reset.)*

### 4 MB Flash Partition Layout (`partitions.csv`)
| Partition | Type | SubType | Offset | Size | Purpose |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `nvs` | `data` | `nvs` | `0x9000` | `16 KB` | Wi-Fi config & `ota_verify/boot_cnt` counter |
| `otadata` | `data` | `ota` | `0xd000` | `8 KB` | Active boot slot & bootloader rollback state |
| `phy_init` | `data` | `phy` | `0xf000` | `4 KB` | RF PHY calibration data |
| `factory` | `app` | `factory` | `0x10000` | `1 MB` | Golden baseline firmware & emergency revert target |
| `ota_0` | `app` | `ota_0` | `0x110000` | `1 MB` | Primary OTA slot (Bank A) |
| `ota_1` | `app` | `ota_1` | `0x210000` | `1 MB` | Secondary OTA slot (Bank B) |

### MQTT Topics & HTTP Identity Headers
| Channel | Path / Header | Direction | Purpose |
| :--- | :--- | :--- | :--- |
| **MQTT Device Cmd** | `ota/device/<DEVICE_ID>/cmd` | Broker → ESP32 | JSON command (`url`, optional `version`, `force`, `target`) |
| **MQTT Group Cmd** | `ota/group/<GROUP>/cmd` | Broker → ESP32 | Group-wide OTA broadcast |
| **MQTT Status / LWT** | `ota/device/<DEVICE_ID>/status` | ESP32 → Broker | `online`, `checking`, `downloading`, `up_to_date`, `rebooting`, `failed`, `aborted`, `busy`, `emergency_*`, `offline` |
| **HTTP/HTTPS Headers** | `X-Device-Id`, `X-Device-MAC`, `X-Device-Group`, `X-Current-Version`, `X-Running-Partition` | ESP32 → Server | Device identity & slot metadata sent on firmware `GET` |

---

## 📂 Repository Structure

```text
.
├── CMakeLists.txt           # Top-level ESP-IDF project ("OTA")
├── partitions.csv           # Custom 4MB factory + dual-bank A/B partition table
├── sdkconfig.defaults       # Flash size, custom partitions, rollback & mbedTLS defaults
├── dependencies.lock        # Locked component versions (IDF 6.0.2, espressif/mqtt 1.1.0)
├── esp32_ota.resc           # Renode emulation script (loads build/OTA.elf)
├── main/
│   ├── CMakeLists.txt       # Component registration & ESP-IDF dependencies
│   ├── idf_component.yml    # Managed component dependency (espressif/mqtt)
│   ├── Kconfig.projbuild    # "OTA Identification & Fleet Config" menuconfig options
│   ├── main.c               # NVS boot, Wi-Fi STA, pending-image check, net_mon task
│   ├── device_identity.c/h  # eFuse MAC device ID, app version & partition helpers
│   ├── mqtt_ota.c/h         # MQTT client, LWT, command parser & status publisher
│   ├── ota_manager.c/h      # FreeRTOS OTA task, HTTP headers, validation & flash
│   └── emergency_isr.c/h    # Debounced GPIO ISR, OTA abort & factory revert logic
└── server/
    ├── host_server.py       # Python HTTP/HTTPS firmware server with device allowlist
    └── ota_trigger.py       # MQTT CLI to monitor fleet status & trigger OTA commands
```

---

## 🚀 Getting Started & Building

### 1. Configure the Firmware (ESP-IDF v6.x)
Open an ESP-IDF environment in the project root:

```bash
idf.py set-target esp32
idf.py menuconfig
```

Under **`OTA Identification & Fleet Config`** (`main/Kconfig.projbuild`), configure:
- **Wi-Fi SSID & Password** (`CONFIG_OTA_WIFI_SSID`, `CONFIG_OTA_WIFI_PASSWORD`) and max retries
- **Device Group** (`CONFIG_OTA_DEVICE_GROUP`, e.g., `default`)
- **MQTT Broker URI** (`CONFIG_OTA_MQTT_BROKER_URI`, e.g., `mqtt://192.168.1.50:1883` or `mqtts://...`) and optional credentials
- **Emergency GPIO options** (input pin, debounce ms, optional output pin, factory revert)

*(If testing over plain HTTP on a local LAN without TLS, also enable `Component config -> ESP HTTPS OTA -> Allow HTTP for OTA`.)*

### 2. Build & Provision a Fresh ESP32 (One-Time USB Flash)
```bash
idf.py build
idf.py -p COMx flash monitor   # replace COMx with your serial port (e.g., /dev/ttyUSB0)
```

First-time flashing writes four binaries (`build/flash_args`):
- `0x1000`: `bootloader/bootloader.bin`
- `0x8000`: `partition_table/partition-table.bin`
- `0xd000`: `ota_data_initial.bin`
- `0x10000`: `OTA.bin` (initial `factory` app)

Every ESP32 runs the same compiled binary and reads its own unique `device_id` from hardware eFuse at boot.

### 3. Host the Firmware Binary & Trigger an OTA
Make sure an MQTT broker (such as Mosquitto) is reachable on your network.

**Terminal 1 — Start the Firmware Artifact Server:**
```bash
# Plain HTTP (local LAN testing)
python server/host_server.py --dir build --port 8070

# HTTPS + device allowlist (recommended outside local dev)
python server/host_server.py --dir build --port 8070 --cert server.pem --key key.pem --allow-file allowed.json
```

**Terminal 2 — Monitor Fleet Status & Trigger Updates:**
```bash
pip install paho-mqtt

# Watch devices check in and inspect their 12-char device_id
python server/ota_trigger.py --broker 192.168.1.50 monitor

# Trigger a single device
python server/ota_trigger.py --broker 192.168.1.50 trigger \
    --device 246F28ABCDEF \
    --url http://192.168.1.50:8070/OTA.bin \
    --wait-status 30

# Trigger a group (optionally filtering with --target or validating --version / --force)
python server/ota_trigger.py --broker 192.168.1.50 trigger \
    --group default \
    --url http://192.168.1.50:8070/ota_update.bin \
    --wait-status 30
```

### 4. Emulation (Optional, No Hardware Required)
- **Renode:** After `idf.py build`, run `include @esp32_ota.resc` in Renode to load `build/OTA.elf` and open the `uart0` analyzer.
- **QEMU:** Merge the 4 flash binaries into a 4 MB image (`esptool.py merge_bin` / `build/qemu_flash.bin`) and boot via `qemu-system-xtensa` or `idf.py qemu monitor`.

---

## 📜 License
This project is open-source. Feel free to explore, adapt, and integrate these dual-bank OTA, rollback verification, and hardware fault-recovery patterns into your own ESP32 embedded systems.
