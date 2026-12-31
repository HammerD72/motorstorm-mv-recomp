// MS_REPLAY_TICKET=7: the ticket page of the festival starts on ticket 7, and this ticket can be played
// although the save has not reached it. 1 to 21, the number that is printed on the ticket. Off by
// default. For test rides on tracks that a new save does not offer yet.
//
// The start. When the page opens for the first time in a process, it asks the Organiser for the first
// ticket that is not complete (0x357DEC, no other caller). The hook answers with the chosen one. With a
// save that has no finished race, the page shows a card with help first and then goes from the card to
// ticket 1, one step to the right. TicketChoice (0x523AD0) adds a step of any length, so the hook gives it
// the longer one. After that the page moves as always.
//
// The race. MS_REPLAY_RACE=3 with it: when the player opens this ticket for the first time, its third race is
// selected in place of the first. The game selects race 0 and then builds the races of the ticket
// (UpdateTicketInfo, 0x51FB7C), which also moves the frame to the selected one. The hook of that function selects
// the other race before. After that the page moves as always. Each start of a race writes its name.
//
// What is open. A ticket has a byte that locks it, and each of its races has a byte that opens it. Outside
// of the Organiser only the ticket page reads them, in the four functions below that hold an Open. While one
// of them runs, the chosen ticket has the bytes of an open ticket. No other ticket and no vehicle opens with
// it. The bytes are part of the save, so each function puts them back, also when the game jumps out of it.
//
// What is not saved. A race on a ticket that the save has not reached must not count. While the festival
// runs with this option, the game does not note a result (ApplyRaceResult, 0x35E1B4) and does not write
// its save (PlayerProfile::Save, 0x379450, the only way to the file). Both functions return without work in
// a case of their own too: with the unlock code of the game, and when saving is switched off.
//
// All of this runs on the main thread. Guest addresses are those of the debug ELF.
#include "ppu_recomp.h"
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

void game_original_first_ticket(ppu_context*);    // Organiser::GetFirstUncompleteTicketIndex()
void game_original_ticket_choice(ppu_context*);   // FestivalMenuState::TicketChoice(int)
void game_original_ticket_event(ppu_context*);    // FestivalMenuState::HandleEvent(Event)
void game_original_ticket_races(ppu_context*);    // FestivalMenuState::UpdateTicketInfo()
void game_original_ticket_points(ppu_context*);   // FestivalMenuState::UpdatePointsStatus()
void game_original_race_result(ppu_context*);     // Organiser::ApplyRaceResult(int, int)
void game_original_profile_save(ppu_context*);    // PlayerProfile::Save()

namespace {
constexpr unsigned kLast = 21;
constexpr std::uint32_t kOrganiser = 0x10138D18, kSettings = 0x10138E48;   // g_pOrganiser, g_pGlobalSettings
constexpr std::uint32_t kMode = 0x4, kFestival = 1;                        // Organiser: the mode of the game
constexpr std::uint32_t kCurrent = 0x8, kTickets = 0x20C;                  // its current ticket; its list, begin and end
constexpr std::uint32_t kRace = 0xC;                                       // its selected race, from 0
constexpr std::uint32_t kPublicDemo = 0xDC;                                // settings: 1 in the public demo
constexpr std::uint32_t kName = 0x4;                                       // description of a ticket, its first word
constexpr std::uint32_t kLocked = 0x20, kCount = 0x14, kRows = 0x4;        // a ticket: its lock, the number of its races, their rows
constexpr std::uint32_t kOpen = 0x4B, kRaceBytes = 0x40, kRaces = 4;       // the byte that opens its first race; room for four
constexpr std::uint32_t kTrack = 0x0, kRaceName = 0x4;                     // the row of a race: the number of its track, its name
constexpr std::uint32_t kShown = 0xA0, kCard = 0xFFFFFFFF;                 // the page: the ticket on it, from 0
constexpr std::uint32_t kState = 0xB0, kLeaves = 8, kTrackNames = 0x18;    // its state, 8: a race starts; the names of the tracks

bool starting;     // the first visit of the page, until a ticket is on it
bool race_taken;   // the chosen race was selected

// A switch that has a number from 1, or 0 when it is not there.
unsigned from_one(const char* name, unsigned last) {
    const char* const text = std::getenv(name);
    if (!text) return 0;
    // Digits only, up to the end. A number that is too large leaves the 0. strtoul takes a sign, and with the 32 bits
    // of a long on Windows it reads -4294967295 as 1.
    unsigned value = 0;
    const char* const end = text + std::strlen(text);
    if (std::from_chars(text, end, value).ptr != end || value < 1 || value > last)
        throw std::runtime_error(std::string(name) + " must be 1 to " + std::to_string(last));
    return value;
}
// The number of the chosen ticket, or 0.
unsigned number() {
    static const unsigned value = from_one("MS_REPLAY_TICKET", kLast);
    return value;
}
// The number of the chosen race on it, or 0.
unsigned race_number() {
    static const unsigned value = from_one("MS_REPLAY_RACE", kRaces);
    return value;
}

// The chosen ticket in the memory of the game, or 0 where the option does nothing: it is off, the game
// is in another mode, or it is the public demo, which has a ticket of its own behind the 21.
std::uint32_t chosen() {
    if (!number()) return 0;
    const std::uint32_t organiser = vm_read32(kOrganiser), settings = vm_read32(kSettings);
    if (!organiser || !settings || vm_read32(organiser + kMode) != kFestival || vm_read32(settings + kPublicDemo) == 1) return 0;
    const std::uint32_t first = vm_read32(organiser + kTickets), count = (vm_read32(organiser + kTickets + 4) - first) / 4;
    return number() < count ? vm_read32(first + 4 * (number() - 1)) : 0;
}

// While it lives, the chosen ticket and all its races are open.
class Open {
public:
    Open() {
        const std::uint32_t ticket = chosen();
        if (!ticket) return;
        lend(ticket + kLocked, 0);
        for (std::uint32_t race = 0; race < kRaces; ++race) lend(ticket + kOpen + race * kRaceBytes, 1);
    }
    ~Open() {
        for (unsigned i = 0; i < count_; ++i) vm_write8(place_[i], before_[i]);
    }
    Open(const Open&) = delete;
    Open& operator=(const Open&) = delete;

private:
    void lend(std::uint32_t place, std::uint8_t value) {
        place_[count_] = place;
        before_[count_] = vm_read8(place);
        ++count_;
        vm_write8(place, value);
    }
    unsigned count_ = 0;
    std::uint32_t place_[1 + kRaces] = {};
    std::uint8_t before_[1 + kRaces] = {};
};

std::string text(std::uint32_t address) {
    std::string out;
    while (const char letter = static_cast<char>(vm_read8(address++))) out += letter;
    return out;
}

// The selected race of the current ticket: its number, its name and its track.
std::string selected(std::uint32_t page) {
    const std::uint32_t organiser = vm_read32(kOrganiser), race = vm_read32(organiser + kRace);
    const std::uint32_t row = vm_read32(vm_read32(organiser + kCurrent) + kRows + 4 * race);
    return "race " + std::to_string(race + 1) + " \"" + text(vm_read32(row + kRaceName)) + "\" on \"" +
           text(vm_read32(vm_read32(page + kTrackNames) + 4 * vm_read32(row + kTrack))) + "\"";
}
}  // namespace

void motorstorm_first_ticket(ppu_context* context) {
    const std::uint32_t ticket = chosen();
    starting = ticket != 0;
    if (starting && race_number() > vm_read32(ticket + kCount)) throw std::runtime_error("MS_REPLAY_RACE: the ticket has fewer races");
    if (starting) context->gpr[3] = number() - 1;
    else game_original_first_ticket(context);
}

// The sign over a locked ticket, and the step from the card.
void motorstorm_ticket_choice(ppu_context* context) {
    const Open open;
    if (starting) context->gpr[4] = number();
    game_original_ticket_choice(context);
}

// The accept button on a ticket, and the choice of a race on it.
void motorstorm_ticket_event(ppu_context* context) {
    const Open open;
    const std::uint32_t page = static_cast<std::uint32_t>(context->gpr[3]);
    const bool stays = chosen() && vm_read32(page + kState) != kLeaves;
    game_original_ticket_event(context);
    if (stays && vm_read32(page + kState) == kLeaves)
        std::fprintf(stderr, "[replay-ticket] ticket %u, %s starts\n", static_cast<unsigned>(vm_read32(page + kShown) + 1), selected(page).c_str());
}

// The races on the ticket: their names, or question marks. The game calls this when a ticket opens, with its first race selected.
void motorstorm_ticket_races(ppu_context* context) {
    const Open open;
    const std::uint32_t page = static_cast<std::uint32_t>(context->gpr[3]);
    if (race_number() && !race_taken && chosen() && vm_read32(page + kShown) == number() - 1 && vm_read32(vm_read32(kOrganiser) + kRace) == 0) {
        vm_write32(vm_read32(kOrganiser) + kRace, race_number() - 1);
        race_taken = true;
        std::fprintf(stderr, "[replay-ticket] %s selected\n", selected(page).c_str());
    }
    game_original_ticket_races(context);
}

// The points of the ticket on the page. A locked ticket is dark and shows its price. The page calls this
// last when it opens and after each step, so here the first ticket of the process is on it.
void motorstorm_ticket_points(ppu_context* context) {
    const Open open;
    const std::uint32_t page = static_cast<std::uint32_t>(context->gpr[3]);
    game_original_ticket_points(context);
    const std::uint32_t shown = vm_read32(page + kShown);
    if (!starting || shown == kCard) return;
    starting = false;
    const std::uint32_t ticket = vm_read32(vm_read32(kOrganiser) + kCurrent);
    std::fprintf(stderr, "[replay-ticket] ticket %u \"%s\" chosen, open for this run only\n", static_cast<unsigned>(shown + 1),
                 text(vm_read32(vm_read32(ticket) + kName)).c_str());
}

void motorstorm_race_result(ppu_context* context) {
    if (chosen()) std::fprintf(stderr, "[replay-ticket] the result of this race is not kept\n");
    else game_original_race_result(context);
}

void motorstorm_profile_save(ppu_context* context) {
    if (!chosen()) game_original_profile_save(context);
}
