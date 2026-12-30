"""Check the native Fourier transforms of the sound mixer (MS_NATIVE_MIXER_TRANSFORMS)

src/motorstorm/mixer_transform.cpp holds the two transforms. mixer_transform_adapter.cpp
connects them with the SPU program of the mixer. No game runs and no game file is read.

1. scripts/fixtures/mixer_transform.cpp compares the transforms with a plain form that uses
   integer arithmetic only (mixer_transform_reference.h): the whole local store, for many
   kinds of input, random tables, all rounding modes and the limits of the values.
2. scripts/fixtures/mixer_transform_adapter.cpp runs the adapter against a stand-in for the
   lifted code. The whole context must be equal after each call. In each state that the native
   form is not made for, the stand-in must get the context as it was.
3. The setting, the report lines, the shadow mode with planted differences, and a processor
   without AVX2.
4. The binding script and the build name the two entries and the two files.
5. Faulty copies of the two files. A fixture must reject each of them.

Run: python scripts/check_mixer_transform.py [--rounds N]
"""

import argparse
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

SOURCES = ROOT / "src/motorstorm"
FIXTURES = ROOT / "scripts/fixtures"
SPU = ROOT / "vendor/ps3recomp/runtime/spu"
CORE = "mixer_transform.cpp"
ADAPTER = "mixer_transform_adapter.cpp"
SWITCH = "MS_NATIVE_MIXER_TRANSFORMS"

# Each fault of the transforms must fail in the first fixture.
CORE_FAULTS = (
    ("other product rounded", "_mm256_fmadd_ps(a2, load(factor[1] + i), multiply(b2, load(factor[0] + i)))",
     "_mm256_fmadd_ps(b2, load(factor[0] + i), multiply(a2, load(factor[1] + i)))"),
    ("two roundings", "_mm256_fmsub_ps(a3, load(factor[4] + i), multiply(b3, load(factor[5] + i)))",
     "subtract(multiply(a3, load(factor[4] + i)), multiply(b3, load(factor[5] + i)))"),
    ("zero with a sign", "return add(a, _mm256_setzero_ps()); }", "return a; }"),
    ("limit one step higher", "_mm256_set1_epi32(0x5effffff)", "_mm256_set1_epi32(0x5f000000)"),
    ("limit not tested", "    if (too_large(largest)) return false;\n    middle_stages(tables, x, last);",
     "    middle_stages(tables, x, last);"),
    ("limit of the overlap not tested", "if (too_large(largest) || !first_stage_inverse(tables, input, x)) return false;",
     "if (!first_stage_inverse(tables, input, x)) return false;"),
    ("smallest number taken for silence", "0x0000807f", "0x0000007f"),
    ("denormal taken for sound", "0x0000807f", "0x0000ff7f"),
    ("mirror without value 512", "real[512] = real[511];", "real[512] = 0.0f;"),
    ("mirror with the same sign", "subtract(i0, i2), subtract(i1, i3), add(i0, i2), add(i1, i3)",
     "add(i0, i2), add(i1, i3), subtract(i0, i2), subtract(i1, i3)"),
    ("first half in the overlap buffer", "store_bytes(overlap + place, real[q + 2]);", "store_bytes(overlap + place, real[q]);"),
    ("division without correction", "positive_zero(_mm256_fmadd_ps(rest, reciprocal, quotient))", "positive_zero(quotient)"),
    ("rounding of the caller", "kMode = 0xffc0", "kMode = 0x9fc0"),
    ("denormals of the caller", "kMode = 0xffc0", "kMode = 0x7f80"),
    ("controls not given back", "        if (change_) _mm_setcsr(saved_);\n", ""),
    ("columns in another place", "+ 4 * (column >> 5)", "+ 4 * (column & 1)"),
    ("column exchanged twice", "(seen >> one & 1) || (seen >> other & 1)", "false"),
    ("other order of the columns", "good = good && from[2 * n + 1] == from[2 * n] + 32;", ""),
    ("last pair in the other order", "tables.last_pair[0] = std::uint16_t(place_of_column(one));\n        tables.last_pair[1]",
     "tables.last_pair[1] = std::uint16_t(place_of_column(one));\n        tables.last_pair[0]"),
    ("silent work array half cleared", "std::memset(work, 0, 8192);", "std::memset(work, 0, 4096);"),
    ("window left out", "if constexpr (Windowed)", "if constexpr (!Windowed)"),
    ("large factors allowed", "kTwo = 0x40000000u", "kTwo = 0x40000001u"),
    ("small window allowed", "kSmall = 0x35800000u", "kSmall = 0x357fffffu"),
)
# Each fault of the adapter must fail in the second fixture, in the native mode unless a mode is given.
ADAPTER_FAULTS = (
    ("halted context", 'if (ctx->status != SPU_STATUS_RUNNING && ctx->status != SPU_STATUS_STOPPED) return "context halted or waiting";', ""),
    ("only a context that has waited", "ctx->status != SPU_STATUS_RUNNING && ctx->status != SPU_STATUS_STOPPED", "ctx->status != SPU_STATUS_RUNNING"),
    ("other local store", 'if (ctx->ls != ctx->ls_store) return "local store outside of the context";', ""),
    ("saved registers of an interrupt", "ctx->irq_frame || ctx->irq_saved", "ctx->irq_frame"),
    ("frame of an interrupt", "ctx->irq_frame || ctx->irq_saved", "ctx->irq_saved"),
    ("pending interrupt", "    if (ctx->int_enable && (", "    if (false && ("),
    ("interrupts off", "    if (ctx->int_enable && (", "    if (("),
    ("pending jump", 'if (g_spu_trampoline_fn) return "jump pending";', ""),
    ("alignment", "area.address & 15 || ", ""),
    ("end of the local store", " || area.address > SPU_LS_SIZE - area.size", ""),
    ("areas that touch", "if (touch(area, areas_[k])) return false;", ";"),
    ("fixed areas", "if (touch(area, other)) return false;", ";"),
    ("stack area", "    areas.add(frame - 0x60, 0x80);\n", ""),
    ("overlap area", "    if (!divide) areas.add(old, 2048);\n", ""),
    ("flag area", "        areas.add(flag & ~15u, 16);\n", ""),
    ("diagnostic", "g_spu_smc_watch > 0 ||", ""),
    ("lockstep", " || yz_lockstep_enabled()", ""),
    ("other code", '    if (!game_mixer_transform_code_matches(ctx)) return "code or constants";\n', ""),
    ("comparison too rare", "kCallsPerComparison = 64", "kCallsPerComparison = 65"),
    ("new context not compared", "m.context == ctx && m.calls_left", "m.calls_left"),
    ("tables not compared", "same = same && !std::memcmp(ctx->ls + range.address, old, range.size);", ""),
    ("return at depth 0", "void leave(spu_context* ctx) { SPU_RET(ctx); }", "void leave(spu_context* ctx) { ctx->pc = ctx->gpr[0]._u32[0]; }"),
    ("flag of the last channel", "channel == ctx->ls[kChannelCount + 1] - 1", "channel == ctx->ls[kChannelCount + 1]"),
    ("window with channel numbers only", "channel != -1, last)", "channel >= 0, last)"),
    ("return address in the frame", "spu_link(0x6f5c)", "spu_link(0x666c)"),
    ("stack pointer in the frame", "frame - 0x60, spu_ai(stack, -64)", "frame - 0x60, stack"),
    ("array pointers", "kPointerB, spu_ai(work, 4096)", "kPointerB, work"),
    ("columns of the last pair", "r[26] = quadword(b0[3]);", "r[26] = quadword(b1[3]);"),
    ("order in a quadword", "words(quarter[0][i], quarter[2][i], quarter[1][i], quarter[3][i])",
     "words(quarter[0][i], quarter[1][i], quarter[2][i], quarter[3][i])"),
    ("old overlap values", "    r[7] = before[2];\n", "    r[7] = before[0];\n"),
    ("registers of the division", "{0, 0, 19, 21, 24, 39, 42, 44}", "{0, 0, 21, 19, 24, 39, 42, 44}"),
    ("reciprocal of zero", "reciprocal._u32[i] = m.no_reciprocal;", "reciprocal._u32[i] = 0;"),
    ("no comparison in shadow mode", "if (std::memcmp(original, native, sizeof *ctx)) {", "if (false) {", "shadow", "store"),
    ("registers only", "std::memcmp(original, native, sizeof *ctx)", "std::memcmp(original, native, 2048)", "shadow", "store"),
    ("lifted code not run", "    t.original(original);\n", "    leave(original);\n", "shadow", "shadow"),
    ("result only in the copy", "        if (!reason) reason = t.native(ctx, m);\n",
     "        if (!reason && control.mode == Mode::native) reason = t.native(ctx, m);\n", "shadow", "shadow"),
)


class Build:
    """Compiles the units into one folder and keeps the objects."""

    def __init__(self, folder):
        self.folder = folder
        self.compiler = (os.environ.get("MV_CLANG") or os.environ.get("CXX")
                         or shutil.which("clang-cl" if os.name == "nt" else "c++"))
        if not self.compiler:
            raise SystemExit("no C++ compiler: set MV_CLANG or CXX")
        self.windows = Path(self.compiler).name.lower() in {"clang-cl", "clang-cl.exe"}

    def run(self, command):
        result = subprocess.run([str(part) for part in command], cwd=self.folder, capture_output=True, text=True)
        if result.returncode:
            raise SystemExit(f"build failed: {' '.join(map(str, command))}\n{result.stdout}{result.stderr}")

    def unit(self, source, name, vector=False, strict=True):
        """One object. The options are those of src/motorstorm/native_world.cmake."""
        target = self.folder / (name + ".obj")
        c = Path(source).suffix == ".c"
        if self.windows:
            options = ["/nologo", "/TC" if c else "/std:c++20", "/O2", "/UNDEBUG", "/D_CRT_SECURE_NO_WARNINGS",
                       *([] if c else ["/EHsc"]), *(["/arch:AVX2", "/fp:strict"] if vector else []),
                       *(["/W4", "/WX"] if strict else ["/w"]), "/external:W0", f"/external:I{SPU}"]
            end = ["/c", source, f"/Fo{target}"]
        else:
            options = ["-std=gnu17" if c else "-std=c++20", *(["-x", "c"] if c else []), "-O2", "-UNDEBUG", "-ffp-contract=off",
                       *(["-mavx2", "-mfma", "-frounding-math"] if vector else []),
                       *(["-Wall", "-Wextra", "-Werror"] if strict else ["-w"]), "-isystem", SPU]
            end = ["-c", source, "-o", target]
        slash = "/" if self.windows else "-"
        self.run([self.compiler, *options, f"{slash}DSPU_FLOAT_FAST=1", f"{slash}DSPU_SIMD=1",
                  f"{slash}I{SOURCES}", f"{slash}I{FIXTURES}", *end])
        return target

    def link(self, name, objects):
        target = self.folder / (name + ".exe")
        self.run([self.compiler, "/nologo", *objects, f"/Fe:{target}"] if self.windows
                 else [self.compiler, *objects, "-o", target])
        return target


def start(program, argument, value=None):
    environment = {key: text for key, text in os.environ.items() if key != SWITCH and not key.startswith("SPU_")}
    if value is not None:
        environment[SWITCH] = value
    return subprocess.run([str(program), argument], env=environment, capture_output=True, text=True, timeout=300)


def good(result, *texts):
    if result.returncode == 77:
        raise SystemExit("this check needs a processor with AVX2 and FMA")
    output = result.stdout + result.stderr
    if result.returncode or any(text not in output for text in texts):
        raise SystemExit(f"exit {result.returncode}, expected {texts}\n{output}")
    return result


def replace_once(text, name, old, new):
    if text.count(old) != 1:
        raise SystemExit(f"fault {name!r}: the text occurs {text.count(old)} times: {old!r}")
    return text.replace(old, new)


def check_binding():
    """The binding script, the build and the adapter name the same functions and files."""
    adapter = (SOURCES / ADAPTER).read_text(encoding="utf-8")
    for contract in (binding.MIXER_FORWARD, binding.MIXER_INVERSE):
        assert contract in binding.MIXER and contract.directory == binding.PCM_CUBIC.directory
        assert f"void {contract.original}(spu_context*);" in adapter, contract.original
        assert f'extern "C" void {contract.native}(spu_context* ctx)' in adapter, contract.native
    matcher = binding.MIXER_FORWARD.matcher
    assert f"int {matcher}(const spu_context*);" in adapter and not binding.MIXER_INVERSE.matcher
    # The code of both entries and the constants that they read.
    windows = [(address, address + size) for _, address, size in binding.MIXER_FORWARD.windows]
    for entry in (0x6e40, 0x6450, 0x5008, 0xf0a0, 0xf1a0):
        assert any(low <= entry and entry + 16 <= high for low, high in windows), hex(entry)
    script = (ROOT / "scripts/native_game_binding.py").read_text(encoding="utf-8")
    assert script.count("(list(MIXER) if args.pcm_cubic else [])") == 1
    build = (SOURCES / "native_world.cmake").read_text(encoding="utf-8")
    group = build.index("    if(PORT_NATIVE_PCM_CUBIC)\n        set(pcm_adapter")
    group = build[group:build.index("\n    endif()", group)]
    assert f'set(mixer_adapter "${{MOTORSTORM_NATIVE_SOURCE_DIR}}/{ADAPTER}")' in group
    assert 'list(APPEND baseline_sources "${mixer_adapter}")' in group
    assert f'list(APPEND math_sources "${{MOTORSTORM_NATIVE_SOURCE_DIR}}/{CORE}")' in group


def check_adapter(program, without_vectors):
    result = good(start(program, "native", "1"), "[native-mixer] mode=1 cpu=1", "native: contexts equal")
    reports = re.findall(r"^\[native-mixer\] calls=(\d+) forward=(\d+) inverse=(\d+) inverse_window=(\d+) silent=(\d+) "
                         r"compared=(\d+) original=(\d+)$", result.stderr, re.M)
    numbers = [tuple(map(int, report)) for report in reports]
    assert [report[0] for report in numbers] == [1, 65536], numbers
    calls, forward, inverse, window, silent, compared, original = numbers[1]
    assert forward + inverse + window + original == calls and min(inverse, window, silent, original) > 0 and compared == 0, numbers
    assert result.stderr.count("[native-mixer] lifted code at call") == 16, result.stderr
    result = good(start(program, "shadow", "shadow"), "[native-mixer] mode=shadow cpu=1", "compared=1 original=0")
    for value in ("0", None):
        result = good(start(program, "original", value), "original: contexts equal")
        assert "native-mixer" not in result.stderr, result.stderr
    for value in ("1", "shadow"):
        good(start(without_vectors, "none", value), "cpu=0", "processor without AVX2 and FMA", "none: contexts equal")
    for value in ("2", "", "on"):
        result = start(program, "original", value)
        assert result.returncode and f"{SWITCH} must be 0, shadow or 1" in result.stderr, result.stderr
    for fault, place in (("register", "register 4D differs"), ("store", "local store 3BFF0 differs"), ("context", "context byte")):
        result = start(program, fault, "shadow")
        assert result.returncode and place in result.stderr and "NATIVE_MIXER_ERROR inverse at call 1" in result.stderr, result.stderr


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--rounds", type=int, default=1000, help="Rounds of the first fixture, four transforms each (default 1000)")
    args = parser.parse_args()
    check_binding()
    with tempfile.TemporaryDirectory(prefix="mixer-transform-") as folder:
        folder = Path(folder)
        build = Build(folder)
        cpu = build.unit(SOURCES / "native_cpu.cpp", "cpu", strict=False)
        core = build.unit(SOURCES / CORE, "core", vector=True)
        core_fixture = build.unit(FIXTURES / "mixer_transform.cpp", "core_fixture")
        transforms = good(start(build.link("transforms", [core_fixture, core, cpu]), str(args.rounds))).stdout.strip()
        print(transforms)

        adapter = build.unit(SOURCES / ADAPTER, "adapter")
        rest = [build.unit(FIXTURES / "mixer_transform_adapter.cpp", "adapter_fixture"),
                build.unit(SPU / "spu_float_simd.c", "float", strict=False), core]
        no_cpu = folder / "no_cpu.cpp"
        no_cpu.write_text('#include "native_cpu.h"\nbool motorstorm::game::supports_native_world_transforms() { return false; }\n')
        without_vectors = build.link("without", [adapter, *rest, build.unit(no_cpu, "no_cpu")])
        check_adapter(build.link("adapter", [adapter, *rest, cpu]), without_vectors)
        print("adapter: contexts equal in the modes 0, shadow and 1, planted differences found")

        for file, faults in ((CORE, CORE_FAULTS), (ADAPTER, ADAPTER_FAULTS)):
            text = (SOURCES / file).read_text(encoding="utf-8")
            for number, (name, old, new, *probe) in enumerate(faults):
                copy = folder / f"fault{number}_{file}"
                copy.write_text(replace_once(text, name, old, new), encoding="utf-8", newline="\n")
                unit = build.unit(copy, "fault", vector=file == CORE, strict=False)
                if file == CORE:
                    result = start(build.link("faulty", [core_fixture, unit, cpu]), "300")
                    found = result.returncode not in (0, 77)
                else:
                    value, argument = probe or ("1", "native")
                    result = start(build.link("faulty", [unit, *rest, cpu]), argument, value)
                    found = result.returncode != 0
                if not found:
                    raise SystemExit(f"{file}: the fault {name!r} was not found\n{result.stdout}{result.stderr}")
    print(f"PASS mixer transforms: {len(CORE_FAULTS)} faulty transforms and {len(ADAPTER_FAULTS)} faulty adapters rejected")


if __name__ == "__main__":
    main()
