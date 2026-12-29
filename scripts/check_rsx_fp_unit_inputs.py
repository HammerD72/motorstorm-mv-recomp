"""Check that a texture bound to a unit which a fragment program does not sample is no pipeline input

A unit that it does sample is one: the scale of texel coordinates belongs to a unit, also when the
textures of two units have one size.
The production text of vp_fp_units, of the masking and of that key in vp_get_fp_pso is compiled around
authored microcode. Each mutant changes one line of that text, and the check must fail with it.
No graphics device, no game and no game file is used.

Run: python scripts/check_rsx_fp_unit_inputs.py
"""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
VIDEO = ROOT / "vendor/ps3recomp/libs/video"
FIXTURE = ROOT / "scripts/fixtures/rsx_fp_unit_inputs.c.in"
HELPER = ("static u32 vp_fp_units(", "\n}\n")
MASK = ("    if (cube_mask | unnorm_mask | alias_mask) {\n", "    const u64 alias_key = rsx_texture_alias_key(alias_mask, alias_remap, 1u);\n")
KEY = ("    u32 unnorm_key = 0;\n", "\n    s_perf_pso_calls++;\n")
MUTANTS = (
    ("        h ^= unnorm_mask; h *= 1099511628211ull;\n", ""),
    ("h ^= unnorm_dim ? unnorm_dim[_u][0] : 0;", ""),
    ("if (memo[slot].hash != uhash)", "if (!memo[slot].hash)"),
    ("cube_mask &= used | used << 16;", "cube_mask &= used;"),
    ("cube_mask &= used | used << 16;", ""),
    ("unnorm_mask &= used;", ""),
    ("alias_mask &= used;", ""),
    ("if (!(alias_mask & (1u << u))) alias_remap[u] = 0;", ";"),
)


def cut(text, span, whole):
    start = text.index(span[0])
    end = text.index(span[1], start)
    if text.count(span[0]) != 1:
        raise SystemExit(f"{span[0]!r} is not unique")
    return text[start:end + (len(span[1]) if whole else 0)]


def run(folder, name, helper, mask, key):
    compiler = os.environ.get("MV_CLANG") or os.environ.get("CC") or shutil.which("clang-cl" if os.name == "nt" else "cc")
    if not compiler:
        raise SystemExit("no C compiler: set MV_CLANG or CC")
    source, target = folder / f"{name}.c", folder / f"{name}.exe"
    source.write_text(FIXTURE.read_text(encoding="utf-8").replace("@HELPER@", helper).replace("@MASK@", mask)
                      .replace("@KEY@", key), encoding="utf-8", newline="\n")
    files, include = [str(source), str(VIDEO / "rsx_fp_decompiler.c")], VIDEO.parents[1] / "include"
    if Path(compiler).name.lower() in {"cl", "cl.exe", "clang-cl", "clang-cl.exe"}:
        command = [compiler, "/nologo", "/O2", "/D_CRT_SECURE_NO_WARNINGS", f"/I{VIDEO}", f"/I{include}", *files, f"/Fe:{target}"]
    else:
        command = [compiler, "-std=gnu11", "-O2", f"-I{VIDEO}", f"-I{include}", *files, "-lm", "-o", str(target)]
    built = subprocess.run(command, cwd=folder, capture_output=True, text=True)
    if built.returncode:
        raise SystemExit(f"{name}: build failed\n{built.stdout}{built.stderr}")
    done = subprocess.run([str(target)], capture_output=True, text=True, timeout=60)
    return done.returncode == 0 and "unit inputs: passed" in done.stdout, done.stdout + done.stderr


def main():
    text = (VIDEO / "rsx_d3d12_backend.c").read_text(encoding="utf-8")
    helper, mask, key = cut(text, HELPER, True), cut(text, MASK, False), cut(text, KEY, False)
    # The masks must be final before anything derives a key from them.
    lookup = text[text.index("static ID3D12PipelineState* vp_get_fp_pso("):]
    order = [lookup.index(part) for part in (MASK[0], MASK[1], "unnorm_key = (u32)", "vp_fp_store_find(")]
    if order != sorted(order):
        raise SystemExit("a key is derived before the masks are reduced")
    with tempfile.TemporaryDirectory(prefix="fp-unit-inputs-") as folder:
        folder = Path(folder)
        good, output = run(folder, "production", helper, mask, key)
        if not good:
            raise SystemExit(f"production text failed\n{output}")
        print("production text: passed")
        for number, (old, new) in enumerate(MUTANTS):
            if (helper + mask + key).count(old) != 1:
                raise SystemExit(f"mutant {number}: {old!r} is not unique")
            if run(folder, f"mutant{number}", *(part.replace(old, new) for part in (helper, mask, key)))[0]:
                raise SystemExit(f"mutant {number} passed: {old!r}")
        print(f"{len(MUTANTS)} mutants fail")
    return 0


if __name__ == "__main__":
    sys.exit(main())
