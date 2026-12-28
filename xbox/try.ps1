# Starts the packed app on this (throwaway) build machine, several times, and prints its log. No GPU here: the software adapter draws.
param([string]$Package, [string[]]$Words = @("keep", "", "split", "stall=signal", "stall=stop", "", "check=layers", "check=sets", "check=lamps", "check=programs", "check=leave", "check=time", "check=effects"), [int]$Seconds = 75)
$ErrorActionPreference = "Stop"
Import-Certificate -FilePath "$Package\XboxEngineTest.cer" -CertStoreLocation Cert:\LocalMachine\TrustedPeople | Out-Null
$libs = Get-ChildItem $Package -Filter "*VCLibs*" | Select-Object -First 1
powershell -NoProfile -Command "Add-AppxPackage -Path '$Package\XboxEngineTest.msix' -DependencyPath '$($libs.FullName)'; Get-AppxPackage *XboxEngineTest* | Format-List Name, Version, PackageFamilyName, Architecture, Status"
$family = powershell -NoProfile -Command "(Get-AppxPackage *XboxEngineTest*).PackageFamilyName"
if (-not $family) { throw "It isn't installed" }
$state = "$env:LOCALAPPDATA\Packages\$family\LocalState"
New-Item -ItemType Directory -Force $state | Out-Null
Set-Content -Path "$state\gpu_breadcrumbs.txt" -Value "on" -Encoding ascii
foreach ($word in $Words) {
  "`n===== options.txt: '$word'"
  Set-Content -Path "$state\options.txt" -Value $word -Encoding ascii
  # After a start that ended early the next one uses Mobile, which has no clusters: that check asks for Forward+.
  if ($word -in "check=lamps", "check=programs", "check=leave", "check=time", "check=effects") { Set-Content -Path "$state\renderer.txt" -Value "forward_plus" -Encoding ascii } else { Remove-Item "$state\renderer.txt" -ErrorAction SilentlyContinue }
  $started = Get-Date
  Start-Process explorer.exe "shell:AppsFolder\$family!App"
  Start-Sleep -Seconds $(if ($word -in "check=programs", "check=leave", "check=time", "check=effects") { 4 * $Seconds } elseif ($word -eq "check=lamps") { 2 * $Seconds } else { $Seconds })
  $app = Get-Process -Name game -ErrorAction SilentlyContinue
  if ($word -eq "stall=stop") {
    "--- The run before the last one ($($started.ToString("HH:mm:ss")); running now since $($app.StartTime)):"
    Get-Content "$state\uwp_boot.prev.log" -ErrorAction SilentlyContinue | Where-Object { $_ -match "GPU|option|frames drawn|  submission" } | Select-Object -Last 90
    "--- uwp_diag.log:"; Get-Content "$state\uwp_diag.log" -ErrorAction SilentlyContinue -Tail 5
    "--- This one:"
  }
  "Running: $([bool]$app), processor seconds: $($app.CPU)"
  # The software adapter takes its time, so of the slow pictures only those not waiting for it are of interest.
  Get-Content "$state\uwp_boot.log" -ErrorAction SilentlyContinue | Where-Object { $_ -match "CHECK|renderer|Pipeline store|GPU|option|  submission|Rendering thread|sound|XAudio2|REFUSED|failed|ERROR|frames drawn|Main::" -and $_ -notmatch "took \d+ ms:( pipelines \d \(\d+\))?( tasks \d \(\d+\))?( memory \d+ \(\d+\))? GPU" } | Select-Object -First 110
  if ($word -like "check=*") { "--- Its last CHECK lines:"; Get-Content "$state\uwp_boot.log" -ErrorAction SilentlyContinue | Where-Object { $_ -match "CHECK" } | Select-Object -Last 60 }
  if (-not $app) {
    "--- It ended by itself. The end of its log:"
    Get-Content "$state\uwp_boot.log" -ErrorAction SilentlyContinue -Tail 12
    "--- crash_trace.log:"
    Get-Content "$state\crash_trace.log" -ErrorAction SilentlyContinue | Where-Object { $_ -notmatch "rsp\+" } | Select-Object -Last 60
    "--- Events:"
    Get-WinEvent -FilterHashtable @{ LogName = "Application"; StartTime = $started } -ErrorAction SilentlyContinue | Where-Object { $_.Message -match "game.exe" } | Select-Object -First 4 | ForEach-Object { "$($_.TimeCreated) $($_.Id) $($_.Message)" }
  }
  if ($app) { $app | Stop-Process -Force; Start-Sleep -Seconds 3 }
  "Kept: $((Get-ChildItem "$state\pipelines" -Filter *.pso -ErrorAction SilentlyContinue | Measure-Object Length -Sum | ForEach-Object { "$($_.Count) files, $($_.Sum) bytes" })); others: $((Get-ChildItem "$state\pipelines" -Exclude *.pso -ErrorAction SilentlyContinue).Name -join ', ')"
}
