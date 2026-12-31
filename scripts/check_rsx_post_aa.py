"""RSX_POST_AA=fxaa: the finished picture goes to the display with smooth edges, and nothing else changes.

On Windows, frames of the complete backend on the software adapter (scripts/fixtures/rsx_post_aa_frames.c): white
blades on black. The pixels at the edges must come closer to the true share of white, all others keep their value, a
HUD of single pixels stays sharp, another pass reads the picture as it was drawn, and one state of the picture costs
one pass. Also when the picture changes between two reads, when the host turns the filter off and on, and at other
scales of the picture. Broken variants of the source must fail."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import subprocess
import sys
import tempfile

import check_rsx_res_scale as frames

INC, BACKEND = 'rsx_post_aa.inc', 'rsx_d3d12_backend.c'
MUTANTS = {
    'every pass reads the smoothed copy': (INC, 'if (dr->rt_off || !post_aa_on()) return 0;', 'if (!post_aa_on()) return 0;'),
    'a pass for each read': (INC, '        if (e->gen == r->gpu_generation) continue;\n', ''),
    'the copy of the first state': (INC, 'if (e->gen == r->gpu_generation) continue;', 'if (e->gen != ~0ull) continue;'),
    'the pipeline of the draw is lost': (INC, 'if (passes) s_d3d.cmd_list->lpVtbl->SetPipelineState(s_d3d.cmd_list, graphics);', '(void)graphics;'),
    'the size of the title': (INC, 'const u32 w = off_rt_host_w(r), h = off_rt_host_h(r);', 'const u32 w = r->w, h = r->h;'),
    'the views of a target that is gone': (INC, 'if (s_post_aa[i].src == target) s_post_aa[i].src = NULL;', '(void)target;'),
    'a target goes without a word': (BACKEND, '    post_aa_forget(r->res);\n', ''),
    'on for every value': (INC, "if (!text || !*text || !strcmp(text, \"0\")) return 0;", ''),
    'one table for the display and another pass': (BACKEND, '    if (srv_draw_smooths(a) != srv_draw_smooths(b)) return 0;\n', ''),
    'a shared table without the pass': (BACKEND, '                    dr->aa_mask = _pdr->aa_mask;\n', ''),
    'the edge on the wrong side': (INC, 'if (g1 >= g2) { across = -across;', 'if (g1 < g2) { across = -across;'),
    'no search along the edge': (INC, 'for (int i = 2; i < STEPS && !(r1 && r2); i++)', 'for (int i = STEPS; i < STEPS; i++)'),
}


def run(environment, exe, work, value, hardware=False):
    env = {k: v for k, v in environment.items() if not k.startswith(('RSX_', 'CELLMARK_', 'GCM_', 'D3D12_'))}
    env.update(RSX_HEADLESS='1')
    if not hardware:
        env['RSX_D3D12_WARP'] = '1'
    if value is not None:
        env['RSX_POST_AA'] = value
    result = subprocess.run([str(exe), 'fxaa' if value == 'fxaa' else 'off'], cwd=work, env=env, capture_output=True, text=True, errors='replace', timeout=300)
    notes = [line for line in result.stderr.splitlines() if line.startswith(('[bench]', '[POSTAA]'))]
    if result.returncode == 0:
        return '', notes
    lines = [line for line in result.stderr.splitlines() if line.startswith('FAIL')]
    return '\n'.join(lines[:12]) or f'exit {result.returncode}: ' + result.stderr[-1500:], notes


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--hardware', action='store_true', help='draw the frames on the graphics card')
    parser.add_argument('--no-mutants', action='store_true')
    parser.add_argument('--verbose', action='store_true', help='print the errors at the edges')
    args = parser.parse_args()
    if os.name != 'nt':
        print('SKIP post-process anti-aliasing: the D3D12 backend is for Windows')
        return 0
    import project
    environment = project.build_environment()
    fixture = 'rsx_post_aa_frames.c'
    with tempfile.TemporaryDirectory(prefix='rsx-post-aa-', ignore_cleanup_errors=True) as directory:
        root = Path(directory)
        exe = frames.build_frames(environment, root / 'frames', fixture=fixture)
        for value in (None, '0', 'fxaa', 'smaa'):
            failure, notes = run(environment, exe, root / 'frames', value, args.hardware)
            if args.verbose:
                print(value, *notes, sep='\n  ')
            assert not failure, f'RSX_POST_AA={value}:\n{failure}'
            assert (value == 'smaa') == any('must be 0, none, fxaa or fxaa-only' in line for line in notes), (value, notes)
        count = 0
        if not args.no_mutants:
            def one(item):
                index, (name, edit) = item
                work = root / f'mutant{index}'
                mutant = frames.build_frames(environment, work, frames.overlay(work, edit), fixture)
                return name, any(run(environment, mutant, work, value)[0] for value in ('fxaa', None))
            with ThreadPoolExecutor(4) as pool:
                for name, caught in pool.map(one, enumerate(MUTANTS.items())):
                    assert caught, 'accepted: ' + name
                    count += 1
    print(f'PASS post-process anti-aliasing: edges, flat pixels, HUD, other passes, switches and scales; {count} broken variants rejected')
    return 0


if __name__ == '__main__':
    sys.exit(main())
