"""Check the numbers that the game uses once per frame (MS_CONSOLE_FRAMES, src/motorstorm/console_rates.cpp)

Authored functions use each number once per call, with frames of many lengths, with the switch on
and off: after a second each value must be where it is at 30 frames per second, and the numbers of
the game must be back after each call. Each mutant changes one line, and the check must fail with
it. The connecting lines are read from the binding script. No game runs and no game file is read.

Run: python scripts/check_console_rates.py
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

SOURCE = ROOT / "src/motorstorm/console_rates.cpp"
PACE = ROOT / "src/motorstorm/console_pace.h"
FIXTURE = ROOT / "scripts/fixtures/console_rates.cpp"
HEADER = """// Stand-in for the generated ppu_recomp.h.
#pragma once
#include <cstdint>
struct ppu_context { std::uint64_t gpr[32]; double fpr[32]; std::uint64_t lr; };
"""
SWITCHES = ("MS_CONSOLE_FRAMES", "MS_FRAME_TIME")
STATES = (("on", {}), ("on", {"MS_CONSOLE_FRAMES": "1", "MS_FRAME_TIME": "1"}),
          ("off", {"MS_CONSOLE_FRAMES": "0"}), ("off", {"MS_FRAME_TIME": "0"}))
MUTANTS = (  # file, original, replacement, state that must fail
    (PACE, "us >= kTick - kSlack ? 1.0", "us >= kTick + 9000 ? 1.0", 0),
    (PACE, "us >= kTick - kSlack ? 1.0", "us >= 32500 ? 1.0", 0),
    (PACE, "us > 0 ? us / kTick : 0.0", "us > 0 ? us / 16667 : 0.0", 0),
    (PACE, "kRealStep = 0xA0;", "kRealStep = 0x60;", 0),
    (SOURCE, "rate > 0.01 && rate < 1.0 ? step / rate : step", "rate > 9 ? step / rate : step", 0),
    (SOURCE, "1e6 * console_pace::load_float(effects + 0xC4)", "static_cast<double>(console_pace::load64(globals + 0x60))", 0),
    (SOURCE, "1e6 * console_pace::load_float(effects + 0xC4)", "static_cast<double>(console_pace::load64(globals + 0xA0))", 0),
    (SOURCE, "console_pace::enabled() ? load(console_pace::kGlobalVars) : 0, effects", "load(console_pace::kGlobalVars), effects", 2),
    (PACE, "return globals ? frames_of", "return true ? frames_of", 0),
    (PACE, "const std::uint32_t globals = enabled() ? load(kGlobalVars) : 0;", "const std::uint32_t globals = load(kGlobalVars);", 2),
    (SOURCE, "number.kind == amount ? value * frames : 1.0 - std::pow(1.0 - value, frames)", "value * frames", 0),
    (SOURCE, "number.kind == amount ? value * frames : 1.0 - std::pow(1.0 - value, frames)", "1.0 - std::pow(1.0 - value, frames)", 0),
    (SOURCE, "store(kept[count].at, kept[count].bits);", "", 0),
    (SOURCE, "        if (race == globals) step *= frames;\n        else if", "        if", 0),
    (SOURCE, " && load(mode + kStepMode) == 1", "", 0),
    (SOURCE, "std::fmin(step, frames * console_pace::kTick)", "step", 0),
    (SOURCE, "std::fmin(step, frames * console_pace::kTick)", "frames * console_pace::kTick", 0),
    (SOURCE, "frames == 1.0 || !config) return;", "frames == 1.0) return;", 0),
    (SOURCE, "    ~HudStep() { if (at) console_pace::store64(at, kept); }", "    ~HudStep() {}", 0),
    (SOURCE, "    const HudStep step(frames);\n", "", 0),
    (SOURCE, "    const HudStep step(console_pace::frames());\n", "", 0),
    (SOURCE, "{0xE8BAD4, amount}, ", "", 0),
    (SOURCE, ", {0xE8BAD8, amount}", "", 0),
    (SOURCE, "{{object(context) + 0x6C8, part}}", "{}", 0),
    (SOURCE, "{0xE8614C, part}, ", "", 0),
    (SOURCE, "{0xE85EB0, part}, ", "", 0),
    (SOURCE, ", {0xE86154, part}", "", 0),
    (SOURCE, "{{load(object(context) + 8) + 0x190, part}}", "{}", 0),
    (SOURCE, "{object(context) + 0x490, amount}, ", "", 0),
    (SOURCE, ", {object(context) + 0x494, amount}", "", 0),
    (SOURCE, "{{0x10063CA8, amount}}", "{}", 0),
    (SOURCE, "console_pace::enabled() && console_pace::paused() ? 0.0 : ", "", 0),
    (SOURCE, "console_pace::enabled() && console_pace::paused() ? 0.0 : ", "console_pace::paused() ? 0.0 : ", 2),
    (SOURCE, "{0xE8762C, amount}, ", "", 0),
    (SOURCE, "{0xE91278, amount}, ", "", 0),
    (SOURCE, ", {0xE9127C, amount}", "", 0),
    (SOURCE, "{{0xE918A0, amount}}", "{}", 0),
    (SOURCE, "effect == 11 || ", "", 0),
    (SOURCE, "effect == 13 || ", "", 0),
    (SOURCE, "effect == 18 || ", "", 0),
    (SOURCE, " || effect == 20", "", 0),
    (SOURCE, "if (effect == 11", "if (effect == 7 || effect == 11", 0),
    (SOURCE, "    burst = 1.0;\n", "", 0),
    (SOURCE, "frames > 0 ? 1.0 / frames : 1.0", "frames > 0 ? frames : 1.0", 0),
    (SOURCE, "context->fpr[1] *= burst;", "context->fpr[2] *= burst;", 0),
)


def compiler():
    name = os.environ.get("MV_CLANG") or os.environ.get("CXX") or shutil.which("clang-cl" if os.name == "nt" else "c++")
    if not name:
        raise SystemExit("no C++ compiler: set MV_CLANG or CXX")
    return name, Path(name).name.lower() in {"cl", "cl.exe", "clang-cl", "clang-cl.exe"}


def build(folder, texts):
    name, windows = compiler()
    folder.mkdir()
    (folder / "ppu_recomp.h").write_text(HEADER, encoding="utf-8", newline="\n")
    for path, text in texts.items():
        (folder / path.name).write_text(text, encoding="utf-8", newline="\n")
    target = folder / "rates.exe"
    files = [str(FIXTURE), str(folder / SOURCE.name)]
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
    return done.returncode == 0 and "console rates: passed" in done.stdout, done.stdout + done.stderr


def check_lines():
    text = SOURCE.read_text(encoding="utf-8")
    for contract in binding.CONSOLE_RATES:
        address = f"0x{int(contract.symbol[5:], 16):X}"
        if text.count(address + ")") != 1 or f"void {contract.native}(ppu_context* context)" not in text \
                or f"void {contract.original}(ppu_context*);" not in text:
            raise SystemExit(f"{SOURCE.name}: {contract.symbol} is not connected")
    if len(re.findall(r"^void motorstorm_\w+\(", text, re.M)) != len(binding.CONSOLE_RATES):
        raise SystemExit("a function of the module has no binding")
    if (ROOT / "src/motorstorm/native_world.cmake").read_text(encoding="utf-8").count("/console_rates.cpp") != 1:
        raise SystemExit("the module is not in the build")
    print(f"{len(binding.CONSOLE_RATES)} functions connected")


def main():
    check_lines()
    texts = {path: path.read_text(encoding="utf-8") for path in (SOURCE, PACE)}
    with tempfile.TemporaryDirectory(prefix="console-rates-") as folder:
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
            if texts[path].count(old) < 1 or (path == SOURCE and texts[path].count(old) != 1):
                raise SystemExit(f"mutant {number}: {old!r} occurs {texts[path].count(old)} times")
            target = build(folder / f"m{number}", {**texts, path: texts[path].replace(old, new, 1)})
            if passes(target, STATES[state])[0]:
                raise SystemExit(f"mutant {number} passed: {old!r}")
        print(f"{len(MUTANTS)} mutants fail")
    return 0


if __name__ == "__main__":
    sys.exit(main())
