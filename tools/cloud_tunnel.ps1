# Starts SaveHub backend (if not running) and an HTTPS tunnel with no account via localhost.run.
# Usage: powershell -ExecutionPolicy Bypass -File tools\cloud_tunnel.ps1
$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

# 1. Backend
try {
    $r = Invoke-WebRequest -Uri 'http://127.0.0.1:8787/api/v1/health' -UseBasicParsing -TimeoutSec 3
    Write-Host "Backend already running: $($r.Content)"
} catch {
    Write-Host "Starting backend..."
    Start-Process python -ArgumentList '-u','backend\server.py','--host','0.0.0.0','--port','8787','--data','backend\data' `
        -RedirectStandardOutput backend\server.out -RedirectStandardError backend\server.err -WindowStyle Hidden
    Start-Sleep -Seconds 2
}

# 2. Tunnel (SSH client built into Windows; forwards to IPv4 loopback)
Get-Process ssh -ErrorAction SilentlyContinue | Where-Object { $_.StartTime -gt (Get-Date).AddHours(-2) } | Out-Null
$out = Join-Path $root 'tunnel.out'
$err = Join-Path $root 'tunnel.err'
Remove-Item $out,$err -ErrorAction SilentlyContinue
Start-Process ssh -ArgumentList '-o','StrictHostKeyChecking=no','-o','UserKnownHostsFile=NUL','-R','80:127.0.0.1:8787','nokey@localhost.run' `
    -RedirectStandardOutput $out -RedirectStandardError $err -WindowStyle Hidden

$url = $null
for ($i = 0; $i -lt 20 -and -not $url; $i++) {
    Start-Sleep -Milliseconds 500
    $m = Select-String -Path $out -Pattern 'https://[a-z0-9]+\.app\.lhr\.life' -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($m) { $url = $m.Matches[0].Value }
}
if (-not $url) {
    Write-Host "Tunnel failed to start:"; Get-Content $err -ErrorAction SilentlyContinue | Select-Object -Last 5
    exit 1
}
Write-Host ""
Write-Host "Tunnel URL: $url"
Write-Host "Enter this URL in SaveHub -> Settings -> Server URL."
Write-Host "Keep this window/PC on; closing the ssh process ends the tunnel (new URL next time)."
Write-Host ""
foreach ($ip in @('1.1.1.1','8.8.8.8')) {
    try {
        $h = $url -replace 'https://',''
        $dns = Resolve-DnsName $h -Server $ip -ErrorAction Stop | Select-Object -First 1
        Write-Host "DNS via ${ip}: $($dns.IPAddress)"
    } catch { Write-Host "DNS via ${ip}: failed" }
}
try {
    $health = Invoke-WebRequest -Uri "$url/api/v1/health" -UseBasicParsing -TimeoutSec 10
    Write-Host "Public health check: $($health.Content)"
} catch {
    Write-Host "Local DNS cannot resolve the tunnel host: $($_.Exception.Message)"
    Write-Host "Fix: set this PC's and the Switch's DNS to 1.1.1.1 (or 8.8.8.8)."
}
