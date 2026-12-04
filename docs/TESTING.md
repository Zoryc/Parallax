# Testing 3DLiveScanner on the Android emulator (Windows)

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
| JDK | Temurin 17 (Gradle 8.0 + AGP 8.1.1 do not run on JDK 21+; Android Studio ships JDK 25) | `%LOCALAPPDATA%\Android\jdk\jdk-17*` |
| SDK platform | `platforms;android-33` | `%LOCALAPPDATA%\Android\Sdk` |
| Build tools | `build-tools;33.0.1` (AGP 8.1.1 default) | 〃 |
| NDK | `ndk;25.1.8937393` (AGP 8.1.1 default; the app uses ndk-build, so no CMake) | 〃 |
| System image | `system-images;android-33;google_apis_playstore;x86_64` | 〃 |
| ARCore | `Google_Play_Services_for_AR_1.57.0_x86_for_emulator.apk` from the official [arcore-android-sdk releases](https://github.com/google-ar/arcore-android-sdk/releases) | `%LOCALAPPDATA%\Android\3dscanner-cache` |

AVD `arcore_pixel6_api33`: Pixel 6, Android 13 Google Play x86_64, back camera `virtualscene`,
host GPU, 4 GB RAM, 8 GB data partition. This follows
<https://developers.google.com/ar/develop/java/emulator>.

Hardware acceleration: the emulator needs WHPX (Windows Hypervisor Platform) or AEHD.
`emulator -accel-check` must report `usable`. `setup.ps1` prints the result.

## Using the virtual scene

In the emulator window, hold **Alt** (or **Option**) and use **W A S D Q E** plus the mouse to move the
virtual camera through the scene. Extended controls (`...`) → *Camera* lets you swap the
wall/table images.

## Limits of emulator testing

- **No real depth.** The VirtualScene camera renders a synthetic room. ARCore's depth-from-motion
  runs on those rendered frames, so its quality says little about a real phone camera.
  The target phones have no LiDAR/ToF, so depth-from-motion (`AR_DEPTH_MODE_AUTOMATIC` / `ALWAYS_ENABLED`) is
  the path that matters. The emulator can only show that the code path runs, not how well it reconstructs.
- **Performance is not representative.** The emulator is x86_64 on a desktop CPU/GPU.
  See the ABI note below. Frame rate, thermal throttling and memory pressure all differ from a phone.
- **ARM-only native code.** See "Results / known issues" below.
- Motion sensors are simulated, and the IMU noise and camera rolling shutter of real phones are absent.

## Results / known issues

(filled in from the last verified run, see below)
