# Cutover

**Update vehicle braking software on QNX OS 8.0 inside a signed safety envelope — zero reboots, zero dropped brake commands.**

## Why It Matters
Car software updates normally require parked flash-and-reboot windows, and a bad update can break a safety controller. Cutover is the QNX 8.0 live-verification and instant-cutover layer for permitted update windows.

## How It Works on QNX OS 8.0
On Linux, swapping a live brake driver means rebooting. On **QNX OS 8.0**, drivers are isolated user-space processes (**Resource Managers**):

* **1. Verify First:** Checks an `HMAC-SHA256` signature over the ELF binary + manifest, plus kernel caller identity (`ConnectClientInfoExt`).
* **2. Shadow-Test Safely:** Runs candidate `v2` in an isolated, `procmgr_ability`-locked process beside live `v1` across 100 live `ISO 11898 CAN` frames.
* **3. Approve Real Fixes, Kill Bad Ones:** Allows calibrated updates inside the signed `±10%` safety envelope (`+5%` wet-road fix: `1800 Nm -> 1890 Nm`). Kills `+40%` overshoots, `SIGSEGV` crashes, or hangs while `v1` keeps braking with **0 drops**.
* **4. Instant Hot-Swap:** Stacks `v2` onto `/dev/ecu/brake` (`_RESMGR_FLAG_BEFORE`) and retires `v1` (`1.51 ms` emulated QEMU mount; bare-metal latency requires hardware).

## Verified in QNX 8.0 QEMU (`procnto-smp-instr`)
* **11/11 self-contained tests passed:** 7 faults/attacks blocked, 2 live swaps (`v1 -> v2 -> v3`), **119/119** concurrent brake frames actuated with **0 lost**.

## Run in 1 Command
* Windows: `.\scripts\build_and_run.ps1`
* Linux/macOS: `./scripts/build_and_run.sh`

## Docs
* [QNX Codelab](codelab/cutover-zero-downtime-ecu-hotswap.md) · [Audit & Limits](AUDIT.md) · [MIT License](LICENSE)
