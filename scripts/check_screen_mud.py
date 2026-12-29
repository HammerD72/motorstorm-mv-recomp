"""Check that the mud on the camera lens keeps the pace of the console (MS_SCREEN_MUD)

Authored frames of many lengths go through src/motorstorm/screen_mud.cpp, with the switch on and
off. Each mutant changes one line of the hook, and the check must fail with it. The launch option
is read from scripts/run.py. With MS_SCREEN_MUD_LOG=1 the fixture runs three seconds and one
second after the timer starts again: the check reads the four [screen-mud] lines of the log.
No game runs and no game file is read.

Run: python scripts/check_screen_mud.py
"""

import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "src/motorstorm/screen_mud.cpp"
PACE = ROOT / "src/motorstorm/console_pace.h"
FIXTURES = ROOT / "scripts/fixtures"
SWITCHES = ("MS_SCREEN_MUD", "MS_FRAME_TIME", "MS_SCREEN_MUD_LOG")
STATES = (("on", {}), ("on", {"MS_SCREEN_MUD": "1"}), ("on", {"MS_FRAME_TIME": "1"}),
          ("off", {"MS_SCREEN_MUD": "0"}), ("off", {"MS_FRAME_TIME": "0"}),
          ("off", {"MS_SCREEN_MUD": "1", "MS_FRAME_TIME": "0"}),
          # the log line: mode, switches, what a line counts, the length of a frame in microseconds
          ("log", {}, "steps", 16667), ("log", {"MS_SCREEN_MUD": "0"}, "frames", 16667),
          ("log", {}, "steps", 12000))
MUTANTS = (  # file, original, replacement, state that must fail
    (SOURCE, "    game_original_camera_splats_update(context);\n}", "}", 0),
    (SOURCE, "    game_original_camera_splats_update(context);\n    std::memcpy", "    std::memcpy", 0),
    (PACE, "kTick = 33333;", "kTick = 16667;", 0),
    (PACE, "kSlack = 2000;", "kSlack = 0;", 0),
    (PACE, "kSlack = 2000;", "kSlack = 12000;", 0),
    (PACE, "kRealTime = 0x98;", "kRealTime = 0x58;", 0),
    (PACE, "    std::memcpy(&time, vm_base + globals + kRealTime, 8);\n", "    time = 0; std::memcpy(reinterpret_cast<char*>(&time) + 4, vm_base + globals + kRealTime + 4, 4);\n", 0),
    (SOURCE, "restart = cut || object", "restart = object", 0),
    (SOURCE, " || object != lens.object", "", 0),
    (PACE, " || passed < 0", "", 0),
    (SOURCE, "        lens.object = object;\n", "", 0),
    (PACE, "            owed = 0;\n            return true;", "            return true;", 0),
    (PACE, "        time = now;\n", "", 0),
    (PACE, "owed -= kTick;", "owed = 0;", 0),
    (PACE, "        owed %= kTick;", "        ", 0),
    (PACE, "    if (!globals) return false;\n", "", 0),
    (SOURCE, "context->gpr[4] != 0", "context->gpr[4] == 0", 0),
    (SOURCE, "!(mode && !std::strcmp(mode, \"0\"))", "mode && !std::strcmp(mode, \"1\")", 0),
    (SOURCE, "!(mode && !std::strcmp(mode, \"0\")) && ", "", 3),
    (SOURCE, " && !(base && !std::strcmp(base, \"0\"))", "", 4),
    (SOURCE, "            draw_dust(context);\n", "", 0),
    (SOURCE, "i < kDustSpots; ++i", "i + 1 < kDustSpots; ++i", 0),
    (SOURCE, "kDustLife = 0x10;", "kDustLife = 0x14;", 0),
    (SOURCE, "    if (!dust) return;\n", "", 0),
    (SOURCE, "    std::memcpy(at + kMudView, at + kMotionView, 4);\n", "", 0),
    (SOURCE, "    std::memcpy(at + kPictureView, at + kMotionView, 4);\n", "", 0),
    (SOURCE, "    std::memset(at + kWaiting, 0, 4);\n", "", 0),
    (SOURCE, "    std::memcpy(at, kept, sizeof kept);\n", "", 0),
    (SOURCE, "kLensBytes = 0x29C;", "kLensBytes = 0x298;", 0),
    (SOURCE, "    std::memcpy(motion, clears, sizeof clears);\n", "", 0),
    # the log line of MS_SCREEN_MUD_LOG
    (SOURCE, "    std::fprintf(stderr, \"[screen-mud] steps=%u ms=%lld\\n\", steps, static_cast<long long>((now - start) / 1000));\n", "", 6),
    (SOURCE, "steps += stepped;", "steps += 1;", 6),
    (SOURCE, "kLogUs = 1000000;", "kLogUs = 500000;", 6),
    (SOURCE, "    if (!running || now < start) {", "    if (!running) {", 6),
    (SOURCE, "(now - start) / 1000));", "(now - start) / 2000));", 6),
    (SOURCE, "return mode && !std::strcmp(mode, \"1\");", "return true;", 0),
    (SOURCE, "    if ((on || logging) && console_pace::real_time(now)) {", "    if (on && console_pace::real_time(now)) {", 7),
    (SOURCE, "        if (logging) report(now, true);\n", "", 6),
    (SOURCE, "            if (logging) report(now, false);\n", "", 8),
)


def compiler():
    name = os.environ.get("MV_CLANG") or os.environ.get("CXX") or shutil.which("clang-cl" if os.name == "nt" else "c++")
    if not name:
        raise SystemExit("no C++ compiler: set MV_CLANG or CXX")
    return name, Path(name).name.lower() in {"cl", "cl.exe", "clang-cl", "clang-cl.exe"}


def build(folder, texts):
    name, windows = compiler()
    folder.mkdir()
    shutil.copyfile(FIXTURES / "ai_drive_api.h", folder / "ppu_recomp.h")
    for path, text in texts.items():
        (folder / path.name).write_text(text, encoding="utf-8", newline="\n")
    target = folder / "screen_mud.exe"
    # The fixture and the source have the same file name, so each gets its own object file.
    objects = []
    for number, file in enumerate((FIXTURES / "screen_mud.cpp", folder / SOURCE.name)):
        objects.append(str(folder / f"{number}.obj"))
        run([name, "/nologo", "/std:c++17", "/O2", "/EHsc", "/D_CRT_SECURE_NO_WARNINGS", "/c", f"/I{folder}", str(file),
             f"/Fo{objects[-1]}"] if windows else
            [name, "-std=c++17", "-O2", "-Wall", "-Wextra", "-c", f"-I{folder}", str(file), "-o", objects[-1]], folder)
    run([name, "/nologo", *objects, f"/Fe:{target}"] if windows else [name, *objects, "-o", str(target)], folder)
    return target


def run(command, folder):
    built = subprocess.run(command, cwd=folder, capture_output=True, text=True)
    if built.returncode:
        raise SystemExit(f"build failed\n{built.stdout}{built.stderr}")


def once(target, state, values):
    """One run of the fixture: it passed, its [screen-mud] lines, and its output."""
    environment = {key: text for key, text in os.environ.items() if key not in SWITCHES}
    command = [str(target), state[0], *map(str, state[3:])]
    run = subprocess.run(command, env={**environment, **values}, capture_output=True, text=True, timeout=120)
    passed = run.returncode == 0 and "screen mud: passed" in run.stdout
    return passed, [line for line in run.stderr.splitlines() if line.startswith("[screen-mud]")], run.stdout + run.stderr


def passes(target, state):
    good, lines, output = once(target, state, state[1])
    if not good or lines:  # the log switch is off: no line
        return False, output
    if len(state) == 2:
        return True, output
    good, lines, output = once(target, state, {**state[1], "MS_SCREEN_MUD_LOG": "1"})
    frames = -(-1000000 // state[3])  # the frames of one second
    output = f"{len(lines)} lines of the log, 4 are wanted\n" + "\n".join(lines) + "\n" + output
    if not good or len(lines) != 4:  # three seconds, then one second after the timer starts again
        return False, output
    for line in lines:
        found = re.fullmatch(r"\[screen-mud\] steps=(\d+) ms=(\d+)", line)
        if not found:
            return False, output
        steps, ms = int(found[1]), int(found[2])
        if state[2] == "steps" and not 28 <= steps <= 31:  # 30 steps, one more or less at the ends
            return False, output
        if state[2] == "frames" and not frames - 1 <= steps <= frames + 1:
            return False, output
        if ms != frames * state[3] // 1000:
            return False, output
    return True, output


def main():
    launcher = (ROOT / "scripts/run.py").read_text(encoding="utf-8")
    for part in ("'--screen-mud',choices=('0','1'),default='1'", "env.pop('MS_SCREEN_MUD',None)",
                 "if args.screen_mud=='0':env['MS_SCREEN_MUD']='0'",
                 "if 'MS_SCREEN_MUD' in env:record['environment']['MS_SCREEN_MUD']=env['MS_SCREEN_MUD']"):
        if launcher.count(part) != 1:
            raise SystemExit(f"scripts/run.py: {part!r} is missing")
    texts = {path: path.read_text(encoding="utf-8") for path in (SOURCE, PACE)}
    with tempfile.TemporaryDirectory(prefix="screen-mud-") as folder:
        folder = Path(folder)
        target = build(folder / "good", texts)
        for state in STATES:
            good, output = passes(target, state)
            if not good:
                raise SystemExit(f"{state}: failed\n{output}")
            print(f"{state[0]}, {state[1] or 'no switch'}: passed")
        for name in ("MS_SCREEN_MUD", "MS_SCREEN_MUD_LOG"):  # each must be 0 or 1
            for value in ("2", "on"):
                if passes(target, ("on", {name: value}))[0]:
                    raise SystemExit(f"{name}={value!r} was accepted")
        for number, (path, old, new, state) in enumerate(MUTANTS):
            if texts[path].count(old) != 1:
                raise SystemExit(f"mutant {number}: {old!r} occurs {texts[path].count(old)} times")
            target = build(folder / f"m{number}", {**texts, path: texts[path].replace(old, new)})
            if passes(target, STATES[state])[0]:
                raise SystemExit(f"mutant {number} passed: {old!r}")
        print(f"{len(MUTANTS)} mutants fail")
    return 0


if __name__ == "__main__":
    sys.exit(main())
