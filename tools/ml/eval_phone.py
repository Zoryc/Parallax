#!/usr/bin/env python3
"""Runs every converted model on the frames prepared by `eval.py prep` on the phone (GPU, FP16 by
default) and pulls the outputs back for `eval.py score`.

  python tools/ml/eval_phone.py --serial RFCR80613VR --bench <dir with aibench, libc++_shared.so,
      libLiteRt.so, libLiteRtClGlAccelerator.so> --models <dir> --work <eval.py work dir> [--only da2s]
      [--precision fp16|fp32]

Outputs: <work>/<frame>_<model file stem>_<precision>[_<holdout>].out.f32
"""
import argparse, glob, json, os, subprocess

REMOTE = "/data/local/tmp/ai3d"
ADB = os.path.join(os.environ.get("LOCALAPPDATA", ""), "Android", "Sdk", "platform-tools", "adb.exe")
if not os.path.exists(ADB):
    ADB = "adb"


def adb(serial, *args):
    r = subprocess.run([ADB, "-s", serial] + list(args), capture_output=True, text=True,
                       env=dict(os.environ, MSYS_NO_PATHCONV="1"))
    if r.returncode != 0:
        raise RuntimeError(f"adb {' '.join(args)}: {r.stderr}")
    return r.stdout


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--serial", required=True)
    ap.add_argument("--bench", required=True)
    ap.add_argument("--models", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--only", default="")
    ap.add_argument("--precision", default="fp16")
    ap.add_argument("--holdout", default="random", help="prompt files of `eval.py prep --holdout` (prompt models)")
    a = ap.parse_args()
    adb(a.serial, "shell", f"mkdir -p {REMOTE}")
    for f in ("aibench", "libc++_shared.so", "libLiteRt.so", "libLiteRtClGlAccelerator.so"):
        adb(a.serial, "push", os.path.join(a.bench, f), f"{REMOTE}/")
    adb(a.serial, "shell", f"chmod 755 {REMOTE}/aibench")
    for m in sorted(glob.glob(os.path.join(a.models, "*_fp32.tflite"))):
        stem = os.path.basename(m)[:-7]
        if a.only and not any(o in stem for o in a.only.split(",")):
            continue
        info = json.load(open(m[:-7] + ".json"))
        h, w = info["height"], info["width"]
        meta_path = os.path.join(a.work, f"meta_{h}x{w}.json")
        if not os.path.exists(meta_path):
            print(f"skip {stem}: no {meta_path}")
            continue
        meta = json.load(open(meta_path))
        adb(a.serial, "push", m, f"{REMOTE}/model.tflite")
        prompt = len(info["inputs"]) > 1
        suffix = "" if a.holdout == "random" or not prompt else "_" + a.holdout
        for i in meta["frames"]:
            img = os.path.join(a.work, "%08d_img_%dx%d.f32" % (i, h, w))
            adb(a.serial, "push", img, f"{REMOTE}/img.f32")
            args = "--input img.f32"
            if prompt:
                ph, pw = info["inputs"][1][2], info["inputs"][1][3]
                adb(a.serial, "push", os.path.join(a.work, "%08d_prompt_%dx%d%s.f32" % (i, ph, pw, suffix)), f"{REMOTE}/prompt.f32")
                args += " --input prompt.f32"
            out = adb(a.serial, "shell", f"cd {REMOTE} && LD_LIBRARY_PATH=. ./aibench --model model.tflite --accel gpu "
                                         f"--precision {a.precision} --warmup 0 --runs 1 {args} --out out.f32 2>&1")
            if "RESULT {\"model\"" not in out:
                print(f"{stem} frame {i}: {out[-300:]}")
                continue
            adb(a.serial, "pull", f"{REMOTE}/out.f32", os.path.join(a.work, "%08d_%s_%s%s.out.f32" % (i, stem, a.precision, suffix)))
        print(f"{stem}: {len(meta['frames'])} frames done")
    adb(a.serial, "shell", f"rm -f {REMOTE}/model.tflite {REMOTE}/img.f32 {REMOTE}/prompt.f32 {REMOTE}/out.f32")


if __name__ == "__main__":
    main()
