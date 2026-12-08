<#
.SYNOPSIS
  Boot the ARCore AVD, build the scanner debug APK, install it, launch it,
  and collect a screenshot + logcat.

.DESCRIPTION
  Run tools\emulator\setup.ps1 once first.
  Outputs go to docs\emulator\run-<timestamp>\ (screenshot.png, logcat.txt,
  crash-summary.txt). Exit code 0 = app launched and its process is alive
  with no FATAL EXCEPTION / native crash from the app in logcat.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\emulator\run.ps1
  powershell -ExecutionPolicy Bypass -File tools\emulator\run.ps1 -SkipBuild -WaitSeconds 60
  powershell -ExecutionPolicy Bypass -File tools\emulator\run.ps1 -BuildOnly   # no emulator
#>
[CmdletBinding()]
param(
  [string]$SdkRoot = $(if ($env:ANDROID_HOME) { $env:ANDROID_HOME } elseif ($env:ANDROID_SDK_ROOT) { $env:ANDROID_SDK_ROOT } else { "$env:LOCALAPPDATA\Android\Sdk" }),
  [string]$AvdName = 'arcore_pixel6_api33',
  [string]$JdkRoot = "$env:LOCALAPPDATA\Android\jdk",
  [string]$ArCoreVersion = '1.57.0',
  [string]$CacheDir = "$env:LOCALAPPDATA\Android\3dscanner-cache",
  [string]$OutDir = '',
  [int]$BootTimeoutSeconds = 600,
  [int]$WaitSeconds = 30,
  [switch]$SkipBuild,
  [switch]$BuildOnly,
  [switch]$NoWindow,
  [switch]$ColdBoot
)

$ErrorActionPreference = 'Stop'
$RepoRoot = (Resolve-Path "$PSScriptRoot\..\..").Path
$Package = 'io.github.zoryc.parallax'
# the Java package (namespace) is still com.lvonasek.arcore3dscanner, so the class name is spelled out
$Activity = "$Package/com.lvonasek.arcore3dscanner.ui.Initializator"
$Apk = Join-Path $RepoRoot 'scanner\app\build\outputs\apk\debug\app-debug.apk'
$adb = Join-Path $SdkRoot 'platform-tools\adb.exe'
$emulator = Join-Path $SdkRoot 'emulator\emulator.exe'
if (-not $OutDir) { $OutDir = Join-Path $RepoRoot ("docs\emulator\run-" + (Get-Date -Format 'yyyyMMdd-HHmmss')) }
New-Item -ItemType Directory -Force $OutDir | Out-Null

function Write-Step($msg) { Write-Host "==> $msg" -ForegroundColor Cyan }

$jdk = Get-ChildItem $JdkRoot -Directory -Filter 'jdk-17*' -ErrorAction SilentlyContinue | Sort-Object Name -Descending | Select-Object -First 1
if (-not $jdk) { throw "JDK 17 not found under $JdkRoot. Run tools\emulator\setup.ps1 first." }
$env:JAVA_HOME = $jdk.FullName
$env:ANDROID_HOME = $SdkRoot

# adb writes its "daemon started" chatter to stderr; keep it from becoming a terminating error.
function Invoke-Adb { $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'; try { & $adb -s $script:Serial @args 2>&1 | ForEach-Object { "$_" } } finally { $ErrorActionPreference = $old } }

# --- Build (in parallel with the boot it is the slow part) ---------------------
if (-not $SkipBuild) {
  Write-Step "Building debug APK (scanner\gradlew.bat assembleDebug)"
  # ndk-build (GNU make) cannot handle spaces in paths ("...\3d scanner\..."):
  # it reports "APP_BUILD_SCRIPT points to an unknown file". Build through a
  # temporary subst drive letter instead; it is removed again afterwards.
  $buildRoot = $RepoRoot
  $substDrive = $null
  if ($RepoRoot -match ' ') {
    $used = (Get-PSDrive -PSProvider FileSystem).Name
    $letter = [char[]](80..90) | Where-Object { $used -notcontains [string]$_ } | Select-Object -First 1
    if (-not $letter) { throw "Repo path contains a space and no free drive letter P..Z for subst" }
    $substDrive = "${letter}:"
    subst $substDrive $RepoRoot
    if ($LASTEXITCODE -ne 0) { throw "subst $substDrive failed" }
    $buildRoot = "$substDrive\"
    Write-Host "Repo path has a space; building via $substDrive -> $RepoRoot"
  }
  # Plain string: Join-Path fails on a subst drive created after this session started.
  $scannerDir = $buildRoot.TrimEnd('\') + '\scanner'
  try {
    # cmd /c does not inherit PowerShell's Push-Location, so cd inside cmd.
    # .\ is needed where NoDefaultCurrentDirectoryInExePath is set.
    cmd /c "cd /d `"$scannerDir`" && .\gradlew.bat assembleDebug --console=plain > `"$OutDir\gradle-build.txt`" 2>&1"
    $buildExit = $LASTEXITCODE
  } finally {
    if ($substDrive) { subst $substDrive /D }
  }
  Get-Content "$OutDir\gradle-build.txt" -Tail 15
  if ($buildExit -ne 0) { throw "Gradle build failed (exit $buildExit). See $OutDir\gradle-build.txt" }
}
if (-not (Test-Path $Apk)) { throw "APK not found: $Apk" }
if ($BuildOnly) { Write-Host "Built: $Apk"; exit 0 }

# --- Emulator ----------------------------------------------------------------
Write-Step "Emulator $AvdName"
$ErrorActionPreference = 'Continue'
& $adb start-server 2>&1 | Out-Null
$ErrorActionPreference = 'Stop'
function Get-AvdSerial {
  $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
  try {
    foreach ($line in (& $adb devices 2>$null)) {
      if ($line -match '^(emulator-\d+)\s+device') {
        $s = $Matches[1]
        $name = (& $adb -s $s emu avd name 2>$null | Select-Object -First 1)
        if ("$name".Trim() -eq $AvdName) { return $s }
      }
    }
  } finally { $ErrorActionPreference = $old }
  return $null
}
$script:Serial = Get-AvdSerial
if (-not $script:Serial) {
  $emuArgs = @('-avd', $AvdName, '-no-boot-anim', '-gpu', 'host', '-camera-back', 'virtualscene')
  if ($NoWindow) { $emuArgs += '-no-window' }
  if ($ColdBoot) { $emuArgs += '-no-snapshot-load' }
  Write-Host "Starting: emulator $($emuArgs -join ' ')"
  Start-Process -FilePath $emulator -ArgumentList $emuArgs -RedirectStandardOutput "$OutDir\emulator-stdout.txt" -RedirectStandardError "$OutDir\emulator-stderr.txt" -WindowStyle Minimized
  $deadline = (Get-Date).AddSeconds($BootTimeoutSeconds)
  while (-not $script:Serial -and (Get-Date) -lt $deadline) { Start-Sleep 5; $script:Serial = Get-AvdSerial }
  if (-not $script:Serial) { throw "Emulator did not appear in adb within $BootTimeoutSeconds s. See $OutDir\emulator-*.txt" }
}
Write-Host "Device: $script:Serial"
$deadline = (Get-Date).AddSeconds($BootTimeoutSeconds)
while ((Get-Date) -lt $deadline) {
  if ("$(Invoke-Adb shell getprop sys.boot_completed)".Trim() -eq '1') { break }
  Start-Sleep 5
}
if ("$(Invoke-Adb shell getprop sys.boot_completed)".Trim() -ne '1') { throw "Emulator did not finish booting in $BootTimeoutSeconds s" }
Invoke-Adb shell input keyevent 82 | Out-Null   # dismiss keyguard
Write-Host ("Android " + "$(Invoke-Adb shell getprop ro.build.version.release)".Trim() + ", ABIs " + "$(Invoke-Adb shell getprop ro.product.cpu.abilist)".Trim())

# --- ARCore ------------------------------------------------------------------
Write-Step "Google Play Services for AR"
$arVer = "$(Invoke-Adb shell dumpsys package com.google.ar.core | Select-String 'versionName=' | Select-Object -First 1)".Trim()
Write-Host "Installed: $(if ($arVer) { $arVer } else { 'none' })"
if ($arVer -notmatch [regex]::Escape($ArCoreVersion)) {
  $arcoreApk = Join-Path $CacheDir "Google_Play_Services_for_AR_${ArCoreVersion}_x86_for_emulator.apk"
  if (-not (Test-Path $arcoreApk)) { throw "ARCore APK missing: $arcoreApk. Run tools\emulator\setup.ps1." }
  Invoke-Adb install -r -d $arcoreApk
}

# --- Install + launch ----------------------------------------------------------
Write-Step "Installing $Apk"
$inst = Invoke-Adb install -r -g $Apk
$inst
if (-not ($inst -match 'Success')) { throw "adb install failed" }
# Storage permissions the app asks for at runtime (granted up front so the UI is not stuck on dialogs).
foreach ($p in 'android.permission.CAMERA','android.permission.ACCESS_FINE_LOCATION','android.permission.ACCESS_COARSE_LOCATION') {
  Invoke-Adb shell pm grant $Package $p | Out-Null
}
Invoke-Adb shell appops set $Package MANAGE_EXTERNAL_STORAGE allow | Out-Null

Write-Step "Launching $Activity"
Invoke-Adb logcat -c | Out-Null
Invoke-Adb shell am force-stop $Package | Out-Null
Invoke-Adb shell am start -W -n $Activity
Write-Host "Waiting $WaitSeconds s for the app to settle..."
Start-Sleep $WaitSeconds

# --- Evidence ----------------------------------------------------------------
Write-Step "Collecting evidence into $OutDir"
$png = Join-Path $OutDir 'screenshot.png'
cmd /c "`"$adb`" -s $script:Serial exec-out screencap -p > `"$png`""
Invoke-Adb logcat -d -v threadtime | Set-Content -Encoding UTF8 (Join-Path $OutDir 'logcat.txt')
$appPid = "$(Invoke-Adb shell pidof $Package)".Trim()
$top = "$(Invoke-Adb shell dumpsys activity activities | Select-String 'topResumedActivity|mResumedActivity' | Select-Object -First 1)".Trim()
$log = Get-Content (Join-Path $OutDir 'logcat.txt')
$crashes = $log | Select-String -Pattern 'FATAL EXCEPTION|Fatal signal|AndroidRuntime: Process: com.lvonasek|tombstone' -SimpleMatch:$false
$arLines = $log | Select-String -Pattern 'ARCore|third_party/arcore|com.google.ar.core|ArCoreApk|UnavailableException|libarcore' | Select-Object -First 60
$summary = @(
  "device=$script:Serial avd=$AvdName"
  "apk=$Apk"
  "pid=$(if ($appPid) { $appPid } else { 'NOT RUNNING' })"
  "top=$top"
  "crash_lines=$($crashes.Count)"
  ''
  '--- crash lines ---'
  ($crashes | ForEach-Object { $_.Line })
  ''
  '--- ARCore-related log lines (first 60) ---'
  ($arLines | ForEach-Object { $_.Line })
)
$summary | Set-Content -Encoding UTF8 (Join-Path $OutDir 'crash-summary.txt')
$summary | Select-Object -First 8 | ForEach-Object { Write-Host $_ }
Write-Host "Screenshot: $png"

if (-not $appPid -or $crashes.Count -gt 0) { Write-Warning "App not running or crashed. See $OutDir"; exit 1 }
Write-Host "OK: app is running." -ForegroundColor Green
exit 0
