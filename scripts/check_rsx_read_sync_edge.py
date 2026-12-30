"""Check the edge refresh of the read sync memo against the mark it skips, and the end of the marks. No GPU.

The CPU surface bind marks each surface for the read sync at every draw
(rsx_read_sync_memo_mark). The marks, the flag and the page bytes of a marked
range stay set until vm_read_sync_unmark_range ends the marks of whole pages.
A second mark of a range changes one thing only: the page byte
of the page before the range, which the alias table can clear
(ppu_fm_window_end). vm_read_sync_mark_edge runs the edge hook of the PPU for
that page, and the memo skips a range it holds when that page is inside a
marked range or when the edge hook ran.

Compiles the production runtime/memory/guest_read_sync.c, the production
rsx_read_sync_memo.h and the production text of ppu_fm_page_or,
ppu_fm_mark_sync, ppu_fm_mark_sync_edge and ppu_fm_window_end over authored
page tables. A reference runs the memo rule of before the change (skip only
when the page before the range is inside a marked range). Directed steps and a
random schedule of binds (repeated, adjacent, isolated, at address 0, empty,
replaced slots) and alias window ends compare, after each bind, the result,
the marks, the flag, every page byte of the window and both memos. Four hook
modes: both hooks (ppu_fm_arm installs both), the mark hook only, the edge
hook only, none. With the edge hook, a repeated bind must not mark the range
again and must call the page-or function once, for the page before the range.
Without it, the calls must be those of the reference. A window end keeps the
route bits of ppu_fm_arm. A static audit checks the installer, the edge
function and the runtime rule. Mutants must fail.

Ended marks (the memory of the surfaces got a new owner): with the hook of
ppu_fm_arm each page byte gets the value that it has without the marks. The
route bits go. They stay on a marked page and on the page before a marked one.
The bits of the flag word, of a coherent line and of the arm rule stay, and the
alias table keeps the bytes of its window. A bit that another thread sets while
the hook works stays too. Directed steps, and a random
schedule of marks and ends against a model of the page byte.
No game input; no performance claim.
Run: python scripts/check_rsx_read_sync_edge.py
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
VENDOR = ROOT / 'vendor/ps3recomp'
HEADER = VENDOR / 'include/ps3emu/ppu_fastmem.h'
SYNC_H = VENDOR / 'include/ps3emu/guest_read_sync.h'
LOADER = VENDOR / 'runtime/ppu/ppu_loader.cpp'
SYNC_C = VENDOR / 'runtime/memory/guest_read_sync.c'
MEMO = VENDOR / 'libs/video/rsx_read_sync_memo.h'
WINDOWS = os.name == 'nt'
MODES = ('edge', 'mark-only', 'edge-only', 'none')


def read(path):
    return path.read_text(encoding='utf-8').replace('\r\n', '\n')


def function(text, signature):
    start = text.index(signature)
    opening = text.index('{', start)
    clean = re.sub(r"/\*[\s\S]*?\*/|//[^\n]*|\"(?:\\.|[^\"\\])*\"|'(?:\\.|[^'\\])*'",
                   lambda m: ' ' * len(m[0]), text)
    depth, i = 1, opening + 1
    while depth:
        depth += (clean[i] == '{') - (clean[i] == '}')
        i += 1
    return text[start:i]


def compact(text):
    return ' '.join(re.sub(r"/\*[\s\S]*?\*/|//[^\n]*", '', text).split())


def mutate(name, text, old, new):
    assert text.count(old) == 1, (name, text.count(old), old)
    return text.replace(old, new)


def compiler():
    if WINDOWS:
        if (ROOT / 'scripts/project.py').exists():
            sys.path.insert(0, str(ROOT / 'scripts'))
            from project import build_environment
            os.environ.update(build_environment())
        cc = os.environ.get('MV_CLANG') or shutil.which('clang-cl')
    else:
        cc = os.environ.get('CC') or shutil.which('cc') or shutil.which('clang')
    if not cc:
        raise SystemExit('C compiler required')
    return cc


# ------------------------------------------------------------------- the C fixture
FIXTURE = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#define vm_read_sync_mark_range production_mark_range
#include "ps3emu/guest_read_sync.h"
#undef vm_read_sync_mark_range

/* Every call of the production mark, from the memo and from the reference,
 * is counted. The mark hook is not installed in every mode, so its calls
 * cannot be the counter. */
static unsigned mark_calls;
static int vm_read_sync_mark_range(uint32_t address, uint64_t bytes);
static int vm_read_sync_mark_range(uint32_t address, uint64_t bytes)
{
    mark_calls++;
    return production_mark_range(address, bytes);
}

#define PPU_FM_PAGE_SHIFT 12
#define PPU_FM_PAGES      (1u << (32 - PPU_FM_PAGE_SHIFT))
#define PPU_FM_K_READ     @K_READ@
#define PPU_FM_K_WRITE    @K_WRITE@
#define PPU_FM_K_SYNC     @K_SYNC@
#define PPU_FM_K_ALIAS    @K_ALIAS@
#define PPU_FM_K_COH      @K_COH@
#define PPU_FM_K_SLOW_R   @K_SLOW_R@
#define PPU_FM_K_SLOW_W   @K_SLOW_W@
#define PPU_FM_ALIAS_IDENTITY 0u
#define PPU_FM_ALIAS_ALIAS    1u
#define PPU_FM_ALIAS_MIXED    2u
#define PPU_FM_ALIAS_LO       @ALIAS_LO@
#define PPU_FM_ALIAS_HI       @ALIAS_HI@

/* The page table of the fast memory path, authored: every page is plain,
 * and the arm rule reads one page out of line. */
unsigned char ppu_fm_kind[PPU_FM_PAGES];
enum { ARM_PAGE = 0xA16u };
static unsigned char ppu_fm_page_kind(uint32_t e) { return (e >> PPU_FM_PAGE_SHIFT) == ARM_PAGE ? PPU_FM_K_READ : 0u; }

/* Every call of the production page-or function, in order. */
static struct { uint32_t page; unsigned char bits; } calls[1u << 15];
static unsigned calls_n, edge_calls;
static void ppu_fm_page_or(uint32_t page, unsigned char bits);
static void log_call(uint32_t page, unsigned char bits)
{
    if (calls_n < sizeof calls / sizeof calls[0]) { calls[calls_n].page = page; calls[calls_n].bits = bits; }
    calls_n++;
}

#define ppu_fm_page_or production_page_or
@PAGE_OR@
#undef ppu_fm_page_or

/* The production hooks. Their page-or calls go through the counter above. */
#define ppu_fm_mark_sync production_mark_sync
#define ppu_fm_mark_sync_edge production_mark_sync_edge
@MARK@
@EDGE@
#undef ppu_fm_mark_sync
#undef ppu_fm_mark_sync_edge
/* The unmark hook reads the marks between its read of a page byte and the
 * exchange. An SPU thread that marks a coherent line can come just then. */
static uint32_t coherent_soon;            /* the page of that line; 0: none */
static unsigned char page_mark(uint32_t p)
{
    if (p && p == coherent_soon) {
        coherent_soon = 0;
        ppu_fm_kind[p] |= PPU_FM_K_WRITE | PPU_FM_K_COH;
    }
    return vm_read_sync_page(p);
}
#define vm_read_sync_page page_mark
@UNMARK@
#undef vm_read_sync_page
@WINDOW_END@

static void ppu_fm_page_or(uint32_t page, unsigned char bits)
{
    log_call(page, bits);
    production_page_or(page, bits);
}
static void counting_mark_sync(unsigned first, unsigned last)
{
    production_mark_sync(first, last);
}
static void counting_edge(unsigned first)
{
    edge_calls++;
    production_mark_sync_edge(first);
}

#define RSX_READ_SYNC_MEMO_ENTRIES 16u   /* the fixture: slot replacements are frequent */
#include "rsx_read_sync_memo.h"

/* The memo rule of before the change: a range is skipped only when the page
 * before it is inside a marked range. */
static int reference_mark(rsx_read_sync_memo *memo, uint32_t address, uint64_t bytes)
{
    const uint32_t first = address >> 12;
    rsx_read_sync_memo_entry *slot = &memo->entry[rsx_read_sync_memo_slot(first)];
    if (slot->address == address && slot->bytes == bytes && slot->bytes
        && (!first || rsx_read_sync_memo_inside(memo, first - 1u)))
        return 0;
    const int result = vm_read_sync_mark_range(address, bytes);
    if (!result) rsx_read_sync_memo_record(memo, address, bytes);
    return result;
}

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s (line %d)\n", #c, __LINE__); if (++fails > 20) exit(1); } } while (0)

enum { W0 = 0x300u, WN = 1024u };        /* the window of the schedule: pages W0 .. W0 + WN - 1 */
enum { KP = 8u + WN + 2u };
static rsx_read_sync_memo prod_memo, ref_memo;
static unsigned total, edge_skips, old_skips, full_marks, ends;
static int edge_mode, mark_mode;

/* The marks and the page bytes of the pages of the schedule: 0 .. 7 and the
 * page before the window .. the page after it. */
static void snap(unsigned char *kinds, unsigned char *marks)
{
    unsigned n = 0;
    for (uint32_t p = 0; p < 8; p++) { kinds[n] = ppu_fm_kind[p]; marks[n] = (unsigned char)vm_read_sync_pages[p]; n++; }
    for (uint32_t p = W0 - 1; p < W0 + WN + 1; p++) {
        kinds[n] = ppu_fm_kind[p]; marks[n] = (unsigned char)vm_read_sync_pages[p]; n++;
    }
}

/* One bind of a range: the production memo, then the reference. */
static void step(uint32_t address, uint64_t bytes)
{
    unsigned char kp[KP], mp[KP], kr[KP], mr[KP];
    const uint32_t first = address >> 12;
    const int inside = first && rsx_read_sync_memo_inside(&prod_memo, first - 1u);
    calls_n = mark_calls = edge_calls = 0;
    const int rp = rsx_read_sync_memo_mark(&prod_memo, address, bytes);
    const unsigned mark_p = mark_calls, edge_p = edge_calls, calls_p = calls_n;
    const uint32_t page_p = calls_n ? calls[0].page : 0;
    const unsigned char bits_p = calls_n ? calls[0].bits : 0;
    const unsigned flag_p = vm_read_sync_any;
    snap(kp, mp);
    calls_n = mark_calls = edge_calls = 0;
    const int rr = reference_mark(&ref_memo, address, bytes);
    const unsigned mark_r = mark_calls, calls_r = calls_n;
    const unsigned flag_r = vm_read_sync_any;
    snap(kr, mr);
    total++;
    CHECK(rp == rr);
    if (rp) return;                        /* the range is not markable: nothing changed */
    /* The same state after the bind: flag, marks, page bytes, memo. */
    CHECK(flag_p == flag_r && flag_p != 0);
    CHECK(!memcmp(kp, kr, sizeof kp) && !memcmp(mp, mr, sizeof mp));
    CHECK(!memcmp(&prod_memo, &ref_memo, sizeof prod_memo));
    if (!mark_p) { if (mark_r) edge_skips++; else old_skips++; }
    else full_marks++;
    if (!edge_mode) {
        /* The behavior of before the change: the same calls as the reference. */
        CHECK(mark_p == mark_r && edge_p == 0 && calls_p == calls_r);
    } else if (!mark_p) {
        /* Skipped. The reference skips too, or this is the new case. A skipped
         * bind touches the page before the range only, once. */
        CHECK(calls_p == (inside ? 0u : (first ? 1u : 0u)));
        if (calls_p) CHECK(page_p == first - 1u && bits_p == (PPU_FM_K_READ | PPU_FM_K_WRITE));
    } else {
        /* Marked again: the reference marks again too, with the same calls. */
        CHECK(mark_r == 1 && calls_p == calls_r);
    }
}

static void window_end(uint32_t page, int state)
{
    ppu_fm_window_end(page, state);
    ends++;
}

static unsigned seed = 20261129u;
static unsigned rnd(void) { seed = seed * 1103515245u + 12345u; return seed >> 8; }

#define ROUTE  (PPU_FM_K_READ | PPU_FM_K_WRITE)
#define MARKED (ROUTE | PPU_FM_K_SYNC)
#define SLOW   (PPU_FM_K_SLOW_R | PPU_FM_K_SLOW_W)
enum { E0 = 0xA00u, EN = 96u };          /* the pages of the ended marks: the schedule of main uses others */
static unsigned ended;
static void mark_pages(uint32_t first, uint32_t last)
{
    CHECK(!production_mark_range(first << 12, (uint64_t)(last - first + 1u) << 12));
}
static void end_pages(uint32_t first, uint32_t last)
{
    vm_read_sync_unmark_range(first, last);
    ended++;
}

/* The marks of whole pages end. hook: the hook of the page bytes is installed. */
static void ended_marks(int hook)
{
    const uint32_t p = E0;
    /* 8. A range of its own. Without the hook only the marks go. */
    mark_pages(p, p + 3u);
    end_pages(p, p + 3u);
    CHECK(!vm_read_sync_pages[p] && !vm_read_sync_pages[p + 3u]);
    if (!hook) { CHECK(ppu_fm_kind[p] == (mark_mode ? MARKED : 0)); return; }
    CHECK(!ppu_fm_kind[p] && !ppu_fm_kind[p + 1u] && !ppu_fm_kind[p + 3u]);
    CHECK(!ppu_fm_kind[p - 1u]);         /* the page before the range */
    /* 9. A range between two others that stay. */
    mark_pages(p + 8u, p + 9u); mark_pages(p + 10u, p + 13u); mark_pages(p + 14u, p + 15u);
    end_pages(p + 10u, p + 13u);
    CHECK(ppu_fm_kind[p + 9u] == MARKED && ppu_fm_kind[p + 14u] == MARKED);
    CHECK(ppu_fm_kind[p + 13u] == ROUTE);   /* it lies before a marked page */
    CHECK(vm_read_sync_any);             /* the accesses still look at the marks */
    CHECK(!ppu_fm_kind[p + 10u] && !ppu_fm_kind[p + 12u]);
    /* 10. The bits of the other writers: the flag word, a coherent line, the arm rule. */
    ppu_fm_kind[p + 20u] |= SLOW;
    ppu_fm_kind[p + 21u] |= PPU_FM_K_WRITE | PPU_FM_K_COH;
    ppu_fm_kind[ARM_PAGE] |= ppu_fm_page_kind(ARM_PAGE << 12);
    mark_pages(p + 19u, p + 23u);
    end_pages(p + 19u, p + 23u);
    CHECK(ppu_fm_kind[p + 20u] == SLOW);
    CHECK(ppu_fm_kind[p + 21u] == (PPU_FM_K_WRITE | PPU_FM_K_COH));
    CHECK(ppu_fm_kind[ARM_PAGE] == PPU_FM_K_READ);
    mark_pages(p + 24u, p + 26u);        /* page 24 keeps its mark, so the hook reads the mark of page 25 only for page 25 */
    coherent_soon = p + 25u;
    end_pages(p + 25u, p + 26u);
    CHECK(!coherent_soon && ppu_fm_kind[p + 25u] == (PPU_FM_K_WRITE | PPU_FM_K_COH) && !ppu_fm_kind[p + 26u]);
    end_pages(p + 24u, p + 24u);
    /* 11. The alias table owns the page bytes of its window: they stay out of line. */
    const uint32_t a = PPU_FM_ALIAS_LO >> PPU_FM_PAGE_SHIFT, b = PPU_FM_ALIAS_HI >> PPU_FM_PAGE_SHIFT;
    mark_pages(a - 2u, a + 1u); mark_pages(b - 2u, b + 1u);
    end_pages(a - 2u, a + 1u); end_pages(b - 2u, b + 1u);
    CHECK(ppu_fm_kind[a] == MARKED && ppu_fm_kind[a + 1u] == MARKED && ppu_fm_kind[b - 1u] == MARKED);
    CHECK(!vm_read_sync_pages[a] && !vm_read_sync_pages[b - 1u]);
    CHECK(!ppu_fm_kind[a - 2u] && !ppu_fm_kind[a - 1u] && !ppu_fm_kind[b] && !ppu_fm_kind[b + 1u]);
    /* 12. The two ends of the guest space, and ranges that are none. */
    mark_pages(0, 1u); mark_pages(PPU_FM_PAGES - 2u, PPU_FM_PAGES - 1u);
    end_pages(0, 1u); end_pages(PPU_FM_PAGES - 2u, PPU_FM_PAGES - 1u);
    CHECK(!ppu_fm_kind[0] && !ppu_fm_kind[1] && !ppu_fm_kind[PPU_FM_PAGES - 2u] && !ppu_fm_kind[PPU_FM_PAGES - 1u]);
    mark_pages(p + 30u, p + 30u);
    end_pages(p + 30u, PPU_FM_PAGES); end_pages(p + 31u, p + 30u);
    CHECK(vm_read_sync_pages[p + 30u] && ppu_fm_kind[p + 30u] == MARKED);
    end_pages(p + 30u, p + 30u);
    /* 13. The memo skips a second mark. After the end of the marks it has to forget the range. */
    static rsx_read_sync_memo memo;
    CHECK(!rsx_read_sync_memo_mark(&memo, (p + 40u) << 12, 0x2000u));
    end_pages(p + 40u, p + 41u);
    rsx_read_sync_memo_clear(&memo);
    CHECK(!rsx_read_sync_memo_mark(&memo, (p + 40u) << 12, 0x2000u));
    CHECK(vm_read_sync_pages[p + 40u] && vm_read_sync_pages[p + 41u] && ppu_fm_kind[p + 41u] == MARKED);
    /* 14. A random schedule. The page byte is a function of the marks of the moment and of the other writers. */
    static unsigned char other[EN + 8u];
    for (uint32_t i = 0; i < EN + 8u; i++) other[i] = ppu_fm_kind[E0 + i] & (unsigned char)(SLOW | PPU_FM_K_COH);
    for (int s = 0; s < 4000; s++) {
        const uint32_t first = E0 + rnd() % EN, last = first + rnd() % 7u;
        const unsigned r = rnd() % 16u;
        unsigned wrong = 0;
        if (r < 7u) mark_pages(first, last);
        else if (r < 15u) end_pages(first, last);
        else {
            const unsigned char bits = rnd() % 2u ? SLOW : PPU_FM_K_COH;
            other[first - E0] |= bits;
            ppu_fm_kind[first] |= bits;
            if (bits & PPU_FM_K_COH) ppu_fm_kind[first] |= PPU_FM_K_WRITE;
        }
        for (uint32_t q = E0; q < E0 + EN + 7u; q++) {
            unsigned char want = (unsigned char)(ppu_fm_page_kind(q << 12) | other[q - E0]);
            if (want & PPU_FM_K_COH) want |= PPU_FM_K_WRITE;
            if (vm_read_sync_pages[q]) want |= MARKED;
            else if (vm_read_sync_pages[q + 1u]) want |= ROUTE;
            wrong += ppu_fm_kind[q] != want;
        }
        CHECK(!wrong);
    }
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "edge";
    if (!strcmp(mode, "edge")) {
        vm_read_sync_set_mark_hook(counting_mark_sync);
        vm_read_sync_set_edge_hook(counting_edge);
        vm_read_sync_set_unmark_hook(ppu_fm_unmark_sync);
        edge_mode = mark_mode = 1;
    } else if (!strcmp(mode, "mark-only")) {
        vm_read_sync_set_mark_hook(counting_mark_sync);
        mark_mode = 1;
    } else if (!strcmp(mode, "edge-only")) {
        vm_read_sync_set_edge_hook(counting_edge);   /* the runtime must answer 0: no mark hook */
    } else if (strcmp(mode, "none")) {
        printf("FAIL mode %s\n", mode);
        return 1;
    }
    CHECK(vm_read_sync_mark_edge(0) == 0);     /* no page before page 0 */
    CHECK(vm_read_sync_mark_edge(5) == edge_mode);

    /* 1. An isolated range of four pages: the page before it is in no marked range. */
    const uint32_t iso = (W0 + 16u) << 12;
    step(iso, 4u << 12);
    step(iso, 4u << 12);
    if (edge_mode) CHECK(edge_skips == 1 && old_skips == 0 && full_marks == 1);   /* the new case */
    else CHECK(edge_skips == 0 && old_skips == 0 && full_marks == 2);
    /* 2. The alias table clears the route bits of the page before the range.
     *    The next bind sets the route bits again: by the edge hook, or by the mark. */
    window_end(W0 + 15u, PPU_FM_ALIAS_IDENTITY);
    CHECK(!(ppu_fm_kind[W0 + 15u] & PPU_FM_K_READ));
    step(iso, 4u << 12);
    if (mark_mode) CHECK(ppu_fm_kind[W0 + 15u] & PPU_FM_K_READ);
    if (edge_mode) CHECK(edge_skips == 2 && full_marks == 1);
    else CHECK(edge_skips == 0 && full_marks == 3);
    /* The page bytes of the range stay: a page with PPU_FM_K_SYNC keeps them. */
    window_end(W0 + 17u, PPU_FM_ALIAS_ALIAS);
    if (mark_mode)
        CHECK((ppu_fm_kind[W0 + 17u] & (PPU_FM_K_READ | PPU_FM_K_SYNC)) == (PPU_FM_K_READ | PPU_FM_K_SYNC));
    /* 2b. The route bits of ppu_fm_arm stay through a window end too. */
    ppu_fm_kind[W0 + 17u] |= (unsigned char)(PPU_FM_K_SLOW_R | PPU_FM_K_SLOW_W);
    window_end(W0 + 17u, PPU_FM_ALIAS_MIXED);
    CHECK((ppu_fm_kind[W0 + 17u] & (PPU_FM_K_SLOW_R | PPU_FM_K_SLOW_W)) == (PPU_FM_K_SLOW_R | PPU_FM_K_SLOW_W));
    CHECK((ppu_fm_kind[W0 + 17u] & (PPU_FM_K_READ | PPU_FM_K_WRITE)) == (PPU_FM_K_READ | PPU_FM_K_WRITE));
    /* 3. A range at address 0 has no page before it: both rules skip it. */
    step(0, 2u << 12);
    step(0, 2u << 12);
    CHECK(old_skips == 1);
    if (edge_mode) CHECK(edge_skips == 2); else CHECK(edge_skips == 0);
    /* 4. Adjacent ranges: the page before the second is inside the first. Both skip. */
    step((W0 + 32u) << 12, 4u << 12);
    step((W0 + 36u) << 12, 4u << 12);
    step((W0 + 36u) << 12, 4u << 12);
    CHECK(old_skips == 2);
    /* 5. An empty range fails for both and marks nothing. */
    step(iso, 0);
    /* 6. A range past the end of the guest space fails for both. */
    step(0xFFFFF000u, 0x2000u);

    /* 7. Random schedule: surfaces, slot replacements, alias window ends. */
    enum { SURF = 20 };
    uint32_t page[SURF];
    uint64_t bytes[SURF];
    for (unsigned i = 0; i < 6; i++) { page[i] = W0 + 48u + 3u * i; bytes[i] = 3u << 12; }        /* a chain */
    for (unsigned i = 0; i < 6; i++) { page[6 + i] = W0 + 96u + 7u * i; bytes[6 + i] = (2u + i % 3u) << 12; }
    for (unsigned i = 0; i < 8; i++) { page[12 + i] = W0 + 160u + 17u * i; bytes[12 + i] = (1u + i % 2u) << 12; }
    for (int s = 0; s < 4000; ++s) {
        const unsigned r = rnd() % 10u;
        if (r < 7u) {
            if (rnd() % 5u) { const unsigned i = rnd() % SURF; step(page[i] << 12, bytes[i]); }
            else {   /* two zones: over the gaps of the surfaces, and far from them */
                const unsigned p = rnd() % 2u ? W0 + 200u + rnd() % 180u : W0 + 400u + rnd() % 600u;
                step(p << 12, (1u + rnd() % 6u) << 12);
            }
        } else {
            window_end(W0 - 1u + rnd() % (WN + 1u), (int)(rnd() % 3u));
        }
    }
    ended_marks(edge_mode);
    printf("%s: read sync edge, hooks %s: %u binds, %u skipped by the edge hook, %u skipped as before, "
           "%u marked again, %u window ends, %u ends of marks\n", fails ? "COUNTS" : "PASS", mode, total, edge_skips,
           old_skips, full_marks, ends, ended);
    if (edge_mode) CHECK(edge_skips > 300u && old_skips > 30u);
    if (mark_mode) CHECK(full_marks > 40u);
    CHECK(ends > 900u && total > 2500u);
    if (edge_mode) CHECK(ended > 1500u);
    if (fails) return 1;
    return 0;
}
'''

MARK_INSTALLER = '    vm_read_sync_set_mark_hook(ppu_fm_mark_sync);\n'
EDGE_INSTALLER = '    vm_read_sync_set_edge_hook(ppu_fm_mark_sync_edge);\n'
UNMARK_INSTALLER = '    vm_read_sync_set_unmark_hook(ppu_fm_unmark_sync);\n'
INSTALLER = MARK_INSTALLER + EDGE_INSTALLER + UNMARK_INSTALLER
RUNTIME = ('    if(!first_page||!s_mark_hook||!s_edge_hook) return 0;\n'
           '    s_edge_hook(first_page);\n'
           '    return 1;\n')
MEMO_EDGE = ('        && (!first || rsx_read_sync_memo_inside(memo, first - 1u)\n'
             '            || vm_read_sync_mark_edge(first)))\n')
EDGE_BODY = ('{\n'
             '    if (!first) return;   /* the runtime does not call the hook for page 0 */\n'
             '    ppu_fm_page_or(first - 1u, (unsigned char)(PPU_FM_K_READ | PPU_FM_K_WRITE));\n'
             '}\n')
MARK_BODY = ('{\n'
             '    if (first > 0) ppu_fm_page_or(first - 1u, (unsigned char)(PPU_FM_K_READ | PPU_FM_K_WRITE));\n'
             '    for (unsigned p = first; p <= last; p++)\n'
             '        ppu_fm_page_or(p, (unsigned char)(PPU_FM_K_READ | PPU_FM_K_WRITE | PPU_FM_K_SYNC));\n'
             '}\n')
EDGE_LINE = '    if (first > 0) ppu_fm_page_or(first - 1u, (unsigned char)(PPU_FM_K_READ | PPU_FM_K_WRITE));\n'
UNMARK_CALL = '    if(s_unmark_hook)s_unmark_hook(first_page,last_page);\n'
UNMARK_LOOP = '    for(unsigned page=first_page;page<=last_page;page++) {\n'
EXCHANGE = '__atomic_compare_exchange_n(&ppu_fm_kind[p], &old, next, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)'


def parts():
    """The production texts: the functions of the page bytes, the memo, the runtime."""
    header, loader, sync_c = read(HEADER), read(LOADER), read(SYNC_C)

    def constant(name):
        match = re.search(r'#define\s+%s\s+(0x[0-9A-Fa-f]+u|\d+u)\b' % name, header)
        assert match, name
        return match.group(1)

    names = ('PPU_FM_K_READ', 'PPU_FM_K_WRITE', 'PPU_FM_K_SYNC', 'PPU_FM_K_ALIAS', 'PPU_FM_K_COH',
             'PPU_FM_K_SLOW_R', 'PPU_FM_K_SLOW_W', 'PPU_FM_ALIAS_LO', 'PPU_FM_ALIAS_HI')
    return {'page_or': function(header, 'static __inline void ppu_fm_page_or('),
            'mark': function(loader, 'static void ppu_fm_mark_sync('),
            'edge': function(loader, 'static void ppu_fm_mark_sync_edge('),
            'unmark': function(loader, 'static void ppu_fm_unmark_sync('),
            'window_end': function(loader, 'extern "C" void ppu_fm_window_end(unsigned page, int state)'
                           ).replace('extern "C" ', ''),
            'memo': read(MEMO), 'sync_c': sync_c, 'sync_h': read(SYNC_H), 'loader': loader,
            'kinds': {name: constant(name) for name in names}}


def audit(texts):
    """The installer, the two PPU functions, the runtime rule and the memo text."""
    arm = function(texts['loader'], 'extern "C" void ppu_fm_arm(void)')
    assert arm.count('#if PPU_FM4\n' + INSTALLER + '#endif\n') == 1, \
        'ppu_fm_arm installs the edge hook and the unmark hook next to the mark hook, in the PPU_FM4 block'
    assert texts['loader'].count('vm_read_sync_set_edge_hook(') == 1, 'one installer of the edge hook'
    assert texts['loader'].count('vm_read_sync_set_unmark_hook(') == 1, 'one installer of the unmark hook'
    for name, body in (('mark', MARK_BODY), ('edge', EDGE_BODY)):
        text = texts[name]
        assert compact(text[text.index('{'):]) == compact(body), 'ppu_fm_%s changed' % name
    sync_c = texts['sync_c']
    assert sync_c.count(RUNTIME) == 1, 'vm_read_sync_mark_edge: both hooks, or answer 0'
    assert sync_c.count('void vm_read_sync_set_edge_hook(vm_read_sync_edge_hook hook) {\n'
                        '    s_edge_hook=hook;\n') == 1, 'the edge hook setter'
    mark = function(sync_c, 'int vm_read_sync_mark_range(uint32_t address, uint64_t bytes) ')
    assert mark.count('if(!bytes || bytes>UINT64_C(0x100000000)-(uint64_t)address) return -1;') == 1 \
        and mark.index('for(unsigned page=first;page<=last;page++)') < mark.index('vm_read_sync_any,1') \
        < mark.index('if(s_mark_hook)s_mark_hook(first,last);'), 'the mark range order: pages, flag, hook'
    unmark = function(sync_c, 'void vm_read_sync_unmark_range(unsigned first_page, unsigned last_page) ')
    assert unmark.index(UNMARK_LOOP) < unmark.index(UNMARK_CALL), 'the unmark order: pages, hook'
    assert texts['sync_h'].count('typedef void (*vm_read_sync_edge_hook)(unsigned first_page);\n'
                                 'void vm_read_sync_set_edge_hook(vm_read_sync_edge_hook hook);') == 1 \
        and texts['sync_h'].count('int vm_read_sync_mark_edge(unsigned first_page);') == 1, 'the header declares the API'
    assert texts['memo'].count(MEMO_EDGE) == 1, 'the memo consults the edge after the inside test'
    inside = function(texts['memo'], 'static int rsx_read_sync_memo_mark(')
    assert inside.count('    const int result = vm_read_sync_mark_range(address, bytes);\n'
                        '    if (!result) rsx_read_sync_memo_record(memo, address, bytes);\n') == 1, \
        'a range that is not skipped is marked and recorded'


AUDIT_MUTANTS = [
    ('installer-removed', 'loader', EDGE_INSTALLER, ''),
    ('unmark-installer-removed', 'loader', UNMARK_INSTALLER, ''),
    ('unmark-hook-before-the-marks-end', 'sync_c', UNMARK_LOOP, UNMARK_CALL + UNMARK_LOOP),
    ('installer-outside-fm4', 'loader', '#if PPU_FM4\n' + INSTALLER, INSTALLER),
    ('edge-sets-sync', 'edge', '(unsigned char)(PPU_FM_K_READ | PPU_FM_K_WRITE));\n}', '(unsigned char)(PPU_FM_K_READ | PPU_FM_K_SYNC));\n}'),
    ('edge-sets-first-page', 'edge', 'ppu_fm_page_or(first - 1u,', 'ppu_fm_page_or(first,'),
    ('mark-loses-the-edge', 'mark', EDGE_LINE, ''),
    ('runtime-without-mark-rule', 'sync_c', RUNTIME, RUNTIME.replace('!s_mark_hook||', '')),
    ('runtime-answers-yes', 'sync_c', RUNTIME.replace('    s_edge_hook(first_page);\n    return 1;\n', ''),
                            RUNTIME.replace('    s_edge_hook(first_page);\n    return 1;\n', '    return 1;\n')),
    ('memo-without-edge', 'memo', MEMO_EDGE, MEMO_EDGE.replace('            || vm_read_sync_mark_edge(first)))\n', '))\n')),
]

RUNTIME_MUTANTS = [
    # (name, part, anchor, replacement, mode, failure)
    ('edge-call-removed', 'memo', MEMO_EDGE, MEMO_EDGE.replace('            || vm_read_sync_mark_edge(first)))\n', '))\n'),
     'edge', 'edge_skips == 1 && old_skips == 0 && full_marks == 1'),
    ('edge-marks-whole-range', 'edge', '    ppu_fm_page_or(first - 1u, (unsigned char)(PPU_FM_K_READ | PPU_FM_K_WRITE));',
     '    production_mark_sync(first, first + 4095u);', 'edge',
     'calls_p == (inside ? 0u : (first ? 1u : 0u))'),
    ('edge-sets-first-page', 'edge', 'ppu_fm_page_or(first - 1u,', 'ppu_fm_page_or(first,', 'edge',
     '!memcmp(kp, kr, sizeof kp) && !memcmp(mp, mr, sizeof mp)'),
    ('runtime-without-mark-rule', 'sync_c', RUNTIME, RUNTIME.replace('!s_mark_hook||', ''), 'edge-only',
     'mark_p == mark_r && edge_p == 0 && calls_p == calls_r'),
    ('runtime-answers-yes', 'sync_c',
     RUNTIME.replace('    s_edge_hook(first_page);\n    return 1;\n', ''),
     RUNTIME.replace('    s_edge_hook(first_page);\n    return 1;\n', '    return 1;\n'), 'edge',
     'calls_p == (inside ? 0u : (first ? 1u : 0u))'),
    ('memo-skips-without-refresh', 'memo', MEMO_EDGE,
     MEMO_EDGE.replace('|| vm_read_sync_mark_edge(first)))', '|| 1))'), 'edge',
     '!memcmp(kp, kr, sizeof kp) && !memcmp(mp, mr, sizeof mp)'),
    ('memo-drops-the-inside-test', 'memo', MEMO_EDGE,
     '        && (!first || vm_read_sync_mark_edge(first)))\n', 'edge',
     'calls_p == (inside ? 0u : (first ? 1u : 0u))'),
    ('window-end-loses-the-route-bits-of-the-arm', 'window_end',
     '        next |= (unsigned char)(old & (PPU_FM_K_SLOW_R | PPU_FM_K_SLOW_W));\n', '', 'edge',
     '(ppu_fm_kind[W0 + 17u] & (PPU_FM_K_SLOW_R | PPU_FM_K_SLOW_W)) == (PPU_FM_K_SLOW_R | PPU_FM_K_SLOW_W)'),
    # The marks end.
    ('ended-marks-stay', 'sync_c', '__atomic_store_n(&vm_read_sync_pages[page],0,__ATOMIC_RELEASE);', '(void)page;', 'edge',
     '!vm_read_sync_pages[p] && !vm_read_sync_pages[p + 3u]'),
    ('unmark-hook-not-called', 'sync_c', UNMARK_CALL, '    (void)s_unmark_hook;\n', 'edge',
     '!ppu_fm_kind[p] && !ppu_fm_kind[p + 1u] && !ppu_fm_kind[p + 3u]'),
    ('unmark-hook-before-the-marks-end', 'sync_c', UNMARK_LOOP, UNMARK_CALL + '    s_unmark_hook=0;\n' + UNMARK_LOOP, 'edge',
     '!ppu_fm_kind[p] && !ppu_fm_kind[p + 1u] && !ppu_fm_kind[p + 3u]'),
    ('unmark-keeps-the-route-bits', 'unmark', '(arm | (old & (PPU_FM_K_SLOW_R | PPU_FM_K_SLOW_W)))',
     '(arm | (old & ~PPU_FM_K_SYNC))', 'edge', '!ppu_fm_kind[p] && !ppu_fm_kind[p + 1u] && !ppu_fm_kind[p + 3u]'),
    ('unmark-leaves-the-page-before', 'unmark', 'unsigned p = first ? first - 1u : 0u;', 'unsigned p = first;', 'edge', '!ppu_fm_kind[p - 1u]'),
    ('unmark-takes-a-marked-page', 'unmark',
     '            if (vm_read_sync_page(p)) next |= (unsigned char)(PPU_FM_K_READ | PPU_FM_K_WRITE | PPU_FM_K_SYNC);\n            else if',
     '            if', 'edge', 'ppu_fm_kind[p + 9u] == MARKED && ppu_fm_kind[p + 14u] == MARKED'),
    ('unmark-takes-the-page-before-a-marked-one', 'unmark', 'p + 1u < PPU_FM_PAGES && vm_read_sync_page(p + 1u)', '0', 'edge',
     'ppu_fm_kind[p + 13u] == ROUTE'),
    ('unmark-loses-the-flag-word', 'unmark', '(arm | (old & (PPU_FM_K_SLOW_R | PPU_FM_K_SLOW_W)))', '(arm)', 'edge',
     'ppu_fm_kind[p + 20u] == SLOW'),
    ('unmark-loses-a-coherent-line', 'unmark',
     '            if (old & PPU_FM_K_COH) next |= (unsigned char)(PPU_FM_K_WRITE | PPU_FM_K_COH);\n', '', 'edge',
     'ppu_fm_kind[p + 21u] == (PPU_FM_K_WRITE | PPU_FM_K_COH)'),
    ('unmark-stores-without-an-exchange', 'unmark', 'while (!' + EXCHANGE + ');', 'while (0);\n        ppu_fm_kind[p] = next;', 'edge',
     '!coherent_soon && ppu_fm_kind[p + 25u] == (PPU_FM_K_WRITE | PPU_FM_K_COH) && !ppu_fm_kind[p + 26u]'),
    ('unmark-tries-the-exchange-once', 'unmark', 'while (!' + EXCHANGE + ');', 'while (0);\n        (void)' + EXCHANGE + ';', 'edge',
     '!coherent_soon && ppu_fm_kind[p + 25u] == (PPU_FM_K_WRITE | PPU_FM_K_COH) && !ppu_fm_kind[p + 26u]'),
    ('unmark-ends-the-flag', 'sync_c', UNMARK_CALL, '    vm_read_sync_any=0;\n' + UNMARK_CALL, 'edge', 'vm_read_sync_any'),
    ('unmark-loses-the-arm-rule', 'unmark', '(arm | (old & (PPU_FM_K_SLOW_R | PPU_FM_K_SLOW_W)))',
     '((void)arm, old & (PPU_FM_K_SLOW_R | PPU_FM_K_SLOW_W))', 'edge', 'ppu_fm_kind[ARM_PAGE] == PPU_FM_K_READ'),
    ('unmark-changes-the-alias-window', 'unmark', '        if (e >= PPU_FM_ALIAS_LO && e < PPU_FM_ALIAS_HI) continue;\n', '', 'edge',
     'ppu_fm_kind[a] == MARKED && ppu_fm_kind[a + 1u] == MARKED && ppu_fm_kind[b - 1u] == MARKED'),
    ('memo-remembers-ended-marks', 'memo', '    memset(memo, 0, sizeof *memo);\n', '    (void)memo;\n', 'edge',
     'vm_read_sync_pages[p + 40u] && vm_read_sync_pages[p + 41u] && ppu_fm_kind[p + 41u] == MARKED'),
]


def source(texts):
    text = FIXTURE
    for name, value in texts['kinds'].items():
        text = text.replace('@%s@' % name[len('PPU_FM_'):], value)
    assert '@K_' not in text and '@ALIAS_' not in text
    return (text.replace('@PAGE_OR@\n', texts['page_or'] + '\n').replace('@MARK@\n', texts['mark'] + '\n')
            .replace('@EDGE@\n', texts['edge'] + '\n').replace('@UNMARK@\n', texts['unmark'] + '\n')
            .replace('@WINDOW_END@\n', texts['window_end'] + '\n'))


def build(cc, texts, out, name):
    out.mkdir(parents=True, exist_ok=True)
    (out / 'guest_read_sync.c').write_text(texts['sync_c'], encoding='utf-8')
    (out / 'fixture.c').write_text(source(texts), encoding='utf-8')
    (out / 'rsx_read_sync_memo.h').write_text(texts['memo'], encoding='utf-8')   # the fixture finds this copy first
    exe = out / (name + ('.exe' if WINDOWS else ''))
    include = [str(VENDOR / 'include'), str(VENDOR / 'libs' / 'video')]   # the memo header sits in libs/video
    if WINDOWS:
        command = [cc, '/nologo', '/TC', '/O2', '/UNDEBUG', '/D_CRT_SECURE_NO_WARNINGS', '/Dvm_read_sync_mark_range=production_mark_range'] + [
                   '/I' + p for p in include] + [str(out / 'fixture.c'), str(out / 'guest_read_sync.c'),
                   '/Fo' + str(out) + os.sep, '/Fe' + str(exe)]
    else:
        command = [cc, '-std=c11', '-O2', '-UNDEBUG', '-Dvm_read_sync_mark_range=production_mark_range'] + [
            '-I' + p for p in include] + [str(out / 'fixture.c'), str(out / 'guest_read_sync.c'), '-o', str(exe)]
    result = subprocess.run(command, capture_output=True, text=True, errors='replace', timeout=300)
    if result.returncode:
        raise AssertionError('compile failed: %s\n%s%s' % (command, result.stdout, result.stderr))
    return exe


def run(exe, mode):
    return subprocess.run([str(exe), mode], capture_output=True, text=True, errors='replace', timeout=120)


def main():
    cc = compiler()
    texts = parts()
    audit(texts)
    print('audit: installer of the three hooks, ppu_fm_mark_sync, ppu_fm_mark_sync_edge, runtime rules, memo')
    for name, part, before, after in AUDIT_MUTANTS:
        changed = dict(texts)
        changed[part] = mutate(name, texts[part], before, after)
        try:
            audit(changed)
        except (AssertionError, ValueError):
            print('audit mutant', name, 'caught')
            continue
        raise AssertionError('audit mutant survived: ' + name)
    with tempfile.TemporaryDirectory(prefix='rsx-read-sync-edge-') as directory:
        out = Path(directory)
        exe = build(cc, texts, out / 'actual', 'fixture')
        for mode in MODES:
            result = run(exe, mode)
            assert result.returncode == 0 and result.stdout.startswith('PASS'), (mode, result)
            print(result.stdout.strip())
        for name, part, before, after, mode, failure in RUNTIME_MUTANTS:
            changed = dict(texts)
            changed[part] = mutate(name, texts[part], before, after)
            result = run(build(cc, changed, out / name, 'mutant'), mode)
            assert result.returncode != 0 and 'FAIL ' + failure in result.stdout, (name, result)
            print('mutant', name, 'caught:', failure)
    print('PASS: read sync edge refresh answers as the mark it skips; the page bytes after ended marks; '
          'hooks, runtime, memo and mutants')


if __name__ == '__main__':
    main()
