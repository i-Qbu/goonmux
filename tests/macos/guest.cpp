// SPDX-FileCopyrightText: 2026 goonmux contributors
// SPDX-License-Identifier: AGPL-3.0-only

#include "boot.hpp"
#include "goonmux.hpp"
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <thread>
#include <unistd.h>

namespace {
using namespace goonmux;
using namespace std::chrono_literals;
using std::runtime_error;

void require(bool ok, const string &message) {
    if (!ok)
        throw runtime_error(message);
}
string boot_id() {
    char uuid[128] = {};
    size_t n = sizeof uuid;
    if (sysctlbyname("kern.bootsessionuuid", uuid, &n, nullptr, 0) != 0)
        throw std::system_error(errno, std::generic_category(), "kern.bootsessionuuid");
    return uuid;
}
string checked(Args command) {
    auto r = run(command);
    if (r.status)
        throw runtime_error(command.front() + ": " + r.err);
    if (r.out.ends_with('\n'))
        r.out.pop_back();
    return r.out;
}
void wait_for(auto ready) {
    auto end = std::chrono::steady_clock::now() + 10s;
    while (!ready()) {
        if (std::chrono::steady_clock::now() > end)
            throw runtime_error("Guest did not reach the expected state");
        std::this_thread::sleep_for(75ms);
    }
}
string shape(const string &layout) {
    string s;
    for (auto c : layout)
        if (string("x{}[]").find(c) != string::npos)
            s += c;
    return s;
}
void verify(const Snapshot &s, const fs::path &root) {
    require(s.focus == 1 && s.windows.size() == 2, "Window order or focus mismatch");
    auto &w = s.windows[0];
    require(shape(w.layout) == "x{xx[xx]}" && w.focus == 1 && w.panes.size() == 3,
            "Layout or selected pane mismatch");
    require(w.panes[0].cwd == root && w.panes[1].cwd == root / "日本語" &&
                w.panes[2].cwd == root / "two words",
            "Working directory mismatch");
    require(s.windows[1].panes.size() == 1 &&
                s.windows[1].panes[0] == Pane{root / "observer", Ref{"observer", ""}},
            "Process binding mismatch");
}
int check() {
    const auto boot = boot_id();
    auto kit = executable_path().parent_path();
    auto root = home() / "Library/Application Support/goonmux-reboot-test";
    require(!fs::is_symlink(root), "Refusing redirected test directory");
    auto path = kit.string() + ":/usr/bin:/bin:/usr/sbin:/sbin";
    setenv("PATH", path.c_str(), 1);
    setenv("TERMINFO", "/usr/share/terminfo", 1);
    setenv("GOONMUX_HOME", root.c_str(), 1);
    setenv("SHELL", "/bin/sh", 1);
    unsetenv("TMUX");
    unsetenv("TMUX_PANE");
    unsetenv("TMUX_TMPDIR");
    unsetenv("ENV");
    root = state_root();
    Lock gate(root / "test.lock", true);
    require(gate.held(), "Test already running");
    auto run = reboot_test::run_directory(root, boot);
    require(setenv("GOONMUX_HOME", run.c_str(), 1) == 0, "Cannot select test directory");
    root = state_root();
    setenv("HOME", root.c_str(), 1);
    fs::current_path(root);
    auto state = root / "workspace.json";
    auto saved = read_file(root / "before.boot", true).value_or("");
    auto cli = (kit / "goonmux").string();
    Tmux adapter(root);
    auto tm = [&](Args args) {
        Args cmd{"tmux", "-L", goonmux::label(root), "-f", "/dev/null"};
        cmd.insert(cmd.end(), args.begin(), args.end());
        return checked(cmd);
    };
    auto processes = [&] { return tm({"list-panes", "-s", "-t", "=dev", "-F", "#{pane_pid}"}); };
    if (reboot_test::phase(boot, saved, adapter.live()) == reboot_test::Step::prepare) {
        require(!fs::exists(state) && !fs::exists(root / "processes.json"),
                "Test directory already contains state");
        for (auto dir : {"日本語", "two words", "observer"})
            fs::create_directory(root / dir);
        std::ostringstream cfg;
        cfg << R"({"version":1,"processes":{"observer":{"mode":"auto","read_only":true,"cwd":)"
            << std::quoted((root / "observer").string()) << R"(,"executable":)"
            << std::quoted(executable_path().string()) << R"(,"argv":["--record-start"]}}})";
        atomic_write(root / "processes.json", cfg.str());
        checked({cli, "prepare"});
        tm({"split-window", "-h", "-t", "dev:0.0", "-c", root / "日本語"});
        tm({"split-window", "-v", "-t", "dev:0.1", "-c", root / "two words"});
        tm({"select-pane", "-t", "dev:0.1"});
        tm({"new-window", "-t", "dev:", "-c", root / "observer"});
        auto socket = tm({"display-message", "-p", "-t", "dev:1.0", "#{socket_path},#{pid},0"});
        auto pane = tm({"display-message", "-p", "-t", "dev:1.0", "#{pane_id}"});
        setenv("TMUX", socket.c_str(), 1);
        setenv("TMUX_PANE", pane.c_str(), 1);
        checked({cli, "bind", "observer"});
        unsetenv("TMUX");
        unsetenv("TMUX_PANE");
        auto before = read_file(state, true).value();
        verify(decode(before), root);
        require(!fs::exists(root / "observer/starts"), "Unexpected launch before reboot");
        atomic_write(root / "before.json", before);
        atomic_write(root / "before.pids", processes());
        atomic_write(root / "before.boot", boot);
        std::cout << "SAVED. Restart macOS in the guest, then run this same program again.\n"
                  << "Evidence: " << root << "\n";
        return 0;
    }
    require(!fs::exists(root / "after.boot"), "Test already completed");
    require(read_file(state, true).value() == read_file(root / "before.json", true).value(),
            "Saved workspace changed across reboot");
    verify(decode(read_file(state, true).value()), root);
    checked({cli, "prepare"});
    wait_for([&] { return !read_file(root / "observer/starts").value_or("").empty(); });
    auto pids = processes();
    checked({cli, "prepare"});
    require(processes() == pids, "A live prepare replaced a process");
    require(read_file(root / "observer/starts", true).value() == boot + "\n",
            "Observer did not run exactly once on this boot");
    auto after = adapter.capture();
    verify(after, root);
    atomic_write(root / "after.json", encode(after));
    atomic_write(root / "after.pids", pids);
    atomic_write(root / "after.boot", boot);
    std::cout << "PASS: different macOS boots, 2 windows, 4 panes, layout, cwd, focus and one "
                 "observer start.\nEvidence: "
              << root << "\n";
    return 0;
}
} // namespace
int main(int argc, char **argv) {
    umask(0077);
    try {
        if (argc == 1)
            return check();
        if (argc == 2 && std::string(argv[1]) == "--record-start") {
            auto id = boot_id();
            std::ofstream out("starts", std::ios::app);
            out << id << '\n';
            out.close();
            return out.good() ? 0 : 1;
        }
        std::cout << "Run goonmux-check in the guest before and after restarting the guest.\n";
        return argc == 2 && std::string(argv[1]) == "--help" ? 0 : 2;
    } catch (const std::exception &e) {
        std::cerr << "goonmux-check: " << e.what() << "\n";
        return 1;
    }
}
