"""Check the hook that reports graphics memory with a new owner (MS_MEMORY_GIVEN)

Authored blocks go through src/motorstorm/graphics_memory.cpp, in one process for each value of
the switch, because the hook reads it once. Two threads also ask for blocks at the same time.
Each broken version changes one place of the hook, and the CHECK with the given name must fail
with it. The hook must be bound and built with the native frame time. What the renderer does
with a report has a check of its own: check_memory_owner.py.
No game runs and no game file is read.

Run: python scripts/check_graphics_memory.py
"""

import contextlib
import io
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

SOURCE = ROOT / "src/motorstorm/graphics_memory.cpp"
FIXTURES = ROOT / "scripts/fixtures"
SWITCH = "MS_MEMORY_GIVEN"
VALUES = (None, "1", "00", "", "0")  # only "0" turns the hook off
# Where the first of two threads is held, and how many milliseconds the second one gets to come in.
# A broken version gets many more, because a busy PC is slow. It ends as soon as the second one is in.
HELD = ("one thread in the allocator", "one thread during a report")
PATIENCE, LONG_PATIENCE = 200, 30000

LOCK = "    const std::lock_guard<std::mutex> lock(mutex);\n"
TYPE = "    const unsigned type = static_cast<std::uint32_t>(context->gpr[6]) >> 29;   // the call does not keep r6\n"
ORIGINAL = "    game_original_allocate_region(context);\n"
REPORT = "vm_memory_given(static_cast<std::uint32_t>(first), static_cast<std::uint32_t>(behind - first));"
SWITCH_RULE = "!(text && text[0] == '0' && !text[1])"
BROKEN = (  # original, replacement, name of the CHECK that must fail, value of the switch
    (ORIGINAL, "", "original runs once", None),
    (ORIGINAL, ORIGINAL * 2, "original runs once", None),
    (ORIGINAL, ORIGINAL + "    context->gpr[6] = type;\n", "registers", None),
    (TYPE + ORIGINAL, ORIGINAL + TYPE, "same place", None),
    ("static_cast<std::uint32_t>(context->gpr[6]) >> 29", "static_cast<unsigned>(context->gpr[6] >> 29)", "types 5 and 6", None),
    ("    static std::mutex mutex;", "    std::mutex mutex;", HELD[0], None),
    (LOCK + TYPE + ORIGINAL, TYPE + ORIGINAL + LOCK, HELD[0], None),
    (REPORT, "mutex.unlock(); " + REPORT + " mutex.lock();", HELD[1], None),
    ("return type == 1", "return type == 3 || type == 1", "types 3, 4 and 7", None),
    ("return type == 1", "return type == 4 || type == 1", "types 3, 4 and 7", None),
    ("return type == 1", "return type == 7 || type == 1", "types 3, 4 and 7", None),
    (" || type == 2", "", "types 1 and 2", None),
    (" || type == 6", "", "types 5 and 6", None),
    ("type < 4", "type < 6", "video and main memory", None),
    ("type < 4", "type < 2", "types 1 and 2", None),
    ("!region || ", "", "nothing is free", None),
    ("!size || ", "", "size 0", None),
    (" || begin == 0xFFFFFFFFu", "", "offset without an address", None),
    ("0x1FFFFFFFu", "0xFFFFFFFFu", "same place", None),
    ("0x1FFFFFFFu", "0x0FFFFFFFu", "last page of the offsets", None),
    ("std::uint64_t end = std::uint64_t(begin) + size;", "std::uint32_t end = begin + size;", "last byte of the addresses", None),
    ("std::uint64_t(begin) + size;", "std::uint64_t(begin) + ((size + 4095u) & ~4095u);", "blocks that touch", None),
    ("    static std::map", "    std::map", "same place", None),
    ("    blocks[begin] = end;\n", "", "same place", None),
    ("    if (old != blocks.begin() && std::prev(old)->second > begin) --old;\n", "", "old block begins earlier", None),
    (" && std::prev(old)->second > begin", "", "first block", None),
    ("std::prev(old)->second > begin", "std::prev(old)->second >= begin", "blocks that touch", None),
    ("old->first < end", "old->first <= end", "blocks that touch", None),
    ("while (old != blocks.end()", "if (old != blocks.end()", "three old blocks", None),
    ("old = blocks.erase(old);", "++old;", "reported once", None),
    ("static_cast<std::uint32_t>(first), ", "begin, ", "larger block", None),
    ("static_cast<std::uint32_t>(first), ", "static_cast<std::uint32_t>(first < begin ? begin : first), ", "old block begins earlier", None),
    ("behind - first)", "(behind < end ? behind : end) - first)", "new block inside an old one", None),
    ("static const bool value", "const bool value", "switch read once", None),
    (SWITCH_RULE, "text && text[0] == '1' && !text[1]", "same place", None),
    (SWITCH_RULE, "!(text && text[0] == '0')", "same place", "00"),
    (SWITCH_RULE, "!(text && (!text[0] || (text[0] == '0' && !text[1])))", "same place", ""),
    (SWITCH_RULE, "!(text && text[0] == 'n' && !text[1])", "switch off", "0"),
)


def check_connection(text):
    """The binding, the build and the hook go together, and only with the native frame time."""
    contract = binding.GRAPHICS_MEMORY
    for part in (f"void {contract.original}(ppu_context*);", f"void {contract.native}(ppu_context* context) {{"):
        if text.count(part) != 1:
            raise SystemExit(f"{SOURCE.name}: {part!r} is missing")
    cmake = (ROOT / "src/motorstorm/native_world.cmake").read_text(encoding="utf-8")
    blocks = re.findall(r"^    if\((\w+)\)\n((?:        .*\n)+)    endif\(\)", cmake, re.M)
    if [option for option, lines in blocks if f"/{SOURCE.name}" in lines] != ["PORT_NATIVE_FRAME_TIME"]:
        raise SystemExit(f"native_world.cmake: {SOURCE.name} is not built with PORT_NATIVE_FRAME_TIME alone")
    for option, wanted in (("--frame-time", True), ("--job-wait", False)):
        arguments = ["native_game_binding", "--generated", "g", "--output", "o", "--elf", "e", "--manifest", "m", option]
        quiet = contextlib.redirect_stdout(io.StringIO())
        with patch.object(sys, "argv", arguments), quiet, patch.object(binding, "prepare", return_value={"bindings": []}) as prepared:
            binding.main()
        if (contract in prepared.call_args.kwargs["contracts"]) != wanted:
            raise SystemExit(f"native_game_binding.py {option} must {'' if wanted else 'not '}bind {contract.symbol}")


def compiler():
    name = os.environ.get("MV_CLANG") or os.environ.get("CXX") or shutil.which("clang-cl" if os.name == "nt" else "c++")
    if not name:
        raise SystemExit("no C++ compiler: set MV_CLANG or CXX")
    return name, Path(name).name.lower() in {"cl", "cl.exe", "clang-cl", "clang-cl.exe"}


def build(target, *files, strict=True):
    """Compile a file to an object, or a file and the object of the fixture to a program. A warning is
    an error, but not in a broken version."""
    name, windows = compiler()
    program = target.suffix == ".exe"
    includes = [f"-I{target.parent}", f"-I{ROOT / 'vendor/ps3recomp/include'}"]
    if windows:
        command = [name, "/nologo", "/std:c++17", "/O1", "/EHsc", *(["/W4", "/WX"] if strict else ["/w"]),
                   "/D_CRT_SECURE_NO_WARNINGS", *includes, *map(str, files), *([] if program else ["/c"]), f"/F{'e' if program else 'o'}{target}"]
    else:
        command = [name, "-std=c++17", "-O1", "-pthread", *(["-Wall", "-Wextra", "-Werror"] if strict else ["-w"]),
                   *includes, *map(str, files), *([] if program else ["-c"]), "-o", str(target)]
    built = subprocess.run(command, cwd=target.parent, capture_output=True, text=True)
    if built.returncode:
        raise SystemExit(f"build of {target.name} failed\n{built.stdout}{built.stderr}")


def run(target, value, name=None):
    environment = {key: text for key, text in os.environ.items() if key != SWITCH}
    if value is not None:
        environment[SWITCH] = value
    command = [str(target), "off" if value == "0" else "on", *(str(LONG_PATIENCE if name == place else PATIENCE) for place in HELD)]
    ran = subprocess.run(command, env=environment, capture_output=True, text=True, timeout=120)
    return ran.returncode, ran.stdout + ran.stderr


def main():
    text = SOURCE.read_text(encoding="utf-8")
    check_connection(text)
    with tempfile.TemporaryDirectory(prefix="graphics-memory-") as folder:
        folder = Path(folder)
        shutil.copyfile(FIXTURES / "native_scene_api.h", folder / "ppu_recomp.h")
        fixture = folder / "fixture.obj"
        build(fixture, FIXTURES / "graphics_memory.cpp")
        target = folder / "graphics_memory.exe"
        build(target, SOURCE, fixture)
        for value in VALUES:
            code, output = run(target, value)
            if code or output.strip() != "graphics memory: passed":
                raise SystemExit(f"{SWITCH}={value!r}: exit {code}\n{output}")
            print(f"{SWITCH}={'not set' if value is None else repr(value)}: passed")
        for number, (old, new, name, value) in enumerate(BROKEN):
            if text.count(old) != 1:
                raise SystemExit(f"broken version {number}: {old!r} occurs {text.count(old)} times")
            copy = folder / f"broken{number}.cpp"
            copy.write_text(text.replace(old, new), encoding="utf-8", newline="\n")
            target = folder / f"broken{number}.exe"
            build(target, copy, fixture, strict=False)
            code, output = run(target, value, name)
            failed = re.match(r"FAILED (.+), line \d+: ", output)
            if code != 1 or not failed or failed[1] != name:
                raise SystemExit(f"broken version {number}, {old!r} -> {new!r}: CHECK {name!r} must fail, exit {code}\n{output}")
            print(f"broken version {number}: rejected by {name!r}")
    print(f"PASS graphics memory: {len(VALUES)} values of the switch, {len(BROKEN)} broken versions fail")
    return 0


if __name__ == "__main__":
    sys.exit(main())
