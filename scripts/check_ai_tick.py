"""Check that the AI drivers think once per frame of the console (MS_AI_TICK, src/motorstorm/ai_tick.cpp)

No game runs and no game file is read (scripts/race_clock_check.py).

Run: python scripts/check_ai_tick.py
"""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import native_game_binding as binding  # noqa: E402
import race_clock_check  # noqa: E402

MODULE = "ai_tick.cpp"
MUTANTS = (
    (MODULE, "ai.owed < 1.0 - 1e-6", "ai.owed < 2.0"),
    (MODULE, "ai.owed < 1.0 - 1e-6", "false"),
    (MODULE, "step && ai.owed", "ai.owed"),
    (MODULE, "step ? ai.owed - 1.0 : 0.0", "0.0"),
    (MODULE, "ai.step = ai.elapsed;", "ai.step = step;"),
    (MODULE, "    ai.elapsed = 0;\n", ""),
    (MODULE, "        waits = waits || pressed;\n", ""),
    (MODULE, "waits = waits || pressed;", "waits = pressed;"),
    (MODULE, "    waits = false;\n", ""),
    (MODULE, "    if (gives) vm_write8(press, 0);\n", ""),
    (MODULE, "waits && press && !pressed", "waits && press"),
    (MODULE, "kReset = 0x1EC", "kReset = 0x1F0"),
    (MODULE, "    original(context);\n    ai_step = 0;\n", "    original(context);\n"),
    (MODULE, "if (ai_step && static_cast<std::uint32_t>(context->gpr[3]) == race_clock::step_address())", "if (ai_step)"),
)

if __name__ == "__main__":
    sys.exit(race_clock_check.check("ai_tick", "MS_AI_TICK", (binding.AI_RACE_PRE_UPDATE, binding.AI_RACE_UPDATE, binding.TIME_SECONDS), MUTANTS))
