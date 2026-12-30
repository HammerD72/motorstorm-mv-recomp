// An authored festival for src/motorstorm/replay_ticket.cpp (scripts/check_replay_ticket.py). No game data.
// The Organiser, its tickets and the ticket page have the memory layout of the game. Each stand-in of a game
// function does with them what the function does. A function that is bound to the module is called through its
// hook, as in the build, or alone.
#include "ppu_recomp.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

void motorstorm_first_ticket(ppu_context*);
void motorstorm_ticket_choice(ppu_context*);
void motorstorm_ticket_event(ppu_context*);
void motorstorm_ticket_races(ppu_context*);
void motorstorm_ticket_points(ppu_context*);
void motorstorm_race_result(ppu_context*);
void motorstorm_profile_save(ppu_context*);

static int bad;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); ++bad; } } while (0)

// The memory of the game, in pages. Only an address that a test has set up can be read.
static std::map<std::uint32_t, std::array<std::uint8_t, 0x1000>> pages;
static std::uint8_t& cell(std::uint64_t address) {
    const auto page = pages.find(static_cast<std::uint32_t>(address) >> 12);
    if (page != pages.end()) return page->second[address & 0xFFF];
    CHECK(page != pages.end());   // an address without memory
    static std::uint8_t nothing;
    return nothing = 0;
}
std::uint8_t vm_read8(std::uint64_t address) { return cell(address); }
std::uint32_t vm_read32(std::uint64_t address) {
    std::uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i) value = value << 8 | cell(address + i);
    return value;
}
void vm_write8(std::uint64_t address, std::uint8_t value) { cell(address) = value; }
void vm_write32(std::uint64_t address, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) cell(address + i) = static_cast<std::uint8_t>(value >> (24 - 8 * i));
}

namespace {
using u32 = std::uint32_t;
// The objects of the game, and three of its variables.
constexpr u32 ORGANISER = 0x40001000, SETTINGS = 0x40002000, PROFILE = 0x40003000, PAGE = 0x40010000, LIST = 0x40011000;
constexpr u32 TICKETS = 0x40020000, TICKET = 0x200, INFO = 0x40030000, RACES = 0x40040000, NAMES = 0x40050000, STACK = 0x40100000, TOC = 0x1234;
constexpr u32 IS_DEMO = 0x1013BBA8, EXTRA = 0x10066438, DEMO_TICKET = 0x1006643C, NONE = 0xFFFFFFFF;
constexpr u32 MODE = 0x4, CURRENT = 0x8, RACE = 0xC, POINTS = 0x10, BEGIN = 0x20C, END = 0x210;                       // the Organiser
constexpr u32 COUNT = 0x14, LOCKED = 0x20, RECORD = 0x28, SAVED = 0x108;                                              // a ticket
constexpr u32 OPEN = 0x23, PLAYED = 0x30, MEDAL = 0x34;                                                               // the record of a race
constexpr u32 TRACKS = 0x18, SHOWN = 0xA0, BEFORE = 0xA4, SIGN = 0xAD, STATE = 0xB0, NAME = 0xB4, HELP = 0x2C0, FIRST = 0x2C1;       // the page
constexpr u32 UNLOCKED = 0xD1, SAVING = 0xDB, PUBLIC_DEMO = 0xDC;                                                     // the settings
enum Event : u32 { RIGHT = 0, ACCEPT = 4, DOWN = 0x35, BACK = 8, LEFT = 0x3F, NOTHING = 0x30 };
enum Mode : u32 { FESTIVAL = 1, WRECKREATION = 2, ONLINE = 3 };

bool hooked;                 // whether a bound function is called through its hook
std::string thrown;          // the bound function that the game jumps out of
u32 statistics;              // of the profile: each race changes them
std::vector<std::uint8_t> file;
int writes;
struct Screen {
    std::string points, price, names[4], events[4];
    bool dark, sign;
    u32 frame;               // the race that the frame is around
} screen;
struct Jump {};              // the game leaves a function without a return

u32 get(u32 a) { return vm_read32(a); }
void put(u32 a, u32 v) { for (u32 i = 0; i < 4; ++i) cell(a + i) = static_cast<std::uint8_t>(v >> (24 - 8 * i)); }
std::string text(u32 a) { std::string out; while (cell(a)) out += static_cast<char>(cell(a++)); return out; }
void put_text(u32 a, const std::string& value) {
    for (const char letter : value) cell(a++) = static_cast<std::uint8_t>(letter);
    cell(a) = 0;
}
u32 ticket_at(u32 index) { return TICKETS + index * TICKET; }
u32 record(u32 ticket, u32 race) { return ticket + RECORD + 0x40 * race; }
u32 races_of(u32 index) { return 1 + index % 4; }
std::string ticket_name(u32 index) { return "Ticket No. " + std::to_string(index + 1); }
u32 track_of(u32 ticket, u32 race) { return (3 * ticket + race) % 8; }
std::string race_name(u32 ticket, u32 race) { return "Race " + std::to_string(ticket + 1) + "-" + std::to_string(race + 1); }

// What a save holds of the tickets: from the lock to the last record.
std::vector<std::uint8_t> saved_part(u32 index) {
    std::vector<std::uint8_t> out;
    for (u32 i = 0; i < SAVED; ++i) out.push_back(cell(ticket_at(index) + LOCKED + i));
    return out;
}
std::vector<std::uint8_t> all_tickets() {
    std::vector<std::uint8_t> out;
    for (u32 i = 0; i < 22; ++i) for (const std::uint8_t byte : saved_part(i)) out.push_back(byte);
    return out;
}

// A call. The registers r3 to r12 hold nothing after it but the result.
ppu_context at(u32 r3, u32 r4 = 0, u32 r5 = 0) {
    ppu_context c{};
    for (int r = 0; r < 32; ++r) c.gpr[r] = 0x5000u + static_cast<unsigned>(r);
    c.gpr[1] = STACK; c.gpr[2] = TOC; c.gpr[3] = r3; c.gpr[4] = r4; c.gpr[5] = r5;
    return c;
}
void leave(ppu_context* c, u32 result = 0xDEAD0003) {
    for (u32 r = 4; r <= 12; ++r) c->gpr[r] = 0xDEAD0000u + r;
    c->gpr[3] = result;
}
u32 call(void (*hook)(ppu_context*), void (*original)(ppu_context*), u32 r3, u32 r4 = 0, u32 r5 = 0) {
    ppu_context c = at(r3, r4, r5);
    (hooked ? hook : original)(&c);
    for (int r = 13; r < 32; ++r) CHECK(c.gpr[r] == 0x5000u + static_cast<unsigned>(r));
    CHECK(c.gpr[1] == STACK && c.gpr[2] == TOC);
    return static_cast<u32>(c.gpr[3]);
}
void jump_out(const char* function) { if (thrown == function) throw Jump{}; }

// The Organiser.
u32 current() { return get(ORGANISER + CURRENT); }
void select_ticket(u32 ticket) {
    if (current() != ticket) put(ORGANISER + RACE, NONE);
    put(ORGANISER + CURRENT, ticket);
}
bool race_chosen() { return static_cast<std::int32_t>(get(ORGANISER + RACE)) >= 0; }
bool any_race_finished() {
    for (u32 i = 0; i < 22; ++i) for (u32 race = 0; race < races_of(i); ++race) if (get(record(ticket_at(i), race) + PLAYED)) return true;
    return false;
}
// The points of the medals open the tickets. A medal opens the next race of its ticket.
void evaluate() {
    u32 points = 0;
    for (u32 i = 0; i < 22; ++i) for (u32 race = 0; race < races_of(i); ++race) {
        const u32 medal = get(record(ticket_at(i), race) + MEDAL);
        points += 10 * medal;
        if (medal && race + 1 < races_of(i)) cell(record(ticket_at(i), race + 1) + OPEN) = 1;
    }
    put(ORGANISER + POINTS, points);
    for (u32 i = 0; i < 22; ++i) cell(ticket_at(i) + LOCKED) = points < get(get(ticket_at(i)) + 0xC);
}

// The page.
void assign_race_info() {
    for (u32 race = 0; race < 4; ++race) {
        const u32 info = get(current() + 4 + 4 * race);
        screen.names[race] = info ? text(get(info + 4)) : "";
    }
}
void choose_in_ticket(u32 event) {
    const u32 now = get(ORGANISER + RACE), next = event == RIGHT || event == LEFT ? now ^ 1 : now ^ 2, ticket = current();
    if (get(PAGE + SHOWN) == NONE || next >= get(ticket + COUNT)) return;
    const bool open = cell(record(ticket, next) + OPEN) || get(get(ticket + 4 + 4 * next) + 0x18) || cell(SETTINGS + UNLOCKED) == 1 || cell(IS_DEMO);
    if (open) { put(ORGANISER + RACE, next); screen.frame = next; }
}
}  // namespace

void game_original_first_ticket(ppu_context* c) {   // Organiser::GetFirstUncompleteTicketIndex()
    CHECK(c->gpr[3] == ORGANISER);
    const u32 last = (get(ORGANISER + END) - get(ORGANISER + BEGIN)) / 4 - 1;
    u32 answer = 0;
    for (u32 i = last; i-- > 0;)
        for (u32 race = 0; race < races_of(i); ++race) if (get(record(ticket_at(i), race) + MEDAL) != 3) answer = i;
    leave(c, answer);
}
void game_original_ticket_races(ppu_context* c) {   // FestivalMenuState::UpdateTicketInfo()
    CHECK(c->gpr[3] == PAGE);
    for (u32 race = 0; race < 4; ++race) {
        const u32 ticket = current(), info = get(PAGE + SHOWN) == NONE ? 0 : get(ticket + 4 + 4 * race);
        const bool open = info && (get(info + 0x18) || cell(record(ticket, race) + OPEN) || cell(SETTINGS + UNLOCKED) == 1);
        screen.events[race] = !info ? "" : open ? text(get(info + 4)) : "?";
        jump_out("races");
    }
    screen.frame = get(ORGANISER + RACE);
    leave(c);
}
void game_original_ticket_points(ppu_context* c) {   // FestivalMenuState::UpdatePointsStatus()
    CHECK(c->gpr[3] == PAGE);
    const u32 ticket = current();
    screen.points = std::to_string(get(ticket + 0x18)) + " / " + std::to_string(get(ticket + 0x1C)) + ", " + std::to_string(get(ORGANISER + POINTS));
    screen.dark = false;
    screen.price = "";
    jump_out("points");
    if (cell(ticket + LOCKED) && !cell(SETTINGS + UNLOCKED) && !cell(IS_DEMO) && get(PAGE + SHOWN) != NONE) {
        screen.dark = true;
        screen.price = std::to_string(get(get(ticket) + 0xC));
    }
    leave(c);
}
static void points() { call(motorstorm_ticket_points, game_original_ticket_points, PAGE); }
static void races() { call(motorstorm_ticket_races, game_original_ticket_races, PAGE); }
void game_original_ticket_choice(ppu_context* c) {   // FestivalMenuState::TicketChoice(int)
    CHECK(c->gpr[3] == PAGE);
    const u32 step = static_cast<u32>(c->gpr[4]), begin = get(ORGANISER + BEGIN), extra = get(EXTRA);
    const u32 all = (get(ORGANISER + END) - begin) / 4, count = all - extra, now = get(PAGE + SHOWN);
    if (cell(IS_DEMO) || race_chosen() || get(PAGE + STATE)) { leave(c); return; }
    put(PAGE + STATE, static_cast<std::int32_t>(step) > 0 ? 2 : 3);
    u32 next;
    if (now == NONE && step == NONE) next = count - 1;
    else if (now == NONE && step == 1) next = 0;
    else if ((now == 0 && step == NONE) || (now == count - 1 && step == 1)) next = NONE;
    else next = (now + all - extra + step) % count;
    put(PAGE + BEFORE, now);
    put(PAGE + SHOWN, next);
    const u32 ticket = get(begin + 4 * (next == NONE ? 0 : next));
    put_text(PAGE + NAME, next == NONE ? "Card" : text(get(get(ticket) + 4)));
    select_ticket(ticket);
    jump_out("choice");
    cell(PAGE + SIGN) = next != NONE && cell(current() + LOCKED) && cell(SETTINGS + UNLOCKED) != 1;
    assign_race_info();
    points();
    leave(c);
}
static void choice(u32 step) { call(motorstorm_ticket_choice, game_original_ticket_choice, PAGE, step); }
void game_original_ticket_event(ppu_context* c) {   // FestivalMenuState::HandleEvent(Event)
    CHECK(c->gpr[3] == PAGE);
    const u32 event = static_cast<u32>(c->gpr[4]), ticket = current(), shown = get(PAGE + SHOWN), state = get(PAGE + STATE);
    if (state == 10) { leave(c, ACCEPT); return; }
    if (state && state != 9) { leave(c, NOTHING); return; }
    jump_out("event");
    u32 answer = event;
    if (event == RIGHT || event == LEFT) {
        if (race_chosen()) choose_in_ticket(event);
        else choice(event == RIGHT ? 1 : NONE);
    } else if (event == DOWN) {
        if (race_chosen()) choose_in_ticket(event);
    } else if (event == BACK) {
        if (race_chosen() || shown == NONE) { put(PAGE + STATE, 5); answer = NOTHING; }
    } else if (event == ACCEPT) {
        answer = NOTHING;
        if (!race_chosen()) {
            if (cell(ticket + LOCKED) && cell(SETTINGS + UNLOCKED) != 1 && shown != NONE && !cell(IS_DEMO)) { leave(c, answer); return; }
            put(PAGE + STATE, 4);
            put(ORGANISER + RACE, 0);
            races();
        } else {
            put(PAGE + STATE, shown == NONE ? 5 : 8);
        }
    }
    leave(c, answer);
}
void game_original_race_result(ppu_context* c) {   // Organiser::ApplyRaceResult(int, int)
    CHECK(c->gpr[3] == ORGANISER);
    const u32 position = static_cast<u32>(c->gpr[4]), time = static_cast<u32>(c->gpr[5]);
    if (get(ORGANISER + MODE) == FESTIVAL && !cell(SETTINGS + UNLOCKED)) {
        const u32 result = record(current(), get(ORGANISER + RACE)), medal = position <= 3 ? 4 - position : 0;
        put(result + PLAYED, get(result + PLAYED) + 1);
        put(result + 0x2C, time);
        if (get(result + 0x38) > position) put(result + 0x38, position);
        if (get(result + MEDAL) < medal) put(result + MEDAL, medal);
        evaluate();
    }
    leave(c);
}
void game_original_profile_save(ppu_context* c) {   // PlayerProfile::Save()
    CHECK(c->gpr[3] == PROFILE);
    if (cell(SETTINGS + SAVING)) {
        file = all_tickets();
        file.push_back(static_cast<std::uint8_t>(statistics));
        ++writes;
    }
    leave(c);
}

namespace {
void save() { call(motorstorm_profile_save, game_original_profile_save, PROFILE); }

// 22 tickets, the last one for the demo. The first three are open from the start.
void new_game(Mode mode = FESTIVAL) {
    pages.clear();
    for (const u32 block : {0x10066000u, 0x10138000u, 0x1013B000u, ORGANISER, SETTINGS, PROFILE, PAGE, LIST}) pages[block >> 12] = {};
    for (u32 i = 0; i < 0x10; ++i) for (const u32 block : {TICKETS, INFO, RACES, NAMES}) pages[(block >> 12) + i] = {};
    put(0x10138D18, ORGANISER); put(0x10138E48, SETTINGS); put(EXTRA, 1); put(DEMO_TICKET, 21);
    cell(SETTINGS + SAVING) = 1;
    u32 name = NAMES;
    const auto named = [&](const std::string& value) { const u32 at = name; put_text(at, value); name += 0x20; return at; };
    put(PAGE + TRACKS, PAGE + 0x800);
    for (u32 i = 0; i < 8; ++i) put(PAGE + 0x800 + 4 * i, named("Track " + std::to_string(i)));
    for (u32 i = 0; i < 22; ++i) {
        const u32 ticket = ticket_at(i), info = INFO + 0x20 * i;
        put(LIST + 4 * i, ticket);
        put(ticket, info);
        put(info + 4, named(ticket_name(i)));
        put(info + 8, 1);
        put(info + 0xC, i < 3 || i == 21 ? 0 : 10 * i);
        put(ticket + COUNT, races_of(i));
        put(ticket + 0x1C, 30 * races_of(i));
        for (u32 race = 0; race < races_of(i); ++race) {
            const u32 row = RACES + 0x100 * i + 0x40 * race;
            put(ticket + 4 + 4 * race, row);
            put(row, track_of(i, race));
            put(row + 4, named(race_name(i, race)));
            put(row + 0x18, race == 0);
            put(record(ticket, race) + 0x38, 0x7FFFFFFF);
        }
    }
    put(ORGANISER + BEGIN, LIST); put(ORGANISER + END, LIST + 4 * 22); put(ORGANISER + RACE, NONE); put(ORGANISER + MODE, mode);
    put(LIST - 4, 0x7FFFFFF0);   // what lies in front of the list is no ticket
    cell(PAGE + FIRST) = 1;
    evaluate();
    screen = {};
    file.clear();
    writes = 0;
    statistics = 0;
}
// The medals of a player who has finished the first two tickets.
void some_progress() {
    for (u32 i = 0; i < 2; ++i) for (u32 race = 0; race < races_of(i); ++race) {
        put(record(ticket_at(i), race) + PLAYED, 1);
        put(record(ticket_at(i), race) + MEDAL, 3);
    }
    evaluate();
}
void enter() {   // FestivalMenuState::EntryAction
    if (get(SETTINGS + PUBLIC_DEMO) == 1) cell(IS_DEMO) = 1;
    if (cell(PAGE + FIRST)) {
        put(PAGE + SHOWN, call(motorstorm_first_ticket, game_original_first_ticket, ORGANISER));
        put(ORGANISER + CURRENT, get(get(ORGANISER + BEGIN) + 4 * get(PAGE + SHOWN)));
        cell(PAGE + FIRST) = 0;
    }
    cell(PAGE + HELP) = !any_race_finished() && !cell(IS_DEMO) && cell(SETTINGS + UNLOCKED) != 1;
    if (cell(PAGE + HELP)) { put(PAGE + SHOWN, NONE); put(PAGE + BEFORE, 0); }
    if (cell(IS_DEMO)) {
        put(PAGE + SHOWN, get(DEMO_TICKET));
        select_ticket(get(get(ORGANISER + BEGIN) + 4 * get(DEMO_TICKET)));
    }
    put_text(PAGE + NAME, get(PAGE + SHOWN) == NONE ? "Card" : ticket_name(get(PAGE + SHOWN)));
    put(PAGE + STATE, 1);
    points();
}
void update() {   // FestivalMenuState::Update, one state of the page per call
    const u32 state = get(PAGE + STATE);
    if (state == 1) {
        if (cell(PAGE + HELP) || cell(IS_DEMO)) {
            put(PAGE + STATE, 12);
        } else {
            races();
            screen.sign = cell(PAGE + SIGN);
            put(PAGE + STATE, race_chosen() ? 9 : 0);
        }
        assign_race_info();
    } else if (state == 2 || state == 3) {
        screen.sign = cell(PAGE + SIGN);
        put(PAGE + STATE, 0);
    } else if (state == 4 || state == 11) {
        put(PAGE + STATE, 9);
    } else if (state == 5) {
        put(ORGANISER + RACE, NONE);
        put(PAGE + STATE, 0);
        if (get(PAGE + SHOWN) == NONE) choice(1);
    } else if (state == 8) {
        put(PAGE + STATE, 10);
    } else if (state == 12) {
        put(ORGANISER + RACE, 0);
        if (cell(IS_DEMO)) races();
        put(PAGE + STATE, cell(PAGE + HELP) ? 11 : 3);
    }
}
void settle() { for (int i = 0; i < 6; ++i) update(); }
u32 event(u32 code) {
    const u32 answer = call(motorstorm_ticket_event, game_original_ticket_event, PAGE, code);
    settle();
    return answer;
}
void play() {   // PLAY in the main menu
    put(ORGANISER + MODE, FESTIVAL);
    if (current()) put(ORGANISER + RACE, NONE);
    enter();
    settle();
}
// The end of a race: the result, the next race of the ticket, and the save.
void finish(u32 position) {
    call(motorstorm_race_result, game_original_race_result, ORGANISER, position, 4500);
    const u32 next = get(ORGANISER + RACE) + (position >= 1 && position <= 3);
    put(ORGANISER + RACE, next < get(current() + COUNT) ? next : NONE);
    ++statistics;
    save();
}
void race(u32 position) {
    CHECK(event(ACCEPT) == NOTHING && event(NOTHING) == ACCEPT);
    finish(position);
}
u32 shown() { return get(PAGE + SHOWN); }
std::string look() {   // what the player sees
    std::string out = text(PAGE + NAME) + " | " + screen.points + " | " + screen.price + (screen.dark ? " dark" : "") + (screen.sign ? " sign" : "");
    if (race_chosen()) for (u32 i = 0; i < 4; ++i) out += " [" + screen.events[i] + "]" + (get(ORGANISER + RACE) == i ? "*" : "");
    return out + "\n";
}

// Everything that a player can do, written down. Two games that act alike write the same.
std::string session(bool with_hooks, Mode mode, void (*prepare)()) {
    hooked = with_hooks;
    new_game();
    if (prepare) prepare();
    put(ORGANISER + MODE, 0);
    std::string out;
    const auto note = [&](u32 answer) { out += std::to_string(answer) + " " + look(); };
    save();
    play();
    put(ORGANISER + MODE, mode);
    note(0);
    note(event(ACCEPT));
    for (int i = 0; i < 23; ++i) {
        note(event(RIGHT));
        note(event(ACCEPT));
        if (get(PAGE + STATE) != 9) continue;
        for (const u32 code : {RIGHT, DOWN, LEFT, DOWN, DOWN, ACCEPT, BACK}) note(event(code));
        if (get(PAGE + STATE) == 10) { put(PAGE + STATE, 5); settle(); }
    }
    for (const u32 code : {ACCEPT, ACCEPT, NOTHING}) note(event(code));
    finish(1);
    enter();
    settle();
    note(0);
    for (int i = 0; i < 3; ++i) note(event(LEFT));
    note(event(BACK));
    for (const std::uint8_t byte : all_tickets()) out += std::to_string(byte) + ",";
    for (const std::uint8_t byte : file) out += std::to_string(byte) + ",";
    return out + std::to_string(writes) + "\n";
}
bool alike(Mode mode, void (*prepare)() = nullptr) { return session(true, mode, prepare) == session(false, mode, prepare); }

// The chosen ticket n of a save, from PLAY to a finished race and on through the other tickets.
void from_start_to_end(u32 n, bool progress) {
    hooked = true;
    new_game();
    if (progress) some_progress();
    put(ORGANISER + MODE, 0);
    ++statistics;
    save();
    CHECK(writes == 1);                                                             // the save of the start, before PLAY
    const std::vector<std::uint8_t> loaded = all_tickets(), on_disk = file;
    const u32 ticket = ticket_at(n), count = get(ticket + COUNT);
    play();
    if (!progress) {
        CHECK(shown() == NONE && text(PAGE + NAME) == "Card" && get(PAGE + STATE) == 9);   // the help comes first, as always
        CHECK(event(ACCEPT) == NOTHING);
    }
    CHECK(shown() == n && current() == ticket && text(PAGE + NAME) == ticket_name(n) && !race_chosen());
    CHECK(!screen.sign);
    CHECK(!screen.dark && screen.price.empty());
    CHECK(event(ACCEPT) == NOTHING && get(PAGE + STATE) == 9);
    for (u32 i = 0; i < 4; ++i) CHECK(screen.events[i] == (i < count ? race_name(n, i) : ""));
    // Each race of the ticket can be chosen: 0 and 1 above, 2 and 3 below.
    for (u32 i = 0; i < count; ++i) {
        put(ORGANISER + RACE, i & 1 ? i ^ 1 : i & 2 ? i ^ 2 : 0);
        if (i) event(i & 1 ? RIGHT : DOWN);
        CHECK(get(ORGANISER + RACE) == i);
    }
    CHECK(all_tickets() == loaded);
    // The race is won. The save does not know it, neither in the memory nor on the disk.
    race(1);
    CHECK(all_tickets() == loaded && get(ORGANISER + POINTS) == (progress ? 90u : 0u));
    CHECK(writes == 1 && file == on_disk);
    // Back on the page: without a result in the save the card is there again, and the game goes its own way from it.
    enter();
    settle();
    if (progress) {
        CHECK(shown() == n && !race_chosen());
        put(ORGANISER + RACE, 0);                                                   // as after a race that was not the last
        enter();
        settle();
        for (u32 i = 0; i < count; ++i) CHECK(screen.events[i] == race_name(n, i));
        event(BACK);
    } else {
        CHECK(shown() == NONE);
        event(ACCEPT);
        CHECK(shown() == 0 && current() == ticket_at(0));                           // only the first visit starts elsewhere
    }
    // Through the whole ring. Each other ticket is as the save has it.
    for (int i = 0; i < 22; ++i) {
        const u32 from = shown();
        event(RIGHT);
        const u32 now = shown();
        CHECK(now == (from == 20 ? NONE : from == NONE ? 0 : from + 1));
        if (now == NONE) continue;
        const bool locked = now != n && saved_part(now)[0];
        CHECK(screen.sign == locked && screen.dark == locked && screen.price.empty() == !locked);
        event(ACCEPT);
        CHECK(race_chosen() == !locked);
        if (locked) continue;
        for (u32 k = 0; k < races_of(now); ++k) {
            const bool open = now == n || k == 0 || cell(record(ticket_at(now), k) + OPEN);
            CHECK(screen.events[k] == (open ? race_name(now, k) : "?"));
        }
        event(BACK);
    }
    CHECK(all_tickets() == loaded);
    // Another ticket is raced, and its result is not kept either.
    put(ORGANISER + CURRENT, ticket_at(2)); put(PAGE + SHOWN, 2); put(ORGANISER + RACE, 0); put(PAGE + STATE, 9);
    race(2);
    CHECK(all_tickets() == loaded && writes == 1 && file == on_disk);
    // In the other modes the save works.
    put(ORGANISER + MODE, ONLINE);
    save();
    CHECK(writes == 2 && file != on_disk);
    file.resize(loaded.size());
    CHECK(file == loaded);
}

// The chosen race m of the chosen ticket n. It is selected when this ticket opens for the first time, on no other ticket
// and not again. With the unlock code there is no card, and each ticket can be opened.
void one_race(u32 n, u32 m, bool code) {
    hooked = true;
    new_game();
    if (code) cell(SETTINGS + UNLOCKED) = 1;
    const std::vector<std::uint8_t> loaded = all_tickets();
    play();
    if (code) {
        CHECK(shown() == n && !race_chosen());
        event(RIGHT);
        if (shown() != NONE) {
            event(ACCEPT);
            CHECK(get(ORGANISER + RACE) == 0);                                      // another ticket opens as always
            event(BACK);
        }
        event(LEFT);
    } else {
        event(ACCEPT);                                                              // from the card to the ticket
    }
    CHECK(shown() == n && !race_chosen());
    CHECK(event(ACCEPT) == NOTHING && get(PAGE + STATE) == 9 && get(ORGANISER + RACE) == m);
    CHECK(screen.frame == m);                                                       // the frame around it is there too
    for (u32 i = 0; i < 4; ++i) CHECK(screen.events[i] == (i < races_of(n) ? race_name(n, i) : ""));
    CHECK(all_tickets() == loaded);
    // The accept button starts it, and the game asks again while the page leaves.
    CHECK(call(motorstorm_ticket_event, game_original_ticket_event, PAGE, ACCEPT) == NOTHING && get(PAGE + STATE) == 8);
    CHECK(call(motorstorm_ticket_event, game_original_ticket_event, PAGE, ACCEPT) == NOTHING && get(PAGE + STATE) == 8);
    settle();
    finish(4);
    put(ORGANISER + RACE, NONE);
    put(ORGANISER + CURRENT, ticket_at(n)); put(PAGE + SHOWN, n); put(PAGE + STATE, 0);
    event(ACCEPT);
    CHECK(get(ORGANISER + RACE) == 0);                                              // from here on the game selects
}

void demo_build() { put(SETTINGS + PUBLIC_DEMO, 1); }
void unlock_code() { cell(SETTINGS + UNLOCKED) = 1; }
void short_list() { put(ORGANISER + END, LIST + 4 * 21); }
void no_organiser() {
    hooked = true;
    new_game();
    for (const u32 pointer : {0x10138D18u, 0x10138E48u}) {
        const u32 before = get(pointer);
        put(pointer, 0);
        save();
        put(pointer, before);
    }
    CHECK(writes == 2);
}

// The game jumps out of each function while the ticket is open. The last one is three functions deep.
void jumps() {
    hooked = true;
    for (const char* const function : {"choice", "event", "races", "points"}) {
        new_game();
        play();
        event(ACCEPT);
        const std::vector<std::uint8_t> loaded = all_tickets();
        bool jumped = false;
        thrown = function;
        try {
            if (thrown == "choice") choice(1);
            else if (thrown == "event") event(ACCEPT);
            else if (thrown == "races") races();
            else event(RIGHT);
        } catch (const Jump&) {
            jumped = true;
        }
        thrown.clear();
        CHECK(jumped);
        CHECK(all_tickets() == loaded);
    }
}
}  // namespace

static int run(const std::string& mode) {
    const char* const chosen = std::getenv("MS_REPLAY_TICKET");
    const char* const race = std::getenv("MS_REPLAY_RACE");
    const u32 n = chosen ? static_cast<u32>(std::atoi(chosen)) - 1 : 0, m = race ? static_cast<u32>(std::atoi(race)) - 1 : 0;
    if (mode == "off") {
        for (const Mode m : {FESTIVAL, WRECKREATION, ONLINE}) CHECK(alike(m));
        CHECK(alike(FESTIVAL, some_progress) && alike(FESTIVAL, unlock_code) && alike(FESTIVAL, demo_build));
    } else if (mode == "new") {
        from_start_to_end(n, false);
    } else if (mode == "progress") {
        from_start_to_end(n, true);
    } else if (mode == "race" || mode == "race-code") {
        one_race(n, m, mode == "race-code");
    } else if (mode == "modes") {
        // Nothing starts elsewhere, nothing opens and everything is saved where the festival does not run.
        hooked = true;
        for (const Mode m : {WRECKREATION, ONLINE, Mode(0)}) {
            new_game(m);
            const std::vector<std::uint8_t> before = all_tickets();
            CHECK(call(motorstorm_first_ticket, game_original_first_ticket, ORGANISER) == 0);
            put(PAGE + SHOWN, 3); put(ORGANISER + CURRENT, ticket_at(3));
            event(RIGHT);
            CHECK(shown() == 4 && screen.sign && screen.dark);
            event(ACCEPT);
            CHECK(!race_chosen() && all_tickets() == before);
            save();
            CHECK(writes == 1);
        }
        CHECK(alike(FESTIVAL, demo_build));
        no_organiser();
    } else if (mode == "short") {
        // A list that ends before the chosen ticket: its last one is that of the demo.
        CHECK(alike(FESTIVAL, short_list));
    } else if (mode == "jumps") {
        jumps();
    } else if (mode == "code") {
        // With the unlock code of the game there is no card. The page starts on the ticket at once.
        hooked = true;
        new_game();
        unlock_code();
        play();
        CHECK(shown() == n && current() == ticket_at(n) && !screen.dark && !screen.sign);
        event(RIGHT);
        CHECK(shown() == (n == 20 ? NONE : n + 1));
    } else {
        return 2;
    }
    if (bad) return 1;
    std::puts("replay ticket: passed");
    return 0;
}

int main(int argc, char** argv) {
    try {
        return argc == 2 ? run(argv[1]) : 2;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 3;
    }
}
