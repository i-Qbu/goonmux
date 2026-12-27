// SPDX-FileCopyrightText: 2026 goonmux contributors
// SPDX-License-Identifier: AGPL-3.0-only

// Run in two real terminal apps. Only this test's server sees the test job.
#include "goonmux.hpp"
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <poll.h>
#include <sstream>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using namespace goonmux;
using namespace std::chrono_literals;

void select_home(const fs::path &root) {
    if (fs::is_symlink(root) || setenv("GOONMUX_HOME", root.c_str(), 1) || state_root() != root)
        throw std::runtime_error("Cannot select the private terminal test directory");
}

void fixture(const fs::path &root) {
    Lock lock(root / "state.lock");
    std::ostringstream config;
    config << R"({"version":1,"processes":{"screen":{"cwd":)" << std::quoted(root.string())
           << R"(,"executable":)" << std::quoted(executable_path().string())
           << R"(,"argv":["--display"],"mode":"auto","read_only":true}}})";
    const auto file = root / "processes.json";
    auto current = read_file(file, true);
    if (current && *current != config.str())
        throw std::runtime_error("Unexpected terminal test config, leaving it untouched");
    if (!current)
        atomic_write(file, config.str());
    const auto state = root / "workspace.json";
    if (!read_file(state, true)) {
        Pane screen{root, Ref{"screen", ""}};
        atomic_write(state, encode({0, {{"b25d,80x24,0,0,0", 0, {screen}}}}));
    }
}

int display() {
    const auto root = state_root();
    const Args clients{"tmux", "-L", label(root), "-f", "/dev/null", "list-clients",
                       "-t", "=dev", "-F", "#{client_termname}"};
    string last;
    unsigned received = 0;
    auto deadline = std::chrono::steady_clock::now() + 5min;
    while (std::chrono::steady_clock::now() < deadline) {
        auto result = run(clients);
        if (result.status)
            throw std::runtime_error("Cannot list terminal test clients");
        winsize size{};
        if (ioctl(0, TIOCGWINSZ, &size) < 0)
            throw std::runtime_error("Cannot read pane size");
        std::ostringstream out;
        out << "goonmux  端末テスト\nPID " << getpid() << "  " << size.ws_col << 'x'
            << size.ws_row << "\nClients: " << std::count(result.out.begin(), result.out.end(), '\n')
            << "\n" << result.out << "\n日本語入力: " << received
            << "\n日本語 + Enter\nq + Enter to finish\n";
        if (last != out.str()) {
            last = out.str();
            std::cout << "\033[2J\033[H" << last << std::flush;
        }
        pollfd input{0, POLLIN, 0};
        int ready = poll(&input, 1, 1000);
        if (ready < 0 && errno != EINTR)
            throw std::runtime_error("Cannot read terminal");
        if (ready > 0) {
            string line;
            if (!std::getline(std::cin, line) || line == "q")
                break;
            if (line == "日本語")
                ++received;
        }
    }
    return 0;
}
} // namespace

int main(int argc, char **argv) {
    umask(0077);
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--display")
            return display();
        if (argc != 1 || !isatty(0) || getenv("TMUX"))
            throw std::runtime_error("Run make terminal-test outside tmux in each terminal app");
        auto build = executable_path().parent_path();
        auto root = build / "terminal-test-state";
        select_home(root);
        fixture(root);
        // The restored pane exits when the display ends. No user shell or login scripts.
        if (setenv("SHELL", "/usr/bin/true", 1) || unsetenv("TMUX_TMPDIR"))
            throw std::runtime_error("Cannot isolate terminal test");
        replace_process({build.parent_path() / "goonmux", "open"});
    } catch (const std::exception &e) {
        std::cerr << "terminal-test: " << e.what() << '\n';
        return 1;
    }
}
