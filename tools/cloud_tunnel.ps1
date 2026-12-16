# Starts SaveHub backend (catbox storage) + an account-free HTTPS tunnel (local.tunnel / loca.lt).
# loca.lt resolves through the DNS filter; lhr.life / trycloudflare / serveo subdomains are blocked there.
# Usage: powershell -ExecutionPolicy Bypass -File tools\cloud_tunnel.ps1
$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

function Start-Detached([string]$cmdline) {
    Invoke-CimMethod -ClassName Win32_Process -MethodName Create -Arguments @{ CommandLine = $cmdline } | Out-Null
}

# 1. Backend (WMI launch survives this shell exiting)
$backendUp = $false
try {
    $r = Invoke-WebRequest -Uri 'http://127.0.0.1:8787/api/v1/health' -UseBasicParsing -TimeoutSec 3
    $backendUp = $true
    Write-Host "Backend already running."
} catch { }

if (-not $backendUp) {
    Write-Host "Starting backend (catbox storage)..."
    Remove-Item backend\server.err,backend\server.out -ErrorAction SilentlyContinue
    $c1 = 'cmd.exe /c "cd /d ' + $root + ' && set SAVEHUB_STORAGE=catbox && python -u backend\server.py --host 0.0.0.0 --port 8787 --data backend\data >> backend\server.out 2>> backend\server.err"'
    Start-Detached $c1
    Start-Sleep -Seconds 2
    try {
        (Invoke-WebRequest -Uri 'http://127.0.0.1:8787/api/v1/health' -UseBasicParsing -TimeoutSec 5).Content | Out-Null
    } catch {
        Write-Host "Backend failed to start:"; Get-Content backend\server.err -ErrorAction SilentlyContinue | Select-Object -Last 5
        exit 1
    }
}

# 2. Tunnel (localtunnel via npx; no account)
Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -match 'localtunnel' } | ForEach-Object {
    Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue
}
Remove-Item lt.out,lt.err -ErrorAction SilentlyContinue
$c2 = 'cmd.exe /c "cd /d ' + $root + ' && npx -y localtunnel --port 8787 --local-host 127.0.0.1 > lt.out 2> lt.err"'
Start-Detached $c2

$url = $null
for ($i = 0; $i -lt 60 -and -not $url; $i++) {
    Start-Sleep -Milliseconds 500
    if (Test-Path lt.out) {
        $m = Select-String -Path lt.out -Pattern 'https://[a-z0-9-]+\.loca\.lt' -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($m) { $url = $m.Matches[0].Value }
    }
}
if (-not $url) {
    Write-Host "Tunnel failed to start:"; Get-Content lt.err -ErrorAction SilentlyContinue | Select-Object -Last 5
    exit 1
}
$url | Set-Content tunnel_url.txt
Write-Host ""
Write-Host "Tunnel URL: $url"
Write-Host "Enter this in SaveHub -> Settings -> Server URL (loca.lt resolves on your DNS filter)."
Write-Host "PC must stay on. New URL each time you run this script."
Write-Host ""
try {
    $health = Invoke-WebRequest -Uri "$url/api/v1/health" -UseBasicParsing -TimeoutSec 15
    Write-Host "Public health check: $($health.Content)"
} catch {
    Write-Host "Public health check failed: $($_.Exception.Message)"
}
