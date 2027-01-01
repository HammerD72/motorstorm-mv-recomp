"""Check the switches of the runtime that this title sets itself when the launcher does not (title_defaults, src/main.cpp)

The function runs with the switch unset, 0 and 1: only the unset one gets the value of the title. main calls it once,
before the services and the first instruction of the game. Each broken version must fail. No game file is read.

Run: python scripts/check_title_defaults.py
"""
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HEAD = "static void title_defaults(void)\n{"
VIDEO = ROOT / "vendor/ps3recomp/libs/video/rsx_d3d12_backend.c"
FIXTURE = """#include <cstdio>
#include <cstdlib>
#ifndef _WIN32
[[maybe_unused]] static int _putenv(const char* text) { return putenv(const_cast<char*>(text)); }
#endif
@BODY@
int main() { title_defaults(); const char* value = getenv("SCREEN_AS_TEX"); std::printf("%s\\n", value ? value : "unset"); return 0; }
"""
BROKEN = (
    ('if (!getenv("SCREEN_AS_TEX")) ', ""),
    ('_putenv("SCREEN_AS_TEX=0");', '_putenv("SCREEN_AS_TEX=1");'),
    ('_putenv("SCREEN_AS_TEX=0");', "(void)0;"),
)
WIRING = (("    title_defaults();\n", ""), ("    title_defaults();\n", "", "    int rc = ppu_run(entry, STACK_TOP);\n    title_defaults();\n"))


def run(folder, body):
    """What the switch is afterwards when it is unset, 0 and 1 before."""
    name = os.environ.get("MV_CLANG") or os.environ.get("CXX") or shutil.which("clang-cl" if os.name == "nt" else "c++")
    if not name:
        raise SystemExit("no C++ compiler: set MV_CLANG or CXX")
    folder.mkdir()
    (folder / "test.cpp").write_text(FIXTURE.replace("@BODY@", body), encoding="utf-8")
    target = folder / "test.exe"
    if Path(name).name.lower() in {"cl", "cl.exe", "clang-cl", "clang-cl.exe"}:
        command = [name, "/nologo", "/std:c++17", "/EHsc", "/W3", "/D_CRT_SECURE_NO_WARNINGS", "/D_CRT_NONSTDC_NO_WARNINGS", "test.cpp", f"/Fe{target}"]
    else:
        command = [name, "-std=c++17", "-Wall", "-Wextra", "-Werror", "test.cpp", "-o", str(target)]
    subprocess.run(command, cwd=folder, check=True, capture_output=True, text=True)
    values = []
    for value in (None, "0", "1"):
        environment = {key: text for key, text in os.environ.items() if key != "SCREEN_AS_TEX"}
        if value is not None:
            environment["SCREEN_AS_TEX"] = value
        values.append(subprocess.run([str(target)], env=environment, capture_output=True, text=True, timeout=30, check=True).stdout.strip())
    return values


def wired(text):
    """main calls the function once, before the services of the runtime and the game start."""
    entry = text[text.index("int main(int argc, char** argv)"):]
    return entry.count("    title_defaults();\n") == 1 and entry.index("title_defaults();") < entry.index("ppu_recomp_register();") < entry.index("ppu_run(")


def main():
    text = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
    body = text[text.index(HEAD):text.index("\n}\n", text.index(HEAD)) + 3]
    if len(re.findall(r'getenv\("SCREEN_AS_TEX"\)', VIDEO.read_text(encoding="utf-8"))) < 1:
        raise SystemExit("the renderer does not read SCREEN_AS_TEX any more")
    if not wired(text):
        raise SystemExit("main does not call title_defaults() once, before the services start")
    for old, *new in WIRING:
        broken = text.replace(old, new[0])
        if len(new) > 1:
            broken = broken.replace("    int rc = ppu_run(entry, STACK_TOP);\n", new[1])
        if broken == text or wired(broken):
            raise SystemExit("a broken main is accepted")
    with tempfile.TemporaryDirectory(prefix="title-defaults-", ignore_cleanup_errors=True) as folder:
        folder = Path(folder)
        wanted = ["0", "0", "1"]
        got = run(folder / "good", body)
        if got != wanted:
            raise SystemExit(f"unset, 0 and 1 become {got}, not {wanted}")
        for number, (old, new) in enumerate(BROKEN):
            if body.count(old) != 1:
                raise SystemExit(f"broken version {number}: {old!r} occurs {body.count(old)} times")
            if run(folder / f"broken{number}", body.replace(old, new)) == wanted:
                raise SystemExit(f"broken version {number} ({old!r}) is accepted")
    print(f"PASS title defaults: 3 starts, {len(BROKEN) + len(WIRING)} broken versions fail")


if __name__ == "__main__":
    main()
