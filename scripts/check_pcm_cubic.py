"""Authored rational oracle and FP/transaction controls for native PCM DSP, and
the context admission cases of its adapter."""
from fractions import Fraction as F
from pathlib import Path
import hashlib
import itertools
import json
import math
import os
import random
import shutil
import struct
import subprocess
import time

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'temp/checks' / ('pcm-cubic-' + str(time.time_ns()))
OUT.mkdir(parents=True)
report = {'qualification': 'Authored typed DSP controls, not original-job or native-game acceptance.', 'commands': [], 'runs': []}


def bits(f): return struct.unpack('<I', struct.pack('<f', f))[0]
def value(b):
    exponent = (b >> 23) & 255
    if not exponent: return F(0)
    assert exponent < 255
    return (-1 if b >> 31 else 1) * F((b & 0x7fffff) | 0x800000) * F(2) ** (exponent - 150)


def rounded(x):
    if not x: return 0
    sign = 0x80000000 if x < 0 else 0
    x = abs(x)
    exponent = x.numerator.bit_length() - x.denominator.bit_length()
    if x < F(2) ** exponent: exponent -= 1
    if exponent < -126: return 0
    assert exponent <= 127, 'oracle corpus exceeds admitted range'
    significand = int(x / (F(2) ** (exponent - 23)))
    return sign | ((exponent + 127) << 23) | (significand - 0x800000)


def add(a, b): return rounded(value(a) + value(b))
def sub(a, b): return rounded(value(a) - value(b))
def mul(a, b): return rounded(value(a) * value(b))
def fma(a, b, c): return rounded(value(a) * value(b) + value(c))


def oracle(pcm, state, count):
    positions, step = state[:16], state[16:]
    result = []
    half = bits(.5)
    for block in range(count // 16):
        for p in positions:
            i = int(value(p)); t = sub(p, rounded(F(i)))
            a, b, c, d = [rounded(F(pcm[i + k], 32768)) for k in range(4)]
            tangent = mul(sub(c, a), half)
            difference = sub(b, c)
            first = add(tangent, difference)
            cubic = fma(sub(d, b), half, add(difference, first))
            quadratic = add(first, cubic)
            nested = rounded(value(t) * value(cubic) - value(quadratic))
            result.append(fma(t, fma(t, nested, tangent), b))
        last = positions[12:]
        positions = []
        for group in range(4):
            last = [add(p, s) for p, s in zip(last, step)]
            positions.extend(last)
    return positions + step, result


def demand(state, blocks):
    """The source samples that a run reads, from every position it takes, or 0 if one of them is negative."""
    positions, step, highest = state[:16], state[16:], 0
    for block in range(max(blocks, 1)):
        if any(p >> 31 and p << 1 & 0xffffffff for p in positions): return 0
        highest = max(highest, *(int(value(p)) for p in positions))
        last = positions[12:]
        positions = []
        for group in range(4):
            last = [add(p, s) for p, s in zip(last, step)]
            positions.extend(last)
    return highest + 4


def command(args, env):
    p = subprocess.run(list(map(str, args)), env=env, capture_output=True, text=True, timeout=90)
    report['commands'].append({'argv': list(map(str, args)), 'returncode': p.returncode, 'stdout': p.stdout, 'stderr': p.stderr})
    (OUT/'result.json').write_text(json.dumps(report, indent=2))
    assert p.returncode == 0, f'Command failed; see {OUT / "result.json"}'


def build(core, label):
    folder = OUT / label; folder.mkdir()
    sources = [ROOT/'scripts/fixtures/pcm_cubic.cpp', ROOT/'src/motorstorm/native_cpu.cpp', core]
    objects = []
    for n, source in enumerate(sources):
        obj = folder / (str(n) + ('.obj' if os.name == 'nt' else '.o')); objects.append(obj)
        if os.name == 'nt':
            cmd = [CC, '/nologo', '/std:c++20', '/EHsc', '/O2', '/MDd', '/UNDEBUG', '/I'+str(ROOT/'src/motorstorm'), '/clang:-ffp-contract=off', '/clang:-fno-strict-aliasing', '/c', source, '/Fo'+str(obj)]
            # As in src/motorstorm/native_world.cmake: without /fp:strict the compiler may move float operations
            # out of the part that runs in the mode of the guest.
            if n == 2: cmd += ['/arch:AVX2', '/fp:strict']
        else:
            cmd = [CC, '-std=c++20', '-O2', '-UNDEBUG', '-frounding-math', '-ffp-contract=off', '-fno-strict-aliasing', '-I'+str(ROOT/'src/motorstorm'), '-c', source, '-o', obj]
            if n == 2: cmd += ['-mavx2', '-mfma']
        command(cmd, ENV)
    exe = folder / ('test.exe' if os.name == 'nt' else 'test')
    command([CC, *objects, '/MDd', '/Fe'+str(exe)] if os.name == 'nt' else [CC, *objects, '-o', exe], ENV)
    return exe


def output(args, env):
    p = subprocess.run(list(map(str, args)), env=env, capture_output=True, text=True, timeout=90)
    report['commands'].append({'argv': list(map(str, args)), 'returncode': p.returncode, 'stdout': p.stdout, 'stderr': p.stderr})
    (OUT/'result.json').write_text(json.dumps(report, indent=2))
    assert p.returncode == 0, f'Command failed; see {OUT / "result.json"}'
    return p.stdout.strip()


ENV = dict(os.environ)
if os.name == 'nt':
    from project import build_environment
    ENV = build_environment(); CC = ENV['MV_CLANG']
else: CC = shutil.which('c++')
assert CC


def admission():
    """The context tests of prepare() in pcm_cubic_adapter.cpp. RUNNING and the
    STOPPED of the lifted job runner are admitted. Every other status and a
    local store that is not the private one are refused."""
    includes = [('/I' if os.name == 'nt' else '-I') + str(path) for path in
                (ROOT/'src/motorstorm', ROOT/'vendor/ps3recomp/runtime/spu', ROOT/'vendor/ps3recomp/include')]
    text = (ROOT/'src/motorstorm/pcm_cubic_adapter.cpp').read_text(encoding='utf-8')
    start = 'const char* prepare(spu_context* ctx, Prepared& p) {'
    end = '    if (ctx->image_id <= 0 || spu_lookup(0x9d5c, ctx->image_id)'
    if text.count(start) != 1 or text.count(end) != 1:
        raise AssertionError('admission anchors of pcm_cubic_adapter.cpp must be found once')
    block = text[text.index(start) + len(start):text.index(end)].replace('\r\n', '\n')
    marker = '/*@admission@*/'
    template = (ROOT/'scripts/fixtures/pcm_cubic_admission.cpp').read_text(encoding='utf-8')
    if template.count(marker) != 1:
        raise AssertionError('admission marker must be found once')
    refused = {'stopped-by-stop': 'ctx_status', 'stopped-by-halt': 'ctx_status', 'waiting-channel': 'ctx_status',
               'ls': 'ctx_ls', 'null': 'ctx_null'}

    def build(name, lines):
        folder = OUT/('admission-'+name); folder.mkdir()
        source = folder/'pcm_cubic_admission.cpp'
        source.write_text(template.replace(marker, 'const char* admission(spu_context* ctx, Prepared& p) {\n' + lines + '\n    return nullptr;\n}'), encoding='utf-8', newline='\n')
        exe = folder/('test.exe' if os.name == 'nt' else 'test')
        if os.name == 'nt':
            command([CC, '/nologo', '/std:c++20', '/EHsc', '/O2', '/MDd', '/UNDEBUG', *includes, source, '/Fe'+str(exe)], ENV)
        else:
            command([CC, '-x', 'c++', '-std=c++17', '-O2', '-UNDEBUG', *includes, source, '-o', exe], ENV)
        return exe

    produced = build('production', block)
    cases = []
    for state, expected in [(state, 'admitted') for state in ('running', 'stopped')] + sorted(refused.items()):
        line = output([produced, state], ENV)
        assert line == expected, f'{state}: expected {expected}, got {line}'
        cases.append({'state': state, 'reason': line})
    # Each mutant admits or refuses one state wrongly. The fixture must report that state.
    status = 'ctx->status != SPU_STATUS_RUNNING && ctx->status != SPU_STATUS_STOPPED'
    mutants = {
        'running-only': (status, 'ctx->status != SPU_STATUS_RUNNING', 'stopped', 'ctx_status'),
        'stopped-by-stop-admitted': (status, status + ' && ctx->status != SPU_STATUS_STOPPED_BY_STOP', 'stopped-by-stop', 'admitted'),
        'stopped-by-halt-admitted': (status, status + ' && ctx->status != SPU_STATUS_STOPPED_BY_HALT', 'stopped-by-halt', 'admitted'),
        'waiting-channel-admitted': (status, status + ' && ctx->status != SPU_STATUS_WAITING_CHANNEL', 'waiting-channel', 'admitted'),
        'ls-unchecked': ('if (ctx->ls != ctx->ls_store) return "ctx_ls";', '', 'ls', 'admitted'),
    }
    for name, (before, after, state, expected) in mutants.items():
        if block.count(before) != 1:
            raise AssertionError('admission mutant %s: anchor found %d times' % (name, block.count(before)))
        line = output([build(name, block.replace(before, after)), state], ENV)
        assert line == expected, f'admission mutant {name} escaped: {state} gave {line}, expected {expected}'
    report['admission'] = {'cases': cases, 'mutants': list(mutants)}
    print(f'PASS admission: RUNNING and STOPPED admitted, {len(refused)} states refused, {len(mutants)} mutants rejected')
core = ROOT/'src/motorstorm/pcm_cubic.cpp'
report['sources'] = {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest() for p in [core, core.with_suffix('.h'), ROOT/'scripts/fixtures/pcm_cubic.cpp']}
native = build(core, 'native')
mutant = OUT/'mutant.cpp'
text = core.read_text(); old = '_mm256_fmadd_ps(t, square, b)'
assert text.count(old) == 1
mutant.write_text(text.replace(old, '_mm256_add_ps(_mm256_mul_ps(t, square), b)'))
wrong = build(mutant, 'unfused')
rng = random.Random(288)
pcm = [rng.randrange(-32768, 32768) for _ in range(4096)]
cases = []
for seed in range(10):
    state = [bits(rng.uniform(2, 256)) for _ in range(16)] + [bits(s) for s in (.25, .5, 1., 2.)]
    cases.append(('random'+str(seed), state, 256, 0, pcm))
cases += [('zeros', [0]*20, 64, 0, [0]*4096), ('negative-zero', [0x80000000]*20, 16, 0, pcm),
          ('subnormal', [1]*20, 16, 0, pcm), ('empty', [0]*20, 0, 0, pcm)]
# Positions so small that a product can end below 2^-126. Such a result is zero, and the guest has one zero.
faint = [300, 0, -7, 12000] + [rng.choice((0, 0, 1, -1, rng.randrange(-32768, 32768))) for _ in range(4092)]
for exponent in (-30, -45, -60, -90, -113, -120, -126):
    state = [bits(rng.uniform(1, 2) * 2.0 ** exponent) for _ in range(16)] + [bits(2.0 ** exponent), 0, bits(2.0 ** -126), 1]
    cases.append(('tiny' + str(exponent), state, 48, 0, faint))
    # With these four samples only products are left beside the second sample. A product below 2^-126 is zero, and
    # a sample that is one step off shows a product that was not taken as zero.
    cases.append(('level' + str(exponent), state, 16, 0, [0, 100, 0, -500] * 1024))
# Sounds as the game plays them: 64 blocks, a rate over 48000 as the distance of two samples, from the first sample on.
for rate in (44100, 48000, 95999, 1):
    distance = mul(bits(float(rate)), 0x37aec33e)
    group = [0]
    while len(group) < 4: group.append(add(group[-1], distance))
    step = [mul(distance, bits(4.0))] * 4
    state = list(group)
    while len(state) < 16: state += [add(p, s) for p, s in zip(state[-4:], step)]
    cases.append((f'sound-{rate}', state + step, 1024, 0, pcm))
# The largest sums of four samples.
loud = [32767 if n % 2 else -32768 for n in range(4096)]
cases += [(f'loud-{seed}', [bits(rng.uniform(0, 3000)) for _ in range(16)] + [bits(rng.uniform(0, 4))] * 4, 128, 0, loud) for seed in range(2)]
# Whole positions 0 to 63: the last one needs the sample with the number 66.
exact = [bits(float(n)) for n in range(16)] + [bits(4.0)] * 4
cases.append(('the-whole-source', exact, 64, 0, pcm[:67]))
valid = [bits(4)]*16 + [bits(1)]*4
for name, state, count, flags, source in [
    ('nan', [0x7fc00001]+valid[1:], 16, 1, pcm),
    ('infinity-step', valid[:16]+[0x7f800000]*4, 16, 1, pcm),
    ('negative-position', [bits(-1)]+valid[1:], 16, 1, pcm),
    ('late-failure', valid[:16]+[bits(2048)]*4, 32, 1, pcm),
    ('one-sample-less', exact, 64, 1, pcm[:66]),
    ('output-alias-state', valid, 16, 3, pcm),
    ('output-alias-pcm', valid, 16, 5, pcm),
    ('short-source', [0]*20, 16, 1, pcm[:3]),
    ('partial-group', valid, 17, 1, pcm)]: cases.append((name, state, count, flags, source))

accepted = []
mutant_differences = 0
for n, (name, state, count, flags, source) in enumerate(cases):
    path = OUT/(name+'.bin')
    path.write_bytes(struct.pack('<III20I', len(source), count, flags, *state) + struct.pack('<'+'h'*len(source), *source))
    expected_state, expected_output = (state, [0xcdcdcdcd]*count) if flags else oracle(source, state, count)
    expected = struct.pack('<'+'I'*(21+count), bool(flags), *expected_state, *expected_output)
    for rounding, flush in itertools.product((0, 0x2000, 0x4000, 0x6000), (0, 0x40, 0x8000, 0x8040)):
        out = OUT/'output.bin'; csr = rounding | flush | 0x3f
        command([native, path, out, hex(csr)], ENV)
        assert out.read_bytes() == expected, f'{name} disagrees with rational oracle at MXCSR {csr:X}'
        report['runs'].append({'case': name, 'mxcsr': csr, 'matched': True})
    if not flags: accepted.append((path, expected))
    if not flags and count:
        out = OUT/'mutant-output.bin'; command([wrong, path, out, '0'], ENV)
        mutant_differences += out.read_bytes() != expected
assert mutant_differences, 'Unfused arithmetic mutant escaped'

# The window comes from the first positions and the steps: the largest position in whole samples, and for each step
# the largest one rounded up. It must hold every sample that the run reads. A run that reads before the first sample
# has no window.
states = []
for n in range(600):
    kind, blocks = n % 6, rng.choice((0, 1, 2, 3, 17, 63, 64))
    rate = rng.uniform(0, 4) if kind != 4 else rng.randrange(1, 192000) / 48000
    state = [bits(rng.choice((0, rng.uniform(0, 4000)))) for _ in range(16)] + [bits(rng.choice((rate, rng.uniform(0, 9), rng.randrange(9)))) for _ in range(4)]
    if kind == 1: state[16 + rng.randrange(4)] = bits(-rng.choice((rng.uniform(0, 1), rng.uniform(0, 16), 1000 / 256)))
    if kind == 2: state[16:] = [bits(-rng.uniform(0, 16) if rng.randrange(3) else 0) for _ in range(4)]
    if kind == 3: state = [rng.choice((0, 0x80000000, 1, bits(2.0 ** -rng.randrange(20, 126)), bits(5))) for _ in range(20)]
    if kind == 5:   # one lane lands on the first sample, or one step before it
        lane, count = rng.randrange(4), max(4 * (blocks - 1), 1)
        state[12 + lane], state[16 + lane] = bits(count * 0.25), bits(-0.25 if n % 12 == 5 else -0.25 - 0.25 / count)
    states.append((state, blocks))
needed = [demand(*entry) for entry in states]
strange = [([bad] + [0]*19, 4) for bad in (0x7f800000, 0xff800000, 0x7fc00000, 0x4b800000, 0x80000001, bits(-1))]
strange += [([0]*16 + [bad, 0, 0, 0], 4) for bad in (0x7f800000, 0xff800000, 0x7fc00000, 0xffc00000, 0x4b800000, 0xcb800000)]
window_input = OUT/'windows.bin'
window_input.write_bytes(b''.join(struct.pack('<I20I', blocks, *state) for state, blocks in states + strange))


def windows(program):
    """What is wrong with the windows of a program."""
    out = OUT/'windows-output.bin'; command([program, window_input, out, 'windows'], ENV)
    answers, wrong = struct.unpack(f'<{len(states) + len(strange)}Q', out.read_bytes()), []
    for (state, blocks), need, answer in zip(states, needed, answers):
        steps = max(blocks - 1, 0) * 4
        window = max(int(value(p)) for p in state[:16]) + steps * max(0, *(math.ceil(value(s)) for s in state[16:])) + 4
        assert need <= window, 'the rule itself is too narrow'
        if answer != (window if need else 0): wrong.append(f'{answer} samples for a run of {blocks} blocks, not {window if need else 0}')
    return wrong + ['a state that is no position'] * sum(map(bool, answers[len(states):]))


assert not windows(native), windows(native)[0]
backwards = sum(any(s >> 31 and s << 1 & 0xffffffff for s in state[16:]) for state, _ in states)
print(f'PASS {len(states)} windows against the exact demand ({backwards} with a step back, {needed.count(0)} of them refused), {len(strange)} strange states refused')

# Each of these changes must give a wrong window.
narrow = {
    'a block that is not counted': ('blocks ? blocks - 1 : 0', 'blocks > 1 ? blocks - 2 : 0'),
    'three groups a block': ('later * 4 * step', 'later * 3 * step'),
    'the fraction of a step': ('std::max<std::uint64_t>(step, size.up)', 'std::max<std::uint64_t>(step, size.down)'),
    'three samples a position': ('later * 4 * step + 4', 'later * 4 * step + 3'),
    'a step back': ('if (back) {', 'if (back && !blocks) {'),
    'a step that is no number': ('if (!size.known) return 0;\n        if (negative(value))', 'if (negative(value))'),
    'a position that is no number': ('if (!size.known || negative(position)) return 0;', 'if (negative(position)) return 0;'),
    'the sign of a zero': ('return (bits >> 31) && (bits & 0x7fffffffu);', 'return bits >> 31;'),
    'only the first group': ('for (float position : state.positions) {\n        const auto size', 'for (float position : std::span(state.positions).first(4)) {\n        const auto size'),
}
for n, (name, (before, after)) in enumerate(narrow.items()):
    assert text.count(before) == 1, f'{name}: the line occurs {text.count(before)} times'
    changed = OUT/f'narrow{n}.cpp'; changed.write_text(text.replace(before, after))
    found = windows(build(changed, f'narrow{n}'))
    assert found, f'{name}: escaped'
    report.setdefault('narrow', {})[name] = len(found)
print(f'PASS {len(narrow)} broken windows rejected: ' + ', '.join(narrow))

# Each of these changes must give a wrong result in one of the cases.
broken = {
    'the sign of a zero in a sample': [('return canonical(_mm256_fmadd_ps(t, square, b));', 'return _mm256_fmadd_ps(t, square, b);')],
    'the sign of a zero in a position': [('state.positions.data() + 8, canonical(high()));', 'state.positions.data() + 8, high());')],
    'the scale after the products': [('_mm256_cvtepi32_ps(n), _mm256_set1_ps(scale));', '_mm256_cvtepi32_ps(n), _mm256_set1_ps(scale * 0x1p15f));'),
        ('canonical(_mm256_fmadd_ps(t, square, b))', 'canonical(_mm256_mul_ps(_mm256_fmadd_ps(t, square, b), _mm256_set1_ps(0x1p-15f)))')],
    'a sum of 16 bits': [('const auto u = real(sum(-1, 0, 1, 0), 0x1p-16f);', 'const auto u = real(_mm256_srai_epi32(_mm256_slli_epi32(sum(-1, 0, 1, 0), 16), 16), 0x1p-16f);')],
    'a factor of the square part': [('sum(-2, 5, -4, 1)', 'sum(-2, 5, -4, 2)')],
    'two pairs of positions exchanged': [('auto even = pairs(0), odd = pairs(2);', 'auto even = pairs(2), odd = pairs(0);')],
    'the first group after the last': [('group[0] = _mm_add_ps(group[3], step);', 'group[0] = _mm_add_ps(group[2], step);')],
}
for n, (name, changes) in enumerate(broken.items()):
    changed_text = text
    for before, after in changes:
        assert text.count(before) == 1, f'{name}: the line occurs {text.count(before)} times'
        changed_text = changed_text.replace(before, after)
    changed = OUT/f'broken{n}.cpp'; changed.write_text(changed_text)
    program = build(changed, f'broken{n}'); found = 0
    for path, expected in accepted:
        out = OUT/'broken-output.bin'; command([program, path, out, '0'], ENV)
        found += out.read_bytes() != expected
    assert found, f'{name}: escaped'
    report.setdefault('broken', {})[name] = found
print(f'PASS {len(broken)} broken resamplers rejected: ' + ', '.join(f'{name} ({found} cases)' for name, found in report['broken'].items()))
report['mutant_differences'] = mutant_differences
(OUT/'result.json').write_text(json.dumps(report, indent=2))
print(f'PASS {len(cases)} authored cases x16 caller FP modes; unfused mutant rejected in {mutant_differences} cases; no game/performance claim')
admission()
