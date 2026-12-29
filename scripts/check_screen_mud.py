"""Check that the mud on the camera lens keeps the pace of the console (MS_SCREEN_MUD)

Authored frames of many lengths go through src/motorstorm/screen_mud.cpp, with the switch on and
off. Each mutant changes one line of the hook, and the check must fail with it. The launch option
is read from scripts/run.py. No game runs and no game file is read.

Run: python scripts/check_screen_mud.py
"""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "src/motorstorm/screen_mud.cpp"
FIXTURES = ROOT / "scripts/fixtures"
STATES = (("on", {}), ("on", {"MS_SCREEN_MUD": "1"}), ("on", {"MS_FRAME_TIME": "1"}),
          ("off", {"MS_SCREEN_MUD": "0"}), ("off", {"MS_FRAME_TIME": "0"}),
          ("off", {"MS_SCREEN_MUD": "1", "MS_FRAME_TIME": "0"}))
MUTANTS = (  # original, replacement, state that must fail
    ("    game_original_camera_splats_update(context);\n}", "}", 0),
    ("    game_original_camera_splats_update(context);\n    std::memcpy", "    std::memcpy", 0),
    ("kTick = 33333;", "kTick = 16667;", 0),
    ("kSlack = 2000;", "kSlack = 0;", 0),
    ("kSlack = 2000;", "kSlack = 12000;", 0),
    ("kRealTime = 0x98;", "kRealTime = 0x58;", 0),
    ("std::uint64_t(word(globals + kRealTime)) << 32 | ", "", 0),
    ("if (cut || object", "if (object", 0),
    (" || object != lens.object", "", 0),
    (" || passed < 0", "", 0),
    ("        lens.object = object;\n", "", 0),
    ("        lens.owed = 0;\n        return true;", "        return true;", 0),
    ("    lens.time = now;\n", "", 0),
    ("lens.owed -= kTick;", "lens.owed = 0;", 0),
    ("    if (lens.owed > kTick) lens.owed = 0;", "    ", 0),
    ("        if (globals) {", "        {", 0),
    ("context->gpr[4] != 0", "context->gpr[4] == 0", 0),
    ("!(mode && !std::strcmp(mode, \"0\"))", "mode && !std::strcmp(mode, \"1\")", 0),
    ("!(mode && !std::strcmp(mode, \"0\")) && ", "", 3),
    (" && !(base && !std::strcmp(base, \"0\"))", "", 4),
    ("                draw_dust(context);\n", "", 0),
    ("i < kDustSpots; ++i", "i + 1 < kDustSpots; ++i", 0),
    ("kDustLife = 0x10;", "kDustLife = 0x14;", 0),
    ("    if (!dust) return;\n", "", 0),
    ("    std::memcpy(at + kMudView, at + kMotionView, 4);\n", "", 0),
    ("    std::memcpy(at + kPictureView, at + kMotionView, 4);\n", "", 0),
    ("    std::memset(at + kWaiting, 0, 4);\n", "", 0),
    ("    std::memcpy(at, kept, sizeof kept);\n", "", 0),
    ("kLensBytes = 0x29C;", "kLensBytes = 0x298;", 0),
    ("    std::memcpy(motion, clears, sizeof clears);\n", "", 0),
)


def compiler():
    name = os.environ.get("MV_CLANG") or os.environ.get("CXX") or shutil.which("clang-cl" if os.name == "nt" else "c++")
    if not name:
        raise SystemExit("no C++ compiler: set MV_CLANG or CXX")
    return name, Path(name).name.lower() in {"cl", "cl.exe", "clang-cl", "clang-cl.exe"}


def build(source, target):
    name, windows = compiler()
    files = [str(FIXTURES / "screen_mud.cpp"), str(source)]
    if windows:
        command = [name, "/nologo", "/std:c++17", "/O2", "/EHsc", "/D_CRT_SECURE_NO_WARNINGS",
                   f"/I{target.parent}", *files, f"/Fe:{target}"]
    else:
        command = [name, "-std=c++17", "-O2", "-Wall", "-Wextra", f"-I{target.parent}", *files, "-o", str(target)]
    built = subprocess.run(command, cwd=target.parent, capture_output=True, text=True)
    if built.returncode:
        raise SystemExit(f"build failed\n{built.stdout}{built.stderr}")


def passes(target, state):
    mode, values = state
    environment = {key: text for key, text in os.environ.items() if key not in ("MS_SCREEN_MUD", "MS_FRAME_TIME")}
    run = subprocess.run([str(target), mode], env={**environment, **values}, capture_output=True, text=True, timeout=120)
    return run.returncode == 0 and "screen mud: passed" in run.stdout, run.stdout + run.stderr


def main():
    launcher = (ROOT / "scripts/run.py").read_text(encoding="utf-8")
    for part in ("'--screen-mud',choices=('0','1'),default='1'", "env.pop('MS_SCREEN_MUD',None)",
                 "if args.screen_mud=='0':env['MS_SCREEN_MUD']='0'",
                 "if 'MS_SCREEN_MUD' in env:record['environment']['MS_SCREEN_MUD']=env['MS_SCREEN_MUD']"):
        if launcher.count(part) != 1:
            raise SystemExit(f"scripts/run.py: {part!r} is missing")
    text = SOURCE.read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="screen-mud-") as folder:
        folder = Path(folder)
        shutil.copyfile(FIXTURES / "ai_drive_api.h", folder / "ppu_recomp.h")
        target = folder / "screen_mud.exe"
        build(SOURCE, target)
        for state in STATES:
            good, output = passes(target, state)
            if not good:
                raise SystemExit(f"{state}: failed\n{output}")
            print(f"{state[0]}, {state[1] or 'no switch'}: passed")
        for value in ("2", "on"):
            if passes(target, ("on", {"MS_SCREEN_MUD": value}))[0]:
                raise SystemExit(f"MS_SCREEN_MUD={value!r} was accepted")
        for number, (old, new, state) in enumerate(MUTANTS):
            if text.count(old) != 1:
                raise SystemExit(f"mutant {number}: {old!r} occurs {text.count(old)} times")
            copy = folder / f"mutant{number}.cpp"
            copy.write_text(text.replace(old, new), encoding="utf-8", newline="\n")
            target = folder / f"mutant{number}.exe"
            build(copy, target)
            if passes(target, STATES[state])[0]:
                raise SystemExit(f"mutant {number} passed: {old!r}")
        print(f"{len(MUTANTS)} mutants fail")
    return 0


if __name__ == "__main__":
    sys.exit(main())
