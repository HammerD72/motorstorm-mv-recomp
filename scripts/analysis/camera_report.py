"""Report how steadily the race camera follows its vehicle, from the lines of MS_CAMERA_LOG=1.

Run: python scripts/analysis/camera_report.py <native.err>... [--speed 12] [--window FROM TO] [--json]

The report takes the updates with a vehicle above --speed metres per second, for each view of each log:

  step      the step of the race (T1) of an update, in milliseconds
  distance  from the camera to the vehicle, in metres
  jump      the vehicle jumps in the view: the change of the way from the camera to the vehicle between two
            updates, less the mean of that change before and after it. Root mean square, in millimetres.
  follow    what the vehicle moves in the view for each metre of extra way in an uneven step. 0: the camera takes
            the time of the race. 1: the camera takes the same step each time, and the vehicle jumps with the
            time of the picture. "-" when the steps are even.

A pause, a step of 50 ms or more, a cut of the camera and a missing line end a run of updates and count for
nothing, and so does a step that differs by 20 ms or more from its neighbours. Compare rides at about the same
frame rate: a longer step holds a larger jump. --window takes seconds of the column us, the clock of the host
since the first line.
"""
import argparse
import json
import math
from pathlib import Path
import re
import statistics
import sys

NUMBER = r"-?\d+\.\d+"
THREE = f"({NUMBER}),({NUMBER}),({NUMBER})"
LINE = re.compile(r"\[camera\] n=(\d+) view=(\w+) id=([0-9A-F]{8}) us=(\d+) t1=(\d+) "
                  f"p={THREE} v={THREE} c={THREE} f={THREE}(?!\\S)")
SHORTEST, LONGEST, UNEVEN = 0.003, 0.050, 0.020   # seconds: a step, and its difference to its neighbours
CUT = 1.0                                         # metres in the view between two updates
LEAST = 100                                       # updates for a result


def read(text):
    """The updates of a log: number, view, vehicle, clock and step in seconds, way from the camera to the vehicle, speed."""
    updates = []
    for match in LINE.finditer(text):
        numbers = [float(value) for value in match.groups()[5:]]
        place, speed, camera = numbers[0:3], numbers[3:6], numbers[6:9]
        updates.append((int(match[1]), match[2], match[3], int(match[4]) * 1e-6, int(match[5]) * 1e-6,
                        [a - b for a, b in zip(place, camera)], speed))
    return updates


def runs(updates):
    """Updates that follow each other: the same view and vehicle, no gap in the numbers."""
    run = []
    for update in updates:
        if run and (update[0] != run[-1][0] + 1 or update[1:3] != run[-1][1:3]):
            yield run
            run = []
        run.append(update)
    if run:
        yield run


def length(vector):
    return math.sqrt(sum(value * value for value in vector))


def measure(updates, speed):
    """The report of one view."""
    steps, distances, jumps, ways = [], [], [], []
    for run in runs(update for update in updates if SHORTEST < update[4] < LONGEST):
        change = [None] + [[a - b for a, b in zip(now[5], last[5])] for last, now in zip(run, run[1:])]
        for i in range(2, len(run) - 1):
            time, pace = run[i][4], length(run[i][6])
            before, after = run[i - 1][4], run[i + 1][4]
            extra = time - (before + after) / 2
            if pace <= speed or abs(extra) >= UNEVEN:
                continue
            if max(length(change[k]) for k in (i - 1, i, i + 1)) >= CUT:
                continue
            jump = [now - (last + following) / 2 for last, now, following in zip(change[i - 1], change[i], change[i + 1])]
            steps.append(time * 1000)
            distances.append(length(run[i][5]))
            jumps.append(sum(value * value for value in jump))
            if abs(extra) * pace > 0.01:
                ways.append((extra * pace, sum(a * b for a, b in zip(jump, run[i][6])) / pace))
    if len(steps) < LEAST:
        return {"updates": len(steps)}

    def spread(values):
        tenths = statistics.quantiles(values, n=10, method="inclusive")
        return {"median": statistics.median(values), "p10": tenths[0], "p90": tenths[8]}

    square = sum(way * way for way, _ in ways)
    return {"updates": len(steps), "step_ms": spread(steps), "distance_m": spread(distances),
            "jump_mm": 1000 * math.sqrt(sum(jumps) / len(jumps)), "uneven": len(ways),
            "follow": sum(way * moved for way, moved in ways) / square if len(ways) >= LEAST else None}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("logs", nargs="+", type=Path, metavar="native.err")
    parser.add_argument("--speed", type=float, default=12.0, help="least speed of the vehicle in metres per second (default 12)")
    parser.add_argument("--window", type=float, nargs=2, metavar=("FROM", "TO"), help="seconds of the host clock since the first line")
    parser.add_argument("--json", action="store_true", help="write a list of results")
    args = parser.parse_args()
    results = []
    for path in args.logs:
        updates = read(path.read_text(encoding="utf-8", errors="replace"))
        if not updates:
            raise SystemExit(f"{path}: no [camera] line; the ride needs --camera-log 1")
        if args.window:
            updates = [update for update in updates if args.window[0] <= update[3] < args.window[1]]
        for view in sorted({update[1] for update in updates}):
            chosen = [update for update in updates if update[1] == view]
            results.append({"log": str(path), "view": view, "lines": len(chosen), **measure(chosen, args.speed)})
    if args.json:
        json.dump(results, sys.stdout, indent=1)
        print()
        return 0
    for result in results:
        print(f"{result['log']}: view {result['view']}, {result['lines']} lines, {result['updates']} updates above {args.speed:g} m/s")
        if "jump_mm" not in result:
            print(f"  too few updates for a result ({LEAST} are needed)")
            continue
        step, distance, follow = result["step_ms"], result["distance_m"], result["follow"]
        print(f"  step {step['median']:.1f} ms (p10 {step['p10']:.1f}, p90 {step['p90']:.1f}) | distance {distance['median']:.2f} m "
              f"(p10 {distance['p10']:.2f}, p90 {distance['p90']:.2f}) | jump {result['jump_mm']:.1f} mm | "
              f"follow {'-' if follow is None else format(follow, '.2f')} ({result['uneven']} uneven steps)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
