# SentinelDrive demo with the Wokwi simulation (no hardware). Windows PowerShell, from the repo root:
#   ./run_wokwi_demo.ps1                      # uses the public EMQX broker, device sd-wokwi
#   ./run_wokwi_demo.ps1 -Wokwi <project URL> # also opens the saved Wokwi project
# Starts: fusion (risk score), edge AI (YOLO for ai/infer), the dashboard on http://localhost:8080.
# Then press the green Play button in Wokwi. Close the three windows to stop.
param([string]$Wokwi = "", [string]$Broker = "broker.emqx.io", [string]$Device = "sd-wokwi")
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $root
Start-Process python -ArgumentList "edge/fusion.py --broker $Broker --device $Device" -WorkingDirectory $root
Start-Process python -ArgumentList "edge/ai_edge.py --broker $Broker --device $Device" -WorkingDirectory $root
Start-Process python -ArgumentList "-m http.server 8080 -d dashboard" -WorkingDirectory $root
Start-Sleep 2
Start-Process "http://localhost:8080/?broker=wss://$($Broker):8084/mqtt&device=$Device"
if ($Wokwi) { Start-Process $Wokwi }
Write-Host "Dashboard: http://localhost:8080/?broker=wss://$($Broker):8084/mqtt&device=$Device"
Write-Host "Keep the Wokwi tab VISIBLE (Chrome throttles hidden tabs and the simulation clock stops)."
