<#
.SYNOPSIS
  Build the scanner APKs on Windows (debug and/or release), then run the 16 KB check.

.DESCRIPTION
  ndk-build (GNU make) cannot handle a space in the repo path ("...\3d scanner\...").
  When the path has a space this script maps the repo to a free drive letter with
  subst for the duration of the build and removes it afterwards.

  Uses JDK 17 from %LOCALAPPDATA%\Android\jdk (or $env:JAVA_HOME if -JdkRoot is
  not found) and the SDK from ANDROID_HOME / %LOCALAPPDATA%\Android\Sdk.

  Release signing: see docs\TESTING.md ("Release build and signing"). Without the
  SCANNER_KEYSTORE_* variables / properties the release APK is signed with the
  local debug key, which is fine for testing but not for publishing.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\build.ps1                       # assembleDebug
  powershell -ExecutionPolicy Bypass -File tools\build.ps1 -Tasks assembleDebug,assembleRelease
  powershell -ExecutionPolicy Bypass -File tools\build.ps1 -Tasks clean,assembleRelease -Log build.txt
#>
[CmdletBinding()]
param(
  [string[]]$Tasks = @('assembleDebug'),
  [string]$SdkRoot = $(if ($env:ANDROID_HOME) { $env:ANDROID_HOME } elseif ($env:ANDROID_SDK_ROOT) { $env:ANDROID_SDK_ROOT } else { "$env:LOCALAPPDATA\Android\Sdk" }),
  [string]$JdkRoot = "$env:LOCALAPPDATA\Android\jdk",
  [string]$Log = '',
  [string[]]$GradleArgs = @(),
  [switch]$SkipCheck
)

$ErrorActionPreference = 'Stop'
$RepoRoot = (Resolve-Path "$PSScriptRoot\..").Path
if (-not $Log) { $Log = Join-Path $env:TEMP ("3dscanner-build-" + (Get-Date -Format 'yyyyMMdd-HHmmss') + ".txt") }

$jdk = Get-ChildItem $JdkRoot -Directory -Filter 'jdk-17*' -ErrorAction SilentlyContinue | Sort-Object Name -Descending | Select-Object -First 1
if ($jdk) { $env:JAVA_HOME = $jdk.FullName }
elseif (-not $env:JAVA_HOME) { throw "JDK 17 not found under $JdkRoot and JAVA_HOME is not set." }
$env:ANDROID_HOME = $SdkRoot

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
$scannerDir = $buildRoot.TrimEnd('\') + '\scanner'
try {
  $taskLine = ($Tasks + $GradleArgs) -join ' '
  Write-Host "==> gradlew $taskLine (log: $Log)"
  cmd /c "cd /d `"$scannerDir`" && .\gradlew.bat $taskLine --console=plain > `"$Log`" 2>&1"
  $buildExit = $LASTEXITCODE
} finally {
  if ($substDrive) { subst $substDrive /D }
}
Get-Content $Log -Tail 20
if ($buildExit -ne 0) { throw "Gradle build failed (exit $buildExit). See $Log" }

if (-not $SkipCheck) {
  $apks = Get-ChildItem (Join-Path $RepoRoot 'scanner\app\build\outputs\apk') -Recurse -Filter *.apk -ErrorAction SilentlyContinue
  foreach ($apk in $apks) {
    Write-Host "==> 16 KB check: $($apk.FullName)"
    python (Join-Path $RepoRoot 'tools\check_16kb.py') $apk.FullName
    if ($LASTEXITCODE -ne 0) { throw "16 KB check failed for $($apk.FullName)" }
  }
}
