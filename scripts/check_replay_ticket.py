"""Check the chosen ticket and race of the festival (MS_REPLAY_TICKET, MS_REPLAY_RACE, src/motorstorm/replay_ticket.cpp)

An authored festival with the memory layout of the game goes through the hooks: each of the 21 tickets with a
new save and with some progress, from PLAY to a finished race and on through all other tickets; each race of each
ticket as the chosen one, from the first opening of the ticket to the start of the race; the option off; wrong values; the other modes and the public demo; a function that the game jumps out of. No game runs and no
game file is read. Each mutant changes one place of the module and names the CHECK that must fail with it.

Run: python scripts/check_replay_ticket.py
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

MODULE = ROOT / "src/motorstorm/replay_ticket.cpp"
FIXTURE = ROOT / "scripts/fixtures/replay_ticket.cpp"
SWITCH, RACE = "MS_REPLAY_TICKET", "MS_REPLAY_RACE"
HEADER = """// Stand-in for the generated ppu_recomp.h.
#pragma once
#include <cstdint>
#include <exception>
struct ppu_context { std::uint64_t gpr[32]; std::uint64_t lr; };
std::uint8_t vm_read8(std::uint64_t address);
std::uint32_t vm_read32(std::uint64_t address);
void vm_write8(std::uint64_t address, std::uint8_t value);
void vm_write32(std::uint64_t address, std::uint32_t value);
"""
# The ticket, or ticket/race.
WRONG = ("0", "22", "-1", "-4294967295", "+7", "4294967303", "7x", "x", " ", "7 ", "4/0", "4/5", "4/-1", "4/+1", "4/3x", "4/", "1/2", "2/3")
CASES = (  # state of the fixture, value of the switch
    ("off", None),
    *(("new", str(ticket)) for ticket in range(1, 22)),
    *(("progress", str(ticket)) for ticket in range(1, 22)),
    *((state, f"{ticket}/{race}") for state in ("race", "race-code") for ticket in range(1, 22) for race in range(1, 2 + (ticket - 1) % 4)),
    ("code", "7"), ("code", "21"), ("modes", "5"), ("short", "21"), ("jumps", "8"),
)
CHOSEN = '[replay-ticket] ticket {0} "Ticket No. {0}" chosen, open for this run only'
RESULT = "[replay-ticket] the result of this race is not kept"


def race_line(ticket, race):
    return f'race {race} "Race {ticket}-{race}" on "Track {(3 * (ticket - 1) + race - 1) % 8}"'


OPEN = "    const Open open;\n    "
PAGE = "const std::uint32_t page = static_cast<std::uint32_t>(context->gpr[3]);\n    "
MUTANTS = (  # original, replacement, state and value that must fail, start of the CHECK or of the line on stderr
    ("value < 1 || ", "", "new", "0", "wrong value accepted"),
    ('"MS_REPLAY_TICKET", kLast', '"MS_REPLAY_TICKET", kLast + 1', "new", "22", "wrong value accepted"),
    ("std::from_chars(text, end, value).ptr != end || ", "(std::from_chars(text, end, value), false) || ", "new", "7x",
     "wrong value accepted"),
    ("std::from_chars(text, end, value).ptr != end || ",
     "(value = unsigned(int(std::strtoll(text, nullptr, 10))), false) || ", "new", "-4294967295", "wrong value accepted"),
    ("!organiser || ", "", "modes", "5", "page != pages.end()"),
    ("!settings || ", "", "modes", "5", "page != pages.end()"),
    ("vm_read32(organiser + kMode) != kFestival || ", "", "modes", "5", "call(motorstorm_first_ticket"),
    ("kFestival = 1;", "kFestival = 3;", "new", "7", "shown() == n && current() == ticket"),
    (" || vm_read32(settings + kPublicDemo) == 1", "", "modes", "5", "alike(FESTIVAL, demo_build)"),
    ("number() < count ?", "number() <= count ?", "short", "21", "alike(FESTIVAL, short_list)"),
    ("first + 4 * (number() - 1)", "first + 4 * number()", "new", "7", "!screen.sign"),
    ("        lend(ticket + kLocked, 0);\n", "", "new", "7", "!screen.sign"),
    ("lend(ticket + kOpen + race * kRaceBytes, 1);", ";", "new", "7", "screen.events[i] == (i < count"),
    ("race < kRaces; ++race", "race + 1 < kRaces; ++race", "new", "8", "screen.events[i] == (i < count"),
    ("kOpen = 0x4B", "kOpen = 0x4A", "new", "7", "screen.events[i] == (i < count"),
    ("vm_write8(place_[i], before_[i]);", ";", "new", "7", "all_tickets() == loaded"),
    ("vm_write8(place_[i], before_[i]);", "vm_write8(place_[i], i == 0);", "progress", "3", "all_tickets() == loaded"),
    ("    ~Open() {\n", "    ~Open() {\n        if (std::uncaught_exceptions()) return;\n", "jumps", "8", "all_tickets() == loaded"),
    ("context->gpr[3] = number() - 1;", "context->gpr[3] = number();", "progress", "7", "shown() == n && current() == ticket"),
    ("    if (starting) context->gpr[4] = number();\n", "", "new", "7", "shown() == n && current() == ticket"),
    ("    if (starting) context->gpr[4] = number();\n", "    context->gpr[4] = number();\n", "new", "7", "shown() == 0 && current() == ticket_at(0)"),
    ("context->gpr[4] = number();", "context->gpr[4] = number() - 1;", "new", "7", "shown() == n && current() == ticket"),
    (OPEN + "if (starting)", "    if (starting)", "new", "7", "!screen.sign"),
    (OPEN + PAGE + "const bool stays", "    " + PAGE + "const bool stays", "new", "7",
     "event(ACCEPT) == NOTHING && get(PAGE + STATE) == 9"),
    (OPEN + PAGE + "if (race_number()", "    " + PAGE + "if (race_number()", "progress", "7",
     "screen.events[i] == race_name(n, i)"),
    (OPEN + PAGE + "game_original_ticket_points", "    " + PAGE + "game_original_ticket_points", "progress", "21", "!screen.dark && screen.price.empty()"),
    (OPEN + PAGE + "const bool stays", "    { const Open open; }\n    " + PAGE + "const bool stays", "new", "7",
     "event(ACCEPT) == NOTHING && get(PAGE + STATE) == 9"),
    ("    starting = false;\n", "", "code", "7", "shown() == (n == 20 ? NONE : n + 1)"),
    ("if (!starting || shown == kCard) return;", "if (!starting) return;", "new", "7", "shown() == n && current() == ticket"),
    ("shown + 1", "shown", "new", "7", "log"),
    ("    if (chosen()) std::fprintf(stderr, \"[replay-ticket] the result of this race is not kept\\n\");\n"
     "    else game_original_race_result(context);", "    game_original_race_result(context);", "new", "7",
     "all_tickets() == loaded && get(ORGANISER + POINTS)"),
    ("    if (!chosen()) game_original_profile_save(context);", "    game_original_profile_save(context);", "new", "7",
     "writes == 1 && file == on_disk"),
    ("    if (!chosen()) game_original_profile_save(context);", "    if (!number()) game_original_profile_save(context);", "new", "7", "writes == 1"),
    ("    if (!number()) return 0;\n", "", "off", None, "page != pages.end()"),
    # The race.
    ('    if (starting && race_number() > vm_read32(ticket + kCount)) throw std::runtime_error("MS_REPLAY_RACE: the ticket has fewer races");\n', "",
     "race", "2/3", "wrong value accepted"),
    ("race_number() > vm_read32", "race_number() >= vm_read32", "race", "3/3", "exit 3"),
    ('"MS_REPLAY_RACE", kRaces', '"MS_REPLAY_RACE", kRaces + 1', "race", "4/5", "wrong value accepted"),
    ("!race_taken && ", "", "race", "3/2", "get(ORGANISER + RACE) == 0"),
    ("vm_read32(page + kShown) == number() - 1 && ", "", "race-code", "3/2", "get(ORGANISER + RACE) == 0"),
    (" && vm_read32(vm_read32(kOrganiser) + kRace) == 0", "", "race-code", "3/2", "shown() == n && !race_chosen()"),
    ("+ kRace, race_number() - 1);", "+ kRace, race_number());", "race", "3/2", "event(ACCEPT) == NOTHING && get(PAGE + STATE) == 9 && get(ORGANISER + RACE) == m"),
    ("        vm_write32(vm_read32(kOrganiser) + kRace, race_number() - 1);\n        race_taken = true;\n",
     "        race_taken = true;\n        game_original_ticket_races(context);\n        vm_write32(vm_read32(kOrganiser) + kRace, race_number() - 1);\n        return;\n",
     "race", "3/2", "screen.frame == m"),
    ("if (stays && vm_read32", "if (vm_read32", "race", "3/2", "log"),
    ("stays = chosen() && vm_read32", "stays = vm_read32", "off", None, "log"),
    ("kLeaves = 8,", "kLeaves = 10,", "race", "3/2", "log"),
    ("std::to_string(race + 1)", "std::to_string(race)", "race", "3/2", "log"),
)


def compiler():
    name = os.environ.get("MV_CLANG") or os.environ.get("CXX") or shutil.which("clang-cl" if os.name == "nt" else "c++")
    if not name:
        raise SystemExit("no C++ compiler: set MV_CLANG or CXX")
    return name, Path(name).name.lower() in {"cl", "cl.exe", "clang-cl", "clang-cl.exe"}


def run(command, folder):
    done = subprocess.run(command, cwd=folder, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if done.returncode:
        raise SystemExit(f"build failed\n{done.stdout}{done.stderr}")


def compile_file(source, folder, strict=True):
    name, windows = compiler()
    target = folder / (source.parent.name + "-" + source.stem + (".obj" if windows else ".o"))
    if windows:
        run([name, "/nologo", "/std:c++17", "/O1", "/EHsc", *(["/W4", "/WX"] if strict else ["/w"]), "/D_CRT_SECURE_NO_WARNINGS",
             f"/I{folder}", "/c", str(source), f"/Fo{target}"], folder)
    else:
        run([name, "-std=c++17", "-O1", *(["-Wall", "-Wextra", "-Werror"] if strict else ["-w"]), f"-I{folder}",
             "-c", str(source), "-o", str(target)], folder)
    return target


def link(objects, target):
    name, windows = compiler()
    run([name, *map(str, objects), *(["/nologo", f"/Fe:{target}"] if windows else ["-o", str(target)])], target.parent)
    return target


def play(target, state, value):
    environment = {key: text for key, text in os.environ.items() if key not in (SWITCH, RACE)}
    if value is not None:
        environment[SWITCH], slash, race = value.partition("/")
        if slash:
            environment[RACE] = race
    return subprocess.run([str(target), state], env=environment, capture_output=True, text=True, encoding="utf-8", errors="replace",
                          timeout=120)


def problem(target, state, value):
    """What is wrong with this run: '' or the first failed CHECK, 'wrong value accepted' or 'log'."""
    done = play(target, state, value)
    if value in WRONG:
        lines = [f"{RACE}: the ticket has fewer races"] if value in ("1/2", "2/3") else [f"{RACE} must be 1 to 4"] if "/" in value else [f"{SWITCH} must be 1 to 21"]
        refused = done.returncode == 3 and done.stderr.splitlines() == lines
        return "" if refused else "wrong value accepted"
    failed = re.search(r"^FAIL line \d+: (.+)$", done.stderr, re.M)
    if failed:
        return failed[1]
    if done.returncode or "replay ticket: passed" not in done.stdout:
        return f"exit {done.returncode}: {done.stdout}{done.stderr}"
    lines = [line for line in done.stderr.splitlines() if line]
    # One line names the ticket, however often the page opens. Each race has one at its start and one at its end.
    ticket, race = (int(number) for number in ((value or "0") + "/0").split("/")[:2])
    chosen, starts = CHOSEN.format(ticket), "[replay-ticket] ticket {}, {} starts"
    first, second = starts.format(ticket, race_line(ticket, 1 + (ticket - 1) % 4)), starts.format(3, race_line(3, 1))
    wanted = {"new": [chosen, first, RESULT, second, RESULT], "progress": [chosen, first, RESULT, second, RESULT],
              "code": [chosen], "jumps": [chosen] * 4}.get(state, [])
    if state.startswith("race"):
        wanted = [chosen, f"[replay-ticket] {race_line(ticket, race)} selected", starts.format(ticket, race_line(ticket, race)), RESULT]
    return "" if lines == wanted else "log"


def check_places():
    text = MODULE.read_text(encoding="utf-8")
    for contract in binding.REPLAY_TICKET:
        if f"void {contract.native}(ppu_context* context) {{" not in text or f"void {contract.original}(ppu_context*);" not in text:
            raise SystemExit(f"{MODULE.name}: {contract.symbol} is not connected")
    if len(re.findall(r"^void motorstorm_\w+\(", text, re.M)) != len(binding.REPLAY_TICKET):
        raise SystemExit("a function of the module has no binding")
    if (ROOT / "src/motorstorm/native_world.cmake").read_text(encoding="utf-8").count(f"/{MODULE.name}") != 1:
        raise SystemExit("the module is not in the build")
    # The number means the same in the module, in the launcher and in the table of the guide.
    last = int(re.search(r"kLast = (\d+);", text)[1])
    launcher = (ROOT / "scripts/run.py").read_text(encoding="utf-8")
    if f"not 1<=args.replay_ticket<={last}" not in launcher:
        raise SystemExit("scripts/run.py accepts other tickets")
    guide = (ROOT / "docs/OPERATIONS.md").read_text(encoding="utf-8")
    section = guide.split("### Start on a chosen ticket", 1)[1].split("\n### ", 1)[0]
    rows = re.findall(r"^\| (\d+) \| ([^|]+) \| ([^|]+) \|$", section, re.M)
    if [int(number) for number, _, _ in rows] != list(range(1, last + 1)) or len({name for _, name, _ in rows}) != last:
        raise SystemExit(f"docs/OPERATIONS.md does not list the {last} tickets")
    counts = tuple(tracks.count(",") + 1 for _, _, tracks in rows)
    if f"TICKET_RACES=({','.join(map(str, counts))})" not in launcher:
        raise SystemExit("scripts/run.py has another number of races on a ticket than docs/OPERATIONS.md")
    print(f"{len(binding.REPLAY_TICKET)} functions connected, {last} tickets in the guide")


def main():
    check_places()
    text = MODULE.read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="replay-ticket-") as folder:
        folder = Path(folder)
        (folder / "ppu_recomp.h").write_text(HEADER, encoding="utf-8", newline="\n")
        fixture = compile_file(FIXTURE, folder)
        good = link([fixture, compile_file(MODULE, folder)], folder / "good.exe")
        for state, value in (*CASES, *(("new", value) for value in WRONG)):
            wrong = problem(good, state, value)
            if wrong:
                raise SystemExit(f"{state} with {SWITCH}={value}: {wrong}")
        print(f"{len(CASES)} games passed, {len(WRONG)} wrong values refused")
        for number, (old, new, state, value, expected) in enumerate(MUTANTS):
            if text.count(old) != 1:
                raise SystemExit(f"mutant {number}: {old!r} occurs {text.count(old)} times")
            source = folder / f"mutant{number}.cpp"
            source.write_text(text.replace(old, new), encoding="utf-8", newline="\n")
            mutant = link([fixture, compile_file(source, folder, strict=False)], folder / f"mutant{number}.exe")
            found = problem(mutant, state, value)
            if not found.startswith(expected):
                raise SystemExit(f"mutant {number}, {old!r} -> {new!r}: expected {expected!r}, found {found!r}")
        print(f"{len(MUTANTS)} mutants fail")
    return 0


if __name__ == "__main__":
    sys.exit(main())
