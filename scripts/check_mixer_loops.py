"""Check the native loops of the sound mixer (MS_NATIVE_MIXER_LOOPS)

src/motorstorm/mixer_loops.cpp does the passes of the small loops of the sound mixer and of its race
filter with AVX2. mixer_loops_adapter.cpp connects them with the lifted loops. The fixture compares
both files with a reference that does the arithmetic of the SPU with whole numbers: ordinary and
special samples, silence of both signs, numbers that vanish, numbers near and above the limits,
ranges that overlap, addresses at and over the end of the local store, and registers that the
native code must refuse. After each loop the whole context must be the same, and the lifted loop
must have done exactly the passes from the end of the native part on.

Each mutant changes one place, and the check must fail with it. With a wrong mixer_loops.cpp the
switch value shadow must stop the program. The table of the binding script and that of the adapter
must name the same loops. No game runs and no game file is read.

Needs a processor with AVX2 and FMA, and clang-cl (Windows, MV_CLANG) or c++ (Linux, CXX).
Run: python scripts/check_mixer_loops.py
"""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import native_game_binding as binding  # noqa: E402

CORE = ROOT / "src/motorstorm/mixer_loops.cpp"
ADAPTER = ROOT / "src/motorstorm/mixer_loops_adapter.cpp"
FIXTURE = ROOT / "scripts/fixtures/mixer_loops.cpp"
CPU = ROOT / "src/motorstorm/native_cpu.cpp"
INCLUDES = (ROOT / "src/motorstorm", ROOT / "vendor/ps3recomp/runtime/spu", ROOT / "vendor/ps3recomp/include")
WINDOWS = os.name == "nt"
FINGERPRINT = "0x8B06A1CF24001C90"  # of the race filter, docs/research/SPU_INVENTORY.md
SWITCH = "MS_NATIVE_MIXER_LOOPS"
MUTANTS = (  # file, original, replacement, test and switch value that must fail
    # the arithmetic
    (CORE, "{ return _mm256_add_ps(value, _mm256_setzero_ps()); }", "{ return value; }", "core", "0"),
    (CORE, "return _mm256_fmadd_ps(gains, load(from), load(to));",
     "return _mm256_add_ps(_mm256_mul_ps(gains, load(from)), load(to));", "core", "0"),
    (CORE, "bits = 0xffc0;", "bits = 0x9fc0;", "core", "0"),
    (CORE, "bits = 0xffc0;", "bits = 0x7f80;", "core", "0"),
    (CORE, "bits = 0xffc0;", "bits = 0xff80;", "core", "0"),
    (CORE, "        if (!held_) _mm_setcsr(saved_);\n", "", "core", "0"),
    # the end of the native part
    (CORE, "two_to_127 = 0x7f000000;", "two_to_127 = 0x7f800000;", "core", "0"),
    (CORE, "two_to_127 = 0x7f000000;", "two_to_127 = 0x7e800000;", "core", "0"),
    (CORE, "            return pass;\n        store(target, r0);", "            return pass + 1;\n        store(target, r0);", "core", "0"),
    (CORE, "        const __m256 r1 = ", "        store(target, r0);\n        const __m256 r1 = ", "core", "0"),
    (CORE, "_mm256_max_epi32(magnitude(r2), magnitude(r3))", "magnitude(r2)", "core", "0"),
    (CORE, "        const __m256i q2 = _mm256_loadu_si256(from + 2), q3 = _mm256_loadu_si256(from + 3);\n"
           "        auto* to = reinterpret_cast<__m256i*>(target);\n        _mm256_storeu_si256(to, q0);\n",
     "        auto* to = reinterpret_cast<__m256i*>(target);\n        _mm256_storeu_si256(to, q0);\n"
     "        const __m256i q2 = _mm256_loadu_si256(from + 2), q3 = _mm256_loadu_si256(from + 3);\n", "core", "0"),
    # the envelope
    (CORE, "pass / envelope_gain_passes % envelope_gains;", "pass / envelope_gain_passes % 4;", "core", "0"),
    (CORE, "        if (done < run) break;\n", "        if (done < run) ++pass;\n", "core", "0"),
    # the filter
    (CORE, "_mm256_fmadd_ps(_mm256_loadu_ps(in + i), b2,\n            _mm256_fmadd_ps(_mm256_loadu_ps(in + 1 + i), b1,",
     "_mm256_fmadd_ps(_mm256_loadu_ps(in + 1 + i), b1,\n            _mm256_fmadd_ps(_mm256_loadu_ps(in + i), b2,", "core", "0"),
    (CORE, "y2 = _mm_fmadd_ss(y2, a2, _mm_fmadd_ss(y1, a1, _mm_load_ss(part + i)));",
     "y2 = _mm_fmadd_ss(y1, a1, _mm_fmadd_ss(y2, a2, _mm_load_ss(part + i)));", "core", "0"),
    (CORE, "two_to_63 = 0x5f000000", "two_to_63 = 0x7f000000", "core", "0"),
    (CORE, "_mm256_max_epi32(magnitude(result), magnitude(_mm256_loadu_ps(in + 2 + i)))", "magnitude(result)", "core", "0"),
    (CORE, "        if (!below(factor, two_to_31)) return 0;", "        if (!below(factor, two_to_127)) return 0;", "core", "0"),
    (CORE, "        if (!below(sample, two_to_63)) return 0;", "        if (!below(sample, two_to_127)) return 0;", "core", "0"),
    (CORE, "        state.x1 = in[next + 1];", "        state.x1 = in[next + 1] + 0.0f;", "core", "0"),
    (CORE, "_mm_store_ss(&state.y1, _mm_add_ss(_mm_load_ss(out + next + 1), zero));",
     "_mm_store_ss(&state.y1, _mm_load_ss(out + next + 1));", "core", "0"),
    # the loops behind the binding
    (ADAPTER, "LOOP(cf18, gain_add, 20, 18, 0, 19, 22, 0)", "LOOP(cf18, gain_add, 20, 18, 0, 19, 21, 0)", "bound", "1"),
    (ADAPTER, "LOOP(c93c, copy, 11, 10, 0, 0, 10, 12)", "LOOP(c93c, copy, 10, 11, 0, 0, 10, 12)", "bound", "1"),
    (ADAPTER, "    const std::uint32_t most = work.passes - 1;\n    std::uint8_t* const to",
     "    const std::uint32_t most = work.passes;\n    std::uint8_t* const to", "bound", "1"),
    (ADAPTER, "add_to(ctx, loop.counter, done * 8);\n    add(counts.passes, done);\n    if (done < most) add(counts.stopped, 1);\n}\n\n// ---- The volume",
     "add_to(ctx, loop.counter, most * 8);\n    add(counts.passes, done);\n    if (done < most) add(counts.stopped, 1);\n}\n\n// ---- The volume", "bound", "1"),
    (ADAPTER, "    for (auto& lane : ctx->gpr[reg]._u32) lane += amount;", "    ctx->gpr[reg]._u32[0] += amount;", "bound", "1"),
    (ADAPTER, " || left / step > SPU_LS_SIZE / mixer_pass_bytes", "", "bound", "1"),
    (ADAPTER, '    if (address & 15) return "alignment";\n', "", "bound", "1"),
    (ADAPTER, '    if (address > SPU_LS_SIZE - bytes) return "range";\n', "", "bound", "1"),
    (ADAPTER, '    if (address <= 0x12f0 && 0x12f0 < address + bytes) return "policy";\n', "", "bound", "1"),
    (ADAPTER, '    if (g_spu_ls_gate > 0) return "probe";\n', "", "bound", "1"),
    # the volume of a voice
    (ADAPTER, '    if (ctx->int_enable) return "interrupts";\n', "", "bound", "1"),
    (ADAPTER, '    if (yz_lockstep_enabled()) return "lockstep";\n', "", "bound", "1"),
    (ADAPTER, "overlap(work.output, bytes, channel_count, 16) || ", "", "bound", "1"),
    (ADAPTER, " || overlap(work.output, bytes, gain_table, gain_table_bytes)", "", "bound", "1"),
    (ADAPTER, "    set_all(ctx, 13, pass * 8);", "    set_all(ctx, 13, 0);", "bound", "1"),
    (ADAPTER, "    set_all(ctx, 20, channel);", "    set_all(ctx, 20, 0);", "bound", "1"),
    (ADAPTER, "    set_all(ctx, 16, 0x10203);\n", "", "bound", "1"),
    # the race filter
    (ADAPTER, 'if (!filter_is_loaded(ctx)) return "another effect";', "filter_is_loaded(ctx);", "bound", "1"),
    (ADAPTER, "if (!known || std::memcmp(last, code, filter_code_bytes)) {", "if (!known) {", "bound", "1"),
    (ADAPTER, 'return overlap(work.input, bytes, work.output, bytes) ? "overlap" : nullptr;', "return nullptr;", "bound", "1"),
    (ADAPTER, '        if (word(ctx, fixed.reg) != fixed.value) return "registers";', "        if (!fixed.reg) return nullptr;", "bound", "1"),
    (ADAPTER, "set_first(ctx, 24, state.x1);", "set_first(ctx, 24, state.x2);", "bound", "1"),
    (ADAPTER, "set_first(ctx, loop.y1, state.y1);", "set_first(ctx, loop.y1, state.y2);", "bound", "1"),
    (ADAPTER, "            compare_filter(ctx, loop, work);\n            return;", "            compare_filter(ctx, loop, work);", "bound", "shadow"),
)
# With these the switch value shadow must report a difference in the named loop.
SEEN_BY_SHADOW = (
    (CORE, MUTANTS[1][1], MUTANTS[1][2], "b3c8"),
    (CORE, "return _mm256_mul_ps(gain, load(from));", "return _mm256_mul_ps(load(from), load(from));", "afb0"),
    (CORE, "        _mm256_storeu_si256(to + 3, q3);", "        _mm256_storeu_si256(to + 3, q2);", "aee8"),
    (CORE, "        _mm256_storeu_si256(to + 3, fill);", "", "7e48"),
    (CORE, MUTANTS[12][1], MUTANTS[12][2], "4400"),
    (CORE, MUTANTS[15][1], MUTANTS[15][2], "2f210"),
    (ADAPTER, "    set_all(ctx, 19, channel * channel_passes * mixer_pass_bytes);", "    set_all(ctx, 19, 0);", "4400"),
)


def compiler():
    name = os.environ.get("MV_CLANG") or os.environ.get("CXX") or shutil.which("clang-cl" if WINDOWS else "c++")
    if not name:
        raise SystemExit("no C++ compiler: set MV_CLANG or CXX")
    return name


def execute(command, folder):
    done = subprocess.run([str(part) for part in command], cwd=folder, capture_output=True, text=True, errors="replace")
    if done.returncode:
        raise SystemExit(f"build failed\n{done.stdout}{done.stderr}")


def compile_file(source, text, folder, name):
    """One object file. The options for the arithmetic are those of src/motorstorm/native_world.cmake."""
    path = folder / f"{name}.cpp"
    path.write_text(text, encoding="utf-8", newline="\n")
    target = folder / (name + (".obj" if WINDOWS else ".o"))
    if WINDOWS:
        command = [compiler(), "/nologo", "/std:c++20", "/O2", "/EHsc", "/D_CRT_SECURE_NO_WARNINGS",
                   "/DMOTORSTORM_RACE_FILTER=1", *(f"/I{path}" for path in INCLUDES), "/c", path, f"/Fo{target}"]
        command += ["/arch:AVX2", "/fp:strict"] if source == CORE else []
    else:
        command = [compiler(), "-std=c++20", "-O2", "-Wall", "-Wextra", "-DMOTORSTORM_RACE_FILTER=1",
                   *(f"-I{path}" for path in INCLUDES), "-c", path, "-o", target]
        command += ["-mavx2", "-mfma", "-ffp-contract=off", "-frounding-math"] if source == CORE else []
    execute(command, folder)
    return target


def link(objects, folder, name):
    target = folder / (name + ".exe")
    execute([compiler(), "/nologo", *objects, f"/Fe:{target}"] if WINDOWS else [compiler(), *objects, "-o", target], folder)
    return target


def run(program, test, switch):
    environment = {key: text for key, text in os.environ.items() if key != SWITCH}
    if switch is not None:
        environment[SWITCH] = switch
    try:
        done = subprocess.run([str(program), test], env=environment, capture_output=True, text=True, errors="replace", timeout=120)
    except subprocess.TimeoutExpired:
        return False, "no end after 120 seconds"
    if done.returncode == 77:
        raise SystemExit(done.stdout)
    return done.returncode == 0 and f"mixer loops: passed {test}" in done.stdout, done.stdout + done.stderr


def authored_fingerprint():
    """FNV-1a-64, as the runtime has it, of the module that the fixture writes."""
    number = 1469598103934665603
    for i in range(0x740):
        number = ((number ^ (i * 7 + 3 & 255)) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return f"0x{number:016X}"


def check_names():
    text = ADAPTER.read_text(encoding="utf-8")
    rows = re.findall(r"^    LOOP\((\w+), (?:gain_add|gain|copy|fill), ", text, re.M)
    for contract in binding.MIXER_LOOPS:
        address = contract.symbol[-4:].lower()
        if (contract.symbol, contract.original, contract.native) != (
                f"spu_0000_at_00EDE500_spu_func_0000{address.upper()}", f"game_original_mixer_{address}", f"motorstorm_mixer_{address}"):
            raise SystemExit(f"{contract.symbol}: wrong names in the binding script")
    if sorted(rows) != sorted(contract.symbol[-4:].lower() for contract in binding.MIXER_LOOPS):
        raise SystemExit("the binding script and the adapter do not have the same loops")
    single = (binding.MIXER_ENVELOPE, *binding.RACE_FILTER)
    for contract in single:
        if f"{contract.native}(spu_context* ctx) {{ run_" not in text or f"{contract.original}(spu_context*);" not in text:
            raise SystemExit(f"{contract.symbol} is not connected")
    everything = (*binding.MIXER_LOOPS, *single)
    if any(contract.context != "spu_context" or len(contract.body_sha256) != 64 for contract in everything) or \
            len({contract.body_sha256 for contract in everything}) != len(everything):
        raise SystemExit("a hash of the binding script is missing or used twice")
    inventory = (ROOT / "docs/research/SPU_INVENTORY.md").read_text(encoding="utf-8")
    if text.count(FINGERPRINT) != 1 or f"`mstream_dsp_dbg_race_b2EF80` | 1856 (0x740, PT_LOAD)" not in inventory \
            or f"staged {FINGERPRINT[2:]} (probe at module +0xF8)" not in inventory:
        raise SystemExit("the fingerprint of the race filter differs from docs/research/SPU_INVENTORY.md")
    cmake = (ROOT / "src/motorstorm/native_world.cmake").read_text(encoding="utf-8")
    if not all(f'"${{MOTORSTORM_NATIVE_SOURCE_DIR}}/{path.name}"' in cmake for path in (CORE, ADAPTER)):
        raise SystemExit("a file of the mixer loops is not in the build")
    print(f"{len(everything)} functions connected")


def check_selection(folder):
    """--pcm-cubic takes the loops of the mixer. The race filter comes along when the tree has its module."""
    chosen = []

    def prepare(*args, contracts, **more):
        chosen.append(contracts)
        return {"bindings": []}

    for option, module, wanted in ((True, False, (binding.PCM_CUBIC, *binding.MIXER_LOOPS, binding.MIXER_ENVELOPE)),
                                   (True, True, (binding.PCM_CUBIC, *binding.MIXER_LOOPS, binding.MIXER_ENVELOPE, *binding.RACE_FILTER)),
                                   (False, True, ())):
        for second in (False, True):
            ppu, spu = folder / f"ppu-{option}-{module}-{second}", folder / f"spu-{option}-{module}-{second}"
            ppu.mkdir()
            spu.mkdir()
            if module:
                ((spu if second else ppu) / binding.RACE_FILTER[0].directory).mkdir(parents=True)
            arguments = ["native_game_binding.py", "--generated", str(ppu), "--output", str(folder / "o"), "--elf", str(folder / "e"),
                         "--manifest", str(folder / "m"), "--without-world-transforms"]
            arguments += (["--pcm-cubic"] if option else []) + (["--spu-generated", str(spu)] if second else [])
            with patch.object(binding, "prepare", prepare), patch.object(sys, "argv", arguments):
                binding.main()
            if tuple(chosen[-1]) != wanted:
                raise SystemExit(f"--pcm-cubic {option}, module {module}: wrong functions")
    print("selection by --pcm-cubic: passed")


def main():
    check_names()
    texts = {path: path.read_text(encoding="utf-8") for path in (CORE, ADAPTER, FIXTURE, CPU)}
    texts[ADAPTER] = texts[ADAPTER].replace(FINGERPRINT, authored_fingerprint())
    with tempfile.TemporaryDirectory(prefix="mixer-loops-", ignore_cleanup_errors=True) as name:
        folder = Path(name)
        check_selection(folder)
        with ThreadPoolExecutor(3) as pool:
            good = dict(zip(texts, pool.map(lambda path: compile_file(path, texts[path], folder, "good_" + path.parent.name + "_" + path.stem), texts)))
            program = link(good.values(), folder, "good")
            for test, switch in (("core", None), ("bound", None), ("bound", "0"), ("bound", "1"), ("bound", "shadow")):
                passed, output = run(program, test, switch)
                if not passed:
                    raise SystemExit(f"{test}, {SWITCH}={switch}: failed\n{output}")
                if ("[native-mixer-loops]" in output) != (switch in ("1", "shadow")):
                    raise SystemExit(f"{test}, {SWITCH}={switch}: wrong log\n{output}")
                print(f"{test}, {SWITCH}={switch}: passed")
            for switch, compared in (("1", 0), ("shadow", 2 * 4096 + 4095)):
                passed, output = run(program, "log", switch)
                line = (f"[native-mixer-loops] calls=16384 passes={4096 * 31 + 4096 * 5 + 4095 * 31} stopped=4096 refused=4096 "
                        f"compared={compared} | b3c8=4096 afb0=4096 aee8=4096 4400=4096")
                if not passed or output.count(line + "\n") != 1 or output.count("first refusal: loop=aee8 reason=alignment") != 1:
                    raise SystemExit(f"log, {SWITCH}={switch}: failed\n{output}")
                print(f"log, {SWITCH}={switch}: passed")
            passed, output = run(program, "bound", "2")
            if passed or f"NATIVE_MIXER_ERROR {SWITCH} must be 0, shadow or 1" not in output:
                raise SystemExit(f"{SWITCH}=2 was accepted\n{output}")

            def mutate(job):
                number, (path, old, new, *rest) = job
                if texts[path].count(old) != 1:
                    raise SystemExit(f"mutant {number}: {old!r} occurs {texts[path].count(old)} times")
                changed = compile_file(path, texts[path].replace(old, new), folder, f"mutant{number}")
                return rest, new, link([changed if source == path else good[source] for source in good], folder, f"mutant{number}")

            for (test, switch), new, program in pool.map(mutate, enumerate(MUTANTS)):
                if run(program, test, switch)[0]:
                    raise SystemExit(f"not found: {new!r}")
            print(f"{len(MUTANTS)} mutants found")
            for (loop,), new, program in pool.map(mutate, enumerate(SEEN_BY_SHADOW, len(MUTANTS))):
                passed, output = run(program, "bound", "shadow")
                if passed or f"NATIVE_MIXER_DIFFERENCE loop={loop} " not in output:
                    raise SystemExit(f"shadow does not report {new!r}\n{output[-2000:]}")
            print(f"{len(SEEN_BY_SHADOW)} wrong forms reported by {SWITCH}=shadow")
    print("mixer loops: passed")


if __name__ == "__main__":
    main()
