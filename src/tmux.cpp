// SPDX-FileCopyrightText: 2026 goonmux contributors
// SPDX-License-Identifier: AGPL-3.0-only

#include "goonmux.hpp"
#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <random>
#include <unistd.h>

namespace goonmux {
namespace {
using std::runtime_error;
constexpr auto session = "=dev";
Args split(const string &s, char sep) {
    Args values;
    size_t start = 0;
    for (;;) {
        size_t end = s.find(sep, start);
        values.push_back(s.substr(start, end - start));
        if (end == string::npos)
            return values;
        start = end + 1;
    }
}
string literal(string s) {
    // tmux parses a trailing semicolon as a command separator even in argv.
    if (s.ends_with(';'))
        s.insert(s.size() - 1, "\\");
    return s;
}
string directory(const string &path) {
    check_path(path);
    string s;
    for (char c : path) {
        if (c == '#')
            s += '#';
        s += c;
    }
    return literal(s);
}
optional<Ref> binding(const string &s) {
    if (s.empty())
        return {};
    auto parts = split(s, ':');
    if (parts.size() > 2 || parts.back().empty())
        throw runtime_error("Invalid pane binding");
    if (parts.front().starts_with("track=")) {
        if (parts.size() != 2 || parts.front().size() != 38)
            throw runtime_error("Invalid tracked SSH binding");
        Ref ref{parts.back(), "", true, parts.front().substr(6)};
        check_ref(ref);
        return ref;
    }
    bool direct = parts.front().starts_with("ssh=");
    Ref ref{direct ? parts.front().substr(4) : parts.front(), parts.size() == 2 ? parts[1] : "",
            direct};
    check_ref(ref);
    return ref;
}

// tmux layout syntax is a checksummed tree. IDs may differ across servers.
class Layout {
    std::string_view rest;
    std::set<unsigned> ids;
    unsigned number() {
        unsigned n = 0;
        auto r = std::from_chars(rest.data(), rest.data() + rest.size(), n);
        if (r.ec != std::errc{})
            throw runtime_error("Invalid layout number");
        rest.remove_prefix(r.ptr - rest.data());
        return n;
    }
    void take(char c) {
        if (!rest.starts_with(c))
            throw runtime_error("Invalid layout cell");
        rest.remove_prefix(1);
    }
    void cell(int depth) {
        if (depth > 16 || !number())
            throw runtime_error("Invalid layout dimensions");
        take('x');
        if (!number())
            throw runtime_error("Invalid layout height");
        take(',');
        number();
        take(',');
        number();
        if (rest.starts_with('[') || rest.starts_with('{')) {
            char end = rest.front() == '[' ? ']' : '}';
            rest.remove_prefix(1);
            cell(depth + 1);
            do {
                take(',');
                cell(depth + 1);
            } while (rest.starts_with(','));
            take(end);
        } else {
            take(',');
            const auto id = number();
            if (!ids.insert(id).second)
                throw runtime_error("Duplicate layout pane");
            order.push_back("%" + std::to_string(id));
        }
    }

  public:
    Args order;
    Layout(const string &s, size_t count) : rest(s) {
        if (s.size() < 6 || s.size() > 4096 || s[4] != ',')
            throw runtime_error("Invalid layout");
        unsigned expected = 0;
        auto r = std::from_chars(s.data(), s.data() + 4, expected, 16);
        rest.remove_prefix(5);
        uint16_t sum = 0;
        for (unsigned char c : rest)
            sum = static_cast<uint16_t>(((sum >> 1) | ((sum & 1) << 15)) + c);
        if (r.ec != std::errc{} || r.ptr != s.data() + 4 || expected != sum)
            throw runtime_error("Invalid layout checksum");
        cell(1);
        if (!rest.empty() || ids.size() != count)
            throw runtime_error("Layout does not match panes");
    }
};
} // namespace
Tmux::Tmux(const fs::path &root) : prefix{"tmux", "-L", label(root), "-f", "/dev/null"} {
}
string Tmux::tm(Args args) {
    auto cmd = prefix;
    cmd.insert(cmd.end(), args.begin(), args.end());
    auto result = run(cmd);
    if (result.out.ends_with('\n'))
        result.out.pop_back();
    // A failed bind may exit successfully but omit the requested -P result.
    if (result.status ||
        (result.out.empty() && std::find(args.begin(), args.end(), "-P") != args.end()))
        throw runtime_error("tmux " + args.front() + ": " +
                            (result.err.empty() ? "no result" : result.err));
    return result.out;
}
bool Tmux::live() {
    auto cmd = prefix;
    cmd.insert(cmd.end(), {"has-session", "-t", session});
    auto r = run(cmd);
    if (r.status == 0 && r.err.empty())
        return true;
    // tmux uses the same exit status for a missing session and a failed
    // connection. Only a known absence permits creating a replacement.
    if (r.err.ends_with('\n'))
        r.err.pop_back();
    if (r.status == 1 && r.err.find('\n') == string::npos &&
        (r.err.starts_with("no server running on ") ||
         r.err == "can't find session: dev" || r.err == "can't find session: =dev" ||
         (r.err.starts_with("error connecting to ") &&
          r.err.ends_with(string("(") + std::strerror(ENOENT) + ")"))))
        return false;
    throw runtime_error("tmux has-session: " +
                        (r.err.empty() ? "exit status " + std::to_string(r.status) : r.err));
}
void Tmux::attach() {
    auto cmd = prefix;
    cmd.insert(cmd.end(), {"attach-session", "-t", session});
    replace_process(cmd);
}
void Tmux::validate_layout(const string &layout, size_t count) const {
    Layout check(layout, count);
}

std::pair<string, optional<Ref>> Tmux::current() {
    string pane = getenv("TMUX_PANE") ? getenv("TMUX_PANE") : "";
    string socket = getenv("TMUX") ? getenv("TMUX") : "";
    for (int i = 0; i < 2; i++) {
        auto comma = socket.rfind(',');
        if (comma == string::npos)
            throw runtime_error("Run this command in a goonmux pane");
        socket.resize(comma);
    }
    if (pane.size() < 2 || pane[0] != '%' ||
        pane.find_first_not_of("0123456789", 1) != string::npos)
        throw runtime_error("Invalid pane ID");
    auto out = split(tm({"display-message", "-p", "-t", pane,
                         "#{socket_path}\t#{session_name}\t#{@goonmux_process}"}),
                     '\t');
    if (out.size() != 3 || out[1] != "dev" ||
        fs::weakly_canonical(socket) != fs::weakly_canonical(out[0]))
        throw runtime_error("Pane does not belong to this workspace");
    return {pane, binding(out[2])};
}
void Tmux::bind(const string &pane, const optional<Ref> &ref) {
    string value;
    if (ref) {
        check_ref(*ref);
        value = ref->key();
        if (!ref->track_id.empty())
            value += ":" + ref->id;
        if (!ref->direct_ssh && !ref->resume.empty())
            value += ":" + ref->resume;
    }
    tm({"set-option", "-p", "-t", pane, "@goonmux_process", value});
}

Snapshot Tmux::capture() {
    Snapshot result{SIZE_MAX, {}};
    auto windows =
        tm({"list-windows", "-t", session, "-F", "#{window_id} #{window_active} #{window_layout}"});
    for (auto &line : split(windows, '\n')) {
        auto parts = split(line, ' ');
        if (parts.size() != 3)
            throw runtime_error("Incomplete window observation");
        if (parts[1] == "1")
            result.focus = result.windows.size();
        Window window{parts[2], SIZE_MAX, {}};
        const string format = "#{pane_id}\t#{pane_active}\t#{@goonmux_missing}\t"
                              "#{@goonmux_process}\t#{pane_current_path}\t.";
        const auto rows = split(tm({"list-panes", "-t", parts[0], "-F", format}), '\n');
        Layout layout(window.layout, rows.size());
        window.panes.resize(rows.size());
        for (auto &row : rows) {
            auto fields = split(row, '\t');
            if (fields.size() != 6 || fields[5] != ".")
                throw runtime_error("Invalid pane path or metadata");
            // select-layout assigns new panes in tree order, which may differ
            // from the order in which the old server listed them.
            const auto pos = std::find(layout.order.begin(), layout.order.end(), fields[0]);
            if (pos == layout.order.end())
                throw runtime_error("Pane changed during capture");
            const size_t index = pos - layout.order.begin();
            if (fields[1] == "1")
                window.focus = index;
            auto &path = fields[4];
            check_path(path);
            if (!fields[2].empty()) {
                if (path == home().string())
                    path = fields[2];
                else
                    tm({"set-option", "-p", "-t", fields[0], "@goonmux_missing", ""});
            }
            window.panes[index] = {path, binding(fields[3])};
        }
        result.windows.push_back(std::move(window));
    }
    return result;
}

void Tmux::create(const optional<Snapshot> &saved, const std::set<string> &start) {
    // The unpublished name prevents another live session being killed by rollback.
    string stage =
        "goonmux-build-" + std::to_string(getpid()) + "-" + std::to_string(std::random_device{}());
    Snapshot fresh{0, {{"", 0, {{fs::current_path(), {}}}}}};
    const auto &data = saved ? *saved : fresh;
    Args windows;
    bool owned = false;
    try {
        for (auto &w : data.windows) {
            Args panes;
            for (auto &pane : w.panes) {
                std::error_code ec;
                bool missing = !fs::is_directory(pane.cwd, ec);
                auto path = directory(missing ? home().string() : pane.cwd);
                Args args;
                if (!panes.empty())
                    args = {"split-window", "-d", "-t", panes.back()};
                else if (windows.empty())
                    args = {"new-session", "-d", "-s", stage, "-x", "240", "-y", "80"};
                else
                    args = {"new-window", "-d", "-t", "=" + stage + ":"};
                args.insert(args.end(),
                            {"-P", "-F", panes.empty() ? "#{window_id} #{pane_id}" : "#{pane_id}",
                             "-c", path});
                if (pane.process && start.contains(pane.process->key()))
                    args.insert(args.end(), {literal(executable_path()), "_pane"});
                auto output = tm(args);
                owned = true;
                if (panes.empty()) {
                    auto ids = split(output, ' ');
                    if (ids.size() != 2)
                        throw runtime_error("Missing window or pane ID");
                    windows.push_back(ids[0]);
                    panes.push_back(ids[1]);
                } else {
                    panes.push_back(output);
                    tm({"select-layout", "-t", windows.back(), "tiled"});
                }
                if (pane.process)
                    bind(panes.back(), pane.process);
                if (missing) {
                    std::cerr << "Missing directory, using home: " << pane.cwd << '\n';
                    tm({"set-option", "-p", "-t", panes.back(), "@goonmux_missing",
                        literal(pane.cwd)});
                }
            }
            if (saved) {
                tm({"select-layout", "-t", windows.back(), w.layout});
                tm({"select-pane", "-t", panes.at(w.focus)});
            }
        }
        if (saved)
            tm({"select-window", "-t", windows.at(data.focus)});
        tm({"rename-session", "-t", "=" + stage, "dev"});
    } catch (...) {
        if (owned) {
            try {
                tm({"kill-session", "-t", "=" + stage});
            } catch (const std::exception &e) {
                std::cerr << "Cleanup failed: " << e.what() << '\n';
            }
        }
        throw;
    }
}
} // namespace goonmux
