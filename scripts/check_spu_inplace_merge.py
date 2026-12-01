"""Check SPU_INPLACE_MERGE: compile the production merge functions from
spu_dma.h into fixtures/spu_inplace_merge.c.in, which replays a job's
GET / PPU store / SPU change / PUT order, and reject source mutants that
drop a guard. Also check the DMA call sites, the context fields and the
snapshot release."""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent
SPU = ROOT / 'vendor/ps3recomp/runtime/spu'
FIXTURE = ROOT / 'scripts/fixtures/spu_inplace_merge.c.in'
BEGIN = '/* SPU_INPLACE_MERGE=1: a job'
END = 'static inline int mfc_do_transfer('

# Each removes one guard; the fixture must fail on every one.
MUTANTS = [
    ('copy-every-chunk', 'if (memcmp(ls + o, snap + o, 16)) memcpy(dst + o, ls + o, 16);',
     'memcpy(dst + o, ls + o, 16); if (0) {}'),
    ('changed-chunk-dropped', 'if (memcmp(ls + o, snap + o, 16)) memcpy(dst + o, ls + o, 16);',
     'if (memcmp(ls + o, snap + o, 16)) {}'),
    ('overwritten-record-kept', '            && spu->ipm[i].lsa < lsa + size)\n            spu->ipm[i].has = 0;',
     '            && spu->ipm[i].lsa < lsa + size)\n            {}'),
    ('address-offset-unchecked', 'if (lsa < gl || lsa + size > gl + gs || ea - ge != lsa - gl) continue;',
     'if (lsa < gl || lsa + size > gl + gs) continue;'),
    ('snapshot-offset-dropped', 'return spu->ipm[i].snap + (lsa - gl);', 'return spu->ipm[i].snap;'),
    ('image-filter-ignored', 'if (spu_ipm_image_ok(spu)) spu_ipm_learn(', 'if (1) spu_ipm_learn('),
    ('never-learned', 'if (spu_ipm_image_ok(spu)) spu_ipm_learn(', 'if (0) spu_ipm_learn('),
]


def require(cond, what):
    if not cond:
        raise SystemExit('FAIL source: ' + what)


def source_checks(dma, ctx, reg, chan):
    require(dma.count(BEGIN) == 1 and dma.index(BEGIN) < dma.index(END), 'merge block precedes mfc_do_transfer')
    require(dma.count('        memcpy(ls_ptr, ea_ptr, size);\n'
                      '        if (spu_ipm_on()) spu_ipm_note_get(spu, lsa, (uint32_t)ea, size, (const uint8_t*)ls_ptr);') == 1,
            'GET records the range right after the copy')
    require(dma.count('const uint8_t* ipm = spu_ipm_on() ? spu_ipm_put_snap(spu, lsa, (uint32_t)ea, size) : NULL;') == 1,
            'PUT looks the range up once, only with the switch')
    require(dma.count('spu_ipm_copy((uint8_t*)ea_ptr, (const uint8_t*)ls_ptr, size, ipm);') == 2,
            'both PUT copies (reserved-line and plain) go through spu_ipm_copy')
    require('memcpy(ea_ptr, ls_ptr, size);' not in dma, 'no PUT copy bypasses the merge')
    require('struct { uint32_t ea, lsa, size, cap; uint8_t* snap; int has; } ipm[64];' in ctx
            and 'uint32_t ipm_next;' in ctx, 'context holds SPU_IPM_RING records')
    require('#define SPU_IPM_RING 64u' in dma, 'ring size matches the context')
    require('free(ctx->ipm[i].snap);' in chan and 'SPU_MFC_RELEASE_EXTRA(ctx);' in reg
            and chan.index('#define SPU_MFC_RELEASE_EXTRA(ctx) spu_ipm_release(ctx)') < chan.index('#include "spu_mfc_registry.h"'),
            'spu_mfc_release frees the snapshots')
    for decl in ('uint64_t g_spu_ipm_keys[4096];', 'long long g_spu_ipm_stat[4];', 'long long g_spu_ipm_kept_puts;'):
        require(decl in chan, 'spu_channels.c defines ' + decl)
    require('#define SPU_IPM_KEYS 4096u' in dma, 'key table size matches its definition')


def build_run(out, name, block, env):
    d = out / name
    d.mkdir()
    src, exe = d / 'check.c', d / ('check.exe' if os.name == 'nt' else 'check')
    src.write_text(FIXTURE.read_text(encoding='utf-8').replace('@IPM_BLOCK@', block), encoding='utf-8')
    if os.name == 'nt' and not os.environ.get('CC'):
        cmd = [env['MV_CLANG'], '/nologo', '/O1', '/D_CRT_SECURE_NO_WARNINGS', str(src), '/Fe' + str(exe), '/Fo' + str(d) + os.sep]
    else:
        cmd = [env.get('CC', 'cc'), '-std=gnu11', '-O1', '-o', str(exe), str(src)]
    with (d / 'build.log').open('wb') as log:
        build = subprocess.run(cmd, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=300)
    if build.returncode:
        return dict(name=name, build=build.returncode, log=(d / 'build.log').read_text(encoding='utf-8', errors='replace')[-3000:])
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60,
                         env={k: v for k, v in env.items() if not k.startswith('SPU_')})
    return dict(name=name, build=0, run=run.returncode, out=(run.stdout + run.stderr).strip()[-600:],
                exe_sha256=hashlib.sha256(exe.read_bytes()).hexdigest())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, default=SPU / 'spu_dma.h')
    args = parser.parse_args()
    read = lambda p: p.read_text(encoding='utf-8').replace('\r\n', '\n')
    dma = read(args.source.resolve())
    source_checks(dma, read(SPU / 'spu_context.h'), read(SPU / 'spu_mfc_registry.h'), read(SPU / 'spu_channels.c'))
    block = dma[dma.index(BEGIN):dma.index(END)]
    env = os.environ.copy()
    if os.name == 'nt' and not env.get('CC'):
        sys.path.insert(0, str(ROOT / 'scripts'))
        from project import build_environment
        env = build_environment()
    stamp = datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ')
    out = ROOT / 'temp/checks' / ('spu-inplace-merge-' + stamp)
    out.mkdir(parents=True)
    results = [build_run(out, 'current', block, env)]
    ok = results[0].get('build') == 0 and results[0].get('run') == 0
    print(('PASS ' if ok else 'FAIL ') + 'current: ' + (results[0].get('out') or results[0].get('log', ''))[-300:])
    for name, old, new in MUTANTS:
        if block.count(old) != 1:
            print(f'FAIL mutant {name}: anchor found {block.count(old)} times'); ok = False; continue
        r = build_run(out, name, block.replace(old, new), env)
        results.append(r)
        caught = r.get('build') == 0 and r.get('run') == 1
        print(f"{'mutant' if caught else 'FAIL mutant'} {name} {'caught' if caught else 'NOT caught'}: "
              f"{[l for l in r.get('out', r.get('log', '')).splitlines() if l.startswith('FAIL')][:2]}")
        ok = ok and caught
    inputs = [args.source.resolve(), SPU / 'spu_context.h', SPU / 'spu_mfc_registry.h', SPU / 'spu_channels.c',
              FIXTURE, Path(__file__)]
    (out / 'result.json').write_text(json.dumps(dict(ok=ok, game_inputs=False, results=results,
        source_hashes={str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in inputs}), indent=2), encoding='utf-8')
    print('Evidence:', out)
    if not ok:
        sys.exit(1)
    print('PASS: SPU in-place merge contract and', len(MUTANTS), 'mutants rejected')


if __name__ == '__main__':
    main()
