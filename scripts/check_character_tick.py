"""Check MS_CHARACTER_PER_TICK (candidate I of issue 333, the rider arm pulses).

1. src/motorstorm/character_tick.h with scripts/fixtures/character_tick_fixture.cpp
   and a stand-in of ppu_recomp.h. The modes are off, off with 0, on and the
   rejected values. The mutants of the header must fail a mode.
2. The text audits: the hook of the call of the game in
   src/motorstorm/pose_interpolation.cpp, the launcher lines of scripts/run.py
   and the call sites of src/motorstorm/vehicle_step_log.cpp. The mutants of
   each must fail its audit. The call site audit checks the model of the call
   sites while they are pending (the include is not in the file), and the file
   from the include on.
3. With --generated, the header compiles alone against the lifted tree.

Run: python scripts/check_character_tick.py [--generated DIR]
"""
import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
VENDOR = ROOT / "vendor/ps3recomp/include"
MODULE = ROOT / "src/motorstorm/character_tick.h"
POSE = ROOT / "src/motorstorm/pose_interpolation.cpp"
STEP = ROOT / "src/motorstorm/vehicle_step_log.cpp"
LAUNCHER = ROOT / "scripts/run.py"
FIXTURE = ROOT / "scripts/fixtures/character_tick_fixture.cpp"

VARIABLE = "MS_CHARACTER_PER_TICK"
VALUE_MESSAGE = "MS_CHARACTER_PER_TICK must be 0 or 1"
NEEDS_MESSAGE = "MS_CHARACTER_PER_TICK needs MS_FRAME_TICKS=1 and MS_PHYSICS_HZ=30"
CLOCK = {"MS_PHYSICS_HZ": "30", "MS_FRAME_TICKS": "1"}
# The value of the environment and the stdout of the fixture.
MODES = {
    "off": ({}, "mode=off\nPASS\n"),
    "off with 0": ({VARIABLE: "0"}, "mode=off\nPASS\n"),
    "on": ({VARIABLE: "1"}, "mode=on\nPASS\n"),
    "reject value 2": ({VARIABLE: "2"}, f"X message={VALUE_MESSAGE}\n"),
    "reject empty value": ({VARIABLE: ""}, f"X message={VALUE_MESSAGE}\n"),
    "reject frame ticks 0": ({VARIABLE: "1", "MS_FRAME_TICKS": "0"}, f"X message={NEEDS_MESSAGE}\n"),
    "reject physics rate 0": ({VARIABLE: "1", "MS_PHYSICS_HZ": "0"}, f"X message={NEEDS_MESSAGE}\n"),
}
# The stand-in of the generated header: the context and the guest read of the module.
HEADER = ("#pragma once\n#include <cstdint>\n"
          "struct ppu_context { std::uint64_t gpr[32]{}, lr{}; double fpr[32]{}; };\n"
          "std::uint32_t vm_read32(std::uint32_t address);\n")

# 1. The header. Each mutant replaces `count` copies of a text.
MODULE_MUTANTS = [
    ("switch on without a value",
     [('const bool on = mode && std::strcmp(mode, "0") != 0;',
       'const bool on = !mode || std::strcmp(mode, "0") != 0;', 1)]),
    ("value 2 accepted",
     [('if (mode && std::strcmp(mode, "0") && std::strcmp(mode, "1"))', "if (false)", 1)]),
    ("switch without the clock",
     [("if (on && !physics_clock::wholeTickFrames())", "if (false)", 1)]),
    ("tick before the first capture", [("    if (!s.captured) return;\n", "", 1)]),
    ("tick keeps the frame time", [("    context->fpr[1] = seconds;\n", "", 1)]),
    ("tick keeps the stack of the call", [("    context->gpr[1] = r1;\n", "    (void)r1;\n", 1)]),
    ("tick keeps r2 of the call", [("    context->gpr[2] = r2;\n", "    (void)r2;\n", 1)]),
    ("tick keeps r3 of the call", [("    context->gpr[3] = r3;\n", "    (void)r3;\n", 1)]),
    ("tick keeps lr of the call", [("    context->lr = lr;\n", "    (void)lr;\n", 1)]),
    ("tick keeps f1 of the call", [("    context->fpr[1] = f1;\n", "    (void)f1;\n", 1)]),
    ("tick runs twice", [("    s.body(context);\n", "    s.body(context);\n    s.body(context);\n", 1)]),
    ("tick counts a tick without a call",
     [("        ++s.stale;\n", "        ++s.stale;\n        ++s.updates;\n", 1)]),
    ("tick calls with a zero dt", [("if (!(seconds > 0.0f))", "if (false)", 1)]),
    ("tick keeps a stale capture",
     [("if (vm_read32(vm_read32(s.toc + system_cell)) != s.self)", "if (false)", 1)]),
    ("natural call captures no body", [("    s.body = body;\n", "    (void)body;\n", 1)]),
    ("capture keeps the old character system",
     [("    s.self = static_cast<std::uint32_t>(context->gpr[3]);\n", "", 1)]),
    ("natural call skipped without a tick", [("    if (!s.updates) {\n", "    if (false) {\n", 1)]),
    ("viewer call skipped",
     [("if (static_cast<std::uint32_t>(context->lr) != race_site) return false;",
       "if (false) return false;", 1)]),
    ("entry keeps the count of the frame before",
     [("    s.updates = 0;\n    ++s.frames;\n", "    ++s.frames;\n", 1)]),
    ("line prints ticks as calls",
     [("{s.frames, s.ticks, s.calls, s.skipped, s.natural, s.stale, s.zero}",
       "{s.frames, s.ticks, s.ticks, s.skipped, s.natural, s.stale, s.zero}", 1)]),
    ("off line per call",
     [('        if (s.announced) return;\n        std::fprintf(stderr, "[chartick] mode=off\\n");',
       '        std::fprintf(stderr, "[chartick] mode=off\\n");', 1)]),
]

# 2. The hook of the call of the game.
HOOK_INCLUDE = '#include "character_tick.h"\n'
HOOK_SKIP = "    if (character_tick::skip(ctx, game_original_pose_character_update)) return;\n"
HOOK = ("// CharacterSystem::Update 0x005BB7A4.\n"
        "void motorstorm_pose_character_update(ppu_context* ctx) {\n"
        "    // MS_CHARACTER_PER_TICK=1: the tick loop of the frame ran the character update.\n"
        + HOOK_SKIP +
        "    const bool track = tracking();\n"
        "    if (track) character_started.fetch_add(1, std::memory_order_relaxed);\n")
HOOK_MUTANTS = [
    ("hook without the skip", [(HOOK_SKIP, "", 1)]),
    ("hook skips after the window",
     [(HOOK_SKIP + "    const bool track = tracking();\n", "    const bool track = tracking();\n", 1),
      ("    run_window(ctx, character_bit, false, game_original_pose_character_update);\n",
       "    run_window(ctx, character_bit, false, game_original_pose_character_update);\n" + HOOK_SKIP, 1)]),
    ("hook skips with another body",
     [(HOOK_SKIP, HOOK_SKIP.replace("character_update", "camera_update"), 1)]),
    ("hook without the include", [(HOOK_INCLUDE, "", 1)]),
]

# The launcher.
FLAG = "    ap.add_argument('--character-per-tick',"
NEEDS = ("    if args.character_per_tick != '0' and (args.physics_hz != '30' or args.frame_ticks != '1'):\n"
         "        raise SystemExit('Character update per tick requires --physics-hz 30 with --frame-ticks 1; "
         "no process launched')\n")
CONFLICT = ("    if args.character_per_tick != '0' and (args.arm_ragdoll_dt_tick != '0' or args.arm_ragdoll_dt_plan != '0'\n"
            "                                           or args.arm_ragdoll_tick_drive != '0'):\n"
            "        raise SystemExit('Character update per tick does not run together with --arm-ragdoll-dt-tick 1, "
            "--arm-ragdoll-dt-plan 1 or --arm-ragdoll-tick-drive 1; no process launched')\n")
ENV = "    env['MS_CHARACTER_PER_TICK']=args.character_per_tick\n"
RECORD = "    record['environment']['MS_CHARACTER_PER_TICK'] = env['MS_CHARACTER_PER_TICK']\n"
LAUNCHER_MUTANTS = [
    ("launcher switch on by default",
     [(FLAG + "choices=('0','1'),default='0',", FLAG + "choices=('0','1'),default='1',", 1)]),
    ("launcher without the clock guard", [(NEEDS, "", 1)]),
    ("launcher without the conflict guard", [(CONFLICT, "", 1)]),
    ("launcher without the environment line", [(ENV, "", 1)]),
    ("launcher sets another switch",
     [(ENV, "    env['MS_CHARACTER_PER_TICK']=args.arm_ragdoll_dt_tick\n", 1)]),
    ("launcher without the record line", [(RECORD, "", 1)]),
]


def audit_launcher(text):
    """The launcher holds the option, its two guards, the environment line and the record."""
    for name, wanted in (("option", FLAG), ("clock guard", NEEDS), ("conflict guard", CONFLICT),
                         ("environment line", ENV), ("record line", RECORD)):
        assert text.count(wanted) == 1, f"launcher: {name} is not there once"
    help_line = [line for line in text.splitlines(True) if line.startswith(FLAG)]
    assert "choices=('0','1'),default='0'," in help_line[0], "launcher: the option takes 0 or 1 and is off"
    assert VARIABLE in help_line[0] or "[chartick]" in help_line[0], "launcher: the help names the line"


def audit_hook(text):
    """The call of the game skips first, with the lifted body of CharacterSystem::Update."""
    assert text.count(HOOK_INCLUDE) == 1, "pose_interpolation.cpp: no include of character_tick.h"
    assert text.count(HOOK) == 1, "pose_interpolation.cpp: the hook of CharacterSystem::Update changed"


# The call sites of vehicle_step_log.cpp.
STEP_INCLUDE = '#include "character_tick.h"\n'
STEP_ENTRY = "    character_tick::frame();\n"
STEP_TICK = "        character_tick::tick(context, seconds);\n"
INCLUDE_ANCHOR = '#include "physics_clock.h"\n'
ENTRY_ANCHOR = "    if (physics_clock::enabled())\n        advanceWorld(context, trace);\n"
TICK_ANCHOR = "        game_original_havok_update(context, seconds);\n"


def with_call_sites(text):
    """The text of vehicle_step_log.cpp with the lines of the patch."""
    assert text.count(INCLUDE_ANCHOR) == 1, "vehicle_step_log.cpp: the include anchor moved"
    text = text.replace(INCLUDE_ANCHOR, INCLUDE_ANCHOR + STEP_INCLUDE)
    assert text.count(ENTRY_ANCHOR) == 1, "vehicle_step_log.cpp: the entry anchor moved"
    text = text.replace(ENTRY_ANCHOR, STEP_ENTRY + ENTRY_ANCHOR)
    assert text.count(TICK_ANCHOR) == 2, "vehicle_step_log.cpp: the two tick anchors moved"
    return text.replace(TICK_ANCHOR, TICK_ANCHOR + STEP_TICK)


def audit_call_sites(text):
    """The include, the entry and the two tick loops of vehicle_step_log.cpp.
    `pending` while the patch is not applied: then no line of it is in the file."""
    if STEP_INCLUDE not in text:
        assert STEP_ENTRY not in text and STEP_TICK not in text, \
            "vehicle_step_log.cpp: a call site without the include"
        return "pending"
    assert text.count(STEP_INCLUDE) == 1, "vehicle_step_log.cpp: the include is not there once"
    assert text.count(STEP_ENTRY + ENTRY_ANCHOR) == 1, \
        "vehicle_step_log.cpp: the entry line is not before the tick loops"
    assert text.count(TICK_ANCHOR + STEP_TICK) == 2, \
        "vehicle_step_log.cpp: the tick line is not after each Havok step"
    assert text.count(STEP_TICK) == 2 and text.count(STEP_ENTRY) == 1, \
        "vehicle_step_log.cpp: a call site line is there more than once"
    return "applied"


CALL_SITE_MUTANTS = [
    ("call site without the per-tick call", [(TICK_ANCHOR + STEP_TICK, TICK_ANCHOR, 2)]),
    ("call site in one loop", [(TICK_ANCHOR + STEP_TICK, TICK_ANCHOR, 1)]),
    ("call site without the entry", [(STEP_ENTRY, "", 1)]),
    ("call site after the tick readers",
     [(TICK_ANCHOR + STEP_TICK + "        ++trajectoryTick;\n",
       TICK_ANCHOR + "        ++trajectoryTick;\n" + STEP_TICK, 2)]),
    ("call site after the tick loops", [(STEP_ENTRY + ENTRY_ANCHOR, ENTRY_ANCHOR + STEP_ENTRY, 1)]),
]


def audit_pose_header(text):
    """The stand-in of the pose check has fpr: the module of the character tick reads and writes f1."""
    assert "double fpr[32]{}; };" in text, "check_pose_interpolation.py: the stand-in context has no fpr"


def changed(text, replacements):
    """The text with each (old, new, count) replacement."""
    for old, new, count in replacements:
        assert text.count(old) == count, f"mutant text is not there {count} times: {old[:60]!r}"
        text = text.replace(old, new)
    return text


def rejected(action):
    """None when the action passes, else why it failed."""
    try:
        action()
    except AssertionError as error:
        return str(error) or "assertion"
    except subprocess.TimeoutExpired:
        return "the fixture did not return"
    return None


def rejects(text, audit, mutants):
    """The names of the mutants that fail the audit. A surviving mutant stops the check."""
    names = []
    for name, replacements in mutants:
        why = rejected(lambda: audit(changed(text, replacements)))
        assert why, f"mutant accepted: {name}"
        names.append(name)
    return names


def toolchain():
    """The build environment, the C++ compiler, and whether it is clang-cl."""
    environment = dict(os.environ)
    msvc = os.name == "nt"
    if msvc:
        import project
        environment.update(project.build_environment())
        compiler = environment.get("MV_CLANG") or environment.get("CXX") or "clang-cl"
        return environment, compiler, True
    return environment, environment.get("CXX", "c++"), False


def compile_command(compiler, msvc, work, exe, include, sources, syntax_only):
    """The compile line of the fixture, or the syntax check of the sources."""
    if msvc:
        command = [compiler, "/nologo", "/std:c++17", "/EHsc", "/W4", "/WX", "/D_CRT_SECURE_NO_WARNINGS"]
        command += [f"/I{path}" for path in include]
        command += ["/Zs"] if syntax_only else [f"/Fo{work}{os.sep}", f"/Fe:{exe}"]
    else:
        command = [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror"]
        command += [f"-I{path}" for path in include]
        command += ["-fsyntax-only"] if syntax_only else ["-o", str(exe)]
    return command + [str(source) for source in sources]


def run_mode(exe, environment, mode):
    """The problem of one mode, or None."""
    values, expected = MODES[mode]
    child = {key: value for key, value in environment.items()
             if key not in (VARIABLE, "MS_FRAME_TICKS", "MS_PHYSICS_HZ")}
    child.update(CLOCK)
    child.update(values)
    try:
        run = subprocess.run([str(exe), str(exe.with_suffix(".stderr"))], env=child, capture_output=True,
                             text=True, timeout=60)
    except subprocess.TimeoutExpired:
        return "the fixture did not return"
    if run.returncode != 0:
        return f"exit {run.returncode}: {(run.stdout + run.stderr)[-300:]}"
    if run.stdout != expected:
        return f"stdout {run.stdout[-400:]!r} stderr {run.stderr[-200:]!r}"
    return None


def failing_modes(exe, environment):
    """The names of the modes that fail."""
    return {mode: problem for mode in MODES if (problem := run_mode(exe, environment, mode))}


def lifted_trees(argument):
    if argument:
        return [argument.resolve()]
    return sorted(path.parent.resolve() for path in (ROOT / "build/generated").glob("*/ppu/ppu_recomp.h"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--generated", type=Path, help="lifted tree, the directory that holds ppu_recomp.h")
    argument = parser.parse_args().generated
    out = ROOT / "build/self-tests/character-tick"
    out.mkdir(parents=True, exist_ok=True)

    environment, compiler, msvc = toolchain()
    (out / "ppu_recomp.h").write_text(HEADER, encoding="utf-8")
    exe = out / ("fixture.exe" if os.name == "nt" else "fixture")
    include = [out, ROOT / "src/motorstorm"]

    def build(sources, log, paths, syntax_only=False):
        command = compile_command(compiler, msvc, out, exe, paths, sources, syntax_only)
        built = subprocess.run(command, env=environment, capture_output=True, text=True, timeout=300)
        (out / log).write_text(command[0] + "\n" + built.stdout + built.stderr, encoding="utf-8")
        assert built.returncode == 0, f"{log}: exit {built.returncode}: {built.stdout + built.stderr}"

    module = MODULE.read_text(encoding="utf-8")
    build([FIXTURE], "build.log", include)
    problems = failing_modes(exe, environment)
    assert not problems, problems
    scenarios = len(re.findall(r'\brun\("', FIXTURE.read_text(encoding="utf-8")))

    module_mutants = []
    for name, replacements in MODULE_MUTANTS:
        mutant = out / "mutant"
        mutant.mkdir(exist_ok=True)
        (mutant / MODULE.name).write_text(changed(module, replacements), encoding="utf-8")
        build([FIXTURE], "mutant.log", [mutant, *include])
        failed = failing_modes(exe, environment)
        assert failed, f"mutant accepted: {name}"
        module_mutants.append(name)

    hook_mutants = rejects(POSE.read_text(encoding="utf-8"), audit_hook, HOOK_MUTANTS)
    launcher_mutants = rejects(LAUNCHER.read_text(encoding="utf-8"), audit_launcher, LAUNCHER_MUTANTS)
    step_text = STEP.read_text(encoding="utf-8")
    call_sites = audit_call_sites(step_text)
    model = step_text if call_sites == "applied" else with_call_sites(step_text)
    assert audit_call_sites(model) == "applied"
    site_mutants = rejects(model, audit_call_sites, CALL_SITE_MUTANTS)
    audit_pose_header((ROOT / "scripts/check_pose_interpolation.py").read_text(encoding="utf-8"))

    trees = lifted_trees(argument)
    # Its own directory: the quoted include of ppu_recomp.h must not find the stand-in of `out`.
    alone = out / "alone" / "alone.cpp"
    alone.parent.mkdir(exist_ok=True)
    alone.write_text('#include "character_tick.h"\n', encoding="utf-8")
    for tree in trees:
        build([alone], "syntax.log", [tree, VENDOR, ROOT / "src/motorstorm"], True)
    result = {"modes": list(MODES), "scenarios": scenarios, "module mutants": module_mutants,
              "hook mutants": hook_mutants, "launcher mutants": launcher_mutants,
              "call site mutants": site_mutants, "call sites": call_sites,
              "lifted trees": [str(tree) for tree in trees]}
    (out / "result.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    print(f"PASS character tick: {len(MODES)} modes, {scenarios} scenarios, {len(module_mutants)} module mutants, "
          f"{len(hook_mutants)} hook mutants, {len(launcher_mutants)} launcher mutants, "
          f"{len(site_mutants)} call site mutants, call sites {call_sites}, {len(trees)} lifted trees")


if __name__ == "__main__":
    main()
