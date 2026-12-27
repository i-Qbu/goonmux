// SPDX-FileCopyrightText: 2026 goonmux contributors
// SPDX-License-Identifier: AGPL-3.0-only

#include "goonmux.hpp"
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <iostream>
#include <random>
#include <unistd.h>

namespace goonmux {
namespace {
// The login shell runs this fixed command for the lifetime of one SSH PTY.
// Only a generated nonce and a validated numeric identity are passed as arguments.
// Session names are display text only. tmux targets always use its own $N IDs.
constexpr auto bootstrap = R"SH(sh -c '
nonce=$1
saved=$2
set -f
fmt="#{pid}-#{start_time}-#{session_created}-#{session_id}"
report() { printf "\033]777;goonmux;%s;%s\007" "$nonce" "$1"; }
login() { "${SHELL:-/bin/sh}" -l; exit $?; }
report ready
if ! command -v tmux >/dev/null 2>&1; then
    echo "goonmux: tmux unavailable, opening a login shell."
    login
fi
terminal=$(tty) || exit 1
watch_client() {
    owner=$$
    (
        previous=
        while kill -0 "$owner" 2>/dev/null; do
            current=$(tmux list-clients -F "#{client_tty} $fmt" 2>/dev/null |
                while read -r device key; do
                    if [ "$device" = "$terminal" ]; then printf "%s" "$key"; break; fi
                done)
            if [ -n "$current" ] && [ "$previous" != "$current" ]; then
                report "$current" || exit
                previous=$current
            fi
            sleep 1
        done
    ) </dev/null 2>/dev/null &
    observer=$!
    trap "kill $observer 2>/dev/null || :" EXIT
}
interactive() {
    watch_client
    "$@"
    exit $?
}
attach() {
    id=${1##*-}
    if [ "$(tmux display-message -p -t "$id:" "$fmt")" != "$1" ]; then
        echo "goonmux: session changed, reconnect to refresh the list." >&2
        exit 1
    fi
    interactive tmux attach-session -t "$id"
}
keys=$(tmux list-sessions -F "$fmt" 2>/dev/null)
set -- $keys
for key do
    if [ "$key" = "$saved" ]; then attach "$key"; fi
done
if [ -n "$saved" ]; then
    echo "goonmux: the previous tmux session is gone."
elif [ "$#" = 1 ]; then
    attach "$1"
fi
if [ "$#" = 0 ]; then
    printf "No visible tmux sessions. Create one? [y/N] "
    read -r answer || exit 1
    case "$answer" in
        y|Y|yes) interactive tmux new-session ;;
    esac
else
    n=0
    for key do
        n=$((n + 1))
        name=$(tmux display-message -p -t "${key##*-}:" "#{session_name}" | LC_ALL=C tr -d "[:cntrl:]")
        printf "  %s) %s\n" "$n" "$name"
    done
    while :; do
        printf "Choose a session (1-%s), n for new, or Enter for shell: " "$#"
        read -r answer || exit 1
        case "$answer" in
            "") break ;;
            n|N) interactive tmux new-session ;;
        esac
        n=0
        for key do
            n=$((n + 1))
            if [ "$answer" = "$n" ]; then attach "$key"; fi
        done
    done
fi
interactive login
' goonmux )SH";

// Server PID and start time, session creation time, then tmux's $N ID.
// Never allow shell syntax or arbitrary terminal output into a later SSH command.
bool valid_stamp(const string &value) {
    size_t pos = 0;
    for (int i = 0; i < 4; ++i) {
        if (i == 3 && (pos >= value.size() || value[pos++] != '$'))
            return false;
        size_t start = pos;
        while (pos < value.size() && value[pos] >= '0' && value[pos] <= '9')
            ++pos;
        if (pos == start || pos - start > 20)
            return false;
        if (i < 3 && (pos >= value.size() || value[pos++] != '-'))
            return false;
    }
    return pos == value.size();
}

fs::path record_file(const fs::path &root, const Ref &ref) {
    check_ref(ref);
    const auto id = ref.direct_ssh ? ref.track_id : label("profile-" + ref.id);
    return root / ("ssh-" + id + ".session");
}
struct Record {
    fs::path file;
    string host;
    optional<string> stamp;
    Record(const Ref &ref, const Job &job) {
        file = record_file(state_root(), ref);
        host = label(job.ssh_destination) + "\n";
        auto raw = read_file(file, true);
        if (raw && raw->starts_with(host)) {
            auto key = raw->substr(host.size());
            if (key.empty() || valid_stamp(key))
                stamp = key;
        }
    }
    void observe(const string &key) {
        if (key != "ready" && !valid_stamp(key))
            return;
        // Do not discard an earlier match just because a new login has begun.
        auto next = key == "ready" ? stamp.value_or("") : key;
        if (stamp == next)
            return;
        try {
            atomic_write(file, host + next);
            stamp = next;
        } catch (const std::exception &e) {
            std::cerr << "goonmux: cannot save SSH session: " << e.what() << "\n";
        }
    }
};

// Pass through arbitrary split terminal writes, removing only our per-connection
// OSC records. Retain at most a partial prefix and one bounded identity.
void relay(int fd, const string &nonce, Record &record) {
    const string prefix = "\033]777;goonmux;" + nonce + ";";
    string data;
    char buf[16384];
    for (;;) {
        auto n = read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        data.append(buf, n);
        size_t pos = 0;
        while (pos < data.size()) {
            size_t begin = data.find(prefix, pos);
            if (begin == string::npos) {
                auto end = data.size();
                auto esc = data.rfind('\033');
                if (esc != string::npos && esc >= pos && data.size() - esc < prefix.size() &&
                    prefix.starts_with(std::string_view(data).substr(esc)))
                    end = esc;
                std::cout.write(data.data() + pos, end - pos);
                pos = end;
                break;
            }
            std::cout.write(data.data() + pos, begin - pos);
            pos = begin;
            size_t start = begin + prefix.size();
            size_t end = data.find('\007', start);
            if (end == string::npos && data.size() - start <= 96)
                break;
            if (end == string::npos || end - start > 96) {
                std::cout.put(data[pos++]);
                continue;
            }
            record.observe(data.substr(start, end - start));
            pos = end + 1;
        }
        std::cout.flush();
        data.erase(0, pos);
    }
    std::cout << data << std::flush;
}
} // namespace

string new_track_id() {
    std::random_device random;
    string id;
    for (int i = 0; i < 4; ++i) {
        auto word = random();
        for (int n = 0; n < 8; ++n, word >>= 4)
            id += "0123456789abcdef"[word & 15];
    }
    return id;
}
bool has_ssh_record(const Ref &ref, const Job &job) {
    return Record(ref, job).stamp.has_value();
}
void forget_ssh(const fs::path &root, const Ref &ref) {
    if (ref.direct_ssh && ref.track_id.empty())
        return;
    if (unlink(record_file(root, ref).c_str()) < 0 && errno != ENOENT)
        perror("goonmux: cannot remove SSH session record");
}
int tracked_ssh(const Ref &ref, const Job &original) {
    Record record(ref, original);
    auto job = original;
    auto nonce = new_track_id();
    job.command.push_back(string(bootstrap) + nonce + " '" + record.stamp.value_or("") + "'");
    int fds[2];
    if (pipe(fds) < 0)
        throw std::system_error(errno, std::generic_category(), "SSH output pipe");
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    int pid;
    try {
        pid = spawn_job(job, fds[1]);
    } catch (...) {
        close(fds[0]);
        close(fds[1]);
        throw;
    }
    close(fds[1]);
    relay(fds[0], nonce, record);
    close(fds[0]);
    return wait_child(pid);
}
} // namespace goonmux
