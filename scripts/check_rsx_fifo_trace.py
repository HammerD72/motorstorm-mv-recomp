#!/usr/bin/env python3
"""FIFO trace ring of the vendored cellGcmSys.c: written only with GCM_RECDBG (issue 333).

Parts:
  audit   text pins on cellGcmSys.c: the reader gcm_fifo_dump_around returns
          at once without GCM_RECDBG; the walker reads the switch once,
          before its loop; each write to the ring stands inside the gate.
          Mutants on those texts must make the audit raise.
  run     rsx_fifo_trace.c with the production source: a stream of 200
          headers with a count of 0. Off: the ring keeps its fill and its
          index stays 0. On (GCM_RECDBG=1): the index counts the words, the
          ring holds the last 64 words in order and the reader prints them.
          The two modes are two processes (the switch is read once).
  mutants compiled mutants of the production source: each must make a run fail.

Windows only (clang-cl through project.build_environment()). No game input.
"""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PS3 = ROOT / 'vendor/ps3recomp'
GCM = PS3 / 'libs/video/cellGcmSys.c'
FIXTURE = ROOT / 'scripts/fixtures/rsx_fifo_trace.c'
SYNC = PS3 / 'runtime/memory/guest_read_sync.c'

READER = 'static void gcm_fifo_dump_around(u32 getoff)\n{'
READER_GATE = '    if (!rsx_env_once("GCM_RECDBG") || d++ >= 3) return;\n'
DECL = 'static int s_tr_on = 0;\n'
NEIGHBOR = '        e = rsx_env_once("TCONST_FIFO");    s_tconst_fifo = e ? atoi(e) : 0;\n'
INIT = '        s_tr_on = rsx_env_once("GCM_RECDBG") ? 1 : 0;\n'
LOCAL = '    const int tr_on = s_tr_on;\n'
GATE = '        if (tr_on) {'
GATE_END = '        }'
WRITE = re.compile(r'^\s*s_tr_(off|w)\[[^\]]*\]\s*=|^\s*s_tr_i\+\+;')

AUDIT_MUTANTS = {  # name: (original, replacement)
    'reader-without-the-switch': (READER_GATE, '    if (d++ >= 3) return;\n'),
    'switch-not-read': (INIT, ''),
    'switch-read-under-another-name': (INIT, '        s_tr_on = rsx_env_once("GCM_FIFO_SNAP") ? 1 : 0;\n'),
    'gate-always-taken': (GATE, '        if (tr_on || 1) {'),
    'gate-never-taken': (GATE, '        if (tr_on && 0) {'),
    'gate-reads-the-static-again': (GATE, '        if (s_tr_on) {'),
    'gate-reads-the-static-inside-the-loop': (GATE + '\n', '        if (s_tr_on) {\n'),
    'local-copy-missing': (LOCAL, ''),
}
MUTANTS = {  # name: (original, replacement, modes of which one must fail)
    'ring-without-the-switch': (GATE + '\n', '        if (1) {\n', ('off',)),
    'ring-never-written': (GATE + '\n', '        if (0) {\n', ('on',)),

    'ring-under-another-switch': (INIT, '        s_tr_on = rsx_env_once("GCM_FIFO_SNAP") ? 1 : 0;\n', ('on',)),
    'ring-holds-the-offset-of-the-next-word': ('            s_tr_off[s_tr_i % GCM_TRACE_N] = s_fifo_getoff;\n',
                                                '            s_tr_off[s_tr_i % GCM_TRACE_N] = s_fifo_getoff + 4u;\n', ('on',)),
    'ring-holds-a-changed-word': ('            s_tr_w[s_tr_i % GCM_TRACE_N] = w;\n',
                                  '            s_tr_w[s_tr_i % GCM_TRACE_N] = w + 1u;\n', ('on',)),
    'ring-index-moves-by-two': ('            s_tr_i++;\n', '            s_tr_i += 2;\n', ('on',)),
}


def audit(text):
    for pin in (READER, READER_GATE, DECL, NEIGHBOR + INIT, LOCAL):
        assert text.count(pin) == 1, f'pin count {text.count(pin)}: {pin!r}'
    lines = text.split('\n')
    gate = [i for i, line in enumerate(lines) if line == GATE]
    assert len(gate) == 1, f'gate count {len(gate)}'
    end = gate[0] + 1
    while end < len(lines) and lines[end] != GATE_END:
        end += 1
    assert end < len(lines) and gate[0] < end <= gate[0] + 5, 'gate block'
    writes = [i for i, line in enumerate(lines) if WRITE.match(line)]
    assert len(writes) == 3, f'ring writes {len(writes)}'
    for i in writes:
        assert gate[0] < i < end, f'ring write outside the gate at line {i + 1}'
    # The switch is read before the loop and the gate stands inside it.
    init = [i for i, line in enumerate(lines) if line == INIT.rstrip('\n')]
    loop = [i for i, line in enumerate(lines) if line.strip() == 'while (s_fifo_getoff != put && budget-- > 0) {']
    assert len(init) == 1 and len(loop) == 1 and init[0] < loop[0] < gate[0], 'order'


def build(out, label, source_text):
    d = out / label
    d.mkdir()
    src = d / 'cellGcmSys.c'
    src.write_text(source_text, encoding='utf-8')
    exe = d / 'fixture.exe'
    includes = [PS3 / 'include', PS3 / 'libs/video']
    from project import build_environment
    env = build_environment()
    cmd = [env['MV_CLANG'], '/nologo', '/std:c17', '/O2', '/Gy',
           '/D_CRT_SECURE_NO_WARNINGS', *('/I' + str(p) for p in includes),
           '/DGCM_SOURCE="' + src.as_posix() + '"', str(FIXTURE), str(SYNC),
           '/Fe' + str(exe), '/Fo' + str(d) + os.sep, '/link', '/OPT:REF']
    b = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=300)
    (d / 'build.log').write_text(b.stdout + b.stderr, encoding='utf-8')
    (d / 'command.json').write_text(str(cmd), encoding='utf-8')
    if b.returncode:
        return None, (b.stdout + b.stderr)[-1500:]
    return exe, ''


def run(exe, mode):
    env = {k: v for k, v in os.environ.items() if k != 'GCM_RECDBG'}
    if mode == 'on':
        env['GCM_RECDBG'] = '1'
    r = subprocess.run([str(exe), mode], capture_output=True, text=True, timeout=120, env=env, cwd=exe.parent)
    (exe.parent / (mode + '.run.log')).write_text(r.stdout + r.stderr, encoding='utf-8')
    lines = [line for line in (r.stdout + r.stderr).strip().splitlines() if line.strip()]
    return r.returncode, lines[-1] if lines else ''


def main():
    if os.name != 'nt':
        print('SKIP fifo trace ring: clang-cl only')
        return 0
    text = GCM.read_text(encoding='utf-8')
    audit(text)
    for name, (old, new) in AUDIT_MUTANTS.items():
        assert text.count(old) == 1, f'audit mutant anchor {name}: {text.count(old)}'
        try:
            audit(text.replace(old, new))
        except AssertionError:
            continue
        raise AssertionError(f'audit mutant passed: {name}')
    print(f'audit: {len(AUDIT_MUTANTS)} mutants rejected')
    with tempfile.TemporaryDirectory(prefix='rsx_fifo_trace') as tmp:
        out = Path(tmp)
        exe, err = build(out, 'production', text)
        assert exe, err
        for mode in ('off', 'on'):
            code, line = run(exe, mode)
            assert code == 0 and line.startswith('PASS'), f'{mode}: exit {code}: {line}'
        print('run: off and on pass')
        for name, (old, new, modes) in MUTANTS.items():
            assert text.count(old) == 1, f'mutant anchor {name}: {text.count(old)}'
            exe, err = build(out, name, text.replace(old, new))
            assert exe, f'{name}: {err}'
            results = {mode: run(exe, mode) for mode in modes}
            assert any(code != 0 for code, _ in results.values()), f'mutant passed: {name} {results}'
    print(f'PASS fifo trace ring: {len(MUTANTS)} mutants')
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except AssertionError as e:
        print(f'FAIL fifo trace ring: {e}')
        sys.exit(1)
