"""Check that the camera shakes at the speed of the console (MS_CAMERA_SHAKE_TIME, src/motorstorm/camera_shake.cpp)

No game runs and no game file is read (scripts/race_clock_check.py).

Run: python scripts/check_camera_shake.py
"""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import native_game_binding as binding  # noqa: E402
import race_clock_check  # noqa: E402

MODULE = "camera_shake.cpp"
MUTANTS = (
    (MODULE, "phase[i] + frames * read_float(", "phase[i] + 1.0 * read_float("),
    (MODULE, "std::pow(impact_after / impact, frames)", "(impact_after / impact)"),
    (MODULE, "daze - frames * (daze - daze_after)", "daze_after"),
    (MODULE, "std::pow(kKept, frames)", "kKept"),
    (MODULE, "std::pow(fade, frames)", "fade"),
    (MODULE, "fade = read_float(kFade)", "fade = 1.0"),
    (MODULE, "0x10062060", "0x10062064"),
    (MODULE, "kKept = 0.7", "kKept = 0.3"),
    (MODULE, "    write_float(self + kStrength, given);\n", ""),
    (MODULE, "    if (read_float(self + kStrength) == given) write_float(self + kStrength, static_cast<float>(strength));\n", ""),
    (MODULE, "        if (read_float(self + kPhase + 4 * i) != phase[i])\n", ""),
    (MODULE, "enabled() ? race_clock::frames() : 1.0", "race_clock::frames()"),
    (MODULE, "enabled() ? race_clock::frames() : 1.0", "1.0"),
    (MODULE, "    if (frames == 1.0) {", "    if (frames < 0.0) {"),
    ("race_clock.h", "kLongest = 0.1", "kLongest = 0.05"),
    ("race_clock.h", "kLongest = 0.1", "kLongest = 9.0"),
)

if __name__ == "__main__":
    sys.exit(race_clock_check.check("camera_shake", "MS_CAMERA_SHAKE_TIME", (binding.CAMERA_SHAKE,), MUTANTS))
