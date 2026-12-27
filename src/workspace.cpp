// SPDX-FileCopyrightText: 2026 goonmux contributors
// SPDX-License-Identifier: AGPL-3.0-only

#include "goonmux.hpp"
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <iostream>
#include <thread>
#include <unistd.h>

namespace goonmux {
using std::runtime_error;

void Workspace::validate(const Snapshot &s) const {
    if (s.windows.size() > 32 || s.focus >= s.windows.size())
        throw runtime_error("Invalid window count or focus");
    std::set<string> bound;
    for (auto &w : s.windows) {
        if (w.panes.size() > 16 || w.focus >= w.panes.size())
            throw runtime_error("Invalid pane count or focus");
        backend.validate_layout(w.layout, w.panes.size());
        for (auto &p : w.panes) {
            check_path(p.cwd);
            if (p.process) {
                check_ref(*p.process);
                if (!bound.insert(p.process->key()).second)
                    throw runtime_error("Process ID already bound to a pane");
            }
        }
    }
}
optional<Snapshot> Workspace::read(optional<string> &raw) const {
    raw = read_file(root / "workspace.json");
    if (!raw)
        return {};
    try {
        auto s = decode(*raw);
        validate(s);
        return s;
    } catch (const std::exception &e) {
        throw runtime_error(string("Invalid workspace.json: ") + e.what());
    }
}
void Workspace::save() {
    optional<string> raw;
    auto previous = read(raw);
    auto data = backend.capture();
    validate(data);
    if (data != backend.capture())
        throw runtime_error("Workspace changed during capture, retry");
    if (data == previous)
        return;
    auto next = encode(data);
    if (raw)
        atomic_write(root / "workspace.json.bak", *raw);
    atomic_write(root / "workspace.json", next);
}
void Workspace::ensure() {
    if (backend.live())
        return;
    optional<string> raw;
    auto data = read(raw);
    std::set<string> start;
    optional<Config> config;
    if (data)
        for (auto &w : data->windows)
            for (auto &p : w.panes) {
                if (!p.process)
                    continue;
                if (!p.process->direct_ssh) {
                    if (!config)
                        config = load_config(root);
                    if (resolve(*config, *p.process).mode == Mode::manual)
                        continue;
                }
                start.insert(p.process->key());
            }
    backend.create(data, start);
    if (!backend.live())
        throw runtime_error("Session exited during startup. Check the login shell");
}
void Workspace::bind(const optional<Ref> &ref) {
    if (ref && !ref->direct_ssh)
        resolve(load_config(root), *ref);
    const auto [pane, old] = backend.current();
    // Allow the user to upgrade an ordinary login to tracking for the same host.
    const bool upgrade = ref && !ref->track_id.empty() && old == Ref{ref->id, "", true};
    if (ref && ref->direct_ssh && old && old != ref && !upgrade)
        throw runtime_error("This pane is already registered. Run goonmux unbind first");
    optional<string> raw;
    read(raw);
    backend.bind(pane, ref);
    try {
        save();
    } catch (...) {
        backend.bind(pane, old);
        throw;
    }
    if (old && old != ref)
        forget_ssh(root, *old);
}

void Workspace::watch() {
    using namespace std::chrono_literals;
    // Release the watcher lock before releasing state.lock on shutdown.
    optional<Lock> watcher;
    for (;;) {
        {
            Lock gate(root / "state.lock");
            if (!watcher) {
                watcher.emplace(root / "watch.lock", true);
                if (!watcher->held())
                    return;
                watcher->record_pid();
            }
            if (!backend.live()) {
                watcher.reset();
                return;
            }
            try {
                save();
            } catch (const std::exception &e) {
                std::cerr << "save failed: " << e.what() << '\n';
            }
        }
        std::this_thread::sleep_for(30s);
    }
}
void Workspace::start_watcher() {
    auto executable = executable_path();
    int pid = fork();
    if (pid < 0)
        throw runtime_error("Could not start watcher");
    if (pid != 0)
        return;
    if (setsid() < 0)
        _exit(126);
    int input = open("/dev/null", O_RDONLY);
    int log = open((root / "watch.log").c_str(), O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW, 0600);
    if (input < 0 || log < 0 || dup2(input, 0) < 0 || dup2(log, 1) < 0 || dup2(log, 2) < 0)
        _exit(126);
    close(input);
    close(log);
    execl(executable.c_str(), executable.c_str(), "watch", nullptr);
    _exit(127);
}

// Interrupt a pending confirmation without closing its pane. Restore the
// previous disposition before starting a program or returning to the shell.
static bool confirm(const string &question) {
    struct sigaction handler{}, previous{};
    sigemptyset(&handler.sa_mask);
    handler.sa_handler = [](int) {};
    if (sigaction(SIGINT, &handler, &previous) < 0)
        throw runtime_error("Cannot handle interrupt");
    std::cout << question << " [y/N] " << std::flush;
    string answer;
    bool received = static_cast<bool>(std::getline(std::cin, answer));
    sigaction(SIGINT, &previous, nullptr);
    return received && (answer == "y" || answer == "Y" || answer == "yes");
}

int spawn_job(const Job &job, int output) {
    auto pid = fork();
    if (pid == 0) {
        signal(SIGINT, SIG_DFL);
        if (output >= 0 && dup2(output, STDOUT_FILENO) < 0)
            _exit(126);
        if (chdir(job.cwd.c_str()) < 0) {
            perror("goonmux: process cwd");
            _exit(126);
        }
        try {
            replace_process(job.command);
        } catch (const std::exception &e) {
            dprintf(2, "goonmux: %s\n", e.what());
            _exit(127);
        }
    }
    if (pid < 0)
        throw runtime_error("Cannot start process");
    return pid;
}

static int launch(const Ref &ref, const Job &job) {
    // Let the foreground child handle interrupts, including during authentication.
    struct InterruptGuard {
        using Handler = void (*)(int);
        Handler previous = signal(SIGINT, SIG_IGN);
        ~InterruptGuard() { signal(SIGINT, previous); }
    } guard;
    return job.track_tmux ? tracked_ssh(ref, job) : wait_child(spawn_job(job));
}

int execute(const Ref &ref, const Job &job, bool restoring) {
    if (restoring && job.mode == Mode::manual)
        return 0;
    bool ssh = !job.ssh_destination.empty();
    if (ssh && (!isatty(0) || !isatty(1)))
        throw runtime_error("Interactive SSH requires a terminal");
    string target = job.ssh_destination;
    if (ssh && !ref.resume.empty())
        target += " (tmux " + ref.resume + ")";
    bool auto_resume = restoring && ref.direct_ssh && job.track_tmux && has_ssh_record(ref, job);
    if ((!ref.direct_ssh && !job.read_only) ||
        (restoring && job.mode == Mode::confirm && !auto_resume)) {
        if (!isatty(0)) {
            std::cerr << "Skipping " << ref.id << ": confirmation requires a terminal\n";
            return 0;
        }
        std::cout << "goonmux: " << ref.id << " in " << job.cwd << " (" << job.command.front()
                  << ")\n";
        if (!job.read_only && !ssh)
            std::cout << "Previous result unknown. This may repeat a write.\n";
        if (!confirm(ssh ? "Connect to " + target + "?" : "Start this process?"))
            return 0;
    }
    for (;;) {
        int status = launch(ref, job);
        // OpenSSH reports both network and authentication errors as 255.
        // Never repeat a login without consent, or replay other registered jobs.
        if (!ssh || status != 255 || !confirm("SSH exited (255). Reconnect to " + target + "?"))
            return status;
    }
}

int Workspace::run_pane(bool restoring) {
    Ref ref;
    Job job;
    {
        // A staging pane waits for the creator's lock. Only a published
        // workspace can pass current(). Do not hold the lock during user input.
        Lock gate(root / "state.lock");
        auto binding = backend.current().second;
        if (!binding)
            throw runtime_error("No process registered for this pane");
        ref = *binding;
        job = resolve(ref.direct_ssh ? Config{} : load_config(root), ref);
    }
    return execute(ref, job, restoring);
}
} // namespace goonmux
