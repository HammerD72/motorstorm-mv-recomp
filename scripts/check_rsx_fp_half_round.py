"""RSX_FP_HALF_ROUND: half registers with or without the rounding of each write.

Compiles the production rsx_fp_decompiler.c with the text fixture
(rsx_fp_half_round.c) and runs it without the switch, with 1 and with 0. The
fixture covers the lines of each write to a half register, the packed view of
its bits, condition codes, and each operation with half and with full sources:
with 0 the comparisons, fractions, floors and packed words round where they
read, and no other operation does.

Without the switch, and with 1, 64 programs give the text of a decompiler that
does not know the switch. Each broken decompiler must fail. On Windows FXC also
compiles the 64 programs: with 0 they have fewer instructions.
"""
import argparse
import ctypes
import os
from pathlib import Path
import re
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
VIDEO = ROOT / "vendor/ps3recomp/libs/video"
OUT = ROOT / "build/self-tests/fp-half-round"
EXACT = ("SLT", "SGE", "SLE", "SGT", "SNE", "SEQ", "FRC", "FLR", "PK2H", "UP4UB", "DIVSQ", "LIF")
READ = 'enabled = (e && strcmp(e, "0") == 0) ? 0 : 1;'
UNKNOWN = (READ, "enabled = 1;")   # the decompiler that does not know the switch
MUTANTS = {
    "the switch does nothing": UNKNOWN,
    "extra bits without the switch": (READ, 'enabled = (e && strcmp(e, "1") == 0) ? 1 : 0;'),
    "every value of the switch": (READ, "enabled = e ? 0 : 1;"),
    "each write rounds": ("if (fp_half_round_enabled()) {", "if (1) {"),
    "each read rounds": ("    default:\n        return 0;\n    }\n}\n\n/* The four colour exports",
                         "    default:\n        return 1;\n    }\n}\n\n/* The four colour exports"),
    "the first source rounds alone": ("s0.round = s1.round = s2.round = 1;", "s0.round = 1;"),
    "the reads round with the switch on": ("fp_reads_exact_half(opcode) && !fp_half_round_enabled()",
                                           "fp_reads_exact_half(opcode)"),
    "a condition code without the rounding": ("if (has_dest && dst_half && !fp_half_round_enabled())", "if (0)"),
    "a condition code of a full register": ("if (has_dest && dst_half && !fp_half_round_enabled())",
                                            "if (has_dest && !fp_half_round_enabled())"),
    "a condition code of no register": ("if (has_dest && dst_half && !fp_half_round_enabled())",
                                        "if ((dst_half || !has_dest) && !fp_half_round_enabled())"),
}
LIST = "static int fp_reads_exact_half("   # the operations that round where they read


def instructions(text):
    """The instructions of the compiled program, and how many of them convert halves."""
    compiler = ctypes.WinDLL("d3dcompiler_47.dll")

    def method(blob, index, result, *types):
        table = ctypes.cast(ctypes.cast(blob, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
        return ctypes.WINFUNCTYPE(result, ctypes.c_void_p, *types)(table[index])

    def content(blob):
        data = ctypes.string_at(method(blob, 3, ctypes.c_void_p)(blob), method(blob, 4, ctypes.c_size_t)(blob))
        method(blob, 2, ctypes.c_ulong)(blob)
        return data

    code, errors, listing = ctypes.c_void_p(), ctypes.c_void_p(), ctypes.c_void_p()
    source = text.encode()
    result = compiler.D3DCompile(source, ctypes.c_size_t(len(source)), None, None, None, b"main", b"ps_5_0",
                                 1 << 15, 0, ctypes.byref(code), ctypes.byref(errors))
    assert result >= 0, content(errors).decode(errors="replace") if errors else hex(result)
    program = content(code)
    assert compiler.D3DDisassemble(program, ctypes.c_size_t(len(program)), 0, None, ctypes.byref(listing)) >= 0
    operations = re.findall(r"^\s*([a-z][a-z0-9_]*)", content(listing).decode(errors="replace"), re.M)
    return len(operations), sum(name in ("f32tof16", "f16tof32") for name in operations)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--compiler")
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
    fixture = ROOT / "scripts/fixtures/rsx_fp_half_round.c"

    def build(label, source):
        work = OUT / re.sub(r"\W+", "-", label)
        work.mkdir(exist_ok=True)
        path = work / "rsx_fp_decompiler.c"
        path.write_text(source, encoding="utf-8")
        exe = work / ("half-round" + (".exe" if os.name == "nt" else ""))
        if msvc:
            command = [compiler, "/nologo", "/std:c17", "/O2", "/UNDEBUG", "/D_CRT_SECURE_NO_WARNINGS",
                       "/I" + str(VIDEO), "/I" + str(ROOT / "vendor/ps3recomp/include"),
                       "/I" + str(ROOT / "scripts/fixtures"), str(fixture), str(path), "/Fe" + str(exe)]
        else:
            command = [compiler, "-std=c17", "-O2", "-UNDEBUG", "-I" + str(VIDEO),
                       "-I" + str(ROOT / "vendor/ps3recomp/include"), "-I" + str(ROOT / "scripts/fixtures"),
                       str(fixture), str(path), "-lm", "-o", str(exe)]
        result = subprocess.run(command, cwd=work, capture_output=True, text=True, timeout=120)
        assert not result.returncode, label + ": " + result.stdout + result.stderr
        return exe

    def run(exe, value, *arguments):
        environment = {key: text for key, text in os.environ.items() if key != "RSX_FP_HALF_ROUND"}
        if value is not None:
            environment["RSX_FP_HALF_ROUND"] = value
        result = subprocess.run([str(exe), *arguments], cwd=OUT, env=environment, capture_output=True, text=True, timeout=60)
        return result.returncode, result.stdout, result.stderr

    source = args.source.read_text(encoding="utf-8")
    exe = build("production", source)
    for value in (None, "1", "", "0"):
        code, output, log = run(exe, value)
        assert code == 0 and re.search(r"checks=\d+ failures=0", output), (value, output)
        assert ("[FPROUND]" in log) == (value == "0"), (value, log)
        print("PASS RSX_FP_HALF_ROUND %s: %s" % ("not set" if value is None else repr(value), output.strip()))
    assert source.count(UNKNOWN[0]) == 1
    before = run(build("unknown", source.replace(*UNKNOWN)), "0", "--all")[1]
    texts = {value: run(exe, value, "--all")[1] for value in (None, "1", "0")}
    assert before.count("--- ") == 64 and texts[None] == before and texts["1"] == before and texts["0"] != before
    print("PASS 64 programs without the switch and with 1 have the text of a decompiler that does not know it")
    if os.name == "nt":
        total = {}
        for value in ("1", "0"):
            total[value] = [instructions(text.split("\n", 1)[1]) for text in texts[value].split("--- ")[1:]]
        assert all(keep[0] <= round[0] for keep, round in zip(total["0"], total["1"]))
        count = {value: [sum(column) for column in zip(*total[value])] for value in total}
        assert count["0"][0] < count["1"][0] and count["0"][1] < count["1"][1], count
        print("PASS FXC: %d instructions with the rounding (%d convert halves), %d without (%d)"
              % (*count["1"], *count["0"]))
    broken = {}
    for label, (old, new) in MUTANTS.items():
        assert source.count(old) == 1, (label, source.count(old))
        broken[label] = source.replace(old, new)
    head, rest = source.split(LIST, 1)
    for name in EXACT:
        broken[name + " without the rounding"] = head + LIST + rest.replace("case OP_%s:" % name, "", 1)
    for label, text in broken.items():
        exe = build(label, text)
        assert any(run(exe, value)[0] for value in (None, "1", "0")), "accepted: " + label
    print("PASS %d broken decompilers fail" % len(broken))


if __name__ == "__main__":
    main()
