"""RSX_VP_CONST_LIST: a record copies and compares the vertex constants that its program reads, and no others.

 1. The lists: random program texts go through the production scan (rsx_vp_const_list.h). This script chose the registers
    before it wrote the texts and builds the expected runs itself. A text with an address register or with another form
    of a read has no list, and so has a program with too many runs or registers.
 2. The records: the production functions of the renderer (the write of a constant slot, the compare with the record
    before) run on random batches (scripts/fixtures/rsx_vp_const_list.c.in): writes of the
    title with zeros, NaN and denormals, programs that leave the cache, a primary program that comes later, projections
    that the renderer repairs. After each record each register that a draw with the slot can read has the bits of the
    title, in the modes 0, 1 and 2. Mode 2 counts 0 records that only the old compare calls equal.
 3. Broken versions fail.

--time prints the time of a record in the modes 0 and 1; on Windows the slots are in write-combined memory, as those of
the renderer. No D3D12 device; the check itself makes no Windows call."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import random
import re
import shutil
import subprocess
import tempfile

from check_rsx_submit_draws import function

ROOT = Path(__file__).resolve().parents[1]
VIDEO = ROOT / 'vendor/ps3recomp/libs/video'
BACKEND, HEADER = 'rsx_d3d12_backend.c', 'rsx_vp_const_list.h'
BANK, RUNS, MOST, GAP = 512, 16, 128, 3


def cut(text, first, last):
    assert text.count(first) == 1, first
    start = text.index(first)
    return text[start:text.index(last, start) + len(last)] + '\n'


def unit_text(backend):
    production = [cut(backend, 'typedef struct { rsx_const_marks marks;', 's_vp_const_primary;'), function(backend, 'static void vp_const_use_set(')]
    production += [function(backend, name) for name in ('static int vp_const_list_mode(void)', 'static const rsx_const_list* vp_const_list(int vs_idx)')]
    production += [cut(backend, 'static struct { int vs_idx; float value[RSX_CONST_MOST][4]; } s_cb_list', 's_vp_const;')]
    production += [function(backend, name) for name in ('static void vp_const_list_batch(void)', 'static void vp_record_cb(u32 slot', 'static int cb_copy_is_plain(void)',
                                                        'static int cb_fallback_projection(')]
    production += [cut(backend, 'static u32 s_cb_bank_seq;', 's_cb_last_bank[RSX_MAX_VERTEX_CONSTANTS][4];')]
    production += [function(backend, name) for name in ('static u32 vp_bank_top(', 'static void vp_bank_store(', 'static int vp_bank_sync(', 'static int vp_cb_equal(',
                                                        'static void vp_record_cb_merge(')]
    text = (ROOT / 'scripts/fixtures/rsx_vp_const_list.c.in').read_text(encoding='utf-8').replace('@PRODUCTION@', '\n'.join(production))
    assert re.search(r'@[A-Z]+@', text) is None
    return text


def build(folder, name, backend, header, environment, fast=True):
    include = folder / name
    include.mkdir()
    shutil.copy(VIDEO / 'rsx_env_once.h', include / 'rsx_env_once.h')
    (include / HEADER).write_text(header, encoding='utf-8')
    unit, exe = include / 'test.c', include / ('test.exe' if os.name == 'nt' else 'test')
    unit.write_text(unit_text(backend), encoding='utf-8')
    if os.name == 'nt':
        command = [environment['MV_CLANG'], '/nologo', *(['/O1'] if fast else ['/O2', '/DRSX_DRAWS_LIMIT=2048']), '/I' + str(include), str(unit), '/Fe' + str(exe), '/Fo' + str(include) + os.sep]
    else:
        command = [environment.get('CC', 'cc'), '-std=c11', *(['-O1'] if fast else ['-O2', '-DRSX_DRAWS_LIMIT=2048']), '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-I' + str(include), str(unit), '-o', str(exe)]
    result = subprocess.run(command, cwd=include, env=environment, capture_output=True, text=True, errors='replace', timeout=300)
    if result.returncode:
        raise RuntimeError(name + ' does not compile:\n' + (result.stdout + result.stderr)[-4000:])
    return exe


def run(exe, environment, mode, *arguments, text=None):
    env = {k: v for k, v in environment.items() if not k.startswith(('RSX_', 'VP_', 'DBG_', 'FP_'))}
    if mode is not None:
        env['RSX_VP_CONST_LIST'] = str(mode)
    return subprocess.run([str(exe), *map(str, arguments)], env=env, input=text, capture_output=True, text=True, errors='replace', timeout=300)


def programs(seed, count):
    """Texts, and for each what the scan has to say."""
    draw = random.Random(seed)
    for _ in range(count):
        reads = set()
        for _ in range(draw.choice((0, 1, 2, 3, 5, 8, 24))):
            first = draw.randrange(BANK)
            reads.update(c for c in range(first, min(BANK, first + draw.choice((1, 2, 4, 9, 40)))) if draw.random() < 0.8)
        lines = [f'r[{draw.randrange(32)}] = ((vp_c[{c}]).xyzw)+(v[{draw.randrange(16)}]);' for c in reads for _ in range(draw.choice((1, 1, 2)))]
        draw.shuffle(lines)
        lines.insert(0, 'float4 vp_c[512];')
        lines.append('vp_cc[3] = my_vp_c(9); rsx_tex[4]; v[12]')
        plain = True
        if draw.random() < 0.15:
            lines.insert(draw.randrange(1, len(lines) + 1), draw.choice(('vp_c[(20u + a0.x) & 511u]', 'vp_c[i]', 'vp_c[4+i]', 'vp_c[ 7]', 'vp_c[')))
            plain = False
        runs = []
        for c in sorted(reads):
            if runs and c <= runs[-1][1] + GAP:
                runs[-1][1] = c + 1
            else:
                runs.append([c, c + 1])
        total = sum(end - first for first, end in runs)
        whole = len(runs) > RUNS or total > MOST
        yield '\t'.join(lines), plain, whole, [] if whole else [(first, end - first) for first, end in runs]


def lists_wrong(exe, environment, seed, count):
    cases = list(programs(seed, count))
    out = run(exe, environment, 1, '--lists', text='\n'.join(text for text, *_ in cases) + '\n').stdout.splitlines()
    if len(out) != len(cases):
        return 'another number of lists'
    for i, (line, (text, plain, whole, runs)) in enumerate(zip(out, cases)):
        part = line.split()
        if part[0] != str(int(plain)):
            return f'program {i}: {"a list" if part[0] == "1" else "no list"}'
        got = [tuple(map(int, run.split('+'))) for run in part[3:]]
        if plain and (part[1] != str(int(whole)) or got != runs or int(part[2]) != sum(n for _, n in runs)):
            return f'program {i}: {line}, want {runs}'
    return ''


def records_wrong(exe, environment, mode, seed, count):
    r = run(exe, environment, mode, seed, count)
    failures = [line for line in r.stdout.splitlines() if line.startswith('FAIL')]
    if r.returncode or failures:
        return (failures or [f'exit {r.returncode}: ' + (r.stdout + r.stderr)[-300:]])[0], {}
    return '', dict((k, int(v)) for k, v in re.findall(r'(\w+)=(\d+)', r.stdout.splitlines()[-1])) | {'log': r.stderr}


# Broken versions: name -> (file, text, replacement).
MUTANTS = {
    'a read with an address register counts for nothing': (HEADER, "if (!digits || *p != ']') return 0;", "if (!digits || *p != ']') continue;"),
    'the declaration is a read': (HEADER, 'if (index < RSX_CONST_BANK) out->bit', 'if (index <= RSX_CONST_BANK) out->bit'),
    'the last register of a run is missing': (HEADER, 'r->count = (uint16_t)(c + 1u - r->first);', 'r->count = (uint16_t)(c + 1u - r->first > 1u ? c - r->first : 1u);'),
    'too many runs': (HEADER, 'if (out->runs == RSX_CONST_RUNS) { out->whole = 1; return; }', 'if (out->runs == RSX_CONST_RUNS) return;'),
    'too many registers': (HEADER, 'if (out->registers > RSX_CONST_MOST) out->whole = 1;', ''),
    'only the first run is compared': (HEADER, 'if (differs) return 0;', 'return !differs;'),
    'half of a register is compared': (HEADER, 'differs |= (a[0] ^ b[0]) | (a[1] ^ b[1]);', 'differs |= a[0] ^ b[0];'),
    'the runs lie one behind the other in the slot': (HEADER, 'unsigned char* to = (unsigned char*)slot + (size_t)list->run[i].first * 16u;', 'unsigned char* to = (unsigned char*)slot + (k - (unsigned char*)keep);'),
    'the primary program is left out': (BACKEND, '&use->marks, &s_vp_const_primary.marks);', '&use->marks, &use->marks);'),
    'a program with an address register gets a list': (BACKEND, 'if (use->indexed || s_vp_const_primary.indexed) use->list.whole = 1;', 'if (s_vp_const_primary.indexed) use->list.whole = 1;'),
    'a primary program with an address register is ignored': (BACKEND, 'if (use->indexed || s_vp_const_primary.indexed) use->list.whole = 1;', 'if (use->indexed) use->list.whole = 1;'),
    'the list of a program that left the cache': (BACKEND, '    use->made = 0;\n}', '}'),
    'a list before the primary program is known': (BACKEND, 'if (!s_d3d.vp_ready || vs_idx < 0 ||', 'if (vs_idx < 0 ||'),
    'a repaired projection counts as the constants of the title': (BACKEND, '} else if (list) s_cb_list.vs_idx = vs_idx;', '}\n    if (list) s_cb_list.vs_idx = vs_idx;'),
    'the constants are not copied': (BACKEND, 'listed ? dst : NULL, s_cb_list.value);', 'NULL, s_cb_list.value);'),
    'a program without a list copies nothing': (BACKEND, 'const int listed = list && list_mode == 1;\n    if (list)', 'const int listed = list_mode == 1;\n    if (list)'),
    'the bank of a program without a list is not kept': (BACKEND, 'if (!(vp_const_list_mode() == 1 && vp_const_list(dr->vs_idx))) {', 'if (vp_const_list_mode() != 1) {'),
}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--seeds', type=int, default=12)
    parser.add_argument('--records', type=int, default=6000)
    parser.add_argument('--time', action='store_true', help='measure a record; no comparison')
    parser.add_argument('--no-mutants', action='store_true')
    args = parser.parse_args()
    environment = os.environ.copy()
    if os.name == 'nt':
        from project import build_environment
        environment = build_environment()
    backend, header = (VIDEO / BACKEND).read_text(encoding='utf-8'), (VIDEO / HEADER).read_text(encoding='utf-8')
    for text, uses in (('vp_const_use_set(&s_vp_const_primary, hlsl);', 1), ('vp_const_use_set(&s_vp_const_use[slot], hlsl);', 1), ('vp_const_list_batch();', 1)):
        assert backend.count(text) == uses, text
    with tempfile.TemporaryDirectory(prefix='rsx-vp-const-', ignore_cleanup_errors=True) as directory:
        folder = Path(directory)
        if args.time:
            exe = build(folder, 'time', backend, header, environment, fast=False)
            for mode in (0, 1, 0, 1):
                print(f'mode {mode}:', run(exe, environment, mode, '--time').stdout.strip())
            return
        exe = build(folder, 'actual', backend, header, environment)
        wrong = lists_wrong(exe, environment, 1, 4000)
        assert not wrong, wrong
        total = {0: 0, 1: 0, 2: 0}
        reused = {0: 0, 1: 0, 2: 0}
        for seed in range(args.seeds):
            for mode in (0, 1, 2):
                why, numbers = records_wrong(exe, environment, mode, seed, args.records)
                assert not why, f'mode {mode}, seed {seed}: {why}'
                total[mode] += numbers['registers']
                reused[mode] += numbers['reused']
                assert reused[1] >= reused[0] or mode != 1, (seed, reused)
                assert (f'[VPCONST] mode={mode} ' in numbers['log']) == (mode > 0), (mode, numbers['log'][-300:])
                if mode == 2:
                    assert numbers['old_only'] == 0, numbers
                if mode == 1:
                    assert (numbers['listed'] > 0) == (seed % 6 != 5) and numbers['fallbacks'], numbers      # 5: the primary program can read each register
        assert total[1] * 2 < total[0] == total[2] and reused[1] >= reused[0] == reused[2] > 0, (total, reused)
        caught = 0
        if not args.no_mutants:
            def one(item):
                index, (name, (file, text, replacement)) = item
                source = backend if file == BACKEND else header
                assert source.count(text) == 1, (name, source.count(text))
                changed = source.replace(text, replacement)
                mutant = build(folder, f'mutant{index}', changed if file == BACKEND else backend, changed if file == HEADER else header, environment)
                why = lists_wrong(mutant, environment, 1, 1500)
                for seed in range(8):
                    if why:
                        break
                    why = records_wrong(mutant, environment, 1, seed, 3000)[0]
                if not why:      # right bits: does it use the slot of the record before as often as without the lists?
                    for seed in range(5, 8):      # 5: no program has a list
                        new, old = (records_wrong(mutant, environment, mode, seed, 3000)[1]['reused'] for mode in (1, 0))
                        why = why or (f'the slot before is used again {new} times, {old} without the lists' if new < old else '')
                return name, why
            with ThreadPoolExecutor(2) as pool:
                for name, why in pool.map(one, enumerate(MUTANTS.items())):
                    if not why:
                        raise RuntimeError('a broken version passes: ' + name)
                    caught += 1
                    print(f'rejected: {name} ({why[:110]})')
        print(f'PASS: 4000 program texts give the right lists; {args.seeds * args.records} records in each mode: each register that a draw can read has the bits of the title; '
              f'{total[0]} registers copied without the lists, {total[1]} with them; the slot before used again {reused[0]} and {reused[1]} times; {caught} broken versions rejected')


if __name__ == '__main__':
    main()
