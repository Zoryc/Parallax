# 3DLiveScanner: code review and on-device scanning research

Repository reviewed: [lvonasek/3DLiveScanner](https://github.com/lvonasek/3DLiveScanner), branch `main`, HEAD `ea057de` (cloned at the root of this folder). Review date: 2026-12-04.

This is an analysis only. No source file was changed. Every `path:line` reference points at the file as it is at `ea057de`. Every external claim has a link. Claims I could not confirm from a primary source are marked **UNVERIFIED**.

**Target constraints** (these were added after the first draft and apply throughout the report):

1. **Camera-only phones.** The phones have **no LiDAR and no ToF depth sensor**, only an RGB camera and an IMU. ToF and Camera2 `DEPTH16` paths are out of scope. Code that assumes or favours ToF is flagged in section 3.6.
2. **On-phone processing only.** Nothing runs on a PC or in the cloud.
3. **Distribution through GitHub only.** The app ships as sideloaded APKs from GitHub, not through the Play Store. Play-only services and Play's target-SDK policy don't apply. The consequences are in section 7.

Section 6 assesses the languages and tech stack.

How the evidence was gathered:

- I read the native pipeline files in full: `scanner/app/src/main/jni/app.cc`, `common/thread/reconstr.cc`, `common/tango/scan.cc`, `common/tango/retango.cc`, `common/tango/texturize.cc`, `common/arcore/arcore.cc`, `arengine.cc`, `service.cc`, `camera.cc`, `common/data/dataset.cc`, `image.cc` and `gl/renderer.cc`. I read the build files and the manifest, and searched the Java side for specific questions.
- I checked ELF alignment of the bundled `.so` files with a small parser of my own, which reads the `p_align` of each `PT_LOAD` segment.
- Forks, compares, issues and releases came from the GitHub REST API through `gh` on 2026-12-04.
- The project was **not built locally**. This machine has an Android SDK (build-tools 36, platforms 37) but no NDK and no JDK on `PATH`, and installing them was out of scope. Build-compatibility statements therefore come from the version pins and from forks whose CI builds the project.

---

## 1. Executive summary

**What the app is.** 3DLiveScanner is an Android app for real-time 3D scanning. It takes depth from ARCore (Depth API, or a ToF sensor through ARCore) or from Huawei AR Engine, along with the AR pose. It converts each depth frame into a world-space point cloud (`common/arcore/arcore.cc`, `common/arcore/arengine.cc`) and fuses it into a voxel grid. It then meshes and textures the result.

**The most important architectural fact.** The fusion, meshing and texturing are **not in this repository**. They live in Google's closed-source, archived Tango 3D Reconstruction binary, `third_party/tango_3d_reconstruction/lib/*/libtango_3d_reconstruction.so` (17.9 MB for arm64). It is linked at `scanner/app/src/main/jni/Android.mk:8` and listed as closed source in `third_party/README.md:11`. Upstream is [googlearchive/tango-examples-c](https://github.com/googlearchive/tango-examples-c), archived and last pushed in March 2018. So the core reconstruction algorithm cannot be tuned, profiled, ported to the GPU or extended with loop closure. Most quality ceilings come from this, not from the code you can see.

**Top 5 findings** (details and fixes in section 3):

1. **Closed, frozen reconstruction core** (Tango3DR). There is no way to improve the TSDF, meshing or texturing, or add loop closure, without replacing it. Fork [CalculatedCausality/3DLiveScanner](https://github.com/CalculatedCausality/3DLiveScanner) attempted an open replacement. Its own notes say it is "not accepted for live scan quality" yet.
2. **Toolchain and SDKs are out of date for 2026.** The app uses ARCore SDK 1.31.0 (`scanner/app/build.gradle:51-52`); the latest is [1.57.0, released 2026-10-16](https://github.com/google-ar/arcore-android-sdk/releases/tag/1.57.0). It targets SDK 33 (`scanner/app/build.gradle:12`). The bundled `arcore/jni/arm64-v8a/libarcore_sdk_c.so` and `libarcore_sdk_jni.so` have **4 KB `PT_LOAD` alignment** (`p_align=4096`, verified). That breaks on devices that use [16 KB memory pages](https://developer.android.com/guide/practices/page-sizes). This is a runtime problem, not only a Play Store policy, so it still matters for GitHub-only distribution. The Tango and AR Engine `.so` files are 64 KB-aligned, which is acceptable.
3. **Texture quality is capped by how colour frames are captured.** Each frame's colour image is the camera texture re-rendered into an off-screen buffer at 360×640 by default, or 1080×1920 in "full HD" mode (`common/arcore/service.cc:55-61`, `common/arcore/service.cc:124-140`). It is read back synchronously with `glReadPixels` (`common/gl/renderer.cc:107-115`) and saved as JPEG at quality 85 (`common/data/image.cc:5`, `common/tango/texturize.cc:23`). This is a display-cropped, screen-resolution image, not the camera image.
4. **The camera-only depth path is the weakest-engineered one.** That is a problem because the target phones only have that path.
   - Stale depth reprojections are fused: on non-ToF devices the depth image is re-integrated every frame, and the timestamp check runs only for ToF (`common/arcore/arcore.cc:645`).
   - Depth is dropped when there are no feature points (`common/arcore/arcore.cc:590`).
   - Vertical hole filling never runs (`common/arcore/arcore.cc:708`).
   - The heuristic densifier is enabled only for Huawei SfM, never for Google SfM (`scanner/app/src/main/java/com/lvonasek/arcore3dscanner/main/Main.java:157`). ARCore's own header says raw depth updates about 10 times per second, and that the frames in between are reprojections of old data (`arcore/include/arcore_c_api.h:4046-4057`). This wastes CPU and over-weights stale data.
5. **Thread and lifetime bugs in the reconstruction loop.**
   - A `std::mutex` is locked on the GL thread (`scanner/app/src/main/jni/app.cc:142`) and unlocked on worker threads (`common/thread/reconstr.cc:18,146,169,203`). That is undefined behaviour.
   - A new pthread is created for every frame (`common/thread/reconstr.cc:430-443`).
   - The pose-correction thread detaches the wrong thread id (`common/thread/reconstr.cc:33-34,131-132`), so it leaks one thread per pose-corrected frame.
   - Any error from the Tango library calls `exit(EXIT_SUCCESS)` (for example `common/tango/scan.cc:41`, `common/thread/reconstr.cc:366`), which silently kills the app.

**Top 3 recommended on-device approaches for camera-only phones** (section 4):

1. **Fix the capture front end first** (quick wins). Use full-resolution CPU camera images and intrinsics from ARCore. Use 16-bit or metric *raw* depth from motion with a confidence filter, fuse only fresh depth frames, and upgrade to a current ARCore SDK. This needs no new ML and no new dependencies, and it is where camera-only quality is lost today.
2. **Combine ARCore depth from motion with a small learned depth model** (medium).
   - Run Depth Anything V2-Small (Apache-2.0) through LiteRT with GPU or NPU acceleration on keyframes.
   - Fit its scale and shift to the confident ARCore raw-depth pixels.
   - Use it only where raw depth is missing or low-confidence: white walls, thin objects, and areas the camera has barely moved past.
   - Later, add multi-view stereo over ARCore-posed keyframes on the GPU (section 4.4b). It gives metric depth without a learned prior.
3. **Replace Tango3DR with an open, voxel-hashed TSDF and marching-cubes core** (medium to large).
   - Weight samples by confidence and distance, so it tolerates the noisier camera-only depth.
   - Keep colour per voxel and run integration with GLES 3.1 compute.
   - Add a final colour-map or texture-atlas step.

   This removes the quality ceiling and fixes 16 KB compatibility for good. On-device Gaussian splatting stays an optional "photoreal" export for flagship phones (section 4.7).

**Findings from the later camera-only, language and distribution passes** (sections 3.6, 6 and 7):

- On a camera-only phone the app runs its least-polished path (section 3.6). It also falls back to sparse feature points on phones without ARCore Depth (T4).
- Detecting "no Play Store" as "use Huawei" breaks sideloaded installs (T5).
- Bundled **libpng 1.6.15** is affected by CVE-2015-8126 through a call the app actually makes (`common/data/image.cc:592`).
- The bundled delaunay code's upstream switched from MIT to **GPLv3** in 2020, so it must be pinned to the MIT-era copy, with its notice, or replaced.
- Language choices are basically right: C++ for the core and Java/Kotlin for the UI. But the dialects are old (C++11, Java 8, GLES 2, ndk-build). Modernise them in place; don't rewrite in Rust or Compose.

**Most interesting forks** (section 5):

- **[CalculatedCausality](https://github.com/CalculatedCausality/3DLiveScanner)**, 46 commits ahead. It adds an open reconstruction core meant to replace Tango3DR (experimental, self-reported as not yet at quality parity), 16 KB layout tooling, an ARCore 1.56 / NDK r28 "modern" variant, and Pixel TPU depth experiments.
- **[RoellinRacing](https://github.com/RoellinRacing/3DLiveScanner)**, 20 commits ahead. It moves to ARCore 1.54.0 and targetSdk 35, adds CI, and has a depth-cleaning commit ([`efea274`](https://github.com/RoellinRacing/3DLiveScanner/commit/efea274)) that adds stride-aware reads, a median-based outlier and hole filter, stale-frame rejection, and stops mixing sparse feature points into dense depth.
- **[phodina](https://github.com/phodina/3DLiveScanner)**, 29 commits ahead. It is the cleanest modernisation of the build and permissions (AGP 8.2.2, Gradle 8.4, CI, runtime permissions).
- **[cnd0124-bot](https://github.com/cnd0124-bot/3DLiveScanner)**, 23 commits ahead. It removes the 10-second frame drop, enables a 16-bit raw-to-smoothed depth cascade, and adds DXF export.

---

## 2. Architecture overview

### 2.1 Modules

| Module | What it is | Build |
|---|---|---|
| `scanner/` | The main app, `com.lvonasek.arcore3dscanner`, version 220022 (`scanner/app/src/main/AndroidManifest.xml:4-5`). Java UI in `scanner/app/src/main/java/...`, JNI entry points in `scanner/app/src/main/jni/app.cc` | Gradle with AGP 8.1.1 (`scanner/build.gradle:12`), Gradle 8.0 (`scanner/gradle/wrapper/gradle-wrapper.properties:4`). Native code via **ndk-build** (`scanner/app/build.gradle:23-27`, `scanner/app/src/main/jni/Android.mk`) with `APP_STL c++_shared`, `-std=c++11` (`scanner/app/src/main/jni/Application.mk:1-2`). arm64-v8a only (`scanner/app/build.gradle:15-17`) |
| `arcore/` | Prebuilt ARCore C API header (`arcore/include/arcore_c_api.h`) and `libarcore_sdk_c.so`. The `.so` files are re-extracted from the `com.google.ar:core:1.31.0` AAR at build time by `extractNativeLibraries` (`scanner/app/build.gradle:61-79`) | `PREBUILT_SHARED_LIBRARY` (`arcore/Android.mk:18-27`) |
| `arengine/` | Huawei AR Engine NDK header (`arengine/include/huawei_arengine_interface.h`) and `libhuawei_arengine_ndk.so`. The Java SDK is `com.huawei.hms:arenginesdk:3.5.0.1` (`scanner/app/build.gradle:53`) | `PREBUILT_SHARED_LIBRARY` (`arengine/Android.mk:18-27`) |
| `common/` | Shared C++ and Java. `arcore/` holds the AR back ends and depth-to-point conversion. `thread/` holds the reconstruction thread and scene. `tango/` wraps Tango3DR (`scan.cc`, `texturize.cc`) and the heuristic depth densifier (`retango.cc`). `data/` holds dataset I/O, images, meshes and OBJ/PLY. `postproc/` holds Poisson, the "optimizer" and a custom texture frame selector. `exporter/` holds floor plan, CSV poses and PLY. `editor/` holds mesh selection and editing. `gl/` holds the GLES2 renderer. Java helpers live in `common/ar`, `common/record` and `common/utils` and are added as source dirs (`scanner/app/build.gradle:40-44`) | Compiled into `lib3dscanner.so` (`scanner/app/src/main/jni/Android.mk:6-47`) |
| `third_party/` | glm, delaunay (header-only), libjpeg-turbo and libpng (built from source), OpenCV 4.5.1 static libs (`third_party/README.md:6`; 320 MB committed for two ABIs), PoissonRecon (MIT), and the closed **Tango3DR** binary | `third_party/*/Android.mk` |
| `night_vision/` | A separate ToF viewer app. AGP 4.1.2 with `jcenter()` (`night_vision/build.gradle:5-9,16-19`), Gradle 6.5, ARCore 1.23 (`night_vision/app/build.gradle:26`) | Gradle, Java only |
| `dataset_extractor/`, `dataset_viewer/` | Linux desktop tools that read a captured dataset and export or view it (`dataset_extractor/CMakeLists.txt`, `dataset_viewer/CMakeLists.txt`) | CMake |

### 2.2 Runtime data flow (live scan)

```
Java Main (GLSurfaceView)  --JNI-->  oc::App::OnDrawFrame        app.cc:70
   ARCoreService::Process  -> ArSession_update (BLOCKING)       arcore.cc:143-168, arcore.cc:35
   anchors / "zero" anchor re-referencing of view matrix       arcore.cc:158, 342-357, 377-463
   if binder_mutex_.try_lock():                                 app.cc:142
      frame_image  = GL re-render of camera + glReadPixels     app.cc:151, service.cc:124-140
      frame_points = depth image -> world points               app.cc:170, arcore.cc:563-828
      [optional] pose correction: render model, ORB match      app.cc:180-234, reconstr.cc:22-134
      Start(RECONSTRUCTION) -> new pthread                      reconstr.cc:430-443
ProcessReconstruction (worker thread)                           reconstr.cc:136-206
   Retango::ADD (world->camera points, + heuristics)            retango.cc:132-151
   Tango3DR_updateFromPointCloud (closed source TSDF)          scan.cc:197-224
   Tango3DR_extractMeshSegment per updated grid cell           scan.cc:213-223
   write frame JPEG/.mat/.tms/state/.pcl/.bin preview          texturize.cc:15-36, reconstr.cc:175-190
   scan.Merge() -> meshes rendered per frame by GL thread      scan.cc:105-118, app.cc:346-372
Save / post-process (Java Service thread)                       app.cc:507-673
   Tango3DR texturing (CPU backend), optional Poisson          texturize.cc:142-262, poisson.cc:8-40
```

### 2.3 Back ends and modes

`ARCoreService::Mode` (`common/arcore/service.h:14-21`) has six modes: Google SfM, ToF and face, and Huawei SfM, ToF and face.

- ARCore sessions use fixed focus, no plane finding, blocking update, and depth mode `RAW_DEPTH_ONLY` with a ToF sensor or `ALWAYS_ENABLED` without one (`common/arcore/arcore.cc:21-36`).
- AR Engine uses autofocus, performance-first power mode, and `HWAR_ENABLE_DEPTH` for ToF (`common/arcore/arengine.cc:29-52`).

### 2.4 Export formats

- ASCII OBJ with MTL and ASCII PLY (`common/data/file3d.cc:515-608`).
- A point-cloud "PCL" text format.
- Floor-plan PNG (`common/exporter/floorpln.cc`).
- CSV camera poses (`scanner/app/src/main/jni/app.cc:546-547`).

There is no binary PLY, glTF/GLB, USDZ or E57.

---

## 3. Code review findings (ranked by impact)

Severity scale: **Critical** limits scan quality or app viability. **High** is a likely crash, data loss or a large quality or performance loss. **Medium** is a real bug with limited reach. **Low** is hygiene.

### 3.1 Architecture, SDKs and build

**A1. Critical: the reconstruction core is a closed, archived binary.**
- *Where:* `scanner/app/src/main/jni/Android.mk:8` (links `tango_3d_reconstruction`), `third_party/tango_3d_reconstruction/Android.mk:19-26`, `third_party/README.md:9-11`. Configuration is limited to the keys set at `common/tango/scan.cc:148-183`: resolution, min/max depth, colour, space clearing, parallel integration, `min_num_vertices`. Texturing is the Tango3DR CPU backend with simplification and atlas size only (`common/tango/texturize.cc:244-262`).
- *Impact:* You cannot change voxel weighting, use depth confidence as weights, run integration on the GPU, add loop closure or pose-graph correction, or improve the texture-atlas algorithm. The `.so` comes from 2018 (Tango was archived; [googlearchive/tango-examples-c](https://github.com/googlearchive/tango-examples-c) was last pushed 2018-03-01). Its exact licence terms for redistribution are **UNVERIFIED**: the README says "Apache License v2", but the repository's licence covers the examples, not necessarily the binary.
- *Fix:* Replace it behind the existing adapter API (`Tango3DR_*` calls are concentrated in `common/tango/scan.cc`, `common/tango/texturize.cc` and `common/thread/reconstr.cc`) with an open voxel-hashing TSDF plus marching cubes and a texture-atlas step (section 4.5). The CalculatedCausality fork shows the adapter approach works (section 5).

**A2. Critical: ARCore 1.31, targetSdk 33 and 16 KB pages.**
- *Where:*
  - `scanner/app/build.gradle:51-52` pins `com.google.ar:core:1.31.0`. The latest release is [1.57.0 (2026-10-16)](https://github.com/google-ar/arcore-android-sdk/releases/tag/1.57.0).
  - `scanner/app/build.gradle:7,12` set `compileSdk 33` / `targetSdk 33`.
  - `scanner/app/build.gradle:53` pins Huawei `arenginesdk:3.5.0.1`.
  - The bundled `arcore/jni/arm64-v8a/libarcore_sdk_c.so` and `libarcore_sdk_jni.so` have `PT_LOAD p_align = 4096`. The Tango and AR Engine `.so` files are `65536`. I checked this by parsing the ELF program headers.
- *Impact:*
  - **GitHub-only distribution:** the Play Store target-API policy ([Play Console Help](https://support.google.com/googleplay/android-developer/answer/11926878?hl=en)) does **not** apply. Two platform rules still do:
    - Android 15 refuses to install apps that target an API level below 24 ([Android 15 behaviour changes](https://developer.android.com/about/versions/15/behavior-changes-all)). targetSdk 33 is fine for now.
    - Devices with [16 KB memory pages](https://developer.android.com/guide/practices/page-sizes) cannot load native libraries whose segments are aligned to 4 KB, whatever the store. Android 16 added a compatibility mode for some 4 KB apps, but Google recommends migrating.
  - So a 4 KB-aligned `libarcore_sdk_c.so` is a runtime risk on 16 KB-page devices. RoellinRacing's `useLegacyPackaging` workaround only fixes zip alignment; it does not fix ELF segment alignment (see their `scanner/app/build.gradle`, quoted in section 5).
- *Fix:*
  - Move to the latest ARCore and re-check alignment with the same ELF check. I did not verify which ARCore version first ships 16 KB-aligned libraries. CalculatedCausality reports a passing `zipalign -c -P 16` check with ARCore 1.56.0 and NDK r28c (section 5).
  - Pin `ndkVersion` to r28 or later and move to AGP ≥ 8.5.1, which gives 16 KB alignment by default.
  - For targetSdk, see section 7.5. In short, use 35: it is current enough for behaviour and permissions and has no store constraint.

**A3. High: obsolete build stack and committed machine-local files.**
- *Where:*
  - `scanner/build.gradle:12` (AGP 8.1.1) and `scanner/gradle/wrapper/gradle-wrapper.properties:4` (Gradle 8.0). `ndkVersion` is not pinned anywhere in `scanner/app/build.gradle`.
  - Java 8 source level (`scanner/app/build.gradle:35-38`), C++11 (`scanner/app/src/main/jni/Application.mk:2`), `enableJetifier` (`scanner/gradle.properties:3`).
  - `scanner/local.properties` is **tracked in git** despite `.gitignore:13` and hard-codes `sdk.dir=/opt/AndroidSDK` (`scanner/local.properties:8`).
  - `extractNativeLibraries` rewrites files under the tracked `arcore/jni` directory on every native build (`scanner/app/build.gradle:61-79`).
  - `night_vision` still uses AGP 4.1.2 and `jcenter()` (`night_vision/build.gradle:6,9,18`).
- *Impact:* The app needs JDK 17 and an exact NDK chosen by AGP's default. Builds are not reproducible. A clean clone fails on Windows or macOS until `local.properties` is removed. The phodina, Super12138 and RoellinRacing forks all had to add CI and fix Gradle (section 5).
- *Fix:*
  - Remove `scanner/local.properties` from git.
  - Pin `ndkVersion`; move to CMake (`externalNativeBuild { cmake }`) or keep ndk-build with an r28+ NDK.
  - Use C++17, Java 17 and a version catalog.
  - Make ARCore `.so` extraction write to `build/`, not the source tree.
  - Drop or modernise `night_vision`.

**A4. High: the reconstruction post-processing service can be killed in the background.**
- *Where:* `scanner/app/src/main/java/com/lvonasek/arcore3dscanner/ui/Service.java:56-60` returns `START_STICKY` but never calls `startForeground`, and the service is declared without a `foregroundServiceType` (`scanner/app/src/main/AndroidManifest.xml:77`). Work runs on a bare `new Thread` (`scanner/app/src/main/java/com/lvonasek/arcore3dscanner/ui/Service.java:53`). It ends with `System.exit(0)` (`scanner/app/src/main/java/com/lvonasek/arcore3dscanner/ui/Service.java:76`, `scanner/app/src/main/java/com/lvonasek/arcore3dscanner/ui/Service.java:86`).
- *Impact:* Texturing and Poisson can take minutes. Background-started services are stopped by the system soon after the app leaves the foreground (the Android 8+ background execution limits; **UNVERIFIED** exact timing). `System.exit` is used to reset the native singleton (`static oc::App app`, `scanner/app/src/main/jni/app.cc:12`).
- *Fix:* Run post-processing as a foreground service with a declared type, or as a user-initiated job. Give the native state an explicit `Reset()` instead of killing the process.

**A5. High: storage model is broken on Android 11+.**
- *Where:*
  - Models and datasets go to `Environment.getExternalStoragePublicDirectory(DIRECTORY_DOCUMENTS)/3D Live Scanner/` through `java.io.File` (`scanner/app/src/main/java/com/lvonasek/arcore3dscanner/ui/AbstractActivity.java:305-313`).
  - `requestLegacyExternalStorage="true"` (`scanner/app/src/main/AndroidManifest.xml:27`) and `WRITE_EXTERNAL_STORAGE` (`scanner/app/src/main/AndroidManifest.xml:12`) have no effect at targetSdk ≥ 30.
  - The native side probes write access with a `test.txt` (`scanner/app/src/main/jni/app.cc:50-57`) and shows an "Android bug" dialog on failure (`scanner/app/src/main/java/com/lvonasek/arcore3dscanner/main/Main.java:195-198`).
- *Impact:* Scans can fail to save or become unreadable after a reinstall. The phodina and cnd0124-bot forks both had to patch this (section 5).
- *Fix:* Keep datasets in `getExternalFilesDir()` or `filesDir`. Export finished models through MediaStore or the Storage Access Framework.

**A6. Medium: the manifest contradicts the Huawei and optional-ARCore support.**
- *Where:* `uses-feature android.hardware.camera.ar required="true"` (`scanner/app/src/main/AndroidManifest.xml:14`), while `com.google.ar.core` is declared `optional` (`scanner/app/src/main/AndroidManifest.xml:128`) and AR Engine is supported.
- *Impact:* With GitHub-only distribution there is no Play filtering, so this tag only misleads. The real gating has to happen at runtime (section 7.2).
- *Fix:* Set `required="false"` and gate at runtime with `ArCoreApk.checkAvailability`.

**A7. Low: unused or abandoned dependencies inflate the repo and APK.**
- *Where:*
  - About 320 MB of OpenCV static libs for two ABIs are committed (`third_party/opencv/libs`), although only core, features2d, flann, imgproc and imgcodecs are linked (`third_party/opencv/Android.mk`). armeabi-v7a copies of everything are kept even though `abiFilters` is arm64 only (`scanner/app/build.gradle:16`).
  - The Google VR `sdk-base-1.190.0.aar` is checked in for the Cardboard/Daydream activities (`scanner/app/build.gradle:54`, `scanner/app/src/main/AndroidManifest.xml:90-114`). Daydream is discontinued (**UNVERIFIED** link).
  - jcodec is used for video (`scanner/app/build.gradle:57-58`).
- *Fix:* Prune, or fetch OpenCV via Maven or Prefab. Drop the VR activities or move to the Cardboard SDK.

### 3.2 Reconstruction pipeline: depth, pose, fusion, meshing, texturing

**R1. Critical: colour frames are low-resolution, display-cropped GPU readbacks.**
- *Where:*
  - `scanner/app/src/main/jni/app.cc:151` takes `ar->GetImage()`, which renders the camera external texture into an FBO of `renderer->rWidth × rHeight` (`common/arcore/service.cc:124-140`).
  - The FBO size is 360×640, or 1080×1920 when `fullhd` is set (`common/arcore/service.cc:55-61`). It is read back synchronously with `glReadPixels` (`common/gl/renderer.cc:107-115`).
  - The frame is stored as JPEG at quality 85 (`common/data/image.cc:5`, `common/tango/texturize.cc:23`). Intrinsics are then derived from the *display* projection matrix (`common/thread/reconstr.cc:281-293`).
  - Distortion is always zero on ARCore (`common/arcore/arcore.cc:217-223`).
- *Impact:* Textures are limited to screen resolution and crop. The readback stalls the GPU pipeline every scanned frame.
- *Fix:*
  - Acquire the CPU image with `ArFrame_acquireCameraImage` (YUV_420_888) and choose a high-resolution CPU image through `ArCameraConfig` (ARCore exposes configurable CPU image sizes; see [ARCore camera configs](https://developers.google.com/ar/develop/c/camera-configs)).
  - Take intrinsics from `ArCamera_getImageIntrinsics`.
  - Encode on a background thread, or keep YUV and encode once.

**R2. High: stale raw depth frames are fused again.**
- *Where:* `common/arcore/arcore.cc:645` skips unchanged depth timestamps only when `has_depth_sensor`. For ARCore depth from motion, every frame is converted and integrated. The ARCore header says "Typically there is about 10 updates to the raw depth data per second... compare the current raw depth image timestamp... If they are different, the depth image contains new information" (`arcore/include/arcore_c_api.h:4046-4057`).
- *Impact:* About 3× more CPU work than needed. Reprojected depth is re-weighted with slightly different poses, which blurs geometry.
- *Fix:* Always gate on `ArImage_getTimestamp` changing, and integrate with the camera pose of that depth frame. RoellinRacing's [`efea274`](https://github.com/RoellinRacing/3DLiveScanner/commit/efea274) adds this ("fresh_frames" / "repeated_frames" counters).

**R3. High: deprecated 13-bit depth APIs are used in the fusion path.**
- *Where:* The fusion path calls `ArFrame_acquireRawDepthImage` / `ArFrame_acquireDepthImage` (`common/arcore/arcore.cc:595,597,628`), deprecated since 1.31 with an 8191 mm range cap and a slower top-3-bit clear (`arcore/include/arcore_c_api.h:4085-4099`, `arcore/include/arcore_c_api.h:3929-3938`). Visualisation already uses the `...16Bits` variants (`common/arcore/arcore.cc:261,263`). The `& 0xFFFF` mask at `common/arcore/arcore.cc:661` does nothing.
- *Fix:* Use `ArFrame_acquireRawDepthImage16Bits` and `ArFrame_acquireDepthImage16Bits`. ARCore 1.56 also added depth-in-meters accessors ([1.56.0 release notes](https://github.com/google-ar/arcore-android-sdk/releases/tag/1.56.0)).

**R4. High: depth is only fused when ARCore also has feature points.**
- *Where:* `common/arcore/arcore.cc:590` (`if (number_of_points > 0)`) and `common/arcore/arengine.cc:502`.
- *Impact:* Textureless walls, floors and tables, where depth is most useful, produce no fused depth whenever the SLAM point cloud is empty.
- *Fix:* Gate on tracking state, not feature count.

**R5. High: depth pixels are back-projected through the display projection instead of camera intrinsics.**
- *Where:* `common/arcore/arcore.cc:359-375` (`ToPoint`) and `common/arcore/camera.cc:179-197` (`Transform`) map depth pixels to display NDC using the AABB of the display-transformed UVs. They then unproject with `inverse(projection × view)`, with near/far 0.001/100 (`common/arcore/arcore.cc:156-157,640,644`). AR Engine does the same (`common/arcore/arengine.cc:519-542`). On ToF, a centred square is cropped with no stated reason (`common/arcore/arcore.cc:651`).
- *Impact:* Correctness depends on the depth image and the display having the same crop and aspect. There is a systematic ~2 mm offset from using NDC z=0 as the ray origin. My derivation, not measured: with n=0.001 and f=100, NDC z=0 maps to eye depth 2nf/(n+f) ≈ 0.002 m.
- *Fix:* Use `ArCamera_getTextureIntrinsics` or `ArCamera_getImageIntrinsics` scaled to the depth resolution, with `x = (u - cx) * d / fx`, and then the camera pose. This is the approach in Google's raw-depth samples (**UNVERIFIED** exact sample file).

**R6. Medium: plane and stride mistakes in depth sampling.**
- *Where:*
  - The confidence image is indexed with `depthWidth`, not its own row stride (`common/arcore/arcore.cc:663,670,677,684,691`).
  - In `GetDepthMap` the confidence index uses `depthWidth` *after* it has been divided by the downscale factor (`common/arcore/arcore.cc:290,302`). That only affects the visualisation.
  - The secondary (smoothed) depth image is indexed with the raw image's stride (`common/arcore/arcore.cc:697,736`).
- *Fix:* Query `ArImage_getPlaneRowStride` and `ArImage_getPlanePixelStride` for each image. RoellinRacing's `ReadDepthPixel(data, rowStride, pixelStride, …)` in `efea274` does this.

**R7. Medium: vertical hole-filling never triggers (copy-paste bug).**
- *Where:* `common/arcore/arcore.cc:708` interpolates between the up and down neighbours using **x** coordinates: `(c.x - u.x) / (d.x - u.x)`. For a vertical search `u.x == d.x == x`, so this is 0/0 = NaN, and the `fabs(v.z - c.z) < maxErrorHoles` test is always false.
- *Fix:* `(c.y - u.y) / (d.y - u.y)`.

**R8. Medium: wall heuristics use the wrong plane.**
- *Where:* `common/arcore/arcore.cc:750` and `common/arcore/arcore.cc:797` compute a per-direction bucket as `atan2(p.y - cam.y, p.x - cam.x)`. ARCore's world is Y-up, so this mixes height into the "direction", while the second key is already height (`p.y * 10`, `common/arcore/arcore.cc:759`).
- *Impact:* This is **likely** a bug; I could not confirm the intent.
- *Fix:* Use `atan2(p.z - cam.z, p.x - cam.x)`.

**R9. Medium: the Bresenham colour-edge test in `Retango` is wrong for most directions.**
- *Where:*
  - `common/tango/retango.cc:353-449` uses signed `w = x2-x1` and `h = y2-y1` without `abs`. For y-major lines it iterates `w` times instead of `h` (`common/tango/retango.cc:427`), and the decision variables are built from signed deltas (`common/tango/retango.cc:377-379,399-401`).
  - The bounds check `mem - 3 >= size` (`common/tango/retango.cc:310`) lets `mem` reach `size+2`, which reads up to 3 bytes past the RGBA buffer.
  - `RectTest(...) & RectTest(...)` uses a bitwise `&` (`common/tango/retango.cc:356`).
- *Impact:* The "featureless floors / walls" densification (`common/tango/retango.cc:577-606`) bridges colour edges unpredictably. It is used in Huawei SfM mode (`common/thread/reconstr.cc:194`).
- *Fix:* Reuse the correct implementation already in `common/data/image.cc:347-399` (it uses `abs` and axis swapping). Fix the bound to `mem + 2 >= size`.

**R10. Medium: AR Engine ToF depth ignores its confidence bits.**
- *Where:* `common/arcore/arengine.cc:526-527` uses `& 0x1FFF` but never filters on the top 3 confidence bits. Those bits are decoded only for display (`common/arcore/arengine.cc:287-289`). The DEPTH16 layout is documented in [`ImageFormat.DEPTH16`](https://developer.android.com/reference/android/graphics/ImageFormat#DEPTH16).
- *Impact:* Low-confidence and flying pixels at depth edges get fused.
- *Fix:* Drop confidence below a threshold and reject pixels with large neighbour depth gradients.

**R11. Medium: anchor map key is inconsistent.**
- *Where:* `operator<` for `id3d` ignores `layer` (`common/arcore/camera.cc:8-12`), while `operator==` includes it (`common/arcore/camera.h:18-21`). `std::map<id3d, ArAnchor*>` (`common/arcore/arcore.h:75`) uses `operator<`.
- *Impact:* Anchors from layer 0 (0.1 m grid) and layer 1 (1 m grid) with the same integer x, y, z collide. New anchors get skipped (`common/arcore/arcore.cc:417`) and the eviction loop can erase the wrong one (`common/arcore/arcore.cc:427-445`).
- *Fix:* Compare `layer` too.

**R12. Medium: the "pose correction" is a brute-force translation-only grid search.**
- *Where:* `common/thread/reconstr.cc:223-241` enumerates up to 9³ translated poses with no rotation. It scores each by reprojecting ORB keypoints matched between the camera image and a rendered model view (`common/thread/reconstr.cc:62-116`). The images are converted to grayscale per pixel through `GetColorRGBA` in column-major order (`common/thread/reconstr.cc:243-250`).
- *Fix:* Use `cv::solvePnPRansac` on 2D–3D matches (`libopencv_calib3d.a` is already in `third_party/opencv/libs/arm64-v8a`, though not linked), or frame-to-model ICP against the TSDF. Longer term, use pose-graph loop closure (section 4.5).

**R13. Medium: frame timestamps use CPU time, and a frame is dropped every 10 s.**
- *Where:* `scanner/app/src/main/jni/app.cc:153` sets `frame_timestamp = (clock() - start) / CLOCKS_PER_SEC`. `clock()` is process CPU time, not wall time. That value is passed to Tango3DR as the point-cloud and image timestamp (`common/thread/reconstr.cc:159`, `common/tango/scan.cc:203`). `scanner/app/src/main/jni/app.cc:158-160` drops a frame and resets `start` whenever 10 "seconds" have passed with no static meshes, which is always the case while scanning.
- *Fix:* Use `ArFrame_getTimestamp` (ns). Remove the 10 s branch (cnd0124-bot did this in [`5dbc59a`](https://github.com/cnd0124-bot/3DLiveScanner/commit/5dbc59a)).

**R14. Low: Poisson is old and coarse.**
- *Where:* The bundled PoissonRecon defaults to `--depth 8` (`third_party/poisson/PoissonRecon.cpp:49`) and is called with only `--in` and `--out` (`common/postproc/poisson.cc:25-34`). Its temporary `-before_poisson.ply` and `-after_poisson.ply` files are never deleted (`common/postproc/poisson.cc:10-11`).
- *Fix:* Upgrade to current [mkazhdan/PoissonRecon](https://github.com/mkazhdan/PoissonRecon) (MIT). Set depth from voxel size, enable density-based trimming, and delete the temp files.

**R15. Low: export formats are limited to ASCII.**
- *Where:* `common/data/file3d.cc:515-608` writes ASCII with `%f`.
- *Fix:* Add binary PLY and glTF 2.0 / GLB with embedded textures. glTF is what Sketchfab, Blender and web viewers prefer. Use meshoptimizer (MIT, [zeux/meshoptimizer](https://github.com/zeux/meshoptimizer)) for decimation before upload.

### 3.3 Crash risks, threading and memory

**C1. High: a mutex is unlocked from a thread that does not own it.**
- *Where:* `binder_mutex_` is a `std::mutex` (`common/thread/reconstr.h:51`). It is acquired with `try_lock` on the GL thread (`scanner/app/src/main/jni/app.cc:142`) and released from worker threads (`common/thread/reconstr.cc:18,146,169,203`).
- *Impact:* Unlocking a `std::mutex` not owned by the calling thread is undefined behaviour. It works by accident on bionic's default mutex.
- *Fix:* Use one long-lived worker thread fed by a queue (`std::condition_variable` or `std::binary_semaphore` in C++20) with a "busy" atomic flag.

**C2. High: one pthread per frame, unchecked creation, and the wrong thread detached.**
- *Where:*
  - `Reconstruction::Start` calls `pthread_create` on every scanned frame and never checks the result (`common/thread/reconstr.cc:430-443`). If creation fails, `binder_mutex_` stays locked and scanning freezes.
  - In `ProcessPoseCorrection`, `Start(RECONSTRUCTION)` overwrites `g_reconstruction->threadId` with the new thread's id. The following `pthread_detach(g_reconstruction->threadId)` therefore detaches the *child* (`common/thread/reconstr.cc:33-34`, `common/thread/reconstr.cc:131-132`).
- *Impact:* The pose-correction thread itself is never detached or joined, so its stack and bookkeeping leak once per pose-corrected frame. The child is later detached a second time by itself (`common/thread/reconstr.cc:204`).
- *Fix:* Same as C1. One persistent worker removes all of this.

**C3. High: `exit(EXIT_SUCCESS)` on every library error.**
- *Where:*
  - `common/tango/scan.cc:41,71,113,126,138,153,157,161,165,169,173,182,221`
  - `common/thread/reconstr.cc:366,520`
  - `common/tango/texturize.cc:98,149,155,166,178,186,191,194,248-260`
  - `common/gl/renderer.cc:90` (incomplete FBO)
  - Java side: `scanner/app/src/main/java/com/lvonasek/arcore3dscanner/ui/Service.java:76,86`.
- *Impact:* The app vanishes with status 0. There is no crash report and unsaved scans are lost.
- *Fix:* Return error codes to Java, show a message, and keep the dataset.

**C4. High: image loading has a heap overflow and uninitialised dimensions.**
- *Where:*
  - `Image::GetExtension` lowercases only the letter `'A'` (`(ext[i] >= 'A') && (ext[i] <= 'A')`, `common/data/image.cc:442`). So `.JPG` or `.PNG` textures fall through to a 4-byte placeholder with **uninitialised `width`/`height`** (`common/data/image.cc:59-65`).
  - The PNG `PNG_COLOR_MASK_ALPHA` branch, which is value 4 and therefore also gray+alpha, indexes `data[4*(i*row_bytes + j)]` with `row_bytes = 2*w`. That writes up to twice past the `4*w*h` buffer (`common/data/image.cc:574,609-615`).
  - `ReadJPG` and `ReadPNG` do not check `fopen` (`common/data/image.cc:534-541,557`), and the libpng `setjmp` result is ignored (`common/data/image.cc:561,646`).
- *Impact:* Importing or editing models from other tools can crash or corrupt memory.
- *Fix:* Use a correct `tolower`, convert gray+alpha properly (or call `png_set_gray_to_rgb` and `png_set_add_alpha`), check every I/O call, and handle `setjmp`. Alternatively decode with the platform `AImageDecoder` (API 30+).

**C5. Medium: no error checking on file I/O anywhere in the dataset.**
- *Where:*
  - `common/data/dataset.cc:42-53,76,85,94,100,108-117,122,129,164`
  - `common/tango/texturize.cc:29,136`
  - `scanner/app/src/main/jni/app.cc:637-669`
  - `common/postproc/optimizer.cc:110,144`
  - `common/data/file3d.cc:26-34`: `fclose` on a null `FILE*` in the destructor.
- *Impact:* A full disk or a deleted frame becomes a null-pointer crash. All writes are non-atomic, so a crash mid-scan can corrupt `state.txt`.
- *Fix:* Check every call. Write to a temp file and rename it.

**C6. Medium: allocator mismatch with the closed library (plausible).**
- *Where:* `Dataset::ReadPreview` allocates `Tango3DR_Mesh` arrays with `new[]` (`common/data/dataset.cc:145-151`). Those meshes are later freed by `Tango3DR_Mesh_destroy` (`common/tango/scan.cc:39,111,124`, `common/thread/reconstr.cc:364`).
- *Impact:* Undefined behaviour if the library frees with `free()` or a different allocator (**UNVERIFIED**, closed source). The `new Tango3DR_Mesh()` wrapper structs also leak at `common/thread/reconstr.cc:364-367`.
- *Fix:* Never hand foreign-allocated buffers to the library. Use `Tango3DR_Mesh_init` or your own destroy.

**C7. Medium: native objects leak and the singleton design is fragile.**
- *Where:*
  - `App::OnARServiceConnected` does `ar = new ARCoreService(...)` without deleting the previous instance (`scanner/app/src/main/jni/app.cc:45`).
  - `Reconstruction::Setup` leaks the previous `Dataset` (`common/thread/reconstr.cc:418`).
  - `Retango::PCL` allocates a `Tango3DR_PointCloud` struct with `new` (`common/tango/retango.cc:193`). Callers only call `Tango3DR_PointCloud_destroy`, which frees the point buffer, not the caller's struct (`third_party/tango_3d_reconstruction/include/tango_3d_reconstruction_api.h:388-412`; `common/tango/scan.cc:203-205`, `common/thread/reconstr.cc:188-190`). That leaks two small structs per frame.
  - Several members are never initialised and rely on static zero-initialisation of the global `App` (`common/thread/reconstr.h:56,78,86`).
- *Fix:* Use RAII and `std::unique_ptr`. Initialise all members. Use an explicit lifecycle instead of `System.exit`.

**C8. Low: JNI hygiene.**
- *Where:* `jbyteArray2string` releases with mode `0`, copying back an unchanged buffer, and does not null-check `GetByteArrayElements` (`scanner/app/src/main/jni/app.cc:869-880`). `NewByteArray` is unchecked (`scanner/app/src/main/jni/app.cc:1054`). Strings are passed as byte arrays everywhere (`scanner/app/src/main/java/com/lvonasek/arcore3dscanner/main/JNI.java`).
- *Fix:* Use `JNI_ABORT`, null checks, and `GetStringUTFChars` or `jstring`.

**C9. Low: globals that are not thread-safe in image I/O.**
- *Where:* A global `FILE* temp` and global TurboJPEG handles are shared by all reads and writes (`common/data/image.cc:7,13-14`). Every `Image` destructor frees the global `srcPlanes` caches with scalar `delete` on `new[]` memory (`common/data/image.cc:68-81`, allocations at `common/data/image.cc:711-730`). Those caches are only used by `YUV2JPG`, which nothing calls.
- *Impact:* Calls are currently serialised by `binder_mutex_`, but this is fragile.
- *Fix:* Use local handles and remove the dead code.

### 3.4 Performance, memory and battery

**P1. High: geometry is re-sent to the GPU every frame.** No VBOs are used anywhere (no `glGenBuffers` in the repo). Each mesh block is drawn from client-side arrays every frame (`common/gl/glsl.cc:34-43`, `common/gl/renderer.cc:117-128`, `common/thread/scene.cc:89`, `scanner/app/src/main/jni/app.cc:356-369`). The context is GLES 2 (`common/utils/com/lvonasek/gles/EGLHelper.java:51`). *Fix:* Give each grid block a VBO and IBO, updated only when that block is merged (`common/tango/scan.cc:105-118`). Use GLES 3.

**P2. High: the whole mesh map is copied every frame.** `TangoScan::Data()` returns the `unordered_map` **by value** (`common/tango/scan.h:25`). It is iterated by value in `OnDrawScan` every frame (`scanner/app/src/main/jni/app.cc:356`) and copied again for `GetScanSize` (`scanner/app/src/main/jni/app.cc:859`). `Added()` and `Components()` also copy (`common/tango/scan.h:18,23`). *Fix:* Return `const&`.

**P3. High: heavy synchronous flash I/O on every frame.**
- *Where:* Each fused frame writes a JPEG, `.mat`, `.tms`, `state.txt` (`common/tango/texturize.cc:15-36`), `distortion.txt` (`common/thread/reconstr.cc:175`), a binary point cloud (`common/thread/reconstr.cc:188-190`) and a `.bin` copy of every updated mesh block (`common/thread/reconstr.cc:181`, `common/data/dataset.cc:163-179`). All of this happens on the reconstruction thread while it holds `binder_mutex_`.
- *Fix:* Use an async writer thread and one append-only binary log for poses and timestamps. Write mesh previews lazily, only when undo or preview is used.

**P4. Medium: synchronous GPU readbacks.** There are two to three `glReadPixels` calls per pose-corrected frame (`scanner/app/src/main/jni/app.cc:206,223,233`), plus the colour capture (`common/arcore/service.cc:135`). *Fix:* Use PBOs with fences, or drop GPU capture altogether (R1).

**P5. Medium: libjpeg-turbo is built without SIMD.** The NEON sources are commented out and `jsimd_none.c` is used (`third_party/libjpeg-turbo/Android.mk:6-15`), while every frame is JPEG-encoded. *Fix:* Enable NEON, or use the prebuilt `libjpeg-turbo.a` already shipped in `third_party/opencv/libs/arm64-v8a/liblibjpeg-turbo.a` (**UNVERIFIED** whether it is SIMD-enabled), or use `AImageDecoder` or `Bitmap.compress` on a worker.

**P6. Medium: string-keyed maps in the hole-filling graph.** `GenerateGraph` and `GenerateComponents` key edges by formatted vertex strings in a `std::map<std::string, Edge>` (`common/tango/scan.cc:241-359`, `common/tango/scan.h:48`). *Fix:* Use integer or hashed keys.

**P7. Low: per-frame hit tests and texture churn.**
- Anchor hit tests run every frame (`common/arcore/arcore.cc:377-463` through `common/arcore/arcore.cc:564`).
- The depth preview creates and deletes a GL texture every frame (`common/arcore/arcore.cc:170-188`).
- Pose-correction grayscale conversion goes per pixel through `GetColorRGBA` (`common/thread/reconstr.cc:243-250`).
- Undo replays every frame through Tango3DR (`common/thread/reconstr.cc:480-508`).

**P8. Low: editor backups deep-copy every mesh.** `App::Backup` copies all meshes, keeping up to 3 copies (`scanner/app/src/main/jni/app.cc:705-714`), on every selection action (`scanner/app/src/main/jni/app.cc:765,778,789,802,813`). *Fix:* Store a delta (selection mask, transform) instead.

### 3.5 Code quality and maintainability

- **Global singletons and cross-thread public state.** `static oc::App app` (`scanner/app/src/main/jni/app.cc:12`) and `g_reconstruction` (`common/thread/reconstr.cc:13`) exist, and every field of `Reconstruction` is public (`common/thread/reconstr.h:43-87`). Locking is split across three mutexes, plus unlocks that happen in callees (`Reconstruction::InitTexturing` unlocks both mutexes on failure, `common/thread/reconstr.cc:315-322`, which is why the early `return`s at `scanner/app/src/main/jni/app.cc:598,607,621,625` do not deadlock). Several flags are read and written across threads without atomics: `jumped`, `lost`, `t3dr_is_running_` and `request_newprojection` (`scanner/app/src/main/jni/app.cc:841-845`, `common/thread/reconstr.cc:199,202`).
- **Duplication.** `arcore.cc` and `arengine.cc` duplicate hit-testing, anchors and depth conversion almost line for line (compare `common/arcore/arcore.cc:103-141` with `common/arcore/arengine.cc:95-133`). `service.cc` dispatches every call through `if (mode_ >= HUAWEI_SFM)` (`common/arcore/service.cc:26-264`) instead of an interface.
- **No tests in the Android project.** Only the Linux tools `dataset_extractor` and `dataset_viewer` exist. The CalculatedCausality fork adds extensive host tests (section 5).
- **Build with current Android Studio.** Not verified locally (no NDK or JDK on this machine). Evidence from forks:
  - phodina builds with AGP 8.2.2 and Gradle 8.4 in GitHub Actions.
  - liquescentremedies uses AGP 8.1.4, Gradle 8.7, ARCore 1.44 and targetSdk 35.
  - Super12138 uses AGP 8.13.0 and Gradle 9.0.0.
  - RoellinRacing pins NDK 25.1 and build-tools 35 and has CI.
  - CalculatedCausality uses AGP 8.8.2, Gradle 8.10.2 and NDK 28.2.

  (Versions read from each fork's `scanner/build.gradle`, `scanner/app/build.gradle` and wrapper properties through the GitHub API on 2026-12-04.)

### 3.6 Code that assumes or favours ToF hardware (target phones have none)

On a camera-only phone the app runs `GOOGLE_SFM` mode (mode 0, `scanner/app/src/main/java/com/lvonasek/arcore3dscanner/main/Main.java:107-130`). The code consistently treats ToF as the "good" path and the camera-only path as the fallback:

| # | Where | What it does | Effect on camera-only phones | Fix |
|---|---|---|---|---|
| T1 | `common/arcore/arcore.cc:645` | Skips unchanged depth timestamps **only** when `has_depth_sensor` | Depth from motion, which updates at about 10 Hz, is re-fused every frame (R2) | Gate on timestamp for all modes |
| T2 | `common/arcore/arcore.cc:636` | `minConfidence = has_depth_sensor ? 32 : 128` | 128 is Google's suggested threshold, so this is correct. But hard thresholds discard most pixels on weak texture. | Use confidence as a fusion **weight** rather than only a cut-off |
| T3 | `scanner/app/src/main/java/com/lvonasek/arcore3dscanner/main/Main.java:157` | `holes = mode == 3` | The `Retango` densifier and hole filler run only for Huawei SfM, never for Google SfM. (Given bug R9, that is partly a blessing.) | Replace with learned or MVS densification (sections 4.4 and 4.4b) |
| T4 | `scanner/app/src/main/java/com/lvonasek/arcore3dscanner/main/Main.java:126-129` | If ARCore Depth isn't supported, `mRes *= 1.5f` and `useDepth` is false, so only sparse SLAM feature points are fused (`common/arcore/arcore.cc:41-42,569-585`) | Phones without Depth API support produce very sparse, holey meshes | Add a learned-depth path (section 4.4) for phones without ARCore Depth |
| T5 | `common/ar/com/lvonasek/utils/Compatibility.java:109-121`, `common/ar/com/lvonasek/utils/Compatibility.java:123-139`, `common/ar/com/lvonasek/utils/Compatibility.java:177-179` | `isGoogleDepthSupported` returns false if the Play Store app is absent. `shouldUseHuawei` returns true when the Play Store is absent. | On a sideloaded install on a phone without the Play Store but with ARCore installed, depth is disabled and AR Engine is chosen even on non-Huawei phones | Detect with `ArCoreApk.checkAvailability`, not with Play Store presence (section 7.2) |
| T6 | `common/arcore/arcore.cc:30-33`, `common/arcore/arcore.cc:41` | ToF uses `RAW_DEPTH_ONLY`. Camera-only uses the undocumented `AR_DEPTH_MODE_ALWAYS_ENABLED` (`arcore/include/arcore_c_api.h:1242`), and support is checked only for that mode | Relies on an undocumented enum | Use `AR_DEPTH_MODE_AUTOMATIC` (which also provides raw depth) and check its support |
| T7 | `common/arcore/arcore.cc:651`, `common/arcore/arengine.cc:526` | ToF-only centre crop; DEPTH16 13-bit decoding | Dead code on target phones | Keep for legacy devices or remove (ToF is out of scope) |
| T8 | `scanner/app/src/main/java/com/lvonasek/arcore3dscanner/main/Main.java:116-117`, `common/arcore/service.h:14-21` | `GOOGLE_TOF` and `HUAWEI_TOF` modes and their settings toggle | UI complexity for hardware the target phones don't have | Hide behind capability detection or remove |
| T9 | `night_vision/` module | ToF viewer app | Irrelevant for the target | Remove from the build (CalculatedCausality removed it in [`7a82655`](https://github.com/CalculatedCausality/3DLiveScanner/commit/7a82655)) |
| T10 | `common/arcore/arcore.cc:23` | `AR_FOCUS_MODE_FIXED` | Camera-only texturing needs sharp frames, and close-range object scans blur at fixed focus. The research notes say ARCore recommends autofocus for capture (**UNVERIFIED** wording). AR Engine already uses autofocus (`common/arcore/arengine.cc:32`). | Use autofocus, and read the image intrinsics for each frame (R1) |

---

## 4. On-device API recommendations (no PC, no cloud)

This section draws on research notes I commissioned and then spot-checked: model licences, Brush's Android claim, the RTAB-Map camera back ends, Depth Lab's maintenance status, and the SPZ, meshoptimizer, PoissonRecon and MVS-Texturing licences were re-read through the GitHub API. Latency numbers are quoted from the linked pages and were not measured by me. Anything marked **UNVERIFIED** has no primary source I could read.

### 4.0 What depth a camera-only phone actually gets

With no LiDAR or ToF, every depth source is computed from images:

- **ARCore depth from motion.** Google's documentation describes it as follows:
  - **Motion is required.** Valid depth appears only after the user moves the phone; "experiences that encourage the user to move their device more will get better and better results".
  - **Range.** Most accurate at about **0.5–5 m**. Estimates are reported out to 65 m.
  - **Texture is required.** Low-texture surfaces such as white walls get imprecise depth. Raw-depth confidence there is often zero.
  - **Raw vs full depth.** Raw depth is more accurate but sparse. Full depth is dense but smoothed and interpolated.
  - Sources: [Depth overview](https://developers.google.com/ar/develop/depth), [Raw Depth guide](https://developers.google.com/ar/develop/java/depth/raw-depth); both came from search results and were consistent with the research notes.
  - **Resolution and rate.** Raw depth is about 160×120 with about 10 new frames per second ([ArFrame reference](https://developers.google.com/ar/reference/c/group/ar-frame)).
- **Where it breaks down:**
  - blank walls, glossy or transparent surfaces, and dark rooms;
  - thin structures, which are lost at 160×120;
  - the first seconds of a scan, before parallax builds up;
  - pure rotation without translation;
  - moving objects;
  - beyond about 5 m.
- **Consequence for the design.**
  1. Use ARCore raw depth as the *metric anchor*.
  2. Fill the gaps with learned monocular depth scaled to it (section 4.4).
  3. Optionally add GPU multi-view stereo on full-resolution keyframes (section 4.4b).
  4. Fuse all of them with confidence weights, so noisy depth averages out instead of creating "floating islands".
  5. Guide the user to move sideways rather than rotate in place. ARCore's motion requirement makes UX part of quality.

### 4.1 ARCore Depth API: get the most out of what is already there

- **Current state:**
  - Latest SDK is [1.57.0 (2026-10-16)](https://github.com/google-ar/arcore-android-sdk/releases/tag/1.57.0). Since [1.37.0](https://github.com/google-ar/arcore-android-sdk/releases/tag/1.37.0) (Scene Semantics, Streetscape Geometry, Geospatial Depth, Vulkan, EIS) there are almost no new perception features.
  - Depth-relevant additions since then: float-metre depth getters in [1.56.0](https://github.com/google-ar/arcore-android-sdk/releases/tag/1.56.0) (exact C symbol names **UNVERIFIED**), a full Vulkan C sample in 1.51, and torch Flash Mode in 1.45 ([release list](https://github.com/google-ar/arcore-android-sdk/releases)).
- **Raw depth:**
  - `ArFrame_acquireRawDepthImage16Bits` gives about 160×120 sparse depth (up to 640×480 on some devices), with about 10 genuinely new frames per second; frames in between are reprojections ([ArFrame reference](https://developers.google.com/ar/reference/c/group/ar-frame); also `arcore/include/arcore_c_api.h:4046-4057`).
  - `ArFrame_acquireRawDepthConfidenceImage` gives 0–255 confidence. The docs suggest a threshold of 128, which the code already uses for non-ToF (`common/arcore/arcore.cc:636`).
  - Depth modes are `DISABLED`, `AUTOMATIC` and `RAW_DEPTH_ONLY` ([ArConfig reference](https://developers.google.com/ar/reference/c/group/ar-config)). `AR_DEPTH_MODE_ALWAYS_ENABLED = 4`, used at `common/arcore/arcore.cc:32,41`, appears in the bundled header (`arcore/include/arcore_c_api.h:1242`) with no documentation. Prefer `AUTOMATIC`.
- **ToF:** ARCore merges ToF automatically where present ([Depth overview](https://developers.google.com/ar/develop/depth)). The [supported-devices list](https://developers.google.com/ar/devices) marks only about 10 ToF phones, all from 2019–2020 (count from the research notes, read from the table).
- **Recording and Playback:** sessions can be recorded to MP4 with custom data tracks and played back on the phone, in real time only ([developer guide](https://developers.google.com/ar/develop/c/recording-and-playback/developer-guide)). That lets the app record once and re-fuse later on the phone with different settings or a heavier model. Whether depth is stored or recomputed on playback is **UNVERIFIED**.
- **Not suitable:** Streetscape and Geospatial depth need internet, VPS and location, so they are a cloud dependency.
- **How it plugs in:** all changes are in `common/arcore/arcore.cc:563-828` and `common/arcore/arcore.cc:21-42`:
  - fuse only new raw frames (R2);
  - use the 16-bit or metre APIs (R3);
  - back-project with intrinsics (R5);
  - use per-image strides (R6);
  - weight by confidence. Tango3DR has no per-point weight input, but the 4th component of each point is passed through (`common/tango/retango.cc:199`); whether Tango3DR uses it is **UNVERIFIED**.
  - Also take the CPU camera image for texturing (R1).

### 4.2 Camera2 `DEPTH16` / ToF: out of scope for the target phones

The target phones have no ToF, so this path is **not recommended**. The facts are kept here only to justify removing it.

- **Format:** [`ImageFormat.DEPTH16`](https://developer.android.com/reference/android/graphics/ImageFormat#DEPTH16) is 13 bits of range in millimetres plus 3 bits of confidence. [`DEPTH_POINT_CLOUD`](https://developer.android.com/reference/android/graphics/ImageFormat#DEPTH_POINT_CLOUD) gives x, y, z and confidence in metres. The capability flag is [`REQUEST_AVAILABLE_CAPABILITIES_DEPTH_OUTPUT`](https://developer.android.com/reference/android/hardware/camera2/CameraMetadata#REQUEST_AVAILABLE_CAPABILITIES_DEPTH_OUTPUT), which the app already queries (`common/ar/com/lvonasek/utils/Compatibility.java:21-44`).
- **Hardware reality:**
  - Samsung dropped rear ToF after the S20 generation (forum post, found by search only; the page later returned 404).
  - Sony dropped it with the Xperia 1 V ([GSMArena review](https://m.gsmarena.com/sony_xperia_1_v-review-2567p6.php), search result).
  - No authoritative 2024–2026 list of ToF phones was found (**UNVERIFIED**).
- **Verdict:** do not build a Camera2 ToF path. Hide or remove the existing ToF modes (section 3.6, T7–T9).

### 4.3 Huawei AR Engine

Huawei's Maven metadata lists only `arenginesdk` **4.0.0.5**, last updated 2022-12-19 ([maven-metadata.xml](https://developer.huawei.com/repo/com/huawei/hms/arenginesdk/maven-metadata.xml)). The project pins 3.5.0.1 (`scanner/app/build.gradle:53`). New Huawei phones run HarmonyOS NEXT, where AR Engine is an ArkTS/C kit, so supporting them needs a separate port (**UNVERIFIED** detail). **Verdict:** freeze the AR Engine path in maintenance mode. Its value for this target is pose tracking on older Huawei phones that have no Google services (`HUAWEI_SFM` mode), not ToF. Fix the confidence bug (R10) and leave it otherwise. Section 7.2 covers how a GitHub build ships it.

### 4.4 On-device learned depth (monocular, metric, completion)

| Model | Licence (checked) | Phone numbers found | Fit |
|---|---|---|---|
| [Depth Anything V2](https://github.com/DepthAnything/Depth-Anything-V2) **Small** (24.8M) | Small **Apache-2.0**. Base, Large and Giant **CC-BY-NC-4.0** (README "LICENSE" section, re-checked) | [Qualcomm AI Hub card](https://huggingface.co/qualcomm/Depth-Anything-V2), 518×518 on NPU: Snapdragon 8 Elite 14.5 ms (ONNX w8a16) / 20.8 ms (TFLite float); 8 Gen 3 19.3–30.7 ms; 8 Gen 1 33.8–66 ms; **7 Gen 4 (upper mid-range) 34–46 ms**; peak memory about 380–500 MB | Relative depth. Scale and shift must be fitted to ARCore raw depth per frame, for example by least squares on confident pixels. Good for densifying textureless surfaces. |
| [Depth Anything 3](https://github.com/ByteDance-Seed/Depth-Anything-3) ([arXiv 2511.10647](https://arxiv.org/abs/2511.10647)) | DA3-Small and Base **Apache-2.0**; Large and Giant variants CC BY-NC 4.0 (README table, re-checked) | [LiteRT DA3-Small](https://huggingface.co/litert-community/Depth-Anything-3-Small) at 896×504: Galaxy S26 NPU 137.7 ms; **Pixel 8a GPU about 0.9 s** | Keyframe refinement only on mid-range phones. Also estimates multi-view depth and pose. |
| [Prompt Depth Anything](https://github.com/DepthAnything/PromptDA) (CVPR 2025) | Repo Apache-2.0 (re-checked); [ViT-S checkpoint](https://huggingface.co/depth-anything/prompt-depth-anything-vits) Apache-2.0; Large checkpoint **UNVERIFIED** | None published | The best conceptual fit: low-resolution metric depth goes in as a prompt and dense metric depth comes out. It was trained on iPhone LiDAR, so how well it works on noisy 160×120 ARCore depth is **UNVERIFIED** and may need fine-tuning. |
| [Video Depth Anything](https://github.com/DepthAnything/Video-Depth-Anything) Small | Apache-2.0 (Small only) | Desktop only; batched mode needs about 7 GB VRAM | Streaming mode might be feasible (**UNVERIFIED**). It gives temporal consistency. |
| [Apple Depth Pro](https://github.com/apple/ml-depth-pro) ([arXiv 2410.02073](https://arxiv.org/abs/2410.02073)) | Apple custom code licence; weights under Apple's research licence ([HF card](https://huggingface.co/apple/DepthPro)) | 0.3 s for 2.25 MP on a *desktop* GPU | **Not feasible** on phones, and the licence is restrictive. |
| [UniDepth](https://github.com/lpiccinelli-eth/UniDepth), [Metric3D v2](https://github.com/YvanYin/Metric3D) | UniDepth CC BY-NC 4.0. Metric3D code BSD-2, weights have no stated licence | none | Avoid (licence). |
| [MiDaS v3.1](https://github.com/isl-org/MiDaS) | MIT, archived 2025-08-25 | Has old Android samples | Superseded by Depth Anything V2-Small. |

**Runtimes:**
- NNAPI is **deprecated as of Android 15**. Google's [migration guide](https://developer.android.com/ndk/guides/neuralnetworks/migration-guide) points to LiteRT. The CalculatedCausality fork's NNAPI TPU probes are therefore a dead end.
- **LiteRT** with the `CompiledModel` API has GPU and NPU (Qualcomm, MediaTek, Exynos, Tensor) acceleration on Android 12+, and a C++ API with zero-copy AHardwareBuffer I/O ([LiteRT NPU docs](https://developers.google.com/edge/litert/next/npu)).
- **ONNX Runtime** has a [QNN EP](https://onnxruntime.ai/docs/execution-providers/QNN-ExecutionProvider.html); for Android it has to be built from source.
- [ExecuTorch](https://github.com/pytorch/executorch) (BSD) has XNNPACK, Vulkan, Qualcomm, MediaTek and Exynos back ends.
- **Recommendation:** LiteRT from C++ inside `lib3dscanner`.

**How it plugs in:**
- Run the model on the CPU camera image (R1) at keyframes on a separate worker.
- Align its scale to confident raw-depth pixels.
- Fill only pixels where raw confidence is below the threshold, replacing the heuristic hole-filling in `common/arcore/arcore.cc:663-731` and `common/tango/retango.cc`.
- Pass the result into the existing point list at `common/arcore/arcore.cc:743-747`.
- **Effort:** M. **Gain:** medium to high on textureless and thin surfaces, though learned depth can hallucinate, so keep it confidence-weighted and lower-weighted than measured depth.

**Combining learned depth with ARCore depth.** This is the core of the camera-only pipeline. For each keyframe:

1. Take a raw-depth frame D and its confidence C, both new according to the timestamp check (R2).
2. Run the model on the matching CPU camera image to get relative depth R, upsampled from or downsampled to D's grid.
3. Fit `D ≈ a·R + b` by robust least squares (RANSAC or Huber) on pixels with `C ≥ 128`. Monocular models that output inverse depth must be fitted in inverse-depth space.
4. Reject the frame if fewer than N confident pixels exist, or if the fit residual is high.
5. Output D wherever C is high, and the fitted `a·R + b` elsewhere, with a lower fusion weight. Never output fitted depth beyond about 5 m or in regions with no confident pixels nearby.

This keeps metric scale from ARCore and uses the model only to fill structure. It is a standard scale-alignment technique; I found no Android-specific reference implementation (**UNVERIFIED** as a published recipe).

### 4.4b Multi-view stereo (MVS) from ARCore poses on the phone

ARCore gives a metric 6-DoF pose for every frame. The app already stores one per frame in `.mat` files (`common/data/dataset.cc:84-91`). That allows classic plane-sweep or PatchMatch stereo between full-resolution keyframes, with no learned prior. MVS gives sharper, higher-resolution metric depth than 160×120 depth from motion on textured surfaces, but it still fails on blank walls (learned depth covers those).

- **Feasibility on phones has been shown before:**
  - [Kolev et al., "Turning Mobile Phones into 3D Scanners", CVPR 2014](https://openaccess.thecvf.com/content_cvpr_2014/html/Kolev_Turning_Mobile_Phones_2014_CVPR_paper.html) fuses confidence-weighted stereo depth into a model live on a phone.
  - MobileFusion (Ondruska et al., ISMAR 2015, [PDF](https://ori.ox.ac.uk/media/5802/2015ismar_ondruska.pdf), search result) does real-time volumetric fusion from a phone camera.
  - 2026 GPUs are far faster than the hardware those papers used.
- **Reusable code and licences** (checked through the GitHub API on 2026-12-04):
  - [COLMAP](https://github.com/colmap/colmap) is new-BSD (LICENSE re-read), but its PatchMatch stereo is CUDA (`src/colmap/mvs/patch_match_cuda.cu`), so it can't run on phone GPUs.
  - [OpenMVS](https://github.com/cdcseacave/openMVS) is **AGPL-3.0**. Including it would force the whole app under AGPL (section 7.4).
  - Niantic's learned MVS models [SimpleRecon](https://github.com/nianticlabs/simplerecon) and [MVSAnywhere](https://github.com/nianticlabs/mvsanywhere) are **"All rights reserved" / non-commercial only** (LICENSE re-read). Avoid them.
- **Recommendation:** write a small GLES 3.1 compute plane-sweep with ZNCC cost over 3–5 neighbouring keyframes, at a quarter of full resolution. Its depth goes into the same confidence-weighted fusion.
- **Effort:** M–L. **Gain:** medium to high on textured objects. It shares infrastructure (GLES compute, CPU camera frames) with sections 4.5 and 4.6.

### 4.5 Fusion, meshing, loop closure, texturing (replacing Tango3DR)

- **TSDF data structure:**
  - Use voxel hashing with 8³ or 16³ blocks (after [Nießner et al. 2013](https://github.com/niessner/VoxelHashing)). That code is CC BY-NC-SA, so reimplement the idea rather than copy it.
  - Chunked TSDF à la Chisel, which ran on Tango phones ([paper](https://www.roboticsproceedings.org/rss11/p40.html); the [OpenChisel](https://github.com/personalrobotics/OpenChisel) repo has no licence file, so do not copy it).
  - [Open3D VoxelBlockGrid](https://www.open3d.org/docs/release/tutorial/t_reconstruction_system/voxel_block_grid.html) is MIT but has no official Android build, and its GPU path is CUDA.
  - [VDBFusion](https://github.com/PRBonn/vdbfusion) is MIT but needs OpenVDB.
  - **Avoid** InfiniTAM, ElasticFusion, Kintinuous and BundleFusion: they are non-commercial ([InfiniTAM licence](https://api.github.com/repos/victorprad/InfiniTAM/license), [ElasticFusion licence](https://raw.githubusercontent.com/mp3guy/ElasticFusion/master/LICENSE.txt)).
  - Practical choice: write a small, owned voxel-hashed TSDF (CalculatedCausality's `reconstruction/` is a starting point) that keeps Tango3DR's grid-cell mesh-segment API, so `common/tango/scan.cc`, `common/data/dataset.cc` and the preview and undo logic keep working.
- **Integration weights:** weight by ARCore confidence and by distance (noise grows with depth squared). Use space carving (Tango3DR's `use_space_clearing`, `common/tango/scan.cc:167`).
- **Meshing:** marching cubes per block, extracting only dirty blocks. [Flying Edges](https://www.kitware.com/really-fast-isocontouring/) is a faster, highly parallel alternative. Decimate with [meshoptimizer](https://github.com/zeux/meshoptimizer) (MIT, re-checked) before export or upload.
- **Loop closure and drift:** ARCore exposes no map corrections other than anchor updates.
  - Option A: anchor-relative sub-volumes, re-placed when their anchor moves. This extends the existing anchor code in `common/arcore/arcore.cc:377-463`. Not an ARCore-documented pattern (**UNVERIFIED**).
  - Option B: a pose graph with appearance-based loop closure as in [RTAB-Map](https://github.com/introlab/rtabmap). It is BSD when built without OpenCV nonfree ([project page](https://introlab.github.io/rtabmap)), and its Android app already has `CameraARCore.cpp` and `CameraAREngine.cpp` back ends (`app/android/jni`, re-checked).
  - Either option fixes double walls on room-scale scans. **Gain:** high. **Effort:** L.
- **Texturing:**
  - Start from full-resolution camera frames (R1).
  - Then add view selection and seam levelling as in [MVS-Texturing](https://github.com/nmoehrle/mvs-texturing) (BSD-3-Clause per its `LICENSE.txt`, re-checked; heavy dependencies).
  - Or add colour-map optimisation as in [Zhou & Koltun 2014](https://www.cs.princeton.edu/courses/archive/fall16/cos526/papers/zhou14.pdf), implemented in Open3D (MIT), which refines camera poses against the mesh. Either runs offline on the phone after the scan.
- **Watertight option:** current [PoissonRecon](https://github.com/mkazhdan/PoissonRecon) (MIT, re-checked), with screened Poisson, `--maxMemory` and `--threads` (R14).

### 4.6 GPU fusion: GLES 3.1 compute vs Vulkan compute

- **Availability:**
  - Vulkan 1.1 is required on 64-bit devices launched with Android 10; 1.3 with Android 13+; 1.4 with Android 16+.
  - The GPU must also support GLES 3.1+ ([AOSP Vulkan requirements](https://source.android.com/docs/core/graphics/implement-vulkan)).
- **Open implementations:** I found no maintained open-source Vulkan or GLES-compute TSDF for Android. Projective per-voxel integration maps directly onto a compute shader: one invocation per voxel of each allocated block, project into the depth image, update the TSDF and weight.
- **GLES 3.1 compute:**
  - The app currently creates a **GLES 2** context (`common/utils/com/lvonasek/gles/EGLHelper.java:51`) with `#version 100` shaders (`common/gl/glsl.cc:11`). Moving to a 3.1 context is required first, and also enables VBOs and instancing (P1).
  - This is the cheapest path because it shares the existing EGL context and textures.
  - **Effort:** M. **Gain:** higher voxel resolution and frame rate, and the CPU is freed.
- **Vulkan compute:** more control (async compute queues, subgroup ops), but needs a renderer rewrite. The ARCore 1.51 `hello_ar_vulkan_c` sample is the plumbing reference. **Effort:** L.

### 4.7 Gaussian splatting / NeRF on the phone

- **Training on the phone** is research-grade or closed source today:
  - [PocketGS](https://arxiv.org/abs/2601.17354) reports about 255 s per scene and under 3 GB peak memory on a commodity phone (an iPhone is reported; no code listed).
  - [Brush](https://github.com/ArthurBrussee/brush) (Apache-2.0) states that "Training is fully supported natively, on mobile" and documents an Android build (README re-checked). No phone timings are published.
  - [Scaniverse](https://radiancefields.com/platforms/scaniverse) trains on-device but is closed source.
- **Viewing:** feasible with under about 1–2M splats. [splatkit](https://github.com/Xget7/splatkit) is an MIT Vulkan viewer, in beta. [SPZ](https://github.com/nianticlabs/spz) (MIT, re-checked) is a compact format, about 10× smaller than PLY.
- **Verdict:** splats improve photorealism, not mesh geometry. A sensible on-device add-on is an optional, minutes-long "make photoreal splat" step after a scan on flagships. It would seed from the TSDF point cloud and ARCore poses (recorded per frame in `.mat`, `common/data/dataset.cc:84-91`) and export SPZ. It is not a replacement for the mesh pipeline. **Effort:** L. On mid-range phones (6–8 GB RAM) it is marginal.

### 4.8 Comparison table

Feasibility notes: "mid" means a 2023–2025 mid-range phone; "flag" means a current Snapdragon 8-class phone. **All rows assume a camera-only phone (no LiDAR, no ToF).** Licences are judged for public redistribution on GitHub alongside this Apache-2.0 app (section 7.4).

| Approach | Mid-range | Flagship | Effort | Licence | Expected quality gain | Primary link |
|---|---|---|---|---|---|---|
| Fuse only fresh raw depth, filter by confidence, 16-bit or metre API, intrinsics back-projection (R2–R6) | Yes | Yes | S | ARCore SDK terms | Medium: less smearing, correct geometry at frame edges, about 3× less CPU | [ArFrame](https://developers.google.com/ar/reference/c/group/ar-frame) |
| Full-resolution CPU camera image + image intrinsics for texturing (R1) | Yes | Yes | S–M | ARCore | **High** texture sharpness | [camera configs](https://developers.google.com/ar/develop/c/camera-configs) |
| ARCore upgrade 1.31 → 1.57, 16 KB alignment, targetSdk 35 (A2) | Yes | Yes | S–M | ARCore (proprietary SDK, free to redistribute in apps; terms **UNVERIFIED**) | Runs on 16 KB-page phones; Flash Mode for dark rooms | [releases](https://github.com/google-ar/arcore-android-sdk/releases) |
| ARCore Recording & Playback for on-phone re-processing | Yes (real-time playback) | Yes | M | ARCore | Medium: lets heavy models and settings run after capture | [guide](https://developers.google.com/ar/develop/c/recording-and-playback/developer-guide) |
| Depth Anything V2-Small + scale fit to ARCore raw depth (section 4.4), via LiteRT GPU/NPU; also the only depth source on phones **without** ARCore Depth support (T4) | Yes at keyframe rate (34–46 ms on SD 7 Gen 4 NPU; slower on other SoCs, **UNVERIFIED**) | Yes (14–31 ms) | M | Apache-2.0 | Medium–High on textureless and thin surfaces | [AI Hub card](https://huggingface.co/qualcomm/Depth-Anything-V2) |
| Prompt Depth Anything Small (sparse → dense metric) | Unknown | Plausible (**UNVERIFIED**) | M–L | Apache-2.0 (Small) | Potentially High; domain gap with ARCore depth | [repo](https://github.com/DepthAnything/PromptDA) |
| Depth Anything 3 Small/Base (offline keyframes) | Slow (~0.9 s GPU on Pixel 8a) | ~138 ms NPU (S26) | M | Apache-2.0 | Medium–High, offline only | [LiteRT DA3](https://huggingface.co/litert-community/Depth-Anything-3-Small) |
| GLES 3.1 compute plane-sweep MVS on ARCore-posed keyframes (section 4.4b) | Yes at keyframe rate (**UNVERIFIED** timings) | Yes | M–L | own code (avoid OpenMVS AGPL and Niantic NC models) | Medium–High on textured objects: sharper metric depth than 160×120 |  [Kolev 2014](https://openaccess.thecvf.com/content_cvpr_2014/html/Kolev_Turning_Mobile_Phones_2014_CVPR_paper.html) |
| Owned voxel-hashed TSDF + MC replacing Tango3DR (CPU first), confidence- and distance-weighted to tolerate noisy camera-only depth | Yes | Yes | L | own code | High long-term (unlocks everything else) | [Chisel paper](https://www.roboticsproceedings.org/rss11/p40.html) |
| GLES 3.1 compute integration | Yes | Yes | M | own code | Medium: finer voxels at the same frame rate | [AOSP Vulkan/GLES req.](https://source.android.com/docs/core/graphics/implement-vulkan) |
| Vulkan compute integration | Yes (Vulkan 1.1+) | Yes | L | own code | Medium–High | same |
| Loop closure (anchor sub-volumes or RTAB-Map-style pose graph) | Yes | Yes | L | BSD (RTAB-Map w/o nonfree) | High for rooms | [RTAB-Map](https://github.com/introlab/rtabmap) |
| meshoptimizer decimation + binary PLY / glTF export | Yes | Yes | S | MIT | Medium (usability, file size) | [meshoptimizer](https://github.com/zeux/meshoptimizer) |
| Colour-map optimisation or MVS-Texturing after scan | Yes, offline | Yes | M–L | MIT / BSD-3 | High texture quality | [Zhou & Koltun](https://www.cs.princeton.edu/courses/archive/fall16/cos526/papers/zhou14.pdf), [MVS-Texturing](https://github.com/nmoehrle/mvs-texturing) |
| Current screened PoissonRecon | Yes, offline (memory-bound) | Yes | S–M | MIT | Medium (watertight) | [PoissonRecon](https://github.com/mkazhdan/PoissonRecon) |
| On-phone 3DGS training (Brush) + SPZ export | Marginal | Possible (minutes, ~3 GB) | L | Apache-2.0 / MIT | High visual realism, no geometry gain | [Brush](https://github.com/ArthurBrussee/brush) |
| ~~Camera2 DEPTH16 ToF path~~ | **Out of scope**: target phones have no ToF | — | — | — | — | [DEPTH16](https://developer.android.com/reference/android/graphics/ImageFormat#DEPTH16) |
| Depth Pro / UniDepth / Metric3D / Depth Anything V2 Base–Large / SimpleRecon / MVSAnywhere | No | No | — | **Non-commercial or restrictive**: do not ship in a public GitHub release | — | [Depth Pro](https://github.com/apple/ml-depth-pro) |

### 4.9 Recommended roadmap

**Quick wins** (days each, no new dependencies):
1. Fix the build and release pipeline: remove `scanner/local.properties` from git, pin the NDK at r28 or later, move to AGP ≥ 8.5.1, ARCore 1.57 and targetSdk 35. Verify every `.so` for 16 KB alignment (A2, A3). Set up signed GitHub Releases from CI (section 7.3). Port phodina's CI and permission commits and RoellinRacing's `efea274`. Replace Play Store detection with `ArCoreApk.checkAvailability` (T5).
2. Camera-only depth front end: fuse only fresh raw frames, use `AUTOMATIC` depth mode with raw depth, confidence as a weight, the 16-bit or metre APIs, per-image strides, intrinsics back-projection, and the y-interpolation fix. Remove the feature-point gate and the 10 s drop, and use autofocus (R2–R7, R13, T1–T6, T10). Add on-screen guidance to move sideways, since depth from motion needs parallax. Remove the ToF modes and `night_vision` (T7–T9).
3. Texturing input: take the CPU camera image at the highest CPU resolution with image intrinsics, encoded off-thread (R1). Enable libjpeg-turbo NEON (P5).
4. Stability: use one persistent worker thread instead of thread-per-frame and cross-thread unlocks (C1, C2). Replace `exit()` with error propagation (C3). Fix image I/O (C4, C5). Make the post-processing service a foreground service (A4). Use app-specific storage plus MediaStore export (A5).
5. Rendering: VBOs per grid block and `const&` accessors (P1, P2). Write the dataset asynchronously (P3).
6. Export: binary PLY and glTF/GLB, with meshoptimizer decimation (R15).

**Medium** (weeks):
1. An owned voxel-hashed TSDF and marching cubes behind the existing `Tango3DR_*`-shaped adapter, CPU first, with confidence weights. Validate against the old pipeline on recorded datasets, which the app already writes, and against CalculatedCausality's test fixtures.
2. Move integration to GLES 3.1 compute after switching the EGL context to 3.x.
3. Densify keyframes with Depth Anything V2-Small via LiteRT (GPU or NPU), scale-aligned to raw depth (section 4.4 recipe). Ship the model in the APK or download it from GitHub Releases (section 7.1). Evaluate Prompt Depth Anything-Small as a drop-in upgrade.
5. GLES 3.1 compute plane-sweep MVS on ARCore-posed keyframes (section 4.4b), fused with the same weights.
4. Post-scan texture improvement: colour-map optimisation or MVS-Texturing-style view selection with seam levelling. Upgrade PoissonRecon.

**Ambitious** (months):
1. Loop closure and pose graph, with anchor sub-volumes or RTAB-Map-style appearance loop closure and volume re-integration.
2. A Vulkan compute fusion and rendering path.
3. Record & Playback-based "re-scan offline on the phone" with heavier models (DA3, PromptDA-Large if licensable).
4. An optional on-device Gaussian-splat "photoreal" export (Brush-style trainer seeded with TSDF points and ARCore poses, SPZ output) for flagships.

---

## 5. Fork and related-work findings

### 5.1 Method

- `gh api repos/lvonasek/3DLiveScanner/forks --paginate` returned **56 forks**; the repository page reports 55.
- I compared each fork's default branch with upstream `main` through `GET /repos/lvonasek/3DLiveScanner/compare/main...{owner}:3DLiveScanner:{branch}`. I also checked forks with more than one branch.
- 9 forks are ahead on their default branch. One more (OMGeeky) is ahead only on a side branch.
- The other 46 are identical to or behind upstream. `LazyClicks/3DLiveScanner` returned 404.
- Upstream has **issues disabled** (`has_issues: false`) and exactly one pull request ever: [#1 by Sumbera, "Update Android project and compilation"](https://github.com/lvonasek/3DLiveScanner/pull/1), merged as `ea057de`.

### 5.2 Forks with commits ahead (default branch unless noted)

| Fork | Ahead / behind | Last push | What changed | Worth porting? |
|---|---|---|---|---|
| [CalculatedCausality/3DLiveScanner](https://github.com/CalculatedCausality/3DLiveScanner) | 46 / 0 (300 files) | 2026-10-19 | **The largest rework.** It adds an owned reconstruction core (`reconstruction/core.cc`, `ray_fusion.h`, `meshing.h`, `paging.h`, `texturing.cc`; commit [`bac8a72`](https://github.com/CalculatedCausality/3DLiveScanner/commit/bac8a72), +3005 lines) that implements the `Tango3DR_*` C API so existing datasets stay readable. It hardens the capture, data and rendering paths ([`f02f04d`](https://github.com/CalculatedCausality/3DLiveScanner/commit/f02f04d), 57 files, +11997/−1554) and adds optional depth-cleanup primitives ([`db73dbe`](https://github.com/CalculatedCausality/3DLiveScanner/commit/db73dbe)). It ships a strict 16 KB ELF and APK checker (`tools/check_apk_16kb.py`, see `tests/page_alignment/README.md`) and has build variants: a "modern" one with ARCore 1.56.0 and NDK r28c, and a legacy "quality" one. It adds Pixel TPU/NNAPI depth-refinement probes ([`ecbeeee`](https://github.com/CalculatedCausality/3DLiveScanner/commit/ecbeeee), [`ca3216b`](https://github.com/CalculatedCausality/3DLiveScanner/commit/ca3216b)) and Perfetto/ATrace/ADPF performance work. Its own `reconstruction/MIGRATION.md` says: "experimental, not accepted for live scan quality. Moving/revisit scans failed", and states that the core "does not add a new global tracking/loop-closure optimizer". | **Yes, selectively.** It is the best starting point for removing Tango3DR (the adapter idea, the paging design, the 16 KB checker and the tests). Re-validate scan quality yourself. The commit history is very large and heavily documented, so review before adopting. |
| [RoellinRacing/3DLiveScanner](https://github.com/RoellinRacing/3DLiveScanner) | 20 / 0 (119 files) | 2026-11-13 | Build fixes and CI ([`f51b355`](https://github.com/RoellinRacing/3DLiveScanner/commit/f51b355), [`e8269c5`](https://github.com/RoellinRacing/3DLiveScanner/commit/e8269c5)). **ARCore 1.54.0, compileSdk and targetSdk 35, NDK 25.1**, with a `useLegacyPackaging` workaround for 16 KB (their `scanner/app/build.gradle`). A "MAX" UI overhaul with CAD export ([`9ad7057`](https://github.com/RoellinRacing/3DLiveScanner/commit/9ad7057), 69 files). Xiaomi ARCore fixes ([`2154f65`](https://github.com/RoellinRacing/3DLiveScanner/commit/2154f65)). **Depth cleaning** in [`efea274`](https://github.com/RoellinRacing/3DLiveScanner/commit/efea274): stride-aware `ReadDepthPixel`; a 3×3 median filter for automatic depth (outlier rejection with a depth-scaled tolerance and fills only small planar holes); fused depth only on fresh timestamps; and sparse feature points no longer mixed into dense depth. A side branch `codex/full-reengineering-v3` holds 18 of the same commits. | **Yes.** Port `efea274` (it fixes R2, R6 and part of R4) and the ARCore bump. Note that `useLegacyPackaging` does not fix ELF alignment of a 4 KB `.so`. |
| [phodina/3DLiveScanner](https://github.com/phodina/3DLiveScanner) | 29 / 0 (19 files) | 2026-08-20 | Gradle 8.4, AGP 8.2.2, namespace, minSdk 26 (for `MediaMuxer`), targetSdk 33, GitHub Actions CI, release and APK signing, runtime LOCATION and camera permission handling, `MANAGE_EXTERNAL_STORAGE`, and a Samsung Camera2 note (see the commit list on the compare page). | **Yes for the build, CI and permission commits.** Prefer scoped storage over `MANAGE_EXTERNAL_STORAGE`, which Play restricts. |
| [cnd0124-bot/3DLiveScanner](https://github.com/cnd0124-bot/3DLiveScanner) | 23 / 0 (37 files) | 2026-11-02 | DXF export and CI ([`2d5378c`](https://github.com/cnd0124-bot/3DLiveScanner/commit/2d5378c)). A 16-bit raw-to-smoothed depth cascade and an Android 11 package-visibility fix ([`b2451c8`](https://github.com/cnd0124-bot/3DLiveScanner/commit/b2451c8)). Removes the 10 s frame drop and configures automatic depth ([`5dbc59a`](https://github.com/cnd0124-bot/3DLiveScanner/commit/5dbc59a)). Scoped-storage fallback, Galaxy Z Flip tracking fixes, plane-based room modelling, and a diagnostics HUD. | **Partly.** `5dbc59a` and `b2451c8` are small and directly relevant. The rest is device-specific and needs review. |
| [cberranger/3DLiveScanner](https://github.com/cberranger/3DLiveScanner) | 13 / 0 (97 files) | 2026-01-02 | Mostly "misc changes" plus `reconstruction_server.py`: **server-side** processing. A side branch `doc-and-server-plan` adds documentation. | **No.** It goes against the on-device goal. |
| [Super12138/3DLiveScanner](https://github.com/Super12138/3DLiveScanner) | 6 / 0 (4 files) | 2025-10-01 | AGP 8.13.0, Gradle 9.0.0, AR Engine SDK 4.0.0.5, GitHub Actions. | Useful as a data point that current AGP works. |
| [liquescentremedies/3DLiveScanner](https://github.com/liquescentremedies/3DLiveScanner) | 2 / 0 (6 files) | 2026-01-06 | One "refresh dependencies" commit: AGP 8.1.4, Gradle 8.7, compileSdk and targetSdk 35, ARCore 1.44.0, AR Engine 3.15.0.2. | Data point only. |
| [Rishik-Y/3DLiveScanner](https://github.com/Rishik-Y/3DLiveScanner) | 2 / 0 (26 files) | 2025-09-06 | Removes Huawei and "PRO" code. | Only if you drop AR Engine. |
| [luvmdy/3DLiveScanner](https://github.com/luvmdy/3DLiveScanner) | 2 / 3 (diverged) | 2023-07-30 | README links only. | No. |
| [OMGeeky/3DLiveScanner](https://github.com/OMGeeky/3DLiveScanner), branch `live-lan-scan` | 6 / 0 (27 files) | 2026-04-17 | Live scanning over LAN; work in progress, with commit messages like "idk". | No. |

Two names suggest more than they contain. `RobertBeckebans/3DGS_3DLiveScanner` and `nasmastey/3DLiveScannerMeasure` are **identical** to upstream; they have no Gaussian-splatting or measuring code.

### 5.3 The author's related repositories

- The author's public repositories today are `3DLiveScanner`, `lvonasek.github.io`, `XRHackathon` and `Dicom2ColoredOBJ` (`gh api users/lvonasek/repos`).
- The older open-source Tango scanner ("Open Constructor" / `lvonasek/tango`) is **gone**: `gh api repos/lvonasek/tango` returns 404.
- The one mirror found, [Innotechugb/https-github.com-lvonasek-tango](https://github.com/Innotechugb/https-github.com-lvonasek-tango), is empty.
- The Tango C examples that shipped the reconstruction library are archived at [googlearchive/tango-examples-c](https://github.com/googlearchive/tango-examples-c).

### 5.4 Other open-source on-device scanners

- **[RTAB-Map](https://github.com/introlab/rtabmap)** (BSD without OpenCV nonfree, per its [project page](https://introlab.github.io/rtabmap)) is the closest open-source relative. Its Android app ships ARCore, AR Engine and Tango camera back ends (`app/android/jni/CameraARCore.cpp`, `CameraAREngine.cpp`, `CameraTango.cpp`), loop closure, graph optimisation and mesh export. Its loop-closure and pose-graph code is worth borrowing.
- **[ARCore Depth Lab](https://github.com/googlesamples/arcore-depth-lab)** (Apache-2.0, Unity) has raw point-cloud fusion with confidence filtering. It lives under `googlesamples`, not `google-research`, and its README says it is "no longer under active maintenance".
- The **ARCore Raw Depth codelab** ([link](https://codelabs.developers.google.com/codelabs/arcore-rawdepthapi), search result, not opened) shows depth-to-point-cloud conversion with intrinsics.
- **Closed-source references only:** Scaniverse (on-device splats), Polycam and KIRI Engine (not researched).

---

## 6. Language and tech-stack assessment

### 6.1 What the code is written in

Counted on 2026-12-04 with `git ls-files` and `wc -l` over tracked files. "Own code" excludes `third_party/`, `arcore/include/` and `arengine/include/`.

| Language / kind | Files | Lines | Where |
|---|---:|---:|---|
| C++ sources (`.cc`/`.cpp`) | 34 | 11,653 | `common/**`, `scanner/app/src/main/jni/`, `dataset_*` |
| C/C++ headers | 34 | 1,958 | same |
| Java | 40 | 8,372 | `scanner/app/src/main/java/**`, `common/{ar,record,utils}/**`, `night_vision/**` |
| Kotlin | 0 | 0 | — |
| XML (layouts, resources, manifests) | 45 | 3,897 | `*/res/**`, `AndroidManifest.xml` |
| GLSL (separate files) | 2 | 29 | `night_vision/app/src/main/assets/shaders/` only |
| GLSL ES 1.00, inline in C++ strings | — | — | e.g. `common/arcore/camera.cc:31-70`, `common/gl/renderer.cc:3-20`, `common/thread/scene.cc`, `common/editor/effector.cc`; header `#version 100` added at `common/gl/glsl.cc:11` |
| Gradle (Groovy DSL) | 6 | 164 | `scanner/build.gradle`, `scanner/app/build.gradle`, `night_vision/**` |
| ndk-build (`Android.mk`/`Application.mk`) | 4 | 123 | `scanner/app/src/main/jni/`, `arcore/`, `arengine/` (plus `third_party/*/Android.mk`) |
| CMake | 2 | 66 | `dataset_extractor/`, `dataset_viewer/` (desktop tools only) |
| Vendored third-party C/C++ | — | 306,063 | `third_party/` (mostly glm, OpenCV headers, libjpeg-turbo, libpng, PoissonRecon) |

`cloc` is not installed here, so the line counts include blank and comment lines.

The language standards in use are old: Java source level 8 (`scanner/app/build.gradle:35-38`), C++11 (`scanner/app/src/main/jni/Application.mk:2`), and a GLES 2.0 context (`common/utils/com/lvonasek/gles/EGLHelper.java:51`).

### 6.2 Does each choice fit its job?

| Layer | Current | Fit | Notes |
|---|---|---|---|
| UI, lifecycle, permissions, file manager, Sketchfab upload | Java 8, Android Views, XML layouts | **Acceptable, but dated** | Threading is ad hoc: 43 `new Thread(` call sites across the Java sources, and polling loops such as `scanner/app/src/main/java/com/lvonasek/arcore3dscanner/main/Indicators.java:71-74` and `scanner/app/src/main/java/com/lvonasek/arcore3dscanner/ui/Service.java:40-49`, which call `JNI.getEvent` once a second. There is no lifecycle-aware concurrency, which causes the races fixed in the CalculatedCausality fork (section 5). |
| AR session, depth, fusion, meshing, texturing, editing | C++ through JNI, closed Tango3DR | **Right choice** | ARCore and AR Engine have C APIs (`arcore/include/arcore_c_api.h`, `arengine/include/huawei_arengine_interface.h`). The heavy per-pixel and per-voxel work belongs in native code, and every on-device ML runtime has a C or C++ API. The problem is not the language. It is the dialect (C++11, raw `new`/`delete`, global singletons, `exit()` on errors) and the closed core (A1). |
| Rendering | OpenGL ES 2.0, client-side vertex arrays, inline GLSL ES 1.00 | **Outdated** | GLES 2 lacks compute shaders, so GPU fusion and MVS are impossible without a context change. No VBOs are used (P1). Shaders live inside C++ string literals, so they get no syntax checking or tooling. |
| GPU compute (proposed) | none | — | GLES 3.1 compute is the cheapest next step because it shares the EGL context. Vulkan gives more control (async compute, subgroups) at the cost of a renderer rewrite (section 4.6). |
| Build | Gradle Groovy DSL + ndk-build | **Outdated** | ndk-build still works, but LiteRT, ONNX Runtime and most modern NDK libraries are documented for CMake or Prefab first (**UNVERIFIED** for each library). There is no version catalog, and the NDK is not pinned (A3). |
| Desktop tools | C++ with CMake | Fine | They share `common/` sources, which is good for host-side testing of the native core. |

### 6.3 How JNI is used

- **Surface.** There are 34 `static native` methods on one class (`scanner/app/src/main/java/com/lvonasek/arcore3dscanner/main/JNI.java:20-119`) and 33 `JNIEXPORT` functions in `scanner/app/src/main/jni/app.cc:886-1067`. All of them forward to one global `static oc::App app` (`scanner/app/src/main/jni/app.cc:12`).
- **Call granularity.** The design is coarse-grained, which is good. There is one JNI call per rendered frame (`JNI.onGlSurfaceDrawFrame` from `scanner/app/src/main/java/com/lvonasek/arcore3dscanner/main/Main.java:782`). Everything else is user-driven (save, texturize, edit). JNI transition overhead is therefore negligible. No per-pixel or per-vertex data crosses the boundary.
- **Data and ownership.** All scan data (frames, meshes, datasets) is owned by native code. Java never sees buffers, and results come back as files on disk or as a polled status string (`getEvent`, `scanner/app/src/main/jni/app.cc:1049-1057`).
  - Strings travel as `byte[]` and are copied by `jbyteArray2string` (`scanner/app/src/main/jni/app.cc:869-880`), which uses the wrong release mode (C8).
  - The Android `Context` is passed only at session creation (`scanner/app/src/main/jni/app.cc:886-892`).
- **Weaknesses:**
  - There is no handle or object model: the native state is a process-wide singleton, reset by `System.exit` (A4, C7).
  - Locking is implicit (C1).
  - Errors kill the process instead of crossing back to Java (C3).
  - Status uses string polling instead of callbacks.
- **Better boundary for the roadmap:**
  - Have a `nativeCreate()` that returns a `long` handle, and pass it to every call.
  - Hold an explicit `close()` on the Java side.
  - Return error codes or throw Java exceptions with `ThrowNew`.
  - Deliver progress through one callback interface (a cached `jmethodID`, called from native threads attached once).
  - Pass bulk data, if ever needed, through direct `ByteBuffer`s or `AHardwareBuffer`, never `byte[]`.
  - Keep ML inference on the native side: LiteRT, ONNX Runtime and ExecuTorch all have C or C++ APIs. Camera frames and depth already live there, so data does not have to cross JNI twice.

### 6.4 Alternatives considered

| Option | Pros | Cons | Migration cost | Verdict |
|---|---|---|---|---|
| **Java → Kotlin** (incremental) | 100% interop with existing Java. Coroutines and `lifecycleScope` replace the 43 raw threads and polling loops, with structured cancellation. Null-safety. Kotlin is the language Google recommends for Android (**UNVERIFIED** link). | Build gets the Kotlin plugin. Team must know Kotlin. | Low per file. Convert file by file, starting with `Service.java`, `Indicators.java`, `Editor.java` and `FileManager.java`. | **Do it, gradually.** Write new code in Kotlin and convert the concurrency-heavy classes first. |
| **Jetpack Compose UI** | Modern UI, less XML | The camera/GL view needs interop wrappers (`AndroidView`). It is a full UI rewrite of about 3.9k lines of XML plus the activity code, with no effect on scan quality. | High | **Not worth it now.** Revisit only if the UI is redesigned anyway. |
| **C++11 → C++17/20** | RAII (`unique_ptr`), `std::optional`, `std::span`, `std::jthread`/`stop_token`, `std::scoped_lock`, structured bindings. Fixes most C-series bugs by construction. NDK r28 supports C++20 (**UNVERIFIED** exact level). | None of substance | Low. Flip `-std=` and modernise while touching code. Add `-Wall -Werror`, clang-tidy and HWASan/ASan builds. | **Do it now.** |
| **Rust via JNI for the native core** | Memory and thread safety, which would remove whole bug classes (C1–C9). Good crates exist (`jni`, `ndk`); Brush (section 4.7) is Rust on Android. | ARCore and AR Engine are C APIs, so bindings must be written and maintained. OpenCV, libpng, turbojpeg and LiteRT would need FFI. The existing 13.6k lines of C++ would be rewritten, and the toolchain gets more complex. | High | **Not worth it** for the existing core. Consider Rust only for a *new*, isolated component (for example a splat trainer built on Brush), behind its own JNI or C ABI. |
| **OpenGL ES 2 → 3.1/3.2** | Compute shaders for TSDF integration and plane-sweep MVS, VBOs/VAOs, instancing. Same EGL context as ARCore's camera texture. Every Vulkan-capable Android device supports GLES 3.1+ ([AOSP](https://source.android.com/docs/core/graphics/implement-vulkan)). | Shaders must move to `#version 310 es`. | Medium | **Do it** (prerequisite for sections 4.4b and 4.6). |
| **Vulkan compute (and renderer)** | Explicit control, async compute, better on modern drivers. ARCore has a full Vulkan C sample since 1.51 ([releases](https://github.com/google-ar/arcore-android-sdk/releases)). | Verbose. Renderer rewrite. Driver quality varies on older phones. | High | **Later, optional.** Only if GLES compute becomes the bottleneck. |
| **ndk-build → CMake; Groovy → Kotlin DSL with version catalog** | Matches current NDK and AGP documentation. Easier to consume LiteRT/ONNX prebuilts and `find_package`. | Rewriting about 15 `Android.mk` files, including `third_party` | Low–Medium | **Do it** during the build modernisation (A3). |
| **GLSL in separate files** (assets or `#embed`-style generated headers) | Syntax checking with glslang, editor support, reuse between GLES and Vulkan (via SPIR-V cross-compilation) | A small build step | Low | **Do it** when moving to GLES 3.1. |

**How each option fits the ML runtimes:**
- LiteRT (`CompiledModel` C++ API with GPU and NPU accelerators, [docs](https://developers.google.com/edge/litert/next/npu)), ONNX Runtime (C/C++ API, [QNN EP](https://onnxruntime.ai/docs/execution-providers/QNN-ExecutionProvider.html)) and ExecuTorch ([repo](https://github.com/pytorch/executorch)) can all be called from the existing C++ core with no extra JNI hops. They also all ship Kotlin or Java APIs, but those would force camera frames to cross JNI.
- NNAPI is deprecated ([migration guide](https://developer.android.com/ndk/guides/neuralnetworks/migration-guide)), so avoid new NNAPI code paths.
- Rust can call LiteRT through its C API, but there are no maintained official bindings (**UNVERIFIED**).

### 6.5 Verdict

- **Keep:**
  - C++ for everything per-pixel, per-voxel and per-vertex, and for ML inference.
  - Java interop with Kotlin.
  - The coarse-grained JNI design.
  - The desktop CMake tools, as a host test harness.
- **Migrate, in order:**
  1. The build: CMake, Kotlin DSL, version catalog, pinned NDK r28+, and C++17 now (C++20 where the NDK allows).
  2. C++ hygiene: RAII, a persistent worker with a queue, error codes instead of `exit()`, and sanitiser CI.
  3. The JNI boundary: a handle-based API with callbacks instead of polling.
  4. GLES 2 → GLES 3.1, with shaders in files. This unlocks GPU fusion and MVS.
  5. Java → Kotlin incrementally, starting with services and threading code.
  6. Only then, and only if needed, Vulkan.
- **Not worth it:**
  - Rewriting the native core in Rust.
  - A Compose rewrite of the UI.
  - Moving inference to the Java/Kotlin layer.
  - Adding a second ML runtime before one works well. Pick LiteRT first: it has a Google-maintained GPU/NPU path.

---

## 7. Distribution through GitHub only (sideloaded APKs)

The app will not be on the Play Store. That removes Play's target-SDK policy (section 3.1 A2) and Play's install filtering (A6). It also means no Play Asset Delivery, Play Feature Delivery, Play Integrity or Play Billing. Everything must be in the APK or fetched by the app itself.

### 7.1 ML models and other large assets

- **Size.** Depth Anything V2-Small is about 94 MB as float32 at 518×518 ([Qualcomm AI Hub card](https://huggingface.co/qualcomm/Depth-Anything-V2)). The LiteRT DA3-Small build is about 55 MB in FP16 ([LiteRT card](https://huggingface.co/litert-community/Depth-Anything-3-Small)). INT8 or w8a16 builds are roughly 2–4× smaller (**UNVERIFIED** exact sizes). The ARCore native libraries add several MB, and Tango3DR is 17.9 MB (arm64).
- **Options:**
  1. **Bundle in the APK.** Fully offline and the simplest option, but every update re-downloads the model.
  2. **Download on first use from a GitHub Release asset.** Each release file may be up to 2 GiB, and releases have no total-size or bandwidth limit ([GitHub Docs: About releases](https://docs.github.com/en/repositories/releasing-projects-on-github/about-releases)). This keeps the APK small and lets models update separately.
- **Recommendation:** ship two APKs per release.
  - `scanner-full.apk` bundles the INT8 model and works fully offline.
  - `scanner-lite.apk` has no model. It offers a one-time download from the matching GitHub Release, pinned by SHA-256 and resumable, and falls back to ARCore-only depth.
  - A model download is a file fetch, not cloud *processing*, so the "on-phone only" goal holds. The app already declares `INTERNET` (`scanner/app/src/main/AndroidManifest.xml:10`).
  - Store models in `filesDir`, verify the hash before loading, and never execute downloaded code.

### 7.2 ARCore and AR Engine on a sideloaded install

- **ARCore is a separate app.** "Google Play Services for AR" (`com.google.ar.core`) must be on the device. The app declares ARCore as *optional* (`scanner/app/src/main/AndroidManifest.xml:128`), so it must request installation itself. It already does this with `ArCoreApk.requestInstall` (`common/ar/com/lvonasek/utils/Compatibility.java:75-80`), which goes through the Play Store ([Enable ARCore, NDK](https://developers.google.com/ar/develop/c/enable-arcore); [ArCoreApk reference](https://developers.google.com/ar/reference/c/group/arcoreapk)).
- **Phones with Google services and the Play Store:** sideloading the app changes nothing. The install prompt works because it installs ARCore, not the app.
- **Phones without the Play Store but with Google-certified hardware** (custom ROMs, or users who removed Play):
  - Google publishes the ARCore APK as a GitHub release asset, for example `Google_Play_Services_for_AR_1.57.0.apk` at 87.7 MB ([1.57.0 release](https://github.com/google-ar/arcore-android-sdk/releases/tag/1.57.0), asset list read through the API).
  - ARCore's reference states that sideloading ARCore onto **unsupported** devices does not work, and that session creation can fail even if `checkAvailability` reports it installed ([ArCoreApk reference](https://developers.google.com/ar/reference/c/group/arcoreapk)).
  - So the app should link to that APK only for devices on the [supported-devices list](https://developers.google.com/ar/devices). Without Play, ARCore will not auto-update.
- **Phones without Google services (Huawei/Honor):** use the AR Engine path (`HUAWEI_SFM`). AR Engine requires Huawei's "AR Engine" service app, and the code already calls `HwArEnginesApk_requestInstall` (`common/arcore/arengine.cc:16-26`). Note that the constructor returns early when an install is requested, leaving `ar_session_` null (`common/arcore/arengine.cc:23-24`, `common/arcore/arengine.h:67`). The next call would crash, so add a "retry after install" state.
- **Fix the detection logic for sideloading (T5).** Today the app treats "no Play Store app" as "use Huawei" and "no Google depth" (`common/ar/com/lvonasek/utils/Compatibility.java:109-121,177-179`). Instead:
  1. Call `ArCoreApk.checkAvailability`.
  2. Fall back to AR Engine only if `Build.MANUFACTURER` is Huawei or Honor and AR Engine is available.
  3. Otherwise show a clear "ARCore not available on this device" screen.
- **Optional build flavours:** `arcore` and `huawei` product flavours would drop the unused SDK from each APK and simplify licensing (section 7.4). On GitHub this is cheap because you can publish both.

### 7.3 Release pipeline

1. **CI build.** A GitHub Actions workflow runs on tags:
   - JDK 17, the pinned NDK (r28+), `./gradlew assembleRelease`.
   - The 16 KB alignment check (`zipalign -c -P 16 -v 4`, plus an ELF `p_align` check like the one used for this report, or CalculatedCausality's `tools/check_apk_16kb.py`).
   - `apksigner verify`.

   phodina, Super12138, RoellinRacing and cnd0124-bot already have workflows to start from (section 5).
2. **Signing.** Store the keystore as a base64 repository secret, with alias and passwords as secrets, and decode it in the job. **Never change the key**: sideloaded users can only update if the signature matches. RoellinRacing made this mistake once and fixed it ([`5a7d4b7`](https://github.com/RoellinRacing/3DLiveScanner/commit/5a7d4b7), "keep sideload update signature stable"). Keep an offline backup of the key.
3. **Publishing.** Use `gh release create vX.Y.Z app-*.apk SHA256SUMS`. Derive `versionCode` from the tag; the current value is hard-coded in `scanner/app/src/main/AndroidManifest.xml:4-5`.
4. **Updates.** Add an in-app check against `GET /repos/{owner}/{repo}/releases/latest` (unauthenticated, rate-limited; check at most daily) that opens the release page. Power users can track releases with [Obtainium](https://github.com/ImranR98/Obtainium), a GPL-3.0 app updater for GitHub releases (licence read through the API).
5. **ABI splits.** The app is arm64-v8a only (`scanner/app/build.gradle:15-17`), so one APK per flavour is enough. Add `splits { abi { … } }` only if you add `x86_64` for emulators. (The bundled armeabi-v7a libraries are dead weight in the repo, A7.)
6. **F-Droid and IzzyOnDroid.**
   - F-Droid's [inclusion policy](https://f-droid.org/en/docs/Inclusion_Policy/) requires buildable free software and rejects proprietary dependencies such as Google Play Services. ARCore, the AR Engine SDK and the closed Tango3DR binary make the current app ineligible for the main F-Droid repo.
   - IzzyOnDroid's [policy](https://izzyondroid.org/docs/general/AppInclusionPolicy/) asks for FOSS but says some proprietary components "might be tolerable if they are essential for the app's core functionality". Whether ARCore qualifies is **UNVERIFIED**, so ask the maintainers.
   - Replacing Tango3DR with open code (A1) is a prerequisite for either.

### 7.4 Licences for public distribution

The repository is **Apache-2.0** (`LICENSE`; GitHub API `license: Apache-2.0`). An Apache-2.0 app may include permissive code (MIT, BSD, Apache), but not GPL/AGPL code without relicensing the whole binary, and not non-commercial material without passing NC restrictions to users and forks.

**Bundled today:**

| Component | Licence | Status / action |
|---|---|---|
| glm (`third_party/glm`) | MIT (`third_party/glm/copying.txt`) | OK |
| libjpeg-turbo | IJG / BSD-3 / zlib (per `NOTICE.txt`, `third_party/README.md:4`) | OK; enable SIMD (P5) |
| libpng **1.6.15** (`third_party/libpng/include/png.h:425`) | libpng licence | Licence OK, but **outdated and vulnerable**. CVE-2015-8126 (buffer overflow in `png_get_PLTE` and `png_set_PLTE`, fixed fully in 1.6.20; [Red Hat bug](https://bugzilla.redhat.com/show_bug.cgi?id=1281757), [oss-security](https://openwall.com/lists/oss-security/2015/12/03/6)). The app calls `png_get_PLTE` when importing user PNGs (`common/data/image.cc:592`). Upgrade. |
| OpenCV 4.5.1 | Apache-2.0 (4.5.0+) | OK |
| PoissonRecon (bundled) | MIT (`third_party/poisson/LICENSE.txt`) | OK |
| delaunay-triangulation (`third_party/delaunay`) | README claims MIT (`third_party/README.md:2`). Upstream was **MIT until 2020-10-01, then GPLv3** (commit `738b40d`, "Update license to GPLv3", in [Bl4ckb0ne/delaunay-triangulation](https://github.com/Bl4ckb0ne/delaunay-triangulation)). The bundled copy has no licence notice and is modified (`dln::Vector2` carries an extra point, `common/tango/retango.cc:542`). | Confirm it comes from the MIT era (the repo was added on 2023-05-22, but the code is older, so provenance is **UNVERIFIED**). Add the MIT notice. **Never update it from upstream.** Or replace it with own code. |
| Tango3DR binary | Closed; README says "Apache License v2" (`third_party/README.md:11`) | Redistribution terms **UNVERIFIED**, and the binary is not FOSS. Replace it (A1). |
| ARCore SDK (`com.google.ar:core`) and prebuilt `.so` | Proprietary Google SDK. The SDK repo's GitHub licence field is "NOASSERTION". | Redistribution inside apps is the normal use. Exact terms are **UNVERIFIED** here: read the SDK's licence or terms file in the AAR before release. |
| Huawei AR Engine SDK and `.so` | Proprietary Huawei terms | Same as ARCore |
| Google VR `sdk-base-1.190.0.aar` | [googlevr/gvr-android-sdk](https://github.com/googlevr/gvr-android-sdk) is archived; licence field NOASSERTION | Drop the VR activities (A7) |
| Retrofit, AppAuth | Apache-2.0 ([retrofit](https://github.com/square/retrofit), [AppAuth-Android](https://github.com/openid/AppAuth-Android)) | OK |
| jcodec | BSD-2-Clause ([jcodec](https://github.com/jcodec/jcodec)) | OK |

**Recommended additions (from section 4):**

| Component | Licence | OK to ship on GitHub with Apache-2.0? |
|---|---|---|
| Depth Anything V2 **Small** | Apache-2.0 | **Yes** |
| Depth Anything V2 Base / Large / Giant | CC-BY-NC-4.0 | **No** |
| Depth Anything 3 Small / Base | Apache-2.0 | **Yes** |
| Depth Anything 3 Large / Giant / Nested | CC BY-NC 4.0 | **No** |
| Prompt Depth Anything Small checkpoint | Apache-2.0 | **Yes**. The Large checkpoint licence is **UNVERIFIED**. |
| Video Depth Anything Small | Apache-2.0 | Yes (Base and Large are NC) |
| Apple Depth Pro, UniDepth, Metric3D weights | Restrictive, NC or unstated | **No** |
| SimpleRecon, MVSAnywhere (Niantic) | "All rights reserved", non-commercial | **No** |
| OpenMVS | AGPL-3.0 | **No**, unless the whole app becomes AGPL |
| COLMAP | new BSD | Yes, but its PatchMatch is CUDA-only |
| meshoptimizer, SPZ, PoissonRecon (current) | MIT | Yes |
| MVS-Texturing | BSD-3-Clause (heavy deps: check each) | Yes |
| Brush | Apache-2.0 | Yes |
| RTAB-Map | BSD-style; nonfree OpenCV modules excluded | Yes, without SURF/SIFT-nonfree |
| LiteRT, ONNX Runtime, ExecuTorch | Apache-2.0 / MIT / BSD (**UNVERIFIED** per runtime package) | Yes |

**Obligations:**
- Ship the full `LICENSE` and `NOTICE` texts plus every third-party licence inside the APK, for example in an "Open-source licences" screen.
- Keep model licence files next to downloaded models.
- State clearly in the README that the APK contains proprietary SDKs (ARCore, AR Engine, and Tango3DR until it is replaced).

### 7.5 targetSdk without the Play Store

- **Floor.** Android 15 blocks installing apps that target below API 24 ([Android 15 behaviour changes](https://developer.android.com/about/versions/15/behavior-changes-all)). ARCore-required apps also need minSdk 24 (research notes; [devices page](https://developers.google.com/ar/devices)).
- **Recommendation: `targetSdk 35`, `minSdk 24`.**
  - 35 brings current permission and behaviour semantics without Play pressure.
  - Plan for **edge-to-edge enforcement** in the camera UI. It applies to apps targeting 35, and opting out is no longer possible at 36 ([Android 15 changes](https://developer.android.com/about/versions/15/behavior-changes-15)).
  - **Foreground-service types** are required from target 34 (general knowledge; Android 14 behaviour-change page not opened, **UNVERIFIED**). This lines up with fixing A4.
  - Scoped storage is unavoidable at any modern target, which lines up with A5.
  - Move to 36 once the UI handles insets.
- **Install UX on GitHub.** Users must allow "install unknown apps" for their browser or file manager. Document this in the README together with the APK's SHA-256 and signing-certificate fingerprint.

---

## 8. Sources

### Primary sources: SDKs, platform and policy
- ARCore SDK releases: https://github.com/google-ar/arcore-android-sdk/releases (1.57.0, 1.56.0, 1.37.0 tags linked above)
- ARCore C API, ArFrame: https://developers.google.com/ar/reference/c/group/ar-frame
- ARCore C API, ArConfig: https://developers.google.com/ar/reference/c/group/ar-config
- ARCore Depth overview: https://developers.google.com/ar/develop/depth
- ARCore camera configs (C): https://developers.google.com/ar/develop/c/camera-configs (not opened by me; standard ARCore doc page)
- ARCore Recording & Playback (C): https://developers.google.com/ar/develop/c/recording-and-playback/developer-guide
- ARCore supported devices: https://developers.google.com/ar/devices
- Bundled ARCore header: `arcore/include/arcore_c_api.h:1200-1243` (depth modes), `arcore/include/arcore_c_api.h:3929-3938` and `arcore/include/arcore_c_api.h:4085-4099` (deprecations), `arcore/include/arcore_c_api.h:4046-4057` (raw depth update rate)
- Android 16 KB page sizes: https://developer.android.com/guide/practices/page-sizes
- 16 KB Play requirement announcement: https://android-developers.googleblog.com/2025/05/prepare-play-apps-for-devices-with-16kb-page-size.html
- Play target API level requirements: https://support.google.com/googleplay/android-developer/answer/11926878?hl=en and https://developer.android.com/google/play/requirements/target-sdk (dates taken from search summaries)
- `ImageFormat` (DEPTH16, DEPTH_POINT_CLOUD): https://developer.android.com/reference/android/graphics/ImageFormat
- `CameraMetadata` (DEPTH_OUTPUT): https://developer.android.com/reference/android/hardware/camera2/CameraMetadata
- NNAPI migration guide (deprecated in Android 15): https://developer.android.com/ndk/guides/neuralnetworks/migration-guide
- LiteRT NPU: https://developers.google.com/edge/litert/next/npu
- ONNX Runtime QNN EP: https://onnxruntime.ai/docs/execution-providers/QNN-ExecutionProvider.html
- ExecuTorch: https://github.com/pytorch/executorch
- AOSP Vulkan requirements: https://source.android.com/docs/core/graphics/implement-vulkan
- Huawei AR Engine Maven metadata: https://developer.huawei.com/repo/com/huawei/hms/arenginesdk/maven-metadata.xml
- Tango C examples (archived): https://github.com/googlearchive/tango-examples-c

### Models and papers
- Depth Anything V2: https://github.com/DepthAnything/Depth-Anything-V2; Qualcomm AI Hub card: https://huggingface.co/qualcomm/Depth-Anything-V2
- Depth Anything 3: https://github.com/ByteDance-Seed/Depth-Anything-3, https://arxiv.org/abs/2511.10647; LiteRT build: https://huggingface.co/litert-community/Depth-Anything-3-Small
- Prompt Depth Anything: https://github.com/DepthAnything/PromptDA, https://huggingface.co/depth-anything/prompt-depth-anything-vits
- Video Depth Anything: https://github.com/DepthAnything/Video-Depth-Anything
- Apple Depth Pro: https://github.com/apple/ml-depth-pro, https://arxiv.org/abs/2410.02073, https://huggingface.co/apple/DepthPro
- UniDepth: https://github.com/lpiccinelli-eth/UniDepth; Metric3D: https://github.com/YvanYin/Metric3D; MiDaS: https://github.com/isl-org/MiDaS
- PocketGS: https://arxiv.org/abs/2601.17354; Brush: https://github.com/ArthurBrussee/brush; SPZ: https://github.com/nianticlabs/spz; splatkit: https://github.com/Xget7/splatkit; Scaniverse: https://radiancefields.com/platforms/scaniverse
- Voxel hashing: https://github.com/niessner/VoxelHashing; Chisel paper: https://www.roboticsproceedings.org/rss11/p40.html; OpenChisel: https://github.com/personalrobotics/OpenChisel
- Open3D VoxelBlockGrid: https://www.open3d.org/docs/release/tutorial/t_reconstruction_system/voxel_block_grid.html (timed out in my 2026-12-04 link check; the research notes report it was opened); VDBFusion: https://github.com/PRBonn/vdbfusion
- InfiniTAM licence: https://api.github.com/repos/victorprad/InfiniTAM/license; ElasticFusion licence: https://raw.githubusercontent.com/mp3guy/ElasticFusion/master/LICENSE.txt
- Flying Edges: https://www.kitware.com/really-fast-isocontouring/
- meshoptimizer: https://github.com/zeux/meshoptimizer; PoissonRecon: https://github.com/mkazhdan/PoissonRecon; MVS-Texturing: https://github.com/nmoehrle/mvs-texturing; colour-map optimisation paper: https://www.cs.princeton.edu/courses/archive/fall16/cos526/papers/zhou14.pdf
- RTAB-Map: https://github.com/introlab/rtabmap, https://introlab.github.io/rtabmap; ARCore Depth Lab: https://github.com/googlesamples/arcore-depth-lab

### Forks and upstream (GitHub API, 2026-12-04)
- Upstream: https://github.com/lvonasek/3DLiveScanner and PR https://github.com/lvonasek/3DLiveScanner/pull/1
- Forks: https://github.com/CalculatedCausality/3DLiveScanner, https://github.com/RoellinRacing/3DLiveScanner, https://github.com/phodina/3DLiveScanner, https://github.com/cnd0124-bot/3DLiveScanner, https://github.com/cberranger/3DLiveScanner, https://github.com/Super12138/3DLiveScanner, https://github.com/liquescentremedies/3DLiveScanner, https://github.com/Rishik-Y/3DLiveScanner, https://github.com/luvmdy/3DLiveScanner, https://github.com/OMGeeky/3DLiveScanner
- Fork compare: `https://github.com/lvonasek/3DLiveScanner/compare/main...<owner>:3DLiveScanner:main`

### Added for the camera-only, language and GitHub-distribution revisions
- ARCore depth limits: https://developers.google.com/ar/develop/depth and https://developers.google.com/ar/develop/java/depth/raw-depth (search results)
- Kolev et al., CVPR 2014: https://openaccess.thecvf.com/content_cvpr_2014/html/Kolev_Turning_Mobile_Phones_2014_CVPR_paper.html; MobileFusion (ISMAR 2015): https://ori.ox.ac.uk/media/5802/2015ismar_ondruska.pdf (search result)
- COLMAP: https://github.com/colmap/colmap; OpenMVS: https://github.com/cdcseacave/openMVS; SimpleRecon: https://github.com/nianticlabs/simplerecon; MVSAnywhere: https://github.com/nianticlabs/mvsanywhere (licences read through the GitHub API)
- Enable ARCore (NDK): https://developers.google.com/ar/develop/c/enable-arcore; ArCoreApk reference: https://developers.google.com/ar/reference/c/group/arcoreapk
- ARCore 1.57.0 release assets (ARCore APK): https://github.com/google-ar/arcore-android-sdk/releases/tag/1.57.0
- GitHub releases limits: https://docs.github.com/en/repositories/releasing-projects-on-github/about-releases
- F-Droid inclusion policy: https://f-droid.org/en/docs/Inclusion_Policy/; IzzyOnDroid inclusion policy: https://izzyondroid.org/docs/general/AppInclusionPolicy/; Obtainium: https://github.com/ImranR98/Obtainium
- Android 15 behaviour changes (all apps / targeting 15): https://developer.android.com/about/versions/15/behavior-changes-all, https://developer.android.com/about/versions/15/behavior-changes-15
- delaunay-triangulation licence history: https://github.com/Bl4ckb0ne/delaunay-triangulation (commit `738b40d`, 2020-10-01)
- libpng CVE-2015-8126: https://bugzilla.redhat.com/show_bug.cgi?id=1281757, https://openwall.com/lists/oss-security/2015/12/03/6
- Dependency licences: https://github.com/square/retrofit, https://github.com/openid/AppAuth-Android, https://github.com/jcodec/jcodec, https://github.com/googlevr/gvr-android-sdk

### Weaker sources (search results, not opened)
- Sony Xperia 1 V drops ToF: https://m.gsmarena.com/sony_xperia_1_v-review-2567p6.php
- ARCore Raw Depth codelab: https://codelabs.developers.google.com/codelabs/arcore-rawdepthapi

The full research notes, with a source tag on every fact, are in the shared notes folder: `api-research-notes.md` in this session group's side-session notes directory.
