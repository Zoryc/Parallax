# Parallax

Parallax is a 3D scanner for Android phones that have **only a camera**: no LiDAR and no ToF depth sensor.
Walk around an object or a room and Parallax builds a textured 3D model on the phone while you scan.
Everything is processed on the phone. There is no account, no cloud processing and no upload.

Depth comes from parallax: the camera sees the scene from slightly different positions as you move,
and ARCore turns those views into depth. An optional **AI depth** pass can add depth for surfaces ARCore
missed, after the scan, also on the phone.

> **Based on 3D Live Scanner by Luboš Voňásek (https://github.com/lvonasek/3DLiveScanner), Apache-2.0.**
> Parallax is an independent, modified version. It is not made or endorsed by the original author.
> See [Credits and licence](#credits-and-licence).

## Install

1. Check that your phone supports ARCore: [ARCore supported devices](https://developers.google.com/ar/devices).
   **ARCore (Google Play Services for AR) is required.** On most phones it is already installed or the app
   asks to install it. Without the Play Store, install Google's APK from
   [ARCore releases](https://github.com/google-ar/arcore-android-sdk/releases/latest).
2. Download `Parallax-vX.Y.Z.apk` from [Releases](https://github.com/Zoryc/Parallax/releases).
   `SHA256SUMS` next to it lets you check the download.
3. Open the APK on the phone and allow your browser or file manager to install unknown apps when Android asks.

Parallax needs Android 8.0 or later on a 64-bit (arm64) phone. It is distributed only through GitHub
Releases, not through the Play Store. Updates install over the old version because every release is
signed with the same key.

Parallax has its own app ID (`io.github.zoryc.parallax`), so it installs **next to** 3D Live Scanner
instead of replacing it.

## Features

- **Live scanning** of objects, rooms and outdoor scenes, with a textured mesh while you scan.
  Camera-only depth from the ARCore Depth API, with depth cleaning and confidence filtering.
- **Face scanning** with the front camera.
- **Capture a dataset** to process later, on the phone.
- **Optional AI depth** (off by default, in Settings). After the scan, Depth Anything V2 Small runs on the
  phone's GPU through LiteRT and fills gaps in the ARCore depth. The model (about 99 MB) is downloaded
  once from this project's GitHub release, only when you turn the option on, and checked with SHA-256.
- **Model viewer and editor**: orbit, first-person and top views, distance measuring, cut and clean up,
  Cardboard VR view.
- **Export and share**: OBJ (with MTL and texture), binary PLY, glTF binary (.glb), screenshots and videos.
- **Import scans from another folder** (Settings): copies models and datasets, for example from
  `Documents/3D Live Scanner`, into Parallax's folder, keeping your subfolders. It runs in the
  background with a notification you can cancel from. Models that are already there are skipped.

Models are saved in `Documents/Parallax` on the phone.

## Privacy

Parallax does not collect, send or store data anywhere other than on your phone.
It has no analytics, no crash reporting, no ads and no account.
It uses the network only when you ask it to:

- **AI depth model download.** This fetches one file from this repository's GitHub release.
- **Online converter.** If you choose it in the share menu, an in-app browser opens a third-party
  website (anyconv.com) and gives it the model you share.
- **Links.** Help and ARCore links open in your browser.

ARCore is Google's service and has its own terms. On Huawei phones without ARCore, Huawei AR Engine
is used instead.

## Troubleshooting

**"The app cannot work properly" / the scan cannot be saved to Documents/Parallax.**
On Android 11 and later, an app can only change the files it created itself. This happens if
`Documents/Parallax` (or a file in it) was created by an earlier Parallax install that was uninstalled,
or that had a different signing key. To fix it:

1. Rename `Documents/Parallax` with a file manager app, for example to `Parallax-old`.
2. Start Parallax again. It creates a new folder.
3. Use **Settings → Import scans from another folder…** and pick the renamed folder to copy your models back.

**Old 3D Live Scanner models.** Parallax cannot read `Documents/3D Live Scanner` directly, because those
files belong to another app. Use **Settings → Import scans from another folder…** and pick that folder.
The originals are not changed.

## Build

Requirements: JDK 17, the Android SDK (platform 35, build-tools 35.0.0) and NDK r28c (`28.2.13676358`).
Gradle and AGP come with the wrapper.

```sh
cd scanner
./gradlew assembleDebug lintDebug          # debug APK: app/build/outputs/apk/debug/app-debug.apk
./gradlew assembleRelease                  # release APK, see docs/RELEASING.md for signing
python3 ../tools/check_16kb.py app/build/outputs/apk/debug/app-debug.apk   # 16 KB page-size check
```

On Windows, use `tools\build.ps1`. It also works when the repository path contains a space, which
ndk-build cannot handle:

```powershell
powershell -ExecutionPolicy Bypass -File tools\build.ps1 -Tasks "assembleDebug assembleRelease lintDebug"
```

GitHub Actions builds a debug APK, runs lint and the 16 KB check on every push and pull request.
It builds a signed release on every `v*` tag ([.github/workflows/build.yml](.github/workflows/build.yml)).

- [docs/TESTING.md](docs/TESTING.md): building, phone and emulator testing, and test results.
- [docs/RELEASING.md](docs/RELEASING.md): signing key, repository secrets, releases and the AI model asset.
- [docs/REVIEW_AND_RESEARCH.md](docs/REVIEW_AND_RESEARCH.md): code review of the original app and research behind the changes.

## Repository layout

- `scanner/`: the Android app (Java UI, C++ through JNI, ndk-build).
- `common/`: native and Java code shared by the app (reconstruction, AR back ends, export, AI depth).
- `arcore/`, `arengine/`: ARCore and Huawei AR Engine SDK files.
- `third_party/`: bundled libraries and their licences. See [third_party/README.md](third_party/README.md).
- `tools/`: build, 16 KB check, export checks, mesh statistics and AI-model tooling (desktop only, not in the app).
- `dataset_extractor/`, `dataset_viewer/`: Linux programs that read datasets captured by the app.
- `branding/parallax/`: the app icon sources. Parallax uses concept 02, "Facet".

## Credits and licence

Parallax is based on **3D Live Scanner** by **Luboš Voňásek**
(https://github.com/lvonasek/3DLiveScanner), licensed under the Apache License 2.0.
Parallax is a modified version. The changes are listed in the git history of this repository.
Parallax also includes depth-cleaning code adapted from
[RoellinRacing/3DLiveScanner](https://github.com/RoellinRacing/3DLiveScanner) (Apache-2.0).

Licensed under the [Apache License 2.0](LICENSE). See [NOTICE.txt](NOTICE.txt) for attributions and
for the licences of bundled third-party code.

**Closed-source libraries.** The app links a few libraries that are distributed as binaries only:

- Google ARCore
- Google Tango3D Reconstruction (Tango3DR)
- Huawei AR Engine

Tango3DR comes from Google's archived Tango SDK. Its source code is not available, so it can't be rebuilt
or changed; the build only fixes its symbol table so that it links (see `scanner/app/build.gradle`).
[third_party/README.md](third_party/README.md) lists these libraries and their licences.

The AI-depth model, Depth Anything V2 Small, is Apache-2.0 (Lihe Yang et al.). It is not in this
repository or in the APK. It is published as a release asset of this repository.
