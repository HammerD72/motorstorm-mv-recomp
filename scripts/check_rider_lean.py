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
MUTANTS = (
    (MODULE, "vm_read32(self + kKind) == 1 ? 0.065 : 0.05", "0.05"),
    (MODULE, "vm_read32(self + kKind) == 1 ? 0.065 : 0.05", "0.065"),
    (MODULE, "std::pow(1.0 - part, frames)", "(1.0 - part)"),
    (MODULE, "(wanted - part * lean) / (1.0 - part)", "wanted"),
    (MODULE, "    *context = entry;\n", ""),
    (MODULE, "i < 2; ++i", "i < 1; ++i"),
    (MODULE, "kLean = 0x32C", "kLean = 0x330"),
    (MODULE, "enabled() ? race_clock::frames() : 1.0", "race_clock::frames()"),
    (MODULE, "enabled() ? race_clock::frames() : 1.0", "1.0"),
    (MODULE, "    if (frames == 1.0) {", "    if (frames < 0.0) {"),
    # The version before the fix of the pause: the game function runs twice at a step of zero time,
    # and the rest in float rounding of the second run sets the byte of the pose.
    (MODULE, "    if (frames == 0.0) return;\n", ""),
    ("race_clock.h", "kLongest = 0.1", "kLongest = 0.05"),
    ("race_clock.h", "kLongest = 0.1", "kLongest = 9.0"),
)

if __name__ == "__main__":
    sys.exit(race_clock_check.check("rider_lean", "MS_RIDER_LEAN_TIME", (binding.STEER_WEIGHTS,), MUTANTS))
