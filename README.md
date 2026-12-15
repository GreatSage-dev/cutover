# Cutover

**Zero-downtime ISO 14229 UDS / ISO 11898 CAN ECU hot-swap on QNX OS 8.0.**

Cutover hot-swaps live QNX 8.0 vehicle ECU resource managers via `_RESMGR_FLAG_BEFORE` pathname stacking with 0 dropped CAN frames and instant rollback on math divergence, `SIGSEGV`, hang, or spoofed UDS commands.

---

## Why This Only Works on QNX 8.0

Today's automotive OTA updates rely on **ISO 14229 UDS `0x11 ECUReset`**, forcing vehicles to park for 20-45 minutes while ECUs reboot. On monolithic kernels, you cannot stack two live user-space device servers on the same `/dev/ecu/brake` path.

Cutover leverages **7 native QNX OS 8.0 primitives**:
1. **Resource Manager Pathname Stacking (`_RESMGR_FLAG_BEFORE`)**: Mounts candidate ECU `v2` directly onto `/dev/ecu/brake` alongside live `v1`, eliminating any `ENOENT` window during handoff (`mount=3.18 ms` under unaccelerated QEMU TCG).
2. **Microkernel Address-Space Isolation**: A `SIGSEGV` inside candidate `v2` is isolated by `procnto` while live `v1` continues serving concurrent brake frames with `0` lost actuations.
3. **Kernel-Attested Caller Identity (`ConnectClientInfoExt`)**: Blocks unprivileged (`euid != 0`) UDS OTA commands with `UDS 0x7F / NRC 0x33`.
4. **Least-Privilege Ability Confinement (`procmgr_ability`)**: Every `brake_ecu` drops `PROCMGR_AID_REBOOT`, `PROCMGR_AID_SPAWN`, `PROCMGR_AID_SETUID`, and `PROCMGR_AID_SETGID` and locks its ability set after attaching.
5. **Bound Multiprocessing (BMP — `ThreadCtl(_NTO_TCTL_RUNMASK)`)**: Pins active and shadow ECUs to separate CPU cores.
6. **Supervisor Watchdog + Hard `SIGKILL` Recovery**: Deterministically catches wedged/infinite-loop candidate ECUs (`_NTO_CHF_UNBLOCK` starvation) and recovers cleanly.
7. **Structured System Logging (`slog2` / `slog2info`) + Real ELF Binary CRC32**: Hashes all 12,288 bytes of `/proc/boot/brake_ecu` before `posix_spawn()` and logs every rejection, rollback, and `ClockCycles()`-timed cutover.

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
  [PASS] T1 Baseline Live ECU v1 (ISO 11898 CAN)      | 100/100 CAN 0x101 frames OK on ECU v1 (ELF=12288B, CRC=0x8D921B6C)
  [PASS] T2 Attack: Tampered ELF CRC32 Digest         | REJECTED: ELF CRC32 mismatch over 12288B (got=0x8D6D1B93 expected=0x8D921B6C)
  [PASS] T3 Attack: Unprivileged UDS Caller (euid=1000) | REJECTED: unprivileged euid=1000 blocked by ConnectClientInfoExt
  [PASS] T4 Attack: Corrupted Torque Math (+40%)      | ROLLBACK on frame 1: torque divergence (live=160Nm vs cand=224Nm)

Process 8 (brake_ecu) terminated SIGSEGV code=1 fltno=11 ip=0000001389a061ee mapaddr=00000000000011ee ref=0000000000000000
  [PASS] T5 Attack: Candidate SIGSEGV Mid-Swap        | ROLLBACK on frame 3: candidate SIGSEGV/disconnect (errno=3)
  [PASS] T6 Attack: Hung ECU Watchdog (SIGKILL)       | ROLLBACK on frame 3: watchdog timeout -> SIGKILL (errno=3)
  [PASS] T7 THROTTLE: Live v1->v2 Cutover             | CUTOVER OK: v2 live (mount=29657 us, handoff=45023 us, 100/100 shadow, 0 drops)
  [PASS] T8 Attack: Corrupted ISO 11898 CAN CRC8      | Malformed CAN CRC8 rejected with errno=77 (EBADMSG=77)
  [PASS] T9 Attack: Post-Cutover v3 Torque Bug        | ROLLBACK on frame 1: torque divergence (live=160Nm vs cand=224Nm)
  [PASS] T10 THROTTLE: Live v2->v3 Back-to-Back       | CUTOVER OK: v3 live (mount=3185 us, handoff=10277 us, 100/100 shadow, 0 drops)
  [PASS] T11 CONCURRENT: Live Vehicle CAN Stream      | 153/153 live frames actuated, 0 lost, 2 seamless reconnects (v1+v2+v3)
--------------------------------------------------------------------------------
  SUMMARY: 11/11 TESTS PASSED | Active ECU on /dev/ecu/brake = v3 (pid=20484)
================================================================================
```

---

## Codelab & Audit
* **Official `qnx/codelabs`-format Tutorial:** [codelab/cutover-zero-downtime-ecu-hotswap.md](codelab/cutover-zero-downtime-ecu-hotswap.md)
* **Staff-Engineer Audit & Honesty Ledger:** [AUDIT.md](AUDIT.md)
* **License:** [MIT](LICENSE)
