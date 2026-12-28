"""Check that the parts of the game that count their calls keep the pace of the console (MS_CONSOLE_FRAMES)

Authored objects go through src/motorstorm/console_frames.cpp with frames of many lengths, with the
switch on and off: each part must last as long as at 30 frames per second. Each mutant changes one
line, and the check must fail with it. The connecting lines are read from the binding script and
scripts/run.py. No game runs and no game file is read.

Run: python scripts/check_console_frames.py
"""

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

SOURCE = ROOT / "src/motorstorm/console_frames.cpp"
PACE = ROOT / "src/motorstorm/console_pace.h"
FIXTURES = ROOT / "scripts/fixtures"
SWITCHES = ("MS_CONSOLE_FRAMES", "MS_CONSOLE_FRAMES_LOG", "MS_FRAME_TIME")
STATES = (("on", {}), ("on", {"MS_CONSOLE_FRAMES": "1", "MS_FRAME_TIME": "1"}),
          ("off", {"MS_CONSOLE_FRAMES": "0"}), ("off", {"MS_FRAME_TIME": "0"}))
MUTANTS = (  # file, original, replacement, state that must fail
    (PACE, "kTick = 33333;", "kTick = 20000;", 0),
    (PACE, "kSlack = 2000;", "kSlack = -2000;", 0),
    (PACE, " || passed < 0", "", 0),
    (PACE, "owed -= kTick;", "owed = 0;", 0),
    (PACE, "        owed %= kTick;", "        if (owed > kTick) owed = 0;", 0),
    (PACE, "        time = now;\n", "", 0),
    (PACE, "    if (!globals) return false;\n", "", 0),
    (SOURCE, "    if (counted(splat, context)) game", "    counted(splat, context); game", 0),
    (SOURCE, "    if (!counted(mud, context, &calls)) return;", "    counted(mud, context, &calls);", 0),
    (SOURCE, "    if (calls) store(object + kMudNumber,", "    if (0) store(object + kMudNumber,", 0),
    (SOURCE, "    if (calls) store(object + kMudNumber,", "    store(object + kMudNumber,", 2),
    (SOURCE, "    store(object + kMudNumber, number);\n", "", 0),
    (SOURCE, "entry->calls += result;", "entry->calls++;", 0),
    (SOURCE, "    if (counted(vehicle, context)) return game", "    if (counted(vehicle, context) || 1) return game", 0),
    (SOURCE, "static_cast<std::int32_t>(left) > 0;", "static_cast<std::int32_t>(left) >= 0;", 0),
    (SOURCE, "    if (strong) store(at, left + 1);\n", "", 0),
    (SOURCE, "    if (strong && load(at) == left + 1) store(at, left);\n", "", 0),
    (SOURCE, "strong && load(at) == left + 1", "strong", 0),
    (SOURCE, "        store(settings + kBlurRise, 0);\n", "", 0),
    (SOURCE, "        store(settings + kBlurFall, 0);\n", "", 0),
    (SOURCE, "        store(settings + kBlurRise, rise);\n", "", 0),
    (SOURCE, "        store(settings + kBlurFall, fall);\n", "", 0),
    (SOURCE, "i < 32 && !known", "i < 1 && !known", 0),
    (SOURCE, "    if (counted(damage, context)) game", "    counted(damage, context); if (1) game", 0),
    (SOURCE, "    else context->gpr[3] = 0; // it goes on\n", "    else context->gpr[3] = 1;\n", 0),
    (SOURCE, "    if (counted(constraints, context)) game", "    counted(constraints, context); game", 0),
    (SOURCE, "game_original_ghosted_flash, 0x110, 1)", "game_original_ghosted_flash, 0x114, 1)", 0),
    (SOURCE, "    store(kGaugeOffset, x);\n", "", 0),
    (SOURCE, "    store(kGaugeOffset + 4, y);\n", "", 0),
    (SOURCE, "    store(kGaugeAlpha, alpha);\n", "", 0),
    (SOURCE, "game_original_temperature_gauge, 0x704, 1)) return;", "game_original_temperature_gauge, 0x704, 1)) {}", 0),
    (SOURCE, "game_original_bloom_flash, 0x698, 1)", "game_original_bloom_flash, 0x694, 1)", 0),
    (SOURCE, "game_original_gag_rev_engine, 0x88, 1)", "game_original_gag_rev_engine, 0x84, 1)", 0),
    (SOURCE, "game_original_gag_stay_inverted_update, 0x7C, 1)", "game_original_gag_stay_inverted_update, 0x7C, -1)", 0),
    (SOURCE, "game_original_gag_start_line_update, 0x74, -1)) context->gpr[3] = 0;", "game_original_gag_start_line_update, 0x74, -1)) context->gpr[3] = 1;", 0),
    (SOURCE, "game_original_gag_lock_wheels_update, 0x74, -1)) context->gpr[3] = 0;", "game_original_gag_lock_wheels_update, 0x74, -1)) {}", 0),
    (SOURCE, "game_original_gag_indecision_time, 0x6C, -1)) context->gpr[3] = 1;", "game_original_gag_indecision_time, 0x6C, -1)) {}", 0),
    (SOURCE, "    if (frame || load(at)", "    if (load(at)", 0),
    (SOURCE, " || load(at) != before + static_cast<std::uint32_t>(step)) return false;", ") return false;", 0),
    (SOURCE, "known = e.object == object && e.part == part;", "known = e.part == part;", 0),
    (SOURCE, "        if (part == mud) entry->pace.owed", "        if (part == part_count) entry->pace.owed", 0),
    (PACE, 'setting("MS_CONSOLE_FRAMES", true) && ', "", 2),
    (PACE, ' && setting("MS_FRAME_TIME", true)', "", 3),
    (SOURCE, "game_original_race_position, 0x79C, 1)", "game_original_race_position, 0x798, 1)", 0),
    (SOURCE, "game_original_race_position_of, 0x79C, 1)", "game_original_race_position_of, 0x798, 1)", 0),
    (SOURCE, "kIdleCalls[] = {0x794, 0x798}", "kIdleCalls[] = {0x794, 0x7A0}", 0),
    (SOURCE, "kIdleCalls[] = {0x794, 0x798}", "kIdleCalls[] = {0x790, 0x798}", 0),
    (SOURCE, "load(object + kIdleCalls[i]) == before[i] + 1", "load(object + kIdleCalls[i]) != before[i]", 0),
    (SOURCE, "brakes ? calls - 1 : calls + 1", "brakes ? calls : calls + 1", 0),
    (SOURCE, "brakes ? calls - 1 : calls + 1", "brakes ? calls - 1 : calls", 0),
    (SOURCE, "brakes ? calls < 10 : calls > 0", "brakes ? calls < 10 : calls >= 0 && calls < 4", 0),
    (SOURCE, "!vm_base[object + kPlayer] && ", "", 0),
    (SOURCE, "    if (counted(roar, context)) game", "    counted(roar, context); game", 0),
    (SOURCE, "    console_pace::store_float(kFlameMin, length);\n", "", 0),
    (SOURCE, "    console_pace::store_float(kFlameMax, length);\n", "", 0),
    (SOURCE, "    store(kFlameMin, least);\n", "", 0),
    (SOURCE, "    store(kFlameMax, most);\n", "", 0),
    (SOURCE, "(object >> 4) * 0x9E3779B1u ^ calls", "calls", 0),
    (SOURCE, " && !console_pace::paused()", "", 0),
    (SOURCE, "    mixed = (mixed ^ mixed >> 15) * 0x2C1B3C6Du;\n    mixed = (mixed ^ mixed >> 12) * 0x297A2D39u;\n    mixed ^= mixed >> 15;\n", "", 0),
    (SOURCE, "((mixed >> 22) + i) & 1023u", "((mixed >> 22) + i) & 127u", 0),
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
    target = folder / "console_frames.exe"
    files = [str(FIXTURES / "console_frames.cpp"), str(folder / SOURCE.name)]
    objects = folder / "o"
    objects.mkdir()
    if windows:
        command = [name, "/nologo", "/std:c++17", "/O2", "/EHsc", "/D_CRT_SECURE_NO_WARNINGS", f"/I{folder}"]
        for number, file in enumerate(files):
            files[number] = str(objects / f"{number}.obj")
            run([*command, "/c", file, f"/Fo{files[number]}"], folder)
        run([name, "/nologo", *files, f"/Fe:{target}"], folder)
    else:
        command = [name, "-std=c++17", "-O2", "-Wall", "-Wextra", f"-I{folder}"]
        for number, file in enumerate(files):
            files[number] = str(objects / f"{number}.o")
            run([*command, "-c", file, "-o", files[number]], folder)
        run([name, *files, "-o", str(target)], folder)
    return target


def run(command, folder):
    done = subprocess.run(command, cwd=folder, capture_output=True, text=True)
    if done.returncode:
        raise SystemExit(f"build failed\n{done.stdout}{done.stderr}")


def passes(target, state):
    mode, values = state
    environment = {key: text for key, text in os.environ.items() if key not in SWITCHES}
    done = subprocess.run([str(target), mode], env={**environment, **values}, capture_output=True, text=True, timeout=120)
    return done.returncode == 0 and "console frames: passed" in done.stdout, done.stdout + done.stderr


def check_lines():
    text = SOURCE.read_text(encoding="utf-8")
    for contract in binding.CONSOLE_FRAMES:
        address = f"0x{int(contract.symbol[5:], 16):X}"
        if text.count(address + ")") != 1 or f"void {contract.native}(ppu_context* context)" not in text \
                or f"void {contract.original}(ppu_context*);" not in text:
            raise SystemExit(f"{SOURCE.name}: {contract.symbol} is not connected")
    if len(re.findall(r"^void motorstorm_\w+\(", text, re.M)) != len(binding.CONSOLE_FRAMES):
        raise SystemExit("a function of the module has no binding")
    launcher = (ROOT / "scripts/run.py").read_text(encoding="utf-8")
    for part in ("'--console-frames',choices=('0','1'),default='1'", "env.pop('MS_CONSOLE_FRAMES',None)",
                 "if args.console_frames=='0':env['MS_CONSOLE_FRAMES']='0'",
                 "if 'MS_CONSOLE_FRAMES' in env:record['environment']['MS_CONSOLE_FRAMES']=env['MS_CONSOLE_FRAMES']"):
        if launcher.count(part) != 1:
            raise SystemExit(f"scripts/run.py: {part!r} is missing")
    print(f"{len(binding.CONSOLE_FRAMES)} functions connected")


def main():
    check_lines()
    texts = {path: path.read_text(encoding="utf-8") for path in (SOURCE, PACE)}
    with tempfile.TemporaryDirectory(prefix="console-frames-") as folder:
        folder = Path(folder)
        target = build(folder / "good", texts)
        for state in STATES:
            good, output = passes(target, state)
            if not good:
                raise SystemExit(f"{state}: failed\n{output}")
            print(f"{state[0]}, {state[1] or 'no switch'}: passed")
        if passes(target, ("on", {"MS_CONSOLE_FRAMES": "2"}))[0]:
            raise SystemExit("MS_CONSOLE_FRAMES=2 was accepted")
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
