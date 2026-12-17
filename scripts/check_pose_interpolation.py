"""Check the opt-in render pose interpolation (--pose-interp).

Parts:
1. Launcher lines. Each line must occur once and in order. Mutants change one line.
2. Registration lines of the binding script, the CMake module, the build
   wrapper, the clock header and the module. Mutants change one line.
3. The module with its fixture, scripts/fixtures/pose_interpolation_fixture.cpp.
   The fixture models the guest memory with one vehicle and one rider, the
   nine lifted guests and the evaluate job. A Python model of the plan rule,
   of the pair capture and of the weight computes the pose of each frame.
   Mutants change the module source.
   Mode 1 cases run the plan of a frame inside that frame. The "late-"
   scenarios of mode 2 run in the order of the game: the Havok entry of a
   frame runs the plan of the frame before (physics_clock::takePrevious). So
   the pose at a present is one plan behind the phase of the current plan,
   and mode 2 blends with the phase of the plan whose ticks ran. The model
   gives the pose of mode 2 as the clock of that plan less one tick, held
   between the two tick poses.
4. The identity of the nine hooked lifted bodies and of their companions, and
   a syntax-only pass of the module with the real generated header. Both need
   a lifted tree.
No game runs.

Run: python scripts/check_pose_interpolation.py [--generated <lifted tree>/ppu]
                                                [--out DIR] [--module FILE]
Without --generated, the script uses each lifted tree below build/generated.
--out is the directory of the fixture build. The default is
build/self-tests/pose-interpolation. --module checks another text of the
module, for example the text of a commit before the mode: its cases must
fail.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import native_game_binding as binding  # noqa: E402

LAUNCHER = ROOT / "scripts/run.py"
MODULE = ROOT / "src/motorstorm/pose_interpolation.cpp"
FIXTURE = ROOT / "scripts/fixtures/pose_interpolation_fixture.cpp"
CLOCK = ROOT / "src/motorstorm/physics_clock.h"
CMAKE = ROOT / "src/motorstorm/native_world.cmake"
BUILD = ROOT / "scripts/project.py"
SCRIPT = ROOT / "scripts/native_game_binding.py"
VENDOR = ROOT / "vendor/ps3recomp/include"

VARIABLE = "MS_POSE_INTERPOLATION"
LOG_VARIABLE = "MS_POSE_INTERPOLATION_LOG"
MESSAGE = "MS_POSE_INTERPOLATION must be 0, 1 or 2"
LOG_MESSAGE = "MS_POSE_INTERPOLATION_LOG must be 0 or 1"
NEEDS_MESSAGE = "MS_POSE_INTERPOLATION requires MS_FRAME_TICKS=1 with MS_PHYSICS_HZ=30"

# The nine lifted guests: the attribute of the binding script, the lifted
# symbol, the name of the renamed definition, the native entry, the identity
# of the lifted body.
GUESTS = (
    ("POSE_SYNC", "func_0026C4F8", "game_original_pose_sync", "motorstorm_pose_sync",
     "620fa857448e397697e74e272ebfcf5b0377986403a0833c5daa49ffbeb5f6a5"),
    ("POSE_VEHICLE_SYNC", "func_003304E8", "game_original_pose_vehicle_sync",
     "motorstorm_pose_vehicle_sync",
     "c71c77e509bd4acf646395301be0c9d08a1c9b0ec359db7eba5389d97cc72abd"),
    ("POSE_RIDER_SYNC", "func_002340CC", "game_original_pose_rider_sync",
     "motorstorm_pose_rider_sync",
     "2fb6648f9c70fa7bb092123f1181822a98cc96105a798dff13d96a49a3c02a57"),
    ("POSE_SET_LOCAL_TO_WORLD", "func_0085CB10", "game_original_pose_set_local_to_world",
     "motorstorm_pose_set_local_to_world",
     "409e9d62afa22413a1e8b093ed70f1a0b5ad153a7736b861a61a0f2b946daab0"),
    ("POSE_SET_LOCAL_TO_PARENT", "func_0085BCA0", "game_original_pose_set_local_to_parent",
     "motorstorm_pose_set_local_to_parent",
     "d53b4b827541247368b34d410f15417691d6245281e970890a5b268c77c5a9c5"),
    ("POSE_CHARACTER", "func_005BB7A4", "game_original_pose_character_update",
     "motorstorm_pose_character_update",
     "0d3d1a8cb4f0856bc6bf50ce50ae53b3c95e70fd947151310b62bb95adc21382"),
    ("POSE_CAMERA", "func_00217168", "game_original_pose_camera_update",
     "motorstorm_pose_camera_update",
     "d610b084194adf82a712b874356305dc896ef3552a68c0a481269f5682547b8f"),
    ("POSE_EVALUATE", "func_00268724", "game_original_pose_evaluate",
     "motorstorm_pose_evaluate",
     "66e250f06bf56222287ea46d322164005f76ef83feac921eeeac1be37164905b"),
    ("POSE_RENDER", "func_00284564", "game_original_pose_render", "motorstorm_pose_render",
     "704b5072da2f3af50f987b306ffad7f8e01b5a751eeec5ed42484a7c044b4aa7"),
)

# 1. Launcher lines.
ARGUMENT = "    ap.add_argument('--pose-interp',choices=('0','1','2'),default='0',"
ARGUMENT_LOG = "    ap.add_argument('--pose-interp-log',choices=('0','1'),default='0',"
GUARD = ("    if args.pose_interp != '0' or args.pose_interp_log != '0':\n"
         "        identity=admitted['build_identity']\n"
         "        if not identity.get('pose_interpolation') or "
         "identity.get('sha256') != admitted['exe_sha256']:\n"
         "            raise SystemExit('Pose interpolation requires a matching "
         "--pose-interp 1 build; no process launched')")
NEEDS = ("    if args.pose_interp != '0' and (args.physics_hz != '30' or args.frame_ticks != '1'):\n"
         "        raise SystemExit('Pose interpolation requires --physics-hz 30 with "
         "--frame-ticks 1; no process launched')")
SET = "    env['MS_POSE_INTERPOLATION']=args.pose_interp"
SET_LOG = "    env['MS_POSE_INTERPOLATION_LOG']=args.pose_interp_log"
RECORD = "    record['environment']['MS_POSE_INTERPOLATION'] = env['MS_POSE_INTERPOLATION']"
RECORD_LOG = ("    record['environment']['MS_POSE_INTERPOLATION_LOG'] = "
              "env['MS_POSE_INTERPOLATION_LOG']")
LAUNCHER_LINES = (("argument", ARGUMENT), ("log argument", ARGUMENT_LOG), ("build guard", GUARD),
                  ("clock guard", NEEDS), ("set", SET), ("set log", SET_LOG),
                  ("record", RECORD), ("record log", RECORD_LOG))
LAUNCHER_MUTANTS = {
    "no-argument": (ARGUMENT, "    # removed\n"),
    "argument-default-one": ("'--pose-interp',choices=('0','1','2'),default='0',",
                             "'--pose-interp',choices=('0','1','2'),default='1',"),
    "argument without mode two": (ARGUMENT, ARGUMENT.replace("('0','1','2')", "('0','1')")),
    "no-log-argument": (ARGUMENT_LOG, ""),
    "log-argument-default-one": ("'--pose-interp-log',choices=('0','1'),default='0',",
                                 "'--pose-interp-log',choices=('0','1'),default='1',"),
    "no-build-guard": (GUARD, "    pass"),
    "guard-off": (GUARD, GUARD.replace("    if args.pose_interp != '0' or args.pose_interp_log != '0':",
                                       "    if False:")),
    "guard-interpolation-only": (GUARD, GUARD.replace(" or args.pose_interp_log != '0':", ":")),
    "guard-other-flag": (GUARD, GUARD.replace("identity.get('pose_interpolation')",
                                              "identity.get('native_shadow_pass')")),
    "guard-any-executable": (GUARD, GUARD.replace(
        " or identity.get('sha256') != admitted['exe_sha256']", "")),
    "no-clock-guard": (NEEDS, ""),
    "clock-guard-off": (NEEDS, NEEDS.replace("    if args.pose_interp != '0' and (", "    if False and (")),
    "clock-guard-without-ticks": (NEEDS, NEEDS.replace(" or args.frame_ticks != '1'", "")),
    "clock-guard-without-rate": (NEEDS, NEEDS.replace("args.physics_hz != '30' or ", "")),
    "no-set": (SET, ""),
    "no-set-log": (SET_LOG, ""),
    "set-inherited": (SET, "    env['MS_POSE_INTERPOLATION']=os.environ.get('MS_POSE_INTERPOLATION','0')"),
    "no-record": (RECORD, ""),
    "no-record-log": (RECORD_LOG, ""),
    "record-constant": (RECORD, "    record['environment']['MS_POSE_INTERPOLATION'] = '0'"),
}


def audit_launcher(text):
    """Each launcher line occurs once. The order is argument, log argument, build
    guard, clock guard, set, log set, record, log record."""
    places = []
    for name, line in LAUNCHER_LINES:
        assert text.count(line) == 1, f"launcher: {name} occurs {text.count(line)} times"
        places.append(text.index(line))
    assert places == sorted(places), "launcher: wrong order"


# 2. Registration lines.
CMAKE_OPTION = ('option(PORT_NATIVE_POSE_INTERPOLATION "Bind the nine render pose '
                'interpolation hooks of issue 333" OFF)')
CMAKE_RETURN = "        if(NOT PORT_NATIVE_VEHICLE_BATCH AND NOT PORT_NATIVE_POSE_INTERPOLATION)"
CMAKE_BINDING_OPTION = "        list(APPEND binding_options --pose-interpolation)"
CMAKE_REQUIRE = '            message(FATAL_ERROR "Pose interpolation requires PORT_NATIVE_FRAME_TIME")'
CMAKE_SOURCE = ('        list(APPEND baseline_sources '
                '"${MOTORSTORM_NATIVE_SOURCE_DIR}/pose_interpolation.cpp")')
BUILD_OPTION = "b.add_argument('--pose-interp',choices=('0','1','2'),default='0',"
BUILD_REQUEST = ("pose_interpolation = args.pose_interp != '0' and frame_time and "
                 "hashlib.sha256(c['elf'].read_bytes()).hexdigest() == PRODUCTION.elf_sha256")
BUILD_DEFINE = "f'-DPORT_NATIVE_POSE_INTERPOLATION={\"ON\" if pose_interpolation else \"OFF\"}',"
BUILD_FLAG = "identity['pose_interpolation']=pose_interpolation"
KNOWN = "(VEHICLE_BATCH_PROCESS, VEHICLE_BATCH_WAIT, *POSE_INTERPOLATION)"
GUEST_LIST = ("POSE_INTERPOLATION = (POSE_SYNC, POSE_VEHICLE_SYNC, POSE_RIDER_SYNC, "
              "POSE_SET_LOCAL_TO_WORLD,\n"
              "    POSE_SET_LOCAL_TO_PARENT, POSE_CHARACTER, POSE_CAMERA, POSE_EVALUATE, POSE_RENDER)")
SCRIPT_OPTION = "parser.add_argument('--pose-interpolation', action='store_true'"
SCRIPT_SELECT = "        selected.extend(POSE_INTERPOLATION)"
CLOCK_FIELD = "    unsigned plannedTicks = 0;  // ticks of the last plan; takePrevious() keeps this count"
CLOCK_SET = "    c.plannedTicks = plan.ticks;"
EVALUATE = "void func_0085BEE0(ppu_context* ctx);"
REGISTRATION_LINES = (
    ("cmake option", "cmake", CMAKE_OPTION),
    ("cmake binding option", "cmake", CMAKE_BINDING_OPTION),
    ("cmake frame time need", "cmake", CMAKE_REQUIRE),
    ("cmake source", "cmake", CMAKE_SOURCE),
    ("build option", "build", BUILD_OPTION),
    ("build request", "build", BUILD_REQUEST),
    ("build define", "build", BUILD_DEFINE),
    ("build identity flag", "build", BUILD_FLAG),
    ("binding known list", "script", KNOWN),
    ("binding guest list", "script", GUEST_LIST),
    ("binding option", "script", SCRIPT_OPTION),
    ("binding selection", "script", SCRIPT_SELECT),
    ("clock plan count", "clock", CLOCK_FIELD),
    ("clock plan count store", "clock", CLOCK_SET),
    ("module evaluate", "module", EVALUATE),
)
REGISTRATION_MUTANTS = [
    ("cmake option default on", "cmake",
     [(CMAKE_OPTION, CMAKE_OPTION.replace(" OFF)", " ON)"))]),
    ("cmake bind step skips the option", "cmake",
     [(CMAKE_RETURN, CMAKE_RETURN.replace(" AND NOT PORT_NATIVE_POSE_INTERPOLATION", ""), 0)]),
    ("cmake source step skips the option", "cmake",
     [(CMAKE_RETURN, CMAKE_RETURN.replace(" AND NOT PORT_NATIVE_POSE_INTERPOLATION", ""), 1)]),
    ("cmake without binding option", "cmake", [(CMAKE_BINDING_OPTION, "")]),
    ("cmake without frame time need", "cmake", [(CMAKE_REQUIRE, "")]),
    ("cmake without source", "cmake", [(CMAKE_SOURCE, "")]),
    ("build without option", "build",
     [(BUILD_OPTION, "b.add_argument('--pose-interpolation',choices=('0','1'),default='0',")]),
    ("build request off for mode two", "build",
     [(BUILD_REQUEST, BUILD_REQUEST.replace("args.pose_interp != '0'", "args.pose_interp == '1'"))]),
    ("build binds any ELF", "build",
     [(BUILD_REQUEST, BUILD_REQUEST.replace(
         " and hashlib.sha256(c['elf'].read_bytes()).hexdigest() == PRODUCTION.elf_sha256", ""))]),
    ("build without frame time need", "build",
     [(BUILD_REQUEST, BUILD_REQUEST.replace(" and frame_time and ", " and "))]),
    ("build without define", "build", [(BUILD_DEFINE, "")]),
    ("build define always off", "build",
     [(BUILD_DEFINE, BUILD_DEFINE.replace('{"ON" if pose_interpolation else "OFF"}', '{"OFF"}'))]),
    ("build without identity flag", "build", [(BUILD_FLAG, "")]),
    ("binding not known", "script", [(KNOWN, "(VEHICLE_BATCH_PROCESS, VEHICLE_BATCH_WAIT)")]),
    ("binding list without the render hook", "script",
     [(GUEST_LIST, GUEST_LIST.replace(", POSE_EVALUATE, POSE_RENDER)", ", POSE_EVALUATE)"))]),
    ("binding without option", "script", [(SCRIPT_OPTION, "")]),
    ("binding never selected", "script", [(SCRIPT_SELECT, "")]),
    ("clock without the plan count", "clock", [(CLOCK_FIELD, "")]),
    ("clock keeps no plan count", "clock", [(CLOCK_SET, "")]),
    ("module without evaluate", "module", [(EVALUATE, "")]),
]
for index, (attribute, symbol, original, native, body) in enumerate(GUESTS):
    contract = f"'{symbol}', '{original}', '{native}'"
    REGISTRATION_MUTANTS += [
        (f"binding of {original}: another function", "script",
         [(contract, f"'func_0000000{index}', '{original}', '{native}'")]),
        (f"binding of {original}: another body", "script", [(f"    '{body}',", "    '" + "0" * 64 + "',")]),
        (f"binding of {original}: another original", "script",
         [(contract, f"'{symbol}', '{original}2', '{native}'")]),
        (f"binding of {original}: another entry", "script",
         [(contract, f"'{symbol}', '{original}', '{native}_other'")]),
        (f"module without {original}", "module", [(f"void {original}(ppu_context*);", "")]),
        (f"module with another entry for {original}", "module",
         [(f"void {native}(ppu_context* ctx) {{", f"void {native}_other(ppu_context* ctx) {{")]),
    ]


def audit_registration(texts):
    """Each registration line occurs once. Both early returns of the CMake module
    know the option. The binding script holds the nine guests with the identity
    of each lifted body."""
    lines = list(REGISTRATION_LINES)
    for attribute, symbol, original, native, body in GUESTS:
        lines += [
            (f"binding of {original}", "script", f"'{symbol}', '{original}', '{native}'"),
            (f"body of {original}", "script", f"    '{body}',"),
            (f"original {original}", "module", f"void {original}(ppu_context*);"),
            (f"entry {native}", "module", f"void {native}(ppu_context* ctx) {{"),
        ]
    for name, key, line in lines:
        count = texts[key].count(line)
        assert count == 1, f"{name} occurs {count} times"
    returns = texts["cmake"].count(CMAKE_RETURN)
    assert returns == 2, f"cmake early returns: {returns}"
    for attribute, symbol, original, native, body in GUESTS:
        contract = getattr(binding, attribute)
        assert (contract.elf_sha256, contract.body_sha256, contract.symbol, contract.original,
                contract.native) == (binding.PRODUCTION.elf_sha256, body, symbol, original, native), attribute


def changed(text, replacements):
    """Apply each replacement. A replacement is (before, after): `before` must
    occur once. Or it is (before, after, index): the occurrence `index` changes."""
    for before, after, *index in replacements:
        if not index:
            assert text.count(before) == 1, f"{before!r} occurs {text.count(before)} times"
            text = text.replace(before, after)
            continue
        position = -1
        for _ in range(index[0] + 1):
            position = text.find(before, position + 1)
            assert position >= 0, f"{before!r} has no occurrence {index[0]}"
        text = text[:position] + after + text[position + len(before):]
    return text


def rejects(texts, audit, mutants):
    """Each mutant must fail the audit. A mutant is (name, key, replacements).
    The function returns the names of the rejected mutants."""
    rejected = []
    for name, key, replacements in mutants:
        copy = dict(texts)
        copy[key] = changed(texts[key], replacements)
        try:
            audit(copy)
        except (AssertionError, ValueError, AttributeError):
            rejected.append(name)
            continue
        raise AssertionError(f"mutant survived: {name}")
    return rejected


# 3. The module with its fixture.
HEADER = ("#pragma once\n#include <cstddef>\n#include <cstdint>\n"
          "#define PPU_THREAD_LOCAL thread_local\n"
          "struct ppu_context { std::uint64_t gpr[32]{}, lr{}; double fpr[32]{}; };\n"
          "std::uint8_t vm_read8(std::uint32_t address);\n"
          "std::uint32_t vm_read32(std::uint32_t address);\n"
          "void vm_write8(std::uint32_t address, std::uint8_t value);\n"
          "extern \"C\" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);\n")

# Wall time of each frame of a scenario, in microseconds. The scenarios with a
# plan above the tick rate hold pairs without a zero plan: the rule of mode 1
# stays off there. "late-even" is 33333 us each: one microsecond of slack ends
# the tick, and the unfinished tick of the plan is negative. "late-clamp"
# injects a clock phase above one tick at frame 0 and a negative one at frame
# 1: the clock of a plan leaves a phase below one tick, so the clamp above
# needs the injection.
FRAMES = {
    "sixty": [16667, 16666] * 20,
    "thirty": [33334, 33333] * 15,
    "hitch": [16667, 16666] * 10 + [50000] + [16667, 16666] * 10,
    "mixed": [16667, 16666] * 6 + [33334, 33333] * 5 + [16667, 16666] * 6,
    "live": [16667],
    "late-sixty": [16667, 16666] * 20,
    "late-thirty": [33334, 33333] * 15,
    "late-twos": [66666, 66667] * 12,
    "late-threes": [100000] * 8,
    "late-deck": [58000, 57000] * 15,
    "late-even": [33333] * 8,
    "late-clamp": [33334, 10000, 33334, 33334, 33334, 33334],
}
MODE_TWO = {VARIABLE: "2", LOG_VARIABLE: "1"}
CASES = {}
for scenario in ("sixty", "thirty", "hitch", "mixed"):
    for job in ("sync", "async"):
        CASES[f"{scenario} {job}"] = (scenario, job, {VARIABLE: "1", LOG_VARIABLE: "1"}, "model")
CASES["log without interpolation"] = ("sixty", "sync", {LOG_VARIABLE: "1", "FIXTURE_MODE": "0"}, "log")
CASES["log without interpolation, async evaluate"] = ("sixty", "sync",
                                                      {LOG_VARIABLE: "1", "FIXTURE_MODE": "2"}, "log")
# The two live samples of host run 20261215T112758Z: the Hierarchy embedded at
# scene + 0xC, and the vehicle IDs at component + 0xEC.
CASES["live samples"] = ("live", "sync", {LOG_VARIABLE: "1", "FIXTURE_MODE": "1"}, "log")
# Mode 2 and the order of the game. "model2-quiet" runs mode 2 without the log.
CASES["mode 2: plans of 0 and 1 ticks"] = ("late-sixty", "sync", MODE_TWO, "model2")
CASES["mode 2: plan of 1 tick, lag of one tick"] = ("late-thirty", "sync", MODE_TWO, "model2")
CASES["mode 2: plan of 2 ticks"] = ("late-twos", "sync", MODE_TWO, "model2")
CASES["mode 2: plan of 3 ticks"] = ("late-threes", "sync", MODE_TWO, "model2")
CASES["mode 2: Deck cadence"] = ("late-deck", "sync", MODE_TWO, "model2")
CASES["mode 2: Deck cadence, async evaluate"] = ("late-deck", "async", MODE_TWO, "model2")
CASES["mode 2: frames of 33333 us"] = ("late-even", "sync", MODE_TWO, "model2")
CASES["mode 2: clamp at both ends"] = ("late-clamp", "sync", MODE_TWO, "model2")
CASES["mode 2 without log"] = ("late-deck", "sync", {VARIABLE: "2", LOG_VARIABLE: "0"}, "model2-quiet")
# Mode 1 and the log alone in the order of the game: the rule stays off on
# the Deck cadence, and the pose is the true pose.
CASES["mode 1 in the order of the game"] = ("late-deck", "sync", {VARIABLE: "1", LOG_VARIABLE: "1"}, "model")
CASES["log without interpolation in the order of the game"] = ("late-deck", "sync",
                                                              {LOG_VARIABLE: "1", "FIXTURE_MODE": "0"}, "log")
CASES["off"] = ("sixty", "sync", {VARIABLE: "0", LOG_VARIABLE: "0"}, "off")
CASES["reject interpolation value 3"] = ("sixty", "sync", {VARIABLE: "3", LOG_VARIABLE: "1"},
                                         ("error", MESSAGE))
CASES["reject log value 2"] = ("sixty", "sync", {VARIABLE: "0", LOG_VARIABLE: "2"},
                               ("error", LOG_MESSAGE))
CASES["reject frame ticks 0"] = ("sixty", "sync", {VARIABLE: "1", LOG_VARIABLE: "1", "MS_FRAME_TICKS": "0"},
                                 ("error", NEEDS_MESSAGE))
CASES["reject physics rate 0"] = ("sixty", "sync", {VARIABLE: "1", LOG_VARIABLE: "1", "MS_PHYSICS_HZ": "0"},
                                  ("error", NEEDS_MESSAGE))

FRAME_NAMES = ("k", "t", "a", "rx", "cx", "kx", "cr", "c2", "sx", "tx", "rtx", "rpx", "ktx", "kpx",
               "r", "e")
POSE_NAMES = ("f", "i", "present_us", "ticks", "span", "alpha", "active", "w", "n", "px", "py", "pz", "a")
FACT_NAMES = ("sync", "rule", "active", "ticks", "span", "vehicles", "riders", "vehicle_dropped",
              "rider_dropped", "evaluate_calls", "restore_us_last", "restore_us_max")
VEHICLE_NAMES = ("sync", "i", "hierarchy", "object", "members", "world_setter", "parent_setter",
                 "dropped", "node", "node_kind")


def lines(pattern, names, text, hex_names=()):
    """One dictionary for each match of the pattern. A value with a dot is a
    float, a value of `hex_names` is a hexadecimal number, the rest is a number."""
    table = []
    for match in pattern.finditer(text):
        row = {}
        for name, value in zip(names, match.groups()):
            if name in hex_names:
                row[name] = int(value, 16)
            elif "." in value:
                row[name] = float(value)
            else:
                row[name] = int(value)
        table.append(row)
    return table


FRAME = re.compile(r"F k=([0-9]+) t=([0-9]+) a=([-0-9.]+) rx=([-0-9.]+) cx=([-0-9.]+) kx=([-0-9.]+) cr=([-0-9.]+)"
                   r" c2=([-0-9.]+) sx=([-0-9.]+) tx=([-0-9.]+) rtx=([-0-9.]+) rpx=([-0-9.]+) ktx=([-0-9.]+)"
                   r" kpx=([-0-9.]+) r=([0-9]+) e=([0-9]+)")
POSE = re.compile(re.escape("[pose]") + r" f=([0-9]+) i=([0-9]+) present_us=([0-9]+) ticks=([0-9]+)"
                  r" span=([0-9]+) alpha=([-0-9.]+) active=([0-9]+) w=([0-9]+) n=([0-9]+)"
                  r" px=([-0-9.]+) py=([-0-9.]+) pz=([-0-9.]+) a=([-0-9.]+)")
FACTS = re.compile(re.escape("[pose-facts]") + r" sync=([0-9]+) rule=([0-9]+) active=([0-9]+) ticks=([0-9]+)"
                   r" span=([0-9]+) vehicles=([0-9]+) riders=([0-9]+) vehicle_dropped=([0-9]+)"
                   r" rider_dropped=([0-9]+) evaluate_calls=([0-9]+) restore_us_last=([0-9]+)"
                   r" restore_us_max=([0-9]+)")
VEHICLE = re.compile(re.escape("[pose-facts]") + r" sync=([0-9]+) i=([0-9]+) hierarchy=([0-9A-Fa-f]+)"
                     r" object=([0-9A-Fa-f]+) members=([0-9]+) world_setter=([0-9]+)"
                     r" parent_setter=([0-9]+) dropped=([0-9]+) node=([0-9]+) node_kind=([0-9]+)")
MODE = re.compile(re.escape("[pose-facts]") + r" evaluate_mode=([0-9]+)")
# One [pose-nodes] line per present for the vehicle of slot 0. The four matrix
# tokens are vr, hw, rr and rs; the tail holds one "node:matrix" per member.
NODES = (re.compile(re.escape("[pose-nodes]") + r" f=([0-9]+) i=([0-9]+) present_us=([0-9]+) ticks=([0-9]+)"
                     r" eval=([0-9]+) eval_open=([0-9]+) eval_seq=([0-9]+) char_seq=([0-9]+) riders=([0-9]+)"
                     r" vr=(\S+) hw=(\S+) rr=(\S+) rs=(\S+) n=([0-9]+)(.*)"))
NODES_NAMES = ("f", "i", "present_us", "ticks", "eval", "eval_open", "eval_seq", "char_seq", "riders")
MEMBER = re.compile(r" ([0-9]+):(\S+)")


def matrix(token):
    """The 16 floats of one matrix token, or None for a missing matrix."""
    if token == "-":
        return None
    values = [float(value) for value in token.split(",")]
    return values if len(values) == 16 else None


def nodes_rows(text):
    """One dictionary for each [pose-nodes] line."""
    table = []
    for match in NODES.finditer(text):
        row = dict(zip(NODES_NAMES, (int(value) for value in match.groups()[:len(NODES_NAMES)])))
        row["vr"], row["hw"], row["rr"], row["rs"] = (matrix(token) for token in match.groups()[9:13])
        row["n"] = int(match.group(14))
        row["members"] = [(int(node), matrix(token)) for node, token in MEMBER.findall(match.group(15))]
        table.append(row)
    return table


def identity(x):
    """An identity matrix with the translation x, in the order of the guest bytes."""
    values = [0.0] * 16
    for i in range(4):
        values[i * 4 + i] = 1.0
    values[12] = x
    return values


def matrices_differ(got, wanted):
    if got is None or wanted is None:
        return got is not wanted
    return any(abs(a - b) > 2e-4 for a, b in zip(got, wanted))


def nodes_problem(got, row):
    """The first difference of one [pose-nodes] row, or None."""
    for name in NODES_NAMES + ("n",):
        if got[name] != row[name]:
            return f"{name} is {got[name]}, expected {row[name]}"
    for name in ("vr", "hw", "rr", "rs"):
        if matrices_differ(got[name], row[name]):
            return f"{name} is {got[name]}, expected {row[name]}"
    if len(got["members"]) != len(row["members"]):
        return f"{len(got['members'])} members, expected {len(row['members'])}"
    for (node, got_matrix), (wanted_node, wanted_matrix) in zip(got["members"], row["members"]):
        if node != wanted_node or matrices_differ(got_matrix, wanted_matrix):
            return f"member {node} is {got_matrix}, expected node {wanted_node} {wanted_matrix}"
    return None


def alpha_weight(alpha, span):
    """The weight of the module: (alpha + span - 1) / span, cut to 0..1."""
    return min(1.0, max(0.0, (alpha + span - 1) / span))


def model(walls, frames, interpolate, log):
    """The rows that the fixture must print for one scenario.

    The plan of each frame (ticks and alpha) is an input: the fixture prints
    what physics_clock planned. The rest follows the module. `interpolate` is
    0 with the log alone, 1 for mode 1 and 2 for mode 2.
    Without "late-" in the scenario, the plan of a frame runs in that frame.
    With "late-", the Havok entry of a frame runs the plan of the frame
    before: the pose of a present is one plan behind the phase of the plan of
    the frame.
    Mode 1. On a frame whose plan holds a tick p0 takes p1, then p1 takes the
    pose of the tick. The rule turns on with two plans without a tick in the
    last four plans and a mean plan interval below 25000 us. It turns off
    after eight plans with a tick, or with a mean plan interval of 30000 us
    or more. The weight is (alpha + span - 1) / span, cut to 0..1, with the
    alpha and the span of the plan of the frame.
    Mode 2. On a frame whose entry ran a tick p0 takes p1. The weight uses
    the unfinished tick of the plan whose ticks ran, the plan of the frame
    before. The pose is the clock of that plan less one tick, tick_total - 1
    + alpha_before, held between the two tick poses p0 and p1. Every present
    with a pair blends; the rule plays no part.
    Every window shows the same pose x. The final restore of each active
    frame runs the evaluate one time."""
    late = bool(frames) and frames[0].get("late", False)
    tick_total, span, active_frames = 0, 1, 0
    has_p0 = has_p1 = False
    p0 = p1 = 0.0
    history, intervals = [], []
    rule = False
    previous_ticks, alpha_before = 0, 0.0
    expected_frames, poses, facts, vehicles, nodes = [], [], [], [], []
    for k, (wall, frame) in enumerate(zip(walls, frames)):
        ticks, alpha = frame["t"], frame["a"]
        # The ticks that the Havok entry of the frame ran, and the unfinished
        # tick of the plan of the frame before.
        ran = previous_ticks if late else ticks
        blend_alpha = alpha_before if late else alpha
        tick_total += ran
        if late:
            previous_ticks, alpha_before = ticks, alpha
        # Mode 1 keys the pair on the plan of the frame, mode 2 on the ticks that ran.
        keyed = ran if interpolate == 2 else ticks
        if keyed:
            has_p0, p0, span = has_p1, p1, keyed
        p1, has_p1 = float(tick_total), True
        history.append(ticks)
        if k:
            intervals.append(wall)
        rate = min(4, len(history))
        plans = min(8, len(history))
        zeros = sum(1 for t in history[-rate:] if t == 0)
        ticked = sum(1 for t in history[-plans:] if t >= 1)
        mean = sum(intervals[-min(4, len(intervals)):]) / min(4, len(intervals)) if intervals else 0.0
        if not rule and zeros >= 2 and mean < 25000:
            rule = True
        if rule and (plans >= 8 and ticked == 8 or mean >= 30000):
            rule = False
        if interpolate == 2:
            active = has_p0
            weight = alpha_weight(blend_alpha, span)
            x = min(p1, max(p0, tick_total - 1.0 + blend_alpha)) if active else float(tick_total)
        else:
            active = interpolate == 1 and rule and has_p0
            weight = alpha_weight(alpha, span)
            x = p0 + weight * (p1 - p0) if active else float(tick_total)
        calls = active_frames
        active_frames += int(active)
        expected_frames.append(dict(k=k, t=ticks, a=alpha, rx=x, cx=x, kx=x, cr=x, c2=2 * x, sx=x,
                                    tx=x, rtx=x, rpx=x, ktx=x, kpx=x, r=1, e=active_frames))
        if not log:
            continue
        # The first Render has no earlier Render: its present time is 0.
        poses.append(dict(f=k + 1, i=0, present_us=wall if k else 0, ticks=ticks, span=span, alpha=alpha,
                          active=int(active), w=15 if active else 0, n=4 if active else 0,
                          px=x, py=0.0, pz=0.0, a=weight))
        # The fixture sets node 0 never: its world matrix stays zero. The
        # setters write node 2, node 3 and node 1, in this order. One evaluate
        # window and one character update window end in each frame.
        nodes.append(dict(f=k + 1, i=0, present_us=wall if k else 0, ticks=ticks, eval=1, eval_open=0,
                          eval_seq=k + 1, char_seq=k + 1, riders=1, n=3, vr=identity(x), hw=[0.0] * 16,
                          rr=identity(x), rs=identity(2 * x),
                          members=[(2, identity(x)), (3, identity(x)), (1, identity(x))]))
        if k < 4:
            facts.append(dict(sync=k + 1, rule=int(rule), active=int(active), ticks=ticks, span=span,
                              vehicles=1, riders=1, vehicle_dropped=0, rider_dropped=0,
                              evaluate_calls=calls, restore_us_last=0, restore_us_max=0))
            vehicles.append(dict(sync=k + 1, i=0, hierarchy=0x10140C, object=0x106200, members=3,
                                 world_setter=1, parent_setter=2, dropped=0, node=1, node_kind=1))
    return expected_frames, poses, facts, vehicles, nodes


def model_live(frames):
    """The rows of the "live" scenario: one frame, the two live samples of host
    run 20261215T112758Z, and no rider. The slot of a vehicle ID is its
    difference from 0x00F0C0FF. The model state is slot 0; slot 4 has its own
    state. The pose x of each sample is the tick of the frame."""
    t, a = frames[0]["t"], frames[0]["a"]
    x = float(t)
    expected = [dict(k=0, t=t, a=a, rx=0.0, cx=0.0, kx=0.0, cr=0.0, c2=0.0, sx=x, tx=x, rtx=x, rpx=x,
                     ktx=x, kpx=x, r=1, e=0)]
    poses = [dict(f=1, i=i, present_us=0, ticks=t, span=1, alpha=a, active=0, w=0, n=0, px=x, py=0.0,
                  pz=0.0, a=alpha_weight(a, 1)) for i in (0, 4)]
    facts = [dict(sync=1, rule=0, active=0, ticks=t, span=1, vehicles=2, riders=0, vehicle_dropped=0,
                  rider_dropped=0, evaluate_calls=0, restore_us_last=0, restore_us_max=0)]
    vehicles = [dict(sync=1, i=0, hierarchy=0x4D28B7DC, object=0x106200, members=5, world_setter=1,
                     parent_setter=4, dropped=0, node=44, node_kind=1),
                dict(sync=1, i=4, hierarchy=0x534B15CC, object=0x106900, members=13, world_setter=1,
                     parent_setter=12, dropped=0, node=122, node_kind=1)]
    # Only the vehicle of slot 0 prints. Its setters write node 40 to node 43
    # with SetLocalToParent, then node 44 with SetLocalToWorld.
    nodes = [dict(f=1, i=0, present_us=0, ticks=t, eval=1, eval_open=0, eval_seq=1, char_seq=1, riders=0,
                  n=5, vr=identity(x), hw=[0.0] * 16, rr=None, rs=None,
                  members=[(node, identity(x)) for node in (40, 41, 42, 43, 44)])]
    return expected, poses, facts, vehicles, nodes


def difference(actual, expected):
    """The name of the first field that differs, or None. A float has a tolerance
    of 2e-4: the fixture prints 4 or 6 decimals."""
    for name, value in expected.items():
        if isinstance(value, float):
            if abs(actual[name] - value) > 2e-4:
                return name
        elif actual[name] != value:
            return name
    return None


def case_problems(exe, environment, name):
    """The problems of one case. The list is empty when the case passes."""
    scenario, job, values, kind = CASES[name]
    child = dict(environment)
    for variable in (VARIABLE, LOG_VARIABLE, "FIXTURE_MODE"):
        child.pop(variable, None)
    child.update({VARIABLE: "0", LOG_VARIABLE: "0", "MS_PHYSICS_HZ": "30", "MS_FRAME_TICKS": "1"})
    child.update(values)
    try:
        run = subprocess.run([str(exe), scenario, job], env=child, capture_output=True, text=True,
                             timeout=120)
    except subprocess.TimeoutExpired:
        return ["timeout"]
    if run.returncode != 0:
        return [f"exit {run.returncode}: {(run.stdout + run.stderr)[-300:]}"]
    if kind[0] == "error":
        if run.stdout != f"X message={kind[1]}\n" or run.stderr:
            return [f"stdout {run.stdout!r} stderr {run.stderr[-200:]!r}"]
        return []
    problems = []
    for line in run.stderr.splitlines():
        if line.startswith("FIXTURE"):
            problems.append(line)
    if kind in ("off", "model2-quiet") and "[pose" in run.stderr:
        problems.append("log lines with the log off")
    frames = lines(FRAME, FRAME_NAMES, run.stdout)
    if not frames:
        # The fixture stopped before its first present: its stderr lines say why.
        problems.append(f"no frame line; the fixture printed {len(run.stdout.splitlines())} other lines")
        return problems[:8]
    poses = lines(POSE, POSE_NAMES, run.stderr)
    facts = lines(FACTS, FACT_NAMES, run.stderr)
    vehicles = lines(VEHICLE, VEHICLE_NAMES, run.stderr, ("hierarchy", "object"))
    modes = lines(MODE, ("evaluate_mode",), run.stderr)
    nodes = nodes_rows(run.stderr)
    if len(frames) != len(FRAMES[scenario]):
        problems.append(f"{len(frames)} frames, expected {len(FRAMES[scenario])}")
    interpolate = {"model": 1, "model2": 2, "model2-quiet": 2}.get(kind, 0)
    log = kind not in ("off", "model2-quiet")
    if scenario.startswith("late-"):
        # The order of the game: the entry of a frame runs the plan of the frame before.
        frames = [dict(frame, late=True) for frame in frames]
    expected = model_live(frames) if scenario == "live" else model(FRAMES[scenario], frames, interpolate, log)
    for label, actual, wanted in zip(("frame", "pose", "facts", "vehicle", "nodes"),
                                     (frames, poses, facts, vehicles, nodes), expected):
        if len(actual) != len(wanted):
            problems.append(f"{label}: {len(actual)} lines, expected {len(wanted)}")
        for index, (got, row) in enumerate(zip(actual, wanted)):
            if label == "nodes":
                field = nodes_problem(got, row)
                if field:
                    problems.append(f"nodes {index}: {field}")
                continue
            field = difference(got, row)
            if field:
                problems.append(f"{label} {index}: {field} is {got[field]}, expected {row[field]}")
    if log and modes != [{"evaluate_mode": int(values.get("FIXTURE_MODE", "0"))}]:
        problems.append(f"evaluate mode lines {modes}")
    return problems[:8]


def failing_cases(exe, environment):
    """The names of the cases that fail."""
    return [name for name in CASES if case_problems(exe, environment, name)]


MODULE_MUTANTS = {
    "rule-always-on": [("    if (!s.rule_active && zeros >= zero_plans_needed && "
                        "mean < static_cast<double>(fast_us))",
                        "    if (!s.rule_active && zeros >= 0u * zero_plans_needed && fast_us > 0)")],
    "rule-on-with-one-zero-plan": [("zeros >= zero_plans_needed && mean < static_cast<double>(fast_us)",
                                    "zeros >= zero_plans_needed / 2 && mean < static_cast<double>(fast_us)")],
    "rule-never-off": [("        ((plans >= history_plans && ticked == history_plans) || "
                        "mean >= static_cast<double>(slow_us)))",
                        "        (s.syncs == 0 && ticked == history_plans && "
                        "mean >= static_cast<double>(slow_us)))")],
    "weight-zero": [("out[i] = p0[i] + weight * (live[i] - p0[i]);",
                     "out[i] = p0[i] + 0.0f * weight;")],
    "live-pose": [("out[i] = p0[i] + weight * (live[i] - p0[i]);",
                   "out[i] = live[i] + 0.0f * weight * p0[i];")],
    "weight-without-alpha": [("    const double a = (alpha + span - 1.0) / span;",
                              "    const double a = (alpha * 0.0 + span - 1.0) / span;")],
    "span-ignored": [("    if (tick) s.span = s.ran_ticks;", "")],
    "clock-guard-ignored": [("        if (!physics_clock::wholeTickFrames())", "        if (false)")],
    "clock-guard-message": [(f'"{NEEDS_MESSAGE}"',
                             '"MS_POSE_INTERPOLATION requires the frame clock"')],
    "bad-value-accepted": [('    if (std::strcmp(text, "1")) throw std::runtime_error(message);',
                            "    (void)message;")],
    "facts-not-logged": [("    if (logging()) log_facts(s, ctx);",
                          "    if (logging() && s.syncs == 0) log_facts(s, ctx);")],
    "nodes-eval-counted-at-start": [("    if (track) evaluate_done.fetch_add(1, std::memory_order_relaxed);",
                                     "    if (track) evaluate_started.fetch_add(1, std::memory_order_relaxed);")],
    "nodes-members-skipped": [("    for (unsigned k = 0; k < root->members && k < max_members; ++k) {",
                               "    for (unsigned k = 0; k < 0u * root->members && k < max_members; ++k) {")],
    "log-mode-interpolates": [("    s.frame_active = mode() == 2 ? has_pair(s) : mode() == 1 && s.rule_active && has_pair(s);",
                               "    s.frame_active = has_pair(s);")],
    "mode-two-keeps-the-rule": [("    s.frame_active = mode() == 2 ? has_pair(s) : mode() == 1 && s.rule_active && has_pair(s);",
                                 "    s.frame_active = s.rule_active && has_pair(s);")],
    "mode-two-reads-as-one": [("        return static_cast<unsigned>(text[0] - '0');",
                               "        return 1u;")],
    "mode-value-accepted": [('        if (std::strcmp(text, "1") && std::strcmp(text, "2"))',
                             "        if (false)")],
    "mode-two-phase-of-the-frame": [
        ("    const double phase = mode() == 2 ? s.blend_phase : physics_clock::clock().phase;",
         "    const double phase = physics_clock::clock().phase;")],
    "mode-two-phase-not-kept": [("        s.previous_phase = physics_clock::clock().phase;", "")],
    "mode-two-key-on-plan": [
        ("        s.ran_ticks = physics_clock::clock().previous.ticks == 0 ? s.previous_ticks : 0;",
         "        s.ran_ticks = s.frame_ticks;")],
    "clamp-above-removed": [("    return static_cast<float>(std::clamp(a, 0.0, 1.0));",
                             "    return static_cast<float>(std::max(a, 0.0));")],
    "clamp-below-removed": [("    return static_cast<float>(std::clamp(a, 0.0, 1.0));",
                             "    return static_cast<float>(std::min(a, 1.0));")],
    "pose-a-is-alpha": [("    const double a = weight(s);\n", ""),
                        ("            translation[1], translation[2], a);",
                         "            translation[1], translation[2], alpha);")],
    "state-transform-ignored": [("blend(transform, matrix_floats, v.transform_p0.v, a)", "1")],
    "state-position-ignored": [("blend(position, 4, v.position_p0, a)", "1")],
    "rider-second-ignored": [("blend(second, matrix_floats, r.second_p0.v, a)", "1")],
    "rider-base-ignored": [("blend(base, matrix_floats, r.base_p0.v, a)", "1")],
    "hierarchy-ignored": [("blend(address, matrix_floats, m.p0.v, a)", "1")],
    "p0-keeps-zero": [("        v.transform_p0 = v.transform_p1;", ""),
                      ("        std::memcpy(v.position_p0, v.position_p1, vector_bytes);", "")],
    "window-restore-skipped": [
        ("    for (unsigned i = 0; i < w.vectors; ++i) copy_to_guest(w.vector[i].address, "
         "w.vector[i].bytes, vector_bytes);",
         "    for (unsigned i = 0; i < w.vectors; ++i) (void)w.vector[i];"),
        ("    for (unsigned i = 0; i < w.matrices; ++i) copy_to_guest(w.matrix[i].address, "
         "w.matrix[i].bytes, matrix_bytes);",
         "    for (unsigned i = 0; i < w.matrices; ++i) (void)w.matrix[i];")],
    "hierarchy-restore-skipped": [("            copy_to_guest(h.matrix[i].address, h.matrix[i].bytes, "
                                   "matrix_bytes);", "            break;")],
    "final-restore-writes-no-matrix": [
        ("    for (unsigned i = 0; i < h.matrices; ++i) copy_to_guest(h.matrix[i].address, "
         "h.matrix[i].bytes, matrix_bytes);", "")],
    "final-restore-sets-no-flag": [
        ("    for (unsigned i = 0; i < h.flags; ++i) vm_write8(h.flag[i].hierarchy + hierarchy_flag, 1);",
         "")],
    "final-restore-without-evaluate": [("        func_0085BEE0(ctx);", "        s.evaluate_calls += 0;"),
                                       ("        ++s.evaluate_calls;", "")],
    "pose-line-always-active": [("s.frame_active ? 1u : 0u, s.window_bits", "1u, s.window_bits")],
    "render-window-skipped": [("    const bool apply = s.frame_active;", "    const bool apply = false;")],
    "evaluate-keeps-nothing": [("run_window(ctx, evaluate_bit, true, game_original_pose_evaluate);",
                                "run_window(ctx, evaluate_bit, false, game_original_pose_evaluate);")],
    "evaluate-hands-no-bytes": [("        std::swap(s.live, s.keep);", "        (void)0;")],
    "hierarchy-vtable-word": [("const std::uint32_t hierarchy = scene + scene_hierarchy;",
                               "const std::uint32_t hierarchy = vm_read32(scene + hierarchy_local) + "
                               "(scene + scene_hierarchy) * 0u;")],
    "vehicle-id-as-slot": [("const std::uint32_t index = id - vehicle_id_base;",
                            "const std::uint32_t index = id + vehicle_id_base * 0u;")],
    "state-loaded-word": [("const std::uint32_t state = system + id * state_stride + "
                           "static_cast<std::uint32_t>(state_bias);",
                           "const std::uint32_t state = vm_read32(system + id * state_stride + "
                           "static_cast<std::uint32_t>(state_bias));")],
    "state-bias-ignores-id-base": [("+ static_cast<std::uint32_t>(state_bias);",
                                    "+ 0x8u + static_cast<std::uint32_t>(state_bias) * 0u;")],
    "state-object-not-loaded": [("object = vm_read32(state + state_object);", "object = state + state_object;")],
    "action-transform-word": [("constexpr std::uint32_t object_transform = 0x4;",
                               "constexpr std::uint32_t object_transform = 0x8;")],
    "action-position-word": [("constexpr std::uint32_t object_position = 0x8;",
                              "constexpr std::uint32_t object_position = 0x4;")],
    "transform-offset": [("constexpr std::uint32_t transform_offset = 0x12A0;",
                          "constexpr std::uint32_t transform_offset = 0x1290;")],
    "position-offset": [("constexpr std::uint32_t position_offset = 0xE0;",
                         "constexpr std::uint32_t position_offset = 0xD0;")],
}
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


def compile_command(compiler, msvc, work, exe, include, sources, syntax_only, fixture=False):
    """The compile line. `fixture` adds the define that gives the module the
    clock of the fixture."""
    if msvc:
        command = [compiler, "/nologo", "/std:c++17", "/EHsc", "/W4", "/WX", "/D_CRT_SECURE_NO_WARNINGS"]
        command += ["/DMOTORSTORM_POSE_FIXTURE"] if fixture else []
        command += [f"/I{path}" for path in include]
        command += ["/Zs"] if syntax_only else [f"/Fo{work}{os.sep}", f"/Fe:{exe}"]
    else:
        command = [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror"]
        command += ["-DMOTORSTORM_POSE_FIXTURE"] if fixture else []
        command += [f"-I{path}" for path in include]
        command += ["-fsyntax-only"] if syntax_only else ["-o", str(exe)]
    return command + [str(source) for source in sources]


# 4. The lifted bodies.
def lifted_trees(argument):
    if argument:
        return [argument.resolve()]
    return sorted(path.parent.resolve()
                  for path in (ROOT / "build/generated").glob("*/ppu/ppu_recomp.h"))


def definition_pattern(symbol):
    """The definition `void <symbol>(ppu_context* ctx) {` as a pattern."""
    return re.compile(rb"(?<![A-Za-z0-9_])void[ ]+" + symbol.encode()
                      + rb"[ ]*[(][ ]*ppu_context[ ]*[*][ ]*ctx[ ]*[)][ ]*[{]")


def audit_bodies(tree):
    """One unit defines each hooked body, with the reference identity. The binding
    gives the renamed definition and the entry. One unit defines each companion
    body, with the reference identity. The function returns the unit names."""
    units = [(path.name, path.read_bytes()) for path in sorted(tree.glob("*.c*"))]
    assert units, f"{tree}: no unit"
    checked = set()
    for attribute, symbol, original, native, _ in GUESTS:
        contract = getattr(binding, attribute)
        pattern = definition_pattern(symbol)
        defining = [source for _, source in units if symbol.encode() in source and pattern.search(source)]
        assert len(defining) == 1, f"{tree}: {len(defining)} units define {symbol}"
        transformed = binding.transform(defining[0], contract)
        assert transformed.count(f"void {original}(ppu_context* ctx) {{".encode()) == 1, original
        assert transformed.count(f"void {symbol}(ppu_context* ctx) {{ {native}(ctx); }}".encode()) == 1, symbol
        for name, body in contract.companions:
            if name in checked:
                continue
            companion = definition_pattern(name)
            owners = [source for _, source in units if name.encode() in source and companion.search(source)]
            assert len(owners) == 1, f"{tree}: {len(owners)} units define companion {name}"
            match, end = binding.definition(owners[0], name)
            assert hashlib.sha256(owners[0][match.start():end].replace(b"\r\n", b"\n")).hexdigest() == body, name
            checked.add(name)
    return [name for name, _ in units]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--generated", type=Path,
                        help="lifted tree, the directory that holds ppu_recomp.h")
    parser.add_argument("--out", type=Path, help="directory of the fixture build")
    parser.add_argument("--module", type=Path, help="another text of the module")
    arguments = parser.parse_args()
    argument = arguments.generated
    out = arguments.out or ROOT / "build/self-tests/pose-interpolation"
    out.mkdir(parents=True, exist_ok=True)
    module = arguments.module or MODULE

    launcher = LAUNCHER.read_text(encoding="utf-8")
    audit_launcher(launcher)
    launcher_mutants = rejects({"launcher": launcher}, lambda texts: audit_launcher(texts["launcher"]),
                               [(name, "launcher", [pair]) for name, pair in LAUNCHER_MUTANTS.items()])

    texts = {"cmake": CMAKE.read_text(encoding="utf-8"), "build": BUILD.read_text(encoding="utf-8"),
             "script": SCRIPT.read_text(encoding="utf-8"), "clock": CLOCK.read_text(encoding="utf-8"),
             "module": module.read_text(encoding="utf-8")}
    audit_registration(texts)
    registration_mutants = rejects(texts, audit_registration, REGISTRATION_MUTANTS)

    environment, compiler, msvc = toolchain()
    (out / "ppu_recomp.h").write_text(HEADER, encoding="utf-8")
    exe = out / ("fixture.exe" if os.name == "nt" else "fixture")
    include = [out, ROOT / "src/motorstorm"]

    def build(sources, log, syntax_only=False, paths=None):
        command = compile_command(compiler, msvc, out, exe, include if paths is None else paths,
                                  sources, syntax_only, not syntax_only)
        built = subprocess.run(command, env=environment, capture_output=True, text=True)
        (out / log).write_text(command[0] + "\n" + built.stdout + built.stderr, encoding="utf-8")
        assert built.returncode == 0, f"{log}: exit {built.returncode}: {built.stdout + built.stderr}"

    build([module, FIXTURE], "build.log")
    problems = {name: case_problems(exe, environment, name) for name in CASES}
    assert not any(problems.values()), problems
    module_mutants = []
    for name, replacements in MODULE_MUTANTS.items():
        mutant = out / "mutant.cpp"
        mutant.write_text(changed(texts["module"], replacements), encoding="utf-8")
        build([mutant, FIXTURE], "mutant.log")
        failed = failing_cases(exe, environment)
        assert failed, f"mutant survived: {name}"
        module_mutants.append(name)

    trees = lifted_trees(argument)
    units = [audit_bodies(tree) for tree in trees]
    for tree in trees:
        build([module], "syntax.log", True, [tree, VENDOR])
    result = {"launcher mutants": launcher_mutants, "registration mutants": registration_mutants,
              "cases": list(CASES), "module mutants": module_mutants, "lifted trees": [str(t) for t in trees],
              "units": units}
    (out / "result.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    print(f"PASS pose interpolation: {len(CASES)} cases, {len(launcher_mutants)} launcher mutants, "
          f"{len(registration_mutants)} registration mutants, {len(module_mutants)} module mutants, "
          f"{len(trees)} lifted trees")


if __name__ == "__main__":
    main()
