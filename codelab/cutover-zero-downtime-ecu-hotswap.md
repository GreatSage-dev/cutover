summary: Build and crash-test a zero-downtime ISO 14229 UDS / ISO 11898 CAN ECU hot-swapper on QNX 8.0 using Resource Manager pathname stacking (_RESMGR_FLAG_BEFORE), ConnectClientInfoExt, Bound Multiprocessing, and QEMU.
id: cutover-zero-downtime-ecu-hotswap
categories: automotive, qnx-os, qemu
tags: qnx8, resmgr, mkifs, uds, can, slog2, bmp, qemu
status: Published
authors: Cutover Contributors
platforms: x86_64, qemu
published: 2026-12-15
featured: true

# Zero-Downtime Automotive ECU Hot-Swap on QNX 8.0 (QEMU)

## Overview
Duration: 3:00

In modern Software-Defined Vehicles (SDVs), applying an Over-the-Air (OTA) firmware update via **ISO 14229 UDS (`0x11 ECUReset`)** forces the vehicle to park for 20-45 minutes while controllers reboot. On monolithic kernels, replacing a live device driver requires unloading kernel modules or rebooting the OS.

On **QNX OS 8.0**, drivers and ECUs are isolated user-space **Resource Managers**. Using QNX's unique pathname union stacking (**`_RESMGR_FLAG_BEFORE`**), you can mount ECU **v2** directly in front of live ECU **v1** on `/dev/ecu/brake`, shadow-verify 100 live **ISO 11898 CAN** frames in parallel, and atomically cut over in milliseconds with **zero dropped frames**—or instantly roll back if v2 diverges, segfaults, or hangs.

### What You'll Build
* A custom bootable **QNX 8.0 x86_64 IFS image** (`cutover.ifs`) built with `mkifs` and running in **QEMU** (no physical hardware required).
* **`brake_ecu`**: An isolated QNX Resource Manager pinned via **Bound Multiprocessing (BMP)** (`ThreadCtl(_NTO_TCTL_RUNMASK)`) serving ISO 11898 CAN brake frames over `/dev/ecu/brake`.
* **`cutover_supervisor`**: An **ISO 14229 UDS** supervisor on `/dev/cutover/uds` using **`ConnectClientInfoExt()`** for kernel-attested caller identity, IEEE 802.3 CRC32 verification, a dedicated watchdog thread, and **`slog2`** audit logging.
* **`cutover_test`**: A 10-test adversarial & throttle suite proving 7 attacks/regressions are blocked and back-to-back `v1 -> v2 -> v3` hot-swaps succeed with `0` dropped frames.

### Prerequisites
* **QNX Software Development Platform (SDP) 8.0** (free non-commercial license via [QNX Everywhere](https://www.qnx.com/products/everywhere)).
* **QEMU** (`qemu-system-x86_64`) on Windows, Linux, or macOS.

## Step 1: Understand QNX 8.0 Pathname Stacking (`_RESMGR_FLAG_BEFORE`)
Duration: 4:00

In QNX OS 8.0, `procnto` maintains a pathname prefix tree mapping paths like `/dev/ecu/brake` to user-space servers.

1. **Baseline:** `brake_ecu` (v1) attaches `/dev/ecu/brake` on CPU 0.
2. **Shadow Staging:** When `cutover_supervisor` receives valid `UDS 0x34` + `UDS 0x31`, it spawns `brake_ecu` (v2) in a separate address space on CPU 1 attached to `/dev/ecu/brake_shadow`.
3. **Live Shadow Verification:** The supervisor sends identical ISO 11898 CAN `0x101` frames to both `/dev/ecu/brake` (v1) and `/dev/ecu/brake_shadow` (v2). If v2 produces wrong torque, crashes (`SIGSEGV`), or hangs past the watchdog deadline, the supervisor kills v2 while v1 serves `0` dropped frames.
4. **Atomic Cutover:** Once v2 matches `100/100` frames, the supervisor sends `DCMD_CUTOVER_PROMOTE`. `v2` calls:

```c
g_live_id = resmgr_attach(g_dpp, &g_rattr, "/dev/ecu/brake",
                          _FTYPE_ANY, _RESMGR_FLAG_BEFORE,
                          &g_cfuncs, &g_ifuncs, &g_ioattr);
```

Because `v2` is now attached to `/dev/ecu/brake` alongside `v1`, there is **zero `ENOENT` window** when `v1` detaches and exits cleanly.

> **QNX 8.0 Kernel Gotcha (Important!):** QNX orders multiple `_RESMGR_FLAG_BEFORE` mounts FIFO within the `BEFORE` tier. To support infinite back-to-back swaps (`v1 -> v2 -> v3`), the old active ECU must call `resmgr_detach()` inside `DCMD_CUTOVER_SHUTDOWN` immediately after the new candidate attaches `/dev/ecu/brake`, and the newly promoted candidate must detach `/dev/ecu/brake_shadow`.

## Step 2: Configure the Custom QNX 8.0 `mkifs` Buildfile
Duration: 4:00

QNX SDP 8.0 separates `ldqnx-64.so.2` from `libc.so.6` and links `devc-ser8250` against `libsecpol.so.1`. Inspect `cutover.build`:

```text
[virtual=x86_64,multiboot] .bootstrap = {
    startup-x86 -D8250
    PATH=/proc/boot procnto-smp-instr -v
}

[+script] .script = {
    display_msg "=== Cutover QNX 8.0 Microkernel Booting ==="
    devc-ser8250 -u1 -e -b115200 0x3f8^0,4 &
    waitfor /dev/ser1 4
    reopen /dev/ser1
    slogger2 &
    waitfor /dev/slog2 4

    /proc/boot/brake_ecu 1 1 /dev/ecu/brake 0 &
    waitfor /dev/ecu/brake 4
    /proc/boot/cutover_supervisor &
    waitfor /dev/cutover/uds 4

    /proc/boot/cutover_test
    slog2info -b cutover_sup
    display_msg "=== Cutover Verification Complete ==="
}
```

Note two critical QEMU flags for QNX 8.0 x86_64:
* Always pass **`-cpu max`** (QNX 8.0 x86_64 requires x86-64-v2 instructions).
* Use a **space-free path** for `-serial file:<path>` on Windows hosts.

## Step 3: Compile & Boot in One Command
Duration: 3:00

### Windows (PowerShell)
```powershell
.\scripts\build_and_run.ps1
```

### Linux / macOS
```bash
chmod +x scripts/build_and_run.sh
./scripts/build_and_run.sh
```

Under the hood, the script compiles all 3 binaries with `qcc -Vgcc_ntox86_64 -Wall -Wextra -O2`, packages `cutover.ifs` with `mkifs`, and boots `qemu-system-x86_64 -cpu max -m 512 -smp 2 -kernel cutover.ifs`.

## Step 4: Inspect the Live 11/11 Adversarial, Concurrent & Cutover Proof
Duration: 3:00

Inside QEMU, QNX 8.0 boots in ~1 second and runs 11 real tests:

* **T1 (Baseline):** 100 ISO 11898 CAN `0x101` brake frames on ECU v1 + real IEEE 802.3 CRC32 over `/proc/boot/brake_ecu` (12,288 bytes).
* **T2 (Tampered ELF CRC32):** `UDS 0x34` with corrupted binary digest rejected before `posix_spawn()` (`UDS 0x7F / NRC 0x72`).
* **T3 (Unprivileged Caller):** `seteuid(1000)` caller blocked by kernel-attested `ConnectClientInfoExt()` (`UDS 0x7F / NRC 0x33`).
* **T4 (Silent Math Bug):** Candidate v2 with `+40%` torque overshoot caught on Frame 1 (`live=160Nm vs cand=224Nm`).
* **T5 (Live `SIGSEGV` Crash):** Candidate v2 dereferences `NULL` on Frame 3; QNX `procnto` isolates the fault, supervisor rolls back with `0` drops on live v1.
* **T6 (Hung Firmware DoS):** Candidate v2 spins infinitely; supervisor watchdog sends `SIGKILL`, unblocking IPC with `0` drops.
* **T7 (Throttle — Live `v1 -> v2` Cutover):** Valid v2 passes `100/100` shadow frames and hot-swaps onto `/dev/ecu/brake` via `_RESMGR_FLAG_BEFORE` with `0` dropped frames.
* **T8 (Corrupted CAN CRC8):** Active ECU v2 rejects malformed ISO 11898 frame with `EBADMSG`.
* **T9 (Post-Cutover v3 Regression):** Faulty v3 caught on Frame 1 while v2 stays live.
* **T10 (Throttle — Back-to-Back `v2 -> v3` Cutover):** Second live hot-swap succeeds cleanly (`mount=3.18 ms`, `Active ECU = v3`), proving zero stale mount leaks.
* **T11 (Concurrent Live Vehicle CAN Stream):** An independent background vehicle thread streams ISO 11898 CAN brake frames continuously across `T4`-`T10`, proving `153/153` frames actuated, `0` lost, and `2` seamless reconnects across `v1 -> v2 -> v3` while every ECU runs locked under `procmgr_ability()`.

Finally, `slog2info -b cutover_sup` prints the timestamped QNX kernel audit trail of every rejection, rollback, and cutover.
