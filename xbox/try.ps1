# Starts the packed app on this (throwaway) build machine, several times, and prints its log. No GPU here: the software adapter draws.
param([string]$Package, [string[]]$Words = @("keep=write1", "keep=read1", "keep", "", "", "nokeep", "", ""), [int]$Seconds = 75)
$ErrorActionPreference = "Stop"
Import-Certificate -FilePath "$Package\XboxEngineTest.cer" -CertStoreLocation Cert:\LocalMachine\TrustedPeople | Out-Null
$libs = Get-ChildItem $Package -Filter "*VCLibs*" | Select-Object -First 1
powershell -NoProfile -Command "Add-AppxPackage -Path '$Package\XboxEngineTest.msix' -DependencyPath '$($libs.FullName)'; Get-AppxPackage *XboxEngineTest* | Format-List Name, Version, PackageFamilyName, Architecture, Status"
$family = powershell -NoProfile -Command "(Get-AppxPackage *XboxEngineTest*).PackageFamilyName"
if (-not $family) { throw "It isn't installed" }
$state = "$env:LOCALAPPDATA\Packages\$family\LocalState"
New-Item -ItemType Directory -Force $state | Out-Null
foreach ($word in $Words) {
  "`n===== options.txt: '$word'"
  Set-Content -Path "$state\options.txt" -Value $word -Encoding ascii
  $started = Get-Date
  Start-Process explorer.exe "shell:AppsFolder\$family!App"
  Start-Sleep -Seconds $Seconds
  $app = Get-Process -Name game -ErrorAction SilentlyContinue
  "Running: $([bool]$app), processor seconds: $($app.CPU)"
  # The software adapter takes its time, so of the slow pictures only those not waiting for it are of interest.
  Get-Content "$state\uwp_boot.log" -ErrorAction SilentlyContinue | Where-Object { $_ -match "Pipeline store|Rendering thread|sound|XAudio2|REFUSED|failed|ERROR|frames drawn|Main::" -and $_ -notmatch "took \d+ ms:( pipelines \d \(\d+\))?( tasks \d \(\d+\))?( memory \d+ \(\d+\))? GPU" } | Select-Object -First 60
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
