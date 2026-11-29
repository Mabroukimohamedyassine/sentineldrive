# SentinelDrive one-click demo (Windows PowerShell). Ctrl+C in each window to stop.
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $root
docker compose -f broker/docker-compose.yml up -d
Start-Process python -ArgumentList "simulator/device_sim.py --scenario tour" -WorkingDirectory $root
Start-Process python -ArgumentList "edge/fusion.py" -WorkingDirectory $root
Start-Process python -ArgumentList "vision/road_cv.py --source vision/media/road.mp4" -WorkingDirectory $root
Start-Process python -ArgumentList "-m http.server 8080 -d dashboard" -WorkingDirectory $root
Start-Sleep 2
Start-Process "http://localhost:8080"
Write-Host "Optional: python vision/driver_cv.py --source 0 --show   |   python edge/alexa_bridge.py"
