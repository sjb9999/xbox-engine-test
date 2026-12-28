# Makes the app package the Xbox installs (signed with a throwaway certificate; Dev Mode only).
param([string]$Exe, [string]$Version, [string]$Out)
$ErrorActionPreference = "Stop"
New-Item -ItemType Directory -Force layout, $Out | Out-Null
Copy-Item $Exe layout\game.exe -Force
python xbox/pack_game.py xbox/test layout/game.pck; if ($LASTEXITCODE) { throw "pack failed" }
python xbox/make_assets.py layout/Assets; if ($LASTEXITCODE) { throw "assets failed" }
$manifest = (Get-Content xbox/AppxManifest.xml -Raw).Replace('@VERSION@', $Version)
[IO.File]::WriteAllText("$PWD\layout\AppxManifest.xml", $manifest)
$bin = (Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\*\x64\makeappx.exe" | Sort-Object FullName | Select-Object -Last 1).DirectoryName
$cert = New-SelfSignedCertificate -Type Custom -Subject "CN=Littlehollow Games" -KeyUsage DigitalSignature -FriendlyName "Xbox engine test" -CertStoreLocation "Cert:\CurrentUser\My" -TextExtension @("2.5.29.37={text}1.3.6.1.5.5.7.3.3", "2.5.29.19={text}")
& "$bin\makeappx.exe" pack /d layout /p "$Out\SecondEngineTest.msix" /o; if ($LASTEXITCODE) { throw "makeappx failed" }
if ((Get-Item $Exe).Length -gt 1000) {
  & "$bin\signtool.exe" sign /fd SHA256 /sha1 $cert.Thumbprint "$Out\SecondEngineTest.msix"; if ($LASTEXITCODE) { throw "signtool failed" }
}
Export-Certificate -Cert $cert -FilePath "$Out\SecondEngineTest.cer" | Out-Null
$vclibs = Get-ChildItem "${env:ProgramFiles(x86)}\Microsoft SDKs\Windows Kits\10\ExtensionSDKs\Microsoft.VCLibs\14.0\Appx\Retail\x64\*.appx" -ErrorAction SilentlyContinue
if ($vclibs) { Copy-Item $vclibs.FullName $Out } else { Write-Warning "No VCLibs package on this machine" }
Get-ChildItem $Out | Select-Object Name, Length
