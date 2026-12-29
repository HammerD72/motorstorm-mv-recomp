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
PHASE_CHECK = "near(get(kShake + 0x14 + 4 * i), steps *"
DAZE_CHECK = "near(get(kShake + 0x4C), 60.0 - 0.8 * steps)"
STRENGTH_CHECK = "near(get(kShake + 0x44), console,"
PICTURE_CHECK = "near(get(kShake + 4), get(kConsole + 4),"
MUTANTS = (  # Each fault must fail the named CHECK at this rate.
    (MODULE, "phase[i] + frames * read_float(", "phase[i] + 1.0 * read_float(", "60", PHASE_CHECK),
    (MODULE, "std::pow(impact_after / impact, frames)", "(impact_after / impact)", "60", "near(get(kShake + 0x48), 100.0 *"),
    (MODULE, "impact_after != impact || ", "", "60", "near(faded_impact,"),
    (MODULE, "daze + (1.0 - frames) * drop", "daze + 0.0 * drop", "60", DAZE_CHECK),
    (MODULE, "kDrop = 0x1006205C", "kDrop = 0x10062060", "60", DAZE_CHECK),
    (MODULE, DAZE, DAZE_OLD, "60", "split_daze =="),
    # Without rounding down the start value, some daze remains at the end.
    (MODULE, "    if (given_daze > ahead) given_daze = std::nextafter(given_daze, 0.0f);\n", "", "60", "final_daze =="),
    (MODULE, "daze - frames * drop", "given_daze - drop", "60", "std::fabs(daze_left - expected"),
    (MODULE, "upper - (daze + drop)", "0.0", "60", "std::fabs(split_left - daze_left)"),
    (MODULE, "1e-6 * drop", "0.0", "60", "split_daze =="),
    (MODULE, "1e-6 * drop", "2e-6 * drop", "60", "near(short_daze,"),
    (MODULE, "1e-6 * drop / race_clock::frame_now()", "0.5e-6 * drop / race_clock::kFrame", "60", "slow_daze =="),
    (MODULE, "if (frames == 0.0) {", "if (frames < 0.0) {", "60", "get(kShake + 0x4C) == 1e-8f"),
    (MODULE, "        game_original_camera_shake(context);\n        for (std::size_t", "        for (std::size_t", "60", "original_calls == before + 1"),
    (MODULE, "kPicture, kPicture + 4,", "", "60", "race::words == paused"),
    (MODULE, "vm_write8(self + kImpactFlag, flag);", "return;", "60", "race::words == paused"),
    (MODULE, "std::pow(kKept, frames)", "kKept", "60", STRENGTH_CHECK),
    (MODULE, "std::pow(fade, frames)", "fade", "60", STRENGTH_CHECK),
    (MODULE, "fade = read_float(kFade)", "fade = 1.0", "60", STRENGTH_CHECK),
    (MODULE, "0x10062060", "0x10062064", "60", STRENGTH_CHECK),
    (MODULE, "kKept = 0.7", "kKept = 0.3", "60", STRENGTH_CHECK),
    (MODULE, "    write_float(self + kStrength, given);\n", "", "60", STRENGTH_CHECK),
    (MODULE, "        write_float(self + kStrength, static_cast<float>(strength));\n", "", "60", "race::words == before"),
    (MODULE, "        write_float(self + kDaze, static_cast<float>(daze));\n", "", "60", "race::words == before"),
    (MODULE, "        for (std::uint32_t i = 0; i < 4; ++i) write_float(self + kPhase + 4 * i, phase[i]);\n", "", "60", "race::words == before"),
    # Show the first sample, or the sample of the next step.
    (MODULE, PHASES, "phase[i] + 0.0 * read_float(self + kAngle + 4 * i)", "60", PICTURE_CHECK),
    (MODULE, PHASES, "phase[i] + frames * read_float(self + kAngle + 4 * i)", "60", PICTURE_CHECK),
    (MODULE, "std::min(race_clock::frames(), maxFrames)", "race_clock::frames()", "60", "slow_phase =="),
    (MODULE, "enabled() ?", "true ?", "invalid", "rejected"),
    (MODULE, "enabled() ?", "false ?", "60", PHASE_CHECK),
    (MODULE, "    if (frames == 1.0) {", "    if (frames < 0.0) {", "30", "race::stores == stores"),
    ("race_clock.h", "kLongest = 0.1", "kLongest = 0.05", "60", "near(get(kShake + 0x18), 3 *"),
    ("race_clock.h", "kLongest = 0.1", "kLongest = 9.0", "60", "near(get(kShake + 0x18), 3 *"),
    ("race_clock.h", "std::fabs(count - 1.0) < 1e-3", "std::fabs(count - 1.0) < 1e-4", "60", "race::stores == stores_before"),
    ("race_clock.h", "std::getenv(name);", "std::getenv(name); if (text && *text == '2') return true;", "invalid", "rejected"),
)
CLOCK = tuple((*change, "60", PHASE_CHECK) for change in race_clock_check.CLOCK)

if __name__ == "__main__":
    sys.exit(race_clock_check.check("camera_shake", "MS_CAMERA_SHAKE_TIME", (binding.CAMERA_SHAKE,), MUTANTS,
                                    clock=CLOCK, test_invalid=True))
