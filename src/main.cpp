// SPDX-FileCopyrightText: 2026 goonmux contributors
// SPDX-License-Identifier: AGPL-3.0-only

#include "goonmux.hpp"
#include <cstdlib>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using namespace goonmux;
constexpr auto usage =
    "Usage: goonmux [open|prepare|save|status|watch]\n"
    "       goonmux ssh [user@]host [--plain | --session NAME]\n"
    "       goonmux bind ID [--resume-id ID]\n"
    "       goonmux run | unbind\n"
    "The default action opens your workspace. Run ssh, bind, run and unbind inside a goonmux pane.\n"
    "SSH saves the destination before connecting. Run unbind to remove it.\n"
    "SSH tracks remote tmux by default. Use --plain for a login shell or --session to pin a name.\n"
    "\nCopyright (C) 2026 goonmux contributors\n"
    "You may redistribute goonmux under GNU AGPL version 3 only (AGPL-3.0-only).\n"
    "This program comes with no warranty.\n"
    "Source and license: https://github.com/i-Qbu/goonmux\n";

int main_cli(int argc, char **argv) {
    string action = argc == 1 ? "open" : argv[1];
    if (action == "--help" || action == "-h") {
        std::cout << usage;
        return 0;
    }
    optional<Ref> ref;
    if (action == "bind" || action == "ssh") {
        bool direct = action == "ssh";
        if (argc == 3)
            ref = Ref{argv[2], "", direct, direct ? new_track_id() : ""};
        else if (direct && argc == 4 && string(argv[3]) == "--plain")
            ref = Ref{argv[2], "", true};
        else if (argc == 5 && string(argv[3]) == (direct ? "--session" : "--resume-id") && *argv[4])
            ref = Ref{argv[2], argv[4], direct};
        else
            throw std::runtime_error(usage);
        check_ref(*ref);
        if (direct && (!isatty(0) || !isatty(1)))
            throw std::runtime_error("Interactive SSH requires a terminal");
    } else if (argc > 2 || !std::set<string>{"open", "prepare", "save", "status", "watch", "run",
                                             "unbind", "_pane"}
                                .contains(action)) {
        throw std::runtime_error(usage);
    }
    if (action == "open" && (getenv("TMUX") || !isatty(0)))
        throw std::runtime_error("Run open in a fresh terminal outside tmux");

    const auto root = state_root();
    if (setenv("GOONMUX_HOME", root.c_str(), 1) < 0)
        throw std::runtime_error("Cannot set GOONMUX_HOME");
    Tmux backend(root);
    Workspace workspace(root, backend);
    if (action == "watch") {
        workspace.watch();
        return 0;
    }
    if (action == "run")
        return workspace.run_pane(false);
    if (action == "ssh") {
        {
            Lock gate(root / "state.lock");
            if (!ref->track_id.empty()) {
                auto old = backend.current().second;
                if (old && !old->track_id.empty() && old->id == ref->id)
                    ref = old;
            }
            workspace.bind(ref);
        }
        return execute(*ref, resolve({}, *ref), false);
    }
    if (action == "_pane") {
        try {
            int status = workspace.run_pane(true);
            if (status && status != 130)
                std::cerr << "goonmux: process exited with status " << status << "\n";
        } catch (const std::exception &e) {
            std::cerr << "goonmux: process skipped: " << e.what() << "\n";
        }
        fs::path shell = getenv("SHELL") ? getenv("SHELL") : "/bin/sh";
        string login = "-" + shell.filename().string();
        execl(shell.c_str(), login.c_str(), nullptr);
        throw std::runtime_error("Cannot start login shell");
    }
    {
        Lock gate(root / "state.lock");
        if (action == "status") {
            auto state = root / "workspace.json";
            const bool live = backend.live();
            std::cout << std::boolalpha << "live: " << live
                      << " snapshot: " << fs::exists(state) << " " << state
                      << " socket: " << label(root) << "\n";
            return 0;
        }
        if (action == "save") {
            workspace.save();
            return 0;
        }
        if (action == "bind" || action == "unbind") {
            workspace.bind(ref);
            return 0;
        }
        workspace.ensure();
        if (action == "prepare")
            return 0;
        workspace.start_watcher();
    }
    backend.attach();
    return 0;
}
} // namespace
int main(int argc, char **argv) {
    umask(0077);
    try {
        return main_cli(argc, argv);
    } catch (const std::exception &e) {
        std::cerr << "goonmux: " << e.what() << '\n';
        return 1;
    }
}
