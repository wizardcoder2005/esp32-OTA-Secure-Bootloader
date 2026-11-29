# ESP32 Secure OTA Pipeline

**Author:** Souvick Maity

[![ESP-IDF](https://img.shields.io/badge/Framework-ESP--IDF%20v6.0-E7352C?logo=espressif&logoColor=white)](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/)
[![RTOS](https://img.shields.io/badge/RTOS-FreeRTOS-00599C?logo=c&logoColor=white)](https://www.freertos.org/)
[![Emulation](https://img.shields.io/badge/Emulation-QEMU%20%7C%20Renode-4CAF50)](#6-compilation--software-emulation-no-hardware-required)
[![Server](https://img.shields.io/badge/Artifact%20Host-Python%203-3776AB?logo=python&logoColor=white)](https://www.python.org/)
[![Flash](https://img.shields.io/badge/Flash%20Layout-4MB%20Dual--Bank-orange)](#3-dual-bank-memory-architecture)

---

## 1. Executive Summary

Industrial IoT edge nodes deployed across distributed facilities require reliable, zero-touch firmware delivery to patch security vulnerabilities, refine telemetry algorithms, and prevent field bricking. This project implements a modular, fault-tolerant **Over-The-Air (OTA) Firmware Update Pipeline** for the **ESP32** using the **ESP-IDF** framework and **FreeRTOS**, paired with a local Python HTTP artifact repository designed for end-to-end verification in **QEMU** or **Renode** without physical hardware.

---

## 2. Tech Stack & Core APIs

| Component | Technology / API | Responsibility |
| :--- | :--- | :--- |
| **Firmware Framework** | ESP-IDF (C) | Second-stage bootloader, flash partition management, and networking stack |
| **Task Scheduling** | FreeRTOS | Asynchronous execution of the OTA download task (`advanced_ota_task`) |
| **OTA Engine** | `esp_https_ota` | Streaming image download, flash sector erasing/writing, and partition validation |
| **HTTP Transport** | `esp_http_client` | Underlying HTTP/HTTPS request handling, timeouts, and keep-alive management |
| **Persistent Storage** | `nvs_flash` | Non-Volatile Storage initialization and recovery (`ESP_ERR_NVS_NO_FREE_PAGES`) |
| **Repository Server** | Python `http.server` / `socketserver` | Local HTTP binary host serving compiled firmware images on port `8070` |

---

## 3. Dual-Bank Memory Architecture

To eliminate single-point-of-failure bricking during power loss or dropped connections, the 4MB SPI flash is partitioned into a **dual-bank (A/B) OTA layout** governed by the `otadata` state partition:

```text
+-------------------------------------------------------------------+
|                     ESP32 Second-Stage Bootloader                 |
|     Reads `otadata` (0xd000) -> Selects Active Boot Partition     |
+-------------------------------------------------------------------+
         |                                         |
         v                                         v
+-------------------+                     +-------------------+
|  Active: ota_0    |  --- OTA Stream --> |  Target: ota_1    |
|  (0x110000, 1MB)  |    esp_https_ota    |  (0x210000, 1MB)  |
+-------------------+                     +-------------------+
```

1. **Non-Destructive Writes:** While the running firmware executes from the active bank (e.g., `factory` or `ota_0`), incoming firmware bytes are streamed into the passive bank (`ota_1`).
2. **Atomic Boot Switch:** Once `esp_https_ota()` validates the downloaded image header and checksum, it updates `otadata` to point to the newly staged partition and invokes `esp_restart()`.
3. **Automatic Rollback:** If the updated image fails to boot or crashes before self-test confirmation (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`), the bootloader reverts `otadata` to the previously known-good slot.

### 4MB Flash Partition Table (`partitions.csv`)

| Partition | Type | SubType | Offset | Size | Purpose |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `nvs` | `data` | `nvs` | `0x9000` | `16 KB` (`0x4000`) | Key-value non-volatile storage |
| `otadata` | `data` | `ota` | `0xd000` | `8 KB` (`0x2000`) | Active OTA slot & rollback metadata |
| `phy_init` | `data` | `phy` | `0xf000` | `4 KB` (`0x1000`) | RF PHY calibration data |
| `factory` | `app` | `factory` | `0x10000` | `1 MB` | Baseline golden factory application |
| `ota_0` | `app` | `ota_0` | `0x110000` | `1 MB` | Primary OTA application slot (Bank A) |
| `ota_1` | `app` | `ota_1` | `0x210000` | `1 MB` | Secondary OTA application slot (Bank B) |

---

## 4. Repository Structure

```text
.
├── CMakeLists.txt           # Top-level ESP-IDF project configuration
├── partitions.csv           # Custom 4MB dual-bank OTA partition table
├── main/
│   ├── CMakeLists.txt       # Component registration & networking dependencies
│   ├── main.c               # NVS initialization, boot banner, and task launch
│   ├── ota_manager.c        # FreeRTOS OTA task & esp_https_ota integration
│   └── ota_manager.h        # Public OTA manager interface
└── server/
    └── host_server.py       # Local Python HTTP server serving ../build on port 8070
```

---

## 5. Key Engineering Practices

- **Decoupled OTA Subsystem:** Networking and flash-update logic is isolated inside `main/ota_manager.c` and exposed via `start_ota_update_task()` in `main/ota_manager.h`, keeping `main/main.c` focused on system initialization.
- **Resilient NVS Bootstrapping:** `app_main()` handles `ESP_ERR_NVS_NO_FREE_PAGES` and `ESP_ERR_NVS_NEW_VERSION_FOUND` by erasing and re-initializing NVS automatically.
- **Emulator-Ready Networking:** `advanced_ota_task` targets `http://10.0.2.2:8070/ota_update.bin`, matching QEMU's SLIRP user-mode gateway IP to reach the host machine's Python server directly.

---

## 6. Compilation & Software Emulation (No Hardware Required)

### Step 1: Configure Target & Partition Settings

Activate your ESP-IDF environment, then launch `menuconfig`:

```bash
idf.py set-target esp32
idf.py menuconfig
```

Configure the following options:
- **Partition Table:** `Partition Table` -> `Partition Table` -> **`Custom partition table CSV`** (`partitions.csv`).
- **Flash Size:** `Serial flasher config` -> `Flash size` -> **`4 MB`**.
- **Allow Plain HTTP (Local Emulation Only):** `Component config` -> `ESP HTTPS OTA` -> Enable **`Allow HTTP for OTA`** (`CONFIG_ESP_HTTPS_OTA_ALLOW_HTTP`).
- **Rollback Support (Recommended):** `Bootloader config` -> Enable **`Enable app rollback support`**.

### Step 2: Build Base & OTA Firmware Images

Compile the project:

```bash
idf.py build
```

To prepare an OTA payload (`ota_update.bin`) for the Python server to host, copy or rename the compiled application binary inside `build/`:

```bash
# Linux / macOS
cp build/"OTA udates.bin" build/ota_update.bin

# Windows PowerShell
Copy-Item "build\OTA udates.bin" "build\ota_update.bin"
```

### Step 3: Start the Local Firmware Repository Server

In a dedicated terminal, launch the Python HTTP server on port `8070`:

```bash
python server/host_server.py
```

### Step 4: Run in QEMU or Renode

#### Option A: Espressif QEMU (`idf.py qemu`)

1. Merge the bootloader, partition table, and base firmware into a single 4MB flash image:

   ```bash
   esptool.py --chip esp32 merge_bin -o build/flash_image.bin --flash_mode dio --flash_size 4MB \
       --fill-flash-size 4MB \
       0x1000 build/bootloader/bootloader.bin \
       0x8000 build/partition_table/partition-table.bin \
       0x10000 "build/OTA udates.bin"
   ```

2. Boot the image in Espressif's QEMU with user-mode networking (mapping host access to `10.0.2.2`):

   ```bash
   qemu-system-xtensa -nographic -machine esp32 \
       -drive file=build/flash_image.bin,if=mtd,format=raw \
       -nic user,model=open_eth
   ```

   Or using the integrated ESP-IDF QEMU runner (when `esp-qemu` is installed):

   ```bash
   idf.py qemu monitor
   ```

#### Option B: Renode

1. Load the ESP32 platform description (`platforms/cpus/esp32.repl`) in Renode's monitor (`renode`):

   ```text
   mach create "esp32-ota"
   machine LoadPlatformDescription @platforms/cpus/esp32.repl
   sysbus LoadELF @build/OTA udates.elf
   showAnalyzer uart0
   start
   ```

2. Observe `uart0` output: after printing `Running Base Firmware Version 1.0.0` and completing the 10-second initialization delay, `advanced_ota_task` initiates the OTA request to `http://10.0.2.2:8070/ota_update.bin`.
