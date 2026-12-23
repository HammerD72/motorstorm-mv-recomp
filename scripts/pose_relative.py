"""Relative motion of the shown bike, rider and camera: the [pose-nodes] and [pose-camera] lines of a ride.

Usage: python scripts/pose_relative.py RUN [--from S] [--to S]     python scripts/pose_relative.py --test

A run is a folder that holds native.err, or a file that holds the lines of
MS_POSE_INTERPOLATION_LOG=1. The tool takes the presents of the last block in
which the bike moves above 2 m/s. For each present it puts the position of the
rider and of the camera into the frame of the bike. A picture with one
presentation time moves these two points smoothly. The tool reports the
second difference of each series in millimetres (median, p95 and the count of
reversals above 10 mm on both sides). The rows:
  base    Character + 0x10 against the bike
  root    the scene root of the rider against the bike
  camera  the camera against the bike
  bike    the bike on its own path: the second difference of its position
"""
import argparse
from pathlib import Path
import re
import sys

NODES = re.compile(r'\[pose-nodes\] f=(\d+) i=0 present_us=(\d+) .*? vr=(\S+) hw=(\S+) rr=(\S+) rs=(\S+)')
CAMERA = re.compile(r'\[pose-camera\] f=(\d+) present_us=\d+ record=\S+ cut=(\d) fov=(\S+) m=(\S+) root=(\S+) bone=(\S+)')


def matrix(text):
    values = [float(v) for v in text.split(',')] if text != '-' else []
    return values if len(values) == 16 else None


def inside(frame, point):
    """The point in the frame of a matrix with its axes in rows."""
    d = [point[i] - frame[12 + i] for i in range(3)]
    return [sum(d[k] * frame[row * 4 + k] for k in range(3)) for row in range(3)]


def read(lines):
    frames = {}
    for line in lines:
        match = NODES.search(line)
        if match:
            f = frames.setdefault(int(match[1]), {})
            f.update(us=int(match[2]), bike=matrix(match[4]) or matrix(match[3]), base=matrix(match[5]))
        match = CAMERA.search(line)
        if match:
            f = frames.setdefault(int(match[1]), {})
            f.update(cut=match[2] == '1', camera=matrix(match[4]), root=matrix(match[5]))
    return [(k, frames[k]) for k in sorted(frames)]


def second_differences(series):
    """|x[i+1] - 2 x[i] + x[i-1]| and the count of reversals above 10 mm on both sides."""
    out, reversals = [], 0
    for a, b, c in zip(series, series[1:], series[2:]):
        if a is None or b is None or c is None:
            continue
        out.append(sum((c[i] - 2 * b[i] + a[i]) ** 2 for i in range(3)) ** 0.5)
        reversals += any((b[i] - a[i]) * (c[i] - b[i]) < 0 and min(abs(b[i] - a[i]), abs(c[i] - b[i])) > 0.01
                         for i in range(3))
    return sorted(out), reversals


def report(frames, start, stop):
    clock, rows, last = 0.0, {name: [] for name in ('base', 'root', 'camera', 'bike')}, None
    for number, f in frames:
        clock += f.get('us', 0) / 1e6
        bike = f.get('bike')
        speed = 0.0
        if bike and last and f.get('us') and number == last[0] + 1:
            speed = sum((bike[12 + i] - last[1][12 + i]) ** 2 for i in range(3)) ** 0.5 / (f['us'] / 1e6)
        last = (number, bike) if bike else None
        use = bike and 2.0 < speed < 150.0 and start <= clock <= stop and not f.get('cut')
        for name in ('base', 'root', 'camera'):
            rows[name].append(inside(bike, f[name][12:15]) if use and f.get(name) else None)
        rows['bike'].append(bike[12:15] if use else None)
    lines = {}
    for name, series in rows.items():
        values, reversals = second_differences(series)
        if values:
            lines[name] = (len(values), 1000 * values[len(values) // 2], 1000 * values[int(len(values) * .95)], reversals)
    return lines


def text(m, x, y=0.0):
    m = list(m)
    m[12], m[13] = x, y
    return ','.join(f'{v:.4f}' for v in m)


def test():
    unit = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]
    def ride(jitter):
        for f in range(200):
            x = 0.2 * f
            yield (f'[pose-nodes] f={f} i=0 present_us=10000 ticks=0 riders=1 vr={text(unit, x)} hw={text(unit, x)} '
                   f'rr={text(unit, x + jitter * (f % 2))} rs=- n=0')
            yield (f'[pose-camera] f={f} present_us=10000 record=00000001 cut=0 fov=1.0 '
                   f'm={text(unit, x - 5)} root={text(unit, x, jitter * (f % 2))} bone=-')
    smooth, rough = (report(read(ride(j)), 0, 1e9) for j in (0.0, 0.1))
    assert smooth['base'][2] < 0.2 and smooth['root'][3] == 0 and smooth['camera'][2] < 0.2, smooth
    assert abs(rough['base'][2] - 200) < 1 and rough['root'][3] > 190 and rough['camera'][2] < 0.2, rough
    print('PASS pose relative')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('run', nargs='?', type=Path)
    parser.add_argument('--from', dest='start', type=float, default=0.0, help='seconds of the log')
    parser.add_argument('--to', dest='stop', type=float, default=1e9)
    parser.add_argument('--test', action='store_true')
    arguments = parser.parse_args()
    if arguments.test:
        return test()
    path = arguments.run / 'native.err' if arguments.run.is_dir() else arguments.run
    with path.open(encoding='utf-8', errors='replace') as source:
        lines = report(read(source), arguments.start, arguments.stop)
    if not lines:
        sys.exit('No [pose-nodes] lines with a moving bike')
    print(f'{"":8}{"presents":>9}{"median mm":>11}{"p95 mm":>9}{"reversals":>11}')
    for name, (count, median, high, reversals) in lines.items():
        print(f'{name:8}{count:9}{median:11.1f}{high:9.1f}{reversals:11}')


if __name__ == '__main__':
    main()
