"""Check that a title can take and free the same blocks of memory without end

MotorStorm takes 2 MB and 6 MB for the physics of each race and frees them after it. The allocator never used the
addresses of a freed block again, so after about 25 races in one session the window up to 0x60000000 was used up, and the
game ended with "sys_memory_allocate_from_container(6291456 bytes) failed". The production allocator now runs through 300
races: the same addresses, zeros in them, the right accounts, and no address twice. Each broken version must fail.
No game file is read.

Run: python scripts/check_memory_addresses.py
"""
import functools
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SYSCALLS = ROOT / "vendor/ps3recomp/runtime/syscalls"
FIXTURES = ROOT / "scripts/fixtures"
BROKEN = (
    ("no address again", "slot = i; again = 1; break;", "slot = i; break;"),
    ("addresses of a block in use", "        if (freed->active) continue;\n", ""),
    ("another size", "freed->size == size && ", ""),
    ("another kind of page", " && freed->page_size == alignment", ""),
    ("old contents", "        memset(vm_to_host(address), 0, size);   /* new memory is zero */\n", ""),
    ("the end moves back", "        memset(vm_to_host(address), 0, size);   /* new memory is zero */\n",
     "        memset(vm_to_host(address), 0, size);\n        g_sys_mem_bump_ptr = address + size;\n"),
    ("the end stays", "        g_sys_mem_bump_ptr = address + size;\n", ""),
    ("no account", "    s_total_allocated += size;\n", ""),
    ("no account of the container", "    if (container) container->used_size += size;\n", ""),
)


@functools.cache
def compiler_environment():
    """The environment of the build: on Windows it names the compiler (MV_CLANG)."""
    sys.path.insert(0, str(ROOT / "scripts"))
    from project import build_environment
    return build_environment()


def build(folder, text):
    folder.mkdir()
    (folder / "memory.c").write_text(text, encoding="utf-8")
    target = folder / "addresses.exe"
    inputs = [str(FIXTURES / "memory_addresses.c"), "memory.c", str(SYSCALLS / "spu_ea_alias.c"), str(FIXTURES / "ppu_fm_window_off.c")]
    environment = compiler_environment()
    name = environment.get("MV_CLANG") if os.name == "nt" else shutil.which(environment.get("CC", "cc"))
    if not name:
        raise SystemExit("no C compiler: set MV_CLANG or CC")
    if os.name == "nt":
        command = [name, "/nologo", "/TC", "/W3", "/O1", "/D_CRT_SECURE_NO_WARNINGS", f"/I{SYSCALLS}", *inputs, f"/Fe{target}"]
    else:
        command = [name, "-std=gnu17", "-O1", "-pthread", f"-I{SYSCALLS}", "-o", str(target), *inputs]
    built = subprocess.run(command, cwd=folder, env=environment, capture_output=True, text=True, errors="replace")
    if built.returncode:
        raise SystemExit(f"build failed\n{built.stdout}{built.stderr}")
    return target


def run(target):
    ran = subprocess.run([str(target)], capture_output=True, text=True, errors="replace", timeout=120)
    return ran.returncode, ran.stdout.strip().splitlines()


def main():
    text = (SYSCALLS / "sys_memory.c").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="memory-addresses-", ignore_cleanup_errors=True) as folder:
        folder = Path(folder)
        code, lines = run(build(folder / "good", text))
        print("\n".join(lines))
        if code:
            raise SystemExit(f"exit {code}")
        for number, (name, old, new) in enumerate(BROKEN):
            if text.count(old) != 1:
                raise SystemExit(f"broken version {name}: {old!r} occurs {text.count(old)} times")
            code, lines = run(build(folder / f"broken{number}", text.replace(old, new)))
            if not code:
                raise SystemExit(f"broken version {name}: accepted")
            print(f"caught: {name}: {lines[0][5:] if lines else f'exit {code}'}")
    print(f"PASS memory addresses: 300 races, {len(BROKEN)} broken versions fail")


if __name__ == "__main__":
    main()
