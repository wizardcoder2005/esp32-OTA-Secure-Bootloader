# ESP32 Targeted OTA & Safety Rollback Pipeline

**Author:** Souvick Maity

This project is an **ESP-IDF / FreeRTOS Over-The-Air (OTA) firmware update system** for the ESP32, built for reliable field updates without risking bricked devices. Instead of polling a hardcoded URL on boot, each ESP32 identifies itself from its hardware MAC address, connects over Wi-Fi to an MQTT broker, waits for targeted per-device or group OTA commands, streams the firmware over HTTPS/HTTP into a passive A/B flash slot, and verifies connectivity after rebooting—rolling back automatically if something goes wrong.

It also includes a hardware **emergency breakdown interrupt (ISR)** that can immediately abort an ongoing OTA, lock updates, drive a fault pin, and revert the device to its golden `factory` partition.

---

## How It Works (At a Glance)

```text
  [ota_trigger.py] ──MQTT cmd (device or group)──▶ [MQTT Broker]
         ▲                                                │
         │ MQTT status + LWT                              ▼
  [Operator / Logs] ◀──────────────────────────── [ESP32 Node]
                                                          │
  [host_server.py] ◀──HTTP/HTTPS GET + X-Device-*─────────┘
```

1. **Boot & Identity:** On startup, the ESP32 initializes NVS, derives a 12-character hex `device_id` from its eFuse STA MAC (e.g., `246F28ABCDEF`), reads the running app version and active partition (`factory`, `ota_0`, or `ota_1`), and arms the emergency GPIO interrupt.
2. **Wi-Fi & MQTT Check-in:** The device connects to Wi-Fi, connects to the MQTT broker as `esp32-<device_id>`, registers a retained Last Will (`offline`), subscribes to `ota/device/<id>/cmd` and `ota/group/<group>/cmd`, and publishes `online`.
3. **Self-Check & Rollback Protection:** If the ESP32 just booted into a newly flashed OTA slot (`ESP_OTA_IMG_PENDING_VERIFY`), it confirms the image only after Wi-Fi + MQTT connect cleanly with no emergency latch. If it fails to reach the broker across 3 boots (`OTA_VERIFY_MAX_BOOTS`), or hits an emergency trigger, it rolls back to the previous working slot.
4. **Targeted Download & Flash:** When an OTA command arrives (`url`, optional `version`, `force`, `target`), the ESP32 fetches the binary with `X-Device-Id`, `X-Device-MAC`, `X-Device-Group`, `X-Current-Version`, and `X-Running-Partition` headers, verifies the incoming `project_name` (`"OTA"`) and version before flashing, streams chunks into the inactive A/B partition, updates `otadata`, and reboots.
5. **Emergency Breakdown Recovery:** Pulling the configured emergency pin low (default `GPIO 0`, debounced) latches a safe state, aborts any running download, locks further OTAs until reboot, and optionally switches the boot partition back to `factory`.

---

## Flash Partition Layout (`partitions.csv`)

The 4 MB SPI flash is split into a dual-bank A/B layout with a permanent `factory` fallback:

| Partition | Type | Offset | Size | Purpose |
| :--- | :--- | :--- | :--- | :--- |
| `nvs` | `data` (`nvs`) | `0x9000` | `16 KB` | Wi-Fi calibration/config & `ota_verify/boot_cnt` counter |
| `otadata` | `data` (`ota`) | `0xd000` | `8 KB` | Active boot slot & bootloader rollback state |
| `phy_init` | `data` (`phy`) | `0xf000` | `4 KB` | RF PHY initialization data |
| `factory` | `app` (`factory`) | `0x10000` | `1 MB` | Golden factory firmware (initial flash + emergency revert target) |
| `ota_0` | `app` (`ota_0`) | `0x110000` | `1 MB` | OTA Slot A |
| `ota_1` | `app` (`ota_1`) | `0x210000` | `1 MB` | OTA Slot B |

[sdkconfig.defaults](sdkconfig.defaults) enables `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` and the default mbedTLS certificate bundle so HTTPS and MQTTS work out of the box.

---

## Project Layout

```text
.
├── CMakeLists.txt           # Top-level ESP-IDF project ("OTA")
├── partitions.csv           # Custom 4 MB factory + dual-bank A/B partition table
├── sdkconfig.defaults       # Flash size, custom partitions, rollback & TLS defaults
├── esp32_ota.resc           # Renode emulation script (loads build/OTA.elf)
├── main/
│   ├── CMakeLists.txt       # Component registration and IDF dependencies
│   ├── idf_component.yml    # Managed component dependency (espressif/mqtt)
│   ├── Kconfig.projbuild    # Menuconfig options ("OTA Identification & Fleet Config")
│   ├── main.c               # NVS boot, Wi-Fi STA, pending-image check, monitor task
│   ├── device_identity.c/h  # eFuse MAC device ID, app version & running slot helpers
│   ├── mqtt_ota.c/h         # MQTT client, LWT, command parser & status reporting
│   ├── ota_manager.c/h      # FreeRTOS OTA task, HTTP headers, image validation & flash
│   └── emergency_isr.c/h    # Debounced GPIO ISR, OTA abort & factory revert recovery
└── server/
    ├── host_server.py       # Python HTTP/HTTPS binary host with device allowlisting
    └── ota_trigger.py       # MQTT CLI to monitor fleet status & trigger targeted OTAs
```

---

## Getting Started

### 1. Configure the Firmware

Open an ESP-IDF terminal in the project root and set up your target and settings:

```bash
idf.py set-target esp32
idf.py menuconfig
```

Under **`OTA Identification & Fleet Config`** ([main/Kconfig.projbuild](main/Kconfig.projbuild)), set:
- **Wi-Fi SSID & Password** (`CONFIG_OTA_WIFI_SSID`, `CONFIG_OTA_WIFI_PASSWORD`)
- **Device Group** (`CONFIG_OTA_DEVICE_GROUP`, e.g., `default` or `floor-2`)
- **MQTT Broker URI** (`CONFIG_OTA_MQTT_BROKER_URI`, e.g., `mqtt://192.168.1.50:1883` or `mqtts://...`) and optional username/password
- **Emergency GPIO settings** (`CONFIG_OTA_EMERGENCY_GPIO`, debounce ms, optional safe-state output pin, and factory-revert toggle)

> **Local LAN testing over plain HTTP:** If you aren't using TLS on `host_server.py`, make sure **`Allow HTTP for OTA`** (`CONFIG_ESP_HTTPS_OTA_ALLOW_HTTP`) is enabled under `Component config -> ESP HTTPS OTA`.

### 2. Build & Provision a Fresh ESP32 (First-Time Flash)

```bash
idf.py build
idf.py -p COMx flash monitor   # replace COMx with your serial port (e.g., /dev/ttyUSB0 on Linux)
```

You only need to flash over USB once per board (`bootloader.bin`, `partition-table.bin`, `ota_data_initial.bin`, and `OTA.bin` in `factory`). Every node runs the exact same build and automatically picks up its own unique `device_id` from eFuse.

---

## Running an Over-The-Air Update

Make sure an MQTT broker (such as Mosquitto) is running and reachable from both your PC and the ESP32.

### Step 1: Start the Firmware Server

Serve compiled `.bin` files from `build/` on port `8070`:

```bash
# Plain HTTP (local LAN dev)
python server/host_server.py --dir build --port 8070

# HTTPS + device allowlist (recommended outside local testing)
python server/host_server.py --dir build --port 8070 --cert server.pem --key key.pem --allow-file allowed.json
```

`allowed.json` can be a simple JSON array of uppercase 12-char device IDs (e.g., `["246F28ABCDEF"]`) or `{"allowed_devices": ["246F28ABCDEF"]}`. Any unlisted device receives `403 Forbidden`.

### Step 2: Monitor Devices & Trigger an Update

Install the Python MQTT dependency once:

```bash
pip install paho-mqtt
```

Watch devices come online and check their `device_id`:

```bash
python server/ota_trigger.py --broker 192.168.1.50 monitor
```

Build a newer firmware (`build/OTA.bin`, or copy it to `build/ota_update.bin`), then trigger an update for a single device or an entire group:

```bash
# Target one specific ESP32
python server/ota_trigger.py --broker 192.168.1.50 trigger \
    --device 246F28ABCDEF \
    --url http://192.168.1.50:8070/OTA.bin \
    --wait-status 30

# Target all devices in a group (optionally filtering one device with --target or matching --version)
python server/ota_trigger.py --broker 192.168.1.50 trigger \
    --group default \
    --url http://192.168.1.50:8070/ota_update.bin \
    --wait-status 30
```

Add `--force` if you want to re-flash even when the firmware version string matches what is already running.

---

## Emulation (Optional, No Hardware Required)

- **Renode:** After running `idf.py build`, load [esp32_ota.resc](esp32_ota.resc) in Renode (`include @esp32_ota.resc`) to boot `build/OTA.elf` and watch `uart0`.
- **QEMU:** You can merge the bootloader, partition table, `ota_data_initial.bin`, and `OTA.bin` into a 4 MB image (`build/qemu_flash.bin` / `esptool.py merge_bin`) and boot it with Espressif's `qemu-system-xtensa` or `idf.py qemu monitor`.
