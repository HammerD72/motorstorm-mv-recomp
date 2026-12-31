"""The packets of a FIFO page in one call (RSX_FIFO_RUN) against one word at a time.

Builds the production decoder with scripts/fixtures/rsx_fifo_run.c. Random
command streams from small sets of values, so that many packets repeat, go
through both. At each draw and each clear the state, and what the backend got
of it, must be equal. The counters that say "nothing changed" must be right.
Mode 1 drops the packets that change nothing, mode 2 runs and compares them.
Broken versions of rsx_fifo_run.inc and rsx_commands.c must fail.
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
VENDOR = ROOT / 'vendor/ps3recomp'
VIDEO = VENDOR / 'libs/video'
FIXTURE = ROOT / 'scripts/fixtures/rsx_fifo_run.c'
RUN, COMMANDS = 'rsx_fifo_run.inc', 'rsx_commands.c'

# name: (file, old text, new text)
MUTANTS = {
    'one word of a packet not compared': (RUN, '    for (u32 i = 0; i < count; i++) {\n        u32 raw;', '    for (u32 i = 1; i < count; i++) {\n        u32 raw;'),
    'an unknown register counts as equal': (RUN, 'if ((s_run_known[slot >> 6] & mask) != mask) return 0;', ''),
    'every register is plain': (RUN, 's_run_known[slot >> 6] |= mask & s_run_plain[slot >> 6];', 's_run_known[slot >> 6] |= mask;'),
    'a word of the drain leaves the old register': (RUN, 's_run_known[slot >> 6] &= ~rsx_run_mask(slot, words, &n);', '(void)rsx_run_mask(slot, words, &n);'),
    'the first slot of a constant packet lost': (RUN, 'state->transform_constant_load = rsx_fifo_block_word(p);', ''),
    'a constant packet one word short': (RUN, 'if (n && !rsx_transform_constant_packet(state, method, words, n))', 'if (n > 1 && !rsx_transform_constant_packet(state, method, words, n - 1u))'),
    'a program packet without its cursor': (COMMANDS, '        state->vp_ucode_write = w + bytes;\n        return 1;', '        return 1;'),
    'other program words count as stored': (COMMANDS, '        diff |= v ^ words[i];', '        diff |= 0u * v;'),
    'the state counter sleeps': (COMMANDS, 'g_rsx_state_generation++;', '(void)0;'),
}


def main():
    windows = os.name == 'nt'
    sys.path.insert(0, str(ROOT / 'scripts'))
    environment = dict(os.environ)
    if windows:
        from project import build_environment
        environment = build_environment()
    compiler = environment.get('MV_CLANG') or environment.get('CC') or shutil.which('clang-cl' if windows else 'cc')
    if not compiler:
        raise SystemExit('no C compiler: set MV_CLANG or CC')
    include = [VIDEO, VENDOR / 'include', VENDOR / 'include/ps3emu', VENDOR / 'runtime', VENDOR / 'runtime/memory']

    def build(work, edit):
        """The decoder with one changed text, compiled with the fixture."""
        work.mkdir()
        for name in (COMMANDS, RUN):
            text = (VIDEO / name).read_text(encoding='utf-8')
            if edit and edit[0] == name:
                assert text.count(edit[1]) == 1, (edit[1], text.count(edit[1]))
                text = text.replace(edit[1], edit[2])
            (work / name).write_text(text, encoding='utf-8', newline='\n')
        exe = work / ('run.exe' if windows else 'run')
        sources = [work / COMMANDS, VIDEO / 'rsx_dispatch.c', FIXTURE]
        if windows:
            command = [compiler, '/nologo', '/std:c17', '/O2', '/UNDEBUG', '/w', '/D_CRT_SECURE_NO_WARNINGS', f'/I{work}',
                       *(f'/I{path}' for path in include), *map(str, sources), f'/Fe{exe}']
        else:
            command = [compiler, '-std=gnu17', '-O2', '-UNDEBUG', '-w', f'-I{work}', *(f'-I{path}' for path in include),
                       *map(str, sources), '-lm', '-o', str(exe)]
        built = subprocess.run(command, cwd=work, env=environment, capture_output=True, text=True, errors='replace', timeout=300)
        assert built.returncode == 0, (built.stdout + built.stderr)[-3000:]
        return exe

    def run(exe, mode):
        clean = {key: value for key, value in environment.items() if not key.startswith(('RSX_', 'TCONST_', 'SEQ_', 'LOAD_'))}
        ran = subprocess.run([str(exe)], cwd=exe.parent, env=dict(clean, RSX_FIFO_RUN=mode), stdout=subprocess.PIPE,
                             stderr=subprocess.DEVNULL, text=True, errors='replace', timeout=300)
        lines = [line for line in ran.stdout.splitlines() if line.strip()] or ['no output']
        return ran.returncode, lines[-1]

    with tempfile.TemporaryDirectory(prefix='rsx-fifo-run-') as directory:
        base = Path(directory)
        exe = build(base / 'production', None)
        for mode in ('1', '2'):
            code, line = run(exe, mode)
            assert code == 0 and line.startswith('PASS'), f'mode {mode}: {line}'
            print(f'mode {mode}: {line}')
        for number, (name, edit) in enumerate(MUTANTS.items()):
            code, line = run(build(base / f'broken{number}', edit), '1')
            assert code, f'broken version passes: {name}'
            print(f'rejected: {name}: {line[:140]}')
    print(f'PASS rsx fifo run: both modes, {len(MUTANTS)} broken versions fail')


if __name__ == '__main__':
    main()
