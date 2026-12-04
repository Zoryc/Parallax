<#
.SYNOPSIS
  One-time setup for testing 3DLiveScanner on an Android emulator (Windows).

.DESCRIPTION
  Idempotent. Installs only what is missing:
    * SDK packages via sdkmanager: platform-tools, emulator, platforms;android-35,
      build-tools;35.0.0, ndk;28.2.13676358 (compileSdk / ndkVersion of scanner/app/build.gradle) and the
      Google Play x86_64 system image (API 33 by default).
    * Temurin JDK 17 (Gradle 8.0 / AGP 8.1.1 cannot run on JDK 21+).
    * The official ARCore emulator APK (Google Play Services for AR, x86).
  Then creates an ARCore-capable AVD (Pixel 6, back camera = VirtualScene)
  and writes scanner/local.properties with your SDK path.

  It never accepts licences silently: if sdkmanager asks for a licence the
  install stops; run "sdkmanager --licenses" yourself, read them, and re-run.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\emulator\setup.ps1
#>
[CmdletBinding()]
param(
  [string]$SdkRoot = $(if ($env:ANDROID_HOME) { $env:ANDROID_HOME } elseif ($env:ANDROID_SDK_ROOT) { $env:ANDROID_SDK_ROOT } else { "$env:LOCALAPPDATA\Android\Sdk" }),
  [string]$AvdName = 'arcore_pixel6_api33',
  [int]$ApiLevel = 33,
  [string]$Device = 'pixel_6',
  [string]$JdkRoot = "$env:LOCALAPPDATA\Android\jdk",
  [string]$ArCoreVersion = '1.57.0',
  [string]$CacheDir = "$env:LOCALAPPDATA\Android\3dscanner-cache",
  [switch]$ForceAvd
)

$ErrorActionPreference = 'Stop'
$RepoRoot = (Resolve-Path "$PSScriptRoot\..\..").Path
$NdkVersion = '28.2.13676358'  # keep in sync with ndkVersion in scanner/app/build.gradle
$BuildTools = '35.0.0'
$SystemImage = "system-images;android-$ApiLevel;google_apis_playstore;x86_64"

function Write-Step($msg) { Write-Host "==> $msg" -ForegroundColor Cyan }

# --- JDK 17 ----------------------------------------------------------------
function Get-Jdk17 {
  $found = Get-ChildItem $JdkRoot -Directory -Filter 'jdk-17*' -ErrorAction SilentlyContinue | Sort-Object Name -Descending | Select-Object -First 1
  if ($found) { return $found.FullName }
  return $null
}
Write-Step "JDK 17"
$jdk = Get-Jdk17
if (-not $jdk) {
  New-Item -ItemType Directory -Force $JdkRoot, $CacheDir | Out-Null
  $zip = Join-Path $CacheDir 'temurin17.zip'
  Write-Host "Downloading Temurin JDK 17 (~190 MB) from api.adoptium.net"
  Invoke-WebRequest -UseBasicParsing -Uri 'https://api.adoptium.net/v3/binary/latest/17/ga/windows/x64/jdk/hotspot/normal/eclipse' -OutFile $zip
  Expand-Archive -Path $zip -DestinationPath $JdkRoot -Force
  $jdk = Get-Jdk17
}
Write-Host "JDK 17: $jdk"
$env:JAVA_HOME = $jdk

# --- SDK packages ----------------------------------------------------------
Write-Step "Android SDK at $SdkRoot"
$sdkmanager = Join-Path $SdkRoot 'cmdline-tools\latest\bin\sdkmanager.bat'
$avdmanager = Join-Path $SdkRoot 'cmdline-tools\latest\bin\avdmanager.bat'
if (-not (Test-Path $sdkmanager)) {
  throw @"
Android command-line tools not found at $sdkmanager.
Download "Command line tools only" for Windows from https://developer.android.com/studio#command-tools,
unzip it so that $SdkRoot\cmdline-tools\latest\bin\sdkmanager.bat exists, then re-run this script.
"@
}

# A package id contains ';', which cmd.exe treats as an argument separator,
# so every id is passed quoted through cmd /c.
function Invoke-SdkManager([string[]]$Packages) {
  $quoted = ($Packages | ForEach-Object { '"' + $_ + '"' }) -join ' '
  $cmd = '"' + $sdkmanager + '" --sdk_root="' + $SdkRoot + '" ' + $quoted + ' < NUL'
  cmd /c $cmd
  if ($LASTEXITCODE -ne 0) {
    throw "sdkmanager failed (exit $LASTEXITCODE). If it asked for a licence, run: `"$sdkmanager`" --licenses  (read them first), then re-run."
  }
}

$wanted = @(
  @{ id = 'platform-tools';           path = 'platform-tools\adb.exe' },
  @{ id = 'emulator';                 path = 'emulator\emulator.exe' },
  @{ id = "platforms;android-33";     path = 'platforms\android-33\android.jar' },
  @{ id = "build-tools;$BuildTools";  path = "build-tools\$BuildTools\aapt2.exe" },
  @{ id = "ndk;$NdkVersion";          path = "ndk\$NdkVersion\ndk-build.cmd" },
  @{ id = $SystemImage;               path = "system-images\android-$ApiLevel\google_apis_playstore\x86_64\system.img" }
)
$missing = @($wanted | Where-Object { -not (Test-Path (Join-Path $SdkRoot $_.path)) } | ForEach-Object { $_.id })
if ($missing.Count -gt 0) {
  Write-Host "Installing: $($missing -join ', ')"
  Write-Host "(approx. sizes: system image ~1.4 GB, NDK ~0.5 GB download / ~2 GB on disk, platform ~65 MB, build-tools ~55 MB)"
  Invoke-SdkManager $missing
} else {
  Write-Host "All SDK packages present."
}

# --- Hardware acceleration ---------------------------------------------------
Write-Step "Emulator hardware acceleration"
$emulator = Join-Path $SdkRoot 'emulator\emulator.exe'
$accel = & $emulator -accel-check 2>&1 | Out-String
Write-Host $accel.Trim()
if ($accel -notmatch 'usable') {
  Write-Warning @"
Hardware acceleration is not usable. Enable it yourself, then re-run:
  * BIOS/UEFI: turn on Intel VT-x / AMD-V (SVM).
  * Windows: "Turn Windows features on or off" -> tick "Windows Hypervisor Platform", reboot.
"@
}

# --- ARCore emulator APK ---------------------------------------------------
Write-Step "ARCore (Google Play Services for AR) $ArCoreVersion emulator APK"
New-Item -ItemType Directory -Force $CacheDir | Out-Null
$arcoreApk = Join-Path $CacheDir "Google_Play_Services_for_AR_${ArCoreVersion}_x86_for_emulator.apk"
if (-not (Test-Path $arcoreApk)) {
  $url = "https://github.com/google-ar/arcore-android-sdk/releases/download/$ArCoreVersion/Google_Play_Services_for_AR_${ArCoreVersion}_x86_for_emulator.apk"
  Write-Host "Downloading $url (~99 MB)"
  Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile $arcoreApk
}
Write-Host "ARCore APK: $arcoreApk"

# --- AVD ---------------------------------------------------------------------
Write-Step "AVD $AvdName"
$avdHome = if ($env:ANDROID_AVD_HOME) { $env:ANDROID_AVD_HOME } else { "$env:USERPROFILE\.android\avd" }
$avdDir = Join-Path $avdHome "$AvdName.avd"
if ($ForceAvd -or -not (Test-Path $avdDir)) {
  $cmd = 'echo no| "' + $avdmanager + '" create avd --force -n ' + $AvdName + ' -k "' + $SystemImage + '" -d ' + $Device
  cmd /c $cmd
  if ($LASTEXITCODE -ne 0) { throw "avdmanager create avd failed (exit $LASTEXITCODE)" }
} else {
  Write-Host "AVD exists (use -ForceAvd to recreate)."
}

# ARCore emulator requirements (https://developers.google.com/ar/develop/java/emulator):
# back camera = VirtualScene, hardware GLES. The rest gives the scanner room to run.
$cfgPath = Join-Path $avdDir 'config.ini'
$settings = [ordered]@{
  'hw.camera.back'          = 'virtualscene'
  'hw.camera.front'         = 'emulated'
  'hw.gpu.enabled'          = 'yes'
  'hw.gpu.mode'             = 'host'
  'hw.ramSize'              = '4096'
  'vm.heapSize'             = '512'
  'hw.cpu.ncore'            = '4'
  'disk.dataPartition.size' = '8G'
  'hw.keyboard'             = 'yes'
  'hw.sensors.orientation'  = 'yes'
  'hw.accelerometer'        = 'yes'
  'hw.gyroscope'            = 'yes'
}
$lines = Get-Content $cfgPath | Where-Object { $_ -notmatch '^(' + (($settings.Keys | ForEach-Object { [regex]::Escape($_) }) -join '|') + ')\s*=' }
$lines += $settings.GetEnumerator() | ForEach-Object { "$($_.Key)=$($_.Value)" }
Set-Content -Path $cfgPath -Value $lines -Encoding ASCII
Write-Host "Configured $cfgPath"

# --- local.properties ------------------------------------------------------
Write-Step "scanner/local.properties"
$lp = Join-Path $RepoRoot 'scanner\local.properties'
$sdkEsc = ($SdkRoot -replace '\\', '\\') -replace ':', '\:'
Set-Content -Path $lp -Value "sdk.dir=$sdkEsc" -Encoding ASCII
Write-Host "sdk.dir=$sdkEsc"

Write-Step "Done. Next: powershell -ExecutionPolicy Bypass -File tools\emulator\run.ps1"
