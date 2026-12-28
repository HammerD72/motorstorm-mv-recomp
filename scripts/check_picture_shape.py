"""Check the picture with another shape than 16:9 in the game (RSX_ASPECT, src/motorstorm/picture_shape.cpp)

An authored flat layer goes through the five functions of the module at five shapes: the camera gets the shape of the
picture; texts, boxes and videos keep their shape in the middle of a wider one; a box over the whole width stays whole;
the drawings into textures, and a narrower picture, stay as they are. Each mutant changes one line, and the check must fail with it. With a lifted
tree the bodies of the five functions are compared with the ones that the module was written for. No game runs.

Run: python scripts/check_picture_shape.py [--generated <lifted tree>/ppu]
"""

import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import native_game_binding as binding  # noqa: E402

MODULE = ROOT / "src/motorstorm/picture_shape.cpp"
FIXTURE = ROOT / "scripts/fixtures/picture_shape.cpp"
RECOMP = """// Stand-in for the generated ppu_recomp.h.
#pragma once
#include <cstdint>
struct ppu_context { std::uint64_t gpr[32]; double fpr[32]; std::uint64_t lr; };
"""
MUTANTS = (
    ("if (aspect > 0.0f) context->fpr[1] = aspect;", ";"),
    ("if (aspect > 0.0f) context->fpr[1] = aspect;", "context->fpr[1] = aspect;"),
    ("if (aspect > 0.0f) context->fpr[1] = aspect;", "if (aspect > kScreen) context->fpr[1] = aspect;"),
    ("aspect > kScreen ? kScreen / aspect : 1.0f", "aspect > 0.0f ? kScreen / aspect : 1.0f"),
    ("aspect > kScreen ? kScreen / aspect : 1.0f", "1.0f"),
    ("return manager && prim == load(manager + kCallbacksPrim);", "return prim == load(manager + kCallbacksPrim);"),
    ("return manager && prim == load(manager + kCallbacksPrim);", "return manager;"),
    ("part < 1.0f && !whole_width && of_interface(prim)", "part < 1.0f && of_interface(prim)"),
    ("part < 1.0f && !whole_width && of_interface(prim)", "part < 1.0f && !whole_width"),
    ("load_float(first) <= 0.0f && ", ""),
    (" && (load_float(last) + 1.0f) * load_float(prim + kPrimPixel) >= 1.0f", ""),
    ("(load_float(last) + 1.0f)", "load_float(last)"),
    ("    complete_calls(context);\n    whole_width = false;\n", "    whole_width = false;\n    complete_calls(context);\n"),
    ("    whole_width = false;\n", ""),
    ("if (part < 1.0f && of_interface(prim)) {", "if (part < 1.0f) {"),
    ("if (x > 0.0f || x + width < screen) {", "if (x > 0.0f) {"),
    ("if (x > 0.0f || x + width < screen) {", "if (true) {"),
    (" + screen * (1.0f - part) / 2.0f", ""),
    ("            context->fpr[3] = width * part;\n", ""),
    ("store_float(corner[i], x[i] * part);", "store_float(corner[i], x[i]);"),
    ("    complete_calls(context);\n    for (int i = 0; i < 4; ++i) store_float(corner[i], x[i]);\n", "    for (int i = 0; i < 4; ++i) store_float(corner[i], x[i]);\n"),
    ("    for (int i = 0; i < 4; ++i) store_float(corner[i], x[i]);\n", ""),
)


def compiler():
    name = os.environ.get("MV_CLANG") or os.environ.get("CXX") or shutil.which("clang-cl" if os.name == "nt" else "c++")
    if not name:
        raise SystemExit("no C++ compiler: set MV_CLANG or CXX")
    return name, Path(name).name.lower() in {"cl", "cl.exe", "clang-cl", "clang-cl.exe"}


def build(folder, text, strict=True):
    name, windows = compiler()
    folder.mkdir()
    (folder / "ppu_recomp.h").write_text(RECOMP, encoding="utf-8", newline="\n")
    module = folder / "module.cpp"
    module.write_text(text, encoding="utf-8", newline="\n")
    target = folder / "shape.exe"
    if windows:
        warnings = ["/W4", "/WX"] if strict else ["/w"]
        command = [name, "/nologo", "/std:c++17", "/O1", "/EHsc", *warnings, "/D_CRT_SECURE_NO_WARNINGS", f"/I{folder}",
                   str(module), str(FIXTURE), f"/Fo{folder}{os.sep}", f"/Fe:{target}"]
    else:
        warnings = ["-Wall", "-Wextra", "-Werror"] if strict else ["-w"]
        command = [name, "-std=c++17", "-O1", *warnings, "-DPICTURE_SHAPE_CHECK", f"-I{folder}", str(module), str(FIXTURE), "-o", str(target)]
    done = subprocess.run(command, cwd=folder, capture_output=True, text=True)
    if done.returncode:
        raise SystemExit(f"build failed\n{done.stdout}{done.stderr}")
    return target


def passes(target):
    done = subprocess.run([str(target)], capture_output=True, text=True, timeout=60)
    return done.returncode == 0 and "picture shape: passed" in done.stdout, done.stdout + done.stderr


def check_lines(text):
    for contract in binding.PICTURE_SHAPE:
        if f"void {contract.native}(ppu_context* context)" not in text or f"void {contract.original}(ppu_context*);" not in text:
            raise SystemExit(f"{MODULE.name}: {contract.symbol} is not connected")
    if len(re.findall(r"^void motorstorm_\w+\(", text, re.M)) != len(binding.PICTURE_SHAPE):
        raise SystemExit("a function of the module has no binding")
    if (ROOT / "src/motorstorm/native_world.cmake").read_text(encoding="utf-8").count("/picture_shape.cpp") != 1:
        raise SystemExit("the module is not in the build")
    if (ROOT / "scripts/native_game_binding.py").read_text(encoding="utf-8").count("*PC_OPTIONS, *PICTURE_SHAPE))") != 1:
        raise SystemExit("the functions are not bound with the menu")
    print(f"{len(binding.PICTURE_SHAPE)} functions connected")


def check_bodies(folder):
    left = {contract.symbol: contract.body_sha256 for contract in binding.PICTURE_SHAPE}
    for path in sorted(folder.glob("*.cpp")):
        source = path.read_bytes()
        for symbol in [s for s in left if s.encode() + b"(ppu_context* ctx) {" in source]:
            start, end = binding.definition(source, symbol)
            if hashlib.sha256(source[start.start():end].replace(b"\r\n", b"\n")).hexdigest() != left.pop(symbol):
                raise SystemExit(f"{symbol} has another body")
    if left:
        raise SystemExit(f"{folder}: no {', '.join(left)}")
    print(f"{len(binding.PICTURE_SHAPE)} bodies are the known ones: {folder}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--generated", type=Path, help="the ppu folder of a lifted tree")
    args = parser.parse_args()
    text = MODULE.read_text(encoding="utf-8")
    check_lines(text)
    if args.generated:
        check_bodies(args.generated)
    with tempfile.TemporaryDirectory(prefix="picture-shape-") as folder:
        folder = Path(folder)
        good, output = passes(build(folder / "good", text))
        if not good:
            raise SystemExit(f"failed\n{output}")
        print("five shapes: passed")
        for number, (old, new) in enumerate(MUTANTS):
            if text.count(old) != 1:
                raise SystemExit(f"mutant {number}: {old!r} occurs {text.count(old)} times")
            if passes(build(folder / f"m{number}", text.replace(old, new), strict=False))[0]:
                raise SystemExit(f"mutant {number} passed: {old!r}")
        print(f"{len(MUTANTS)} mutants fail")
    return 0


if __name__ == "__main__":
    sys.exit(main())
