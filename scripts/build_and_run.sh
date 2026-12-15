#!/usr/bin/env bash
set -euo pipefail

QNX_ENV="${QNX_ENV:-$HOME/qnx800/qnxsdp-env.sh}"
LOG_FILE="${LOG_FILE:-/tmp/cutover_run.log}"

# shellcheck disable=SC1090
source "$QNX_ENV"

echo "[1/3] Compiling QNX 8.0 x86_64 binaries with qcc..."
qcc -Vgcc_ntox86_64 -Wall -Wextra -O2 -o brake_ecu src/brake_ecu.c -lslog2
qcc -Vgcc_ntox86_64 -Wall -Wextra -O2 -o cutover_supervisor src/cutover_supervisor.c -lslog2
qcc -Vgcc_ntox86_64 -Wall -Wextra -O2 -o cutover_test tests/test_cutover.c
mkifs cutover.build cutover.ifs

echo "[2/3] Booting cutover.ifs inside QEMU..."
rm -f "$LOG_FILE"
qemu-system-x86_64 -cpu max -m 512 -smp 2 -kernel cutover.ifs \
  -serial "file:$LOG_FILE" -display none -no-reboot &
QPID=$!

for _ in $(seq 1 25); do
  sleep 1
  if [ -f "$LOG_FILE" ] && grep -q "Cutover Verification Complete" "$LOG_FILE"; then
    break
  fi
done
kill "$QPID" 2>/dev/null || true

echo "[3/3] Live QNX 8.0 Serial Output:"
cat "$LOG_FILE"
grep -q "SUMMARY: 11/11 TESTS PASSED" "$LOG_FILE"
echo "ALL 11/11 QNX 8.0 TESTS PASSED."
