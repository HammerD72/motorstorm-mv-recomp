"""Check the native occluder stage of the visibility job (src/motorstorm/visibility_occluders.c).

The fixture holds the same stage in plain steps, one operation of the SPU at a time, and authored bodies: boxes,
pyramids and sheets, also with an eye on a corner and with numbers near both ends of the range. Every byte of the
local store must be equal. Then come the inputs that the stage has to refuse, with the state as it was before.
Each broken version must fail with a message of the fixture.

The second fixture runs the adapter (visibility_occluders_adapter.cpp) beside stand-ins for the lifted functions and
the runtime: the three modes, each reason to run the lifted stage, the reads, and the way past the idle test.
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'src/motorstorm'
SPU = ROOT / 'vendor/ps3recomp/runtime/spu'
INCLUDES = (SOURCE, SPU, ROOT / 'vendor/ps3recomp/include', ROOT / 'vendor/ps3recomp/runtime/memory')
EQUAL = 'FAIL: local store'
MUTANTS = {   # name: (original, replacement, message)
    'side of each face': ('if (greater(_mm_setzero_si128(), dot(subtract(corner, eye), normal))) side = _mm_set1_epi32((int)0xbf800000u);',
                          'side = greater(_mm_setzero_si128(), dot(subtract(corner, eye), normal)) ? _mm_set1_epi32((int)0xbf800000u) : _mm_set1_epi32(0x3f800000);', EQUAL),
    'last byte of the flags': ('memset(flags, 0, 31);', 'memset(flags, 0, 32);', EQUAL),
    'inner edges stay': ('flags[edge] ^= 1;', 'flags[edge] = 1;', EQUAL),
    'outline turned round': ('subtract_product(a_zxy, b_yzx, multiply(a_yzx, b_zxy))', 'subtract_product(a_yzx, b_zxy, multiply(a_zxy, b_yzx))', EQUAL),
    'edges without the side': ('unit(multiply(cross, side))', 'unit(cross)', EQUAL),
    'fourth word of a normal': ('return with_fourth(multiply(normal, scale), normal);', 'return multiply(normal, scale);', EQUAL),
    'length without refinement': ('const __m128i scale = multiply_add(rest, multiply(guess, _mm_set1_epi32(0x3f000000)), guess);', 'const __m128i scale = guess; (void)rest;', EQUAL),
    'refinement of 1': ('_mm_set1_epi32(0x3f800001)', '_mm_set1_epi32(0x3f800000)', EQUAL),
    'sum in another order': ('const __m128i xy = multiply_add(_mm_shuffle_epi32(a, 0x39), _mm_shuffle_epi32(b, 0x39), x);\n    return splat(multiply_add(_mm_shuffle_epi32(a, 0x4e), _mm_shuffle_epi32(b, 0x4e), xy));',
                             'const __m128i xy = multiply_add(_mm_shuffle_epi32(a, 0x4e), _mm_shuffle_epi32(b, 0x4e), x);\n    return splat(multiply_add(_mm_shuffle_epi32(a, 0x39), _mm_shuffle_epi32(b, 0x39), xy));', EQUAL),
    'results of the host': ('(__builtin_expect(_mm_movemask_epi8(spu_sf_fast_bad(result)) == 0, 1) ? (result) : spu__sf_ld(exact))',
                            '((void)(exact), (result))', EQUAL),
    'farthest corner starts anew': ('__m128i farthest = quad_at(ls, stage_farthest), distance', '__m128i farthest = _mm_setzero_si128(), distance', EQUAL),
    'nearest corner': ('if (greater(further, distance)) {', 'if (greater(distance, further) || !planes) {', EQUAL),
    'equal distances': ('greater(to_p, to_q);', '!greater(to_q, to_p);', EQUAL),
    'front from the eye': ('plane_through(front, farthest)', 'plane_through(front, eye)', EQUAL),
    'front not kept': ('    put_quad(ls, stage_front, front);\n', '', EQUAL),
    'order of the faces': ('        put_word(ls, stage_order + 4 * face, face);\n', '', EQUAL),
    'number of planes': ('put_word(ls, place + place_count, planes);', 'put_word(ls, place + place_count, planes - 1);', EQUAL),
    'fifteen faces': ('if (face_count > 15 || edge_count > 31) continue;', 'if (face_count > 11 || edge_count > 31) continue;', EQUAL),
    'one more edge': ('edge_count > 31) continue;', 'edge_count > 32) continue;', 'FAIL'),
    'words not in a circle': ('((address + 12) & 15)', '12', EQUAL),
    'list not kept': ('    put_quad(ls, stage_records, list);\n', '', EQUAL),
    'room for the edges': ('_mm_set1_epi32(248)', '_mm_set1_epi32(232)', EQUAL),
    'allocator not moved': ('    put_word(ls, arena + 12, first(base) + end);\n', '', EQUAL),
    'part of a list': ('_mm_and_si128(_mm_add_epi32(bytes, _mm_set1_epi32(15)), _mm_set1_epi32(-16))', 'bytes', 'FAIL'),
    'edge of a face not checked': ('if (word_at(ls, at.faces + 4 * i) >= edge_count) return 0;', 'if (word_at(ls, at.faces + 4 * i) > edge_count) return 0;', 'FAIL: a face with an edge that is not there'),
    'corner of an edge not checked': ('if (word_at(ls, at.edges + 4 * i) >= corner_count) return 0;', 'if (word_at(ls, at.edges + 4 * i) > corner_count) return 0;', 'FAIL: an edge with a corner that is not there'),
    'too many corners': ('|| corner_count > 45) return 0;', ') return 0;', 'FAIL: more corners than the buffer holds'),
    'table without a limit': ('if (!records || records > plane_places ||', 'if (!records ||', 'FAIL: more bodies than the table holds'),
    'state of a refusal': ('    memcpy(ls + stage_records, state, sizeof(state));\n    memcpy(ls + arena', '    memcpy(ls + arena', 'FAIL: a refusal leaves the state as it was'),
    'allocator of a refusal': ('    memcpy(ls + arena, words, sizeof(words));\n', '', 'FAIL: a refusal leaves the state as it was'),
    'side of a refusal': ('    memcpy(ls + stage_side, side, sizeof(side));\n', '', 'FAIL: a refusal leaves the state as it was'),
    'any float mode': ('g_spu_sf_simd_scope != 2 || !spu_sf_in_held_spu_mode()) return 0;', '0) return 0;', 'FAIL: without the mode of the SPU'),
}


# The adapter: scenario: (mode, text of a good run or None, text of the error or None)
SCENARIOS = {
    'off': ('0', None), 'native': ('1', None), 'shadow': ('shadow', None),
    'shadow-byte': ('shadow', 'NATIVE_OCCLUDERS_SHADOW_MISMATCH address=0x1BBE5 native=00 lifted=01'),
    'shadow-register': ('shadow', 'NATIVE_OCCLUDERS_ERROR the lifted stage changed a saved register'),
    'shadow-refused': ('shadow', None),
    'test-writes': ('shadow', 'NATIVE_OCCLUDERS_ERROR the test of hidden occluders changed something'),
    'test-stops': ('shadow', 'NATIVE_OCCLUDERS_ERROR the test of hidden occluders stopped'),
    'test-stops-later': ('shadow', 'NATIVE_OCCLUDERS_ERROR the test of hidden occluders stopped'),
    'mode': ('2', 'MS_NATIVE_OCCLUDERS must be 0, shadow or 1'),
}
ADAPTER_MUTANTS = {   # name: (original, replacement, scenario that must fail)
    'always on': ('if (!text || !std::strcmp(text, "0")) return Mode::reference;', 'if (!text || !std::strcmp(text, "0")) return Mode::native;', 'off'),
    'any value': ('        std::abort();\n    }();', '        return Mode::reference;\n    }();', 'mode'),
    'inside of an interrupt': ('ctx->irq_saved || ', '', 'native'),
    'without interrupts': ('ctx->irq_saved || !ctx->int_enable', 'ctx->irq_saved', 'native'),
    'stopped SPU': ('    if (ctx->status != SPU_STATUS_RUNNING) return "run state";\n', '', 'native'),
    'waiting list': ('ctx->list_stall_mask || ', '', 'native'),
    'pending event': ('ctx->list_stall_mask || (events & ctx->event_mask)', 'ctx->list_stall_mask || (events & 0)', 'native'),
    'watch': ('    if (g_spu_ls_watch_n > 0) return "local-store watch";\n', '', 'native'),
    'any caller': ('!= kReturn) return "caller";', '== 1) return "caller";', 'native'),
    'any stack': ('(stack & 15) || ', '', 'native'),
    'low stack': ('stack < kLowestStack || ', '', 'native'),
    'any allocator': ('arena < kBuffers || ', '', 'native'),
    'any code': ('    if (!game_visibility_occluders_code_matches(ctx)) return "code";\n', '', 'native'),
    'no alias': ('    address = sysmem_spu_alias_fixup(address);\n', '', 'native'),
    'unknown page': ('>> (page & 7) & 1)) return 0;', '>> (page & 7) & 1)) continue;', 'native'),
    'first page only': ('{address >> 16, static_cast<uint32_t>(last >> 16)}', '{address >> 16, address >> 16}', 'native'),
    'merge keeps the buffers': ('    if (end > first) spu_ipm_invalidate(ctx, first, end - first);\n', '    (void)end; (void)first;\n', 'native'),
    'merge forgets too much': ('spu_ipm_invalidate(ctx, first, end - first)', 'spu_ipm_invalidate(ctx, first, end - first + 16)', 'native'),
    'no return': ('    SPU_RET(ctx);\n', '', 'native'),
    'shadow without a comparison': ('        std::fprintf(stderr, "NATIVE_OCCLUDERS_SHADOW_MISMATCH', '        continue;\n        std::fprintf(stderr, "NATIVE_OCCLUDERS_SHADOW_MISMATCH', 'shadow-byte'),
    'shadow compares the dead frame': ('(i >= stack - kFrame && i < stack)', '(i > stack && i < stack)', 'shadow'),
    'shadow compares the link slot': (' || (i >= stack + 16 && i < stack + 32)', '', 'shadow'),
    'shadow without registers': ('std::memcmp(&before->gpr[80], &ctx->gpr[80], 48 * sizeof(ctx->gpr[0]))) fail("the lifted stage', 'false) fail("the lifted stage', 'shadow-register'),
    'refused in shadow': ('    if (!ran) { ++state().fallbacks; return; }\n', '    (void)ran;\n', 'shadow-refused'),
    'test without a comparison': ('std::memcmp(before->ls_store, ctx->ls_store, sizeof(ctx->ls_store)) ||\n', 'false ||\n', 'test-writes'),
    'test that stops': ('        if (!next) fail("the test of hidden occluders stopped");\n', '        if (!next) break;\n', 'test-stops'),
    'test of other code': (' || !game_visibility_hidden_code_matches(ctx)', '', 'native'),
    'test on a foreign local store': (' || ctx->ls != ctx->ls_store || !game', ' || !game', 'native'),
    'into the test': ('kBehindTest = 0xf338', 'kBehindTest = 0xf328', 'native'),
    'a comparison for each occluder': ('        if (next == jobmod_056ac0eea1a6_e12270_spu_func_0000F084) next = game_original_visibility_hidden;\n', '', 'shadow'),
}


def check_adapter(base, compiler, windows):
    source = (SOURCE / 'visibility_occluders_adapter.cpp').read_text(encoding='utf-8')
    if not windows:
        compiler = os.environ.get('CXX') or shutil.which('c++') or compiler

    def build(name, text):
        folder = base / ('adapter-' + name.replace(' ', '-'))
        folder.mkdir(parents=True)
        (folder / 'visibility_occluders_adapter.cpp').write_text(text, encoding='utf-8', newline='\n')
        exe = folder / ('fixture.exe' if windows else 'fixture')
        fixture = folder / 'fixture.cpp'
        shutil.copyfile(ROOT / 'scripts/fixtures/native_occluders_adapter.cpp', fixture)
        includes = (folder, *INCLUDES)
        if windows:
            command = [compiler, '/nologo', '/std:c++20', '/O2', '/EHsc', '/UNDEBUG', '/D_CRT_SECURE_NO_WARNINGS', '/DSPU_LS_PROBES=0',
                       *('/I' + str(p) for p in includes), str(fixture), '/Fo' + str(folder) + os.sep, '/Fe:' + str(exe)]
        else:
            command = [compiler, '-std=c++20', '-O2', '-UNDEBUG', '-DSPU_LS_PROBES=0', *('-I' + str(p) for p in includes), str(fixture), '-o', str(exe)]
        built = subprocess.run(command, cwd=folder, capture_output=True, text=True, errors='replace')
        return (exe, '') if not built.returncode else (None, (built.stdout + built.stderr)[-3000:])

    def scenario(exe, name):
        """(passes, last line)"""
        mode, error = SCENARIOS[name]
        try:
            done = subprocess.run([str(exe), name], cwd=exe.parent, env=dict(os.environ, MS_NATIVE_OCCLUDERS=mode),
                                  capture_output=True, text=True, errors='replace', timeout=120)
        except subprocess.TimeoutExpired:
            return False, 'does not end'
        text = done.stdout + done.stderr
        lines = text.strip().splitlines() or ['exit %d' % done.returncode]
        last = next((line for line in lines if 'FAIL' in line or 'NATIVE_OCCLUDERS' in line), lines[-1])[:150]
        return (done.returncode != 0 and error in text) if error else (done.returncode == 0 and 'PASS ' + name in text), last

    exe, text = build('actual', source)
    if not exe:
        print('FAIL adapter does not compile\n' + text)
        return False
    good = True
    for name in SCENARIOS:
        passes, last = scenario(exe, name)
        good &= passes
        print(('adapter, ' if passes else 'FAIL adapter, ') + name + ': ' + last)

    def broken(item):
        name, (old, new, where) = item
        if source.count(old) != 1:
            return name, False, 'the text is there %d times' % source.count(old)
        exe, text = build(name, source.replace(old, new))
        if not exe:
            return name, False, 'does not compile: ' + text[-300:]
        passes, last = scenario(exe, where)
        return name, not passes, last

    with ThreadPoolExecutor(max(1, min(8, (os.cpu_count() or 2) // 2))) as pool:
        for name, caught, text in pool.map(broken, ADAPTER_MUTANTS.items()):
            good &= caught
            print(('broken adapter rejected: ' if caught else 'FAIL, broken adapter passes: ') + name + ': ' + text)
    return good


def main():
    windows = os.name == 'nt'
    compiler = os.environ.get('MV_CLANG') or os.environ.get('CC') or shutil.which('clang-cl' if windows else 'cc')
    if not compiler:
        raise SystemExit('Set MV_CLANG or CC to a C compiler')
    base = ROOT / 'build/self-tests/native-occluders'
    shutil.rmtree(base, ignore_errors=True)

    def attempt(name, text):
        """(return code, output) of the fixture with this source."""
        folder = base / name.replace(' ', '-')
        folder.mkdir(parents=True)
        unit = folder / 'visibility_occluders.c'
        unit.write_text(text, encoding='utf-8', newline='\n')
        exe = folder / ('fixture.exe' if windows else 'fixture')
        files = [str(unit), str(SPU / 'spu_float_simd.c'), str(ROOT / 'scripts/fixtures/native_occluders.c')]
        if windows:
            command = [compiler, '/nologo', '/std:c17', '/O2', '/fp:strict', '/UNDEBUG', '/D_CRT_SECURE_NO_WARNINGS', '/DSPU_LS_PROBES=0',
                       *('/I' + str(p) for p in INCLUDES), *files, '/Fo' + str(folder) + os.sep, '/Fe:' + str(exe)]
        else:
            command = [compiler, '-std=gnu17', '-O2', '-UNDEBUG', '-ffp-contract=off', '-frounding-math', '-DSPU_LS_PROBES=0',
                       *('-I' + str(p) for p in INCLUDES), *files, '-o', str(exe), '-lm']
        built = subprocess.run(command, cwd=folder, capture_output=True, text=True, errors='replace')
        if built.returncode:
            return built.returncode, 'does not compile\n' + (built.stdout + built.stderr)[-3000:]
        try:
            done = subprocess.run([str(exe)], cwd=folder, capture_output=True, text=True, errors='replace', timeout=300)
        except subprocess.TimeoutExpired:
            return 1, 'does not end'
        return done.returncode, done.stdout + done.stderr

    source = (SOURCE / 'visibility_occluders.c').read_text(encoding='utf-8')
    code, text = attempt('actual', source)
    print(text.strip()[-3000:])
    if code or not ('PASS occluder stage' in text or 'SKIP' in text):
        print('FAIL actual', code)
        return 1
    if 'SKIP' in text:
        return 0

    def broken(item):
        name, (old, new, message) = item
        if source.count(old) != 1:
            return name, False, 'the text is there %d times' % source.count(old)
        code, text = attempt(name, source.replace(old, new))
        return name, code != 0 and message in text, text.strip().splitlines()[-1][:150] if text.strip() else 'exit %d' % code

    failed = 0
    with ThreadPoolExecutor(max(1, min(8, (os.cpu_count() or 2) // 2))) as pool:
        for name, caught, text in pool.map(broken, MUTANTS.items()):
            failed += not caught
            print(('broken version rejected: ' if caught else 'FAIL, broken version passes: ') + name + ': ' + text)
    if not check_adapter(base, compiler, windows) or failed:
        return 1
    print('PASS native occluder stage, %d broken versions rejected' % (len(MUTANTS) + len(ADAPTER_MUTANTS)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
