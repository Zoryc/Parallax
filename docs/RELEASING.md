# Releasing Parallax

Parallax is distributed only as signed APKs on [GitHub Releases](https://github.com/Zoryc/Parallax/releases).
The workflow [.github/workflows/build.yml](../.github/workflows/build.yml) does the work:

- **Every push and pull request.** It builds the debug APK, runs lint and checks 16 KB page alignment.
  The debug APK and the lint report are uploaded as workflow artifacts. This job uses no secrets.
- **Every tag `vX.Y.Z`.** It builds a release APK signed with *your* key from the repository secrets.
  It checks the APK (16 KB, zipalign, signature) and creates a GitHub Release with
  `Parallax-vX.Y.Z.apk`, `SHA256SUMS` and the signing certificate's SHA-256 in the notes.
  versionName is `X.Y.Z`. versionCode is `X*1000000 + Y*1000 + Z`, so every release must have a
  higher tag than the last.

## 1. Create the signing key (once)

> **The key must never change, and it must be backed up.**
> Android installs an update only when it is signed with the same key as the installed app.
> If the key is lost or replaced, nobody can update: every user has to uninstall Parallax, which deletes
> its app data, and then install it again.
> Keep at least two offline copies of the keystore file and its passwords, for example on a USB stick
> and in a password manager. Never commit the keystore or put it anywhere public.

`keytool` comes with JDK 17 (`%LOCALAPPDATA%\Android\jdk\jdk-17...\bin\keytool.exe` on this PC, or the
JDK inside Android Studio). Run it in a folder that is **not** inside the repository:

```powershell
keytool -genkeypair -v -keystore parallax-release.jks -storetype PKCS12 -alias parallax -keyalg RSA -keysize 4096 -validity 36500
```

It asks for a keystore password and your name/organisation for the certificate. These details are
visible to anyone who inspects the APK, so a project name such as "Parallax" is enough.
With a PKCS12 keystore the key password is the same as the keystore password.

Write down:

- the keystore password;
- the alias (`parallax` in the command above);
- the key password (the same as the keystore password for PKCS12).

## 2. Add the four repository secrets (once)

Base64-encode the keystore. The result is one long line in a text file:

```powershell
[Convert]::ToBase64String([IO.File]::ReadAllBytes("$PWD\parallax-release.jks")) | Set-Content -NoNewline parallax-release.jks.b64
```

(Linux/macOS: `base64 -w0 parallax-release.jks > parallax-release.jks.b64`; on macOS `base64 -i parallax-release.jks`.)

On GitHub, open **Zoryc/Parallax → Settings → Secrets and variables → Actions → New repository secret**
and add:

| Name | Value |
|---|---|
| `SCANNER_KEYSTORE_BASE64` | the whole content of `parallax-release.jks.b64` |
| `SCANNER_KEYSTORE_PASSWORD` | the keystore password |
| `SCANNER_KEY_ALIAS` | `parallax` (or the alias you chose) |
| `SCANNER_KEY_PASSWORD` | the key password (for PKCS12, the keystore password again) |

Delete `parallax-release.jks.b64` afterwards. Keep the `.jks` and its backups.

The names start with `SCANNER_` because the Gradle signing config reads the same names
(see `scanner/app/build.gradle` and [TESTING.md](TESTING.md#release-build-and-signing)).
To build a signed release on your PC, set them as environment variables, or as Gradle properties in
`%USERPROFILE%\.gradle\gradle.properties`. Never put them in the repository.

## 3. Make a release

1. Make sure CI on `main` is green.
2. Tag the commit and push the tag:

   ```powershell
   git tag -a v0.1.0 -m "Parallax 0.1.0"
   git push origin v0.1.0
   ```

3. Watch the **release** job in the Actions tab. If a secret is missing, it fails rather than
   publishing a debug-signed APK.
4. Check the release page: the APK, `SHA256SUMS`, and the certificate SHA-256 in the notes.
   The certificate SHA-256 must be the same for every release.
   To see your key's fingerprint: `keytool -list -v -keystore parallax-release.jks -alias parallax`.

The release is published as soon as the job finishes. To review it first, edit the release on GitHub
and mark it as a draft or a pre-release.

## 4. The AI-depth model asset

The optional AI depth downloads its model from this repository's releases. The URL, file name and
SHA-256 are fixed in `scanner/app/src/main/java/com/lvonasek/arcore3dscanner/ml/ModelInfo.java`:

- **Tag:** `models-v1`
- **File:** `da2s_518x294_fp32.tflite` (Depth Anything V2 Small, 518 × 294, FP32, 98,228,880 bytes)
- **SHA-256:** `63fcd214d34e363dd3b2dc582d8c138d97032a5f9aff28c82a435c807f659ac2`
- **URL:** `https://github.com/Zoryc/Parallax/releases/download/models-v1/da2s_518x294_fp32.tflite`

The app checks the SHA-256 after downloading. A different file is rejected.

Rules:

- The model release is separate from the APK releases. Its tag must not start with `v`, so the release
  job does not run for it.
- **Never replace or delete this asset.** Installed apps download exactly this URL and check exactly
  this hash.
- A new model gets a new tag (`models-v2`) and a new `ModelInfo` entry in an app release.
- While a release is a draft, its assets cannot be downloaded publicly, so the in-app download fails.
  The download works only after the release is published.

The model is Apache-2.0. How it was converted is in [tools/ml/README.md](../tools/ml/README.md). Its
attribution is in [NOTICE.txt](../NOTICE.txt) and must also be in the model release notes.
