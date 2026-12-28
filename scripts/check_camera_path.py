"""Check that a camera on a path keeps the speed of the console (MS_CAMERA_PATH_TIME, src/motorstorm/camera_path.cpp)

No game runs and no game file is read (scripts/race_clock_check.py).

Run: python scripts/check_camera_path.py
"""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import native_game_binding as binding  # noqa: E402
import race_clock_check  # noqa: E402

MODULE = "camera_path.cpp"
MUTANTS = (
    (MODULE, "frames > 0 ? frames : (now - camera->seconds) / race_clock::kFrame", "frames"),
    (MODULE, "frames > 0 ? frames : (now - camera->seconds) / race_clock::kFrame", "(now - camera->seconds) / race_clock::kFrame"),
    (MODULE, "std::clamp(frames > 0 ? frames : (now - camera->seconds) / race_clock::kFrame, 0.0, 1.0)", "(frames > 0 ? frames : (now - camera->seconds) / race_clock::kFrame)"),
    (MODULE, " && moved == camera->place + 1.0f", " && moved != camera->place"),
    (MODULE, "camera->locator == locator && ", ""),
    (MODULE, " && camera->path == path", ""),
    (MODULE, "if (camera) *camera = {};", ""),
    (MODULE, " || time_demo()", ""),
    (MODULE, "return system && vm_read32(system + kTimeDemo);", "return system && vm_read32(system + kTimeDemo) == 1;"),
    (MODULE, "vm_read32(locator) != kOnPath", "!vm_read32(locator)"),
    (MODULE, "cameras[next++ % 2]", "cameras[0]"),
    (MODULE, "kRealTime = 0x98", "kRealTime = 0xA0"),
    (MODULE, "    if (place != moved) race_clock::write_float(locator + kPlace, place);\n", ""),
    (MODULE, "if (enabled() && locator)", "if (locator)"),
)

if __name__ == "__main__":
    sys.exit(race_clock_check.check("camera_path", "MS_CAMERA_PATH_TIME", (binding.CAMERA_LOCATION,), MUTANTS))
