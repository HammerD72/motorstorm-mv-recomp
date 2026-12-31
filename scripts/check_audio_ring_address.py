"""Check that the blocks of the SPU sound mixer reach the buffer of their audio port

An SPU address is the image of an allocation when that one lies 0x05000000 below it and the address belongs to nothing
else (spu_ea_alias.c). The runtime places the buffers of the audio ports itself, from 0x58000000 on. When the title got a
block over 0x53000000, each block of sound went there: the port was silent and the memory of the title was overwritten.
The production allocator, the translation and cellAudioPortOpen run with that layout. No block of the title may lie on a
port, the other images must still resolve, and a port can be opened again and again. Each broken version must fail.
No game file is read.

Run: python scripts/check_audio_ring_address.py
"""
import functools
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PS3 = ROOT / "vendor/ps3recomp"
ALIAS, MEMORY, AUDIO = PS3 / "runtime/syscalls/spu_ea_alias.c", PS3 / "runtime/syscalls/sys_memory.c", PS3 / "libs/audio/cellAudio.c"
FIXTURES = ROOT / "scripts/fixtures"
BROKEN = (  # name, file, original, replacement
    ("the port is an image", "alias", " && !spu_alias_own_overlaps(ea, 1u)", ""),
    ("blocks may lie on a port", "alias", "    if (spu_alias_own_overlaps(addr, size)) return 1;    /* the runtime uses it */\n", ""),
    ("the page behind a port belongs to it", "alias", "addr < s_own[i].addr + s_own[i].size", "addr <= s_own[i].addr + s_own[i].size"),
    ("the byte before a port belongs to it", "alias", "s_own[i].addr < addr + size", "s_own[i].addr <= addr + size"),
    ("each opening takes a place", "alias", "known |= s_own[i].addr == addr && s_own[i].size == size;", "(void)i;"),
    ("a full table is no error", "alias", "    spu_alias_record_unlock();\n    return known;", "    spu_alias_record_unlock();\n    return 1;"),
    ("size 0", "alias", "if (!size || addr < 0x50000000u", "if (addr < 0x50000000u"),
    ("inside of the window", "alias", "|| addr < 0x50000000u ", ""),
    ("over the end", "alias", " || addr + size < addr) return 0;", ") return 0;"),
    ("the port tells nothing", "audio", "!sysmem_alias_own(guest_buf, 0x200000u) || ", ""),
    ("only the buffer, not the read position", "audio", "sysmem_alias_own(guest_buf, 0x200000u)", "sysmem_alias_own(guest_buf, 0x100000u)"),
    ("the wrong port", "audio", "sysmem_alias_own(guest_buf, 0x200000u)", "sysmem_alias_own(0x58000000u, 0x200000u)"),
)


@functools.cache
def compiler_environment():
    """The environment of the build: on Windows it names the compiler (MV_CLANG)."""
    sys.path.insert(0, str(ROOT / "scripts"))
    from project import build_environment
    return build_environment()


def piece(text, start, end):
    """The part of a source file from one text to the end of the next `end`."""
    first = text.index(start)
    return text[first:text.index(end, first) + len(end)]


def build(folder, alias, audio):
    folder.mkdir()
    slot = re.search(r"typedef struct(?: \w+)? \{(?:(?!typedef)[\s\S])*?\} AudioPortSlot;", audio)[0]
    fixture = (FIXTURES / "audio_ring_address.c").read_text(encoding="utf-8")
    fixture = fixture.replace("@SLOT@", slot).replace("@OPEN@", piece(audio, "s32 cellAudioPortOpen(", "\n}\n"))
    (folder / "fixture.c").write_text(fixture, encoding="utf-8")
    (folder / "alias.c").write_text(alias, encoding="utf-8")
    target = folder / "ring.exe"
    inputs = ["fixture.c", "alias.c", str(MEMORY), str(FIXTURES / "ppu_fm_window_off.c")]
    include = [MEMORY.parent, AUDIO.parent, PS3 / "include"]
    environment = compiler_environment()
    name = environment.get("MV_CLANG") if os.name == "nt" else shutil.which(environment.get("CC", "cc"))
    if not name:
        raise SystemExit("no C compiler: set MV_CLANG or CC")
    if os.name == "nt":
        command = [name, "/nologo", "/TC", "/W3", "/O1", "/D_CRT_SECURE_NO_WARNINGS", *(f"/I{path}" for path in include), *inputs, f"/Fe{target}"]
    else:
        command = [name, "-std=gnu17", "-O1", "-pthread", *(f"-I{path}" for path in include), "-o", str(target), *inputs]
    built = subprocess.run(command, cwd=folder, env=environment, capture_output=True, text=True, errors="replace")
    if built.returncode:
        raise SystemExit(f"build failed\n{built.stdout}{built.stderr}")
    return target


def run(target):
    """Both parts of the fixture: the sound of a port, and the blocks of the title around it."""
    code, lines = 0, []
    for part in ([], ["blocks"]):
        ran = subprocess.run([str(target), *part], capture_output=True, text=True, errors="replace", timeout=60)
        code = code or ran.returncode
        lines += [line for line in ran.stdout.splitlines() if not line.startswith("[cellAudio]")]
    return code, lines


def main():
    texts = {"alias": ALIAS.read_text(encoding="utf-8"), "audio": AUDIO.read_text(encoding="utf-8")}
    with tempfile.TemporaryDirectory(prefix="audio-ring-", ignore_cleanup_errors=True) as folder:
        folder = Path(folder)
        code, lines = run(build(folder / "good", **texts))
        print("\n".join(lines))
        if code:
            raise SystemExit(f"exit {code}")
        for number, (name, file, old, new) in enumerate(BROKEN):
            if texts[file].count(old) != 1:
                raise SystemExit(f"broken version {name}: {old!r} occurs {texts[file].count(old)} times")
            code, lines = run(build(folder / f"broken{number}", **{**texts, file: texts[file].replace(old, new)}))
            if not code or not any(line.startswith("FAIL") for line in lines):
                raise SystemExit(f"broken version {name}: accepted, exit {code}, {lines}")
            print(f"caught: {name}: {next(line for line in lines if line.startswith('FAIL'))[5:]}")
    print(f"PASS audio ring address: {len(BROKEN)} broken versions fail")


if __name__ == "__main__":
    main()
