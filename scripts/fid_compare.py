"""Compares two fidelity logs of the physics (the [fid] lines of MS_FIDELITY_LOG=1).

Usage:
  python scripts/fid_compare.py RUN_A RUN_B [--pos-mm 1] [--speed-mm 1] [--deg 0.01]
                                      [--dead-mm 2] [--json FILE]
  python scripts/fid_compare.py --test

A run is a folder that holds native.err, or a file that holds the lines.
The two runs align by k (the tick since the countdown end). For every field
group the report gives the maximum and the mean absolute difference, the
first tick above a threshold and the count of the ticks that are equal:
  vehicle position in mm, vehicle speed in mm/s, vehicle orientation in
  degrees (the angle between the two quaternions), rider bones in mm, the
  chase camera in mm.
The log holds meters and meters per second.
Per run, a jitter table in tick space: the sign reversals of the second
difference per 100 ticks for each vehicle position component and each rider
bone component, above a dead band.
Exit 0 when the compare ran, 1 when a run has no [fid] line or when --test
fails.
"""
import argparse
import json
import math
from pathlib import Path
import re
import sys

LINE = re.compile(rb'^\[(fid|fidv|fidb|fidc)\] (.*)$')
FIELD = re.compile(r'(\w+)=([^ ]+)')
MARKER = b'[dt5] countdown end'
# group, kind, fields, scale to the unit of the report (None: a quaternion), threshold option
GROUPS = [
    ('vehicle position (mm)', 'vehicles', ('px', 'py', 'pz'), 1000.0, 'pos_mm'),
    ('vehicle speed (mm/s)', 'vehicles', ('vx', 'vy', 'vz'), 1000.0, 'speed_mm'),
    ('vehicle orientation (deg)', 'vehicles', ('qx', 'qy', 'qz', 'qw'), None, 'deg'),
    ('rider bones (mm)', 'riders', ('b0', 'b1', 'b2', 'b3'), 1000.0, 'pos_mm'),
    ('camera (mm)', 'camera', ('px', 'py', 'pz', 'dx', 'dy', 'dz'), 1000.0, 'pos_mm'),
]


def parse(lines):
    """The [fid] lines of one run: {k: dict(hash, vehicles, riders, camera)} and
    the k of the file that is k = 0 of the report. k is 0 at the first tick
    after the last countdown end marker. Without the marker the first tick of
    the file is 0."""
    raw, marker = {}, None
    for line in lines:
        if line.startswith(MARKER):
            marker = len(raw)
        m = LINE.match(line.rstrip(b'\r\n'))
        if not m:
            continue
        kind, rest = m.group(1).decode('ascii'), m.group(2).decode('ascii', 'replace')
        fields = dict(FIELD.findall(rest))
        k = int(fields.pop('k'))
        tick = raw.setdefault(k, dict(hash=None, vehicles={}, riders={}, camera=None))
        if kind == 'fid':
            tick['hash'] = fields.get('h')
        elif kind == 'fidv':
            tick['vehicles'][fields.pop('id')] = fields
        elif kind == 'fidb':
            tick['riders'][fields.pop('id')] = fields
        else:
            tick['camera'] = fields
    if not raw:
        return {}, None
    keys = sorted(raw)
    base = keys[marker] if marker is not None and marker < len(keys) else keys[0]
    return {k - base: raw[k] for k in keys}, base


def read(path):
    """(ticks, base, path of the file)."""
    path = Path(path)
    if path.is_dir():
        found = [path / 'native.err', *sorted(path.glob('*/native.err'))]
        path = next((p for p in found if p.is_file()), None)
        if path is None:
            raise SystemExit(f'fid_compare: no native.err under {path}')
    with open(path, 'rb') as f:
        return (*parse(f), path)


def vector_diff(a, b, scale):
    """The absolute differences of the components of one field, in the unit of the report."""
    return [abs(float(x) - float(y)) * scale for x, y in zip(a.split(','), b.split(','))]


def quaternion_angle(a, b):
    """The angle between two orientations, in degrees."""
    dot = sum(abs(float(x) * float(y)) for x, y in zip(a.split(','), b.split(',')))
    return math.degrees(2.0 * math.acos(min(1.0, dot)))


def part(tick, kind):
    """The items of one group of a tick: {id: fields}."""
    if kind == 'camera':
        return {'camera': tick['camera']} if tick['camera'] is not None else {}
    return tick[kind]


def compare(a, b, limits):
    """The report of run a against run b."""
    ka, kb = sorted(a), sorted(b)
    common = sorted(set(ka) & set(kb))
    report = dict(ticks_a=len(ka), ticks_b=len(kb), common=len(common),
                  missing_a=sorted(set(kb) - set(ka)), missing_b=sorted(set(ka) - set(kb)),
                  equal_ticks=sum(1 for k in common if a[k] == b[k]),
                  hash_equal=sum(1 for k in common if a[k]['hash'] == b[k]['hash']), groups=[])
    for name, kind, fields, scale, option in GROUPS:
        limit = limits[option]
        rows, tick_equal = {}, []
        for k in common:
            left, right = part(a[k], kind), part(b[k], kind)
            same_tick = left.keys() == right.keys()
            for key in left.keys() & right.keys():
                row = rows.setdefault(key, dict(id=key, max=0.0, sum=0.0, count=0, first=None, equal=0))
                same = all(field in left[key] and field in right[key] and left[key][field] == right[key][field]
                           for field in fields)
                present = [field for field in fields if field in left[key] and field in right[key]]
                if scale is None:
                    # One value for the four fields: the angle between the quaternions.
                    pairs = ([('orientation', quaternion_angle(','.join(left[key][f] for f in fields),
                                                   ','.join(right[key][f] for f in fields)))]
                             if len(present) == len(fields) else [])
                else:
                    pairs = [(field, value) for field in present
                             for value in vector_diff(left[key][field], right[key][field], scale)]
                for field, value in pairs:
                        row['sum'] += value
                        row['count'] += 1
                        row['max'] = max(row['max'], value)
                        if value > limit and row['first'] is None:
                            row['first'] = dict(k=k, id=key, field=field, value=value)
                row['equal'] += same
                same_tick = same_tick and same
            tick_equal.append(same_tick)
        for row in rows.values():
            row['mean'] = row['sum'] / row['count'] if row['count'] else 0.0
        count = sum(r['count'] for r in rows.values())
        whole = dict(id='all', max=max((r['max'] for r in rows.values()), default=0.0),
                     mean=sum(r['sum'] for r in rows.values()) / count if count else 0.0,
                     first=min((r['first'] for r in rows.values() if r['first']),
                               key=lambda f: f['k'], default=None),
                     equal=sum(tick_equal))
        report['groups'].append(dict(group=name, limit=limit, all=whole, ids=[rows[i] for i in sorted(rows)]))
    return report


def reversals(values, dead_mm):
    """The count of sign reversals of the second difference of a series in
    meters. Only second differences above the dead band in mm take part."""
    signs = []
    for i in range(1, len(values) - 1):
        d = (values[i + 1] - 2.0 * values[i] + values[i - 1]) * 1000.0
        if abs(d) > dead_mm:
            signs.append(d > 0)
    return sum(1 for x, y in zip(signs, signs[1:]) if x != y)


def jitter(ticks, dead_mm):
    """The jitter table of one run. A series is one component of the position
    of a vehicle or of one bone of a rider. The second difference needs three
    ticks in a row: a gap in k starts a new run. per_100 is per 100 triples."""
    series = {}
    for k in sorted(ticks):
        for key, fields in ticks[k]['vehicles'].items():
            for field in ('px', 'py', 'pz'):
                series.setdefault(('vehicle', key, field), {})[k] = float(fields[field])
        for key, fields in ticks[k]['riders'].items():
            for bone in ('b0', 'b1', 'b2', 'b3'):
                for c, axis in enumerate('xyz'):
                    series.setdefault(('rider', key, bone + axis), {})[k] = float(fields[bone].split(',')[c])
    table = []
    for (kind, key, name), points in sorted(series.items()):
        rev, triples, run = 0, 0, []
        for k in sorted(points):
            if run and k != run[-1] + 1:
                rev += reversals([points[q] for q in run], dead_mm)
                triples += max(len(run) - 2, 0)
                run = []
            run.append(k)
        rev += reversals([points[q] for q in run], dead_mm)
        triples += max(len(run) - 2, 0)
        table.append(dict(kind=kind, id=key, component=name, reversals=rev, triples=triples,
                          per_100=rev * 100.0 / triples if triples else 0.0))
    return table


def render(report, tables, dead_mm):
    out = [f"FID_COMPARE ticks a={report['ticks_a']} b={report['ticks_b']} common={report['common']} "
           f"equal={report['equal_ticks']} hash_equal={report['hash_equal']}",
           f"missing in a: {len(report['missing_a'])} ticks, first {report['missing_a'][:10]}",
           f"missing in b: {len(report['missing_b'])} ticks, first {report['missing_b'][:10]}",
           f"{'group':26} {'id':10} {'max':>12} {'mean':>12}  first above the limit            equal ticks"]
    for g in report['groups']:
        for row in [g['all']] + g['ids']:
            first = 'none' if row['first'] is None else (
                f"k={row['first']['k']} id={row['first']['id']} {row['first']['field']} {row['first']['value']:.6g}")
            above = f"{first} ({g['limit']:g})"
            out.append(f"{g['group']:26} {row['id']:10} {row['max']:12.6f} {row['mean']:12.6f}  "
                       f"{above:38} {row['equal']}")
    for label, table in zip('ab', tables):
        out.append(f"JITTER {label}: sign reversals of the second difference per 100 ticks, dead band {dead_mm:g} mm")
        out.append(f"{'kind':8} {'id':10} {'component':10} {'reversals':>9} {'triples':>8} {'per 100':>9}")
        for row in table:
            out.append(f"{row['kind']:8} {row['id']:10} {row['component']:10} {row['reversals']:9d} "
                       f"{row['triples']:8d} {row['per_100']:9.2f}")
    identical = (report['common'] > 0 and report['equal_ticks'] == report['common']
                 and not report['missing_a'] and not report['missing_b'])
    out.append(f"FID_VERDICT {'identical' if identical else 'different'} common={report['common']} "
               f"equal={report['equal_ticks']}")
    return '\n'.join(out)


def log_text(drop=(), change=None, peak=0.0, peaks=()):
    """An authored log of 10 ticks: two vehicles, one rider, the camera."""
    out = []
    for k in range(10):
        if k in drop:
            continue
        out.append(f'[fid] k={k} h={k * 2654435761 % (1 << 64):016x}')
        for i, vid in enumerate(('00F0C0FF', '00F0C100')):
            x = 100.0 + 0.5 * k + 10 * i
            if change and (k, vid) == change[:2]:
                x += change[2]
            out.append(f'[fidv] k={k} id={vid} px={x:.9g} py=2 pz=-3 qx=0 qy=0 qz=0 qw=1 '
                       f'vx=0 vy=0 vz=0 wx=0 wy=0 wz=0')
        bone = peak if k in peaks else 0.0
        out.append(f'[fidb] k={k} id=00F0C0FF ch=01020304 b0=0,0,0 b1={bone:.9g},0,0 b2=0,0,0 b3=0,0,0')
        out.append(f'[fidc] k={k} px=1 py=2 pz=3 dx=0 dy=0 dz=1')
    return [line.encode() + b'\n' for line in out]


def self_test(limits, dead_mm):
    """Five cases with authored logs. Returns the failed checks."""
    failed = []

    def check(name, ok):
        if not ok:
            failed.append(name)

    a, _ = parse(log_text())
    b, _ = parse(log_text())
    r = compare(a, b, limits)
    check('identical logs give zero everywhere',
          all(g['all']['max'] == 0.0 and g['all']['mean'] == 0.0 and g['all']['first'] is None and g['all']['equal'] == 10
              for g in r['groups']) and r['equal_ticks'] == 10 and r['hash_equal'] == 10)
    check('identical logs: the verdict is identical', 'FID_VERDICT identical' in render(r, (jitter(a, dead_mm), jitter(b, dead_mm)), dead_mm))
    r = compare(a, parse(log_text(change=(5, '00F0C0FF', 0.002)))[0], limits)
    group = next(g for g in r['groups'] if g['group'].startswith('vehicle position'))
    first = group['all']['first']
    check('one changed float names its k, id and field',
          first is not None and (first['k'], first['id'], first['field']) == (5, '00F0C0FF', 'px')
          and abs(first['value'] - 2.0) < 1e-9 and group['all']['equal'] == 9
          and all(g['all']['max'] == 0.0 for g in r['groups'] if g is not group))
    r = compare(a, parse(log_text(drop=(3,)))[0], limits)
    check('a missing tick names the k', r['missing_b'] == [3] and r['common'] == 9)
    check('dead band: a second difference of 1.5 mm gives no reversal',
          reversals([0, 0, 0.00075, 0, 0.00075, 0], dead_mm) == 0
          and reversals([0, 0, 0.0015, 0, 0.0015, 0], dead_mm) == 2)
    flat, zigzag = parse(log_text())[0], parse(log_text(peak=0.003, peaks=(2, 4, 6, 8)))[0]
    row = lambda table: next(x for x in table if x['kind'] == 'rider' and x['component'] == 'b1x')
    check('two self-made logs: 0 and 7 reversals',
          row(jitter(flat, dead_mm))['reversals'] == 0 and row(jitter(zigzag, dead_mm))['reversals'] == 7
          and row(jitter(zigzag, dead_mm))['triples'] == 8)
    print('FID_TEST ' + ('ok: identical, changed float, missing tick, dead band, reversal count'
                         if not failed else 'FAILED: ' + ', '.join(failed)))
    return failed


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('runs', nargs='*', type=Path, help='two run folders or two files')
    parser.add_argument('--pos-mm', type=float, default=1.0, help='threshold of a position in mm')
    parser.add_argument('--speed-mm', type=float, default=1.0, help='threshold of a speed in mm/s')
    parser.add_argument('--deg', type=float, default=0.01, help='threshold of an orientation in degrees')
    parser.add_argument('--dead-mm', type=float, default=2.0, help='dead band of the jitter table in mm')
    parser.add_argument('--json', type=Path, help='write the report to this file')
    parser.add_argument('--test', action='store_true', help='run the five cases with authored logs')
    args = parser.parse_args()
    limits = dict(pos_mm=args.pos_mm, speed_mm=args.speed_mm, deg=args.deg)
    if args.test:
        return 1 if self_test(limits, args.dead_mm) else 0
    if len(args.runs) != 2:
        parser.error('two runs')
    a, base_a, file_a = read(args.runs[0])
    b, base_b, file_b = read(args.runs[1])
    if not a or not b:
        print('fid_compare: a run has no [fid] line', file=sys.stderr)
        return 1
    report = compare(a, b, limits)
    tables = (jitter(a, args.dead_mm), jitter(b, args.dead_mm))
    print(f'fid_compare: a={file_a} (k base {base_a}) b={file_b} (k base {base_b})')
    print(render(report, tables, args.dead_mm))
    if args.json:
        args.json.write_text(json.dumps(dict(report=report, jitter_a=tables[0], jitter_b=tables[1]),
                                        indent=2), encoding='utf-8')
    return 0


if __name__ == '__main__':
    sys.exit(main())
