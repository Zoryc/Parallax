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

## Distribution: GitHub APKs only (no Play Store)

The app is shipped as an APK on GitHub releases, and users sideload it. Test it the same way:
`run.ps1` installs with `adb install -r -g <apk>`, which is the same path a user's
"install unknown app" takes, minus the confirmation dialog.

Because there is no Play Store listing, nothing installs **Google Play Services for AR** for the user automatically.
The app declares `com.google.ar.core` as `optional` and calls
`ArCoreApk.requestInstall()`, which opens the Play Store page for ARCore. On a phone without
Play Store access, that request fails. Cases to test on the emulator:

| Case | How to set it up | Expected |
|---|---|---|
| ARCore present | default `run.ps1` (installs the 1.57.0 emulator APK) | camera feed + scanning UI |
| ARCore missing | `adb -s <emulator> uninstall com.google.ar.core`, then `run.ps1 -SkipBuild` | install prompt / clear message, no crash |
| ARCore too old | install an older `Google_Play_Services_for_AR_*_x86_for_emulator.apk` with `adb install -r -d` | update prompt, no crash |

`run.ps1` reinstalls ARCore when it is missing, so for the "missing" case uninstall it *after*
`run.ps1` has installed the app, then relaunch with
`adb -s <emulator> shell am start -n com.lvonasek.arcore3dscanner/.ui.Initializator`.

### Building APKs locally

```powershell
cd scanner
$env:JAVA_HOME = (Get-ChildItem "$env:LOCALAPPDATA\Android\jdk" -Directory -Filter 'jdk-17*')[0].FullName
.\gradlew.bat assembleDebug     # app\build\outputs\apk\debug\app-debug.apk (debug-keystore signed)
.\gradlew.bat assembleRelease   # app\build\outputs\apk\release\app-release-unsigned.apk (R8-minified)
```

There is no `signingConfig` in the project, so the release APK is **unsigned**. Android won't install it until
it is signed. For a local, release-like test, sign it with the debug keystore that Android tooling
creates in `%USERPROFILE%\.android\debug.keystore`:

```powershell
$bt = "$env:LOCALAPPDATA\Android\Sdk\build-tools\33.0.1"
& "$bt\zipalign.exe" -f -p 4 app\build\outputs\apk\release\app-release-unsigned.apk app-release-aligned.apk
& "$bt\apksigner.bat" sign --ks "$env:USERPROFILE\.android\debug.keystore" --ks-pass pass:android --ks-key-alias androiddebugkey --out app-release-debugsigned.apk app-release-aligned.apk
```

For real GitHub releases, keep a private release keystore **outside the repo**. In CI,
inject it as a base64 secret plus passwords and sign with `apksigner` in a release-only job.
Keep the same key for every release, because Android refuses updates signed with a different key.
No keys are committed here, and the CI draft does not use any secrets.

### CI draft

`.github/workflows/build.yml` builds the debug APK on every push or PR and uploads it as the
`3dscanner-debug-apk` artifact. It uses JDK 17 and the same NDK, platform and build-tools as above, and needs no secrets.
It hasn't run on GitHub yet because nothing has been pushed.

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
