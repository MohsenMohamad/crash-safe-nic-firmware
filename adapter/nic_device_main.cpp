// The network device with its firmware, as a process.
//
//   nic_device <socket> <record>
//
// It listens on the socket and serves one connection. It writes one JSON object per line to
// the record. SIGTERM ends it.

#include <poll.h>
#include <pthread.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <iostream>
#include <iterator>
#include <memory>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "adapter/nic_device.hpp"
#include "adapter/unique_fd.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace {

/// Nothing happens around an access. The guest comes between two steps of the clock.
class NoSchedule final : public nic::Scheduler {
  public:
    void before(const nic::Access& /*access*/, nic::Stimulus& /*stimulus*/) noexcept override {}
    void after(const nic::Access& /*access*/, nic::Stimulus& /*stimulus*/) noexcept override {}
};

int checked(int result, const char* what) {
    if (result < 0) {
        throw std::system_error(errno, std::generic_category(), what);
    }
    return result;
}

nic::UniqueFd listen_at(const std::string& path) {
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path.size() >= sizeof(address.sun_path)) {
        throw std::system_error(ENAMETOOLONG, std::generic_category(), path);
    }
    std::ranges::copy(path, std::begin(address.sun_path));
    nic::UniqueFd listener{checked(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0), "socket")};
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API needs it.
    const auto* generic = reinterpret_cast<const sockaddr*>(&address);
    checked(::bind(listener.get(), generic, sizeof(address)), "bind");
    checked(::listen(listener.get(), 1), "listen");
    return listener;
}

nic::UniqueFd termination_signals() {
    sigset_t signals{};
    ::sigemptyset(&signals);
    ::sigaddset(&signals, SIGTERM);
    ::sigaddset(&signals, SIGINT);
    ::pthread_sigmask(SIG_BLOCK, &signals, nullptr);
    return nic::UniqueFd{checked(::signalfd(-1, &signals, SFD_CLOEXEC), "signalfd")};
}

std::uint64_t monotonic_ns() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

/// Waits until one of them is ready or `wake_ns` is reached.
void wait(std::vector<pollfd>& waiting, std::uint64_t wake_ns) {
    constexpr std::uint64_t kSecond = 1'000'000'000;
    const std::uint64_t now = monotonic_ns();
    // The watchdog alone makes it shorter, so the bound only keeps the numbers small.
    const std::uint64_t left = std::min(wake_ns > now ? wake_ns - now : 0, kSecond);
    const timespec time{.tv_sec = static_cast<std::time_t>(left / kSecond),
                        .tv_nsec = static_cast<long>(left % kSecond)};
    if (::ppoll(waiting.data(), waiting.size(), &time, nullptr) < 0 && errno != EINTR) {
        throw std::system_error(errno, std::generic_category(), "poll");
    }
}

void run(const std::string& socket, const std::string& record_path) {
    const std::unique_ptr<std::FILE, int (*)(std::FILE*)> file{
        std::fopen(record_path.c_str(), "we"), std::fclose};
    if (!file) {
        throw std::system_error(errno, std::generic_category(), record_path);
    }
    const nic::LineSink record = [&file](std::string_view line) {
        std::println(file.get(), "{}", line);
        if (std::fflush(file.get()) != 0) {
            throw std::system_error(errno, std::generic_category(), "record");
        }
    };
    const nic::UniqueFd stop = termination_signals();
    nic::UniqueFd listener = listen_at(socket);
    record(R"({"event":"listening"})");

    NoSchedule schedule;
    const nic::MachineFactory make = [&schedule](const nic::PowerOn& options,
                                                 nic::Observer& observer) {
        return nic::make_machine(nic::Profile::primary, options, observer, schedule);
    };
    nic::NicDevice device{make, record, monotonic_ns()};
    while (true) {
        device.advance(monotonic_ns());
        std::vector<pollfd> waiting{{.fd = stop.get(), .events = POLLIN, .revents = 0}};
        if (listener.valid()) {
            waiting.push_back({.fd = listener.get(), .events = POLLIN, .revents = 0});
        }
        waiting.append_range(device.waits());
        wait(waiting, device.wake_ns());
        if (waiting.front().revents != 0) {
            device.finish();
            ::unlink(socket.c_str());
            return;
        }
        for (const pollfd& entry : std::span{waiting}.subspan(1)) {
            if (entry.revents == 0) {
                continue;
            }
            if (entry.fd != listener.get()) {
                device.on_ready(entry.fd);
                continue;
            }
            device.connect(nic::UniqueFd{
                checked(::accept4(listener.get(), nullptr, nullptr, SOCK_CLOEXEC), "accept")});
            // No second connection is served yet, so none is accepted.
            listener = nic::UniqueFd{};
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    const std::span arguments{argv, static_cast<std::size_t>(argc)};
    if (arguments.size() != 3) {
        std::cerr << "usage: nic_device <socket> <record>\n";
        return EXIT_FAILURE;
    }
    try {
        run(arguments[1], arguments[2]);
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "nic_device: " << error.what() << "\n";
        return EXIT_FAILURE;
    }
}
