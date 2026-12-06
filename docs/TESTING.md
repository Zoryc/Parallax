# Building and testing 3DLiveScanner (Windows)

Toolchain (since the step 1 "foundation" work): AGP 9.5.3, Gradle 9.9.3 (wrapper, checksum-pinned),
JDK 17, NDK r28c `28.2.13676358` (pinned), compileSdk/targetSdk 35, minSdk 26, ARCore SDK 1.57.0.
Every native library in the APK is 16 KB page-size compatible (`tools/check_16kb.py`).

## Building APKs

```powershell
powershell -ExecutionPolicy Bypass -File tools\build.ps1                                   # assembleDebug
powershell -ExecutionPolicy Bypass -File tools\build.ps1 -Tasks "assembleDebug assembleRelease"
powershell -ExecutionPolicy Bypass -File tools\build.ps1 -Tasks "lintDebug" -SkipCheck
```

`tools\build.ps1` uses JDK 17 from `%LOCALAPPDATA%\Android\jdk`, maps the repo to a free drive
letter with `subst` when its path has a space (ndk-build cannot handle `...\3d scanner\...`), runs
the Gradle tasks, removes the drive again, and then runs the 16 KB check on every APK it finds.
The Gradle log goes to `%TEMP%\3dscanner-build-<timestamp>.txt` (or `-Log <file>`).

Outputs (`arm64-v8a` only):

| APK | Signed with | Size |
|---|---|---|
| `scanner\app\build\outputs\apk\debug\app-debug.apk` | local debug key | about 48 MB |
| `scanner\app\build\outputs\apk\release\app-release.apk` | release key if configured, otherwise the local debug key | about 33 MB (R8 + resource shrinking) |

Two build details worth knowing:

- The 2018 `libtango_3d_reconstruction.so` is rejected by the lld in NDK r26+ ("invalid local symbol
  '_edata' in global part of symbol table"). The Gradle task `fixTango3drSymtab` writes a copy to
  `scanner/app/build/tango3dr/` whose `.dynsym` section header has `sh_info` 10 instead of 3; nothing
  else differs, and section headers are not used at runtime. ndk-build links and packages that copy.
- `extractNativeLibraries` copies `libarcore_sdk_c.so` / `libarcore_sdk_jni.so` from the ARCore AAR
  into `arcore/jni/` before ndk-build. The committed copies are identical (ARCore 1.57.0), so a build
  leaves the tree clean.

### 16 KB page-size check

```powershell
python tools\check_16kb.py scanner\app\build\outputs\apk\debug\app-debug.apk
& "$env:LOCALAPPDATA\Android\Sdk\build-tools\35.0.0\zipalign.exe" -c -P 16 -v 4 scanner\app\build\outputs\apk\debug\app-debug.apk
```

`check_16kb.py` takes APKs, AARs, `.so` files or directories. For each 64-bit `.so` it requires every
`PT_LOAD` `p_align` to be a multiple of 16384 and `p_offset == p_vaddr (mod 16384)`; for an APK it also
requires each stored `.so` to start at a 16 KB zip offset. When it finds an NDK (via `ANDROID_HOME`) it
cross-checks the alignments with `llvm-readelf -lW`. Exit code 1 on any failure. Current result,
debug and release: 9/9 pass (our libs, `libc++_shared.so` and ARCore 1.57 at 0x4000; Tango3DR,
AR Engine and GVR at 0x10000).

### Release build and signing

`assembleRelease` works since the move to AGP 9.5.3. The old failure (`NoSuchFileException
merged_java_res/release/base.jar` in `minifyReleaseWithR8`) came from AGP 8.1.1, which declared that jar
as both an input and an output of the R8 task, so it was removed before R8 read it. It had nothing to do
with the path or `subst`.

The release signing config reads (environment variable / Gradle property):

| Environment | Gradle property | Meaning |
|---|---|---|
| `SCANNER_KEYSTORE_FILE` | `scanner.keystore.file` | path to the keystore |
| `SCANNER_KEYSTORE_PASSWORD` | `scanner.keystore.password` | keystore password |
| `SCANNER_KEY_ALIAS` | `scanner.key.alias` | key alias |
| `SCANNER_KEY_PASSWORD` | `scanner.key.password` | key password |

Put the properties in `%USERPROFILE%\.gradle\gradle.properties`, never in the repo. Without them the
release APK is signed with the local debug key (Gradle prints a warning): fine for testing, not for
publishing. `-PrequireReleaseKey=true` makes a missing key an error (the CI release job uses it).
`-PversionCode=<int> -PversionName=<text>` override the version (default 220022 / `2022-build_0022`).

Keep the release key forever and back it up offline: sideloaded users can only update when the
signature matches. No key exists in this repo.

### CI draft (`.github/workflows/build.yml`, never run: nothing has been pushed)

- **build** (push, PR): `assembleDebug lintDebug`, `check_16kb.py`, `zipalign -c -P 16`; uploads the
  debug APK and the lint report as artifacts. No secrets.
- **release** (tag `vX.Y.Z`): versionName `X.Y.Z`, versionCode `X*1000000 + Y*1000 + Z`; decodes the
  keystore from secret `SCANNER_KEYSTORE_BASE64` and passes `SCANNER_KEYSTORE_PASSWORD`,
  `SCANNER_KEY_ALIAS`, `SCANNER_KEY_PASSWORD`; `assembleRelease -PrequireReleaseKey=true`; checks 16 KB,
  zipalign and `apksigner verify` (fails if debug-signed); `gh release create` with
  `3DLiveScanner-vX.Y.Z.apk` and `SHA256SUMS`, and the signing-certificate SHA-256 in the notes.

To enable it: create the four repository secrets above (base64 of the keystore:
`[Convert]::ToBase64String([IO.File]::ReadAllBytes('release.jks'))`), push, then push a tag `v1.0.0`.

## Testing on a real phone

The emulator cannot test scanning (see below), so a real ARM phone is the test device.

```powershell
$adb = "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe"
& $adb -s <serial> install -r scanner\app\build\outputs\apk\debug\app-debug.apk
& $adb -s <serial> shell am start -n com.lvonasek.arcore3dscanner/.ui.Initializator
```

An APK signed with a different key (for example the original GitHub release, or one built on another
PC) cannot be updated in place: `INSTALL_FAILED_UPDATE_INCOMPATIBLE`. Uninstalling resets the app's
settings; scans in `/sdcard/Documents/3D Live Scanner/` stay.

After a scan, collect the log without clearing the shared log buffer, and compare the mesh with a
baseline:

```powershell
& $adb -s <serial> logcat -d -v threadtime -T "<MM-DD HH:MM:SS.000 at launch>" > logcat_full.txt
Select-String -Path logcat_full.txt -Pattern "spherical_rectifier" | Measure-Object   # ARCore depth RET_CHECK errors
python tools\mesh_stats.py <baseline>.obj <new>.obj
```

`tools/mesh_stats.py` reports triangles, connected components after welding vertices (0.5 mm),
the share of open (boundary) edges, non-manifold edges, area, and a texture-sharpness measure
(variance of the Laplacian over used texels) per texture. Scans go to `scans/<timestamp>/`, which is
not committed.

## Emulator

Two scripts in `tools/emulator/` set up the SDK and an ARCore emulator, build the app, and run it.

```powershell
# once: SDK packages, JDK 17, ARCore emulator APK, AVD, scanner/local.properties
powershell -ExecutionPolicy Bypass -File tools\emulator\setup.ps1

# every test run: build, boot the AVD, install ARCore + app, launch, collect evidence
powershell -ExecutionPolicy Bypass -File tools\emulator\run.ps1
```

`run.ps1` options: `-SkipBuild` (reuse the last APK), `-NoWindow` (headless emulator),
`-ColdBoot` (ignore the quick-boot snapshot), `-WaitSeconds 60` (wait longer after launch before
the screenshot), and `-AvdName` / `-SdkRoot` / `-JdkRoot` (override the defaults).

Each run writes these files to `docs/emulator/run-<timestamp>/`:

| File | Content |
|---|---|
| `gradle-build.txt` | full Gradle output |
| `screenshot.png` | `adb exec-out screencap -p` after launch |
| `logcat.txt` | full `adb logcat -d -v threadtime` from the launch onwards |
| `crash-summary.txt` | app PID, resumed activity, crash lines, ARCore-related log lines |

The exit code is 0 when the app process is alive and logcat shows no crash.

## What gets installed

| Item | Version | Where |
|---|---|---|
| JDK | Temurin 17 | `%LOCALAPPDATA%\Android\jdk\jdk-17*` |
| SDK platform | `platforms;android-35` | `%LOCALAPPDATA%\Android\Sdk` |
| Build tools | `build-tools;35.0.0` | 〃 |
| NDK | `ndk;28.2.13676358` (r28c, pinned in `scanner/app/build.gradle`; the app uses ndk-build, so no CMake) | 〃 |
| System image | `system-images;android-33;google_apis_playstore;x86_64` | 〃 |
| ARCore | `Google_Play_Services_for_AR_1.57.0_x86_for_emulator.apk` from the official [arcore-android-sdk releases](https://github.com/google-ar/arcore-android-sdk/releases) | `%LOCALAPPDATA%\Android\3dscanner-cache` |

AVD `arcore_pixel6_api33`: Pixel 6, Android 13 Google Play x86_64, back camera `virtualscene`,
host GPU, 4 GB RAM, 8 GB data partition. This follows
<https://developers.google.com/ar/develop/java/emulator>.

Hardware acceleration: the emulator needs WHPX (Windows Hypervisor Platform) or AEHD.
`emulator -accel-check` must report `usable`. `setup.ps1` prints the result.

### Distribution: GitHub APKs only (no Play Store)

The app is shipped as an APK on GitHub releases, and users sideload it. Test it the same way:
`run.ps1` installs with `adb install -r -g <apk>`, which is the same path a user's
"install unknown app" takes, minus the confirmation dialog.

Because there is no Play Store listing, nothing installs **Google Play Services for AR** for the user automatically.
The app declares `com.google.ar.core` as `optional`. It picks the AR back end with
`ArCoreApk.checkAvailability` (`Compatibility.shouldUseHuawei`): ARCore on every phone ARCore supports,
whether or not the Play Store is installed; Huawei AR Engine only on phones without ARCore support that
are Huawei/Honor or have the AR Engine service. On start (and when a scan is started) it calls
`ArCoreApk.requestInstall()`. If ARCore cannot be installed or updated that way (no Play Store, or the
user declined), a dialog says whether ARCore is missing or too old and links to Google's ARCore APK on
GitHub and to the supported-devices list. Cases to test on the emulator:

| Case | How to set it up | Expected |
|---|---|---|
| ARCore present | default `run.ps1` (installs the 1.57.0 emulator APK) | camera feed + scanning UI |
| ARCore missing | `adb -s <emulator> uninstall com.google.ar.core`, then `run.ps1 -SkipBuild` | install prompt; if that fails, the "ARCore missing" dialog; no crash |
| ARCore too old | install an older `Google_Play_Services_for_AR_*_x86_for_emulator.apk` with `adb install -r -d` | update prompt; if that fails, the "too old" dialog; no crash |

`run.ps1` reinstalls ARCore when it is missing, so for the "missing" case uninstall it *after*
`run.ps1` has installed the app, then relaunch with
`adb -s <emulator> shell am start -n com.lvonasek.arcore3dscanner/.ui.Initializator`.

## Using the virtual scene

In the emulator window, hold **Alt** (or **Option**) and use **W A S D Q E** plus the mouse to move the
virtual camera through the scene. Extended controls (`...`) → *Camera* lets you swap the
wall/table images.

## Limits of emulator testing

- **No real depth.** The VirtualScene camera renders a synthetic room. ARCore's depth-from-motion
  runs on those rendered frames, so its quality says little about a real phone camera.
  The target phones have no LiDAR/ToF, so depth-from-motion (`AR_DEPTH_MODE_AUTOMATIC`) is
  the path that matters. The emulator can only show that the code path runs, not how well it reconstructs.
- **Performance is not representative.** The emulator is x86_64 on a desktop CPU/GPU.
  See the ABI note below. Frame rate, thermal throttling and memory pressure all differ from a phone.
- **ARM-only native code.** See "Results / known issues" below.
- Motion sensors are simulated, and the IMU noise and camera rolling shutter of real phones are absent.

## Results / known issues

Status on 2026-12-04 (Windows 11, i5-11400F):

- **Build:** debug and release APKs build with `tools\build.ps1`; 16 KB check 9/9 on both;
  `lintDebug` 0 errors.
- **Emulator smoke test: not run.** The user paused it.
- **ARM-only native code:** `libtango_3d_reconstruction.so` (closed source), the prebuilt OpenCV `.a`
  files and Huawei AR Engine exist only for `arm64-v8a`/`armeabi-v7a`, and the ARCore emulator APK ships
  only `x86`/`x86_64` `libarcore_c.so`. Expect ARCore session creation to fail in the x86_64 emulator
  even if the app launches; use the emulator for UI, file and sideload flows, and a real phone for
  scanning. `arcore.cc` now logs a failed `ArSession_create`, but the native code still does not stop
  when it fails.

### Phone test, 2026-12-06 (Samsung S20 FE SM-G781W, Android 13, no ToF, ARCore APK 1.57)

Debug build of the step 1 branch, one camera-only scan, compared with the scan made on 2026-12-04 with
the original 2022 GitHub release (ARCore SDK 1.31, private depth mode 4):

| | 2026-12-04 (old) | 2026-12-06 (step 1) |
|---|---|---|
| triangles | 25,553 | 65,190 |
| components after 0.5 mm weld (largest share) | 3 (98.9 %) | 4 (98.1 %) |
| open-edge share | 6.39 % | 4.51 % |
| area / bbox (m) | 14.3 m² / 2.6 × 2.5 × 3.4 | 36.9 m² / 4.0 × 2.9 × 6.0 |
| texture lap_var mean (sharpness) | 525 | 677 |
| `spherical_rectifier.cc:161` RET_CHECK | 217 in 25 s (8.6/s) | 458 in 69 s (6.7/s) |

- App starts, `ArCoreApk` reports `SUPPORTED_INSTALLED`, the ARCore path is used, the scan saves. The
  process restarts between screens are the app's own `System.exit(0)` calls (same pattern as the old
  release).
- **The RET_CHECK errors are not fixed.** They come at about the same rate per second with
  `AR_DEPTH_MODE_AUTOMATIC` as with the old private mode 4, so the private mode was not their cause.
  The message is `options_.unrectified_camera_model_type == Spherical` inside ARCore's motion-stereo
  depth; it belongs to the depth pipeline (step 2).
- The second scan covers a 2.6× larger area, so the geometry and texture numbers are not a like-for-like
  comparison; they show no regression, not an improvement.
- A 363-byte `null.png` appeared in `Documents/3D Live Scanner/` after the scan (not seen with the old
  release); not investigated.
- USB to this phone drops often (Windows loses the device); `adb pull` may need retries.
