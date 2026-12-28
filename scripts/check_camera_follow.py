"""Check that the race camera follows the vehicle at the speed of the console (MS_CAMERA_FOLLOW_TIME, src/motorstorm/camera_follow.cpp)

No game runs and no game file is read (scripts/race_clock_check.py).

Run: python scripts/check_camera_follow.py
"""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import native_game_binding as binding  # noqa: E402
import race_clock_check  # noqa: E402

MODULE = "camera_follow.cpp"
MUTANTS = (
    (MODULE, "std::min(race_clock::frames(), 1.0) : 1.0", "race_clock::frames() : 1.0"),
    (MODULE, "value * frames\n", "value * 1.0\n"),
    (MODULE, "? value / frames\n", "? value * 1.0\n"),
    (MODULE, ": 1.0 - std::pow(1.0 - value, frames)", ": value"),
    (MODULE, "vm_write32(kNumbers[i].address, before[i])", "if (i) vm_write32(kNumbers[i].address, before[i])"),
    (MODULE, "inside ? 1.0 : race_frames()", "inside && !context ? 1.0 : race_frames()"),
    (MODULE, "if (frames <= 0.0) frames = pause_frames();", "if (frames <= 0.0) frames = 0.0 * pause_frames();"),
    (MODULE, "* 1e-6 / race_clock::kFrame, 1.0)", "* 1e-6 / race_clock::kFrame, 100.0)"),
    (MODULE, "    if (frames == 1.0 || frames <= 0.0) {\n", "    if (frames == 1.0) {\n"),
    (MODULE, ", {0x100622D8, Number::way}", ""),
    (MODULE, "{0x100622DC, Number::part}, ", ""),
    (MODULE, ", {0x100622E0, Number::part}", ""),
    (MODULE, ", {0x10139898, Number::part}", ""),
    (MODULE, "run(context, game_original_vehicle_camera)", "game_original_vehicle_camera(context)"),
    (MODULE, " - before.place[i]) / frames", " - before.place[i]) / 1.0"),
    (MODULE, "kept = std::pow(damping, frames)", "kept = damping"),
    (MODULE, "const double way = valid ?", "const double way = valid || true ?"),
    (MODULE, "race_clock::write_float(kOffset + 4 * i,", "if (!i) race_clock::write_float(kOffset + 4 * i,"),
    (MODULE, " || !std::memcmp(&before, &after, sizeof after)) return;", ") return;"),
    (MODULE, "if (vm_read32(kView) == view) follow(", "if (vm_read32(kView) == view || true) follow("),
    (MODULE, "kRealStep = 0xA0", "kRealStep = 0x98"),
)

if __name__ == "__main__":
    sys.exit(race_clock_check.check("camera_follow", "MS_CAMERA_FOLLOW_TIME", (binding.VEHICLE_CAMERA, binding.FIXED_CAMERA), MUTANTS))
