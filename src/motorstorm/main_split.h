/*
 * MS_MAIN_SPLIT: the time of the sections of the race frame on the main thread
 * (issue 333, the frame budget of the Deck).
 *
 * Off. A mark costs one load and one branch.
 *
 * On (MS_MAIN_SPLIT=1). One [mainsplit] line per second of host time, printed
 * by the main thread at the end of a frame. The line holds the sums of the
 * second: the wall time and the CPU time of each section on that thread.
 *
 *   frame   ApplicationProcessing 0x00011238, one per game frame
 *   logic   from the call of HavokUpdate 0x004F0BF0 in MotorStorm::Update
 *           0x004EBD10 (return address 0x004EBE68) to the call of
 *           MotorStormRender::Render 0x00284564: the game logic update, the
 *           Havok step and the rest of Server::Update included
 *   havok   HavokUpdate 0x004F0BF0: all the world steps of the frame
 *   step    HavokSystem::Update 0x004F05D0: one world step
 *   render  MotorStormRender::Render 0x00284564: the command record of the RSX
 *   flip    cellGcmSetWaitFlip: the wait of the guest for the flip
 *
 * Each pair is wall_us/cpu_us, from the enter to the leave of the section. The
 * time of a section is inclusive: the inner sections ran inside it. Wall minus
 * CPU of a section is the time off the CPU inside it (waits and lost time).
 *
 * The hooks of the host code:
 *   frame_time.cpp          motorstorm_frame_time                 frame
 *   vehicle_step_log.cpp    motorstorm_observe_havok_update      logic (race site), havok
 *   vehicle_step_log.cpp    motorstorm_observe_havok_system_update   step
 *   pose_interpolation.cpp  motorstorm_pose_render                render
 *   cellGcmSys.c            cellGcmSetWaitFlip                    flip (under
 *                           MOTORSTORM_MAIN_SPLIT, set by native_world.cmake)
 *
 * The lifted tree reaches them through the bound stubs:
 *   ppu_recomp.cpp_000.cpp  func_00011238 -> motorstorm_frame_time
 *   ppu_recomp.cpp_002.cpp  func_004F0BF0 -> motorstorm_observe_havok_update
 *   ppu_recomp.cpp_002.cpp  func_004F05D0 -> motorstorm_observe_havok_system_update
 *   ppu_recomp.cpp_001.cpp  func_00284564 -> motorstorm_pose_render
 *   ppu_recomp.cpp_006.cpp  func_00D2A800 -> the HLE cellGcmSetWaitFlip
 *
 * Rule of the sections. A section ends at its leave, or when a section that
 * is not its child starts. Parent of each section: frame -> none; logic,
 * render and flip -> frame; havok -> logic or frame; step -> havok. A section
 * that starts with no parent open stands alone. A second frame closes the
 * sections of the frame before. The first thread that enters a frame is the
 * owner: the marks of the other threads do nothing.
 *
 * The state is one object of the process. Every translation unit that
 * includes this header holds a copy with weak linkage (selectany on Windows):
 * the linker keeps one. The header is C11 and C++17.
 */
#ifndef MOTORSTORM_MAIN_SPLIT_H
#define MOTORSTORM_MAIN_SPLIT_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef MOTORSTORM_MAIN_SPLIT_FIXTURE
/* The check compiles the clock, the thread and the output of its fixture. */
#ifdef __cplusplus
extern "C" {
#endif
uint64_t main_split_fixture_now_us(void);
uint64_t main_split_fixture_cpu_us(void);
unsigned long main_split_fixture_thread(void);
void main_split_emit(const char* line);
#ifdef __cplusplus
}
#endif
#define MS_SPLIT_NOW_US() main_split_fixture_now_us()
#define MS_SPLIT_CPU_US() main_split_fixture_cpu_us()
#define MS_SPLIT_THREAD() main_split_fixture_thread()
#define MS_SPLIT_EMIT(line) main_split_emit(line)
#else
#if defined(_WIN32) || defined(__APPLE__)
/* Windows reads its clock through windows.h. Darwin reads it through the shim
 * of the vendor tree (runtime/platform/win32_compat.h, a unit of the runtime
 * library): the same calls, the same code. */
#ifdef _WIN32
/* NOMINMAX as the files that include windows.h for their own use: no min and
 * max macros. WIN32_LEAN_AND_MEAN stays to the file: it changes the headers
 * windows.h pulls in. */
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include "win32_compat.h"
#endif

static inline uint64_t main_split_now_us(void) {
    LARGE_INTEGER counter, frequency;
    QueryPerformanceCounter(&counter);
    QueryPerformanceFrequency(&frequency);
    /* Two steps: ticks * 1000000 can overflow. */
    const int64_t ticks = counter.QuadPart, hz = frequency.QuadPart;
    return (uint64_t)(ticks / hz) * 1000000ULL + (uint64_t)(ticks % hz) * 1000000ULL / (uint64_t)hz;
}

static inline uint64_t main_split_cpu_us(void) {
    FILETIME creation, exit, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &creation, &exit, &kernel, &user)) return 0;
    const uint64_t k = ((uint64_t)kernel.dwHighDateTime << 32) | kernel.dwLowDateTime;
    const uint64_t u = ((uint64_t)user.dwHighDateTime << 32) | user.dwLowDateTime;
    return (k + u) / 10;  /* FILETIME holds 100 ns */
}

#define MS_SPLIT_THREAD() GetCurrentThreadId()
#else
/* Other hosts read the clocks of POSIX, as the shim of the vendor tree does
 * (ps3__mono_ns; win32_compat.c for the CPU time of the thread). The shim is
 * not included here: a check that compiles a file of src/motorstorm has no
 * path to it, and its GetThreadTimes is a function of a C file that such a
 * check does not link. */
#include <pthread.h>
#include <time.h>
#ifdef __linux__
#include <sys/syscall.h>
#include <unistd.h>
#endif

static inline uint64_t main_split_now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
}

static inline uint64_t main_split_cpu_us(void) {
#ifdef __linux__
    struct timespec ts;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
#else
    return 0;  /* the host has no CPU clock per thread: the line shows 0 */
#endif
}

static inline unsigned long main_split_thread(void) {
#ifdef __linux__
    return (unsigned long)syscall(SYS_gettid);  /* the kernel tid of the other logs */
#else
    /* Compared and printed only: any value that is unique per thread holds. */
    return (unsigned long)(uintptr_t)pthread_self();
#endif
}

#define MS_SPLIT_THREAD() main_split_thread()
#endif

#define MS_SPLIT_NOW_US() main_split_now_us()
#define MS_SPLIT_CPU_US() main_split_cpu_us()
#define MS_SPLIT_EMIT(line) fprintf(stderr, "%s\n", line)
#endif

/* The definitions: one in the program for C++, one per translation unit for C
 * (static inline; the object below is shared). */
#ifdef __cplusplus
#define MS_SPLIT_LINKAGE inline
#else
#define MS_SPLIT_LINKAGE static inline
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum {
    MS_SPLIT_FRAME = 0,
    MS_SPLIT_LOGIC,
    MS_SPLIT_HAVOK,
    MS_SPLIT_STEP,
    MS_SPLIT_RENDER,
    MS_SPLIT_FLIP,
    MS_SPLIT_COUNT
};

/* The parent bits of each section: the section number plus one, 0 is none. */
#define MS_SPLIT_PARENT_NONE 0u
/* No section: a scope that does nothing. */
#define MS_SPLIT_NONE (-1)
#define MS_SPLIT_PARENT_FRAME (1u << (MS_SPLIT_FRAME + 1))
#define MS_SPLIT_PARENT_LOGIC (1u << (MS_SPLIT_LOGIC + 1))
#define MS_SPLIT_PARENT_HAVOK (1u << (MS_SPLIT_HAVOK + 1))

/* A section starts. `section` is one of the sections above, or -1: nothing. */
MS_SPLIT_LINKAGE void main_split_enter(int section);
/* The innermost open section ends. Nothing is open: no effect. */
MS_SPLIT_LINKAGE void main_split_leave(void);

#ifdef __cplusplus
}  /* extern "C" */
#endif

/* The types. The shared object follows them. */

typedef struct MsSplitSection {
    uint64_t wall_us, cpu_us;  /* sums of the second */
    uint64_t count;            /* closes in the second */
} MsSplitSection;

typedef struct MsSplitState {
    int mode;        /* MS_SPLIT_UNREAD, _OFF or _ON */
    int owner_set;
    unsigned long owner;
    int depth;
    int stack[MS_SPLIT_COUNT + 1];
    uint64_t wall_at[MS_SPLIT_COUNT + 1], cpu_at[MS_SPLIT_COUNT + 1];
    uint64_t line_start_us;
    MsSplitSection section[MS_SPLIT_COUNT];
} MsSplitState;

enum { MS_SPLIT_UNREAD = 0, MS_SPLIT_OFF = 1, MS_SPLIT_ON = 2 };

/* C linkage: the compiler of the game gives a C++ name to a global of a C++
 * file and a C name to the same global of a C file. Without the C linkage the
 * C file (the flip wait) and the C++ files hold two objects. */
#ifdef __cplusplus
extern "C" {
#endif
#ifdef _WIN32
__declspec(selectany)
#else
__attribute__((weak))
#endif
MsSplitState g_main_split
#ifdef __cplusplus
    = {};  /* C++ warns on {0} with the other fields missing; C11 has no {} */
#else
    = {0};
#endif
#ifdef __cplusplus
}
#endif

static const unsigned main_split_parents[MS_SPLIT_COUNT] = {
    MS_SPLIT_PARENT_NONE, /* frame */
    MS_SPLIT_PARENT_FRAME, /* logic */
    MS_SPLIT_PARENT_LOGIC | MS_SPLIT_PARENT_FRAME, /* havok */
    MS_SPLIT_PARENT_HAVOK, /* step */
    MS_SPLIT_PARENT_FRAME, /* render */
    MS_SPLIT_PARENT_FRAME, /* flip */
};

/* The innermost section closes. Its span is its inclusive time: the inner
 * sections ran inside it. The line prints only when nothing is open, so each
 * section of the second reached its close. */
static inline void main_split_close(MsSplitState* s, uint64_t now, uint64_t cpu) {
    const int top = s->depth - 1;
    MsSplitSection* part = &s->section[s->stack[top]];
    part->wall_us += now - s->wall_at[top];
    part->cpu_us += cpu - s->cpu_at[top];
    ++part->count;
    s->depth = top;
}

static inline void main_split_open(MsSplitState* s, int section, uint64_t now, uint64_t cpu) {
    s->stack[s->depth] = section;
    s->wall_at[s->depth] = now;
    s->cpu_at[s->depth] = cpu;
    ++s->depth;
}

static inline void main_split_read_switch(MsSplitState* s) {
    const char* value = getenv("MS_MAIN_SPLIT");
    s->mode = MS_SPLIT_ON;
    if (value == NULL || strcmp(value, "0") == 0) {
        s->mode = MS_SPLIT_OFF;
    } else if (strcmp(value, "1") != 0) {
        /* As [dt5] with MS_FIXED_STEP: the line names the bad value, the
         * feature is off. */
        char line[128];
        snprintf(line, sizeof line, "[mainsplit] MS_MAIN_SPLIT must be 0 or 1, got '%.20s'; the split is off", value);
        MS_SPLIT_EMIT(line);
        s->mode = MS_SPLIT_OFF;
    }
}

/* The line of the second, at the end of a frame that ends one second of host
 * time or more after the last line. The first frame only starts the second. */
static inline void main_split_line(MsSplitState* s, uint64_t now) {
    if (s->line_start_us == 0) {
        s->line_start_us = now;
        return;
    }
    const uint64_t wall = now - s->line_start_us;
    if (wall < 1000000ULL) return;
    const MsSplitSection* part = s->section;
    char line[512];
    snprintf(line, sizeof line,
             "[mainsplit] frames=%llu havok=%llu steps=%llu flips=%llu wall_us=%llu "
             "frame=%llu/%llu logic=%llu/%llu havok=%llu/%llu step=%llu/%llu render=%llu/%llu "
             "flip=%llu/%llu tid=%lu",
             (unsigned long long)part[MS_SPLIT_FRAME].count, (unsigned long long)part[MS_SPLIT_HAVOK].count,
             (unsigned long long)part[MS_SPLIT_STEP].count, (unsigned long long)part[MS_SPLIT_FLIP].count,
             (unsigned long long)wall,
             (unsigned long long)part[MS_SPLIT_FRAME].wall_us, (unsigned long long)part[MS_SPLIT_FRAME].cpu_us,
             (unsigned long long)part[MS_SPLIT_LOGIC].wall_us, (unsigned long long)part[MS_SPLIT_LOGIC].cpu_us,
             (unsigned long long)part[MS_SPLIT_HAVOK].wall_us, (unsigned long long)part[MS_SPLIT_HAVOK].cpu_us,
             (unsigned long long)part[MS_SPLIT_STEP].wall_us, (unsigned long long)part[MS_SPLIT_STEP].cpu_us,
             (unsigned long long)part[MS_SPLIT_RENDER].wall_us, (unsigned long long)part[MS_SPLIT_RENDER].cpu_us,
             (unsigned long long)part[MS_SPLIT_FLIP].wall_us, (unsigned long long)part[MS_SPLIT_FLIP].cpu_us,
             s->owner);
    MS_SPLIT_EMIT(line);
    memset(s->section, 0, sizeof s->section);
    s->line_start_us = now;
}

MS_SPLIT_LINKAGE void main_split_enter(int section) {
    MsSplitState* s = &g_main_split;
    if (s->mode == MS_SPLIT_UNREAD) main_split_read_switch(s);
    if (s->mode != MS_SPLIT_ON) return;
    if (section < 0) return;
    if (section == MS_SPLIT_FRAME) {
        if (!s->owner_set) {
            s->owner_set = 1;
            s->owner = MS_SPLIT_THREAD();
        } else if (MS_SPLIT_THREAD() != s->owner) {
            return;
        }
    } else if (!s->owner_set || MS_SPLIT_THREAD() != s->owner) {
        return;
    }
    const uint64_t now = MS_SPLIT_NOW_US(), cpu = MS_SPLIT_CPU_US();
    /* The sections that end here: a section keeps only a parent of itself.
     * A frame has no parent (its set is empty): a new frame closes them all. */
    const unsigned parents = main_split_parents[section];
    while (s->depth > 0 && (parents & (1u << (s->stack[s->depth - 1] + 1))) == 0)
        main_split_close(s, now, cpu);
    main_split_open(s, section, now, cpu);
}

MS_SPLIT_LINKAGE void main_split_leave(void) {
    MsSplitState* s = &g_main_split;
    if (s->mode != MS_SPLIT_ON || s->depth == 0) return;
    if (MS_SPLIT_THREAD() != s->owner) return;
    const uint64_t now = MS_SPLIT_NOW_US(), cpu = MS_SPLIT_CPU_US();
    const int closed = s->stack[s->depth - 1];
    main_split_close(s, now, cpu);
    /* The line prints at the end of a frame, not at the end of a flip that
     * waits outside a frame. The sums of that flip go to the next line. */
    if (s->depth == 0 && closed == MS_SPLIT_FRAME) main_split_line(s, now);
}

#ifdef __cplusplus
// A section from its construction to the end of the scope, on every return
// path. -1: no section (a mark that is not at its site).
struct MainSplitScope {
    explicit MainSplitScope(int section_value) : section(section_value) { main_split_enter(section); }
    ~MainSplitScope() {
        if (section >= 0) main_split_leave();
    }
    MainSplitScope(const MainSplitScope&) = delete;
    MainSplitScope& operator=(const MainSplitScope&) = delete;
    int section;
};
#endif

#endif  /* MOTORSTORM_MAIN_SPLIT_H */
