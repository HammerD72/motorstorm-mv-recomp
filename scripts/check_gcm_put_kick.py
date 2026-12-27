"""Check GCM_PUT_KICK: the FIFO walker starts when the title submits a frame.

1. The switch in cellGcmSys.c with the host stubs of the flip fixture, on and
   off. Mutants change one line; the named state must fail.
2. The lines that connect it: the hook of the frame submit, its binding, the
   build option, the present thread and the launcher.
No game runs.

Run: python scripts/check_gcm_put_kick.py
"""
import os
from pathlib import Path
import subprocess
import tempfile

import check_gcm_flip_prompt as flip
import native_game_binding as binding

ROOT = Path(__file__).resolve().parent.parent
STATES = {'on': {'GCM_PUT_KICK': '1'}, 'off': {}, 'zero': {'GCM_PUT_KICK': '0'},
          'invalid': {'GCM_PUT_KICK': '10'}}
MUTANTS = {  # name: (original, replacement, state that must fail)
    'no-signal': ('    if (event) SetEvent(event);\n', '', 'on'),
    'signal-without-switch': ('    if (!gcm_put_kick_on()) return;\n', '', 'off'),
    'any-value-turns-on': ("return value && value[0] == '1' && !value[1];", 'return value != NULL;', 'zero'),
    'prefix-turns-on': ("value[0] == '1' && !value[1]", "value[0] == '1'", 'invalid'),
    'before-setup': ('    if (!s_gcm_context_ea && !s_gcm_syscall_mode) return 0;\n    const u32 get = vm_read32',
                     '    const u32 get = vm_read32', 'on'),
    'ready-without-switch': ('    if (!gcm_put_kick_on()) return 0;\n', '', 'off'),
    'never-ready': ('    answered = get;\n    return 1;\n', '    answered = get;\n    return 0;\n', 'on'),
    'spins-on-a-parked-word': ('s_flip_pending || get == answered', 's_flip_pending', 'on'),
    'spins-on-a-held-flip': ('s_flip_pending || get == answered', 'get == answered', 'on'),
    'dry-keeps-the-answer': ('        answered = 0xFFFFFFFFu;\n', '', 'on'),
}
LINES = {
    'src/motorstorm/frame_submit.cpp': ('    game_original_frame_submit(context);\n    cellGcm_put_kick();\n',),
    'src/motorstorm/native_world.cmake': ('    if(PORT_NATIVE_FRAME_TIME)\n'
        '        list(APPEND baseline_sources "${MOTORSTORM_NATIVE_SOURCE_DIR}/frame_time.cpp"\n'
        '            "${MOTORSTORM_NATIVE_SOURCE_DIR}/ai_drive.cpp"\n'
        '            "${MOTORSTORM_NATIVE_SOURCE_DIR}/frame_submit.cpp")\n',),
    'scripts/native_game_binding.py': ('        selected.extend((FRAME_COUNTDOWN, FRAME_TIME, AI_DRIVE, FRAME_SUBMIT))\n',
        ' VEHICLE_BATCH_WAIT, FRAME_SUBMIT) if '),
    'scripts/project.py': ("        identity['frame_submit']=frame_time\n",),
    'src/main.cpp': ('        if (cellGcm_fifo_ready()) {\n',),
    'scripts/run.py': ("    if args.put_kick:\n        identity=admitted['build_identity']\n"
        "        if not identity.get('frame_submit') or identity.get('sha256') != admitted['exe_sha256']:\n",
        "    env.pop('GCM_PUT_KICK',None)\n    if args.put_kick:env['GCM_PUT_KICK']='1'\n",
        "if k in ('FLIP_LAT','GCM_PUT_KICK',"),
}


def run(exe, state):
    env = {key: value for key, value in os.environ.items() if not key.startswith('GCM_')}
    env.update(STATES[state])
    r = subprocess.run([str(exe), 'on' if state == 'on' else 'off'], env=env, capture_output=True, text=True, timeout=60)
    return r.returncode == 0 and 'PASS switch=' in r.stdout, (r.stdout + r.stderr)[-300:]


def main():
    source = flip.SOURCE.read_text(encoding='utf-8')
    flip.FIXTURE = ROOT / 'scripts/fixtures/gcm_put_kick.c'
    # This fixture signals and waits for a real event. On POSIX hosts these calls are in win32_compat.c.
    flip.POSIX_EXTRA = [flip.PS3 / 'runtime/platform/win32_compat.c']
    with tempfile.TemporaryDirectory(prefix='put-kick-') as directory:
        out = Path(directory)
        exe, log = flip.build(out, 'production', source)
        if not exe:
            raise SystemExit('the fixture does not build: ' + log)
        for state in STATES:
            ok, text = run(exe, state)
            if not ok:
                raise SystemExit(f'state {state}: {text}')
        for name, (old, new, state) in MUTANTS.items():
            if source.count(old) != 1:
                raise SystemExit(f'mutant {name}: expected its line once')
            exe, log = flip.build(out, name, source.replace(old, new))
            if not exe:
                raise SystemExit(f'mutant {name} does not build: {log}')
            if run(exe, state)[0]:
                raise SystemExit(f'mutant {name} passes')
    for name, lines in LINES.items():
        text = (ROOT / name).read_text(encoding='utf-8')
        for line in lines:
            if text.count(line) != 1:
                raise SystemExit(f'{name}: expected once: {line!r}')
    contract = binding.FRAME_SUBMIT
    if (contract.symbol, contract.original, contract.native) != (
            'func_00C8F9F0', 'game_original_frame_submit', 'motorstorm_frame_submit'):
        raise SystemExit('the binding names another function')
    print(f'PASS: GCM_PUT_KICK in {len(STATES)} states, {len(MUTANTS)} mutants exposed, '
          f'{sum(map(len, LINES.values()))} connecting lines')


if __name__ == '__main__':
    main()
