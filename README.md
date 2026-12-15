# Cutover

**Verify and hot-swap vehicle ECU software on QNX OS 8.0 inside a signed safety envelope — with zero reboots and zero dropped brake commands.**

## The Problem
Automotive over-the-air (OTA) updates (`ISO 14229 UDS`) require long flash-and-reboot maintenance windows, and a bad update can brick or misbehave on a safety controller. Cutover is the **QNX 8.0 live-verification and instant-cutover layer** for permitted update windows.

## How Cutover Works on QNX OS 8.0
On monolithic kernels, replacing a live driver requires rebooting. On **QNX OS 8.0**, drivers are isolated user-space processes (**Resource Managers**).

1. **Authenticate First (`HMAC-SHA256` + `ConnectClientInfoExt`):** Cutover verifies an RFC 2104 `HMAC-SHA256` tag over the actual ELF binary and signed manifest, plus kernel-attested caller identity (`euid=0`).
2. **Shadow-Test Inside a Safety Envelope:** Cutover starts candidate `v2` in an isolated, `procmgr_ability`-locked process alongside live `v1` and feeds both 100 live `ISO 11898 CAN` frames. Legitimate fixes inside the signed envelope (such as a **`+5%` wet-road calibration: `1800 Nm -> 1890 Nm`** inside `±10%`) pass; runaway overshoots (`+40%`), zero-pedal bugs, `SIGSEGV` crashes, or infinite loops are killed while `v1` keeps running with **0 dropped frames**.
3. **Instant Hot-Swap (`_RESMGR_FLAG_BEFORE`):** Once verified, QNX stacks `v2` onto `/dev/ecu/brake` and retires `v1` with **0 lost brake commands** (`1.51 ms` emulated QEMU mount demo timing; bare-metal RT latency requires target hardware).

## Self-Contained QEMU Verification Suite (QNX 8.0 `procnto-smp-instr`)
* **11/11 self-contained tests passed** (`7` attacks/faults blocked, `2` live swaps `v1 -> v2 -> v3`, `119/119` concurrent live brake frames actuated with `0` lost).

## Run It in 1 Command (No Hardware Needed)
* **Windows:** `.\scripts\build_and_run.ps1`
* **Linux / macOS:** `./scripts/build_and_run.sh`

## Docs
* **Step-by-Step QNX Codelab:** [codelab/cutover-zero-downtime-ecu-hotswap.md](codelab/cutover-zero-downtime-ecu-hotswap.md)
* **Audit & Known Limits:** [AUDIT.md](AUDIT.md)
* **License:** [MIT](LICENSE)
