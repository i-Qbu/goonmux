// SPDX-FileCopyrightText: 2026 goonmux contributors
// SPDX-License-Identifier: AGPL-3.0-only

#include "goonmux.hpp"
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <iostream>
#include <poll.h>
#include <source_location>
#include <sstream>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#ifdef __APPLE__
#include <util.h>
#else
#include <pty.h>
#endif

using namespace goonmux;
using namespace std::chrono_literals;
using std::runtime_error;

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x))                                                                                  \
            throw runtime_error(string(#x) + " at line " + std::to_string(__LINE__));              \
    } while (false)
static const string layout = "b25d,80x24,0,0,0";
static const string mixed = "be1c,80x24,0,0{39x24,0,0,0,40x24,40,0[40x12,40,0,1,40x11,40,13,2]}";
static const string v1 =
    R"({"version":1,"focus":0,"windows":[{"layout":"b25d,80x24,0,0,0","paths":["/"],"focus":0}]})";
static fs::path cli, self;
static void write_file(const fs::path &p, const string &s) {
    std::ofstream out(p);
    out << s;
    out.close();
    CHECK(out.good());
}
static string get(const fs::path &p) {
    std::ifstream in(p);
    if (!in)
        throw runtime_error("Missing " + p.string());
    return {std::istreambuf_iterator<char>(in), {}};
}
static void rejects(auto test) {
    try {
        test();
    } catch (const std::exception &) {
        return;
    }
    throw runtime_error("Expected rejection");
}
static void until(auto test, int seconds = 8,
                  std::source_location caller = std::source_location::current()) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!test()) {
        if (std::chrono::steady_clock::now() >= deadline)
            throw runtime_error("Timed out in " + string(caller.function_name()) + " at line " +
                                std::to_string(caller.line()));
        std::this_thread::sleep_for(40ms);
    }
}
struct Temp {
    fs::path root, state, backup;
    string oldpath = getenv("PATH");
    Temp() {
        char path[] = "/tmp/goonmux-test.XXXXXXXX";
        CHECK(mkdtemp(path));
        root = fs::canonical(path);
        state = root / "workspace.json";
        backup = root / "workspace.json.bak";
        setenv("GOONMUX_HOME", root.c_str(), 1);
        setenv("HOME", root.c_str(), 1);
        setenv("SHELL", "/bin/sh", 1);
        setenv("TERM", "xterm-256color", 1);
        for (auto key : {"TMUX", "TMUX_PANE", "ENV", "BASH_ENV"})
            unsetenv(key);
    }
    void fake_tmux() {
        fs::create_symlink(self, root / "tmux");
        setenv("PATH", (root.string() + ":" + oldpath).c_str(), 1);
    }
    ~Temp() {
        setenv("PATH", oldpath.c_str(), 1);
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

struct Fixture : Tmux {
    bool alive = false;
    Snapshot data = decode(v1);
    int captures = 0, creates = 0;
    bool race = false;
    std::set<string> started;
    explicit Fixture(const fs::path &r) : Tmux(r) {}
    bool live() override { return alive; }
    Snapshot capture() override {
        auto copy = data;
        if (race && ++captures % 2 == 0)
            copy.windows.at(0).panes.at(0).cwd = "/changed";
        return copy;
    }
    void create(const optional<Snapshot> &saved, const std::set<string> &start) override {
        if (saved)
            data = *saved;
        started = start;
        ++creates;
        alive = true;
    }
};
static Snapshot single(const string &path, optional<Ref> ref = {}) {
    return {0, {{layout, 0, {{path, ref}}}}};
}

static void persistence() {
    Temp t;
    CHECK(label("/tmp/example") == "goonmux-f33aa9244af53b88");
    Fixture b(t.root);
    Workspace w(t.root, b);
    write_file(t.state, v1);
    w.ensure();
    CHECK(b.data == single("/"));
    b.data = single("/日本語 a");
    w.save();
    CHECK(get(t.backup) == v1);
    CHECK(decode(get(t.state)) == b.data);
    struct stat st{};
    for (auto p : {t.state, t.backup}) {
        CHECK(stat(p.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    }
    w.save();
    CHECK(get(t.backup) == v1);
    auto old = get(t.state);
    b.race = true;
    rejects([&] { w.save(); });
    CHECK(get(t.state) == old);
    b.race = false;
    // The last pane may exit between list-windows and list-panes.
    struct ClosedPane : Tmux {
        using Tmux::Tmux;
        string tm(Args args) override {
            if (args.front() == "list-windows")
                return "@7 1 " + layout;
            throw runtime_error("tmux list-panes: no current target");
        }
    } closed(t.root);
    rejects([&] { Workspace(t.root, closed).save(); });
    CHECK(get(t.state) == old && get(t.backup) == v1);
    for (string bad : {"{", "null", "{\"version\":2}", "{\"focus\":0,\"focus\":0}"}) {
        write_file(t.state, bad);
        rejects([&] { w.save(); });
        CHECK(get(t.state) == bad);
        CHECK(get(t.backup) == v1);
        w.ensure();
        CHECK(b.creates == 1);
        b.alive = false;
        rejects([&] { w.ensure(); });
        CHECK(b.creates == 1);
        b.alive = true;
    }
}
static void invalid() {
    Temp t;
    Fixture b(t.root);
    Workspace w(t.root, b);
    for (auto [from, to] : std::vector<std::pair<string, string>>{{"b25d", "dead"},
                                                                  {"[\"/\"]", "[\"/\",\"/\"]"},
                                                                  {"[\"/\"]", "[\"/foo\\nbar\"]"},
                                                                  {"\"/\"", "\"relative\""},
                                                                  {"0,", "true,"},
                                                                  {"0,", "0,\"focus\":0,"},
                                                                  {"0,", "1,"}}) {
        auto bad = v1;
        bad.replace(bad.find(from), from.size(), to);
        write_file(t.state, bad);
        rejects([&] { w.ensure(); });
        CHECK(b.creates == 0);
    }
    b.validate_layout(mixed, 3);
    for (Ref ref : std::vector<Ref>{{"bad id", ""}, {"ok", "--last"}, {"log", "x;touch"}})
        rejects([&] { check_ref(ref); });
    chmod(t.root.c_str(), 0755);
    rejects([] { state_root(); });
}
static void failed_save() {
    Temp t;
    auto target = t.root / "as-directory";
    fs::create_directory(target);
    rejects([&] { atomic_write(target, "payload"); });
    CHECK(fs::is_directory(target));
    for (const auto &entry : fs::directory_iterator(t.root))
        CHECK(entry.path() == target);
}
static void order_and_focus() {
    Temp t;
    struct Reordered : Tmux {
        using Tmux::Tmux;
        string tm(Args a) override {
            if (a.front() == "list-windows")
                return "@7 1 " + mixed;
            return "%2\t0\t\tlogs:task-7\t/bottom\t.\n"
                   "%0\t0\t\t\t/left\t.\n"
                   "%1\t1\t\t\t/top\t.";
        }
    } b(t.root);
    Snapshot expected{
        0, {{mixed, 1, {{"/left", {}}, {"/top", {}}, {"/bottom", Ref{"logs", "task-7"}}}}}};
    CHECK(b.capture() == expected);
    CHECK(decode(encode(expected)) == expected);
}
static void rollback() {
    Temp t;
    struct Failing : Tmux {
        using Tmux::Tmux;
        string owned;
        Args targets;
        string tm(Args a) override {
            auto value = [&](string key) { return *(std::find(a.begin(), a.end(), key) + 1); };
            if (a.front() == "new-session") {
                owned = value("-s");
                return "@7 %8";
            }
            if (a.front() == "split-window") {
                targets.push_back(value("-t"));
                if (targets.size() == 2)
                    throw runtime_error("split failure");
                return "%11";
            }
            if (a.front() == "kill-session" && value("-t") == "=" + owned)
                owned.clear();
            return "";
        }
    } b(t.root);
    Snapshot data{0, {{mixed, 2, {{"/", {}}, {"/", {}}, {"/", {}}}}}};
    rejects([&] { b.create(data, {}); });
    CHECK(b.owned.empty());
    CHECK(b.targets == Args({"%8", "%11"}));
}
static void missing() {
    Temp t;
    struct Missing : Tmux {
        using Tmux::Tmux;
        string path = home(), missing;
        string tm(Args a) override {
            if (a.front() == "new-session")
                return "@0 %0";
            if (a.front() == "set-option")
                missing = a.back();
            if (a.front() == "list-windows")
                return "@0 1 " + layout;
            if (a.front() == "list-panes")
                return "%0\t1\t" + missing + "\t\t" + path + "\t.";
            return "";
        }
    } b(t.root);
    auto saved = single(t.root / "missing 日本語");
    b.create(saved, {});
    CHECK(b.capture() == saved);
    b.path = "/";
    CHECK(b.capture() == single("/"));
    b.path = home();
    CHECK(b.capture() == single(home()));
}

// Test-only replacements for external processes. No SSH or AI service is contacted.
static int fake_tmux(const Args &a) {
    auto root = fs::path(getenv("GOONMUX_HOME"));
    auto cmd = a.at(5);
    if (fs::exists(root / "probe")) {
        if (cmd == "has-session") {
            std::cerr << get(root / "probe");
            return fs::exists(root / "misleading-status") ? 0 : 1;
        }
        write_file(root / "unexpected-command", cmd);
        return 2;
    }
    if (fs::exists(root / "deny")) {
        if (cmd == "has-session") {
            std::cerr << "no server running on /test/socket\n";
            return 1;
        }
        std::cerr << "error creating socket (Operation not permitted)\n";
        return 0;
    }
    auto binding = root / "binding";
    auto value = fs::exists(binding) ? get(binding) : "";
    if (cmd == "has-session")
        return 0;
    if (cmd == "display-message")
        std::cout << "/test/socket\tdev\t" << value << "\n";
    else if (cmd == "set-option")
        write_file(binding, a.back());
    else if (cmd == "list-windows")
        std::cout << "@0 1 " << layout << "\n";
    else if (cmd == "list-panes")
        std::cout << "%0\t1\t\t" << value << "\t" << get(root / "cwd") << "\t.\n";
    else
        return 2;
    return 0;
}
static void startup() {
    Temp t;
    t.fake_tmux();
    write_file(t.root / "deny", "");
    auto r = run({cli, "prepare"});
    CHECK(r.status != 0 && r.err.find("Operation not permitted") != string::npos);
    CHECK(!fs::exists(t.state));
}
static void probe_errors() {
    Temp t;
    t.fake_tmux();
    for (const auto &reason : {"Operation not permitted", "Permission denied", "Input/output error"}) {
        write_file(t.root / "probe", "error connecting to /test/socket (" + string(reason) + ")\n");
        for (const auto &action : {"status", "prepare"}) {
            auto r = run({cli, action});
            CHECK(r.status != 0 && r.out.empty() && r.err.find(reason) != string::npos);
            CHECK(!fs::exists(t.root / "unexpected-command") && !fs::exists(t.state));
        }
    }
    write_file(t.root / "misleading-status", "");
    auto misleading = run({cli, "status"});
    CHECK(misleading.status != 0 && misleading.out.empty() &&
          misleading.err.find("Input/output error") != string::npos);
    fs::remove(t.root / "misleading-status");
    write_file(t.root / "probe", "");
    auto unknown = run({cli, "prepare"});
    CHECK(unknown.status != 0 && unknown.err.find("exit status 1") != string::npos);
    CHECK(!fs::exists(t.root / "unexpected-command"));
    for (const auto &message : {"no server running on /test/socket\n",
                                "error connecting to /test/socket (No such file or directory)\n",
                                "can't find session: dev\n", "can't find session: =dev\n"}) {
        write_file(t.root / "probe", message);
        auto r = run({cli, "status"});
        CHECK(r.status == 0 && r.out.starts_with("live: false") && r.err.empty());
    }
}
struct Pty {
    int master = -1;
    pid_t child = -1;
    string output;
    explicit Pty(const Args &command) {
        winsize size{32, 100, 0, 0};
        child = forkpty(&master, nullptr, nullptr, &size);
        CHECK(child >= 0);
        if (child == 0) {
            if (chdir(getenv("GOONMUX_HOME")) < 0)
                _exit(126);
            try {
                replace_process(command);
            } catch (...) {
                _exit(127);
            }
        }
        fcntl(master, F_SETFD, FD_CLOEXEC);
    }
    void send(const string &input) {
        CHECK(write(master, input.data(), input.size()) == (ssize_t)input.size());
    }
    void drain() {
        pollfd fd{master, POLLIN, 0};
        if (poll(&fd, 1, 0) > 0) {
            char buf[8192];
            auto n = read(master, buf, sizeof buf);
            if (n > 0)
                output.append(buf, n);
        }
    }
    void expect(const string &text) {
        until([&] {
            drain();
            return output.find(text) != string::npos;
        });
    }
    int finish(int expected = 0) {
        int status;
        until([&] {
            drain();
            return waitpid(child, &status, WNOHANG) == child;
        });
        child = -1;
        int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        if (code != expected)
            std::cerr << "PTY status " << status << " output " << output << std::endl;
        return code;
    }
    ~Pty() {
        close(master);
        if (child > 0) {
            kill(child, SIGKILL);
            waitpid(child, nullptr, 0);
        }
    }
};

static void config(const Temp &t, const string &args, const string &options = "",
                   string program = "") {
    if (program.empty())
        program = self;
    write_file(t.root / "processes.json", R"({"version":1,"processes":{"logs":{"cwd":")" +
                                              t.root.string() + R"(","executable":")" + program +
                                              R"(","argv":)" + args + options + "}}}");
}
static void policy() {
    Temp t;
    Ref ref{"logs", "task-7"};
    auto p = t.root / "processes.json";
    config(t, R"(["resume","{resume_id}"])");
    auto job = resolve(load_config(t.root), ref);
    CHECK(job.mode == Mode::manual && !job.read_only);
    rejects([&] { resolve(load_config(t.root), {"logs", ""}); });
    rejects([&] { resolve(load_config(t.root), {"unknown", ""}); });
    for (auto fields :
         {R"(,"mode":"all")", R"(,"read_only":1)", R"(,"mode":"auto","mode":"manual")"}) {
        config(t, "[]", fields);
        rejects([&] { load_config(t.root); });
    }
    config(t, "[]", "", "relative");
    rejects([&] { load_config(t.root); });
    config(t, "[]");
    chmod(p.c_str(), 0644);
    rejects([&] { load_config(t.root); });
    chmod(p.c_str(), 0600);
    fs::rename(p, t.root / "other");
    fs::create_symlink(t.root / "other", p);
    rejects([&] { load_config(t.root); });
}
static void ssh_profile() {
    Temp t;
    auto profile = [&](string fields) {
        write_file(t.root / "processes.json",
                   R"({"version":1,"processes":{"lab":{"cwd":"/",)" + fields + "}}}");
        return load_config(t.root);
    };
    auto jobs = profile(R"("ssh":"me@lab-1","mode":"confirm","ssh_config":"/local/config")");
    auto shell = resolve(jobs, {"lab", ""});
    CHECK(shell.mode == Mode::confirm && !shell.read_only);
    CHECK(shell.command ==
          Args({"/usr/bin/ssh", "-t", "-o", "ServerAliveInterval=15", "-o", "ServerAliveCountMax=3",
                "-F", "/local/config", "--", "me@lab-1"}));
    auto attach = resolve(jobs, {"lab", "dev-1"});
    auto expected = shell.command;
    expected.insert(expected.end(), {"tmux", "attach-session", "-t", "'=dev-1'"});
    CHECK(attach.command == expected);
    rejects([&] { resolve(jobs, {"lab", "dev.window"}); });
    rejects([&] { resolve(jobs, {"lab", "dev;exit"}); });
    auto plain = resolve(profile(R"("ssh":"127.0.0.1")"), {"lab", ""});
    CHECK(plain.mode == Mode::manual && plain.command.back() == "127.0.0.1");
    CHECK(std::find(plain.command.begin(), plain.command.end(), "-F") == plain.command.end());
    for (auto fields : {R"("ssh":"")", R"("ssh":"-oProxyCommand=echo")", R"("ssh":"x@y@z")",
                        R"("ssh":"me@-bad")", R"("ssh":"lab;exit")", R"("ssh":"user:pw@host")",
                        R"("ssh":"a b")", R"("ssh":"lab","ssh_config":"relative")",
                        R"("ssh":"lab","executable":"/bin/echo","argv":[])",
                        R"("ssh_config":"/x","executable":"/bin/echo","argv":[])"})
        rejects([&] { profile(fields); });
}
static void process_restore() {
    Temp t;
    Fixture b(t.root);
    Workspace w(t.root, b);
    config(t, R"(["resume","{resume_id}"])");
    b.data = single("/", Ref{"logs", "task-7"});
    w.save();
    auto raw = get(t.state);
    CHECK(raw.find("argv") == string::npos && raw.find(self) == string::npos);
    w.ensure();
    CHECK(b.started.empty());
    config(t, R"(["resume","{resume_id}"])", R"(,"mode":"confirm")");
    b.alive = false;
    w.ensure();
    CHECK(b.started == std::set<string>{"logs"});
    write_file(t.root / "processes.json", R"({"version":1,"processes":{}})");
    w.ensure();
    CHECK(b.creates == 2);
    b.alive = false;
    rejects([&] { w.ensure(); });
    CHECK(b.creates == 2);
    b.data.windows.push_back(b.data.windows[0]);
    rejects([&] { w.save(); });
    CHECK(get(t.state) == raw);
}
static void pane_env(Temp &t) {
    t.fake_tmux();
    write_file(t.root / "cwd", "/");
    setenv("TMUX", "/test/socket,100,0", 1);
    setenv("TMUX_PANE", "%0", 1);
}
// OpenSSH writes the selected destination locally and immediately encounters EOF.
// -F excludes personal settings and ProxyCommand never opens a network socket.
static void offline_ssh(const Temp &t, string options) {
    auto cfg = t.root / "client.conf";
    write_file(cfg, "Host *\n  ProxyCommand /bin/sh -c 'echo %r@%h >> " + t.root.string() +
                        "/attempts'\n  IdentityAgent none\n  BatchMode yes\n");
    write_file(
        t.root / "processes.json",
        R"({"version":1,"processes":{"remote":{"cwd":"/","ssh":"me@lab.invalid","ssh_config":")" +
            cfg.string() + "\"" + options + "}}}");
}
static void ssh_retry() {
    Temp t;
    pane_env(t);
    offline_ssh(t, R"(,"mode":"confirm")");
    auto attempts = t.root / "attempts";
    CHECK(run({cli, "bind", "remote", "--resume-id", "dev"}).status == 0);
    CHECK(get(t.state).find("lab.invalid") == string::npos);
    CHECK(get(t.state).find("client.conf") == string::npos);
    CHECK(run({cli, "run"}).status != 0 && !fs::exists(attempts));
    Pty p({cli, "_pane"});
    p.expect("[y/N]");
    CHECK(p.output.find("me@lab.invalid") != string::npos && p.output.find("dev") != string::npos);
    CHECK(!fs::exists(attempts));
    p.send("y\n");
    p.expect("Reconnect");
    CHECK(get(attempts) == "me@lab.invalid\n");
    CHECK(Lock(t.root / "state.lock", true).held());
    p.output.clear();
    p.send("y\n");
    p.expect("Reconnect");
    CHECK(get(attempts) == "me@lab.invalid\nme@lab.invalid\n");
    p.send("\n");
    p.send("exit 0\n");
    CHECK(p.finish() == 0);
    CHECK(get(attempts) == "me@lab.invalid\nme@lab.invalid\n");
}
static void ssh_auto_cancel() {
    Temp t;
    pane_env(t);
    offline_ssh(t, R"(,"mode":"auto","read_only":true)");
    CHECK(run({cli, "bind", "remote"}).status == 0);
    Pty p({cli, "_pane"});
    p.expect("Reconnect");
    p.send("\x03");
    p.send("exit 0\n");
    CHECK(p.finish() == 0);
    CHECK(get(t.root / "attempts") == "me@lab.invalid\n");
}
static string ssh_snapshot(const string &binding) {
    return R"({"version":3,"focus":0,"windows":[{"layout":"b25d,80x24,0,0,0","paths":["/"],"focus":0,"processes":[)" +
           binding + "]}]}";
}
static const string track_id = "abcd0123abcd0123abcd0123abcd0123";
static Ref tracked_ref(string id = track_id) {
    auto data = ssh_snapshot(R"({"ssh":"alice@lab","track_id":")" + id + "\"}");
    data[data.find('3')] = '4';
    return decode(data).windows.at(0).panes.at(0).process.value();
}
static void tracked_bindings() {
    Temp t;
    pane_env(t);
    auto ref = tracked_ref();
    Tmux b(t.root);
    Workspace w(t.root, b);
    w.bind(ref);
    CHECK(b.current().second == ref);
    auto saved = decode(get(t.state));
    CHECK(saved == single("/", ref));
    saved.windows.push_back(single("/", tracked_ref(string(32, 'a'))).windows.front());
    write_file(t.state, encode(saved));
    Fixture f(t.root);
    Workspace(t.root, f).ensure();
    CHECK(f.started.size() == 2 && f.data == saved);
    for (string bad : {"", "../file", "x", "abcd0123abcd0123abcd0123abcd012Z"})
        rejects([&] { tracked_ref(bad); });
    // A copied snapshot alone cannot authorize an unattended SSH login.
    Pty p({cli, "_pane"});
    p.expect("[y/N]");
    p.send("n\nexit 0\n");
    CHECK(p.finish() == 0);
    auto record = t.root / ("ssh-" + track_id + ".session");
    auto job = resolve({}, ref);
    write_file(record, label("elsewhere") + "\n123-456-789-$2");
    CHECK(!has_ssh_record(ref, job));
    write_file(record, label("alice@lab") + "\n123-456-789-$2';exit");
    CHECK(!has_ssh_record(ref, job));
    write_file(record, label("alice@lab") + "\n123-456-789-$2");
    CHECK(has_ssh_record(ref, job));
    CHECK(run({cli, "unbind"}).status == 0);
    CHECK(!fs::exists(record));
}
static void tracked_profile() {
    Temp t;
    offline_ssh(t, R"(,"track_tmux":true,"mode":"auto","read_only":true)");
    auto jobs = load_config(t.root);
    CHECK(resolve(jobs, {"remote", ""}).mode == Mode::automatic);
    rejects([&] { resolve(jobs, {"remote", "pinned"}); });
    config(t, "[]", R"(,"track_tmux":true)");
    rejects([&] { load_config(t.root); });
}
static void ssh_direct() {
    Temp t;
    pane_env(t);
    auto saved = decode(ssh_snapshot(R"({"ssh":"alice@lab","resume_id":"dev"})"));
    auto ref = saved.windows.at(0).panes.at(0).process.value();
    auto job = resolve({}, ref);
    CHECK(job.mode == Mode::confirm && job.command.back() == "'=dev'");
    CHECK(job.ssh_destination == "alice@lab");
    Tmux b(t.root);
    Workspace w(t.root, b);
    w.bind(ref);
    CHECK(decode(get(t.state)) == saved && b.current().second == ref);
    CHECK(!fs::exists(t.root / "processes.json"));
    Pty p({cli, "_pane"});
    p.expect("[y/N]");
    CHECK(p.output.find("alice@lab") != string::npos && p.output.find("dev") != string::npos);
    p.send("n\nexit 0\n");
    CHECK(p.finish() == 0);
    CHECK(run({cli, "unbind"}).status == 0 && decode(get(t.state)) == single("/"));
    auto shell = decode(ssh_snapshot(R"({"ssh":"lab"})"));
    CHECK(resolve({}, *shell.windows[0].panes[0].process).command.back() == "lab");
    for (auto bad : {R"({"ssh":"-F"})", R"({"ssh":"lab","id":"review"})",
                     R"({"ssh":"me@lab","resume_id":"x.y"})", R"({"ssh":"x;echo"})",
                     R"({"ssh":"lab","mode":"auto"})", R"({"ssh":"lab","ssh_config":"/x"})"})
        rejects([&] { decode(ssh_snapshot(bad)); });
    auto old = ssh_snapshot(R"({"ssh":"lab"})");
    old[old.find('3')] = '2';
    rejects([&] { decode(old); });
}
static void ssh_cli() {
    Temp t;
    pane_env(t);
    auto cmd = Args{cli, "ssh", "user@lab", "--session", "dev"};
    auto result = run(cmd);
    CHECK(result.status != 0 && result.err.find("terminal") != string::npos);
    CHECK(!fs::exists(t.state));
    // A different binding must survive a direct ssh command, even with a tty.
    write_file(t.root / "binding", "review");
    Pty p(cmd);
    p.expect("unbind");
    CHECK(p.finish(1) == 1);
    CHECK(get(t.root / "binding") == "review" && !fs::exists(t.state));
}
static void ssh_isolation() {
    Temp t;
    pane_env(t);
    config(t, R"(["-c","exit 255"])", R"(,"read_only":true)", "/bin/sh");
    // A host alias can equal a configured ID. It must never auto-start the manual job.
    Fixture b(t.root);
    Workspace w(t.root, b);
    b.data = single("/", Ref{"logs", ""});
    b.data.windows.push_back(single("/", Ref{"logs", "work", true}).windows.front());
    w.save();
    CHECK(decode(get(t.state)) == b.data);
    w.ensure();
    CHECK(b.started.size() == 1 && !b.started.contains("logs"));
    // Exit 255 on an ordinary command is not a reason to prompt or replay it.
    write_file(t.root / "binding", "logs");
    Pty p({cli, "run"});
    CHECK(p.finish(255) == 255 && p.output.find("Reconnect") == string::npos);
}
static void binding() {
    Temp t;
    pane_env(t);
    config(t, R"json(["double","a b","日本語",";","#(test)"])json", R"(,"read_only":true)");
    setenv("TMUX", "/wrong/socket,100,0", 1);
    CHECK(run({cli, "bind", "logs"}).status != 0);
    CHECK(!fs::exists(t.state));
    setenv("TMUX", "/test/socket,100,0", 1);
    CHECK(run({cli, "bind", "logs"}).status == 0);
    CHECK(decode(get(t.state)) == single("/", Ref{"logs", ""}));
    CHECK(!fs::exists(t.root / "runs"));
    CHECK(run({cli, "run"}).status == 0);
    CHECK(get(t.root / "runs") == "a b|日本語|;|#(test)|\n");
    CHECK(run({cli, "unbind"}).status == 0);
    CHECK(decode(get(t.state)) == single("/"));
    CHECK(run({cli, "run"}).status != 0);
}
static void prompt() {
    Temp t;
    pane_env(t);
    write_file(t.root / "binding", "logs:task-7");
    auto runs = t.root / "runs";
    for (auto mode : {"confirm", "auto"}) {
        bool remote = string(mode) == "auto";
        config(t,
               remote ? R"(["double","-t","lab","tmux","attach-session","-t","{resume_id}"])"
                      : R"(["double","resume","{resume_id}"])",
               string(",\"mode\":\"") + mode + "\"");
        CHECK(run({cli, "run"}).status == 0 && !fs::exists(runs));
        for (auto answer : {"n", "y"}) {
            Pty child({cli, "_pane"});
            child.expect("[y/N]");
            child.send(string(answer) + "\n");
            child.send("exit 0\n");
            CHECK(child.finish() == 0);
            if (string(answer) == "n")
                CHECK(!fs::exists(runs));
        }
        CHECK(get(runs) ==
              (remote ? "-t|lab|tmux|attach-session|-t|task-7|\n" : "resume|task-7|\n"));
        fs::remove(runs);
    }
}
static void cancel_prompt() {
    Temp t;
    pane_env(t);
    write_file(t.root / "binding", "logs");
    config(t, R"(["double","cancel"])", R"(,"mode":"confirm","read_only":true)");
    Pty child({cli, "_pane"});
    child.expect("[y/N]");
    child.send("\x03");
    child.send("exit 0\n");
    CHECK(child.finish() == 0);
    CHECK(!fs::exists(t.root / "runs"));
}
static void missing_job_directory() {
    Temp t;
    pane_env(t);
    write_file(t.root / "binding", "logs");
    config(t, R"(["double","wrong-cwd"])", R"(,"mode":"auto","read_only":true)");
    auto file = t.root / "processes.json";
    auto raw = get(file);
    raw.insert(raw.find(t.root.string()) + t.root.string().size(), "/missing");
    write_file(file, raw);
    Pty child({cli, "_pane"});
    child.expect("process cwd");
    child.send("exit 0\n");
    CHECK(child.finish() == 0);
    CHECK(!fs::exists(t.root / "runs"));
}
static void log_monitor() {
    Temp t;
    pane_env(t);
    write_file(t.root / "binding", "logs");
    config(t, R"(["-f","app.log"])", R"(,"mode":"auto","read_only":true)",
           fs::exists("/usr/bin/tail") ? "/usr/bin/tail" : "/bin/tail");
    write_file(t.root / "app.log", "first line\n");
    Pty child({cli, "_pane"});
    child.expect("first line");
    std::ofstream(t.root / "app.log", std::ios::app) << "second line\n";
    child.expect("second line");
    child.send("\x03");
    child.send("exit 0\n");
    CHECK(child.finish() == 0);
    CHECK(get(t.root / "app.log") == "first line\nsecond line\n");
}
static void timed() {
    Temp t;
    t.fake_tmux();
    write_file(t.root / "cwd", "/");
    Pty watcher({cli, "watch"});
    until([&] { return fs::exists(t.state); });
    auto start = std::chrono::steady_clock::now();
    CHECK(decode(get(t.state)) == single("/"));
    write_file(t.root / "cwd", "/tmp");
    Pty other({cli, "watch"});
    CHECK(other.finish() == 0);
    CHECK(get(t.root / "watch.lock") == std::to_string(watcher.child));
    until([&] { return decode(get(t.state)) == single("/tmp"); }, 40);
    CHECK(std::chrono::steady_clock::now() - start >= 29s);
    CHECK(decode(get(t.backup)) == single("/"));
    write_file(t.state, "{");
    until(
        [&] {
            watcher.drain();
            return watcher.output.find("save failed") != string::npos;
        },
        40);
    CHECK(get(t.state) == "{");
    CHECK(decode(get(t.backup)) == single("/"));
}

struct Live : Temp {
    Args prefix{"tmux", "-L", label(root), "-f", "/dev/null"};
    string tm(Args a, bool check = true) {
        auto cmd = prefix;
        cmd.insert(cmd.end(), a.begin(), a.end());
        auto result = run(cmd);
        if (check && result.status)
            throw runtime_error(result.err);
        if (!result.out.empty() && result.out.back() == '\n')
            result.out.pop_back();
        return result.out;
    }
    void action(string name) {
        auto result = run({cli, name});
        if (result.status)
            throw runtime_error(result.err);
    }
    void stop() { tm({"kill-server"}, false); }
    ~Live() {
        try {
            stop();
        } catch (...) {
        }
    }
    string panes(string field) { return tm({"list-panes", "-s", "-t", "=dev", "-F", field}); }
    void connected(Pty &p) {
        until([&] {
            p.drain();
            if (p.output.find("goonmux:") != string::npos)
                throw runtime_error(p.output);
            auto clients = tm({"list-clients", "-t", "=dev", "-F", "#{client_pid}"}, false);
            return ("\n" + clients + "\n").find("\n" + std::to_string(p.child) + "\n") !=
                   string::npos;
        });
    }
};

static string shape(const string &layout) {
    string s;
    for (char c : layout)
        // One 'x' per cell. Keep leaf positions as well as split directions.
        if (c == 'x' || c == '{' || c == '}' || c == '[' || c == ']')
            s += c;
    return s;
}
static void recreate() {
    Live t;
    t.action("prepare");
    Args paths;
    for (auto name : {"first dir", "日本語", "third", "last"}) {
        fs::create_directory(t.root / name);
        paths.push_back(t.root / name);
    }
    t.tm({"new-window", "-d", "-c", paths[0]});
    t.tm({"split-window", "-h", "-t", "dev:1", "-c", paths[1]});
    t.tm({"split-window", "-v", "-t", "dev:1.1", "-c", paths[2]});
    t.tm({"new-window", "-d", "-c", paths[3]});
    t.tm({"kill-window", "-t", "dev:0"});
    t.tm({"select-window", "-t", "dev:1"});
    t.tm({"select-pane", "-t", "dev:1.1"});
    t.tm({"select-window", "-t", "dev:2"});
    auto expected = paths[0] + "\n" + paths[1] + "\n" + paths[2] + "\n" + paths[3];
    auto ready = [&] { return t.panes("#{pane_current_path}") == expected; };
    until(ready);
    auto pids = t.panes("#{pane_pid}");
    t.action("save");
    auto before = decode(get(t.state));
    CHECK(before.focus == 1 && before.windows.at(0).focus == 1);
    CHECK(shape(before.windows.at(0).layout) == "x{xx[xx]}");
    t.stop();
    t.action("prepare");
    until(ready);
    std::istringstream now(t.panes("#{pane_pid}"));
    for (string pid; now >> pid;)
        CHECK(("\n" + pids + "\n").find("\n" + pid + "\n") == string::npos);
    t.action("save");
    auto after = decode(get(t.state));
    for (auto data : {&before, &after})
        for (auto &w : data->windows)
            w.layout = shape(w.layout);
    CHECK(before == after);
}
static void safeguard() {
    Live t;
    auto data = single(t.root / "missing 日本語");
    write_file(t.state, encode(data));
    t.action("prepare");
    until([&] { return t.panes("#{pane_current_path}") == t.root.string(); });
    t.action("save");
    CHECK(decode(get(t.state)).windows.at(0).panes == data.windows.at(0).panes);
    write_file(t.state, "{");
    CHECK(run({cli, "save"}).status != 0 && get(t.state) == "{");
}
static void live_process() {
    Live t;
    config(t, R"(["double","resume","{resume_id}"])", R"(,"mode":"auto","read_only":true)");
    t.action("prepare");
    auto socket = t.tm({"display-message", "-p", "-t", "dev:0.0", "#{socket_path},#{pid},0"});
    setenv("TMUX", socket.c_str(), 1);
    setenv("TMUX_PANE", "%0", 1);
    auto r = run({cli, "bind", "logs", "--resume-id", "task-7"});
    unsetenv("TMUX");
    unsetenv("TMUX_PANE");
    if (r.status)
        throw runtime_error(r.err);
    t.action("prepare");
    CHECK(!fs::exists(t.root / "runs"));
    t.stop();
    t.action("prepare");
    until([&] { return fs::exists(t.root / "runs") && !get(t.root / "runs").empty(); });
    auto pid = t.panes("#{pane_pid}");
    t.action("prepare");
    CHECK(pid == t.panes("#{pane_pid}"));
    CHECK(get(t.root / "runs") == "resume|task-7|\n");
    t.action("save");
    CHECK(decode(get(t.state)).windows.at(0).panes.at(0).process ==
          optional<Ref>({"logs", "task-7"}));
}
static void live_ssh() {
    Live t;
    write_file(t.state, ssh_snapshot(R"({"ssh":"user@lab","resume_id":"dev"})"));
    t.action("prepare");
    auto screen = [&] { return t.tm({"capture-pane", "-p", "-t", "dev:0.0"}); };
    until([&] { return screen().find("[y/N]") != string::npos; });
    CHECK(screen().find("user@lab") != string::npos && screen().find("tmux dev") != string::npos);
    auto pid = t.panes("#{pane_pid}");
    t.action("prepare");
    CHECK(t.panes("#{pane_pid}") == pid);
    t.action("save");
    CHECK(decode(get(t.state)).windows.at(0).panes.at(0).process ==
          optional<Ref>({"user@lab", "dev", true}));
    t.stop();
    // A configured profile uses the same recovery path, without storing its address.
    offline_ssh(t, R"(,"mode":"auto","read_only":true)");
    write_file(t.state, encode(single(t.root, Ref{"remote", "work"})));
    t.action("prepare");
    until([&] { return screen().find("Reconnect") != string::npos; });
    t.action("prepare");
    CHECK(get(t.root / "attempts") == "me@lab.invalid\n");
}
// Use an isolated tmux server on a PTY. Only replace the SSH transport, leaving
// the real remote bootstrap, selection, tracking and persistence in the test.
struct Remote : Temp {
    fs::path record = root / ("ssh-" + track_id + ".session");
    Args connect{"", "track-test"};
    Remote() { connect[0] = self; }
    string tm(Args args) {
        Args cmd{"tmux", "-S", root / ("tmux-" + std::to_string(getuid())) / "default", "-f",
                 "/dev/null"};
        cmd.insert(cmd.end(), args.begin(), args.end());
        auto r = run(cmd);
        if (r.status && args[0] != "kill-server")
            throw runtime_error(r.err);
        return r.out;
    }
    ~Remote() {
        try {
            tm({"kill-server"});
        } catch (...) {
        }
    }
    void attached(const string &name) {
        until([&] { return tm({"list-clients", "-F", "#{client_session}"}) == name + "\n"; });
    }
    void recorded(const string &name) {
        auto key = tm({"display-message", "-p", "-t", name + ":",
                       "#{pid}-#{start_time}-#{session_created}-#{session_id}"});
        CHECK(!key.empty());
        key.pop_back();
        until([&] { return fs::exists(record) && get(record).find(key) != string::npos; });
    }
};
static void track_manual() {
    Remote t;
    auto restore = t.connect;
    restore.push_back("restore");
    {
        Pty shell(t.connect);
        shell.expect("Create");
        shell.send("n\n");
        shell.send("tmux -f /dev/null new-session -s build\n");
        until(
            [&] { return fs::exists(t.root / ("tmux-" + std::to_string(getuid())) / "default"); });
        t.attached("build");
        t.recorded("build");
        t.tm({"new-session", "-d", "-s", "run"});
        t.tm({"switch-client", "-t", "=run"});
        t.recorded("run");
        CHECK(shell.output.find("]777;goonmux") == string::npos);
    }
    until([&] { return t.tm({"list-clients"}).empty(); });
    auto pid = t.tm({"list-panes", "-t", "run:", "-F", "#{pane_pid}"});
    t.tm({"rename-session", "-t", "=run", "renamed"});
    t.tm({"send-keys", "-t", "renamed:", "echo still-running-$$", "Enter"});
    Pty recovered(restore);
    recovered.expect("still-running-" + pid.substr(0, pid.size() - 1));
    t.attached("renamed");
    CHECK(recovered.output.find("[y/N]") == string::npos);
    recovered.send("\002d");
    CHECK(recovered.finish() == 0);
    // The name alone is not proof of identity, even with a single candidate.
    t.tm({"kill-session", "-t", "=renamed"});
    t.tm({"rename-session", "-t", "=build", "renamed"});
    Pty stale(restore);
    stale.expect("Choose");
    CHECK(t.tm({"list-clients"}).empty());
    stale.send("1\n");
    t.attached("renamed");
    t.recorded("renamed");
    stale.send("\002d");
    CHECK(stale.finish() == 0);
}
static void track_selection() {
    Remote t;
    {
        Pty first(t.connect);
        first.expect("Create");
        first.send("y\n");
        until(
            [&] { return fs::exists(t.root / ("tmux-" + std::to_string(getuid())) / "default"); });
        t.attached("0");
        t.recorded("0");
        first.send("\002d");
        CHECK(first.finish() == 0);
    }
    fs::remove(t.record);
    Pty sole(t.connect);
    t.attached("0");
    t.recorded("0");
    sole.send("\002d");
    CHECK(sole.finish() == 0);
    fs::remove(t.record);
    t.tm({"new-session", "-d", "-s", "z-last"});
    // Keep another terminal on session 0 while the new client selects z-last.
    Pty other({"tmux", "-S", t.root / ("tmux-" + std::to_string(getuid())) / "default",
               "attach-session", "-t", "=0"});
    t.attached("0");
    Pty menu(t.connect);
    menu.expect("Choose");
    CHECK(menu.output.find("z-last") != string::npos);
    menu.send("99\n2\n");
    until([&] {
        auto names = t.tm({"list-clients", "-F", "#{client_session}"});
        return names == "0\nz-last\n" || names == "z-last\n0\n";
    });
    t.recorded("z-last");
    menu.send("\002d");
    CHECK(menu.finish() == 0);
    t.attached("0");
    other.send("\002d");
    CHECK(other.finish() == 0);
}
static void reconnect() {
    Live t;
    auto lock = t.root / "watch.lock";
    Pty first({cli, "open"});
    t.connected(first);
    auto pid = t.panes("#{pane_pid}");
    until([&] { return fs::exists(lock) && !get(lock).empty() && fs::exists(t.state); });
    string watcher = get(lock);
    CHECK(!Lock(lock, true).held());
    first.send("\002d");
    CHECK(first.finish() == 0);
    auto terminfo = "/Applications/Ghostty.app/Contents/Resources/terminfo";
    if (fs::is_directory(terminfo)) {
        setenv("TERMINFO", terminfo, 1);
        setenv("TERM", "xterm-ghostty", 1);
    }
    Pty next({cli, "open"});
    t.connected(next);
    CHECK(pid == t.panes("#{pane_pid}") && get(lock) == watcher);
    setenv("TERM", "xterm-256color", 1);
    Pty other({cli, "open"});
    t.connected(other);
    t.connected(next);
    CHECK(pid == t.panes("#{pane_pid}"));
    other.send("\002d");
    CHECK(other.finish() == 0);
    t.tm({"split-window", "-d", "-t", "dev:0", "-c", "/"});
    until(
        [&] {
            next.drain();
            auto s = decode(get(t.state));
            return s.windows.at(0).panes.size() == 2 && s.windows[0].panes[1].cwd == "/";
        },
        40);
    CHECK(get(lock) == watcher && !Lock(lock, true).held());
    next.send("\002d");
    CHECK(next.finish() == 0);
    t.stop();
    until([&] { return Lock(lock, true).held(); }, 35);
}

int main(int argc, char **argv) {
    umask(0077);
    if (argc >= 2 && string(argv[1]) == "track-test") {
        try {
            setenv("TMUX_TMPDIR", getenv("GOONMUX_HOME"), 1);
            auto ref = tracked_ref();
            auto job = resolve({}, ref);
            job.command = {"/bin/sh", "-c"};
            return execute(ref, job, argc == 3);
        } catch (const std::exception &e) {
            std::cerr << e.what() << '\n';
            return 1;
        }
    }
    if (fs::path(argv[0]).filename() == "tmux")
        return fake_tmux(Args(argv, argv + argc));
    if (argc > 1 && string(argv[1]) == "double") {
        std::ofstream out("runs", std::ios::app);
        for (int i = 2; i < argc; i++)
            out << argv[i] << "|";
        out << "\n";
        return out.good() ? 0 : 1;
    }
    self = fs::canonical(argv[0]);
    cli = self.parent_path().parent_path() / "goonmux";
    using Test = std::pair<string, void (*)()>;
    std::vector<Test> tests;
    string suite = argc == 2 ? argv[1] : "test";
    if (suite == "test")
        tests = {{"persistence", persistence},
                 {"failed replacement cleanup", failed_save},
                 {"pane order and focus", order_and_focus},
                 {"bad snapshots", invalid},
                 {"rollback", rollback},
                 {"missing path", missing},
                 {"startup stderr", startup},
                 {"tmux connection errors", probe_errors},
                 {"config policy", policy},
                 {"SSH profiles and exact remote session", ssh_profile},
                 {"SSH confirmation and retry on EOF", ssh_retry},
                 {"SSH auto start and cancel retry", ssh_auto_cancel},
                 {"direct SSH binding without config", ssh_direct},
                 {"SSH CLI safeguards", ssh_cli},
                 {"tracked SSH binding and consent", tracked_bindings},
                 {"tracked SSH profile validation", tracked_profile},
                 {"SSH and ordinary process isolation", ssh_isolation},
                 {"process restoration", process_restore},
                 {"binding and literal argv", binding},
                 {"confirmation under PTY", prompt},
                 {"cancel confirmation", cancel_prompt},
                 {"missing job directory", missing_job_directory},
                 {"live tail under PTY", log_monitor}};
    else if (suite == "tracking")
        tests = {{"manually created tmux, switch and recover", track_manual},
                 {"create, sole candidate and menu", track_selection}};
    else if (suite == "timed")
        tests = {{"watch lock, 30s save and corruption", timed}};
    else if (suite == "integration")
        tests = {{"mixed layout and server recreation", recreate},
                 {"missing path and corruption", safeguard},
                 {"cold process start", live_process},
                 {"cold SSH start and live reuse", live_ssh},
                 {"manually created tmux, switch and recover", track_manual},
                 {"create, sole candidate and menu", track_selection},
                 {"PTY reconnect and watcher", reconnect}};
    else
        return 2;
    int failures = 0;
    for (auto &[name, test] : tests) {
        try {
            test();
            std::cout << "PASS " << name << std::endl;
        } catch (const std::exception &e) {
            ++failures;
            std::cerr << "FAIL " << name << ": " << e.what() << std::endl;
        }
    }
    std::cout << tests.size() - failures << "/" << tests.size() << " passed\n";
    return failures ? 1 : 0;
}
