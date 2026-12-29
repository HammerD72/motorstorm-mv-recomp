"""Check that the rider leans at the speed of the console (MS_RIDER_LEAN_TIME, src/motorstorm/rider_lean.cpp)

No game runs and no game file is read (scripts/race_clock_check.py).

Run: python scripts/check_rider_lean.py
"""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import native_game_binding as binding  # noqa: E402
import race_clock_check  # noqa: E402

MODULE = "rider_lean.cpp"
LEAN_CHECK = "near(get(kRider + 0x32C), 0.6 - 1.0 * kept,"
FIRST_CALL = "    game_original_steer_weights(context);\n    // The first call"
MUTANTS = (  # Each fault must fail the named CHECK at this rate.
    (MODULE, "vm_read32(self + kKind) == 1 ? 0.065 : 0.05", "0.05", "60", LEAN_CHECK),
    (MODULE, "vm_read32(self + kKind) == 1 ? 0.065 : 0.05", "0.065", "60", LEAN_CHECK),
    (MODULE, "std::pow(1.0 - part, frames)", "(1.0 - part)", "60", LEAN_CHECK),
    (MODULE, "(wanted - part * lean) / (1.0 - part)", "wanted", "60", LEAN_CHECK),
    (MODULE, "    *context = entry;\n", "", "60", "self == kRider"),
    (MODULE, "i < 2; ++i", "i < 1; ++i", "60", LEAN_CHECK),
    (MODULE, "kLean = 0x32C", "kLean = 0x330", "60", LEAN_CHECK),
    (MODULE, "enabled() ?", "true ?", "invalid", "rejected"),
    (MODULE, "enabled() ?", "false ?", "60", LEAN_CHECK),
    (MODULE, "std::min(race_clock::frames(), maxFrames)", "race_clock::frames()", "60", "near(slow_lean,"),
    (MODULE, "    if (frames == 1.0) {", "    if (frames < 0.0) {", "30", "race::stores == stores &&"),
    (MODULE, "    if (frames == 0.0) return;\n", "", "60", "trace.calls == expected &&"),
    (MODULE, FIRST_CALL, "    // The first call", "60", "trace.calls == calls"),
    (MODULE, FIRST_CALL, "    write_float(self + kLean, 0.0f);\n" + FIRST_CALL, "60", "near(trace.pose[0][i], full,"),
    (MODULE, "    *context = entry;\n    game_original_steer_weights(context);", "    *context = entry;", "60", "trace.writes[0] == calls &&"),
    ("race_clock.h", "kLongest = 0.1", "kLongest = 0.05", "60", "near(get(kRider + 0x32C), 0.6 - std::pow"),
    ("race_clock.h", "kLongest = 0.1", "kLongest = 9.0", "60", "near(get(kRider + 0x32C), 0.6 - std::pow"),
    ("race_clock.h", "std::getenv(name);", "std::getenv(name); if (text && *text == '2') return true;", "invalid", "rejected"),
)
CLOCK = tuple((*change, "60", LEAN_CHECK) for change in race_clock_check.CLOCK)

if __name__ == "__main__":
    sys.exit(race_clock_check.check("rider_lean", "MS_RIDER_LEAN_TIME", (binding.STEER_WEIGHTS,), MUTANTS,
                                    clock=CLOCK, test_invalid=True))
