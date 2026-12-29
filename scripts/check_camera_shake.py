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
PHASES = "phase[i] + (frames - 1.0) * read_float(self + kAngle + 4 * i)"
DAZE = (
    "    write_float(self + kDaze, given_daze);\n"
    "    game_original_camera_shake(context);\n"
)
# The version before the fix of the daze: the game takes its full amount and stops at zero, and the
# drop that the game left is scaled after that.
DAZE_OLD = (
    "    write_float(self + kDaze, given_daze);\n"
    "    game_original_camera_shake(context);\n"
    "    if (daze > read_float(self + kDaze))\n"
    "        write_float(self + kDaze, static_cast<float>(std::max(0.0, daze - frames * (daze - read_float(self + kDaze)))));\n"
)
MUTANTS = (
    (MODULE, "phase[i] + frames * read_float(", "phase[i] + 1.0 * read_float("),
    (MODULE, "std::pow(impact_after / impact, frames)", "(impact_after / impact)"),
    (MODULE, "daze + (1.0 - frames) * drop", "daze + 0.0 * drop"),
    (MODULE, "kDrop = 0x1006205C", "kDrop = 0x10062060"),
    (MODULE, DAZE, DAZE_OLD),
    # Without the rounding down of the start value a rest of the daze stays above zero at the end.
    (MODULE, "    if (given_daze > ahead) given_daze = std::nextafter(given_daze, 0.0f);\n", "", "60", "final_daze =="),
    (MODULE, "0.5e-6 / race_clock::kFrame", "0.0", "60", "split_daze =="),
    (MODULE, "0.5e-6 / race_clock::kFrame", "2e-6 / race_clock::kFrame", "60", "near(short_daze,"),
    (MODULE, "frames > 0.0 && given_daze", "given_daze", "60", "near(paused_daze,"),
    (MODULE, "std::pow(kKept, frames)", "kKept"),
    (MODULE, "std::pow(fade, frames)", "fade"),
    (MODULE, "fade = read_float(kFade)", "fade = 1.0"),
    (MODULE, "0x10062060", "0x10062064"),
    (MODULE, "kKept = 0.7", "kKept = 0.3"),
    (MODULE, "    write_float(self + kStrength, given);\n", ""),
    (MODULE, "        write_float(self + kStrength, static_cast<float>(strength));\n", ""),
    (MODULE, "        write_float(self + kDaze, static_cast<float>(daze));\n", ""),
    (MODULE, "        for (std::uint32_t i = 0; i < 4; ++i) write_float(self + kPhase + 4 * i, phase[i]);\n", ""),
    # The version before the fix of the phases: the phases are the old ones at the call, so the picture
    # shows the first sample of the step.
    (MODULE, PHASES, "phase[i] + 0.0 * read_float(self + kAngle + 4 * i)"),
    # One sample too far: the picture shows the sample of the next step.
    (MODULE, PHASES, "phase[i] + frames * read_float(self + kAngle + 4 * i)"),
    (MODULE, "std::min(race_clock::frames(), maxFrames)", "race_clock::frames()", "60", "slow_phase =="),
    (MODULE, "enabled() ?", "true ?"),
    (MODULE, "enabled() ?", "false ?"),
    (MODULE, "    if (frames == 1.0) {", "    if (frames < 0.0) {"),
    ("race_clock.h", "kLongest = 0.1", "kLongest = 0.05"),
    ("race_clock.h", "kLongest = 0.1", "kLongest = 9.0"),
)

if __name__ == "__main__":
    sys.exit(race_clock_check.check("camera_shake", "MS_CAMERA_SHAKE_TIME", (binding.CAMERA_SHAKE,), MUTANTS))
