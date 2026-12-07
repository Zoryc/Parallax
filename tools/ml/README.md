# AI depth: models, conversion, benchmarks (step 5)

The scanner can optionally rebuild a saved scan with on-device AI depth filling the gaps of ARCore's
camera-only depth ("Enhance with AI depth", settings → Indoor/outdoor scanning → Scanning
postprocess → AI depth; off by default). This folder holds everything needed to make and check the
model file. **Model weights are never committed**: the app downloads the file from the project's
GitHub release (`ModelInfo.RELEASE_URL`, a placeholder until the repository is published) or takes
one placed by hand (see "Installing a model by hand").

| File | What |
|---|---|
| `Dockerfile` | Linux conversion environment (Google's converter `litert-torch` runs on Linux/macOS only) |
| `convert.py` | PyTorch checkpoint → LiteRT `.tflite` that runs fully on the LiteRT GPU accelerator |
| `bench/` | `aibench`, a phone benchmark built with the NDK from the app's own LiteRT wrapper (`common/ml/litert_runtime.cc`) |
| `bench_phone.py` | latency / memory / FP16-vs-CPU check / 2-minute thermal run over adb |
| `eval.py` | accuracy against ARCore's confident raw depth from a scan dataset (`prep`, `score`) |
| `eval_phone.py` | runs every model on the prepared frames on the phone |
| `compare_meshes.py` | where the AI-on model differs from the AI-off model of the same dataset (areas, PNG views) |

## Candidates and licences

Only Apache-2.0 checkpoints are used; the Base/Large/Giant variants of Depth Anything V2 and the
Large/Giant/Nested variants of Depth Anything 3 are CC BY-NC 4.0 and must not be shipped.

| Model | Checkpoint (Hugging Face, checked 2026-12-06) | Licence | Size (FP32 `.tflite`) |
|---|---|---|---|
| Depth Anything V2 Small (24.8 M parameters, relative inverse depth) | `depth-anything/Depth-Anything-V2-Small`, `depth_anything_v2_vits.pth` (99 MB); code `DepthAnything/Depth-Anything-V2` @ a561b849ebae | Apache-2.0 | 98 MB |
| Depth Anything 3 Small (relative depth) | `depth-anything/DA3-SMALL` @ e08cab65ca0e, `model.safetensors` (137 MB); code `ByteDance-Seed/Depth-Anything-3` @ 3d835ec1a580 | Apache-2.0 | 100 MB |
| Prompt Depth Anything Small (metric depth from an image + a low-resolution depth prompt) | `depth-anything/prompt-depth-anything-vits`, `model.ckpt` (100 MB); code `DepthAnything/PromptDA` @ 9161547ca715 | Apache-2.0 | 99 MB |

Not used: `litert-community/depth-anything-v2-small` (Apache-2.0, but a fixed 518 × 686 input) and
`litert-community/Depth-Anything-3-Small` (896 × 504 only); Qualcomm AI Hub's
`qualcomm/Depth-Anything-V2` (518 × 518 only; the licence of its compiled assets was not clear enough
to redistribute). Their conversion approach was reused (below).

## Conversion

Tools: Docker Desktop 29.9 (Linux container `python:3.12-slim`), torch 2.14.0+cpu, torchvision
0.29.0, litert-torch 0.10.0, jax/jaxlib 0.12.0 (0.12.1 fails: "Failed to serialize StableHLO to
plugin version 1.19.0"), ai-edge-litert 2.3.0, litert-converter 0.5.0 (all pinned in `Dockerfile`).

```powershell
docker build -t scanner-ml tools\ml
# one model: output <name>_<H>x<W>_fp32.tflite and .json (fidelity, op check) in the out folder
docker run --rm -v "${PWD}\tools\ml:/work" -v "<out folder>:/out" -v "<hf cache>:/root/.cache/huggingface" `
    scanner-ml python /work/convert.py --model da2s --height 518 --width 294 --out /out
```

`--model da2s|da3s|da3b|pdas`, `--height/--width` portrait, multiples of 14 (the scanner's frames
are 1080 × 1920), `--prompt-height/--prompt-width` for Prompt Depth Anything (default 160 × 90, the
raw-depth grid). Inputs: `[1, 3, H, W]` RGB / 255, ImageNet mean/std, NCHW (Prompt Depth Anything
also `[1, 1, PH, PW]`, metric depth normalised to 0..1 by its own min/max, and its output is in the
same 0..1 units).

The LiteRT GPU accelerator rejects some ops, so `convert.py` rewrites the PyTorch model first (the
approach of `litert-community/Depth-Anything-3-Small/convert_da3.py`, Apache-2.0):

1. fused-QKV attention → three Linears and 4-D attention (exact);
2. LayerScale folded into the preceding Linear (exact);
3. the positional embedding interpolated once for the fixed grid and stored (exact);
4. `ConvTranspose2d(k = s, stride = s)` → zero-stuffing + `Conv2d` (exact, ~1e-7);
5. DA3 only: the head's sin-cos UV re-embedding (weight 0.1) is switched off (`BROADCAST_TO`).

`align_corners=True` resizes are kept: litert-community had to change them for a Pixel 8a, but on the
S20 FE (Adreno 650, LiteRT 2.4.1) the graph with `align_corners=True` runs fully on the GPU at the
same speed and matches the CPU (`--no-align-corners` applies that change; it costs fidelity:
correlation 0.994 for DA V2, 0.877 for Prompt DA). Fidelity of the converted files against the
original PyTorch model on a test image: DA V2 and Prompt DA correlation 1.000000 (max abs diff
1.5e-5), DA3 0.9988–0.9993 (rewrite 5), TFLite-on-CPU vs PyTorch 1.0000. No banned ops, no tensor
above 4-D.

The release asset is `da2s_518x294_fp32.tflite`, 98,228,880 bytes, SHA-256
`63fcd214d34e363dd3b2dc582d8c138d97032a5f9aff28c82a435c807f659ac2` (`ModelInfo.DEFAULT`). A
re-conversion may not be byte-identical; upload the file whose SHA-256 is in `ModelInfo`, or update
the constant.

## Runtime

LiteRT 2.4.1 `CompiledModel` C API (`libLiteRt.so` from Maven `com.google.ai.edge.litert:litert`,
GPU accelerator `libLiteRtClGlAccelerator.so` from `litert-gpu`); headers in `third_party/litert`.
The Gradle task `extractLiteRt` copies only these two `.so` files into the APK (not the AARs' Java
API and its dependencies, which include Play's `ai-delivery`). Both are 16 KB aligned (`p_align
0x4000`). `lib3dscanner` does not link against them; `common/ml/litert_runtime.cc` opens them with
`dlopen` on first use. GPU precision is set through the `gpu_options` opaque option
(`precision = 1` FP16, `2` FP32); the C helpers for it are not exported by `libLiteRt.so`.

The classic TFLite GPU delegate is not an option for these graphs: for DA3 it delegates 144 of 1,460
nodes on a Pixel 8a (litert-community's card); LiteRT's own accelerator (`LITERT_CL`) takes all of
them here.

## Phone benchmark (Samsung Galaxy S20 FE SM-G781W, Snapdragon 865 / Adreno 650, Android 13)

`aibench`, release flags (-O2), 3 warm-up + 20 timed runs on a real photo, one model per process,
2026-12-06. All GPU runs: every node on `LITERT_CL`, 1 partition. CPU: XNNPACK, 4 threads.

| Model | Input (H × W) | GPU FP16 median / p90 | GPU FP32 median | CPU median | Peak RSS (GPU FP16) | FP16 vs CPU-FP32 output |
|---|---|---|---|---|---|---|
| DA V2 Small | 448 × 252 | 70.8 / 71.5 ms | 152.8 ms | 334 ms | 355 MB | corr 0.9987 |
| DA V2 Small | 518 × 294 | **100.1 / 100.6 ms** | 219.2 ms | 515 ms | 360 MB | corr 0.9999 |
| DA V2 Small | 644 × 364 | 162.2 / 162.8 ms | 355.3 ms | 959 ms | 382 MB | corr 0.9977 |
| DA3 Small | 448 × 252 | 80.1 / 81.2 ms | 169.5 ms | 379 ms | 365 MB | corr 0.9994 |
| DA3 Small | 518 × 294 | 112.0 / 112.5 ms | 240.1 ms | 602 ms | 375 MB | corr 0.9991 |
| DA3 Small | 644 × 364 | 193.9 / 194.8 ms | 387.7 ms | 1068 ms | 404 MB | corr 0.9986 |
| Prompt DA Small | 448 × 252 | 74.1 / 74.9 ms | 160.3 ms | 398 ms | 344 MB | corr 0.9987 |
| Prompt DA Small | 518 × 294 | 104.4 / 105.0 ms | 228.5 ms | 591 ms | 350 MB | corr 0.9984 |
| Prompt DA Small | 644 × 364 | 168.7 / 169.3 ms | 368.6 ms | 1074 ms | 371 MB | corr 0.9978 |

Model load + GPU compile: 2–3 s (first time per process). Peak RSS includes the 98–100 MB model
(FP32 weights, memory-mapped).

Thermal run, DA V2 Small 518 × 294, GPU FP16, continuously for 120 s (1,160 inferences): median
100.9 ms, p90 103.7 ms, median of the last 20 runs 130.4 ms; AP 46.5 → 48.0 °C, skin 41.5 → 43.0 °C,
battery 36.1 → 38.0 °C. The phone was already at thermal status 3 (severe) from about 40 minutes of
benchmarks before this run, so this is a worst case; in the app the model runs once per saved frame
(about 0.1 s each), not continuously.

All three pass the 150 ms gate at 518 × 294 and below with FP16 on the GPU (the post-processing
budget of 0.5–2 s per frame would also allow 644 × 364 and FP32). FP16 changes the output by less
than 1 % (correlation ≥ 0.998 with the CPU in FP32), so FP16 is used.

## Accuracy (`eval.py`)

Scan `20261206_175835.dataset` (desk corner, 67 fused frames, S20 FE, step 4 debug build); 12 frames
evenly spaced; model run on the phone (GPU, FP16). Ground truth: ARCore raw-depth pixels at
confidence ≥ 128 stored in each frame's `.pcl` (about 7,000–9,000 per frame, 0.4–2 m). The scale
and shift (or PromptDA's prompt) come from one half of the points, the error is measured on the
other half:

- `random`: every other point at random (easy: every test point has ARCore neighbours);
- `blocks`: a 4 × 6 checkerboard of 270 × 320 px image blocks is held out (small gaps);
- `bigblocks`: a 2 × 3 checkerboard of 540 × 640 px blocks (large gaps, like a plain wall).

"Nearest ARCore" is the depth of the nearest fit-half point in the image, i.e. what simple hole
filling gives without AI. "+ local" is the global fit followed by the local correction that the app
uses (median ARCore/AI depth ratio per 135 × 135 px cell, empty cells from the nearest cell,
bilinear).

| Method (input 518 × 294 unless noted) | random: median / ≤ 10 % | blocks: median / ≤ 10 % | bigblocks: median / ≤ 10 % |
|---|---|---|---|
| Nearest ARCore point (no AI) | 0.41 % / 99.9 % | 1.41 % / 94.5 % | 3.03 % / 81.5 % |
| DA V2 Small, global fit (inverse depth) | 3.82 % / 87.0 % | 3.84 % / 87.0 % | 4.04 % / 87.4 % |
| **DA V2 Small + local** | 0.67 % / 99.1 % | 1.67 % / 95.7 % | **2.41 % / 92.5 %** |
| DA V2 Small 448 × 252 + local | 0.69 % / 99.0 % | 1.64 % / 94.7 % | 2.46 % / 90.7 % |
| DA V2 Small 644 × 364 + local | 0.68 % / 99.0 % | 1.57 % / 95.6 % | 2.29 % / 91.5 % |
| DA3 Small, global fit (depth) | 3.35 % / 86.6 % | 3.67 % / 86.2 % | 3.86 % / 83.7 % |
| DA3 Small + local | 0.73 % / 98.9 % | 1.89 % / 95.1 % | 3.04 % / 88.2 % |
| DA3 Small 644 × 364 + local | 0.74 % / 98.7 % | 1.75 % / 95.1 % | 2.67 % / 89.9 % |
| Prompt DA Small (metric, prompt from the fit half) | 1.12 % / 99.5 % | 1.69 % / 97.0 % | 3.01 % / 83.5 % |

Choice: **Depth Anything V2 Small, 518 × 294, FP16 on the GPU, with the local correction.** In the
app it takes 101 ms per frame, as here, once the manifest declares `libOpenCL.so` as a
`uses-native-library` (without that, apps get LiteRT's OpenGL backend: about 240 ms); app-level
results are in docs/TESTING.md ("Step 5"). It
is the most accurate in large gaps (the case AI depth is for), the fastest at that size, and the
smallest. DA3 Small is less accurate here and slower; Prompt DA Small is best when ARCore depth is
close by (small gaps) but no better than nearest-neighbour filling in large gaps, where its prompt
has nothing to offer. Because DA3 did not win, DA3-Base and DA3 multi-view batches were not tested.

Limits of this check: one indoor scene; the ground truth exists only where ARCore is confident
(textured surfaces), so the large-gap test simulates a gap on textured surfaces; ARCore's raw depth
itself has errors of a few per cent.

## Running the checks

```powershell
# build the benchmark (from a path without spaces, e.g. a subst drive)
subst Q: "<repo>"; & "$env:LOCALAPPDATA\Android\Sdk\ndk\28.2.13676358\ndk-build.cmd" -C Q:\tools\ml\bench NDK_PROJECT_PATH=. NDK_APPLICATION_MK=jni/Application.mk; subst Q: /D
# latency, memory, FP16 check, 2 min thermal run (writes JSON lines)
python tools\ml\bench_phone.py --serial <serial> --bench <dir with aibench + libc++_shared.so> --litert <dir with libLiteRt.so + libLiteRtClGlAccelerator.so> `
    --models <dir with *_fp32.tflite> --image <photo.jpg> --out bench.jsonl [--only da2s_518x294] [--thermal-seconds 120]
# accuracy
python tools\ml\eval.py prep --dataset <scan>.dataset --work <dir> --size 518x294 --prompt 160x90 [--holdout bigblocks]
python tools\ml\eval_phone.py --serial <serial> --bench <dir with all four .so/aibench> --models <dir> --work <dir> [--holdout bigblocks]
python tools\ml\eval.py score --dataset <scan>.dataset --work <dir> --size 518x294 --tag da2s_518x294_fp32_fp16 --kind disparity --holdout bigblocks --local 135
```

The phone side uses only `/data/local/tmp/ai3d`. A scan dataset: start a scan with "Capture a dataset";
it is saved as `Documents/3D Live Scanner/<date>.dataset`.

## Installing a model by hand

```powershell
adb push da2s_518x294_fp32.tflite /sdcard/Android/data/com.lvonasek.arcore3dscanner/files/ml/
```

The app uses a downloaded model (`files/ml/` in its private storage, SHA-256 checked) first, else
this one (its SHA-256 is logged under `3DScanAI` but not enforced, for testing other conversions).
The file name must be `ModelInfo.DEFAULT.file`.
