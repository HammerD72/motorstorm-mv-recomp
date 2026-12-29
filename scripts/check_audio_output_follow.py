"""Game-free check: the sound follows the output device chosen in Windows (libs/audio/cellAudio.c).

1. Windows: cellAudio.c with devices made of memory (fixtures/audio_output_follow.c). Another device is chosen,
   the device is unplugged, none is left, one cannot be opened at first or changes its format. No block of the
   game's sound may be lost or late when the device changes, and without a device its clock goes on.
2. Fail output event creation, event setup, buffer size, start and callback registration. Check numbered
   blocks across retries. Exercise enumeration errors and an empty list without opening real devices.
3. --devices: the same code on the real output devices of this PC, in silence and without touching a setting.
"""
import argparse, os, shutil, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PS3 = ROOT / 'vendor/ps3recomp'
AUDIO = PS3 / 'libs/audio'
SYNC = PS3 / 'runtime/memory/guest_read_sync.c'
FIXTURE = ROOT / 'scripts/fixtures/audio_output_follow.c'
WORK = ROOT / 'build/self-tests/audio-output-follow'

BROKEN = {
    'does-not-listen': [('if (flow == eRender) SetEvent(s_device_wake);', '(void)flow;')],
    'listens-to-microphones': [('if (flow == eRender) SetEvent(s_device_wake);', '(void)flow; SetEvent(s_device_wake);')],
    'keeps-the-old-device': [('if (!s_out_next || s_out_done) return;', 'if (!s_out_next || s_out) return;')],
    'opens-the-same-device-again': [('!(current && wcscmp(current->id, id) == 0)', '1')],
    'never-closes': [('        audio_output_close(done);\n', '        (void)done;\n')],
    'forgets-an-unused-one': [('audio_output_close((AudioOutput*)InterlockedExchangePointer(&s_out_next, out));',
                               'InterlockedExchangePointer(&s_out_next, out);')],
    'lost-device-not-reported': [('            s_out = NULL;\n            SetEvent(s_device_wake);\n', '            s_out = NULL;\n')],
    'tries-only-once': [('            wait = 1000;\n', '')],
    'no-conversion': [('AUDCLNT_STREAMFLAGS_EVENTCALLBACK | convert,', 'AUDCLNT_STREAMFLAGS_EVENTCALLBACK,'),
                      ('            convert, buf_duration,', '            0, buf_duration,')],
    'clock-counts-from-the-start': [('            if (!on_clock)\n', '            if (0)\n')],
    'quit-leaves-the-callback': [('    audio_devices_close(&devices);\n    audio_output_close(s_out);', '    audio_output_close(s_out);')],
}


# Each copy ignores one failure when opening B. A must stay open and B must close.
STREAM_FAULTS = {
    'CreateEventW': [('if (!out->event) {', 'if (0) {')],
    'SetEventHandle': [('hr = out->client->lpVtbl->SetEventHandle(', '(void)out->client->lpVtbl->SetEventHandle(')],
    'GetBufferSize': [('hr = out->client->lpVtbl->GetBufferSize(', '(void)out->client->lpVtbl->GetBufferSize(')],
    'short-buffer': [('if (SUCCEEDED(hr) && out->frames < CELL_AUDIO_BLOCK_SAMPLES) hr = E_FAIL;', '')],
    'Start': [('hr = out->client->lpVtbl->Start(', '(void)out->client->lpVtbl->Start(')],
}

REGISTER = 'RegisterEndpointNotificationCallback'
# Fault, minimum injections before failure, exact assertion, edits to the test copy.
FAULTS = {
    **{name: (name, 1, '!b->streams', changes) for name, changes in STREAM_FAULTS.items()},
    REGISTER: (REGISTER, 1, '!g_enumerators', [
        ('*registration = (*devices)->lpVtbl->RegisterEndpointNotificationCallback(',
         '(void)(*devices)->lpVtbl->RegisterEndpointNotificationCallback(')]),
    'skips-default-on-retry': (REGISTER, 2, 'b->opened == 1', [
        ('audio_devices_open(&devices, &registration);',
         'audio_devices_open(&devices, &registration);\n        if (current && FAILED(registration)) hr = registration;')]),
    'writes-silence': (REGISTER, 1, 's->buffer[i] == tag', [
        ('memcpy(buf, stereo_samples, num_samples * 2 * sizeof(float));',
         'memset(buf, 0, num_samples * 2 * sizeof(float));')]),
    'pauses-at-handoff': (REGISTER, 2, 'now - last < 200', [
        ('InterlockedExchangePointer(&s_out_done, old);', 'Sleep(300); InterlockedExchangePointer(&s_out_done, old);')]),
}


def build(name, clang, env, changes=()):
    out = WORK / name
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    text = (AUDIO / 'cellAudio.c').read_text(encoding='utf-8')
    for old, new in changes:
        assert text.count(old) == 1, f'{name}: {text.count(old)} times: {old}'
        text = text.replace(old, new)
    (out / 'cellAudio.c').write_text(text, encoding='utf-8')
    exe = out / 'follow.exe'
    command = [clang, '/nologo', '/TC', '/std:c17', '/O1', '/W3', '/D_CRT_SECURE_NO_WARNINGS', '/D_WIN32_WINNT=0x0A00',
               '/I' + str(out), '/I' + str(AUDIO), '/I' + str(PS3 / 'include'), str(FIXTURE), str(SYNC),
               '/Fe' + str(exe), '/Fo' + str(out) + os.sep, '/link', 'ole32.lib', 'user32.lib', 'winmm.lib']
    run = subprocess.run(command, cwd=out, env=env, capture_output=True, text=True, errors='replace')
    if run.returncode:
        raise AssertionError(f'{name}: build failed: ' + (run.stdout + run.stderr)[-2500:])
    return exe


def play(exe, env, *args):
    run = subprocess.run([str(exe), *args], cwd=exe.parent, env=env, capture_output=True, text=True, errors='replace', timeout=120)
    log = run.stdout + run.stderr
    if run.returncode == 1 and 'FAIL line ' in run.stdout and 'PASS audio output' not in run.stdout:
        return False, log
    if run.returncode != 0 or 'PASS audio output' not in run.stdout:
        raise AssertionError(f'{exe.parent.name} {args}: unexpected exit {run.returncode}: {log[-2500:]}')
    return True, log


def require_rejection(exe, env, args, operation, count, reason):
    passed, log = play(exe, env, *args)
    lines = log.splitlines()
    first = next((i for i, line in enumerate(lines) if line.startswith('FAIL line ')), len(lines))
    marker = f'INJECT {operation}'
    injected = sum(lines[i] == marker for i in range(first))
    if passed or first == len(lines) or injected < count or lines[first].partition(': ')[2] != reason:
        raise AssertionError(f'{exe.parent.name} {args}: expected {count} injection(s) of {operation} '
                             f'before failure at {reason}: {log[-2500:]}')
    return lines[first]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--devices', action='store_true', help='also use the real output devices of this PC (silent)')
    args = parser.parse_args()
    if os.name != 'nt':
        print('SKIP audio output follow: the WASAPI output is for Windows')
        return 0
    from project import build_environment
    env = build_environment()
    for key in ('AUDIO_MUTE', 'AUDIO_PEAK', 'AUDIO_WAV', 'AUDIO_RATE', 'PS3_NO_AUDIO', 'WWS_KICK'):
        env.pop(key, None)
    clang = env['MV_CLANG']
    good = build('good', clang, env)
    # The story has deadlines, and a busy PC can miss one: three tries.
    for _ in range(3):
        passed, log = play(good, env)
        if passed:
            break
        print('\n'.join(x for x in log.splitlines() if x.startswith('FAIL')))
    if not passed:
        print(log[-3000:])
        print('FAIL audio output follow')
        return 1
    print('PASS devices made of memory')
    for operation in (*STREAM_FAULTS, REGISTER):
        passed, log = play(good, env, '--fault', operation)
        injections = log.splitlines().count(f'INJECT {operation}')
        if not passed or injections < (2 if operation == REGISTER else 1):
            print(log[-3000:])
            print(f'FAIL retry after {operation}')
            return 1
        print(f'PASS retry after {operation}: {injections} injection(s)')
    for option in ('--no-enumerator', '--enum-failed', '--count-failed', '--no-devices'):
        reason = 'n > 0' if option == '--no-devices' else 'SUCCEEDED(status)'
        require_rejection(good, env, (option,), option, 1, reason)
        print(f'PASS refused {option}')
    for name, (operation, count, reason, changes) in FAULTS.items():
        exe = build(name, clang, env, changes)
        line = require_rejection(exe, env, ('--fault', operation), operation, count, reason)
        print(f'PASS broken copy {name}: {line}')
    for name, changes in BROKEN.items():
        passed, log = play(build(name, clang, env, changes), env)
        if passed:
            print(f'FAIL the broken copy {name} was not noticed')
            return 1
        line = next(x for x in log.splitlines() if 'FAIL line ' in x)
        print(f'PASS broken copy {name}: {line}')
    if args.devices:
        passed, log = play(good, env, '--devices')
        print('\n'.join(x for x in log.splitlines() if x.startswith(('device', 'FAIL')) or 'real output' in x))
        if not passed or not any(x.startswith('device ') for x in log.splitlines()):
            print('FAIL real devices')
            return 1
    print('PASS audio output follow')
    return 0


if __name__ == '__main__':
    sys.exit(main())
