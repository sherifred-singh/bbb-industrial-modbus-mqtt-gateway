# System Requirements, Architecture & Failure Analysis Specification

**Project:** `bbb-industrial-modbus-mqtt-gateway` (Project 01 — Embedded Linux)  
**Target Platform:** BeagleBone Black Rev C (TI Sitara AM3358, ARM Cortex-A8 @ 1 GHz, 512 MB DDR3L, 4 GB eMMC, Debian Linux)  
**Language & Toolchain:** POSIX C11 (`-std=gnu11 -Wall -Wextra -Werror`), Cross-Compiler `arm-linux-gnueabihf-gcc`

---

## 1. Customer & Operational Requirements

1. **Multi-Device RS-485 Field Acquisition:** Poll up to 8 Modbus RTU slave nodes (`0x01`–`0x08`, Function Codes `0x03` / `0x04`) at configurable intervals (`500 ms` default) over `9600`/`19200`/`115200` baud 8N1 serial links.
2. **Offline-First Local Persistence:** Zero sample loss across Ethernet disconnects or broker downtime using transactional disk persistence (`SQLite WAL`, `synchronous=FULL`).
3. **Bounded Disk Quota Protection:** Telemetry database must never fill the 4 GB eMMC root filesystem (`/`). Enforce a configurable maximum storage budget (e.g., `64 MB` / `500,000 rows`) with deterministic FIFO pruning.
4. **Process Isolation & Crash Resilience:** A crash or hang in the cloud/MQTT uploader must not interrupt RS-485 serial acquisition. `systemd` must restart failed services cleanly within `< 5 s`.
5. **Remote Telemetry & Diagnostics:** Publish batched or sequential JSON/compact frames over MQTT v3.1.1 QoS 1 with keepalive supervision (`PINGREQ`/`PINGRESP`), exponential reconnect backoff (`1 s -> 30 s`), and a local `gatewayctl` UNIX socket status CLI.

---

## 2. Hardware Interface & Pin Mapping (BeagleBone Black Rev C)

| Interface | Linux Device / Node | Header Pin / Resource | Notes |
| :--- | :--- | :--- | :--- |
| **RS-485 UART1 TX** | `/dev/ttyS1` | `P9_24` (GPIO0_15) | 3.3V TTL -> MAX3485/MAX485 (via 3.3V-safe transceiver) |
| **RS-485 UART1 RX** | `/dev/ttyS1` | `P9_26` (GPIO0_14) | Strictly 3.3V max input (use level shifter for 5V MAX485) |
| **RS-485 DE/RE** | kernel `TIOCSRS485` / GPIO | `P9_12` (GPIO1_28) | Optional manual direction control if USB-RS485 is not used |
| **USB-to-RS485 (Alt)** | `/dev/ttyUSB0` | USB Type-A Host | Auto-direction hardware adapters supported natively |
| **Ethernet Uplink** | `eth0` | RJ-45 (LAN8710A) | TCP/IP MQTT v3.1.1 broker link (Port 1883) |
| **Storage Path** | `/var/lib/bbb-gateway/` | 4 GB eMMC | Persistent SQLite database + WAL journal |

---

## 3. Software Architecture & Multi-Process Data Flow

```mermaid
flowchart LR
    subgraph Hardware
        RS485["RS-485 Slaves / PTY Sim"]
        EMMC["eMMC Storage (SQLite WAL)"]
        NET["MQTT Broker (TCP/1883)"]
    end

    subgraph P1["Process 1: gateway_collector"]
        T1["Thread 1: Modbus Poller (termios + CRC16)"]
        Q1["Mutex Ring Queue (Bounded 256 Frames)"]
        T2["Thread 2: Storage Writer (SQLite WAL + Quota)"]
        T1 --> Q1 --> T2
    end

    subgraph P2["Process 2: gateway_uploader"]
        T3["SQLite Reader -> MQTT QoS 1 State Machine"]
    end

    CLI["Process 3: gatewayctl (AF_UNIX Client)"]

    RS485 -->|UART /dev/ttyS1| T1
    T2 -->|fsync Commit| EMMC
    T2 -.->|AF_UNIX Wake Notify| T3
    EMMC -->|Fetch Unacked Batch| T3
    T3 -->|CONNECT/PUBLISH/PUBACK| NET
    NET -->|PUBACK| T3
    T3 -->|Mark acked=1 Transaction| EMMC
    CLI <-->|AF_UNIX Stats/Cmd| P1
    CLI <-->|AF_UNIX Stats/Cmd| P2
```

### Why Two Processes + `pthreads` + `AF_UNIX` IPC?
* **Inside `gateway_collector`:** `Thread 1` (Modbus serial polling) never blocks on eMMC flash write latency because it pushes decoded frames into an in-memory mutex/condvar ring queue drained asynchronously by `Thread 2` (SQLite writer).
* **Between Processes:** `gateway_collector` and `gateway_uploader` share the SQLite WAL database (`WAL` allows concurrent single-writer + non-blocking reader) and exchange wakeup/status messages over `/run/bbb-gateway/ipc.sock` (`AF_UNIX` datagram/stream). Killing `gateway_uploader` leaves serial polling 100% intact.

---

## 4. Storage Schema & Power-Fail Guarantees

```sql
CREATE TABLE IF NOT EXISTS telemetry (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    seq_no      INTEGER NOT NULL,
    ts_utc_ms   INTEGER NOT NULL,
    slave_id    INTEGER NOT NULL,
    reg_addr    INTEGER NOT NULL,
    raw_value   INTEGER NOT NULL,
    quality     INTEGER NOT NULL,   -- 0=OK, 1=CRC_ERR, 2=TIMEOUT
    acked       INTEGER NOT NULL DEFAULT 0
);
CREATE INDEX IF NOT EXISTS idx_telemetry_acked ON telemetry(acked, id);
```

* **Durability:** `PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL; PRAGMA busy_timeout=3000;`
* **Idempotency & Duplicate Prevention:** `gateway_uploader` transmits `(seq_no, ts_utc_ms, slave_id, reg_addr, raw_value)` with MQTT `QoS 1` and updates `acked = 1` inside a transaction only after `PUBACK` arrives. If the process crashes mid-flight after publishing before committing `acked = 1`, the broker/consumer can deduplicate cleanly via `(slave_id, seq_no)`.
* **Storage-Full Protection:** Before inserting a batch when `row_count >= MAX_DB_ROWS`:
  1. First delete oldest rows where `acked = 1`.
  2. If `acked = 1` rows are zero (long offline outage), evict the oldest `acked = 0` rows in batches and increment `dropped_storage_full_total` telemetry counter.

---

## 5. Edge-Case & Fault-Injection Matrix (Required Validation)

| # | Failure Scenario | Expected System Behavior | Verification Method |
| :---: | :--- | :--- | :--- |
| **1** | **Network Disconnection** | `gateway_uploader` detects socket `ECONNRESET`/`ETIMEDOUT`, closes socket, enters exponential backoff (`1s..30s`); collector keeps writing locally with zero lost samples. | Unplug `eth0` or block port `1883` (`iptables`/`nc` mock drop), reconnect after 60 s and assert 100% row drain. |
| **2** | **Process Crash (`SIGKILL`)** | `systemd` restarts crashed daemon (`Restart=always`); SQLite WAL recovers cleanly with zero corrupted rows and resumes from lowest unacked `id`. | `kill -9 $(pidof gateway_uploader)` under load; verify `dmesg`/journal restart and intact DB integrity check. |
| **3** | **Storage Full Quota** | Reaching configured `MAX_DB_ROWS` evicts synced rows first, then oldest unsynced rows safely without `ENOSPC` crash. | Inject low quota (`MAX_DB_ROWS=100`) and push 250 frames; verify row count stays bounded and `evicted_count` increments. |
| **4** | **Invalid Modbus CRC** | Frame rejected immediately before queue push; `crc_error_count` increments cleanly; bad data never enters SQLite. | Virtual PTY slave injects corrupted CRC byte (`^ 0xFF`). |
| **5** | **Serial Timeout / Missing Slave** | `select()`/`poll()` returns after `200 ms` response timeout without blocking other slaves or tripping `systemd` watchdog. | Disconnect slave or mute PTY reply for Slave ID `0x02` while polling `0x01`. |
| **6** | **Internal Queue Overflow** | If disk writer stalls while serial bursts arrive, ring queue drops/overwrites deterministically with `queue_overflow_count++` and zero deadlock. | Inject artificial `sleep` in writer thread during rapid polling burst. |
| **7** | **Duplicate Upload Prevention** | `acked=1` atomic update after `PUBACK`; MQTT `DUP=1` flag on QoS 1 retransmit; `(slave_id, seq_no)` carried in payload. | Drop `PUBACK` once in mock broker and confirm clean retry + eventual `acked=1`. |

---

## 6. Incremental Development & Git Commit Plan

Implementation will proceed strictly step-by-step with verification at every commit:

1. **Commit 1 (Current):** Repository skeleton, `.gitignore`, `LICENSE`, `README.md`, Architecture & Edge-Case Spec.
2. **Commit 2:** Public headers (`include/*.h`) + `Makefile` supporting native host `gcc` and `arm-linux-gnueabihf-gcc`.
3. **Commit 3:** Modbus RTU master (`src/modbus_rtu.c`, CRC-16, POSIX `termios`) + Linux PTY slave fault simulator test.
4. **Commit 4:** Crash-safe SQLite WAL / file persistence engine (`src/storage_wal.c`) + quota eviction & recovery tests.
5. **Commit 5:** Zero-dependency MQTT v3.1.1 QoS 1 TCP client (`src/mqtt_client.c`) + mock TCP broker fault-injection test.
6. **Commit 6:** `gateway_collector`, `gateway_uploader`, `AF_UNIX` IPC, and `gatewayctl` CLI.
7. **Commit 7:** `systemd` service unit files (`WatchdogSec`, `Restart=always`), `gdb`/`strace`/`dmesg` debug guide, and CI workflow (`.github/workflows/ci.yml`).
8. **Commit 8:** Measured validation outputs on target hardware / Linux test harness.
