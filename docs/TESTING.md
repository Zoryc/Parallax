# Building and testing Parallax (Windows)

> **Since the rename to Parallax** the app ID is `io.github.zoryc.parallax` and new scans go to
> `Documents/Parallax`. The results recorded below for steps 1-5 were taken before the rename, with
> `com.lvonasek.arcore3dscanner` and `Documents/3D Live Scanner`; the commands use the new ID.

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

Build details worth knowing:

- Several worktrees (one per session) are built through the same `subst` drive letter and the same
  Gradle daemon. The daemon's file-system snapshot of `P:\` can then belong to another worktree, and
  incremental Java compilation fails with "cannot find symbol" for code that exists. Fix:
  `tools\build.ps1 -Tasks "clean assembleDebug" -GradleArgs "--no-watch-fs"`. The script may also not
  return after "BUILD SUCCESSFUL" (the daemon holds the output pipe); the log file is complete.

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

### CI (`.github/workflows/build.yml`)

- **build** (push, PR): `assembleDebug lintDebug`, `check_16kb.py`, `zipalign -c -P 16`; uploads the
  debug APK and the lint report as artifacts. No secrets.
- **release** (tag `vX.Y.Z`): versionName `X.Y.Z`, versionCode `X*1000000 + Y*1000 + Z`; decodes the
  keystore from secret `SCANNER_KEYSTORE_BASE64` and passes `SCANNER_KEYSTORE_PASSWORD`,
  `SCANNER_KEY_ALIAS`, `SCANNER_KEY_PASSWORD`; `assembleRelease -PrequireReleaseKey=true`; checks 16 KB,
  zipalign and `apksigner verify` (fails if debug-signed); `gh release create` with
  `Parallax-vX.Y.Z.apk` and `SHA256SUMS`, and the signing-certificate SHA-256 in the notes.

Step-by-step instructions: [RELEASING.md](RELEASING.md). In short: create the four repository secrets above (base64 of the keystore:
`[Convert]::ToBase64String([IO.File]::ReadAllBytes('release.jks'))`), push, then push a tag `v1.0.0`.

## Testing on a real phone

The emulator cannot test scanning (see below), so a real ARM phone is the test device.

```powershell
$adb = "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe"
& $adb -s <serial> install -r scanner\app\build\outputs\apk\debug\app-debug.apk
& $adb -s <serial> shell am start -n io.github.zoryc.parallax/com.lvonasek.arcore3dscanner.ui.Initializator
```

The activity needs its full class name: the app ID changed, the Java package did not, so the
`/.ui.Initializator` shorthand points to a class that does not exist.

An APK signed with a different key (for example the original GitHub release, or one built on another
PC) cannot be updated in place: `INSTALL_FAILED_UPDATE_INCOMPATIBLE`. Uninstalling resets the app's
settings; scans in `/sdcard/Documents/Parallax/` stay. Parallax installs next to 3D Live Scanner
(`com.lvonasek.arcore3dscanner`), never over it; it cannot read `Documents/3D Live Scanner/`, whose
scans can be copied in with Settings → Import scans from another folder.

After a scan, collect the log without clearing the shared log buffer, and compare the mesh with a
baseline:

```powershell
& $adb -s <serial> logcat -d -v threadtime -T "<MM-DD HH:MM:SS.000 at launch>" > logcat_full.txt
Select-String -Path logcat_full.txt -Pattern "spherical_rectifier" | Measure-Object   # ARCore depth RET_CHECK errors
python tools\mesh_stats.py <baseline>.obj <new>.obj
```

Stability checks (step 3): sample the app's thread count and memory while it runs. The script only
reads `/proc` and `dumpsys`; it never touches the app.

```powershell
powershell -ExecutionPolicy Bypass -File tools\phone_stats.ps1 -Serial <serial> -Count 60 -Interval 5 -Out scans\<timestamp>\stats.csv
```

Columns: PID, threads (`/proc/<pid>/task`), threads named `3dr-worker` (the reconstruction worker
plus the 7 pool threads Tango3DR creates from it, so 8 while scanning), `service-*` threads, TOTAL PSS
in kB. A healthy scan has a flat thread count; a leak shows as a count that grows with every frame.
Crash/ANR check on the log: `Select-String -Path logcat_full.txt -Pattern "FATAL EXCEPTION|Fatal signal|ANR in io.github.zoryc.parallax"`.

`tools/mesh_stats.py` reports triangles, connected components after welding vertices (0.5 mm),
the share of open (boundary) edges, non-manifold edges, area, and a texture-sharpness measure
(variance of the Laplacian over used texels) per texture. Scans go to `scans/<timestamp>/`, which is
not committed.

### Fusion rate, storage and export tools (step 4)

Where files are: the **live dataset** (per-frame `.jpg/.mat/.tms/.pcl/.bin`, `state.txt`, the model
written at save) is in app-specific storage, `/sdcard/Android/data/io.github.zoryc.parallax/files/dataset`
(readable with `adb pull`, deleted on uninstall). Finished models still go to
`/sdcard/Documents/Parallax/<name>.obj/` (moved there with `IO.move`, copy + delete across
mounts), and "post-process later" datasets to `Documents/Parallax/<name>.dataset/` (before the rename: `Documents/3D Live Scanner`). The old
`Documents/<folder>/dataset` is hidden in the list and deleted when the next scan starts (if this
install can delete it; one created by another install cannot be, and stays hidden).

Forced failures for recovery tests (**debug builds only**, read once per process):

```powershell
& $adb -s <serial> shell setprop debug.scanner.fail texturize   # texturing fails -> untextured model + .dataset
& $adb -s <serial> shell setprop debug.scanner.fail move        # moves into Documents fail -> scan kept, saved at next start
& $adb -s <serial> shell setprop debug.scanner.fail documents   # Documents "not writable" -> storage dialog before a scan
& $adb -s <serial> shell setprop debug.scanner.fail killexport  # the app kills itself after half of the model's files are moved (clear it, restart: the save resumes)
& $adb -s <serial> shell setprop debug.scanner.fail "''"        # off
```

Debug properties, read when the app process starts (any build):

```powershell
& $adb -s <serial> shell setprop debug.scanner.dataset documents   # or files; '' = external (default)
& $adb -s <serial> shell setprop debug.scanner.dataset_sync 1      # dataset writes on the frame worker; '' = writer thread
```

Logcat tags: `3DScanJob` (one line per fused frame: stage times; `writer queue` = jobs waiting on the
`3dr-writer` thread), `3DScanDraw` (once per second: fps, CPU time of `OnDrawFrame`, block draws per
frame, blocks in GPU buffers and uploads, pending frames taken/fused/replaced), `3DScanDepth` (step 2).
`3DScanDepth`'s "fused" counts depth frames turned into points on the GL thread, including pending
frames that a newer one replaced; the number of `3DScanJob` lines is the number actually fused.

```powershell
python tools\scan_log_stats.py scans\<t>\logcat.txt        # fusion rate while moving, stage medians, fps
python tools\check_export.py model.glb model.ply --obj model.obj
powershell -ExecutionPolicy Bypass -File tools\export_check\run.ps1 -Serial <serial> -Model <dir>\<name>.obj -Out <dir>\export
```

`scan_log_stats.py` reports, per app process that scanned: seconds with depth motion (at least 1 new
raw depth frame/s at >= 20 fps), the median new and fused frames/s over them, the share of new depth
frames fused, the number of fused frames, the median of each `3DScanJob` stage, the writer queue, JPEG
time and the draw rate. `export_check/run.ps1` compiles the exporter as a command-line tool with the NDK
(after an app build, for the libpng/libjpeg-turbo `.a` files), runs it on the phone in
`/data/local/tmp/export_check` (removed afterwards) and pulls the `.glb`/`.ply`. `check_export.py` checks
their structure (see its docstring); it is not the Khronos glTF validator. To run that one:
`npm install gltf-validator` in a scratch folder, then `validator.validateBytes(new
Uint8Array(fs.readFileSync(file)))` from Node and print `issues.numErrors` / `numWarnings`.

### Depth and camera diagnostics (step 2)

The ARCore back end logs under two tags:

```powershell
& $adb -s <serial> logcat -v time -s 3DScanConfig 3DScanDepth
```

- `3DScanConfig` (once per session): every back-camera config ARCore offers (CPU image size, GPU
  texture size, fps range, camera id), the config in use, depth-mode support, the session config
  (depth mode, focus, plane finding), and for the first colour frame the CPU image size, its
  intrinsics, and an "intrinsics check" line. That line compares where ARCore maps the CPU image's
  principal point and focal length in display NDC with the display projection matrix that
  `Reconstruction::GetCalibration` uses. Both must agree for the texture frames to line up.
- `3DScanDepth` (once per second of camera time): frame rate; tracking state and failure reason;
  new raw depth frames per second ("new") and those fused ("fused"); reprojected ("repeat") and
  unavailable frames; smoothed-depth acquisitions; for the last fused frame: depth size, pixels with
  depth ("valid"), pixels at confidence >= 128 ("conf"), fused points ("pts"), hole-filled, outlier
  and range rejects; the smoothed confident-pixel share ("coverage") and new-depth rate ("rate"); camera
  angular and linear speed; the hint shown; colour frames per second taken from the CPU image and
  the time to convert one; the current texture intrinsics (to see how far autofocus moves them).

To try other ARCore configurations without rebuilding (read when a session starts; debuggable or not):

```powershell
& $adb -s <serial> shell setprop debug.scanner.arcfg "depth=raw,focus=fixed,plane=on,cam=-1,cpuimage=0"
& $adb -s <serial> shell setprop debug.scanner.arcfg "''"     # back to the app defaults
```

`depth=off|auto|raw`, `focus=fixed|auto|default`, `plane=on|off`, `cam=<index from the
3DScanConfig list>` or `cam=-1` (ARCore's default config), `cpuimage=0|1` (texture frames from the
GPU readback or the CPU image). App defaults: AUTOMATIC depth (raw depth and confidence are fused),
autofocus, no plane finding, the camera config with the largest CPU image up to 1920 px on the long
side, CPU-image texture frames of 1080 x 1920 (the old "fullHD" size: reconstr.cc, app.cc and
postproc/texturize.cc expect multiples of 360 x 640).

Each texture frame's `<n>.tms` now holds `timestamp sharpness cx cy fx fy` (older datasets: only
the timestamp). The sharpness is used to leave out motion-blurred frames; the intrinsics are set per
frame by ApplyFrames because autofocus
moves them: up to 0.45 % between sessions on the S20 FE).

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
`adb -s <emulator> shell am start -n io.github.zoryc.parallax/com.lvonasek.arcore3dscanner.ui.Initializator`.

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
  release). Cause found in step 3 (see below): opening a model folder from an earlier install.
- USB to this phone drops often (Windows loses the device); `adb pull` may need retries.

### Phone test, 2026-12-06: step 2 (camera-only depth and texture), S20 FE

Measured with 6fe398c, whose texture frames were 1008 × 2154; since the review fixes they are
1080 × 1920 (same CPU image, x upsampled 1.2× instead of 1.12×, y 1:1). Same phone, debug builds, one fixed scene (a desk corner), scanned about a minute each, slowly, in
the same light, saved with the default settings ("realtime", 2 cm). Scans and logcats are in
`scans/<timestamp>/` (not committed).

| | baseline: step 1 build 31472e1 | step 2 build 6fe398c |
|---|---|---|
| scan | `20261206_050115_baseline` | `20261206_054941_step2` |
| scan length (first to last depth error) | 61 s | 73 s |
| triangles | 23,636 | 39,246 |
| components after 0.5 mm weld (largest share) | 3 (84.4 %) | 6 (88.4 %) |
| open-edge share | 7.91 % | 7.89 % |
| area / bbox (m) | 13.2 m² / 2.85 × 2.20 × 3.53 | 21.5 m² / 3.67 × 2.80 × 3.64 |
| texture `lap_var` mean (sharpness) | 360 | 471 (+31 %) |
| texture `grad_mean` | 2.34 | 2.89 (+24 %) |
| texture frames | 360 × 640 GPU readback, JPEG 85 | 1008 × 2154 from the 1920 × 1080 CPU image, JPEG 95 |
| frames used for texturing | all | 69 of 77 (8 blurred frames left out) |
| `spherical_rectifier.cc:161` RET_CHECK | 312 (5.1/s) | 404 (5.5/s) |
| new raw depth frames / fused frames | not logged | 5.8/s / 1.0/s (median) |
| raw depth per fused frame (160 × 90) | not logged | 13,986 with depth, 6,988 at confidence ≥ 128, 12,166 points fused (3,505 hole-filled from smoothed depth, 136 outliers removed) |
| frame rate | not logged | 26 fps median (colour conversion 47 ms per fused frame, -O0 debug) |

Caveats: the step 2 scan covered 1.6× the area, so the same four 2048 px texture atlases hold
fewer texels per m² (this works against the step 2 sharpness numbers). Timings are from debug
(-O0) builds and depend on the phone's temperature: in a scan at thermal status 1 the same code
took 3–4× longer (colour 160 ms, JPEG 570 ms per frame). Release-build timings were not measured.
Side-by-side atlases: `scans/texture_compare_baseline_vs_step2.png`.

**ARCore depth errors (`spherical_rectifier.cc:161 ... Only kUnrectifiedOriginal is supported for
ComputeDisparity`).** Six 35-second sessions on the same desk with `debug.scanner.arcfg`
(logs in `scans/20261206_arcfg/`):

| config | RET_CHECK/s | new raw depth/s | confident pixels (median) |
|---|---|---|---|
| app defaults (AUTOMATIC, autofocus, no planes, 1920 × 1080 CPU image) | 8.0 | 8.7 | 8,204 |
| minimal: AUTOMATIC, ARCore's default camera config (640 × 480 CPU), default focus, planes on, GPU texture frames | 7.8 | 8.7 | 7,635 |
| RAW_DEPTH_ONLY | 5.5 | 5.3 | 4,516 |
| depth off | 0 | 0 | 0 |
| 640 × 480 CPU image | 5.6 | 5.0 | 6,825 |
| fixed focus | 4.1 | 3.9 | 7,078 |

The error appears once per new depth-from-motion frame in every depth mode, camera config, focus
mode and plane setting, and never with depth off. It comes from ARCore's motion-stereo code on
this phone (an unrectified pinhole camera model where ComputeDisparity expects the original
model), not from anything the app configures. Depth still arrives: about 93 % of the 160 × 90
raw pixels have depth and about half reach confidence 128. The log line can be ignored; its rate
is a free counter of ARCore's depth updates. The private depth mode 4, the SDK version (step 1),
the CPU image size, autofocus and plane finding are all ruled out.

Other measurements:
- The raw-depth timestamp changes only with motion: with the phone moving, 4–9 new depth frames
  per second (ARCore documents about 10); held still, the same timestamp repeats. In one session
  before tracking had settled it changed on every frame (30/s), so fusion is also capped at one
  frame per 100 ms.
- Intrinsics check (first colour frame): the CPU image's principal point maps to NDC
  (0.0190, -0.0121), the same as the projection matrix, and one focal length to 1.5171 / 3.2459
  NDC vs P11 1.5171 / P00 3.2478, so the display projection describes the CPU-image texture
  frames. With autofocus fx moved between 1456 and 1460 px across sessions; the projection is
  read every frame.
- The back-projection with texture intrinsics and the physical camera pose lands 5–11 mm from the
  old display-projection method at 1 m (the old method measured along the ray from the near plane).
- Fixed focus produced fewer new depth frames than autofocus in these short runs (3.9 vs 8.7/s),
  but motion was not controlled between runs, so this is not conclusive.
- The scanning hint was shown for 12 of 73 s in the step 2 scan ("little depth" 10 s, "too fast" 2 s).

### Step 3 "stability" (branch `claude/step3-stability-bcf86c`)

What changed (details in the commit messages):

- **Threading.** One persistent reconstruction thread `3dr-worker` (`common/thread/worker.h`) instead
  of a new pthread per frame; the frame lock `Reconstruction::binder_` is an `oc::FrameToken` (binary
  semaphore) that the GL thread takes and the worker gives back, instead of a `std::mutex` unlocked on
  another thread (undefined behaviour). Pose correction no longer leaks a thread per frame. When the
  worker is busy the GL thread still skips the frame without waiting.
- **Errors.** `exit(EXIT_SUCCESS)` in `common/tango/scan.cc` and `common/thread/reconstr.cc` became
  `oc::Errors::Report` (`common/thread/errors.h`): logged with tag `arcore_app`, shown in the status
  line for 10 s as `ERROR <call> (<code>)`, readable once from Java with `JNI.takeError()`. After
  save/post-processing, `Service` stores it and FileManager shows it as a toast. Still exiting:
  `common/tango/texturize.cc` and `common/gl/renderer.cc:90` (step 2's files).
- **Deliberate process restarts.** `System.exit(0)` between screens is kept: all native state lives in
  `static oc::App app` (app.cc), and each flow ends by storing the next step in the preferences
  (`Service.SERVICE_RUNNING` negative, `SERVICE_LINK`) and restarting; `FileManager.onResume`
  continues from there. Sites: `Service.finish/forceState`, `Main` (back, pause in viewer mode, save
  paths, storage dialog), `FileManager` (back while busy, cancel), `Initializator`,
  `AbstractActivity.getPath` (after migration). Removing them needs a native `App::Reset()` first.
- **libpng 1.6.59** (was 1.6.15, CVE-2015-8126). Check: `Select-String third_party\libpng\png.h -Pattern
  'PNG_LIBPNG_VER_STRING "'` gives `1.6.59`; `lib3dscanner.so` contains `libpng version 1.6.59` and
  `png_init_filter_functions_neon`. Built from source with the NEON code on arm64. libjpeg-turbo now
  uses its arm64 NEON code (`JSIMD_FORCENONE=1` turns it off).
- **Image I/O** (`common/data/image.cc`): correct extension check (any case), PNG through libpng's
  simplified API (all colour types, no overflow), every file/codec call checked, unreadable images
  become a 1x1 magenta placeholder, no shared globals.
- **Delaunay:** the bundled copy is the 2018/2019 MIT code (see `third_party/delaunay/README.md`).
- **Post-processing service:** foreground service of type `dataSync` with a notification;
  `START_NOT_STICKY`; `Service.reset` no longer throws in a new process.
- **Storage (minimum for targetSdk 35):** READ/WRITE_EXTERNAL_STORAGE limited to API <= 29, and
  WRITE requested at run time on Android 8-10 (was never requested). Not done: moving `dataset/` to
  app-specific storage and exporting models through MediaStore/SAF (see below).
- `Compatibility.getArCoreAvailability` never sleeps on the UI thread (`checkArCoreAvailabilityAsync`).
- `null.png`: opening a model folder written by an earlier install (unreadable under scoped storage,
  EACCES) made the thumbnail code write a blank `null.png`; it now skips the thumbnail.

Phone test, 2026-12-06 05:11-05:20 (S20 FE, debug build at a819f18; evidence in
`scans/20261206_0511-step3/`, see its RESULTS.md):

| | Result |
|---|---|
| crashes / ANRs | none (0 `FATAL EXCEPTION`, `Fatal signal`, `ANR in`) |
| scan -> save -> post-process -> open | OK; post-processing 13 s in the foreground service (notification posted/removed); 101,130-vertex model opens with correct textures |
| threads while scanning (2 min, 6 pause/record toggles, Home) | 88-93, flat |
| threads over 3 clear + rescan cycles in one process | 87-90 |
| `3dr-worker` threads | 8 (1 worker + Tango3DR's pool of 7), constant |
| PSS while scanning | 365-447 MB; 391-412 MB over the rescan cycles (no growth) |
| null.png repro | fixed (log "No thumbnail ... no readable mtllib", file untouched) |

Known issues left:

- `libEGL: call to OpenGL ES API with no current context` comes from ARCore (`ArSession_pause` on the
  UI thread in `Main.onPause`) and from Tango3DR texturing in the post-processing thread (inside
  `TangoTexturize::Process`). Both are harmless; the first goes away if Main pauses AR on the GL thread.
- Models written by another install (another signature, or the old release) cannot be read on
  Android 11+ (EACCES): the app shows its "Android bug" dialog. Reading them needs the Storage Access
  Framework (the user picks the folder once).
- Not tested on the phone: backgrounding *during* post-processing (the service is in the foreground
  state, so it should survive), a native Tango3DR error, the release APK.
- PNG texture loading in the debug build: about 0.55 s per 2048x2048 texture (old reader about 0.28 s);
  not measured in a release build.

### Phone test, 2026-12-06: step 2 + step 3 merged, S20 FE

Merge `b00ff06` plus `8a8aac3` (app.cc: CPU colour only for fused frames, no 10 s frame drop,
ArFrame timestamps), `38b05cb` (frame-job timing) and `9c8d0c3` (fewer dataset files per frame).
Evidence in `scans/20261206_merged/` and `scans/20261206_merged_rate/`.

**Fused-frame rate.** Each fused frame is one job on the `3dr-worker` thread; the GL thread only
offers a new frame when the worker is free (FrameToken). Per-stage times (`3DScanJob`), release build:

| | 38b05cb | 9c8d0c3 |
|---|---|---|
| job total (median) | 330 ms | 306 ms |
| texture frame (JPEG 1080 × 1920 q95 + pose/state/timestamp files) | 192 ms (JPEG 72) | 131 ms |
| preview + merge / point-cloud file / Retango / Tango3DR | 58 / 31 / 28 / 24 ms | 58 / 29 / 44 / 40 ms |
| new raw depth frames/s while moving (median) | 7.7 | 7.7 |
| fused frames/s while moving (median) | 1.9 | 2.9 |

The limit is the worker, and most of its time is file I/O: about 25 ms per file created in the dataset
on shared storage (`/sdcard/Documents/3D Live Scanner/dataset`), 7 files per frame after `9c8d0c3`
(was 10). Not the pose-difference check, not the 100 ms throttle (at most 10/s), not the GL thread
(30 fps, colour conversion 17–29 ms in release). In the -O0 debug build the job takes ~500 ms and
about 1.9 frames/s are fused (step 2 alone: 1.0/s). The next step would be the live dataset in
app-private storage (`getFilesDir()`), or writing the texture frames on a second thread.

**Desk-corner scan (debug 9c8d0c3), compared with the earlier ones:**

| | baseline 050115 | step 2 054941 | merged 062511 |
|---|---|---|---|
| triangles | 23,636 | 39,246 | 28,625 |
| components (largest share) | 3 (84.4 %) | 6 (88.4 %) | 6 (92.0 %) |
| open-edge share | 7.91 % | 7.89 % | 7.32 % |
| area | 13.2 m² | 21.5 m² | 16.3 m² |
| texture `lap_var` / `grad_mean` | 360 / 2.34 | 471 / 2.89 | 395 / 2.68 |
| texture frames | 360 × 640 | 1008 × 2154 | 1080 × 1920 (66 of 69 used) |
| fused frames/s while moving | not logged | 1.0 | 1.9 |
| RET_CHECK/s | 5.1 | 5.5 | 8.0 |

The merged scan is the second attempt in that session (the first was ended with Back after 30 s, the
app's normal System.exit); it ran 49 s. No hint was shown. The texture intrinsics did not change
during the scan (fx 1459.4, fy 1450.6, cx 971.3, cy 533.0 every second).

**Step 3 behaviours on the merged build:**
- No crash in four app processes (scan, viewer, post-processing, file manager).
- Threads during a 95 s scan (`tools\phone_stats.ps1`, `stats_scan2.csv`): 89–91, flat; memory
  380–485 MB PSS. 8 threads are named `3dr-worker`: Tango3DR's parallel-integration threads are
  started from the worker thread and inherit its name (Linux copies the creator's thread name); the
  count stays at 8.
- Cold start with the camera permission revoked (`pm revoke ... CAMERA`): the system permission
  dialog appears over the file manager; after "allow" the model list loads. No crash.


### Step 4 "speed, storage, exits, export" (branch `claude/step4-speed-911dab`)

What changed (details in the commit messages):

- **Live dataset in app-specific storage** (`8ce4641`): `getExternalFilesDir(null)/dataset` instead of
  `Documents/3D Live Scanner/dataset`; finished models are moved to Documents with `IO.move` (copy +
  delete across mounts). See "Fusion rate, storage and export tools" above.
- **Asynchronous dataset writes** (`9d42194`, review P3): one `3dr-writer` thread writes the per-frame
  files (JPEG encode included) from copies; readers flush first. Also: Undo fuses every frame with its own
  `.tms` intrinsics (scaled to the 1/3 image); `ARCoreService::kMaxPoseDiff` is the one pose-difference
  threshold; the last native `exit()` calls (`tango/texturize.cc`, `gl/renderer.cc`) report through
  `oc::Errors` and return false (`grep -rn "exit(" common scanner/app/src/main/jni` finds none).
- **VBOs per grid block** (`f64cf58`, P1); the P2 `const&` accessors came in step 3.
- **Depth that arrives while the worker is busy is kept** (`a1eb0ae`): one pending frame on the GL
  thread; `ArSession_update` outside `render_mutex_` (new `ar_mutex_`); Retango without `render_mutex_`.
- **Export** (`21b5436`, R15): model Share menu > "glTF binary (.glb)" / "PLY binary (.ply)", written
  into the model's folder in Documents. Mesh decimation (meshoptimizer) is not done (deferred; it would
  be vendored under `third_party/` with its MIT licence and built from source with the 16 KB flags).
- **Review fixes** (`cb895bc`): a failed texturing saves the untextured model plus the scan as a
  `.dataset`; moves into Documents are all-or-nothing, and a scan that cannot be saved is kept in app
  storage (`unsaved_<time>/` with a `.unsaved` marker) and saved again when the file list opens; Documents
  write access is checked before a scan; pose correction turns itself off without an FBO; dataset write
  errors are reported; Undo/texturing skip frames without a pose; PLY colours of JPEG textures; exports
  left out of share zips; `BlockBuffers::Reset` on a new EGL context.

Build: debug and release, 16 KB check 18/18, `lintDebug` 0 errors / 219 warnings (as before).

#### Phone test, 2026-12-06 16:18-17:20 (S20 FE, release builds; evidence in `scans/20261206_step4/`)

Fusion rate, release builds, desk corner scanned the same way (`tools/scan_log_stats.py`, seconds with
depth motion; "share" = fused / new raw depth frames over those seconds):

| run | build / setting | new depth/s | fused/s | share | job median | texture-frame stage | JPEG |
|---|---|---|---|---|---|---|---|
| baseline desk scan | 0f87e3b (step 2+3 merged) | 8.0 | 2.9 | 32 % | 306 ms | 151 ms | 78 ms |
| rate run | f64cf58, `dataset=documents`, `dataset_sync=1` | 5.8 | 2.0 | 30 % | 264 ms | 132 ms | 68 ms |
| rate run | f64cf58, external storage, sync writes | 7.7 | 4.8 | 56 % | 104 ms | 43 ms | 37 ms |
| rate run | f64cf58, internal `filesDir`, sync writes | 8.3 | 3.9 | 42 % | 159 ms | 42 ms | 36 ms |
| desk scan | f64cf58 (external, async writes) | 7.6 | 4.8 | 63 % | 95 ms | 5 ms | 50 ms (writer) |
| rate run | a1eb0ae (+ pending frame, shorter locks) | 7.9 | 6.8 | 81 % | 30 ms | 2 ms | 38 ms (writer) |
| **desk scan** | **21b5436 (final)** | **7.7** | **6.8** | **84 %** | **39 ms** | 3 ms | 38 ms (writer) |
| long scan, 2 min | 21b5436 | 7.5 | 6.8 | 85 % | 48 ms | 2 ms | 39 ms (writer) |

- Storage: a dataset file costs about 25 ms in Documents and under 1 ms in either app-specific
  location (point-cloud stage 30-36 ms -> 1 ms; texture-frame stage minus JPEG 64-73 ms -> 6 ms).
  External and internal app storage cost the same; the difference in their job totals is in the
  Tango3DR and merge stages (scene size and lock waits, not I/O). External storage is the default
  because `adb pull` can read it.
- The remaining job is almost only `Tango3DR_update` (33-41 ms median). The other 15 % of new depth
  frames are mostly ones that ARCore reports less than 100 ms after the last fused one (the
  `kMinFusedIntervalNs` throttle). 3DScanJob lines per scan: 184 (baseline, 73 s) -> 287 (final, 46 s).
- Writer queue: median 5 jobs (one frame), at most 10 of 16; the frame worker never waited for it long
  (texture-frame stage 2-5 ms).

Desk corner models (`tools/mesh_stats.py`, `mesh_stats.txt`; the merged scan is the debug build
from "step 2 + step 3 merged"):

| | merged 062511 (debug) | baseline 162110 | f64cf58 162432 | final 170946 | long 171954 |
|---|---|---|---|---|---|
| triangles | 28,625 | 32,365 | 30,325 | 37,601 | 109,396 |
| components (largest share) | 6 (92.0 %) | 1 (100 %) | 3 (97.2 %) | 4 (97.0 %) | 8 (96.0 %) |
| open-edge share | 7.32 % | 4.86 % | 4.98 % | 5.69 % | 3.60 % |
| area | 16.3 m² | 18.6 m² | 16.9 m² | 20.8 m² | 62.7 m² |
| texture `lap_var` / `grad_mean` | 395 / 2.68 | 347 / 2.62 | 381 / 2.46 | 351 / 2.24 | 475 / 3.11 |
| texture frames used | 66 of 69 | 167 of 184 | 227 of 251 | 274 of 287 | 634 of 680 |
| post-processing (texturing) | | 40 s | 61 s | 47 s | 141 s |

The final scan covered 12 % more area than the baseline; geometry and texture sharpness are in the
same range (no regression, no clear gain: more frames per area do not sharpen the four 2048 px atlases
on their own). Texturing time grows with the number of frames.

Rendering (`3DScanDraw` / `3DScanDepth` fps, scanning seconds):

| | median fps | 10th percentile | seconds >= 27 fps |
|---|---|---|---|
| baseline desk scan | 29.0 | 27.1 | 92 % |
| final desk scan | 29.2 | 27.1 | 91 % |
| long scan (206 blocks, 109k triangles) | 29.0 | 25.2 | 83 % |

The scan is drawn from GPU buffers (uploads only for changed blocks, e.g. 3 MB/s while blocks change,
0 otherwise). The dips in the long scan (12 seconds below 25 fps, each with one frame of 120-660 ms) come with the
higher fusion rate: each fused frame converts the CPU camera image on the GL thread (about 20 ms), now
6.8 times per second instead of 2.9. Moving that conversion off the GL thread is the next step for a
steady 30 fps.

Other checks:
- No crash, ANR or native error in any run.
- Threads while scanning: 90-91 (baseline) and 86-92 (step 4) flat, including a 2-minute scan; one more
  thread (`3dr-writer`); `3dr-worker` 8 as before. PSS 331-434 MB while scanning.
- Storage: the new scans appear in `Documents/3D Live Scanner/<name>.obj/`; the baseline model saved
  with the old build appears in the list of the new build; an older model (062511, 85,875 vertices)
  opens with its textures.
- Export through the UI: `20261206_170946.glb` (10.6 MB, 4 primitives, 37,601 triangles, 4 PNG
  textures) and `.ply` (1.0 MB, 20,288 vertices) in the model folder; `tools/check_export.py`: all
  checks pass, triangle count and bounding box equal to the OBJ. Khronos glTF validator
  (npm `gltf-validator` 2.0.0-dev.3.10, `validateBytes`) on this file and on the baseline model's
  `.glb`: 0 errors, 0 warnings, 0 infos, 0 hints (`export_ui/gltf_validator.json`,
  `export_check/gltf_validator.json`). Not opened in Blender here.
- A legacy `Documents/3D Live Scanner/dataset` created by another install cannot be deleted by this
  one (only its own files are visible to it); it stays hidden in the list.

#### Retest of the review fixes, 2026-12-06 17:56-18:09 (S20 FE, debug build cb895bc)

Evidence in `scans/20261206_step4_fixes/` (logcats per check; props cleared afterwards).

| check | forced with | result |
|---|---|---|
| texturing fails | `debug.scanner.fail texturize`, 20 s scan, Save | `ERROR debug.scanner.fail texturize`; untextured `20261206_175835.obj` saved and opened (32,568 vertices); scan kept as `20261206_175835.dataset` (274 files, 7 s to copy); "Texturing failed" + native error toasts |
| move into Documents fails | `debug.scanner.fail move`, two scans saved | nothing written to Documents (files moved so far moved back); both kept as `files/unsaved_20261206_180211` / `_180513`; "could not be saved" toast; retries while the failure was on failed and kept them |
| ... then the failure is off | prop cleared, app restarted | both saved on the first list refresh as `20261206_180211.obj` / `20261206_180513.obj` (textures included), the kept copies deleted |
| Documents not writable | `debug.scanner.fail documents`, + > scan | storage dialog instead of the camera; no dataset created |

No crash or ANR in any of them. Desktop check of an exported `.glb` (`20261206_170946.glb`): three.js r160
`GLTFLoader` in a browser loads it (4 meshes, 37,601 triangles, 4 textured `MeshBasicMaterial`s, i.e.
`KHR_materials_unlit` honoured, 3.94 x 2.54 x 3.98 m) and shows the textured desk corner
(`glb_threejs_view.jpg`, viewer page `glb_threejs_viewer.html`). Blender is not installed here.

### Step 5: optional AI depth after the scan (branch `claude/step5-ai-depth-c38317`)

"Enhance with AI depth" (Settings → Indoor/outdoor scanning → Scanning postprocess → AI depth, **off
by default**) rebuilds a saved scan from its dataset with Depth Anything V2 Small filling the gaps of
ARCore's depth, then textures it as usual. Live scanning is unchanged; with the switch off nothing of
it runs (no ML library is loaded). Models, conversion, benchmarks and licences: `tools/ml/README.md`.

How it works (`common/ml/ai_rebuild.cc`, called from `Main` before texturing through
`ml/AiDepth.enhance`): for every dataset frame, the model runs on `<n>.jpg` (518 × 294, LiteRT GPU,
FP16); its relative inverse depth is fitted (Huber IRLS, inverse depth) to the frame's confident
ARCore points (`<n>.pcl`, weight ≥ 128/255) and those of 2 frames on each side; a poor fit (< 300
samples, < 50 % within 5 %, or median error > 6 %) gives the frame no AI depth; a local correction
(median ARCore/AI ratio per 135 px cell) follows; AI points are added on the 90 × 160 raw-depth grid
only in cells without confident ARCore depth (dilated by one cell), within 20 cells of ARCore depth,
0.3–4 m, inside the fitted depth range, not at depth edges, with Tango3DR weight 0.3 (ARCore 0.5–1);
all frames are fused into a fresh Tango3DR context (like `Reconstruction::Undo`, which is untouched).
The ARCore-only model stays the input; if the AI step fails or Back is pressed during it, the
ARCore-only model is textured. Logcat: `adb logcat -s 3DScanAI` (per frame: inference ms, fit
scale/shift, samples/inliers, median error, AI points and why cells were skipped).

Model file: downloaded from the GitHub release (`ModelInfo.RELEASE_URL`,
`https://github.com/Zoryc/Parallax/releases/download/models-v1/`; SHA-256 checked) into `getFilesDir()/ml/`, or placed by hand:

```powershell
& $adb -s <serial> push da2s_518x294_fp32.tflite /sdcard/Android/data/io.github.zoryc.parallax/files/ml/
```

To compare AI off and on, process the same dataset twice: start a scan with "Capture a dataset", then
tap the `.dataset` in the file list → "Export as 3D model", once with the switch off and once on.
`tools/ml/compare_meshes.py off.obj on.obj --png out.png` shows where the models differ.

**Phone test, 2026-12-06, S20 FE, release builds** (`318078d` for the exports and the scan, `d4f7e99`
= `318078d` + the network-permission fix for the download UI; evidence in `scans/20261206_step5/`):

| | desk off | desk on | wall/thin off | wall/thin on |
|---|---|---|---|---|
| dataset | `20261206_175835` (67 frames) | same | `20261206_184630` (135 frames) | same |
| triangles | 10,644 | 12,642 (+19 %) | 35,783 | 41,419 (+16 %) |
| components (largest share) | 1 (100 %) | 4 (93.2 %) | 3 (94.4 %) | 3 (90.7 %) |
| open-edge share | 5.13 % | 6.61 % | 4.96 % | 5.37 % |
| non-manifold edges | 0 | 3 | 0 | 1 |
| area | 6.08 m² | 7.16 m² | 20.91 m² | 24.10 m² |
| area of "on" > 5 cm from "off" (new) / 1–5 cm / < 1 cm | | 1.21 / 1.09 / 4.86 m² | | 3.36 / 5.02 / 15.72 m² |
| area of "off" missing in "on" (> 5 cm) | | 0.27 m² | | 0.73 m² |
| texture `lap_var` / `grad_mean` | 270 / 2.25 | 222 / 1.79 (4th atlas nearly empty: 17); first three 290 / 2.29 | 459 / 2.89 | 486 / 2.92 |
| AI frames fitted / rejected | | 56 / 11 | | 124 / 11 |
| AI points / ARCore points | | 153,014 / 866,981 (18 %) | | 455,995 / 1,560,528 (29 %) |
| inference per frame (in the app) | | 250 ms mean (223–328) | | 242 ms mean |
| processing (AR session start → texturing done) | 25.4 s | 44.7 s (AI 24.5 s, texture 16.2 s) | 44.9 s | 79.9 s (AI 44.4 s, texture 28.2 s) |
| PSS during the AI step / texturing peak | | 371–386 MB / 1,037 MB | | 359–364 MB / 1,096 MB (off: 1,121 MB) |
| AP temperature during the AI step | | 36.1 → 39.7 °C | | 36.4 → 40.8 °C |

- The AI-on models cover more: holes in the wall/desk surfaces and their borders are filled
  (`compare_desk.png`, `compare_wall.png`), with a few more small pieces and slightly more open edges.
  The 1–5 cm band is probably the re-fused surface moving within one 2 cm voxel where AI points
  border ARCore points (not verified); whether any of it is a second, offset layer needs a look at the models
  (`desk_off/`, `desk_on/`, `wall_off/`, `wall_on/`).
- Texture sharpness is unchanged (same frames; the extra desk atlas holds the new geometry).
- Inference took about 240 ms per frame in these runs against 100 ms in the stand-alone benchmark.
  Cause (found in review, fixed in `d452a3e`): LiteRT used its OpenGL backend (`LITERT_OPENGL` in the
  tflite log) because apps targeting Android 12+ may load the vendor `libOpenCL.so` only when the
  manifest declares `<uses-native-library android:name="libOpenCL.so" android:required="false"/>`.
  With it (release `b6ddbbc`, wall dataset again): `LITERT_CL`, **101–102 ms median per frame**
  (96–104), AI step **31.1 s** instead of 44.4 s, same result (124 fits, 455,990 AI points).
- **AI off costs nothing:** with the switch off, no `3DScanAI` line and no LiteRT load in the
  log for a live scan (`20261206_184409`, 160 fused frames in 60 s: 28.8 fps, 7.4 new depth frames/s,
  2.6 fused frames/s, frame job median 294 ms, PSS 390–420 MB, threads 81–93; step 2+3 merged build:
  2.9 fused/s, 306 ms) or for the AI-off exports. "Initialized TensorFlow Lite runtime" in the app
  process comes from ARCore's own session creation (`session_create_implementation_shared.cc`) and is
  in every log back to the original 2022 release.
- Download UI (model hidden): switching AI depth on offers the 98 MB download; with the placeholder
  URL it fails, shows how to install the model by hand and the switch stays off; "AI depth model"
  shows "Not downloaded".
- Skipping the AI step (review fix `d452a3e`): during post-processing the file list is on screen;
  its Back and Cancel now stop only the AI step. Phone test: Back at frame 10 of 135 → "AI depth
  skipped" toast, `3DScanAI: AI depth rebuild: cancelled at frame 10`, then the ARCore-only model was
  textured and saved as usual (`logcat_back_skip.txt`).
- The intermediate `model_ai.obj`/`.mtl` and `model_ai.tmp.mtl` are deleted after texturing
  (checked on the phone: only `model.obj`/`.mtl` remain in the `.dataset` folder).
- No crash or ANR in any of these runs.

Found while testing (storage, step 4's area): `Documents/3D Live Scanner/dataset/` contained
`upload.scan.zip` from the original install (2026-12-04). Under scoped storage the app cannot rename
or delete a folder holding another install's file (MediaProvider: "Calling package doesn't have
write permission to rename one or more files"), so "Capture a dataset" did not save the `.dataset`
and the working folder was never cleared; it worked after the zip was moved out
(`Documents/3D Live Scanner/upload_20261204.scan.zip`). Step 4's move of the dataset to
app-specific storage avoids it.

### Steps 4 + 5 merged (branch `claude/merge-4-5-2a6021`)

Merge `7efd26b` (resolutions in its message), then `ac306ed` (the AI rebuild reads the dataset like
step 4's Undo: `ReadFrameInfo`, per-frame calibration, frames without pose skipped), `4d31920` (a frame
without `.pcl` gives an empty cloud, reported, left out of Undo and the AI rebuild), `c4b97b1` (the
progress event under a lock), `0474eae` + `714fe78` (Exporter: an overwritten model is set aside and
restored if the save fails). Build: debug and release, 16 KB check 11/11 per APK, `lintDebug` 0 errors /
221 warnings. The Exporter overwrite paths were checked on the JVM with stubs (failing and succeeding
overwrite of an `.obj` with textures, a `.ply`, an untextured model with the same `model.mtl`, and an
old model folder).

#### Phone test, 2026-12-06 20:11 - 2026-12-07 21:14 (S20 FE, evidence in `scans/20261206_merged45/`)

Release `0474eae` for check 1, release `714fe78` for checks 2, 3, 5, 6, 7, debug `714fe78` for
check 4 (the two builds differ only in `Exporter.java`). The AI model was put at the download location
`getFilesDir()/ml/` (SHA-256 `63fcd214...`), as the app's data had been cleared at 20:01 (see check 6).

| check | result |
|---|---|
| 1. live desk scan, AI depth off (`logcat_check1_ai_off.txt`) | 48 s moving: new depth 5.7/s, fused 4.3/s, **share 82 %** (step 4: 84 %), job median 46 ms; fps median 29.7, p10 27.3, 91 % of seconds >= 27 (step 4: 29.2 / 27.1 / 91 %); threads 89-92 flat (8 `3dr-worker`); no `3DScanAI` or LiteRT line. ARCore delivered fewer new depth frames in this run (5.7/s over the moving seconds; 7.7/s in step 4's run and in check 2 of this build), so fused/s is lower; the share of new frames fused is the pipeline's own measure |
| 2. desk scan saved with AI depth on (`logcat_check2_ai_on.txt`) | live: new 7.7/s, fused 6.8/s, share 80 %, 29.2 fps; AI step: `LITERT_CL` (709/709 nodes), model from `files/ml/`, 146 frames, 105 fitted, **103 ms median inference** (101-142), 28.6 s; texturing 30 s, OK; live dataset empty afterwards (no `model_ai.*`) |
| 3. Back during the AI step (`logcat_check3_back.txt`) | "AI depth skipped" toast, "cancelled at frame 11", the ARCore-only `model.obj` textured (140 of 145 frames) and saved: 30,365 triangles, 1 component |
| 4. debug, `debug.scanner.fail texturize`, AI on (`logcat_check4_texturize_fail.txt`) | AI step ran (84 frames, 125 ms/frame), then `ERROR debug.scanner.fail texturize`: untextured ARCore-only model `20261207_211209.obj` saved and opened (88,440 vertices), scan kept as `20261207_211209.dataset` (no `model_ai.*` in it), failure toasts; property cleared afterwards |
| 5. "Export as 3D model" on a new `.dataset` (`logcat_check5_dataset.txt`) | AI on: 193 frames, 154 fitted, 109 ms/frame, `LITERT_CL`, 50.3 s, textured; then AI off on the same dataset, textured; no `model_ai.*` left in the dataset folder |
| 6. old models | models saved after 20:01 open (`20261206_201518`, 90,765 vertices); models from before 20:01 (`170946`, `185213`, `20261204_011117`) load 0 vertices and show the "Android bug" dialog. Cause: the app's data was cleared in Settings → App info at 20:01:28 (`ActivityManager: ... clearApplicationUserData`, before this test touched the phone); afterwards scoped storage no longer lists the app's older `.obj`/`.mtl` files to it (the "other install" limit listed under step 4). Not caused by the merge; not verifiable as asked on this phone |
| 7. Share → `.glb` / `.ply` (`check7_export/`) | `20261206_201518.glb` (30,255 triangles, 4 materials, 4 PNG 2048², 11.4 MB) and `.ply` (16,241 vertices) written next to the model; `tools/check_export.py`: all checks pass, counts and bbox equal to the OBJ |

AI off vs on on the same dataset (check 5, `mesh_stats_check5_off_on.txt`, `compare_check5_off_on.txt`):

| | AI off `203248` | AI on `203132` |
|---|---|---|
| triangles | 33,676 | 41,701 (+24 %) |
| area | 18.9 m² | 23.8 m² (+26 %) |
| components (largest share) | 3 (96.7 %) | 7 (86.3 %) |
| open-edge share | 4.3 % | 5.4 % |
| texture `lap_var` | 423 | 469 |

12.9 m² of the AI model lies within 1 cm of the AI-off model, 5.3 m² 1-5 cm from it (the offset band
noted in step 5), 5.5 m² is new. Checks 1 and 2 are separate scans with different ARCore origins, so
`compare_meshes.py` does not apply to them (`mesh_stats_check1_check2.txt` only).

No crash, ANR or app native error other than the forced one. At the end AI depth is switched off
(`pref_ai_depth=false`, read back with the debug build) and release `714fe78` is installed.

#### Review fixes 2: interrupted save, retest 2026-12-07 22:39-22:44 (S20 FE)

Commits `99f8ea8` (an interrupted save resumes: already-moved resources kept, the `.mtl` read from
Documents, the keep-dataset flag and the target name kept until `Service.reset`, Back ignored while
saving, `.replaced` leftovers recovered at list refresh), `0b1bda0` (late Back skips the AI model;
Poisson `.ply` leftovers deleted), `2ba663e` (`HasPointCloud` needs the 4-byte header), `c707c3b`
(`debug.scanner.fail killexport`). Build: debug + release, 16 KB 11/11 per APK, lint 0 errors / 221
warnings. JVM check of `Exporter.export` / `recoverBackups`: 8 cases pass (interrupted export with the
`.mtl` and one texture already moved; partial `.obj` of the same name; backup restore/remove).

Phone: the replay bench's debug build (branch `claude/replay-bench-25860a` at `699b609`, which contains
these commits) replayed `desk.mp4` unattended; the bench's run state was removed when the playback
ended, so the save went the normal way into Documents. Evidence in
`scans/20261206_merged45/retest_killexport/`.

| run | forced with | result |
|---|---|---|
| A | `killexport` | killed after `.mtl` + 2 textures; Android restarted the app, the prop still set: the resumed save kept those 3 ("already saved (interrupted export)"), moved the other 2 textures and the `.obj`, killed again; third start: "was saved before the app was stopped; finishing the rest". `20261207_224150.obj` + `.mtl` + `.mtl.png` + all 4 textures in Documents, opened (116,205 vertices; 38,735 triangles, 4 textures 2048² readable) |
| B | `texturize killexport` | texturing failed; killed after `model.mtl`, then after the `.obj`; third start finished the rest: untextured `20261207_224339.obj` opened (110,250 vertices) and the scan kept as `20261207_224339.dataset` (167 frames) - the keep-dataset flag and the name survived two kills |

Back during the move was not forced on the phone (the move takes under a second); `FileManager` shows
"Saving the model…" instead of exiting while `sSaving` is set. Afterwards: prop cleared, AI depth off,
no bench state left.

### Parallax: Settings → Import scans from another folder (review fixes, 2026-12-08)

What is imported is decided in `ui/ScanImport.java` (no Android code), the copy runs in the foreground
service `ui/ImportService.java` (dataSync, progress and Cancel in the notification), and
`ui/ScanImporter.java` does the folder picker, the persisted read permission, the "one import at a time"
guard and refuses Parallax's own folder. Models are copied into `.import-N.importing` at the top of
`Documents/Parallax` and renamed into place when complete; FileAdapter/FolderAdapter hide dot-names,
and FileManager removes `.*.importing` leftovers at list refresh while no import runs.

JVM check of `ScanImport` (`tools/import_check/ScanImportCheck.java`, java.io folders standing in for
SAF, shuffled listing order), against the classes of a debug build:

```powershell
$jdk = (Get-ChildItem "$env:LOCALAPPDATA\Android\jdk" -Directory | Select-Object -First 1).FullName + "\bin"
$classes = "scanner\app\build\intermediates\javac\debug\compileDebugJavaWithJavac\classes"
& "$jdk\javac.exe" -d build\import_check -cp $classes tools\import_check\ScanImportCheck.java
& "$jdk\java.exe" -cp "build\import_check;$classes;$env:LOCALAPPDATA\Android\Sdk\platforms\android-35\android.jar" ScanImportCheck
```

2026-12-08: 17/17 pass. Folder models and datasets copied whole; a loose `.obj` goes into `name.obj/`
with its `.mtl`, `.mtl.png` and textures (read from the `.obj`/`.mtl`); a loose `.ply` into
`name.ply/`; models in user folders (`Rooms/r.obj`, `Rooms/Nested/deep.ply`) keep the structure,
folders without models are not created; orphan `.mtl`/textures, `.glb`, `.txt`, `position.txt` and
hidden entries are not imported; an existing model is skipped and not changed; a second run skips
all 8; a forced read failure of one texture fails only that model and leaves no temporary folder;
Cancel during the 3rd model stops with 2 imported and no temporary folder; `sweep` removes old
leftovers. Not yet tested on the phone (folder picker, permission after leaving Settings, the
notification and Cancel, the list refresh).
