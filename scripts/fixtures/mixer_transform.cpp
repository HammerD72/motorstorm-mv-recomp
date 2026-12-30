// Compares the native Fourier transforms of the sound mixer with the plain form of
// mixer_transform_reference.h. scripts/check_mixer_transform.py builds and runs it.
//
// Every case runs both forms on copies of one local store and compares the whole store, so a
// write to a wrong place fails too. The tables, the places and the values are made here.
#include "mixer_transform.h"
#include "mixer_transform_reference.h"
#include "native_cpu.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <immintrin.h>
#include <memory>
#include <utility>
#include <vector>

using namespace motorstorm::game;
using reference::Store;
using reference::Word;

namespace {

int g_line;
[[noreturn]] void fail(const char* text, unsigned long long place = 0) {
    std::fprintf(stderr, "FAIL case %d: %s (%llX)\n", g_line, text, place);
    std::exit(1);
}
#define CHECK(condition) do { if (!(condition)) fail(#condition); } while (0)

std::uint64_t g_seed = 0x9e3779b97f4a7c15ull;
Word random_word() {
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 7;
    g_seed ^= g_seed << 17;
    return Word(g_seed >> 21);
}
Word below(Word limit) { return random_word() % limit; }
Word bits(float value) {
    Word result;
    std::memcpy(&result, &value, 4);
    return result;
}
float between(float low, float high) { return low + (high - low) * float(random_word() & 0xffffff) / 16777216.0f; }

constexpr Word kSize = 0x40000;
using Bytes = std::vector<std::uint8_t>;

// Factors, window and pairs. Ordinary ones are those of a Fourier transform of 1024 points. The
// others are random, so that no property of ordinary factors can hide a fault.
void make_tables(const Store& s, float* reciprocal, bool ordinary) {
    const struct { Word address, size; } parts[] = {
        {kMixerFirst, 256}, {kMixerSecond, 64}, {kMixerThird, 16}, {kMixerFourth, 4}};
    for (const auto& part : parts) {
        for (Word row = 0; row < 6; ++row) {
            for (Word i = 0; i < part.size; ++i) {
                const unsigned times[] = {1, 2, 3};
                const double angle = 6.283185307179586 * times[row / 2] * i / (4.0 * part.size);
                const float value = ordinary ? float(row & 1 ? std::sin(angle) : std::cos(angle)) : between(-2.0f, 2.0f);
                s.put(part.address + 4 * (row * part.size + i), bits(value));
            }
        }
    }
    for (Word i = 0; i < 1024; ++i) {
        const float window = ordinary ? 0.5f - 0.46f * float(std::cos(6.283185307179586 * i / 1024)) : between(1e-3f, 2.0f);
        s.put(kMixerWindow + 4 * i, bits(window));
        // An estimate need not be exact.
        reciprocal[i] = 1.0f / window * (1.0f + (ordinary ? 0.0f : between(-1e-3f, 1e-3f)));
    }
    // A column is exchanged with the one that has the first and the last of its six bits swapped and
    // the four bits between them changed: 12 of their 16 values in pairs, 4 values not. That is
    // the order of the program with another meaning of the middle bits.
    Word middle[16], partner[16];
    for (Word i = 0; i < 16; ++i) middle[i] = i;
    for (Word i = 15; i > 0; --i) std::swap(middle[i], middle[below(i + 1)]);
    for (Word i = 0; i < 16; ++i) partner[middle[i]] = middle[i < 12 ? i ^ 1 : i];
    Word pairs[36][2], next = 0;
    for (Word i = 0; i < 64; ++i) {
        const Word other = ((i & 1) << 5) | (partner[(i >> 1) & 15] << 1) | (i >> 5);
        if (other < i) continue;
        const Word side = below(2);
        pairs[next][side] = i;
        pairs[next++][side ^ 1] = other;
    }
    CHECK(next == 36);
    for (Word i = 35; i > 0; --i) {
        const Word k = below(i + 1);
        std::swap(pairs[i][0], pairs[k][0]);
        std::swap(pairs[i][1], pairs[k][1]);
    }
    for (Word i = 0; i < 36; ++i) {
        s.put(kMixerOrder + 8 * i, pairs[i][0]);
        s.put(kMixerOrder + 8 * i + 4, pairs[i][1]);
    }
}

constexpr Word kLimit = 0x5f000000u; // 2^63

// Many kinds of input. All values stay below the limit.
void make_values(const Store& s, Word address, Word count, unsigned kind) {
    const float scales[] = {1.0f, 32768.0f, 1e-30f, 1e-37f, 1e15f, 9.2e18f, 1e-3f, 3e-38f, 1e-42f};
    const float scale = scales[kind % 9];
    for (Word i = 0; i < count; ++i) s.put(address + 4 * i, bits(between(-scale, scale)));
    const auto each = [&](auto&& change) { for (Word i = 0; i < count; ++i) change(address + 4 * i, i); };
    switch (kind % 14) {
    case 1: each([&](Word at, Word) { if (random_word() & 1) s.put(at, random_word() & reference::kSign); }); break; // zeros of both signs
    case 2: each([&](Word at, Word) { if (below(4) == 0) s.put(at, random_word() & 0x807fffffu); }); break; // denormals
    case 3: each([&](Word at, Word i) { if (i > count / 3) s.put(at, 0); }); break; // the sound ends
    case 4: { const Word one = below(count); each([&](Word at, Word i) { if (i != one) s.put(at, 0); }); break; } // one value
    case 5: each([&](Word at, Word) { s.put(at, (random_word() % kLimit) | (random_word() & reference::kSign)); }); break; // any value
    case 6: each([&](Word at, Word) { s.put(at, (kLimit - 1) | (random_word() & reference::kSign)); }); break; // the largest
    case 7: each([&](Word at, Word) { s.put(at, random_word() & 0x807fffffu); }); break; // silent: denormals only
    case 8: each([&](Word at, Word) { s.put(at, random_word() & reference::kSign); }); break; // silent: zeros of both signs
    case 9: each([&](Word at, Word) { s.put(at, 0); }); break; // silent
    case 10: each([&](Word at, Word) { s.put(at, 0x00800000u | (random_word() & 0x80000001u)); }); break; // the smallest that are no zero
    case 11: { const Word one = below(count); each([&](Word at, Word i) { s.put(at, i == one ? 0x00800000u : 0); }); break; }
    default: break;
    }
}
bool is_silent(const Store& s, Word address, Word count) {
    for (Word i = 0; i < count; ++i)
        if (s.get(address + 4 * i) & 0x7f800000u) return false;
    return true;
}
bool is_large(const Store& s, Word address, Word count) {
    for (Word i = 0; i < count; ++i)
        if ((s.get(address + 4 * i) & 0x7fffffffu) >= kLimit) return true;
    return false;
}

// Four areas at random multiples of 16 that do not touch each other or the tables.
struct Places {
    Word input, output, work, overlap;
};
Places make_places() {
    const Word sizes[] = {4096, 4096, 8192, 2048};
    Word place[4];
    Word order[] = {0, 1, 2, 3};
    for (Word i = 3; i > 0; --i) std::swap(order[i], order[below(i + 1)]);
    Word at = 0x12910;
    for (const Word which : order) {
        at += 16 * below(0x80);
        place[which] = at;
        at += sizes[which];
    }
    return {place[0], place[1], place[2], place[3]};
}

enum class Kind { forward, forward_plain, inverse_overlap, inverse_window };

struct Totals {
    unsigned done = 0, silent = 0, refused = 0;
} g_totals;

void compare_pair(const reference::LastPair& expected, const MixerLastPair& last) {
    for (Word side = 0; side < 2; ++side)
        for (Word array = 0; array < 2; ++array)
            for (Word q = 0; q < 4; ++q)
                for (Word i = 0; i < 4; ++i)
                    if (bits(last.value[side][array][q][i]) != expected.column[side][array].value[q][i])
                        fail("the last pair of columns", side * 1000 + array * 100 + q * 10 + i);
}

void run_case(const Bytes& start, const MixerTables& tables, const float* reciprocal, const Places& p, Kind kind, unsigned controls) {
    const Store before{const_cast<std::uint8_t*>(start.data())};
    const bool backward = kind == Kind::inverse_overlap || kind == Kind::inverse_window;
    const bool silent = is_silent(before, p.input, 1024);
    const bool refused = is_large(before, p.input, 1024) || (kind == Kind::inverse_overlap && is_large(before, p.overlap, 512));
    Bytes native = start;
    std::uint8_t* const n = native.data();
    MixerLastPair last;
    std::memset(&last, 0x55, sizeof last);

    const unsigned caller = _mm_getcsr();
    _mm_setcsr(controls);
    const MixerResult result = backward
        ? mix_inverse(tables, n + p.input, n + p.output, n + p.work, kind == Kind::inverse_overlap ? n + p.overlap : nullptr, last)
        : mix_forward(tables, n + p.input, n + p.output, n + p.work, kind == Kind::forward, last);
    const unsigned after = _mm_getcsr();
    _mm_setcsr(caller);
    CHECK((after & 0xffc0u) == (controls & 0xffc0u)); // the controls of the caller

    if (refused) {
        CHECK(result == MixerResult::refused);
        if (native != start) fail("a refused transform wrote something");
        ++g_totals.refused;
        return;
    }
    CHECK(result == (silent ? MixerResult::silent : MixerResult::done));
    ++(silent ? g_totals.silent : g_totals.done);
    Bytes plain = start;
    const Store s{plain.data()};
    const reference::LastPair pair = kind == Kind::forward ? reference::forward(s, p.input, p.output, p.work, true)
        : kind == Kind::forward_plain ? reference::forward(s, p.input, p.output, p.work, false)
        : kind == Kind::inverse_overlap ? reference::inverse_overlap(s, p.input, p.output, p.work, p.overlap)
        : reference::inverse_window(s, p.input, p.output, p.work, reciprocal);
    if (plain != native) {
        Word at = 0;
        while (plain[at] == native[at]) ++at;
        std::fprintf(stderr, "input %X output %X work %X overlap %X\n", p.input, p.output, p.work, p.overlap);
        fail("the local store differs", at);
    }
    compare_pair(pair, last);
}

void check_table_limits(const Bytes& start, const float* reciprocal) {
    const auto reads = [&](Word address, Word value, float first_reciprocal) {
        Bytes store = start;
        if (address) Store{store.data()}.put(address, value);
        std::vector<float> inverse(reciprocal, reciprocal + 1024);
        inverse[0] = first_reciprocal;
        auto tables = std::make_unique<MixerTables>();
        return read_mixer_tables(store.data(), inverse.data(), *tables);
    };
    const float good = reciprocal[0];
    CHECK(reads(0, 0, good));
    CHECK(reads(0, 0, 2097152.0f) && !reads(0, 0, 2097152.25f)); // 2^21
    for (const Word place : {kMixerFirst, kMixerFirst + 6140, kMixerSecond, kMixerSecond + 1532, kMixerThird,
                             kMixerThird + 380, kMixerFourth, kMixerFourth + 92, kMixerWindow, kMixerWindow + 4092}) {
        CHECK(reads(place, 0x40000000u, good) && reads(place, 0xc0000000u, good)); // 2
        CHECK(!reads(place, 0x40000001u, good) && !reads(place, 0xc0000001u, good));
        CHECK(!reads(place, 0x7f800000u, good) && !reads(place, 0xffffffffu, good));
    }
    CHECK(reads(kMixerFirst, 0, good));
    CHECK(reads(kMixerWindow, 0x35800000u, good) && !reads(kMixerWindow, 0x357fffffu, good) && !reads(kMixerWindow, 0, good)); // 2^-20
    const Store s{const_cast<std::uint8_t*>(start.data())};
    for (Word i = 0; i < 72; ++i) {
        const Word place = kMixerOrder + 4 * i, other = kMixerOrder + 4 * ((i + 2) % 72);
        CHECK(!reads(place, 64, good) && !reads(place, 0xffffffffu, good)); // no such column
        CHECK(!reads(place, s.get(other), good));                          // a column twice
    }
    auto tables = std::make_unique<MixerTables>();
    // Each column once, but the neighbours of some columns come from other places.
    Bytes other_order = start;
    const Store o{other_order.data()};
    Word first = 0;
    while (o.get(kMixerOrder + 8 * first) == o.get(kMixerOrder + 8 * first + 4)) ++first;
    Word second = first + 1;
    while (o.get(kMixerOrder + 8 * second) == o.get(kMixerOrder + 8 * second + 4)) ++second;
    const Word swapped = o.get(kMixerOrder + 8 * first);
    o.put(kMixerOrder + 8 * first, o.get(kMixerOrder + 8 * second));
    o.put(kMixerOrder + 8 * second, swapped);
    CHECK(!read_mixer_tables(other_order.data(), reciprocal, *tables));
    // A column without a pair.
    Bytes missing = start;
    const Store m{missing.data()};
    m.put(kMixerOrder + 8 * first, m.get(kMixerOrder + 8 * first + 4));
    CHECK(!read_mixer_tables(missing.data(), reciprocal, *tables));
    // 32 pairs name all columns and keep the neighbours, but four of them come twice.
    Bytes repeated = start;
    Word pair = 0;
    for (Word i = 0; i < 64; ++i) {
        const Word other = ((i & 1) << 5) | ((((i >> 1) & 15) ^ 1) << 1) | (i >> 5);
        if (other < i) continue;
        for (Word place = pair++; place < 36; place += 32) {
            Store{repeated.data()}.put(kMixerOrder + 8 * place, i);
            Store{repeated.data()}.put(kMixerOrder + 8 * place + 4, other);
        }
    }
    CHECK(pair == 32);
    CHECK(!read_mixer_tables(repeated.data(), reciprocal, *tables));
}

} // namespace

int main(int argc, char** argv) {
    if (!supports_native_world_transforms()) return 77;
    const int rounds = argc > 1 ? std::atoi(argv[1]) : 200;
    Bytes start(kSize);
    std::vector<float> reciprocal(1024);
    auto tables = std::make_unique<MixerTables>();
    for (int round = 0; round < rounds; ++round) {
        g_line = round;
        const Store s{start.data()};
        if (round % 8 == 0) {
            for (auto& byte : start) byte = std::uint8_t(random_word());
            make_tables(s, reciprocal.data(), round % 16 == 0);
            CHECK(read_mixer_tables(start.data(), reciprocal.data(), *tables));
            if (round < 16) check_table_limits(start, reciprocal.data());
        }
        const Places p = make_places();
        for (const Kind kind : {Kind::forward, Kind::forward_plain, Kind::inverse_overlap, Kind::inverse_window}) {
            make_values(s, p.input, 1024, unsigned(round));
            make_values(s, p.overlap, 512, random_word() % 1000);
            // In every fifth case one value reaches the limit: in the input or in the overlap buffer.
            if (round % 5 == 4) {
                const Word large = kLimit | (random_word() & (random_word() & 1 ? reference::kSign : 0xffffffffu));
                if (random_word() & 1) s.put(p.input + 4 * below(1024), large);
                else s.put(p.overlap + 4 * below(512), large);
            }
            // The mode of the SPU, and all rounding modes with and without zeros for denormals.
            const unsigned controls = round % 3 ? 0xffc0u : 0x1f80u | below(4) << 13 | below(2) << 15 | below(2) << 6;
            run_case(start, *tables, reciprocal.data(), p, kind, controls);
        }
    }
    CHECK(rounds < 100 || (g_totals.done && g_totals.silent && g_totals.refused));
    std::printf("%d rounds: %u transforms equal, %u silent, %u refused\n", rounds, g_totals.done, g_totals.silent, g_totals.refused);
    return 0;
}
