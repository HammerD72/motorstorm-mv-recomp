// The log of a process for scripts/check_log_thread.py: src/log_thread.h with real files and real endings.
// Usage: log_thread <ending> <lines>. Four threads print the lines to stderr and stdout, then the process ends.
#include "log_thread.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <csignal>
#include <unistd.h>
#endif

// How many writes the process has made.
static unsigned long long writes() {
#ifdef _WIN32
    IO_COUNTERS counters{};
    return GetProcessIoCounters(GetCurrentProcess(), &counters) ? counters.WriteOperationCount : 0;
#else
    return 0;
#endif
}

static void speak(int thread, int lines) {
    for (int i = 0; i < lines; ++i) {
        std::fprintf(stderr, "[%d] line %d of the log, value %d\n", thread, i, i * 7);
        if (i % 4 == 0) std::printf("<%d> line %d\n", thread, i);
    }
}

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    const std::string ending = argv[1];
    const int lines = std::atoi(argv[2]);
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // as src/main.cpp
    motorstorm::log_thread_start();
    const unsigned long long before = writes();
    std::vector<std::thread> threads;
    for (int thread = 0; thread < 4; ++thread) threads.emplace_back(speak, thread, lines);
    for (auto& thread : threads) thread.join();
    std::fprintf(stderr, "writes %llu\n", writes() - before);
    std::fprintf(stderr, "the last line\n");
    std::printf("the last line\n");
    if (ending == "wait") std::this_thread::sleep_for(std::chrono::seconds(4));   // the script looks into the file
    if (ending == "return" || ending == "wait") return 5;
    if (ending == "exit") std::exit(6);
    if (ending == "abort") std::abort();
    if (ending == "fault") *static_cast<volatile int*>(nullptr) = 1;
    if (ending == "stop") {
        motorstorm::log_thread_stop();
        motorstorm::log_thread_stop();   // a second end does nothing
        std::fprintf(stderr, "after the stop\n");
        std::printf("after the stop\n");
#ifdef _WIN32
        TerminateProcess(GetCurrentProcess(), 7);
#else
        std::fflush(stdout);
        _exit(7);
#endif
    }
    return 3;
}
