<#
.SYNOPSIS
  Builds tools/export_check for arm64 Android with the NDK, pushes it and an OBJ model
  (with its .mtl and textures) to /data/local/tmp/export_check on the phone, converts the
  model to .glb and .ply there, and pulls the results back.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\export_check\run.ps1 -Serial RFCR80613VR -Model scans\x\model\20261206_162110.obj -Out scans\x\export
  Needs a release or debug build first (it links the libpng/libjpeg-turbo .a files that
  ndk-build left in scanner\app\build\intermediates\cxx).
#>
param(
  [Parameter(Mandatory=$true)][string]$Serial,
  [Parameter(Mandatory=$true)][string]$Model,
  [Parameter(Mandatory=$true)][string]$Out,
  [string]$Ndk = "$env:LOCALAPPDATA\Android\Sdk\ndk\28.2.13676358"
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$adb = "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe"
$clang = "$Ndk\toolchains\llvm\prebuilt\windows-x86_64\bin\aarch64-linux-android26-clang++.cmd"
$libs = Get-ChildItem "$root\scanner\app\build\intermediates\cxx" -Recurse -Include libpng.a, libjpeg-turbo.a |
        Where-Object { $_.FullName -match 'arm64-v8a' } | Sort-Object LastWriteTime -Descending
$png = ($libs | Where-Object Name -eq 'libpng.a' | Select-Object -First 1).FullName
$jpeg = ($libs | Where-Object Name -eq 'libjpeg-turbo.a' | Select-Object -First 1).FullName
if (-not $png -or -not $jpeg) { throw "libpng.a / libjpeg-turbo.a not found: build the app first" }
New-Item -ItemType Directory -Force $Out | Out-Null
$exe = Join-Path $Out 'export_check'
$src = @('tools\export_check\main.cc', 'common\exporter\meshformats.cc', 'common\data\file3d.cc',
         'common\data\image.cc', 'common\data\mesh.cc') | ForEach-Object { "$root\$_" }
& $clang -O2 -std=c++17 -DANDROID -fPIE -pie "-I$root\common" "-I$root\third_party\glm" `
  "-I$root\third_party\libpng" "-I$root\third_party\libjpeg-turbo\src" @src $png $jpeg `
  -lz -llog -lGLESv2 -static-libstdc++ "-Wl,-z,max-page-size=16384" -o $exe
if ($LASTEXITCODE -ne 0) { throw "compile failed" }

$dir = '/data/local/tmp/export_check'
$modelDir = Split-Path (Resolve-Path $Model).Path
$name = [IO.Path]::GetFileNameWithoutExtension($Model)
& $adb -s $Serial shell "rm -rf $dir; mkdir -p $dir"
& $adb -s $Serial push $exe "$dir/export_check" | Out-Null
Get-ChildItem $modelDir -File | Where-Object { $_.Extension -in '.obj', '.mtl', '.png', '.jpg' } |
  ForEach-Object { & $adb -s $Serial push $_.FullName "$dir/$($_.Name)" | Out-Null }
& $adb -s $Serial shell "chmod 755 $dir/export_check && cd $dir && time ./export_check $dir/$name.obj $dir/$name.glb $dir/$name.ply"
& $adb -s $Serial pull "$dir/$name.glb" (Join-Path $Out "$name.glb") | Out-Null
& $adb -s $Serial pull "$dir/$name.ply" (Join-Path $Out "$name.ply") | Out-Null
& $adb -s $Serial shell "rm -rf $dir"
Get-ChildItem $Out
