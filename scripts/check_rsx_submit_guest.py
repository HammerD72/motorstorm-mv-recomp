"""Check RSX_SUBMIT_GUEST: the production parser against authored values, and the counter it selects.

RSX_SUBMIT_GUEST=1 makes RSX_SUBMIT_DRAWS count the guest draw and clear callbacks of the batch
instead of its records (RSX_DRAW_MERGE folds several guest draws into one record). The parser is
compiled from rsx_d3d12_backend.c and run with each value. The counter is checked in the source: it
is reset with the record count in render_frame, counted once at the top of each guest callback before
any record is taken, and only the cap test reads it. Mutants of each rule must be exposed."""
import subprocess
import tempfile
from pathlib import Path
from check_rsx_submit_draws import VIDEO, compile_c, function

FIXTURE = r'''#include <stdio.h>
static const char* env_value;
static const char* rsx_env_once(const char* name) { (void)name; return env_value; }
@FUNCTION@
int main(int argc, char** argv) {
    env_value = argc > 1 ? argv[1] : NULL;
    int first = submit_count_guest(), second = submit_count_guest();
    if (first != second) return 3;   /* read once */
    printf("guest=%d\n", first);
    return 0;
}
'''
COUNTER = 's_batch_guest_draws'


def rules(source):
    """The rules on the counter; returns the list of broken ones."""
    broken = []
    frame = function(source, 'static void render_frame(void)')
    reset = 's_d3d.draw_count = 0;\n    ' + COUNTER + ' = 0;'
    if frame.count(COUNTER + ' = 0;') != 1 or reset not in frame:
        broken.append('reset with the record count in render_frame')
    for name in ('static void d3d12_draw_arrays(void* ud', 'static void d3d12_draw_indexed(void* ud',
                 'static void record_surface_clear(u32 rt'):
        body = function(source, name)
        marks = [i for i in (body.find('ensure_draw_record_capacity()'), body.find('s_d3d.draw_count++')) if i >= 0]
        first_record = min(marks) if marks else len(body)
        if body.count(COUNTER + '++;') != 1 or body.index(COUNTER + '++;') > first_record:
            broken.append('counted once before any record in ' + name.split('(')[0].split()[-1])
    capacity = function(source, 'static void ensure_draw_record_capacity(void)')
    held = 'u32 held = submit_count_guest() ? ' + COUNTER + ' : s_d3d.draw_count;'
    test = 'if (cap && s_d3d.initialized && s_d3d.draw_count && held >= cap) {'
    if held not in capacity or test not in capacity or capacity.index(held) > capacity.index(test):
        broken.append('cap test reads the selected counter and needs a record')
    uses = source.count(COUNTER)
    if uses != 6:   # declaration, reset, three increments, cap read
        broken.append(f'no other use of the counter ({uses} uses)')
    return broken


def main():
    path = VIDEO / 'rsx_d3d12_backend.c'
    source = path.read_text(encoding='utf-8').replace('\r\n', '\n')
    body = function(source, 'static int submit_count_guest(void)')
    with tempfile.TemporaryDirectory(prefix='submit-guest-') as directory:
        out = Path(directory); unit = out / 'test.c'; exe = out / 'test.exe'
        unit.write_text(FIXTURE.replace('@FUNCTION@', body))
        compile_c(unit, exe, out)
        values = {None: 0, '1': 1, '0': 0, '': 0, '11': 0, ' 1': 0, '1 ': 0, 'yes': 0, '2': 0}
        for value, want in values.items():
            r = subprocess.run([str(exe)] + ([] if value is None else [value]), capture_output=True, text=True, timeout=10)
            if r.returncode != 0 or r.stdout.strip() != f'guest={want}':
                raise RuntimeError(f'{value!r}: {r.returncode} {r.stdout} {r.stderr}')
    broken = rules(source)
    if broken:
        raise RuntimeError('broken: ' + '; '.join(broken))
    src = source
    mutants = {
        'no reset': src.replace('    s_d3d.draw_count = 0;\n    ' + COUNTER + ' = 0;\n', '    s_d3d.draw_count = 0;\n', 1),
        'no count in draw_indexed': src.replace('    (void)ud;\n    ' + COUNTER + '++;\n    static int log_count', '    (void)ud;\n    static int log_count', 1),
        'no count in clear': src.replace('{\n    ' + COUNTER + '++;\n    ensure_draw_record_capacity();', '{\n    ensure_draw_record_capacity();', 1),
        'records counted': src.replace('submit_count_guest() ? ' + COUNTER + ' : s_d3d.draw_count;', 'submit_count_guest() ? s_d3d.draw_count : s_d3d.draw_count;', 1),
        'empty batch submitted': src.replace('s_d3d.initialized && s_d3d.draw_count && held >= cap', 's_d3d.initialized && held >= cap', 1),
    }
    for name, mutant in mutants.items():
        if mutant == src:
            raise RuntimeError(f'mutant {name!r} did not apply')
        if not rules(mutant):
            raise RuntimeError(f'mutant {name!r} was not exposed')
    print(f'PASS: RSX_SUBMIT_GUEST parses {len(values)} values (only "1" is on, read once); '
          f'the guest counter is reset, counted and read as stated; {len(mutants)} mutants exposed')


if __name__ == '__main__':
    main()
