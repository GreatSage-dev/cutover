# Cutover

**Zero-downtime ISO 14229 UDS / ISO 11898 CAN ECU hot-swap on QNX OS 8.0.**

Cutover hot-swaps live QNX 8.0 vehicle ECU resource managers via `_RESMGR_FLAG_BEFORE` pathname stacking with 0 dropped CAN frames and instant rollback on math divergence, `SIGSEGV`, hang, or spoofed UDS commands.

---

## Why This Only Works on QNX 8.0

Today's automotive OTA updates rely on **ISO 14229 UDS `0x11 ECUReset`**, forcing vehicles to park for 20-45 minutes while ECUs reboot. On monolithic kernels, you cannot stack two live user-space device servers on the same `/dev/ecu/brake` path.

Cutover leverages **6 native QNX OS 8.0 primitives**:
1. **Resource Manager Pathname Stacking (`_RESMGR_FLAG_BEFORE`)**: Mounts candidate ECU `v2` directly onto `/dev/ecu/brake` alongside live `v1`, eliminating any `ENOENT` window during handoff.
2. **Microkernel Address-Space Isolation**: A `SIGSEGV` inside candidate `v2` is isolated by `procnto` while live `v1` continues serving brake frames with `0` drops.
3. **Kernel-Attested Caller Identity (`ConnectClientInfoExt`)**: Blocks unprivileged (`euid != 0`) UDS OTA commands with `UDS 0x7F / NRC 0x33`.
4. **Bound Multiprocessing (BMP — `ThreadCtl(_NTO_TCTL_RUNMASK)`)**: Pins active and shadow ECUs to separate CPU cores.
5. **Supervisor Watchdog + Hard `SIGKILL` Recovery**: Deterministically catches wedged/infinite-loop candidate ECUs (`_NTO_CHF_UNBLOCK` starvation) and recovers cleanly.
6. **Structured System Logging (`slog2` / `slog2info`)**: Records every UDS rejection, shadow rollback, and microsecond-timed (`ClockCycles()`) cutover.

---

## Architecture

```
  ISO 14229 UDS Client ──► /dev/cutover/uds (cutover_supervisor)
                                │   ├─ ConnectClientInfoExt() (euid=0 gate)
                                │   ├─ IEEE 802.3 CRC32 digest check
                                │   └─ Shadow Diff (100 live ISO 11898 CAN frames)
                                │         ├─► /dev/ecu/brake        (ECU v1, CPU 0)
                                │         └─► /dev/ecu/brake_shadow (ECU v2, CPU 1)
                                │
                          [100/100 Match?]
                           ├─ NO  (Math bug / SIGSEGV / Hang) ──► SIGKILL v2, v1 untouched (0 drops)
                           └─ YES ──► DCMD_CUTOVER_PROMOTE (_RESMGR_FLAG_BEFORE on /dev/ecu/brake)
                                      ──► Retire v1 cleanly ──► v2 live (0 ENOENT gap)
```

---

## Quick Start (1 Command — No Hardware Required)

Requires **QNX SDP 8.0** (free via [QNX Everywhere](https://www.qnx.com/products/everywhere)) and **QEMU** (`qemu-system-x86_64`).

### Windows (PowerShell)
```powershell
.\scripts\build_and_run.ps1
```

### Linux / macOS
```bash
chmod +x scripts/build_and_run.sh
./scripts/build_and_run.sh
```

---

## Verified Live Output (QNX 8.0 `procnto-smp-instr` on QEMU)

```text
================================================================================
  CUTOVER - Zero-Downtime ISO 14229 UDS / ISO 11898 CAN ECU Hot-Swap on QNX 8.0
================================================================================
  [PASS] T1 Baseline Live ECU v1 (ISO 11898 CAN)      | 100/100 CAN 0x101 frames OK on ECU v1 (0 drops)
  [PASS] T2 Attack: Tampered CRC32 Digest             | REJECTED: CRC32 mismatch (got=0xBAD0C0DE expected=0x81DDCE36)
  [PASS] T3 Attack: Unprivileged UDS Caller (euid=1000) | REJECTED: unprivileged euid=1000 blocked by ConnectClientInfoExt
  [PASS] T4 Attack: Corrupted Torque Math (+40%)      | ROLLBACK on frame 1: torque divergence (live=160Nm vs cand=224Nm)

Process 8 (brake_ecu) terminated SIGSEGV code=1 fltno=11 ip=0000003de7ce717e mapaddr=000000000000117e ref=0000000000000000
  [PASS] T5 Attack: Candidate SIGSEGV Mid-Swap        | ROLLBACK on frame 3: candidate SIGSEGV/disconnect (errno=3)
  [PASS] T6 Attack: Hung ECU Watchdog (TimerTimeout)  | ROLLBACK on frame 3: watchdog timeout -> SIGKILL (errno=3)
  [PASS] T7 THROTTLE: Live v1->v2 Cutover             | CUTOVER OK: v2 active via _RESMGR_FLAG_BEFORE in 21550 us (100/100 shadow OK, 0 drops)
  [PASS] T8 Attack: Corrupted ISO 11898 CAN CRC8      | Malformed CAN CRC8 rejected with errno=77 (EBADMSG=77)
  [PASS] T9 Attack: Post-Cutover v3 Torque Bug        | ROLLBACK on frame 1: torque divergence (live=160Nm vs cand=224Nm)
  [PASS] T10 THROTTLE: Live v2->v3 Back-to-Back       | CUTOVER OK: v3 active via _RESMGR_FLAG_BEFORE in 8043 us (100/100 shadow OK, 0 drops)
--------------------------------------------------------------------------------
  SUMMARY: 10/10 TESTS PASSED | Active ECU on /dev/ecu/brake = v3 (pid=16392)
================================================================================
```

---

## Codelab & Audit
* **Official `qnx/codelabs`-format Tutorial:** [codelab/cutover-zero-downtime-ecu-hotswap.md](codelab/cutover-zero-downtime-ecu-hotswap.md)
* **Staff-Engineer Audit & Honesty Ledger:** [AUDIT.md](AUDIT.md)
* **License:** [MIT](LICENSE)
