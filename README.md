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

- 🖥️ **Wokwi & Local Dev Ready**: Includes a multi-threaded Python HTTP/HTTPS firmware server, an MQTT monitor/trigger CLI, and Wokwi simulation configs (`wokwi.toml`, `diagram.json`) for hardware-free testing.

---

## 🏗️ System Architecture

```mermaid
graph TD
    subgraph Host["Host & Fleet Control"]
        CLI["ota_trigger.py (MQTT CLI)"] -->|"QoS 1 JSON Command"| BROKER["MQTT Broker (1883 / 8883)"]
        SRV["host_server.py (HTTP/HTTPS :8070)"] -->|"Stream .bin + Allowlist"| OTA
    end

    subgraph ESP32["ESP32 Firmware Node (FreeRTOS)"]
        BROKER <-->|"Cmd / Status / LWT"| MQTT["mqtt_ota.c"]
        ID["device_identity.c"] --> MQTT
        ID --> OTA["ota_manager.c"]
        MQTT -->|"Start Update"| OTA
        ISR["emergency_isr.c (GPIO ISR)"] -->|"Abort & Lock"| OTA
        MAIN["main.c (Boot / 3-Boot Verify / net_mon)"] --> MQTT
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

1. **Boot & Self-Check (`main/main.c`)**: Initializes NVS (erasing on corrupt/version mismatch), connects Wi-Fi STA, confirms `ESP_OTA_IMG_PENDING_VERIFY` once Wi-Fi + MQTT connect cleanly (or rolls back after `OTA_VERIFY_MAX_BOOTS = 3` via NVS `ota_verify/boot_cnt`), and polls connectivity every 10s in `network_monitor_task`.

2. **Device Identity (`main/device_identity.c/h`)**: Reads eFuse `ESP_MAC_WIFI_STA` for the 12-char hex `device_id` and MAC, plus `CONFIG_OTA_DEVICE_GROUP`, `esp_app_desc_t` version/project (`"OTA"`), and running partition label.

3. **MQTT Control Plane (`main/mqtt_ota.c/h`)**: Connects as `esp32-<device_id>` with retained QoS 1 LWT (`offline`), ignores retained commands, parses `target`/`url`/`version`/`force`, and publishes OTA state updates.

4. **OTA Download & Flash (`main/ota_manager.c/h`)**: Runs `advanced_ota_task` (10 KB stack, priority 5), attaches `X-Device-*` headers, verifies `project_name` and version before flashing, streams chunks into the passive slot (`ota_0`/`ota_1`), commits `otadata`, and reboots.

5. **Emergency ISR (`main/emergency_isr.c/h`)**: Falling-edge IRAM ISR wakes `emergency_task` (priority 10), debounces (`100 ms`), drives optional fault output HIGH, aborts/locks OTA, and reverts `otadata` to `factory`.

6. **Host Tools (`server/host_server.py`, `server/ota_trigger.py`)**: Multi-threaded HTTP/HTTPS binary server with JSON `--allow-file` filtering, paired with a `paho-mqtt` `monitor`/`trigger` CLI.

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
├── wokwi.toml               # Wokwi simulator config (loads build/flasher_args.json & OTA.elf)
├── diagram.json             # Wokwi ESP32 DevKitC v4 + GPIO 0 emergency button circuit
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

### 4. Wokwi Simulation (Optional, No Hardware Required)
- Set Wi-Fi SSID to `Wokwi-GUEST` (empty password) and MQTT broker URI to `mqtt://host.wokwi.internal:1883` (with Wokwi Private Gateway `wokwigw`) or a public broker in `idf.py menuconfig`, then run `idf.py build`.
- Open `diagram.json` in VS Code (`F1` → `Wokwi: Start Simulator`); hold the red E-STOP button (`GPIO 0`) to test emergency abort and `factory` revert.

---

## 📜 License
This project is open-source. Feel free to explore, adapt, and integrate these dual-bank OTA, rollback verification, and hardware fault-recovery patterns into your own ESP32 embedded systems.
