"""Check the adapter of the native resampler (MS_NATIVE_PCM_CUBIC) on random SPU contexts

scripts/fixtures/pcm_cubic_adapter.cpp holds the routine of the game written out in whole-number
arithmetic. The same context goes through that routine and through the adapter. The registers, every
byte of the local store and the rest of the context must agree, also after a refusal. In the shadow
mode the routine leaves one wrong value at a time, and the adapter must stop the program each time.
Each mutant changes one line of the adapter, and the check must fail with it.
No game runs and no game file is read.

Run: python scripts/check_pcm_cubic_adapter.py
"""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "src/motorstorm"
ADAPTER = SOURCE / "pcm_cubic_adapter.cpp"
SWITCH = "MS_NATIVE_PCM_CUBIC"
WINDOWS = os.name == "nt"
INCLUDES = (SOURCE, ROOT / "vendor/ps3recomp/runtime/spu", ROOT / "vendor/ps3recomp/include")
# (what the changed adapter does wrong, the line, its replacement, the mode that must fail)
MUTANTS = (
    ("keeps the old positions", "std::memcpy(ctx->gpr[73 - group]._u32, phase.positions.data() + group * 4, 16);", "(void)group;", "native"),
    ("leaves the old positions on the stack", "spu_ls_write128(ctx, p.stack + 32, ctx->gpr[73]);", "", "native"),
    ("moves one lane of the destination", "ctx->gpr[69]._u32[lane] += 4096;", "ctx->gpr[69]._u32[0] += 1024;", "native"),
    ("leaves a pass", "ctx->gpr[74]._u32[lane] = 64;", "ctx->gpr[74]._u32[lane] = 63;", "native"),
    ("leaves r62", "ctx->gpr[62]._u32[lane] = ~0u;", "", "native"),
    ("takes the wrong sample for r16", "sample(8 + lane, 2) - sample(8 + lane, 0)", "sample(8 + lane, 2) - sample(8 + lane, 1)", "native"),
    ("takes the wrong samples for r17", "sample(12 + lane, 2) - sample(12 + lane, 0)", "sample(8 + lane, 2) - sample(8 + lane, 0)", "native"),
    ("leaves r18", "ctx->gpr[18]._f32[lane] = 0x1p-15f * float(sample(12 + lane, 1));", "", "native"),
    ("takes r16 to r18 after the last samples", "const auto last = phase.positions;\n    resample_pcm16_cubic(source, phase, output.last(64));", "resample_pcm16_cubic(source, phase, output.last(64));\n    const auto last = phase.positions;", "native"),
    ("leaves its float flags", "    _mm_setcsr(csr);\n\n    for (unsigned group", "\n    for (unsigned group", "native"),
    ("closes one lane of the stack frame", "for (auto& word : ctx->gpr[1]._u32) word += 336;", "ctx->gpr[1]._u32[0] += 336;", "native"),
    ("gives the registers back in another order", "stack - 16 * (i + 1)", "stack - 16 * (4 - i)", "native"),
    ("does not queue the return of a lost frame", "SPU_RET(ctx);", "ctx->pc = ctx->gpr[0]._u32[0];", "native"),
    ("returns anywhere", 'if (spu_ls_read32(ctx, stack + 352) != 0xa5e0) return "return address";', "", "refused"),
    ("writes over its own source", "overlaps(p.destination, 4096, source, bytes) ||", "", "refused"),
    ("writes over the stack", "overlaps(p.destination, 4096, stack, 368) ||", "", "refused"),
    ("reads its own positions as samples", "overlaps(stack + 32, 16, source, bytes) ||", "", "refused"),
    ("lets the positions change the table", " || overlaps(stack + 32, 16, table, 224)", "", "refused"),
    ("reads past the local store", 'if (count > (SPU_LS_SIZE - source) / 2) return "PCM window";', "", "refused"),
    ("does not look at the table", 'if (std::memcmp(ctx->ls + table, ctx->ls + 0xfa50, 224)) return "sample permutation table";', "", "refused"),
    ("does not look at the code", 'if (!game_pcm_cubic_code_matches(ctx)) return "code/table identity";', "", "refused"),
    ("takes a sound that has begun", 'if (ctx->gpr[74]._u32[i]) return "loop entry";', "(void)i;", "refused"),
    ("reads the option for every sound", "policy().statistics) return", 'std::getenv("SPU_INTERP_STATS")) return', "once"),
    ("takes r16 to r18 for scratch", "(r >= 19 && r <= 61)", "(r >= 16 && r <= 61)", "lies"),
    ("compares nothing in the shadow mode", "if (std::memcmp(reference.get(), native.get(), sizeof(*ctx)) ||", "if (", "lies"),
)


def environment():
    if WINDOWS:
        from project import build_environment
        return build_environment()
    return dict(os.environ)


class Build:
    """The objects of the test. Only the adapter is compiled again for a mutant."""

    def __init__(self, folder):
        self.folder = Path(folder)
        self.environment = environment()
        self.compiler = self.environment["MV_CLANG"] if WINDOWS else os.environ.get("CXX") or shutil.which("c++")
        if not self.compiler:
            raise SystemExit("no C++ compiler: set CXX")
        self.common = [self.compile(path, name, vector) for path, name, vector in (
            (ROOT / "scripts/fixtures/pcm_cubic_adapter.cpp", "fixture", False),
            (SOURCE / "native_cpu.cpp", "cpu", False), (SOURCE / "pcm_cubic.cpp", "core", True))]

    def run(self, command):
        built = subprocess.run([str(part) for part in command], cwd=self.folder, env=self.environment,
                               capture_output=True, text=True)
        if built.returncode:
            raise SystemExit(f"build failed\n{built.stdout}{built.stderr}")

    def compile(self, source, name, vector=False):
        target = self.folder / (name + ".obj")
        if WINDOWS:
            options = ["/nologo", "/std:c++20", "/EHsc", "/O2", "/MD", "/UNDEBUG", "/D_CRT_SECURE_NO_WARNINGS",
                       "/clang:-fno-strict-aliasing", "/clang:-ffp-contract=off", *(["/arch:AVX2", "/fp:strict"] if vector else [])]
            command = [self.compiler, *options, *(f"/I{path}" for path in INCLUDES), "/c", source, f"/Fo{target}"]
        else:
            options = ["-std=c++20", "-O2", "-UNDEBUG", "-fno-strict-aliasing", "-ffp-contract=off", "-frounding-math",
                       *(["-mavx2", "-mfma"] if vector else [])]
            command = [self.compiler, *options, *(f"-I{path}" for path in INCLUDES), "-c", source, "-o", target]
        self.run(command)
        return target

    def program(self, adapter, name):
        target = self.folder / (name + ".exe")
        objects = [self.compile(adapter, name), *self.common]
        self.run([self.compiler, "/nologo", "/MD", *objects, f"/Fe:{target}"] if WINDOWS else [self.compiler, *objects, "-o", target])
        return target


def run(program, value, *mode, **options):
    """The result and the text of one run of the test program."""
    inherited = {key: text for key, text in os.environ.items() if key not in (SWITCH, "SPU_INTERP_STATS")}
    done = subprocess.run([str(program), *map(str, mode)], env={**inherited, **({SWITCH: value} if value else {}), **options},
                          capture_output=True, text=True, timeout=300)
    return done.returncode, done.stdout + done.stderr


def passes(program, mode):
    """Whether the program passes a mode. The message is that of the first failure."""
    if mode == "lies":
        number = 0
        while True:
            code, text = run(program, "shadow", "lie", number)
            if code == 3 and "lies:" in text:
                return number > 0, f"{number} wrong values found by the shadow mode"
            if code == 0 or "NATIVE_PCM_ERROR" not in text:
                return False, f"the shadow mode did not see wrong value {number}\n{text}"
            number += 1
    value = {"shadow": "shadow", "reference": "0"}.get(mode, "1")
    code, text = run(program, value, mode, **({"SPU_INTERP_STATS": "1"} if mode == "statistics" else {}))
    line = next((part for part in text.splitlines() if part.startswith(mode + ": passed")), None)
    return code == 0 and line is not None, line or text


def main():
    text = ADAPTER.read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="pcm-cubic-adapter-") as folder:
        build = Build(folder)
        program = build.program(ADAPTER, "production")
        for mode in ("native", "refused", "once", "shadow", "lies", "reference", "statistics"):
            good, message = passes(program, mode)
            if not good:
                raise SystemExit(f"{mode}: failed\n{message}")
            print(message)
        code, message = run(program, "2", "native")
        if code == 0 or f"{SWITCH} must be 0, shadow or 1" not in message:
            raise SystemExit(f"{SWITCH}=2 was taken\n{message}")
        for number, (wrong, old, new, mode) in enumerate(MUTANTS):
            if text.count(old) != 1:
                raise SystemExit(f"mutant {number} ({wrong}): the line occurs {text.count(old)} times")
            copy = Path(folder) / f"mutant{number}.cpp"
            copy.write_text(text.replace(old, new), encoding="utf-8", newline="\n")
            if passes(build.program(copy, f"mutant{number}"), mode)[0]:
                raise SystemExit(f"an adapter that {wrong} passes")
        print(f"{len(MUTANTS)} broken adapters fail")
    return 0


if __name__ == "__main__":
    sys.exit(main())
