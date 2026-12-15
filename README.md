# Cutover

**Update a car's braking software while the car is still running — with zero reboots and zero dropped brake commands.**

## The Problem
When a car gets an over-the-air (OTA) software update today, standard automotive updates (`ISO 14229 UDS ECUReset`) force the car to park and reboot for 20-45 minutes. If the new software has a bug, it can brick the controller.

## How Cutover Works on QNX OS 8.0
On Linux, replacing a live brake driver means rebooting the system. On **QNX OS 8.0**, drivers are isolated user-space processes (**Resource Managers**).

1. **Test Side-by-Side:** Cutover starts the new brake software (`v2`) in an isolated process next to the live one (`v1`) and feeds both the same 100 live braking commands (`ISO 11898 CAN`).
2. **Block Bad Updates Automatically:** If `v2` computes wrong brake force, crashes (`SIGSEGV`), hangs, or fails a binary checksum (`CRC32`) or kernel permission check (`ConnectClientInfoExt`), Cutover kills `v2`. The car keeps braking on `v1` with **0 dropped commands**.
3. **Instant Hot-Swap:** If `v2` matches `v1` on all 100 frames, QNX stacks `v2` directly onto `/dev/ecu/brake` (`_RESMGR_FLAG_BEFORE`), retires `v1`, and hands over control in **3.18 ms** (QEMU) with **0 lost brake commands**.

## Verified Results (QNX 8.0 on QEMU)
* **11/11 tests passed** inside real QNX 8.0 (`procnto-smp-instr`).
* **7/7 attacks & faults blocked** (bad binary checksum, unauthorized user, `+40%` brake bug, live `SIGSEGV`, hung loop, bad CAN frame, post-swap regression).
* **153/153 live concurrent brake frames actuated** across two live swaps (`v1 -> v2 -> v3`) with **0 lost frames**.

## Run It in 1 Command (No Hardware Needed)
* **Windows:** `.\scripts\build_and_run.ps1`
* **Linux / macOS:** `./scripts/build_and_run.sh`

## Docs
* **Step-by-Step QNX Codelab:** [codelab/cutover-zero-downtime-ecu-hotswap.md](codelab/cutover-zero-downtime-ecu-hotswap.md)
* **Audit & Known Limits:** [AUDIT.md](AUDIT.md)
* **License:** [MIT](LICENSE)
