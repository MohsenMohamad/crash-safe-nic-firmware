#include "host/random/workers.hpp"

#include <poll.h>
#include <signal.h>  // NOLINT(modernize-deprecated-headers): kill() is POSIX
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <format>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "adapter/unique_fd.hpp"

namespace nic::random {
namespace {

using Clock = std::chrono::steady_clock;

struct Process {
    std::size_t work = 0;
    pid_t id = 0;
    UniqueFd output;
    Clock::time_point started;
    bool stopped = false;  ///< By the time limit.
};

[[noreturn]] void fail(const char* call) {
    throw std::system_error{errno, std::generic_category(), call};
}

void send(int descriptor, std::string_view text) {
    while (!text.empty()) {
        const ssize_t written = ::write(descriptor, text.data(), text.size());
        if (written < 0 && errno != EINTR) {
            fail("write");
        }
        text.remove_prefix(static_cast<std::size_t>(std::max<ssize_t>(written, 0)));
    }
}

/// The new process. It never returns, so that nothing of the old one runs twice.
[[noreturn]] void work_and_exit(const Work& work, int descriptor) {
    int code = 0;
    try {
        if (::dup2(descriptor, STDOUT_FILENO) < 0) {
            fail("dup2");
        }
        work([](std::string_view text) { send(STDOUT_FILENO, text); });
    } catch (const std::exception& error) {
        std::println(stderr, "{}", error.what());
        code = kExceptionCode;
    }
    std::_Exit(code);
}

Process start(std::size_t number, const Work& work) {
    std::array<int, 2> ends{};
    if (::pipe(ends.data()) != 0) {
        fail("pipe");
    }
    UniqueFd reader{ends[0]};
    const UniqueFd writer{ends[1]};
    (void)std::fflush(nullptr);
    const pid_t id = ::fork();
    if (id < 0) {
        fail("fork");
    }
    if (id == 0) {
        work_and_exit(work, writer.get());
    }
    return {.work = number, .id = id, .output = std::move(reader), .started = Clock::now()};
}

/// Returns false at the end of the output, which is the end of the process.
bool receive(const Process& process, std::string& output) {
    std::array<char, 65'536> buffer{};
    const ssize_t size = ::read(process.output.get(), buffer.data(), buffer.size());
    if (size < 0 && errno != EINTR) {
        fail("read");
    }
    output.append(buffer.data(), static_cast<std::size_t>(std::max<ssize_t>(size, 0)));
    return size != 0;
}

void set_end(WorkResult& result, const Process& process, std::chrono::milliseconds limit) {
    int status = 0;
    while (::waitpid(process.id, &status, 0) < 0) {
        if (errno != EINTR) {
            fail("waitpid");
        }
    }
    if (process.stopped) {
        result.end = End::time_limit;
        result.reason = std::format("stopped after the time limit of {} ms", limit.count());
    } else if (WIFSIGNALED(status)) {
        result.end = End::crash;
        result.reason = WTERMSIG(status) == SIGALRM
                            ? std::string{"a step did not end before its deadline"}
                            : std::format("crash: ended by signal {}", WTERMSIG(status));
    } else if (WEXITSTATUS(status) == kExceptionCode) {
        result.end = End::exception;
        result.reason = "the test bench threw an exception, which is on stderr";
    } else if (WEXITSTATUS(status) != 0) {
        result.end = End::crash;
        result.reason = std::format("crash: exit code {}", WEXITSTATUS(status));
    }
}

}  // namespace

Work program(std::vector<std::string> words) {
    return [words = std::move(words)](const auto& /*send*/) mutable {
        std::vector<char*> arguments;
        for (std::string& word : words) {
            arguments.push_back(word.data());
        }
        arguments.push_back(nullptr);
        ::execv(arguments.front(), arguments.data());
        fail("execv");
    };
}

std::vector<WorkResult> run_workers(std::span<const Work> works, std::size_t processes,
                                    std::chrono::milliseconds limit) {
    std::vector<WorkResult> results(works.size());
    std::vector<Process> running;
    std::size_t next = 0;
    while (next < works.size() || !running.empty()) {
        while (next < works.size() && running.size() < std::max<std::size_t>(processes, 1)) {
            running.push_back(start(next, works[next]));
            ++next;
        }
        std::vector<pollfd> polled;
        auto left = limit;
        for (Process& process : running) {
            const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() -
                                                                                   process.started);
            if (age >= limit && !process.stopped) {
                ::kill(process.id, SIGKILL);
                process.stopped = true;
            }
            left = std::min(left, std::max(limit - age, std::chrono::milliseconds{1}));
            polled.push_back({.fd = process.output.get(), .events = POLLIN, .revents = 0});
        }
        if (::poll(polled.data(), polled.size(), static_cast<int>(left.count())) < 0 &&
            errno != EINTR) {
            fail("poll");
        }
        for (std::size_t i = running.size(); i > 0; --i) {
            const Process& process = running[i - 1];
            WorkResult& result = results[process.work];
            if (polled[i - 1].revents != 0 && !receive(process, result.output)) {
                set_end(result, process, limit);
                result.seconds =
                    std::chrono::duration<double>(Clock::now() - process.started).count();
                running.erase(running.begin() + static_cast<std::ptrdiff_t>(i - 1));
            }
        }
    }
    return results;
}

}  // namespace nic::random
