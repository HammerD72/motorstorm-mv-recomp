/* host_wait.h: short waits without a timer object, on Wine.
 *
 * Windows ends a wait with a timeout at a tick of its clock, 0.5 to 15.6 ms
 * apart. So the runtime waits for a high-resolution timer object instead. On
 * Wine that timer belongs to the Wine server: each arming and each end is a
 * message to another process and two switches of threads. In a race on a Steam
 * Deck the waits of a frame made more than a thousand of them a second on the
 * main thread alone.
 *
 * On Wine a plain timeout in units of 100 ns ends within about 60 us of its
 * time and stays in the thread. ps3_host_timeouts() is 1 there, unless
 * PS3_HOST_TIMEOUT=0 keeps the timer objects. On Windows it is 0 and the
 * callers do what they did. sys_timer.c tells it in the log once. */
#ifndef PS3_HOST_WAIT_H
#define PS3_HOST_WAIT_H
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
typedef LONG (NTAPI* ps3_nt_delay_fn)(BOOLEAN alertable, PLARGE_INTEGER time);
typedef LONG (NTAPI* ps3_nt_wait_fn)(HANDLE object, BOOLEAN alertable, PLARGE_INTEGER time);
static struct { volatile LONG state; ps3_nt_delay_fn delay; ps3_nt_wait_fn wait; } s_ps3_host_wait;   /* state: 0 not read, 1 on, 2 off */
static __inline int ps3_host_timeouts(void)
{
    LONG state = s_ps3_host_wait.state;
    if (!state) {
        const HMODULE nt = GetModuleHandleA("ntdll.dll");
        const char* const text = getenv("PS3_HOST_TIMEOUT");
        const int off = text && text[0] == '0' && !text[1];
        s_ps3_host_wait.delay = (ps3_nt_delay_fn)(void*)GetProcAddress(nt, "NtDelayExecution");
        s_ps3_host_wait.wait = (ps3_nt_wait_fn)(void*)GetProcAddress(nt, "NtWaitForSingleObject");
        state = !off && s_ps3_host_wait.delay && s_ps3_host_wait.wait && GetProcAddress(nt, "wine_get_version") ? 1 : 2;
        InterlockedExchange(&s_ps3_host_wait.state, state);   /* after the two addresses */
    }
    return state == 1;
}
/* Both take the time in units of 100 ns and need ps3_host_timeouts(). */
static __inline void ps3_host_sleep(uint64_t time)
{
    LARGE_INTEGER relative;
    relative.QuadPart = -(LONGLONG)time;
    s_ps3_host_wait.delay(FALSE, &relative);
}
/* 1: the object was signalled. 0: the time passed. */
static __inline int ps3_host_wait_for(HANDLE object, uint64_t time)
{
    LARGE_INTEGER relative;
    relative.QuadPart = -(LONGLONG)time;
    return s_ps3_host_wait.wait(object, FALSE, &relative) == 0;
}
#else
#include "win32_compat.h"
#include <stdint.h>
static inline int ps3_host_timeouts(void) { return 0; }
static inline void ps3_host_sleep(uint64_t time) { (void)time; }
static inline int ps3_host_wait_for(HANDLE object, uint64_t time) { (void)object; (void)time; return 0; }
#endif
#endif
