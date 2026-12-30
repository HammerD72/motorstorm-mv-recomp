"""Check the short waits on Wine (vendor/ps3recomp/runtime/platform/host_wait.h)

On Wine a short wait uses a plain timeout in place of a timer object. The header and two of its callers run with
functions of ntdll.dll that the fixture gives them: on Wine, on Windows, with a function missing, with
PS3_HOST_TIMEOUT=0. The time of each wait must be the same on both ways, and only one of them is used. On Windows
the header runs with the real functions too, and a wait must not end early. The two other callers are compared as
text. Broken copies must fail. On Linux the header gives 0 and the callers do what they did.

Run: python scripts/check_host_wait.py
"""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from check_rsx_submit_draws import function  # noqa: E402

PLATFORM = ROOT / "vendor/ps3recomp/runtime/platform"
HEADER = PLATFORM / "host_wait.h"
TIMER = ROOT / "vendor/ps3recomp/runtime/syscalls/sys_timer.c"
GCM = ROOT / "vendor/ps3recomp/libs/video/cellGcmSys.c"
SPURS = ROOT / "vendor/ps3recomp/libs/spurs/cellSpurs.c"
JOBS = ROOT / "src/motorstorm/job_wait_adapter.cpp"
SWITCH = "PS3_HOST_TIMEOUT"
LINE = "[host-wait] Wine: the short waits use plain timeouts"
# host, value of the switch
CASES = (*((host, value) for host in ("wine", "windows", "no-wait", "no-delay") for value in (None, "0", "1", "")), ("real", None))
MUTANTS = (  # original, replacement, the case that must fail
    ('GetProcAddress(nt, "wine_get_version") ? 1 : 2', "1 ? 1 : 2", ("windows", None)),
    ("!off && ", "", ("wine", "0")),
    ("s_ps3_host_wait.wait && ", "", ("no-wait", None)),
    ("s_ps3_host_wait.delay && ", "", ("no-delay", None)),
    ("        InterlockedExchange(&s_ps3_host_wait.state, state);", "        ;", ("windows", None)),
    ("    s_ps3_host_wait.delay(FALSE, &relative);", "    s_ps3_host_wait.delay(TRUE, &relative);", ("wine", None)),
    ("return s_ps3_host_wait.wait(object, FALSE, &relative) == 0;", "return s_ps3_host_wait.wait(object, FALSE, &relative) >= 0;", ("wine", None)),
    ("ps3_host_sleep(usec * 10);", "ps3_host_sleep(usec);", ("wine", None)),
    ("ps3_host_sleep(10000); return;", "ps3_host_sleep(10000);", ("wine", None)),
    ("        ps3_host_sleep(usec * 10);\n        return 1;", "        ps3_host_sleep(usec * 10);\n        return 0;", ("wine", None)),
)


def compiler():
    name = os.environ.get("MV_CLANG") or os.environ.get("CC") or shutil.which("clang-cl" if os.name == "nt" else "cc")
    if not name:
        raise SystemExit("no C compiler: set MV_CLANG or CC")
    return name, Path(name).name.lower() in {"cl", "cl.exe", "clang-cl", "clang-cl.exe"}


def read(path):
    return path.read_text(encoding="utf-8").replace("\r\n", "\n")


def build(folder, header, callers, strict=True):
    name, windows = compiler()
    folder.mkdir()
    (folder / "host_wait.h").write_text(header, encoding="utf-8", newline="\n")
    text = read(ROOT / "scripts/fixtures/host_wait.c.in")
    if text.count("@CALLERS@") != 1:
        raise SystemExit("the mark of the callers is not in the fixture")
    (folder / "host_wait.c").write_text(text.replace("@CALLERS@", callers), encoding="utf-8", newline="\n")
    target = folder / ("host_wait.exe" if os.name == "nt" else "host_wait")
    if windows:
        command = [name, "/nologo", "/std:c17", "/O2", *(["/W3", "/WX"] if strict else ["/w"]), f"/I{folder}", str(folder / "host_wait.c"), f"/Fo{folder}{os.sep}", f"/Fe:{target}"]
    else:
        command = [name, "-std=c11", "-D_GNU_SOURCE", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread", f"-I{folder}", "-isystem", str(PLATFORM),
                   str(folder / "host_wait.c"), str(PLATFORM / "win32_compat.c"), "-o", str(target)]
    done = subprocess.run(command, cwd=folder, capture_output=True, text=True, errors="replace")
    if done.returncode:
        raise SystemExit(f"build failed\n{done.stdout}{done.stderr}")
    return target


def problem(target, host, value):
    environment = {key: text for key, text in os.environ.items() if key != SWITCH}
    if value is not None:
        environment[SWITCH] = value
    done = subprocess.run([str(target), host], env=environment, capture_output=True, text=True, timeout=60)
    if done.returncode or "host wait: passed" not in done.stdout:
        return done.stdout + done.stderr or f"exit {done.returncode}"
    told = done.stderr.count(LINE)
    return "" if told == int(os.name == "nt" and host == "wine" and value != "0") else f"{told} lines in the log"


def check_places():
    """The callers that wait for an object: a plain timeout for the same object and the same time, or the timer as before."""
    for path, parts in ((SPURS, ("const int plain = ps3_host_timeouts();", "const int armed = plain || spurs_poll_arm(si->poll_timer, next_poll);",
                                 "if (plain) wait_res = ps3_host_wait_for(si->kick_event, next_poll - now) ? WAIT_OBJECT_0 + 1 : WAIT_OBJECT_0;",
                                 "else wait_res = armed ? WaitForMultipleObjects(2, waits, FALSE, SPURS_KERNEL_POLL_MS) : WAIT_FAILED;")),
                        (JOBS, ("ps3_host_wait_for(marker_wake_event, static_cast<std::uint64_t>(-due.QuadPart));", "if (!SetWaitableTimer(timer, &due,",
                                "if (ps3_host_timeouts()) { ps3_host_sleep(1000); return; }", "due.QuadPart = -1000; // Relative 100 microseconds.",
                                "if (!SetWaitableTimer(timer.handle, &due,"))):
        text, at = read(path), 0
        for part in parts:
            at = text.find(part, at)
            if at < 0:
                raise SystemExit(f"{path.name}: {part} is missing or in another order")


def main():
    check_places()
    header = read(HEADER)
    callers = function(read(TIMER), "static int lv2_wait_timer_usec(") + "\n" + function(read(GCM), "static void gcm_sleep1_precise(void)") + "\n"
    with tempfile.TemporaryDirectory(prefix="host-wait-", ignore_cleanup_errors=True) as folder:
        folder = Path(folder)
        good = build(folder / "good", header, callers)
        for host, value in CASES if os.name == "nt" else (("linux", None),):
            wrong = problem(good, host, value)
            if wrong:
                raise SystemExit(f"{host} with {SWITCH}={value}: {wrong}")
        print(f"{len(CASES) if os.name == 'nt' else 1} cases passed")
        if os.name != "nt":
            return 0
        for number, (old, new, case) in enumerate(MUTANTS):
            if header.count(old) + callers.count(old) != 1:
                raise SystemExit(f"mutant {number}: {old!r} occurs {header.count(old) + callers.count(old)} times")
            if not problem(build(folder / f"mutant{number}", header.replace(old, new), callers.replace(old, new), strict=False), *case):
                raise SystemExit(f"mutant {number} passed: {old!r} -> {new!r}")
        print(f"{len(MUTANTS)} mutants fail")
    return 0


if __name__ == "__main__":
    sys.exit(main())
