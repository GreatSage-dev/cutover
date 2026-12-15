param(
    [string]$QnxEnv = "C:\qnx800\qnxsdp-env.bat",
    [string]$Qemu   = "C:\Program Files\qemu\qemu-system-x86_64.exe",
    [string]$LogFile = "C:\qnx_workspace\cutover_run.log"
)

$ErrorActionPreference = "Stop"

Write-Host "[1/3] Compiling QNX 8.0 x86_64 binaries with qcc..."
cmd /c "call `"$QnxEnv`" && qcc -Vgcc_ntox86_64 -Wall -Wextra -O2 -o brake_ecu src\brake_ecu.c -lslog2 && qcc -Vgcc_ntox86_64 -Wall -Wextra -O2 -o cutover_supervisor src\cutover_supervisor.c -lslog2 && qcc -Vgcc_ntox86_64 -Wall -Wextra -O2 -o cutover_test tests\test_cutover.c && mkifs cutover.build cutover.ifs"
if ($LASTEXITCODE -ne 0) { throw "QNX build or mkifs failed with exit code $LASTEXITCODE" }

Write-Host "[2/3] Booting cutover.ifs inside QEMU (QNX 8.0 procnto-smp-instr)..."
$logDir = Split-Path -Parent $LogFile
if ($logDir -and !(Test-Path $logDir)) { New-Item -ItemType Directory -Path $logDir | Out-Null }
Remove-Item $LogFile -ErrorAction SilentlyContinue

$proc = Start-Process -FilePath $Qemu `
    -ArgumentList "-cpu","max","-m","512","-smp","2","-kernel","cutover.ifs","-serial","file:$LogFile","-display","none","-no-reboot" `
    -PassThru

for ($i = 0; $i -lt 25; $i++) {
    Start-Sleep -Seconds 1
    if ((Test-Path $LogFile) -and ((Get-Content $LogFile -Raw) -match "Cutover Verification Complete")) {
        break
    }
}
if (!$proc.HasExited) { Stop-Process -Id $proc.Id -Force }

Write-Host "[3/3] Live QNX 8.0 Serial Output:"
$out = Get-Content $LogFile -Raw
Write-Host $out

if ($out -notmatch "SUMMARY: 11/11 TESTS PASSED") {
    throw "Cutover verification failed!"
}
Write-Host "ALL 11/11 QNX 8.0 TESTS PASSED."
exit 0
