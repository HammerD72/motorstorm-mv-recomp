"""Check the thread that writes the log (LOG_THREAD, src/log_thread.h)

A process with four threads prints to stderr and stdout. Both are files, as under scripts/run.py. It ends in
each way that the game ends: main() returns, exit(), abort(), an exception that nobody handles, and the end after
the window closed. With and without the switch the files must hold the same lines, those of a thread in their
order, and the process must end with the same code. A log that is longer than the pipe must be complete too. While
the process runs, its lines must reach the file by themselves. All of it must hold with a slow disk. On Windows the process counts its writes: with
the switch it makes fewer than one for 50 of those without.

Broken copies of the header must fail. On Linux both functions of the header are empty, and the lines stay equal.

Run: python scripts/check_log_thread.py
"""

import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "src/log_thread.h"
FIXTURE = ROOT / "scripts/fixtures/log_thread.cpp"
SWITCH = "LOG_THREAD"
STARTED = "[log] LOG_THREAD=1: a thread writes 2 streams"
ENDINGS = ("return", "exit", "abort", "fault", "stop")
FEW, MANY = 300, 15000   # lines of each thread; many are more than the pipe holds
# A slow disk: lines that nobody waits for are lost then. The header must pass with it, and the mutants have it.
SLOW = ("        for (DWORD at = 0, put = 0;", "        Sleep(40);\n        for (DWORD at = 0, put = 0;")
MUTANTS = (  # original, replacement, the ending that must fail
    ('if (!value || std::strcmp(value, "1") != 0) return;', "if (!value) return;", "values"),
    ("    std::atexit(log_thread_stop);\n", "", "return"),
    ("    std::signal(SIGABRT, [](int) { log_thread_stop(); });\n", "", "abort"),
    ("    log_thread_filter = SetUnhandledExceptionFilter(log_thread_crash);\n", "", "fault"),
    ("        Sleep(20);\n        std::fflush(stderr);\n        std::fflush(stdout);\n", "        Sleep(20);\n", "live"),
    ("        std::setvbuf(files[i], nullptr, _IONBF, 0);   /* a line after this is in the file at once */\n", "", "stop"),
    ("        if (stream.thread) WaitForSingleObject(stream.thread, 2000);\n", "        (void)stream;\n", "many"),
    ("mode == -1 ? _O_TEXT : mode", "_O_BINARY", "return"),
    ("std::setvbuf(files[i], nullptr, _IOFBF, 1u << 16);", ";", "writes"),
)


def compiler():
    name = os.environ.get("MV_CLANG") or os.environ.get("CXX") or shutil.which("clang-cl" if os.name == "nt" else "c++")
    if not name:
        raise SystemExit("no C++ compiler: set MV_CLANG or CXX")
    return name, Path(name).name.lower() in {"cl", "cl.exe", "clang-cl", "clang-cl.exe"}


def build(folder, header, strict=True):
    name, windows = compiler()
    folder.mkdir()
    (folder / "log_thread.h").write_text(header, encoding="utf-8", newline="\n")
    target = folder / ("log.exe" if os.name == "nt" else "log")
    if windows:
        command = [name, "/nologo", "/std:c++17", "/O2", "/EHsc", *(["/W4", "/WX"] if strict else ["/w"]), "/D_CRT_SECURE_NO_WARNINGS",
                   "/D_CRT_NONSTDC_NO_DEPRECATE", f"/I{folder}", str(FIXTURE), f"/Fo{folder}{os.sep}", f"/Fe:{target}"]
    else:
        command = [name, "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread", f"-I{folder}", str(FIXTURE), "-o", str(target)]
    done = subprocess.run(command, cwd=folder, capture_output=True, text=True, errors="replace")
    if done.returncode:
        raise SystemExit(f"build failed\n{done.stdout}{done.stderr}")
    return target


def environment(value):
    result = {key: text for key, text in os.environ.items() if key != SWITCH}
    if value is not None:
        result[SWITCH] = value
    return result


def play(target, value, ending, lines):
    """The code of the process, and the bytes of its two files."""
    paths = [target.parent / name for name in ("err.txt", "out.txt")]
    with open(paths[0], "wb") as err, open(paths[1], "wb") as out:
        done = subprocess.run([str(target), ending, str(lines)], stdout=out, stderr=err, env=environment(value), timeout=120)
    return done.returncode, paths[0].read_bytes(), paths[1].read_bytes()


def split(text):
    """The lines of each thread in their order, the other lines, and the number of writes."""
    threads, others, writes = {}, [], None
    for line in text.split(b"\n"):
        spoken = re.match(rb"[\[<](\d)[\]>] line", line)
        count = re.match(rb"writes (\d+)", line)
        if spoken:
            threads.setdefault(spoken[1], []).append(line)
        elif count:
            writes = int(count[1])
        elif line.strip() != STARTED.encode():
            others.append(line)
    return threads, others, writes


def differs(target, value, ending, lines, reference=None):
    """'' when the run with the switch leaves what the run without it leaves."""
    expected = reference or play(target, None, ending, lines)
    code, err, out = play(target, value, ending, lines)
    if code != expected[0]:
        return f"{ending}: the process ended with {code}, not {expected[0]}"
    on = os.name == "nt" and value == "1"
    if err.count(STARTED.encode()) != int(on):
        return f"{ending}: {SWITCH}={value} {'does not start' if on else 'starts'} the thread"
    for name, got, want in (("stderr", err, expected[1]), ("stdout", out, expected[2])):
        if split(got)[:2] != split(want)[:2]:
            return f"{ending}: other lines on {name}"
    return ""


def live(target):
    """The lines of a process that still runs reach the file."""
    path = target.parent / "live.txt"
    with open(path, "wb") as err, subprocess.Popen([str(target), "wait", "20"], stdout=subprocess.DEVNULL, stderr=err, env=environment("1")) as process:
        found, end = False, time.monotonic() + 3   # the process sleeps for 4 seconds after its last line
        while time.monotonic() < end and not found:
            time.sleep(0.05)
            found = b"the last line" in path.read_bytes()
        process.wait(30)
    return "" if found else "the lines stay in the buffer"


def problem(target, only=None):
    """What is wrong with this header: '' or a text. `only`: one of the parts."""
    parts = (*ENDINGS, "values", "many", "live", "writes") if only is None else (only,)
    for part in parts:
        wrong = ""
        if part in ENDINGS:
            wrong = differs(target, "1", part, FEW)
        elif part == "values":
            wrong = next(filter(None, (differs(target, value, "return", 20) for value in ("0", "2", "", "10"))), "")
        elif part == "many" and os.name == "nt":
            code, err, out = play(target, "1", "stop", MANY)
            threads, others, _ = split(err)
            if [len(lines) for lines in threads.values()] != [MANY] * 4 or b"after the stop" not in others[-2] or code != 7:
                wrong = "a long log is not complete"
        elif part == "live":
            wrong = live(target)
        elif part == "writes" and os.name == "nt":
            off, on = (split(play(target, value, "return", FEW)[1])[2] for value in (None, "1"))
            if on * 50 >= off:
                wrong = f"{on} writes with the switch, {off} without"
            elif only is None:
                print(f"{off} writes without the switch, {on} with it")
        if wrong:
            return wrong
    return ""


def check_places():
    main = (ROOT / "src/main.cpp").read_text(encoding="utf-8").replace("\r\n", "\n")
    for text, before in (("    motorstorm::log_thread_start();\n", '    printf("=== ps3recomp game runner ===\\n");'),
                         ("    motorstorm::log_thread_stop();\n", "    TerminateProcess(GetCurrentProcess(), 0);")):
        if main.count(text) != 1 or main.count(before) != 1 or main.index(text) > main.index(before):
            raise SystemExit(f"src/main.cpp: {text.strip()} is not where it has to be")
    if main.index("setvbuf(stdout, NULL, _IONBF, 0);") > main.index("motorstorm::log_thread_start();"):
        raise SystemExit("src/main.cpp takes the buffer of the thread away")


def main():
    check_places()
    if os.name == "nt":
        import ctypes
        ctypes.windll.kernel32.SetErrorMode(0x0003)   # no window for the fault, also in the processes started here
    text = HEADER.read_text(encoding="utf-8").replace("\r\n", "\n")
    with tempfile.TemporaryDirectory(prefix="log-thread-", ignore_cleanup_errors=True) as folder:
        folder = Path(folder)
        wrong = problem(build(folder / "good", text))
        if wrong:
            raise SystemExit(wrong)
        print(f"{len(ENDINGS)} endings, other values, a long log and a live one: passed")
        if os.name != "nt":
            return 0
        if text.count(SLOW[0]) != 1:
            raise SystemExit("the place for the slow disk is not in the header")
        for part in (*ENDINGS, "many"):
            wrong = problem(build(folder / f"slow-{part}", text.replace(*SLOW)), part)
            if wrong:
                raise SystemExit(f"with a slow disk: {wrong}")
        print("a slow disk loses no line")
        for number, (old, new, part) in enumerate(MUTANTS):
            if text.count(old) != 1:
                raise SystemExit(f"mutant {number}: {old!r} occurs {text.count(old)} times")
            found = problem(build(folder / f"mutant{number}", text.replace(old, new).replace(*SLOW), strict=False), part)
            if not found:
                raise SystemExit(f"mutant {number} passed: {old!r} -> {new!r}")
        print(f"{len(MUTANTS)} mutants fail")
    return 0


if __name__ == "__main__":
    sys.exit(main())
