# SentinelDrive demo with the Wokwi simulation (no hardware). PowerShell, from the repo root:
#   ./run_wokwi_demo.ps1                      # public EMQX broker, device sd-wokwi
#   ./run_wokwi_demo.ps1 -Wokwi <project URL> # also opens the saved Wokwi project
# Runs in the background, in this one window:
#   [fusion] risk score from the board's readings     [ai] YOLO11n for the board (answers ai/infer)
#   [web]    the dashboard on http://localhost:8080
# Their output is streamed here, one colour each. Ctrl+C stops all three.
param([string]$Wokwi = "", [string]$Broker = "broker.emqx.io", [string]$Device = "sd-wokwi", [switch]$NoBrowser)
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $root
$logs = Join-Path $env:TEMP "sentineldrive"; New-Item -ItemType Directory -Force $logs | Out-Null

$busy = Get-NetTCPConnection -LocalPort 8080 -State Listen -ErrorAction SilentlyContinue
if ($busy) { Write-Host "Port 8080 is already used (PID $($busy[0].OwningProcess)). Close that program, or the old demo window, and retry." -ForegroundColor Red; exit 1 }

$env:PYTHONUTF8 = "1"; $env:PYTHONIOENCODING = "utf-8"   # logs in UTF-8 (a "→" must not crash a handler)
$parts = @(
  @{ Name = "fusion"; Color = "Yellow";   Args = "-u edge/fusion.py --broker $Broker --device $Device" },
  @{ Name = "ai";     Color = "Cyan";     Args = "-u edge/ai_edge.py --broker $Broker --device $Device" },
  @{ Name = "web";    Color = "DarkGray"; Args = "-u -m http.server 8080 -d dashboard" }
)
foreach ($p in $parts) {
  $p.Out = Join-Path $logs "$($p.Name).out.log"; $p.Err = Join-Path $logs "$($p.Name).err.log"
  $p.Proc = Start-Process python -ArgumentList $p.Args -WorkingDirectory $root -NoNewWindow -PassThru `
            -RedirectStandardOutput $p.Out -RedirectStandardError $p.Err
  $p.Seen = @{ $p.Out = 0; $p.Err = 0 }
  Write-Host "[$($p.Name)] started (PID $($p.Proc.Id))" -ForegroundColor $p.Color
}
Start-Sleep 2
$url = "http://localhost:8080/?broker=wss://$($Broker):8084/mqtt&device=$Device"
if (-not $NoBrowser) { Start-Process $url; if ($Wokwi) { Start-Process $Wokwi } }
Write-Host "Dashboard: $url" -ForegroundColor Green
Write-Host "Keep Wokwi and the dashboard in two separate windows, side by side. Ctrl+C here stops everything." -ForegroundColor Green

try {
  while ($true) {
    foreach ($p in $parts) {
      foreach ($f in @($p.Out, $p.Err)) {
        if (-not (Test-Path $f)) { continue }
        $lines = @(Get-Content $f -Encoding UTF8 -ErrorAction SilentlyContinue)
        for ($i = $p.Seen[$f]; $i -lt $lines.Count; $i++) {
          $l = $lines[$i]
          if ($p.Name -eq "web" -and $l -match '"GET ') { continue }   # page loads are noise
          $tag = if ($l -match "^\[") { "" } else { "[$($p.Name)] " }   # fusion / ai print their own [tag]
          Write-Host "$tag$l" -ForegroundColor $p.Color
        }
        $p.Seen[$f] = $lines.Count
      }
      if ($p.Proc.HasExited -and -not $p.Dead) { $p.Dead = $true; Write-Host "[$($p.Name)] STOPPED (exit $($p.Proc.ExitCode))" -ForegroundColor Red }
    }
    Start-Sleep -Milliseconds 400
  }
} finally {
  foreach ($p in $parts) { if (-not $p.Proc.HasExited) { Stop-Process -Id $p.Proc.Id -Force -ErrorAction SilentlyContinue } }
  Write-Host "Stopped fusion, ai and web." -ForegroundColor Green
}
