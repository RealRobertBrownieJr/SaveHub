# Builds savehub_switch1.nro with standard libnx (Switch 1 / Atmosphere).
# Run:  powershell -ExecutionPolicy Bypass -File .\build_switch1.ps1
$ErrorActionPreference = "Stop"

$win = $PSScriptRoot
$msys = "/" + $win.Substring(0, 1).ToLower() + (($win.Substring(2)) -replace '\\', '/')

$bash = "C:\devkitPro\msys2\usr\bin\bash.exe"
if ($env:DEVKITPRO_MSYS) {
    $cand = Join-Path $env:DEVKITPRO_MSYS "usr\bin\bash.exe"
    if (Test-Path $cand) { $bash = $cand }
}
if (-not (Test-Path $bash)) { throw "msys2 bash.exe not found at $bash" }

$cmd = "export DEVKITPRO=/opt/devkitpro; " +
       "export DEVKITARM=/opt/devkitpro/devkitARM; " +
       "export PATH=/opt/devkitpro/devkitA64/bin:/opt/devkitpro/tools/bin:/usr/bin:/bin; " +
       "cd '$msys'; make -j4 PLATFORM=switch1"

& $bash -lc $cmd
exit $LASTEXITCODE
