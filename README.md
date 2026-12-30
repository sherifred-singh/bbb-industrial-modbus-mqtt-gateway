# BeagleBone Black Industrial Modbus-to-MQTT Edge Gateway

Offline-first **Embedded Linux IIoT Edge Gateway** in pure POSIX C11 targeting the **BeagleBone Black Rev C (TI Sitara AM3358 ARM Cortex-A8)** for reliable shop-floor data acquisition over RS-485 Modbus RTU, crash-safe local storage, and MQTT v3.1.1 telemetry synchronization.

---

## System Overview

Manufacturing floors frequently experience Ethernet drops, transient RS-485 wiring faults, and sudden power events. This gateway separates fieldbus acquisition and cloud telemetry into **two isolated Linux processes** backed by transactional local persistence and `systemd` supervision:

1. **`gateway_collector` (Process 1):**
   - Polls field slaves over `/dev/ttyS1` (AM335x UART1 + DE/RE GPIO or `/dev/ttyUSB*`) using POSIX `termios` and Modbus RTU (`0xA001` CRC-16).
   - Buffers acquired frames in an internal `pthread` producer-consumer ring queue with overflow accounting.
   - Commits frames durably to disk (`SQLite WAL` with `PRAGMA synchronous=FULL`) and notifies `gateway_uploader` over an `AF_UNIX` domain socket.
2. **`gateway_uploader` (Process 2):**
   - Connects to the remote MQTT broker over TCP/IP using a zero-dependency MQTT v3.1.1 QoS 1 client (`CONNECT`, `PUBLISH`, `PUBACK`, `PINGREQ`).
   - During network outages, local telemetry continues accumulating safely on eMMC within a strict bounded storage cap (oldest *already-acknowledged* records pruned first, followed by oldest unsent FIFO eviction on quota saturation).
   - On reconnect, drains unsynced rows in monotonic `id` order and marks each row acknowledged only after receiving `PUBACK` (preventing loss and minimizing duplicate uploads).
3. **`gatewayctl` (CLI Diagnostic Tool):**
   - Queries live collector/uploader counters (`poll_ok`, `crc_errors`, `timeouts`, `pending_rows`, `mqtt_state`) via `AF_UNIX` IPC without disturbing polling deadlines.

---

## Why Embedded Linux Instead of a Bare-Metal MCU?

| Requirement | Embedded Linux (AM3358 + 512 MB DDR3 + 4 GB eMMC) | Microcontroller Alternative |
| :--- | :--- | :--- |
| **Multi-day offline buffering** | Transactional SQLite WAL over eMMC filesystem with crash recovery | Limited SRAM/Flash; custom wear-leveling required |
| **Fault isolation** | Uploader `SIGKILL` or TCP hang does not interrupt RS-485 polling | Single address space; socket hang risks watchdog reset |
| **Networking & diagnostics** | Native kernel TCP/IP stack, `systemd`, `gdb`, `strace`, `dmesg` | LwIP stack tuning, limited runtime field inspection |

---

## Repository Structure

```text
bbb-industrial-modbus-mqtt-gateway/
├── docs/
│   └── 01_ARCHITECTURE_AND_EDGE_CASE_SPEC.md   # Full requirements, diagrams, IPC & failure tests
├── include/                                    # Public module interfaces (to be populated Stage 2+)
├── src/                                        # collector, uploader, modbus, storage, mqtt modules
├── systemd/                                    # Process unit files & watchdog configuration
├── tests/                                      # PTY Modbus sim, TCP fault injection, crash/quota tests
├── .gitignore
├── LICENSE
└── README.md
```

---

## Architecture & Build Roadmap

See [docs/01_ARCHITECTURE_AND_EDGE_CASE_SPEC.md](docs/01_ARCHITECTURE_AND_EDGE_CASE_SPEC.md) for the complete system specification, pin mapping, thread/IPC boundaries, and the 7 mandatory edge-case test scenarios before firmware implementation begins.
