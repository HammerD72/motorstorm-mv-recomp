"""Check that the AI drivers steer at the pace of the console (MS_AI_STEER_TIME, src/motorstorm/ai_steering.cpp)

No game runs and no game file is read (scripts/race_clock_check.py).

Run: python scripts/check_ai_steering.py
"""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import native_game_binding as binding  # noqa: E402
import race_clock_check  # noqa: E402

MODULE = "ai_steering.cpp"
MUTANTS = (
    (MODULE, "std::min(race_clock::frames(), 1.0) : 1.0", "race_clock::frames() : 1.0"),
    (MODULE, "const float one = errors.before(frames, 1.0);", "const float one = race_clock::read_float(control);"),
    (MODULE, "one - errors.before(frames, 2.0)", "race_clock::read_float(control + kChange)"),
    (MODULE, "const float error = -race_clock::read_float(place);", "const float error = race_clock::read_float(place);"),
    (MODULE, "            if (errors.fresh()) errors.start();\n", ""),
    (MODULE, " || vm_read32(control + kChange) != change_", ""),
    (MODULE, "at(1).time <= now_ - 2.0", "at(1).time <= now_ - 1.0"),
    (MODULE, "        if (count_ == kSize) {\n            ++first_;\n            --count_;\n        }\n", ""),
    (MODULE, "all[next++ % 32]", "all[0]"),
    (MODULE, "if (vm_read32(address) != bits) vm_write32(address, bits);", "vm_write32(address, bits);"),
    (MODULE, "before + added * frames", "before + added"),
    (MODULE, "std::pow(race_clock::read_float(kKept), frames)", "race_clock::read_float(kKept)"),
    (MODULE, "    }\n    vm_write32(kKept, before);\n", "    }\n"),
    (MODULE, "        vm_write32(kKept, before);\n        throw;\n", "        throw;\n"),
    (MODULE, "kKept = 0xE8351C", "kKept = 0xE83520"),
    (MODULE, "kDistance = 0x70", "kDistance = 0x74"),
)
RATES = ("30", "60", "175", "uneven", "20", "15", "1500")

if __name__ == "__main__":
    contracts = (binding.AI_ACTION, binding.AI_AVOIDANCE, binding.AI_DRIVER_UPDATE)
    sys.exit(race_clock_check.check("ai_steering", "MS_AI_STEER_TIME", contracts, MUTANTS, rates=RATES))
