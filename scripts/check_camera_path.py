"""Check that a camera on a path keeps the speed of the console (MS_CAMERA_PATH_TIME, src/motorstorm/camera_path.cpp)

No game runs and no game file is read (scripts/race_clock_check.py).

Run: python scripts/check_camera_path.py
"""

import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import native_game_binding as binding  # noqa: E402
import race_clock_check  # noqa: E402

MODULE = "camera_path.cpp"
MUTANTS = (  # each names a rate and the start of the CHECK that must fail
    (MODULE, "frames > 0 ? frames : (now - camera->seconds) / race_clock::kFrame", "frames", "60", "std::fabs(last - 5 - way) < 0.5 &&"),
    (MODULE, "frames > 0 ? frames : (now - camera->seconds) / race_clock::kFrame", "(now - camera->seconds) / race_clock::kFrame", "60", "near(locate(kCamera), 21.24, 1e-5)"),
    (MODULE, "std::clamp(frames > 0 ? frames : (now - camera->seconds) / race_clock::kFrame, 0.0, 1.0)", "(frames > 0 ? frames : (now - camera->seconds) / race_clock::kFrame)", "60", "locate(kCamera) == 21"),
    (MODULE, "> 0.5e-6", ">= 0.0", "30", "locate(kCamera) == 9 + i"),
    (MODULE, "> 0.5e-6", "> 2e-6", "30", "locate(kCamera) < 59"),
    (MODULE, " && moved == camera->place + 1.0f", " && moved != camera->place", "60", "std::fabs(last - 5 - way) < 0.5 &&"),
    (MODULE, "camera->locator == locator && ", "", "60", "seen == 51"),
    (MODULE, " && camera->path == path", "", "60", "seen == 61"),
    (MODULE, "if (camera) *camera = {};", "", "60", "seen == 62"),
    (MODULE, " || time_demo()", "", "60", "get(kTarget + 0x20) == get(kCamera + 0x20)"),
    (MODULE, "return system && vm_read32(system + kTimeDemo);", "return system && vm_read32(system + kTimeDemo) == 1;", "60", "get(kTarget + 0x20) == get(kCamera + 0x20)"),
    (MODULE, "vm_read32(locator) != kOnPath", "!vm_read32(locator)", "60", "std::fabs(last - 5 - way) < 0.5 &&"),
    (MODULE, "cameras[next++ % 2]", "cameras[0]", "60", "near(locate(kNew), 51 + 0.24 * i, 1e-5) &&"),
    (MODULE, "kRealTime = 0x98", "kRealTime = 0xA0", "60", "std::fabs(last - 5 - way) < 0.5 &&"),
    (MODULE, "    if (place != moved) race_clock::write_float(locator + kPlace, place);\n", "", "60", "std::fabs(last - 5 - way) < 0.5 &&"),
    (MODULE, "if (enabled() && locator)", "if (locator)"),   # with the switch off
    ("race_clock.h", "std::getenv(name);", "std::getenv(name); if (text && *text == '2') return true;", "invalid", "rejected"),
)
CLOCK = (
    (*race_clock_check.CLOCK[0], "60", "std::fabs(last - 5 - way) < 0.5 &&"),
    (*race_clock_check.CLOCK[1], "60", "std::fabs(last - 5 - way) < 0.5 &&"),
    (*race_clock_check.CLOCK[2], "60", "near(locate(kCamera), 21.24, 1e-5)"),
)


def check_log():
    texts = {name: (race_clock_check.SOURCES / name).read_text(encoding="utf-8") for name in (MODULE, "race_clock.h")}
    # Count reads and drop one write only in the fixture memory interface.
    texts[MODULE] = """#include "ppu_recomp.h"
std::uint32_t path_read(std::uint64_t);
void path_write(std::uint64_t, std::uint32_t);
#define vm_read32 path_read
#define vm_write32 path_write
""" + texts[MODULE]
    with tempfile.TemporaryDirectory(prefix="camera-path-log-") as folder:
        target = race_clock_check.build(Path(folder) / "log", "camera_path", texts)
        for clock, applied in (("T1", "10.75"), ("T3", "10.375")):
            for camera, log in (("1", "1"), ("0", "1"), ("1", "0"), ("1", None)):
                env = dict(os.environ, MS_CAMERA_PATH_TIME=camera)
                env.pop("MS_FRAME_TIME_LOG", None)
                if log is not None:
                    env["MS_FRAME_TIME_LOG"] = log
                proof = camera == log == "1"
                mode = "proof" if proof else "quiet" if camera == "1" else "off"
                run = subprocess.run([str(target), clock, mode], env=env, capture_output=True, text=True, timeout=120)
                expected = [f"[camera-path] clock={clock} moved=11 applied={applied}"] if proof else []
                if run.returncode or run.stderr.splitlines() != expected:
                    raise SystemExit(f"{clock} camera={camera} log={log}: unexpected path readback\n{run.stdout}{run.stderr}")


if __name__ == "__main__":
    check_log()
    sys.exit(race_clock_check.check("camera_path", "MS_CAMERA_PATH_TIME", (binding.CAMERA_LOCATION,), MUTANTS, clock=CLOCK, test_invalid=True))
