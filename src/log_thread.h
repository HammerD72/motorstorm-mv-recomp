// LOG_THREAD=1: a thread writes the log (off by default).
//
// stderr has no buffer, and main() takes the one of stdout away. The thread that prints a line then
// waits for each write of it. The C library of Wine writes each character on its own, and each write
// is a call of the Wine server and two switches of threads. A race of a build with many counters
// printed 9,500 characters a second: on a Steam Deck the main thread went to sleep and woke up 6,700
// times a second, and that took 3 ms of each frame. The C library of Windows makes about three
// writes of a line. They take some microseconds, but now and then one takes 3 to 5 ms, and a thread
// that prints at that time waits for the same lock.
//
// With the switch both streams have a buffer of 64 KiB and go into a pipe of 1 MiB each. One thread
// empties the buffers 50 times a second, and one for each stream copies its pipe to the file or the
// console. The text and the order of the lines of a stream stay the same.
//
// log_thread_stop() gives the streams their files back and waits until the rest is written. exit(),
// abort(), an exception that nobody handles and the end after the window closed call it. Another
// program that ends the process can lose the lines of the last 20 ms. The value 1 turns it on; any
// other value leaves the streams as they are.
//
// Only src/main.cpp includes this file. On Linux both functions are empty.
#ifndef MOTORSTORM_LOG_THREAD_H
#define MOTORSTORM_LOG_THREAD_H

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace motorstorm {

struct LogStream {
    int fd = -1;               /* the descriptor of the stream */
    int file = -1;             /* a second descriptor of its file or console */
    HANDLE pipe = nullptr;     /* the end that the thread reads */
    HANDLE thread = nullptr;
    char bytes[1u << 16];
};
inline LogStream log_streams[2];
inline std::atomic<int> log_thread_state{0};   /* 0: off, 1: on, 2: stopped */
inline LPTOP_LEVEL_EXCEPTION_FILTER log_thread_filter;

inline DWORD WINAPI log_thread_run(LPVOID argument)
{
    LogStream& stream = *static_cast<LogStream*>(argument);
    const HANDLE file = reinterpret_cast<HANDLE>(_get_osfhandle(stream.file));
    DWORD got = 0;
    /* A read ends with 0 or an error when the last writer closed its end. */
    while (ReadFile(stream.pipe, stream.bytes, sizeof stream.bytes, &got, nullptr) && got) {
        for (DWORD at = 0, put = 0; at < got; at += put)
            if (!WriteFile(file, stream.bytes + at, got - at, &put, nullptr) || !put) break;
    }
    return 0;
}

/* The buffers of the streams go into the pipes. This thread reads no pipe, so
 * a writer that waits for a full one (and holds the lock of its stream) does
 * not wait for it. */
inline DWORD WINAPI log_thread_flush(LPVOID)
{
    while (log_thread_state.load(std::memory_order_acquire) == 1) {
        Sleep(20);
        std::fflush(stderr);
        std::fflush(stdout);
    }
    return 0;
}

inline void log_thread_stop()
{
    int on = 1;
    if (!log_thread_state.compare_exchange_strong(on, 2)) return;
    std::fflush(stdout);
    std::fflush(stderr);
    /* The stream was the only writer of its pipe: the thread writes the rest and ends. */
    FILE* const files[2] = { stdout, stderr };
    for (int i = 0; i < 2; i++) {
        if (!log_streams[i].thread) continue;
        _dup2(log_streams[i].file, log_streams[i].fd);
        std::setvbuf(files[i], nullptr, _IONBF, 0);   /* a line after this is in the file at once */
    }
    for (LogStream& stream : log_streams)
        if (stream.thread) WaitForSingleObject(stream.thread, 2000);
}

inline LONG WINAPI log_thread_crash(EXCEPTION_POINTERS* information)
{
    log_thread_stop();
    return log_thread_filter ? log_thread_filter(information) : EXCEPTION_CONTINUE_SEARCH;
}

inline void log_thread_start()
{
    const char* value = std::getenv("LOG_THREAD");
    if (!value || std::strcmp(value, "1") != 0) return;
    FILE* const files[2] = { stdout, stderr };
    int running = 0;
    for (int i = 0; i < 2; i++) {
        LogStream& stream = log_streams[i];
        const int fd = _fileno(files[i]);
        if (fd < 0 || _get_osfhandle(fd) == -1) continue;   /* no file and no console: nothing waits */
        const int mode = _setmode(fd, _O_TEXT);
        if (mode != -1) _setmode(fd, mode);
        HANDLE read = nullptr, write = nullptr;
        if (!CreatePipe(&read, &write, nullptr, 1u << 20)) continue;
        const int file = _dup(fd);
        const int pipe = _open_osfhandle(reinterpret_cast<intptr_t>(write), mode == -1 ? _O_TEXT : mode);
        if (file < 0 || pipe < 0) {
            if (pipe >= 0) _close(pipe); else CloseHandle(write);
            if (file >= 0) _close(file);
            CloseHandle(read);
            continue;
        }
        stream.fd = fd;
        stream.file = file;
        stream.pipe = read;
        stream.thread = CreateThread(nullptr, 0, log_thread_run, &stream, 0, nullptr);
        std::fflush(files[i]);
        if (stream.thread && _dup2(pipe, fd) == 0) {
            running++;
            std::setvbuf(files[i], nullptr, _IOFBF, 1u << 16);
        }
        _close(pipe);
    }
    if (!running) return;
    log_thread_state.store(1);
    if (const HANDLE flush = CreateThread(nullptr, 0, log_thread_flush, nullptr, 0, nullptr)) CloseHandle(flush);
    else for (FILE* const file : files) std::setvbuf(file, nullptr, _IONBF, 0);   /* nobody would empty the buffers */
    std::atexit(log_thread_stop);
    std::signal(SIGABRT, [](int) { log_thread_stop(); });
    log_thread_filter = SetUnhandledExceptionFilter(log_thread_crash);
    std::fprintf(stderr, "[log] LOG_THREAD=1: a thread writes %d streams\n", running);
}

}   // namespace motorstorm

#else
namespace motorstorm {
inline void log_thread_start() {}
inline void log_thread_stop() {}
}   // namespace motorstorm
#endif

#endif
