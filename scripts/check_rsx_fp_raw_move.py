"""Copies of packed half registers keep their bits.

Compiles the production rsx_fp_decompiler.c with the text fixture
(rsx_fp_raw_move.c): the four register-copy programs copy the raw bits of the
lane, and twelve other instructions keep their float form. Six changed
decompiler sources (no raw copy; a raw copy for modified sources, for half
sources, for inputs and constants, for half destinations, for other opcodes)
must fail it. On Windows the GPU fixture (rsx_fp_raw_move_gpu.cpp) also draws
the four programs with six inputs each on WARP and, unless --warp-only, on the
hardware adapter. The control with the previous text must lose the low half in
19 of the 24 checks.
"""

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
VIDEO = ROOT / "vendor/ps3recomp/libs/video"
OUT = ROOT / "build/self-tests/fp-raw-move"
RAW_MOVE = re.compile(r"const int raw_move = .*?;", re.S)
MUTANTS = {
    "no-raw": "const int raw_move = 0;",
    "modifier-raw": "const int raw_move = opcode == OP_MOV && !dst_half && "
                    "s0.type == FP_REG_TYPE_TEMP && !s0.half;",
    "half-raw": "const int raw_move = opcode == OP_MOV && !dst_half && "
                "s0.type == FP_REG_TYPE_TEMP && !s0.abs && !s0.negate && !*sat && "
                "!*scale_txt[res_scale];",
    "input-raw": "const int raw_move = opcode == OP_MOV && !dst_half && !s0.half && "
                 "!s0.abs && !s0.negate && !*sat && !*scale_txt[res_scale];",
    "half-dest": "const int raw_move = opcode == OP_MOV && s0.type == FP_REG_TYPE_TEMP && "
                 "!s0.half && !s0.abs && !s0.negate && !*sat && !*scale_txt[res_scale];",
    "opcode-wide": "const int raw_move = !dst_half && s0.type == FP_REG_TYPE_TEMP && "
                   "!s0.half && !s0.abs && !s0.negate && !*sat && !*scale_txt[res_scale];",
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler")
    parser.add_argument("--warp-only", action="store_true",
                        help="Run WARP GPU checks without the hardware adapter")
    parser.add_argument("--source", type=Path, default=VIDEO / "rsx_fp_decompiler.c")
    args = parser.parse_args()
    if os.name == "nt" and not args.compiler:
        from project import build_environment

        os.environ.update(build_environment())
    compiler = args.compiler or os.environ.get("MV_CLANG") or os.environ.get("CC")
    compiler = compiler or ("clang-cl" if os.name == "nt" else "cc")
    compiler = shutil.which(compiler) or compiler
    msvc = Path(compiler).name.lower() in ("cl", "cl.exe", "clang-cl", "clang-cl.exe")
    OUT.mkdir(parents=True, exist_ok=True)
    includes = ["/I" + str(VIDEO), "/I" + str(ROOT / "vendor/ps3recomp/include")] if msvc else \
        ["-I" + str(VIDEO), "-I" + str(ROOT / "vendor/ps3recomp/include")]
    cflags = ["/nologo", "/std:c17", "/O2", "/UNDEBUG", "/D_CRT_SECURE_NO_WARNINGS"] if msvc else \
        ["-std=c17", "-O2", "-UNDEBUG"]
    exe_suffix = ".exe" if os.name == "nt" else ""

    def build(label, command):
        result = subprocess.run(command, cwd=OUT, capture_output=True, text=True, timeout=120)
        (OUT / (label + ".log")).write_text(result.stdout + result.stderr, encoding="utf-8")
        assert not result.returncode, label + ": " + result.stdout + result.stderr

    def run(label, command):
        result = subprocess.run(command, cwd=OUT, capture_output=True, text=True, timeout=40)
        (OUT / (label + ".log")).write_text(result.stdout + result.stderr, encoding="utf-8")
        return result

    source, replaced = RAW_MOVE.subn("@raw_move@", args.source.read_text(encoding="utf-8"), count=1)
    assert replaced == 1, "raw_move statement not found"
    variants = {"production": args.source}
    for label, statement in MUTANTS.items():
        path = OUT / (label + "_rsx_fp_decompiler.c")
        path.write_text(source.replace("@raw_move@", statement), encoding="utf-8")
        variants[label] = path

    # The text of every program, from the production decompiler and from six changed copies.
    objects = {}
    for label, path in variants.items():
        objects[label] = OUT / (label + (".obj" if msvc else ".o"))
        if msvc:
            command = [compiler, *cflags, *includes, "/c", str(path), "/Fo" + str(objects[label])]
        else:
            command = [compiler, *cflags, *includes, "-c", str(path), "-o", str(objects[label])]
        build(label + "-compile", command)
    text_exes = {}
    for label, obj in objects.items():
        text_exes[label] = OUT / ("text-" + label + exe_suffix)
        if msvc:
            command = [compiler, *cflags, *includes, str(ROOT / "scripts/fixtures/rsx_fp_raw_move.c"),
                       str(obj), "/Fe" + str(text_exes[label])]
        else:
            command = [compiler, *cflags, *includes, str(ROOT / "scripts/fixtures/rsx_fp_raw_move.c"),
                       str(obj), "-lm", "-o", str(text_exes[label])]
        build(label + "-text-link", command)
    for label in variants:
        result = run(label + "-text", [str(text_exes[label])])
        totals = [line for line in result.stdout.splitlines() if line.startswith("checks=")]
        if label == "production":
            assert result.returncode == 0 and "checks=16 failures=0" in result.stdout, result.stdout
            print("PASS text production: checks=16 failures=0")
        else:
            assert result.returncode == 1 and "FAIL " in result.stdout, result.stdout + result.stderr
            print("PASS text %s rejected: %s" % (label, totals[-1] if totals else "no total"))

    if os.name != "nt":
        return
    # The same four programs on a device: the lane, its low half and the half read back.
    exe = OUT / ("raw-move" + exe_suffix)
    build("gpu-link", [compiler, "/nologo", "/std:c++17", "/EHsc", "/D_CRT_SECURE_NO_WARNINGS",
                       *includes, str(ROOT / "scripts/fixtures/rsx_fp_raw_move_gpu.cpp"),
                       str(objects["production"]), "/Fe" + str(exe), "/link",
                       "d3d11.lib", "dxgi.lib", "d3dcompiler.lib"])
    for hardware in ([False] if args.warp_only else [False, True]):
        for legacy in (False, True):
            label = ("hardware" if hardware else "WARP") + (" historical control" if legacy else "")
            result = run(label.replace(" ", "-"), [str(exe), *(["--hardware"] if hardware else []),
                                                   *(["--legacy-copy"] if legacy else [])])
            if legacy:
                assert result.returncode == 1 and "checks=24 failures=19" in result.stdout, result
                print(label + ": loses the low half in 19 of 24 checks")
            else:
                assert result.returncode == 0 and "checks=24 failures=0" in result.stdout, result
                print(label + ": checks=24 failures=0")


if __name__ == "__main__":
    main()
