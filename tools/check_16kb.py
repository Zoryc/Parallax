#!/usr/bin/env python3
"""Check that native libraries are compatible with 16 KB memory pages.

Usage:
    python tools/check_16kb.py scanner/app/build/outputs/apk/debug/app-debug.apk
    python tools/check_16kb.py path/to/lib.so  path/to/dir-with-libs/
    python tools/check_16kb.py --readelf <ndk>/toolchains/llvm/prebuilt/<host>/bin/llvm-readelf app.apk

Checks, for every 64-bit ELF shared library (`*.so`) given directly, found under
a directory, or packed in an APK under `lib/<abi>/` (or an AAR under `jni/<abi>/`):

  1. ELF: every PT_LOAD segment has p_align that is a multiple of 16384
     (16 KB or 64 KB are fine; 4 KB is not), and p_offset == p_vaddr modulo
     16384, so the loader can map it with 16 KB pages.
  2. APK only: every `.so` stored *uncompressed* starts at a zip offset that is a
     multiple of 16384, so it can be mmapped straight from the APK.
     Compressed `.so` entries (useLegacyPackaging) are extracted at install time
     and do not need this; they are reported as "compressed".

32-bit ABIs (armeabi-v7a, x86) are reported but not required to pass: Android
only uses 16 KB pages on 64-bit devices.

If llvm-readelf is available (from --readelf, $LLVM_READELF, or an NDK found via
$ANDROID_NDK_HOME / $ANDROID_HOME/ndk/*), the PT_LOAD alignments are cross-checked
against `llvm-readelf -lW` and any disagreement is an error.

Exit status: 0 if everything passes, 1 if any 64-bit library fails, 2 on usage error.
The ELF parsing is self-contained (stdlib only), so CI needs no extra packages.
"""
import argparse
import glob
import os
import struct
import subprocess
import sys
import tempfile
import zipfile

PAGE = 16384
PT_LOAD = 1


def parse_loads(data):
    """Return (elf_class_bits, machine, [(p_offset, p_vaddr, p_align), ...]) or raise ValueError."""
    if len(data) < 64 or data[:4] != b"\x7fELF":
        raise ValueError("not an ELF file")
    ei_class, ei_data = data[4], data[5]
    if ei_data != 1:
        raise ValueError("big-endian ELF not supported")
    if ei_class == 2:  # ELF64
        (e_machine,) = struct.unpack_from("<H", data, 18)
        (e_phoff,) = struct.unpack_from("<Q", data, 32)
        e_phentsize, e_phnum = struct.unpack_from("<HH", data, 54)
        loads = []
        for i in range(e_phnum):
            off = e_phoff + i * e_phentsize
            p_type, _flags, p_offset, p_vaddr, _paddr, _filesz, _memsz, p_align = struct.unpack_from(
                "<IIQQQQQQ", data, off)
            if p_type == PT_LOAD:
                loads.append((p_offset, p_vaddr, p_align))
        return 64, e_machine, loads
    if ei_class == 1:  # ELF32
        (e_machine,) = struct.unpack_from("<H", data, 18)
        (e_phoff,) = struct.unpack_from("<I", data, 28)
        e_phentsize, e_phnum = struct.unpack_from("<HH", data, 42)
        loads = []
        for i in range(e_phnum):
            off = e_phoff + i * e_phentsize
            p_type, p_offset, p_vaddr, _paddr, _filesz, _memsz, _flags, p_align = struct.unpack_from(
                "<IIIIIIII", data, off)
            if p_type == PT_LOAD:
                loads.append((p_offset, p_vaddr, p_align))
        return 32, e_machine, loads
    raise ValueError("unknown ELF class %d" % ei_class)


def find_readelf(explicit):
    if explicit:
        return explicit
    if os.environ.get("LLVM_READELF"):
        return os.environ["LLVM_READELF"]
    exe = "llvm-readelf.exe" if os.name == "nt" else "llvm-readelf"
    roots = []
    if os.environ.get("ANDROID_NDK_HOME"):
        roots.append(os.environ["ANDROID_NDK_HOME"])
    for sdk in (os.environ.get("ANDROID_HOME"), os.environ.get("ANDROID_SDK_ROOT")):
        if sdk:
            roots += sorted(glob.glob(os.path.join(sdk, "ndk", "*")), reverse=True)
    for root in roots:
        hits = glob.glob(os.path.join(root, "toolchains", "llvm", "prebuilt", "*", "bin", exe))
        if hits:
            return hits[0]
    return None


def readelf_aligns(readelf, data):
    """p_align of every LOAD segment according to llvm-readelf -lW."""
    fd, tmp = tempfile.mkstemp(suffix=".so")
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
        out = subprocess.run([readelf, "-lW", tmp], capture_output=True, text=True, check=True).stdout
    finally:
        os.unlink(tmp)
    aligns = []
    for line in out.splitlines():
        parts = line.split()
        if parts and parts[0] == "LOAD":
            aligns.append(int(parts[-1], 16))
    return aligns


def check_elf(name, data, readelf, zip_note=""):
    """Print one result line; return True if the library passes (or is 32-bit)."""
    try:
        bits, _machine, loads = parse_loads(data)
    except (ValueError, struct.error) as e:
        print("SKIP  %-60s %s" % (name, e))
        return True
    aligns = [a for (_o, _v, a) in loads]
    problems = []
    if not loads:
        problems.append("no PT_LOAD segments")
    for (o, v, a) in loads:
        if a % PAGE != 0:
            problems.append("p_align=0x%x" % a)
        elif (o - v) % PAGE != 0:
            problems.append("offset/vaddr mismatch at offset 0x%x" % o)
    if readelf:
        try:
            ra = readelf_aligns(readelf, data)
            if ra != aligns:
                problems.append("llvm-readelf disagrees: %s" % [hex(x) for x in ra])
        except (OSError, subprocess.CalledProcessError) as e:
            problems.append("llvm-readelf failed: %s" % e)
    if "not 16 KB aligned" in zip_note:
        problems.append(zip_note)
    problems = list(dict.fromkeys(problems))  # de-duplicate, keep order
    align_txt = ",".join(sorted({hex(a) for a in aligns})) or "-"
    ok = not problems
    status = "OK  " if ok else ("WARN" if bits == 32 else "FAIL")
    extra = ("; " + "; ".join(problems)) if problems else ""
    if zip_note and "not 16 KB aligned" not in zip_note:
        extra += "; " + zip_note
    print("%s  %-60s ELF%d p_align=%s%s" % (status, name, bits, align_txt, extra))
    return ok or bits == 32


def check_apk(path, readelf):
    ok = True
    count = 0
    with zipfile.ZipFile(path) as z:
        for info in z.infolist():
            if not (info.filename.startswith(("lib/", "jni/")) and info.filename.endswith(".so")):
                continue
            count += 1
            data = z.read(info)
            if path.endswith(".aar"):
                note = ""  # an AAR is an input; only the APK's zip layout matters
            elif info.compress_type == zipfile.ZIP_STORED:
                # Data starts after the 30-byte local header + name + extra field.
                with open(path, "rb") as f:
                    f.seek(info.header_offset)
                    hdr = f.read(30)
                name_len, extra_len = struct.unpack_from("<HH", hdr, 26)
                data_off = info.header_offset + 30 + name_len + extra_len
                note = ("stored, zip offset 16 KB aligned" if data_off % PAGE == 0
                        else "zip offset 0x%x not 16 KB aligned" % data_off)
            else:
                note = "compressed (extracted at install)"
            ok &= check_elf("%s!%s" % (os.path.basename(path), info.filename), data, readelf, note)
    if count == 0:
        print("NOTE  %s contains no lib/*.so" % path)
    return ok, count


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("paths", nargs="+", help="APK files, .so files or directories")
    ap.add_argument("--readelf", help="path to llvm-readelf for a cross-check")
    ap.add_argument("--no-readelf", action="store_true", help="skip the llvm-readelf cross-check")
    args = ap.parse_args()

    readelf = None if args.no_readelf else find_readelf(args.readelf)
    print("llvm-readelf cross-check: %s" % (readelf or "not found, ELF parsed in Python only"))
    ok = True
    total = 0
    for p in args.paths:
        if os.path.isdir(p):
            for root, _dirs, files in os.walk(p):
                for fn in sorted(files):
                    if fn.endswith(".so"):
                        fp = os.path.join(root, fn)
                        with open(fp, "rb") as f:
                            ok &= check_elf(fp, f.read(), readelf)
                        total += 1
        elif p.endswith((".apk", ".aar", ".zip")):
            r, n = check_apk(p, readelf)
            ok &= r
            total += n
        elif os.path.isfile(p):
            with open(p, "rb") as f:
                ok &= check_elf(p, f.read(), readelf)
            total += 1
        else:
            print("ERROR: no such file: %s" % p)
            return 2
    print("%s: %d libraries checked" % ("PASS" if ok else "FAIL", total))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
