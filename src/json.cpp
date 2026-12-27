// SPDX-FileCopyrightText: 2026 goonmux contributors
// SPDX-License-Identifier: AGPL-3.0-only

#include "goonmux.hpp"
#include <algorithm>
#include <iomanip>
#include <simdjson.h>
#include <sstream>

namespace goonmux {
namespace {
using Element = simdjson::dom::element;
using Fields = std::map<string, Element>;
using std::runtime_error;

Fields fields(Element value, const Args &required, const Args &extra = {}) {
    Fields result;
    auto members = value.get_object().value();
    for (auto [key, v] : members) {
        if ((std::find(required.begin(), required.end(), key) == required.end() &&
             std::find(extra.begin(), extra.end(), key) == extra.end()) ||
            !result.emplace(key, v).second)
            throw runtime_error("Unknown or duplicate JSON field");
    }
    for (const auto &name : required)
        if (!result.contains(name))
            throw runtime_error("Missing JSON field: " + name);
    return result;
}
string text(Element e) {
    string s(e.get_string().value());
    if (s.find('\0') != string::npos)
        throw runtime_error("NUL not supported");
    return s;
}
bool valid_id(const string &id) {
    const auto alnum = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    };
    return !id.empty() && id.size() <= 128 && alnum(id.front()) &&
           std::all_of(id.begin(), id.end(),
                       [&](char c) { return alnum(c) || c == '_' || c == '.' || c == '-'; });
}
void check_destination(const string &s) {
    const auto at = s.find('@');
    if (!valid_id(s.substr(0, at)) || (at != string::npos && !valid_id(s.substr(at + 1))))
        throw runtime_error("Expected an SSH host alias or [user@]hostname");
}
void check_session(const string &session) {
    if (!session.empty() && (!valid_id(session) || session.find('.') != string::npos))
        throw runtime_error("Invalid SSH tmux session name");
}
Args ssh_command(const string &destination, const optional<string> &config = {}) {
    check_destination(destination);
    Args args{"/usr/bin/ssh", "-t", "-o", "ServerAliveInterval=15", "-o", "ServerAliveCountMax=3"};
    if (config) {
        check_path(*config);
        args.insert(args.end(), {"-F", *config});
    }
    args.insert(args.end(), {"--", destination});
    return args;
}
} // namespace
void check_ref(const Ref &ref) {
    if (!ref.track_id.empty() &&
        (!ref.direct_ssh || !ref.resume.empty() || ref.track_id.size() != 32 ||
         ref.track_id.find_first_not_of("0123456789abcdef") != string::npos))
        throw runtime_error("Invalid SSH tracking ID");
    if (ref.direct_ssh) {
        check_destination(ref.id);
        check_session(ref.resume);
        return;
    }
    if (!valid_id(ref.id) || (!ref.resume.empty() && !valid_id(ref.resume)))
        throw runtime_error("Invalid process or resume ID");
}
void check_path(const string &path) {
    if (!path.starts_with('/') || !simdjson::validate_utf8(path) ||
        std::any_of(path.begin(), path.end(), [](unsigned char c) { return c < 32 || c == 127; }))
        throw runtime_error("Expected an absolute UTF-8 path without control characters");
}
Snapshot decode(const string &raw) {
    simdjson::dom::parser parser;
    auto root = fields(parser.parse(raw).value(), {"version", "focus", "windows"});
    auto version = root.at("version").get_uint64().value();
    if (version < 1 || version > 4)
        throw runtime_error("Unsupported snapshot version");
    Snapshot result{root.at("focus").get_uint64().value(), {}};
    Args names{"layout", "focus", "paths"};
    if (version >= 2)
        names.push_back("processes");
    auto windows = root.at("windows").get_array().value();
    for (auto item : windows) {
        auto f = fields(item, names);
        Window w{text(f.at("layout")), f.at("focus").get_uint64().value(), {}};
        auto paths = f.at("paths").get_array().value();
        for (auto path : paths)
            w.panes.push_back({text(path), {}});
        if (version >= 2) {
            auto refs = f.at("processes").get_array().value();
            if (refs.size() != w.panes.size())
                throw runtime_error("Invalid process count");
            size_t i = 0;
            for (auto v : refs) {
                auto &pane = w.panes.at(i++);
                if (v.is_null())
                    continue;
                auto values = fields(v, {}, {"id", "ssh", "resume_id", "track_id"});
                const bool direct = values.contains("ssh");
                if (direct == values.contains("id") || (direct && version < 3))
                    throw runtime_error("Invalid process reference");
                Ref ref{text(values.at(direct ? "ssh" : "id")), {}, direct};
                if (values.contains("track_id")) {
                    ref.track_id = text(values.at("track_id"));
                    if (version < 4 || ref.track_id.empty())
                        throw runtime_error("Invalid SSH tracking ID");
                }
                if (values.contains("resume_id")) {
                    ref.resume = text(values.at("resume_id"));
                    if (ref.resume.empty())
                        throw runtime_error("Empty resume ID");
                }
                check_ref(ref);
                pane.process = ref;
            }
        }
        result.windows.push_back(std::move(w));
    }
    return result;
}

string encode(const Snapshot &data) {
    // All emitted strings are validated first. Paths cannot contain C0 controls.
    int version = 1;
    for (auto &w : data.windows)
        for (auto &p : w.panes)
            if (p.process)
                version = std::max(version, !p.process->track_id.empty() ? 4
                                            : p.process->direct_ssh      ? 3
                                                                         : 2);
    std::ostringstream out;
    out << "{\n  \"version\": " << version << ",\n  \"focus\": " << data.focus
        << ",\n  \"windows\": [";
    bool first = true;
    for (auto &w : data.windows) {
        if (!first)
            out << ',';
        first = false;
        out << "\n    {\"layout\": " << std::quoted(w.layout) << ", \"focus\": " << w.focus
            << ", \"paths\": [";
        for (size_t i = 0; i < w.panes.size(); i++) {
            if (i)
                out << ", ";
            out << std::quoted(w.panes[i].cwd);
        }
        if (version >= 2) {
            out << "], \"processes\": [";
            for (size_t i = 0; i < w.panes.size(); i++) {
                if (i)
                    out << ", ";
                const auto &ref = w.panes[i].process;
                if (!ref) {
                    out << "null";
                    continue;
                }
                out << (ref->direct_ssh ? "{\"ssh\": " : "{\"id\": ") << std::quoted(ref->id);
                if (!ref->track_id.empty())
                    out << ", \"track_id\": " << std::quoted(ref->track_id);
                if (!ref->resume.empty())
                    out << ", \"resume_id\": " << std::quoted(ref->resume);
                out << '}';
            }
        }
        out << "]}";
    }
    out << "\n  ]\n}\n";
    return out.str();
}

Config load_config(const fs::path &root) {
    auto raw = read_file(root / "processes.json", true);
    if (!raw)
        throw runtime_error("Missing processes.json");
    simdjson::dom::parser parser;
    auto data = fields(parser.parse(*raw).value(), {"version", "processes"});
    if (data.at("version").get_uint64().value() != 1)
        throw runtime_error("Unsupported processes.json version");
    Config jobs;
    auto processes = data.at("processes").get_object().value();
    for (auto [name, item] : processes) {
        check_ref({string(name), {}});
        auto f =
            fields(item, {"cwd"},
                   {"executable", "argv", "ssh", "ssh_config", "track_tmux", "mode", "read_only"});
        Job job{text(f.at("cwd")), {}, Mode::manual, false};
        check_path(job.cwd);
        if (f.contains("ssh")) {
            if (f.contains("executable") || f.contains("argv"))
                throw runtime_error("SSH profiles cannot specify executable or argv");
            job.ssh_destination = text(f.at("ssh"));
            if (f.contains("track_tmux"))
                job.track_tmux = f.at("track_tmux").get_bool().value();
            optional<string> config;
            if (f.contains("ssh_config"))
                config = text(f.at("ssh_config"));
            job.command = ssh_command(job.ssh_destination, config);
        } else {
            if (!f.contains("executable") || !f.contains("argv") || f.contains("ssh_config") ||
                f.contains("track_tmux"))
                throw runtime_error("Expected ssh or executable and argv");
            job.command.push_back(text(f.at("executable")));
            check_path(job.command.front());
            auto argv = f.at("argv").get_array().value();
            for (auto arg : argv)
                job.command.push_back(text(arg));
        }
        if (f.contains("mode")) {
            auto mode = text(f.at("mode"));
            if (mode == "confirm")
                job.mode = Mode::confirm;
            else if (mode == "auto")
                job.mode = Mode::automatic;
            else if (mode != "manual")
                throw runtime_error("Invalid process mode");
        }
        if (f.contains("read_only"))
            job.read_only = f.at("read_only").get_bool().value();
        if (!jobs.emplace(name, std::move(job)).second)
            throw runtime_error("Duplicate process ID");
    }
    return jobs;
}
Job resolve(const Config &jobs, const Ref &ref) {
    check_ref(ref);
    if (!ref.direct_ssh && !jobs.contains(ref.id))
        throw runtime_error("Unknown process ID: " + ref.id);
    auto job = ref.direct_ssh
                   ? Job{fs::current_path(),   ssh_command(ref.id), Mode::confirm, false, ref.id,
                         !ref.track_id.empty()}
                   : jobs.at(ref.id);
    auto &args = job.command;
    if (!job.ssh_destination.empty()) {
        if (!ref.resume.empty()) {
            if (job.track_tmux)
                throw runtime_error("Choose track_tmux or a fixed session, not both");
            // OpenSSH joins remote arguments for the login shell. Restrict the name
            // to a safe token and quote tmux's exact-match '=' even for zsh.
            check_session(ref.resume);
            args.insert(args.end(), {"tmux", "attach-session", "-t", "'=" + ref.resume + "'"});
        }
        return job;
    }
    if (std::count(args.begin(), args.end(), "{resume_id}") != (ref.resume.empty() ? 0 : 1))
        throw runtime_error("Expected one resume ID per placeholder: " + ref.id);
    for (auto &arg : args)
        if (arg == "{resume_id}")
            arg = ref.resume;
    return job;
}
} // namespace goonmux
