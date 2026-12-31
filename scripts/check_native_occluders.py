"""Check the native occluder stage of the visibility job (src/motorstorm/visibility_occluders.c).

The fixture holds the same stage in plain steps, one operation of the SPU at a time, and authored bodies: boxes,
pyramids and sheets, also with an eye on a corner and with numbers near both ends of the range. Every byte of the
local store must be equal. Then come the inputs that the stage has to refuse, each with its cause and with the state
as it was before. Each broken version must fail with a message of the fixture.

The second fixture runs the adapter (visibility_occluders_adapter.cpp) beside stand-ins for the lifted functions and
the runtime: the three modes, each reason to run the lifted stage, the reads, the way past the idle test, and the
lines of the adapter: the mode at the first entry, and the totals at exit with each cause on its own line.

The third part runs the guard of --native-occluders in scripts/run.py as it is, with authored build records: a build
without the native visibility batch gets one line and exit code 2.

Exit codes. 0: every check ran and passed. 1: a check failed, a fixture does not compile, or there is no compiler.
3: the host has no FMA3. The stage fixture and its mutants did not run then; the launcher and adapter parts did.
"""
import ast
import contextlib
import io
import os
from pathlib import Path
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from types import SimpleNamespace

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
    'edge of a face not checked': ('if (word_at(ls, at.faces + 4 * i) >= edge_count) return refused(refusal, OCCLUDER_NO_INDEX);', 'if (word_at(ls, at.faces + 4 * i) > edge_count) return refused(refusal, OCCLUDER_NO_INDEX);', 'FAIL: a face with an edge that is not there'),
    'corner of an edge not checked': ('if (word_at(ls, at.edges + 4 * i) >= corner_count) return refused(refusal, OCCLUDER_NO_INDEX);', 'if (word_at(ls, at.edges + 4 * i) > corner_count) return refused(refusal, OCCLUDER_NO_INDEX);', 'FAIL: an edge with a corner that is not there'),
    'too many corners': ('|| corner_count > 45) return refused(refusal, OCCLUDER_NO_BODY);', ') return refused(refusal, OCCLUDER_NO_BODY);', 'FAIL: more corners than the buffer holds'),
    'table without a limit': ('if (!records || records > plane_places ||', 'if (!records ||', 'FAIL: more bodies than the table holds'),
    'state of a refusal': ('    memcpy(ls + stage_records, state, sizeof(state));\n    memcpy(ls + arena', '    memcpy(ls + arena', 'FAIL: a refusal leaves the state as it was'),
    'allocator of a refusal': ('    memcpy(ls + arena, words, sizeof(words));\n', '', 'FAIL: a refusal leaves the state as it was'),
    'side of a refusal': ('    memcpy(ls + stage_side, side, sizeof(side));\n', '', 'FAIL: a refusal leaves the state as it was'),
    'any float mode': ('g_spu_sf_simd_scope != 2 || !spu_sf_in_held_spu_mode()) return refused(refusal, OCCLUDER_NO_FLOAT_MODE);', '0) return refused(refusal, OCCLUDER_NO_FLOAT_MODE);', 'FAIL: without the mode of the SPU'),
    # The cause of a refusal is one cause.
    'cause of a refused read': ('!read(at.corners, word_at(ls, record + 20), 16 * corner_count, owner)) return refused(refusal, OCCLUDER_NO_MEMORY);',
                                '!read(at.corners, word_at(ls, record + 20), 16 * corner_count, owner)) return refused(refusal, OCCLUDER_NO_BODY);', 'FAIL: a read that fails'),
    'cause of an index': ('>= edge_count) return refused(refusal, OCCLUDER_NO_INDEX);', '>= edge_count) return refused(refusal, OCCLUDER_NO_LIST);', 'FAIL: a face with an edge that is not there'),
    'cause of a body': ('if (!face_count || !edge_count || !corner_count || corner_count > 45) return refused(refusal, OCCLUDER_NO_BODY);',
                        'if (!face_count || !edge_count || !corner_count || corner_count > 45) return refused(refusal, OCCLUDER_NO_MEMORY);', 'FAIL: a body without a face'),
}


# The adapter: scenario: (mode, text of the error or None, the lines with the totals at exit or None)
EXIT = '[native-occluders] exit '
SCENARIOS = {
    'off': ('0', None, [EXIT + 'completed=0 fallbacks=0 tests_skipped=0']),
    'native': ('1', None, [EXIT + 'completed=5 fallbacks=14 tests_skipped=1',
                           EXIT + 'fallbacks=2 reason=interrupt state', EXIT + 'fallbacks=1 reason=run state',
                           EXIT + 'fallbacks=2 reason=pending event', EXIT + 'fallbacks=1 reason=local-store watch',
                           EXIT + 'fallbacks=1 reason=caller', EXIT + 'fallbacks=2 reason=stack',
                           EXIT + 'fallbacks=1 reason=allocator', EXIT + 'fallbacks=1 reason=code',
                           EXIT + 'fallbacks=1 reason=body counts', EXIT + 'fallbacks=2 reason=memory page']),
    'shadow': ('shadow', None, [EXIT + 'completed=0 fallbacks=0 tests_skipped=0 shadow_compared=1']),
    'shadow-byte': ('shadow', 'NATIVE_OCCLUDERS_SHADOW_MISMATCH address=0x1BBE5 native=00 lifted=01', None),
    'shadow-register': ('shadow', 'NATIVE_OCCLUDERS_ERROR the lifted stage changed a saved register', None),
    'shadow-refused': ('shadow', None, [EXIT + 'completed=0 fallbacks=1 tests_skipped=0 shadow_compared=0', EXIT + 'fallbacks=1 reason=body counts']),
    'drain-fails': ('shadow', None, [EXIT + 'completed=0 fallbacks=1 tests_skipped=0 shadow_compared=0', EXIT + 'fallbacks=1 reason=lifted stage did not return']),
    'test-writes': ('shadow', 'NATIVE_OCCLUDERS_ERROR the test of hidden occluders changed something', None),
    'test-stops': ('shadow', 'NATIVE_OCCLUDERS_ERROR the test of hidden occluders stopped', None),
    'test-stops-later': ('shadow', 'NATIVE_OCCLUDERS_ERROR the test of hidden occluders stopped', None),
    'mode': ('2', 'MS_NATIVE_OCCLUDERS must be 0, shadow or 1', None),
}
ADAPTER_MUTANTS = {   # name: (original, replacement, scenario that must fail)
    'always on': ('if (!text || !std::strcmp(text, "0")) return Mode::reference;', 'if (!text || !std::strcmp(text, "0")) return Mode::native;', 'off'),
    'any value': ('        std::abort();\n    }();', '        return Mode::reference;\n    }();', 'mode'),
    'inside of an interrupt': ('ctx->irq_saved || ', '', 'native'),
    'without interrupts': ('ctx->irq_saved || !ctx->int_enable', 'ctx->irq_saved', 'native'),
    'stopped SPU': ('    if (ctx->status != SPU_STATUS_RUNNING) return Cause::run;\n', '', 'native'),
    'waiting list': ('ctx->list_stall_mask || ', '', 'native'),
    'pending event': ('ctx->list_stall_mask || (events & ctx->event_mask)', 'ctx->list_stall_mask || (events & 0)', 'native'),
    'watch': ('    if (g_spu_ls_watch_n > 0) return Cause::watch;\n', '', 'native'),
    'any caller': ('!= kReturn) return Cause::caller;', '== 1) return Cause::caller;', 'native'),
    'any stack': ('(stack & 15) || ', '', 'native'),
    'low stack': ('stack < kLowestStack || ', '', 'native'),
    'any allocator': ('arena < kBuffers || ', '', 'native'),
    'any code': ('    if (!game_visibility_occluders_code_matches(ctx)) return Cause::code;\n', '', 'native'),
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
    'refused in shadow': ('    if (!ran) { state().fallback(stage_cause(refused), bodies); return; }\n', '    (void)ran;\n', 'shadow-refused'),
    'drain not checked': ('    if ((ctx->pc & SPU_LS_MASK) != kReturn) { state().fallback(Cause::drain, bodies); return; }\n', '', 'drain-fails'),
    'test without a comparison': ('std::memcmp(before->ls_store, ctx->ls_store, sizeof(ctx->ls_store)) ||\n', 'false ||\n', 'test-writes'),
    'test that stops': ('        if (!next) fail("the test of hidden occluders stopped");\n', '        if (!next) break;\n', 'test-stops'),
    'test of other code': (' || !game_visibility_hidden_code_matches(ctx)', '', 'native'),
    'test on a foreign local store': (' || ctx->ls != ctx->ls_store || !game', ' || !game', 'native'),
    'into the test': ('kBehindTest = 0xf338', 'kBehindTest = 0xf328', 'native'),
    'a comparison for each occluder': ('        if (next == jobmod_056ac0eea1a6_e12270_spu_func_0000F084) next = game_original_visibility_hidden;\n', '', 'shadow'),
    # The lines of the adapter: the mode at the first entry, the totals at exit, each cause on its own.
    'no mode line': ('        std::fprintf(stderr, "[native-occluders] mode=%s\\n", mode == Mode::reference ? "0" : mode == Mode::native ? "1" : "shadow");\n', '', 'off'),
    'mode line without the mode': ('mode == Mode::reference ? "0" : mode == Mode::native ? "1" : "shadow"', 'mode == Mode::native ? "1" : "shadow"', 'off'),
    'no summary': ('        std::atexit(summary);\n', '', 'off'),
    'summary of shadow in mode 0': ('    if (s.mode == Mode::shadow) std::fprintf(stderr, " shadow_compared=%llu", s.compared.load());\n', '    std::fprintf(stderr, " shadow_compared=%llu", s.compared.load());\n', 'off'),
    'summary without shadow': ('    if (s.mode == Mode::shadow) std::fprintf(stderr, " shadow_compared=%llu", s.compared.load());\n', '', 'shadow'),
    'summary without the causes': ('            std::fprintf(stderr, "[native-occluders] exit fallbacks=%llu reason=%s\\n", count, cause_names[cause]);\n', '            (void)cause_names[cause];\n', 'native'),
    'fallback without a count': ('        const auto count = ++by_cause[unsigned(cause)];\n', '        const auto count = by_cause[unsigned(cause)].load();\n', 'native'),
    'one cause for the stage': ('    if (!cause && !run_native(ctx, &refused)) cause = stage_cause(refused);', '    if (!cause && !run_native(ctx, &refused)) cause = Cause::counts;', 'native'),
    'test skip not counted': ('    else ++s.tests_skipped;', '    else;', 'native'),
}

# The guard of --native-occluders in scripts/run.py.
LEVER_LINE = '[native-occluders] this build has no native visibility batch; the lever does nothing'
LEVER_REFUSED = 'Native occluder mode requires a --native-visibility-batch build that holds it; no process launched'
LEVER_CASES = {   # name: (lever, the build has the batch, the build holds the stage, the executable matches the record, exit code, lines)
    'off': ('0', False, False, True, 0, []),
    '1 on a build without the batch': ('1', False, False, True, 2, [LEVER_LINE]),
    'shadow on a build without the batch': ('shadow', False, False, True, 2, [LEVER_LINE]),
    '1 on a build with the batch': ('1', True, True, True, 0, []),
    'shadow on a build with the batch': ('shadow', True, True, True, 0, []),
    'a batch build of main': ('1', True, False, True, 1, [LEVER_REFUSED]),
    'another executable': ('1', True, True, False, 1, [LEVER_REFUSED]),
}
LEVER_MUTANTS = {
    'no line': ("            print('" + LEVER_LINE + "',file=sys.stderr)\n", ''),
    'no exit': ('            raise SystemExit(2)\n', '            pass\n'),
    'exit 1': ('            raise SystemExit(2)\n', '            raise SystemExit(1)\n'),
    'line on a batch build': ("        if not identity.get('native_visibility_batch'):\n", '        if True:\n'),
    'line for a lever that is off': ("    if args.native_occluders != '0':\n", "    if args.native_occluders != 'none':\n"),
}


def lever_guard(text):
    """The statement `if args.native_occluders != '0': ...` of one text of scripts/run.py."""
    body = next(node for node in ast.parse(text).body if isinstance(node, ast.FunctionDef) and node.name == 'main').body
    return next(node for node in body if isinstance(node, ast.If) and ast.unparse(node.test).startswith('args.native_occluders'))


def lever_launch(guard, case):
    """(exit code, printed lines) of the guard with one lever value and one build record."""
    lever, batch, holds, same_exe, _, _ = case
    record = {'native_visibility_batch': batch, 'sha256': 'abc'}
    if holds:
        record['native_occluders'] = batch
    namespace = {'args': SimpleNamespace(native_occluders=lever), 'sys': sys,
                 'admitted': {'build_identity': record, 'exe_sha256': 'abc' if same_exe else 'def'}}
    printed, code = io.StringIO(), 0
    try:
        with contextlib.redirect_stderr(printed):
            exec(compile(ast.Module(body=[guard], type_ignores=[]), 'scripts/run.py', 'exec'), namespace)
    except SystemExit as stop:   # the interpreter prints a text and exits with code 1
        code = stop.code if isinstance(stop.code, int) else 1
        if not isinstance(stop.code, int):
            printed.write(str(stop.code) + '\n')
    return code, printed.getvalue().splitlines()


def check_lever():
    good = True
    for name, case in LEVER_CASES.items():
        code, printed = lever_launch(lever_guard((ROOT / 'scripts/run.py').read_text(encoding='utf-8')), case)
        caught = (code, printed) == case[4:]
        good &= caught
        print(('launcher, ' if caught else 'FAIL launcher, ') + name + ': exit %d %s' % (code, ' | '.join(printed)[:150]))
    source = (ROOT / 'scripts/run.py').read_text(encoding='utf-8')
    for name, (old, new) in LEVER_MUTANTS.items():
        if source.count(old) != 1:
            caught, text = False, 'the text is there %d times' % source.count(old)
        else:
            guard = lever_guard(source.replace(old, new))
            results = [lever_launch(guard, case) for case in LEVER_CASES.values()]
            caught = results != [case[4:] for case in LEVER_CASES.values()]
            code, printed = results[1]   # the case of 1 on a build without the batch
            text = 'exit %d %s' % (code, ' | '.join(printed)[:150])
        good &= caught
        print(('broken launcher rejected: ' if caught else 'FAIL, broken launcher passes: ') + name + ': ' + text)
    return good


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
        """(passes, last line): the run of the fixture, the mode line once, and the lines with the totals at exit"""
        mode, error, exit_lines = SCENARIOS[name]
        try:
            done = subprocess.run([str(exe), name], cwd=exe.parent, env=dict(os.environ, MS_NATIVE_OCCLUDERS=mode),
                                  capture_output=True, text=True, errors='replace', timeout=120)
        except subprocess.TimeoutExpired:
            return False, 'does not end'
        text = done.stdout + done.stderr
        lines = text.strip().splitlines() or ['exit %d' % done.returncode]
        last = next((line for line in lines if 'FAIL' in line or 'NATIVE_OCCLUDERS' in line), lines[-1])[:150]
        passed = (done.returncode != 0 and error in text) if error else (done.returncode == 0 and 'PASS ' + name in text)
        # The lines of the adapter: the mode once at the first entry (none after a bad value), then the totals at exit.
        modes = text.count('[native-occluders] mode=')
        if passed and modes != (0 if name == 'mode' else 1):
            passed, last = False, 'mode lines: %d' % modes
        elif passed and name != 'mode' and '[native-occluders] mode=' + mode + '\n' not in text:
            passed, last = False, 'mode line: ' + next(line for line in lines if 'mode=' in line)
        printed = [line for line in lines if line.startswith(EXIT)]
        if passed and exit_lines is not None and printed != exit_lines:
            passed, last = False, 'at exit: ' + (' | '.join(printed)[:150] or 'no exit line')
        return passed, last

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
    if not check_lever():
        return 1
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
    good = check_adapter(base, compiler, windows)
    if 'SKIP' in text:   # a silent pass is not allowed: the stage fixture and its mutants did not run
        print('SKIP native occluders: no FMA3 on this host')
        return 3 if good else 1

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
    if not good or failed:
        return 1
    print('PASS native occluder stage, %d broken versions rejected' % (len(MUTANTS) + len(ADAPTER_MUTANTS) + len(LEVER_MUTANTS)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
