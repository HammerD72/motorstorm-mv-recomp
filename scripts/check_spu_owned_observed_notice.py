#!/usr/bin/env python3
"""spu_native_owned_observed (spu_channels.c) prints one line when
SPU_NATIVE_OWNED_JOBS=1 is set and an observation option keeps every SPU job
interpreted (#345). The check compiles the production spu_native_owned_enabled
and spu_native_owned_observed into a small harness, with and without
PS3_EXECUTION_OBSERVATION, and runs it under each set of options: the returned
value must not change, the line must name the cause and come once, and no line
may come when native-owned jobs are off or nothing is observed. Each mutant must
fail. Exit 1 on a failure."""
import datetime
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
CHANNELS = ROOT / 'vendor/ps3recomp/runtime/spu/spu_channels.c'
HEADS = ('int spu_native_owned_enabled(void)', 'int spu_native_owned_observed(void)')
LINE = '[spu] SPU_NATIVE_OWNED_JOBS=1 has no effect:'
GATE = 'if (observed && spu_native_owned_enabled())'
HARNESS = r'''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int g_spu_native_owned_mode, g_spu_native_owned_observed;
static int spu_owned_word_load(const int* word) { return *word; }
static void spu_owned_word_store(int* word, int value) { *word = value; }
@PRODUCTION@
int main(void)
{
    int first = spu_native_owned_observed();
    int second = spu_native_owned_observed();
    printf("observed=%d %d\n", first, second);
    return 0;
}
'''
# (observation compiled in, options set, observed value, text the line must
# hold or None for no line)
CASES = [
    (0, {}, 0, None),
    (0, {'SPU_NATIVE_OWNED_JOBS': '1'}, 0, None),
    (0, {'SPU_TRACE': '1'}, 1, None),
    (0, {'SPU_NATIVE_OWNED_JOBS': '0', 'SPU_TRACE': '1'}, 1, None),
    (0, {'SPU_NATIVE_OWNED_JOBS': '1', 'SPU_TRACE': '1'}, 1, 'SPU_TRACE keeps every SPU job interpreted'),
    (0, {'SPU_NATIVE_OWNED_JOBS': '1', 'SPU_LS_WATCH': '0x100'}, 1, 'SPU_LS_WATCH keeps'),
    (1, {}, 1, None),
    (1, {'SPU_NATIVE_OWNED_JOBS': '1'}, 1, 'job capture build'),
]
MUTANTS = [
    ('enabled-test-dropped', lambda f: f.replace(GATE, 'if (observed)')),
    ('notice-dropped', lambda f: f.replace(GATE, 'if (0)')),
    ('observed-lost', lambda f: f.replace('{ observed=1; if (!why) why=options[i]; }',
                                          '{ if (!why) why=options[i]; }')),
    ('cache-dropped', lambda f: f.replace(
        'spu_owned_word_store(&g_spu_native_owned_observed, observed + 1);\n    return observed;',
        'spu_owned_word_store(&g_spu_native_owned_observed, observed + 1);\n'
        '    spu_owned_word_store(&g_spu_native_owned_observed, 0);\n    return observed;')),
]


def read(path):
    return path.read_text(encoding='utf-8').replace('\r\n', '\n')


def function(text, head):
    """Text of the function that starts at `head`; braces in comments and
    literals do not count."""
    start = text.index(head)
    mask = re.sub(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
                  lambda m: ' ' * len(m.group(0)), text[start:], flags=re.S)
    depth = 0
    for at, ch in enumerate(mask):
        if ch == '{':
            depth += 1
        elif ch == '}' and depth:
            depth -= 1
            if not depth:
                return text[start:start + at + 1]
    raise SystemExit('FAIL source: unclosed function ' + head)


def toolchain():
    """clang-cl of the Windows build environment (MV_CLANG when set), else CC or cc."""
    if os.name == 'nt':
        env = os.environ.copy()
        if not env.get('MV_CLANG'):
            from project import build_environment
            env = build_environment()
        return env, env['MV_CLANG'], True
    env = os.environ.copy()
    cc = shutil.which(env.get('CC', 'cc'))
    if not cc:
        raise SystemExit('A C11 compiler is required')
    return env, cc, False


def run(args, env, timeout=120):
    try:
        return subprocess.run(args, capture_output=True, text=True, timeout=timeout, env=env)
    except subprocess.TimeoutExpired:
        return subprocess.CompletedProcess(args, 124, '', 'FAIL timeout after %d s\n' % timeout)


def build_run(out, name, production, tool):
    """Build both observation settings of one variant and run every case.
    The state is 'pass', 'fail' or 'build'."""
    env, cc, windows = tool
    d = out / name
    d.mkdir()
    src = d / 'harness.c'
    src.write_text(HARNESS.replace('@PRODUCTION@', production), encoding='utf-8')
    exes = {}
    for observation in (0, 1):
        exe = d / ('harness%d%s' % (observation, '.exe' if os.name == 'nt' else ''))
        if windows:
            cmd = [cc, '/nologo', '/std:c17', '/TC', '/O2', '/D_CRT_SECURE_NO_WARNINGS',
                   '/DPS3_EXECUTION_OBSERVATION=%d' % observation, '/DPS3_ATOMIC_OBSERVATION=0',
                   str(src), '/Fo' + str(d) + os.sep, '/Fe' + str(exe)]
        else:
            cmd = [cc, '-std=c11', '-O2', '-DPS3_EXECUTION_OBSERVATION=%d' % observation,
                   '-DPS3_ATOMIC_OBSERVATION=0', str(src), '-o', str(exe)]
        build = run(cmd, env)
        (d / ('build%d.log' % observation)).write_text(build.stdout + build.stderr, encoding='utf-8')
        if build.returncode:
            return 'build', (build.stdout + build.stderr).strip()[-400:]
        exes[observation] = exe
    clean = {k: v for k, v in env.items() if not k.startswith(('SPU_', 'YDKJ_'))}
    fails = []
    for observation, options, observed, text in CASES:
        r = run([str(exes[observation])], {**clean, **options}, timeout=30)
        label = 'observation=%d %s' % (observation, ' '.join('%s=%s' % kv for kv in options.items()) or '(none)')
        lines = [l for l in r.stderr.splitlines() if LINE in l]
        if r.returncode or r.stdout.strip() != 'observed=%d %d' % (observed, observed):
            fails.append('%s: %r rc %d' % (label, r.stdout.strip(), r.returncode))
        elif text is None and lines:
            fails.append('%s: unexpected line %r' % (label, lines))
        elif text is not None and (len(lines) != 1 or text not in lines[0]):
            fails.append('%s: expected one line with %r, got %r' % (label, text, lines))
        else:
            print('ok', name, label)
    return ('pass' if not fails else 'fail'), '; '.join(fails)


def main():
    tool = toolchain()
    channels = read(CHANNELS)
    production = '\n\n'.join(function(channels, h) for h in HEADS)
    if production.count(GATE) != 1 or production.count(LINE.split(' has')[0]) != 1:
        raise SystemExit('FAIL source: one notice in spu_native_owned_observed')
    out = ROOT / 'temp/checks' / ('spu-owned-observed-notice-' + datetime.datetime.now(
        datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ'))
    out.mkdir(parents=True)
    state, text = build_run(out, 'current', production, tool)
    ok = state == 'pass'
    print(state.upper(), 'current', text[:600])
    rows = [dict(variant='current', state=state, reason=text[:600])]
    for name, mutate in MUTANTS:
        changed = mutate(production)
        if changed == production:
            print('FAIL mutant', name, 'anchor not found')
            rows.append(dict(variant=name, state='anchor', reason='not found'))
            ok = False
            continue
        state, text = build_run(out, name, changed, tool)
        caught = state == 'fail'
        print('mutant' if caught else 'FAIL mutant', name, 'caught' if caught else state, text[:300])
        rows.append(dict(variant=name, state=state, reason=text[:600]))
        ok = ok and caught
    (out / 'result.json').write_text(json.dumps(dict(game_inputs=False, results=rows), indent=2))
    print('Evidence:', out)
    if not ok:
        raise SystemExit(1)
    print('PASS: native-owned observation notice,', len(CASES), 'cases,', len(MUTANTS), 'mutants rejected')


if __name__ == '__main__':
    main()
