"""Check the log of the race camera (MS_CAMERA_LOG, src/motorstorm/camera_log.h) and its report

The two camera hooks run on an authored race: each line, the updates without a line, and the switch off.
scripts/analysis/camera_report.py reads authored rides whose numbers are known. Changed copies of the log and
of the report must fail. No game runs and no game file is read.

Run: python scripts/check_camera_log.py
"""

import importlib.util
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import race_clock_check as clock  # noqa: E402

FILES = ("camera_follow.cpp", "camera_log.h", "race_clock.h")
REPORT = ROOT / "scripts/analysis/camera_report.py"
SPOT = "p=1234.5000,234.5000,-765.5000 v=20.000,21.000,22.000 c={},7.0625,14.1250 f=0.00000,0.12500,-1.00000"
LINES = (  # number, view, step, first number of the place of the camera
    (1, "vehicle", 33333, "-10.2500"), (2, "fixed", 4294967301, "-10.0000"), (3, "vehicle", 4294967301, "-9.5000"),
    (4, "vehicle", 4294967301, "-9.2500"), (13, "vehicle", 4294967301, "-7.0000"))
LOG_MUTANTS = (  # file, original, replacement
    ("camera_follow.cpp", 'camera_log::around("vehicle", static_cast<std::uint32_t>(context->gpr[4])', 'camera_log::around("vehicle", static_cast<std::uint32_t>(context->gpr[5])'),
    ("camera_follow.cpp", 'camera_log::around("fixed", static_cast<std::uint32_t>(context->gpr[5])', 'camera_log::around("fixed", static_cast<std::uint32_t>(context->gpr[4])'),
    ("camera_log.h", "    if (!enabled()) return update();\n", ""),
    ("camera_log.h", "    if (depth != 1) return;\n", ""),
    ("camera_log.h", "~Level() { --depth; }", "~Level() {}"),
    ("camera_log.h", "    ++count;\n    const std::uint32_t camera = vm_read32(kCamera), body = vehicle_body(id), step = race_clock::step_address();\n    if (!camera || !body || !step) return;\n",
     "    const std::uint32_t camera = vm_read32(kCamera), body = vehicle_body(id), step = race_clock::step_address();\n    if (!camera || !body || !step) return;\n    ++count;\n"),
    ("camera_log.h", "if (!camera || !body || !step) return;", "if (!body || !step) return;"),
    ("camera_log.h", "if (!camera || !body || !step) return;", "if (!camera || !step) return;"),
    ("camera_log.h", "if (!camera || !body || !step) return;", "if (!camera || !body) return;"),
    ("camera_log.h", "slot >= kSlots || !system", "slot > kSlots || !system"),
    ("camera_log.h", "slot >= kSlots || !system", "slot >= kSlots"),
    ("camera_log.h", "vm_read8(entry + kActive) && ", ""),
    ("camera_log.h", " && vm_read32(entry + kId) == id", ""),
    ("camera_log.h", "kSlotBytes = 0x58;", "kSlotBytes = 0x60;"),
    ("camera_log.h", "kBody = 0x0C,", "kBody = 0x08,"),
    ("camera_log.h", "kSpeed = 0x10, kPlace = 0x20;", "kSpeed = 0x20, kPlace = 0x10;"),
    ("camera_log.h", "kDirection = 0x30, kEye = 0x40;", "kDirection = 0x40, kEye = 0x30;"),
    ("camera_log.h", "vm_read64(step)", "vm_read32(step + 4)"),
    ("camera_log.h", "std::chrono::steady_clock::now() - start)", "std::chrono::steady_clock::now().time_since_epoch())"),
    ("camera_log.h", "    ++count;\n", "    static std::uint64_t count = 0;\n    ++count;\n"),   # one count for each view
    ("camera_log.h", "    struct Level {\n", "    static thread_local unsigned depth = 0;\n    struct Level {\n"),
)
REPORT_MUTANTS = (  # original, replacement
    ("if run and (update[0] != run[-1][0] + 1 or update[1:3] != run[-1][1:3]):", "if run and update[1:3] != run[-1][1:3]:"),
    ("if run and (update[0] != run[-1][0] + 1 or update[1:3] != run[-1][1:3]):", "if run and update[0] != run[-1][0] + 1:"),
    ("[a - b for a, b in zip(place, camera)]", "camera"),
    ("(last + following) / 2 for last, now", "last for last, now"),
    ("if pace <= speed or ", "if "),
    ("SHORTEST < update[4] < LONGEST", "SHORTEST < update[4]"),
    ("SHORTEST < update[4] < LONGEST", "update[4] < LONGEST"),
    ("            if max(length(change[k]) for k in (i - 1, i, i + 1)) >= CUT:\n                continue\n", ""),
    ("ways.append((extra * pace,", "ways.append((abs(extra) * pace,"),
    ("math.sqrt(sum(jumps) / len(jumps))", "sum(jumps) / len(jumps)"),
    ("if args.window[0] <= update[3] < args.window[1]", "if args.window[0] <= update[3]"),
    ("chosen = [update for update in updates if update[1] == view]", "chosen = updates"),
    ("if len(ways) >= LEAST else None", "if ways else None"),
)


def build(folder, texts, strict=True):
    name, windows = clock.compiler()
    folder.mkdir()
    shutil.copyfile(clock.FIXTURES / "race_clock_api.h", folder / "ppu_recomp.h")
    shutil.copyfile(clock.FIXTURES / "camera_log.cpp", folder / "fixture.cpp")
    for file, text in texts.items():
        (folder / file).write_text(text, encoding="utf-8", newline="\n")
    target, files = folder / "fixture.exe", [str(folder / "fixture.cpp"), str(folder / "camera_follow.cpp")]
    if windows:
        command = [name, "/nologo", "/std:c++17", "/O1", "/EHsc", *(["/W4", "/WX"] if strict else ["/w"]), "/D_CRT_SECURE_NO_WARNINGS",
                   f"/I{folder}", *files, f"/Fo{folder}{os.sep}", f"/Fe:{target}"]
    else:
        command = [name, "-std=c++17", "-O1", *(["-Wall", "-Wextra", "-Werror"] if strict else ["-w"]), f"-I{folder}", *files, "-o", str(target)]
    built = subprocess.run(command, cwd=folder, capture_output=True, text=True)
    if built.returncode:
        raise SystemExit(f"build failed\n{built.stdout}{built.stderr}")
    return target


def log(target, value, follow=None):
    """The lines of a run without the clock, or None when the run fails."""
    env = {key: text for key, text in os.environ.items() if key not in ("MS_CAMERA_LOG", "MS_CAMERA_FOLLOW_TIME", "MS_FRAME_TIME_LOG")}
    for key, text in (("MS_CAMERA_LOG", value), ("MS_CAMERA_FOLLOW_TIME", follow)):
        if text is not None:
            env[key] = text
    run = subprocess.run([str(target)], env=env, capture_output=True, text=True, timeout=120)
    if run.returncode or "camera log: passed" not in run.stdout:
        return None
    lines, clocks = [], []
    for line in run.stderr.splitlines():
        found = re.fullmatch(r"(\[camera\] n=\d+ view=\w+ id=[0-9A-F]{8}) us=(\d+) (t1=.*)", line)
        if not found:
            return None
        lines.append(f"{found[1]} {found[3]}")
        clocks.append(int(found[2]))
    # The clock starts with the first line, and the run takes less than a minute.
    return lines if clocks == sorted(clocks) and (not clocks or clocks[0] < 1000000 and clocks[-1] < 60000000) else None


def check_log(folder):
    texts = {name: (clock.SOURCES / name).read_text(encoding="utf-8") for name in FILES}
    wanted = [f"[camera] n={n} view={view} id=00F0C102 t1={step} {SPOT.format(eye)}" for n, view, step, eye in LINES]
    good = build(folder / "good", texts)
    for value, follow, lines in (("1", None, wanted), ("1", "1", wanted), (None, None, []), ("0", "1", [])):
        got = log(good, value, follow)
        if got != lines:
            raise SystemExit(f"MS_CAMERA_LOG={value}: unexpected lines\n" + "\n".join(got or ["the run failed"]))
    if log(good, "2") is not None:
        raise SystemExit("MS_CAMERA_LOG=2 was accepted")
    for number, (file, old, new) in enumerate(LOG_MUTANTS):
        if texts[file].count(old) != 1:
            raise SystemExit(f"log mutant {number}: {old!r} occurs {texts[file].count(old)} times")
        changed = build(folder / f"mutant{number}", {**texts, file: texts[file].replace(old, new)}, strict=False)
        if log(changed, "1") == wanted and log(changed, None) == []:
            raise SystemExit(f"log mutant {number} passed: {old!r}")
    print(f"camera log: lines, updates without a line, switch; {len(LOG_MUTANTS)} mutants fail")


STEPS = [8000, 8300, 9900, 7100, 8000, 12400, 6100, 8800, 7700]   # microseconds, uneven


def ride(steps, camera, start=1, view="vehicle", vehicle="00F0C102", speed=30.0, begin=0):
    """Lines of a ride along one axis. camera(place of the vehicle, seconds so far, number) gives the place of the camera."""
    lines, place, time = [], 100.0, 0.0
    for i, step in enumerate(steps):
        place += speed * step * 1e-6
        time += step * 1e-6
        lines.append(f"[camera] n={start + i} view={view} id={vehicle} us={begin + round(time * 1e6)} t1={step} "
                     f"p=0.0000,1.0000,{place:.4f} v=0.000,0.000,{speed:.3f} c=0.0000,3.0000,{camera(place, time, i):.4f} f=0.00000,0.00000,1.00000")
    return lines


def jump_of(steps, speed):
    """Root mean square in millimetres of the jumps of a vehicle whose camera takes the same step each time."""
    extra = [now - (last + following) / 2 for last, now, following in zip(steps, steps[1:], steps[2:])][1:]   # the first update has no change
    return 1e-3 * speed * math.sqrt(sum(value * value for value in extra) / len(extra))


def check_report(module, folder):
    def results(lines, *arguments):
        path = folder / "native.err"
        path.write_text("\r\n".join(lines) + "\r\n", encoding="utf-8", newline="")
        spec = importlib.util.spec_from_file_location("camera_report", module)
        report = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(report)
        kept, sys.argv, sys.stdout = (sys.argv, sys.stdout), ["camera_report.py", str(path), "--json", *arguments], open(folder / "out.json", "w", encoding="utf-8")
        try:
            report.main()
        finally:
            sys.stdout.close()
            sys.argv, sys.stdout = kept
        return json.loads((folder / "out.json").read_text(encoding="utf-8"))

    def near(value, wanted, slack):
        return value is not None and abs(value - wanted) <= slack

    steps = STEPS * 40
    mean = sum(steps) / len(steps) * 1e-6
    follows, even = lambda place, time, i: place - 6.0, lambda place, time, i: 94.0 + 30.0 * mean * (i + 1)
    # A camera that takes the time of the race, and one that takes the same step each time.
    one, = results(ride(steps, follows))
    two, = results(ride(steps, even))
    if not (one["updates"] == len(steps) - 3 and one["jump_mm"] < 0.2 and near(one["follow"], 0, 0.01) and near(one["distance_m"]["median"], math.hypot(6, 2), 0.001)):
        return f"a camera that follows: {one}"
    if not (near(one["step_ms"]["median"], 8.0, 0.01) and near(one["step_ms"]["p10"], 6.1, 0.01) and near(one["step_ms"]["p90"], 12.4, 0.01)):
        return f"steps: {one}"
    if not (near(two["follow"], 1, 0.01) and near(two["jump_mm"], jump_of(steps, 30.0), 0.2)):
        return f"a camera with even steps: {two}, wanted {jump_of(steps, 30.0):.2f} mm"
    # The same ride with things that count for nothing: a slow vehicle, long steps, a pause, a cut, a missing line, another
    # view, and text of another thread in a line.
    lines = ride(steps, follows)
    lines += ride([8000] * 200, lambda place, time, i: 40.0 + i % 2 * 0.2, start=1000, speed=5.0)
    lines += ride(([60000] + [8000] * 3) * 50, lambda place, time, i: place - 6.0 - (i % 4 == 0) * 0.5, start=2000)[:-1]
    lines += ride([0] * 200, lambda place, time, i: place - 6.0 - i % 2 * 0.2, start=2500)
    lines += ride([8000] * 60, lambda place, time, i: place - 6.0 - 40.0 * (i >= 30), start=3000)
    broken = ride(steps, follows, start=4000)
    for i in range(20, 340, 10):
        broken[i] = broken[i].replace(" v=", " [FPS] v=") if i % 20 else broken[i][:60]
        broken[i + 1:] = [re.sub(r" c=0\.0000,3\.0000,([\d.]+)", lambda m: f" c=0.0000,3.0000,{float(m[1]) + 0.3:.4f}", line) for line in broken[i + 1:]]
    lines += broken
    lines += ride(steps, even, start=5000, view="fixed")
    results_all = results(lines)
    if [entry["view"] for entry in results_all] != ["fixed", "vehicle"]:
        return "two views give two results"
    fixed, vehicle = results_all
    if not (vehicle["jump_mm"] < 0.2 and near(fixed["jump_mm"], two["jump_mm"], 0.01) and near(fixed["follow"], 1, 0.01)):
        return f"updates that count for nothing: {vehicle} {fixed}"
    mixed = ride(steps, follows) + ride(steps, lambda place, time, i: place - 6.9, start=len(steps) + 1, vehicle="00F0C103")
    both, = results(mixed)
    if not (both["jump_mm"] < 0.2 and both["updates"] == 2 * (len(steps) - 3)):
        return f"another vehicle: {both}"
    # A window, even steps, too few updates and a log without a line.
    part, = results(ride(steps, follows) + ride(steps, even, start=1000, begin=50000000), "--window", "0", "50")
    if not (part["jump_mm"] < 0.2 and part["lines"] == len(steps)):
        return f"window: {part}"
    if results(ride([8000] * 300 + STEPS, follows))[0]["follow"] is not None:
        return "even steps have no answer for `follow`"
    if "jump_mm" in results(ride([8000] * 80, follows))[0]:
        return "80 updates are too few"
    try:
        results(["[FPS] t=1"])
        return "a log without a line was accepted"
    except SystemExit:
        return ""


def main():
    launcher = (ROOT / "scripts/run.py").read_text(encoding="utf-8")
    for part in ("'--camera-log',choices=('0','1'),default='0'", "env.pop('MS_CAMERA_LOG',None)", "if args.camera_log=='1':env['MS_CAMERA_LOG']=args.camera_log",
                 "record['environment']['MS_CAMERA_LOG']=env['MS_CAMERA_LOG']"):
        if launcher.count(part) != 1:
            raise SystemExit(f"scripts/run.py: {part!r} is missing")
    with tempfile.TemporaryDirectory(prefix="camera-log-") as folder:
        folder = Path(folder)
        check_log(folder)
        problem = check_report(REPORT, folder)
        if problem:
            raise SystemExit(f"camera report: {problem}")
        text = REPORT.read_text(encoding="utf-8")
        for number, (old, new) in enumerate(REPORT_MUTANTS):
            if text.count(old) != 1:
                raise SystemExit(f"report mutant {number}: {old!r} occurs {text.count(old)} times")
            changed = folder / f"report{number}.py"
            changed.write_text(text.replace(old, new), encoding="utf-8", newline="\n")
            if not check_report(changed, folder):
                raise SystemExit(f"report mutant {number} passed: {old!r}")
        (folder / "native.err").write_text("[FPS] t=1\n", encoding="utf-8")
        shown = subprocess.run([sys.executable, str(REPORT), str(folder / "native.err")], capture_output=True, text=True, timeout=120)
        if shown.returncode == 0 or "--camera-log 1" not in shown.stderr:
            raise SystemExit(f"the report of a log without a line: {shown.stdout}{shown.stderr}")
        (folder / "native.err").write_text("\n".join(ride(STEPS * 40, lambda place, time, i: place - 6.0)) + "\n", encoding="utf-8")
        shown = subprocess.run([sys.executable, str(REPORT), str(folder / "native.err")], capture_output=True, text=True, timeout=120)
        if shown.returncode or "view vehicle, 360 lines, 357 updates above 12 m/s" not in shown.stdout or "distance 6.32 m" not in shown.stdout:
            raise SystemExit(f"the text of the report: {shown.stdout}{shown.stderr}")
        print(f"camera report: authored rides; {len(REPORT_MUTANTS)} mutants fail")
    return 0


if __name__ == "__main__":
    sys.exit(main())
