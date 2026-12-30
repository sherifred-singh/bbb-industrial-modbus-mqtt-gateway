# BeagleBone Black Industrial Modbus-to-MQTT Edge Gateway

Offline-first **Embedded Linux IIoT Edge Gateway** written in POSIX C11 targeting the **BeagleBone Black Rev C (TI Sitara AM3358 ARM Cortex-A8 @ 1 GHz)** for resilient RS-485 Modbus RTU acquisition, transactional SQLite WAL local persistence, and MQTT v3.1.1 QoS 1 synchronization.

---

## System Architecture

```text
  RS-485 Slaves (/dev/ttyS1)
          |
          v  [termios + CRC-16 + pthreads Ring Queue]
  gateway_collector (Process 1) --AF_UNIX IPC--> gatewayctl (CLI)
          |
          v  [SQLite WAL + synchronous=FULL + FIFO Quota]
   telemetry.db (eMMC Persistence)
          |
          v  [POSIX TCP/IP + MQTT v3.1.1 QoS 1 + Backoff]
  gateway_uploader (Process 2) ---> Remote MQTT Broker (:1883)
```

### Engineering Design Choices
1. **Multi-Process Isolation (`gateway_collector` + `gateway_uploader`):** A network hang or `SIGKILL` crash inside `gateway_uploader` never drops RS-485 polling deadlines in `gateway_collector`. Both run under `systemd` (`Restart=always`).
2. **Thread Decoupling & Monotonic Condition Waits:** `gateway_collector` decouples `modbus_poll_thread` from disk flash writes via a bounded mutex ring queue using `CLOCK_MONOTONIC` condition waits (immune to NTP wall-clock jumps).
3. **Crash-Safe Bounded Storage:** SQLite operates in `WAL` + `synchronous=FULL` mode. When reaching `MAX_DB_ROWS`, synced rows (`acked=1`) are pruned first, followed by oldest unsynced rows (`acked=0`) to guarantee rootfs never saturates.
4. **Zero-Dependency ARMv7-A Cross-Compile:** Built against vendored public-domain SQLite amalgamation (`sqlite3.c`) and a custom POSIX socket MQTT v3.1.1 QoS 1 codec (`DUP=1` retransmission on dropped `PUBACK`).

---

## Build & Run Validation Suite

### Native Linux Host Build & Fault-Injection Tests
```bash
make
make tests
```
Runs 4 standalone automated test suites covering:
- `test_modbus_pty`: Real Linux PTY serial slave (`FC03` read, injected CRC corruption, missing-slave timeout, ring queue overflow)
- `test_storage_wal`: SQLite WAL durability across reopen, selective `PUBACK` commit, and `MAX_DB_ROWS` FIFO eviction
- `test_mqtt_broker`: Local TCP broker (`CONNECT/CONNACK`, `QoS 1 PUBLISH/PUBACK`, `PINGREQ`, mid-flight drop + `DUP=1` recovery)
- `test_fault_e2e`: Multi-process `fork()`/`execl()` end-to-end test (`AF_UNIX` offline buffering check + `SIGKILL` uploader crash + respawn drain to 0 pending)

### Cross-Compile for BeagleBone Black (ARMv7-A Hard-Float)
```bash
make clean
make CC=arm-linux-gnueabihf-gcc
file bin/gateway_collector bin/gateway_uploader bin/gatewayctl
```

---

## Field Diagnostics & Deployment (`systemd`, `gdb`, `strace`, `dmesg`)

```bash
# Install binaries & systemd services on BeagleBone Black
sudo install -m 755 bin/gateway_collector bin/gateway_uploader bin/gatewayctl /usr/local/bin/
sudo cp systemd/*.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now gateway-collector gateway-uploader

# Live IPC stats from AF_UNIX diagnostic socket
gatewayctl

# Linux field troubleshooting tools
sudo systemctl status gateway-collector gateway-uploader
sudo journalctl -u gateway-uploader -f
sudo strace -e trace=network,read,write -p $(pidof gateway_uploader)
dmesg | grep -i tty
```

See [docs/01_ARCHITECTURE_AND_EDGE_CASE_SPEC.md](docs/01_ARCHITECTURE_AND_EDGE_CASE_SPEC.md) for pin mappings, database schema, and the full fault-injection matrix.
