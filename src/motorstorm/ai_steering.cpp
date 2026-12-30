// MS_AI_STEER_TIME=1: the AI drivers steer at the pace of the console.
//
// Three numbers of their steering count per call and have no time in them:
//
// - FuzzyDriver_GetAction (0x72A20) steers by the error, by its change since the last call
//   and by the change of that change (4.2, 20 and 40 times on a bike). At 60 frames per
//   second a change is half as large, so the drivers steer with half of the damping.
// - DRIVER::GetAvoidanceForces (0x8265C) adds the avoidance to the distance to the line in
//   each call: at 60 frames per second the drivers dodge twice as fast.
// - DRIVER::Update (0x85EEC) keeps 0.994 of that distance in each call.
//
// The hooks give these numbers the time of the last step of the race (race_clock.h). Each
// original runs once per call as before, and so does all other code of the AI: it draws its
// random numbers in the same calls. No step is longer than that of the game, so at 30 frames
// per second and below nothing changes. The main thread only. Guest addresses are those of the
// debug ELF.
#include "race_clock.h"

void game_original_ai_action(ppu_context*);
void game_original_ai_avoidance(ppu_context*);
void game_original_ai_driver_update(ppu_context*);

namespace {
bool enabled() {
    static const bool value = race_clock::setting("MS_AI_STEER_TIME");
    return value;
}
// The last step of the race in frames of the console, and 1 at most. 0 in a pause.
double step_frames() { return enabled() ? std::min(race_clock::frames(), 1.0) : 1.0; }

constexpr std::uint32_t kChange = 4;         // PDControl: the last error at +0, its last change
constexpr std::uint32_t kDistance = 0x70;    // DRIVER: the distance to the line
constexpr std::uint32_t kKept = 0xE8351C;    // 0.994 in the TOC. Only DRIVER::Update and the unused ClampOffset read it

// The errors of one driver in the last two frames of the console.
class Errors {
public:
    std::uint32_t control = 0;   // its PDControl

    // Another race or a reset wrote the control: the game goes on from those numbers. A reset writes two zeros, and
    // a call can leave two zeros as well. After a short step they are marked (add), and the errors stay. After a whole
    // step two zeros say what the game knows: no error in the last two frames. Their signs do not matter.
    bool fresh() const {
        const std::uint32_t error = vm_read32(control), change = vm_read32(control + kChange);
        return error != last_ || change != change_ || (zeros(error, change) && !marked_);
    }
    void start() {
        const double error = race_clock::read_float(control);
        first_ = 0;
        count_ = 2;
        now_ = 0;
        sample_[0] = {-1.0, error - race_clock::read_float(control + kChange)};
        sample_[1] = {0.0, error};
    }
    // The error `ago` frames before the call that comes `frames` after the last one.
    double before(double frames, double ago) const {
        const double when = now_ + frames - ago;
        unsigned i = 1;
        while (i + 1 < count_ && at(i).time < when - kSame) ++i;
        const Sample &a = at(i - 1), &b = at(i);
        if (std::fabs(when - b.time) <= kSame) return b.error;
        if (std::fabs(when - a.time) <= kSame) return a.error;
        return a.error + (b.error - a.error) * (when - a.time) / (b.time - a.time);
    }
    void add(double frames, double error) {
        last_ = vm_read32(control);
        change_ = vm_read32(control + kChange);
        // The mark is the sign of the second zero, which no sum of the game shows. A whole step writes nothing.
        marked_ = frames != 1.0 && zeros(last_, change_);
        if (marked_ && change_ != kMark) vm_write32(control + kChange, change_ = kMark);
        now_ += frames;
        if (now_ - at(count_ - 1).time <= kSame) {   // a pause
            sample_[(first_ + count_ - 1) % kSize].error = error;
            return;
        }
        if (count_ == kSize) {
            ++first_;
            --count_;
        }
        sample_[(first_ + count_++) % kSize] = {now_, error};
        while (count_ > 2 && at(1).time <= now_ - 2.0) {   // one at or before the start stays
            ++first_;
            --count_;
        }
    }

private:
    static constexpr std::uint32_t kMark = 0x80000000u;
    static bool zeros(std::uint32_t error, std::uint32_t change) { return !((error | change) << 1); }

    static constexpr unsigned kSize = 64;
    static constexpr double kSame = 1e-6;
    struct Sample {
        double time, error;   // a change of two floats is exact in double, so the game gets the bits that it would have
    };
    const Sample& at(unsigned i) const { return sample_[(first_ + i) % kSize]; }

    Sample sample_[kSize] = {};
    unsigned first_ = 0, count_ = 0;
    double now_ = 0;
    std::uint32_t last_ = 0, change_ = 0;   // the words that the last call left
    bool marked_ = false;                   // two zeros of a short step
};

Errors& errors_of(std::uint32_t control) {
    static Errors all[32];
    static unsigned next = 0;
    for (Errors& errors : all)
        if (errors.control == control) {
            if (errors.fresh()) errors.start();
            return errors;
        }
    Errors& errors = all[next++ % 32];
    errors.control = control;
    errors.start();
    return errors;
}

void put(std::uint32_t address, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof bits);
    if (vm_read32(address) != bits) vm_write32(address, bits);
}
}  // namespace

// The original compares with the last call. It gets the error and the change of one frame of
// the console ago in their place.
void motorstorm_ai_action(ppu_context* context) {
    const auto place = static_cast<std::uint32_t>(context->gpr[3]), control = static_cast<std::uint32_t>(context->gpr[7]);
    if (!enabled()) {
        game_original_ai_action(context);
        return;
    }
    const double frames = step_frames();
    const float error = -race_clock::read_float(place);
    Errors& errors = errors_of(control);
    const double one = errors.before(frames, 1.0);
    put(control, static_cast<float>(one));
    put(control + kChange, static_cast<float>(one - errors.before(frames, 2.0)));
    game_original_ai_action(context);
    errors.add(frames, error);
}

void motorstorm_ai_avoidance(ppu_context* context) {
    const double frames = step_frames();
    const std::uint32_t distance = static_cast<std::uint32_t>(context->gpr[3]) + kDistance;
    const double before = race_clock::read_float(distance);
    game_original_ai_avoidance(context);
    if (frames == 1.0) return;
    const double added = race_clock::read_float(distance) - before;
    put(distance, static_cast<float>(before + added * frames));
}

void motorstorm_ai_driver_update(ppu_context* context) {
    const double frames = step_frames();
    if (frames == 1.0) {
        game_original_ai_driver_update(context);
        return;
    }
    const std::uint32_t before = vm_read32(kKept);
    put(kKept, static_cast<float>(std::pow(race_clock::read_float(kKept), frames)));
    try {
        game_original_ai_driver_update(context);
    } catch (...) {   // the game jumps out
        vm_write32(kKept, before);
        throw;
    }
    vm_write32(kKept, before);
}
