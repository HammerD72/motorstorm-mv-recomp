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
MUTANTS = (  # each names a rate and the start of the CHECK that must fail
    (MODULE, "std::min(race_clock::frames(), 1.0) : 1.0", "race_clock::frames() : 1.0", "20", "race::stores == 0"),
    (MODULE, "const double one = errors.before(frames, 1.0);", "const double one = race_clock::read_float(control);", "60", "gap < (rate == \"uneven\" ? 0.2 : 0.05) &&"),
    (MODULE, "one - errors.before(frames, 2.0)", "race_clock::read_float(control + kChange)", "60", "std::fabs(curved - (4.2 * 0.002 * time *"),
    (MODULE, "const float error = -race_clock::read_float(place);", "const float error = race_clock::read_float(place);", "60", "gap < (rate == \"uneven\" ? 0.2 : 0.05) &&"),
    (MODULE, "            if (errors.fresh()) errors.start();\n", "", "60", "near(steer(even, 1.0), 4.2 * 1.0 + 20 *"),
    (MODULE, " || change != change_", "", "60", "near(steer(even, 1.0), 4.2 * 1.0 + 20 * 0.5"),
    (MODULE, "        if (marked_ && change_ != kMark) vm_write32(control + kChange, change_ = kMark);\n", "", "60",
     "word(even) == 0 && word(even + 4) == 0x80000000u"),
    (MODULE, "marked_ = frames != 1.0 && zeros(last_, change_);", "marked_ = zeros(last_, change_);", "60", "steer(even, 0.0) == 0.0"),
    (MODULE, " || (zeros(error, change) && !marked_)", "", "60", "steer(even, 0.0) == 0.0"),
    (MODULE, "(zeros(error, change) && !marked_)", "zeros(error, change)", "60", "held < -0.9"),
    (MODULE, "(error | change) << 1", "error | change", "60", "steer(even, 0.0) == 0.0"),
    (MODULE, "const double error = race_clock::read_float(control);", "const float error = race_clock::read_float(control);", "60", "hooked == game(alone, error)"),
    (MODULE, "at(1).time <= now_ - 2.0", "at(1).time <= now_ - 1.0", "60", "std::fabs(curved - (4.2 * 0.002 * time *"),
    (MODULE, "        if (count_ == kSize) {\n            ++first_;\n            --count_;\n        }\n", "", "1500", "gap < (rate == \"uneven\" ? 0.2 : 0.05) &&"),
    (MODULE, "all[next++ % 32]", "all[0]", "60", "near(straight, 4.2 * 0.05 * time + 20 *"),
    (MODULE, "if (vm_read32(address) != bits) vm_write32(address, bits);", "vm_write32(address, bits);", "20", "race::stores == 0"),
    (MODULE, "before + added * frames", "before + added", "60", "gap < (rate == \"uneven\" ? 0.2 : 0.05) &&"),
    (MODULE, "std::pow(race_clock::read_float(kKept), frames)", "race_clock::read_float(kKept)", "60", "gap < (rate == \"uneven\" ? 0.2 : 0.05) &&"),
    (MODULE, "    }\n    vm_write32(kKept, before);\n", "    }\n", "60", "get(kKept) == 0.994f"),
    (MODULE, "        vm_write32(kKept, before);\n        throw;\n", "        throw;\n", "60", "caught && get(kKept) =="),
    (MODULE, "kKept = 0xE8351C", "kKept = 0xE83520", "60", "gap < (rate == \"uneven\" ? 0.2 : 0.05) &&"),
    (MODULE, "kDistance = 0x70", "kDistance = 0x74", "60", "gap < (rate == \"uneven\" ? 0.2 : 0.05) &&"),
)
CLOCK = (
    (*race_clock_check.CLOCK[0], "60", "gap < (rate == \"uneven\" ? 0.2 : 0.05) &&"),
    (*race_clock_check.CLOCK[1], "60", "gap < (rate == \"uneven\" ? 0.2 : 0.05) &&"),
    (*race_clock_check.CLOCK[2], "60", "gap < (rate == \"uneven\" ? 0.2 : 0.05) &&"),
)
RATES = ("30", "60", "175", "uneven", "20", "15", "1500")

if __name__ == "__main__":
    contracts = (binding.AI_ACTION, binding.AI_AVOIDANCE, binding.AI_DRIVER_UPDATE)
    sys.exit(race_clock_check.check("ai_steering", "MS_AI_STEER_TIME", contracts, MUTANTS, rates=RATES, clock=CLOCK, test_invalid=True))
