// The device process of stage 0.
//
//   fixed_device <socket> <record>
//
// It listens on the socket and serves one connection after the other (VHU-08).
// It writes one JSON object per line to the record. SIGTERM ends it.

#include <poll.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "adapter/fixed_device.hpp"
#include "adapter/unique_fd.hpp"

namespace {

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

void run(const std::string& socket, const std::string& record_path) {
    const std::unique_ptr<std::FILE, int (*)(std::FILE*)> file{
        std::fopen(record_path.c_str(), "we"), std::fclose};
    if (!file) {
        throw std::system_error(errno, std::generic_category(), record_path);
    }
    const nic::Recorder record = [&file](std::string_view line) {
        std::println(file.get(), "{}", line);
        if (std::fflush(file.get()) != 0) {
            throw std::system_error(errno, std::generic_category(), "record");
        }
    };
    const nic::UniqueFd stop = termination_signals();
    const nic::UniqueFd listener = listen_at(socket);
    record(R"({"event":"listening"})");

    std::optional<nic::FixedDevice> device;
    while (true) {
        std::vector<pollfd> waiting{{.fd = stop.get(), .events = POLLIN, .revents = 0}};
        for (const int descriptor : device ? device->descriptors() : std::vector{listener.get()}) {
            waiting.push_back({.fd = descriptor, .events = POLLIN, .revents = 0});
        }
        if (::poll(waiting.data(), waiting.size(), -1) < 0 && errno != EINTR) {
            throw std::system_error(errno, std::generic_category(), "poll");
        }
        if (waiting.front().revents != 0) {
            ::unlink(socket.c_str());
            return;
        }
        // One at a time, because handling one may close the others.
        const auto ready =
            std::ranges::find_if(waiting, [](const pollfd& entry) { return entry.revents != 0; });
        if (ready == waiting.end()) {
            continue;
        }
        if (!device) {
            nic::UniqueFd connection{
                checked(::accept4(listener.get(), nullptr, nullptr, SOCK_CLOEXEC), "accept")};
            record(R"({"event":"connected"})");
            device.emplace(std::move(connection), record);
        } else if (!device->on_readable(ready->fd)) {
            device.reset();
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    const std::span arguments{argv, static_cast<std::size_t>(argc)};
    if (arguments.size() != 3) {
        std::cerr << "usage: fixed_device <socket> <record>\n";
        return EXIT_FAILURE;
    }
    try {
        run(arguments[1], arguments[2]);
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "fixed_device: " << error.what() << "\n";
        return EXIT_FAILURE;
    }
}
