#!/usr/bin/env python3
"""Run the AI-depth benchmark on a phone over adb (Phase A of step 5). Touches nothing but
/data/local/tmp/ai3d on the phone.

  python tools/ml/bench_phone.py --serial RFCR80613VR --bench <dir with aibench + libc++_shared.so>
      --litert <dir with libLiteRt.so + libLiteRtClGlAccelerator.so> --models <dir> --out results.jsonl
      [--only da2s_518x294] [--configs gpu-fp16,gpu-fp32,cpu4] [--runs 20] [--thermal-seconds 120]

For every <name>_fp32.tflite in --models (and its .json written by convert.py) and every config:
latency (warm-up 3, then --runs timed runs: median, p90), peak RSS, and the correlation of the
output with the CPU (FP32, XNNPACK) output on the same real image (a check that FP16 on the GPU
does not break the depth map). With --thermal-seconds, also runs each model continuously that long
on the GPU (FP16) and records the temperatures (dumpsys thermalservice) before and after and the
median latency of the last 20 runs.
"""
import argparse, glob, json, os, re, subprocess, sys, time

import numpy as np

MEAN = np.array([0.485, 0.456, 0.406], np.float32)
STD = np.array([0.229, 0.224, 0.225], np.float32)
REMOTE = "/data/local/tmp/ai3d"
ADB = os.path.join(os.environ.get("LOCALAPPDATA", ""), "Android", "Sdk", "platform-tools", "adb.exe")
if not os.path.exists(ADB):
    ADB = "adb"


def adb(serial, *args, check=True, capture=True):
    r = subprocess.run([ADB, "-s", serial] + list(args), capture_output=capture, text=True,
                       env=dict(os.environ, MSYS_NO_PATHCONV="1"))
    if check and r.returncode != 0:
        raise RuntimeError(f"adb {' '.join(args)}: {r.stderr}")
    return r.stdout


def temps(serial):
    out = adb(serial, "shell", "dumpsys thermalservice")
    t = {}
    for m in re.finditer(r"Temperature\{mValue=([\d.]+), mType=\d+, mName=(\w+)", out):
        t.setdefault(m.group(2), float(m.group(1)))
    st = re.search(r"Thermal Status: (\d+)", out)
    t["status"] = int(st.group(1)) if st else -1
    return t


def test_input(path_img, h, w, out):
    from PIL import Image
    img = Image.open(path_img).convert("RGB")
    # centre crop to 9:16 portrait like the scanner's frames, then resize
    W, H = img.size
    if W / H > 9 / 16:
        nw = int(H * 9 / 16)
        img = img.crop(((W - nw) // 2, 0, (W - nw) // 2 + nw, H))
    else:
        nh = int(W * 16 / 9)
        img = img.crop((0, (H - nh) // 2, W, (H - nh) // 2 + nh))
    x = (np.asarray(img.resize((w, h), Image.BILINEAR), np.float32) / 255.0 - MEAN) / STD
    np.ascontiguousarray(x.transpose(2, 0, 1)).astype("<f4").tofile(out)


def run_bench(serial, model, args):
    cmd = f"cd {REMOTE} && LD_LIBRARY_PATH=. ./aibench --model {model} {args} 2>&1"
    out = adb(serial, "shell", cmd, check=False)
    line = [l for l in out.splitlines() if l.startswith("RESULT ")]
    partitions = re.findall(r"Replacing (\d+) out of (\d+) node\(s\) with delegate \((\w+)\)", out)
    res = json.loads(line[-1][7:]) if line else {"error": out[-400:]}
    res["delegated"] = [list(p) for p in partitions]
    return res


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--serial", required=True)
    ap.add_argument("--bench", required=True)
    ap.add_argument("--litert", required=True)
    ap.add_argument("--models", required=True)
    ap.add_argument("--image", required=True, help="a real photo for the FP16-vs-CPU output check")
    ap.add_argument("--out", required=True)
    ap.add_argument("--only", default="")
    ap.add_argument("--configs", default="gpu-fp16,gpu-fp32,cpu4")
    ap.add_argument("--runs", type=int, default=20)
    ap.add_argument("--thermal-seconds", type=float, default=0)
    a = ap.parse_args()

    adb(a.serial, "shell", f"mkdir -p {REMOTE}")
    for f in ("aibench", "libc++_shared.so"):
        adb(a.serial, "push", os.path.join(a.bench, f), f"{REMOTE}/")
    for f in ("libLiteRt.so", "libLiteRtClGlAccelerator.so"):
        adb(a.serial, "push", os.path.join(a.litert, f), f"{REMOTE}/")
    adb(a.serial, "shell", f"chmod 755 {REMOTE}/aibench")

    cfg_args = {"gpu-fp16": "--accel gpu --precision fp16", "gpu-fp32": "--accel gpu --precision fp32",
                "gpu-default": "--accel gpu", "cpu4": "--accel cpu --threads 4"}
    models = sorted(glob.glob(os.path.join(a.models, "*_fp32.tflite")))
    if a.only:
        models = [m for m in models if any(o in os.path.basename(m) for o in a.only.split(","))]
    tmp = os.path.join(a.models, "_bench")
    os.makedirs(tmp, exist_ok=True)
    with open(a.out, "a") as log:
        for m in models:
            base = os.path.basename(m)
            info = json.load(open(m[:-12] + ".json")) if os.path.exists(m[:-12] + ".json") else {}
            h, w = info.get("height"), info.get("width")
            adb(a.serial, "push", m, f"{REMOTE}/{base}")
            inputs = ""
            if h and w:
                local = os.path.join(tmp, f"img_{h}x{w}.f32")
                test_input(a.image, h, w, local)
                adb(a.serial, "push", local, f"{REMOTE}/img.f32")
                inputs = "--input img.f32"
                if len(info.get("inputs", [])) > 1:  # Prompt Depth Anything: a smooth synthetic prompt
                    ph, pw = info["inputs"][1][2], info["inputs"][1][3]
                    yy = np.linspace(0, 1, ph, dtype=np.float32)[:, None]
                    prompt = np.repeat(yy, pw, 1).astype("<f4")
                    pl = os.path.join(tmp, f"prompt_{ph}x{pw}.f32")
                    prompt.tofile(pl)
                    adb(a.serial, "push", pl, f"{REMOTE}/prompt.f32")
                    inputs += " --input prompt.f32"
            outputs = {}
            for c in a.configs.split(","):
                res = run_bench(a.serial, base, f"{cfg_args[c]} --warmup 3 --runs {a.runs} {inputs} --out out_{c}.f32")
                if "error" not in res:
                    local = os.path.join(tmp, f"{base}_{c}.f32")
                    adb(a.serial, "pull", f"{REMOTE}/out_{c}.f32", local)
                    outputs[c] = np.fromfile(local, "<f4")
                res.update(config=c, file=base, bytes=os.path.getsize(m), temps=temps(a.serial))
                ref = outputs.get("cpu4")
                print(json.dumps(res))
                log.write(json.dumps(res) + "\n")
                log.flush()
            if "cpu4" in outputs:
                for c, o in outputs.items():
                    if c != "cpu4" and o.size == outputs["cpu4"].size:
                        corr = float(np.corrcoef(o, outputs["cpu4"])[0, 1])
                        rel = float(np.abs(o - outputs["cpu4"]).mean() / (np.abs(outputs["cpu4"]).mean() + 1e-9))
                        r = {"file": base, "check": f"{c} vs cpu4", "corr": corr, "mean_rel_diff": rel}
                        print(json.dumps(r))
                        log.write(json.dumps(r) + "\n")
            if a.thermal_seconds > 0:
                t0 = temps(a.serial)
                res = run_bench(a.serial, base, f"--accel gpu --precision fp16 --warmup 1 --runs 1 "
                                                f"--seconds {a.thermal_seconds} {inputs}")
                res.update(config="thermal-gpu-fp16", file=base, temps_before=t0, temps_after=temps(a.serial))
                print(json.dumps(res))
                log.write(json.dumps(res) + "\n")
            adb(a.serial, "shell", f"rm -f {REMOTE}/{base}")


if __name__ == "__main__":
    main()
