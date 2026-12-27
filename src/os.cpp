// SPDX-FileCopyrightText: 2026 goonmux contributors
// SPDX-License-Identifier: AGPL-3.0-only

#include "goonmux.hpp"

#include <array>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <CommonCrypto/CommonDigest.h>
#include <mach-o/dyld.h>
#else
#include <openssl/sha.h>
#endif

namespace goonmux {
namespace {
[[noreturn]] void fail(const string &what) {
    throw std::system_error(errno, std::generic_category(), what);
}
struct File {
    int fd;
    explicit File(int f) : fd(f) {}
    File(const File &) = delete;
    ~File() {
        if (fd >= 0)
            close(fd);
    }
};
void write_all(int fd, const string &s) {
    for (size_t pos = 0; pos < s.size();) {
        auto n = write(fd, s.data() + pos, s.size() - pos);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            fail("write");
        pos += n;
    }
}
struct Pipe {
    int fds[2];
    Pipe() {
        if (pipe(fds) < 0)
            fail("pipe");
        for (int fd : fds)
            fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
    Pipe(const Pipe &) = delete;
    void close_writer() {
        close(fds[1]);
        fds[1] = -1;
    }
    ~Pipe() {
        for (int fd : fds)
            if (fd >= 0)
                close(fd);
    }
};
} // namespace
fs::path executable_path() {
#ifdef __APPLE__
    uint32_t n = 0;
    _NSGetExecutablePath(nullptr, &n);
    std::vector<char> path(n);
    if (_NSGetExecutablePath(path.data(), &n) != 0)
        throw std::runtime_error("Cannot locate goonmux");
    return fs::canonical(path.data());
#else
    return fs::canonical("/proc/self/exe");
#endif
}
fs::path home() {
    if (auto h = getenv("HOME"); h && *h)
        return fs::canonical(h);
    auto pw = getpwuid(getuid());
    if (!pw)
        throw std::runtime_error("Cannot locate home directory");
    return fs::canonical(pw->pw_dir);
}
fs::path state_root() {
    auto value = getenv("GOONMUX_HOME");
    fs::path root = value ? fs::path(value) : home() / ".local/state/goonmux";
    if (root.empty())
        throw std::runtime_error("Empty GOONMUX_HOME");
    if (root.string().starts_with("~/"))
        root = home() / root.string().substr(2);
    fs::create_directories(root);
    root = fs::canonical(root);
    struct stat info{};
    if (stat(root.c_str(), &info) < 0)
        fail("state directory");
    if (info.st_uid != getuid() || !S_ISDIR(info.st_mode) || (info.st_mode & 0777) != 0700)
        throw std::runtime_error("Private state directory required (0700)");
    return root;
}
string label(const fs::path &root) {
    unsigned char digest[32];
    auto s = root.string();
#ifdef __APPLE__
    CC_SHA256(s.data(), static_cast<CC_LONG>(s.size()), digest);
#else
    SHA256(reinterpret_cast<const unsigned char *>(s.data()), s.size(), digest);
#endif
    const char *hex = "0123456789abcdef";
    string name = "goonmux-";
    for (int i = 0; i < 8; i++) {
        name += hex[digest[i] >> 4];
        name += hex[digest[i] & 15];
    }
    return name;
}

optional<string> read_file(const fs::path &path, bool private_only) {
    File file(open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    if (file.fd < 0) {
        if (errno == ENOENT)
            return {};
        fail("open " + path.filename().string());
    }
    struct stat info{};
    if (fstat(file.fd, &info) < 0)
        fail("stat");
    if (!S_ISREG(info.st_mode) || info.st_uid != getuid() ||
        (private_only && (info.st_mode & 0077)))
        throw std::runtime_error("Expected an owner-only regular file (0600): " +
                                 path.filename().string());
    string raw;
    char buf[8192];
    for (;;) {
        auto n = read(file.fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            fail("read");
        if (!n)
            break;
        raw.append(buf, n);
        if (raw.size() > 16 * 1024 * 1024)
            throw std::runtime_error("State file too large");
    }
    return raw;
}
void atomic_write(const fs::path &path, const string &data) {
    File dir(open(path.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (dir.fd < 0)
        fail("state directory");
    string tmp = path.string() + ".XXXXXX";
    File out(mkstemp(tmp.data()));
    if (out.fd < 0)
        fail("mkstemp");
    try {
        write_all(out.fd, data);
        if (fsync(out.fd) < 0)
            fail("sync temporary file");
        if (rename(tmp.c_str(), path.c_str()) < 0)
            fail("replace snapshot");
    } catch (...) {
        unlink(tmp.c_str());
        throw;
    }
    if (fsync(dir.fd) < 0)
        fail("sync state directory");
}
Lock::Lock(const fs::path &path, bool nonblocking) {
    fd = open(path.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        fail("lock file");
    while (flock(fd, LOCK_EX | (nonblocking ? LOCK_NB : 0)) < 0) {
        if (errno == EINTR)
            continue;
        int saved = errno;
        close(fd);
        fd = -1;
        if (nonblocking && saved == EWOULDBLOCK)
            return;
        throw std::system_error(saved, std::generic_category(), "flock");
    }
}
Lock::~Lock() {
    if (fd >= 0)
        close(fd);
}
void Lock::record_pid() {
    if (ftruncate(fd, 0) < 0)
        fail("truncate watch.lock");
    write_all(fd, std::to_string(getpid()));
}

int wait_child(int pid) {
    int status;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR)
            fail("waitpid");
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}
[[noreturn]] void replace_process(const Args &args) {
    std::vector<char *> argv;
    for (auto &a : args)
        argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);
    // Absolute program paths never fall back to shell interpretation on ENOEXEC.
    if (args.at(0).starts_with('/'))
        execv(argv.front(), argv.data());
    else
        execvp(argv.front(), argv.data());
    fail("exec " + args.front());
}

Result run(const Args &args) {
    Pipe output, error;
    pid_t pid = fork();
    if (pid < 0)
        fail("fork");
    if (!pid) {
        int input = open("/dev/null", O_RDONLY);
        if (input < 0 || dup2(input, 0) < 0 || dup2(output.fds[1], 1) < 0 ||
            dup2(error.fds[1], 2) < 0)
            _exit(126);
        if (input > 2)
            close(input);
        try {
            replace_process(args);
        } catch (const std::exception &e) {
            dprintf(2, "%s\n", e.what());
            _exit(127);
        }
    }
    output.close_writer();
    error.close_writer();
    Result result{};
    pollfd fds[] = {{output.fds[0], POLLIN, 0}, {error.fds[0], POLLIN, 0}};
    try {
        while (fds[0].fd >= 0 || fds[1].fd >= 0) {
            if (poll(fds, 2, -1) < 0) {
                if (errno == EINTR)
                    continue;
                fail("poll child");
            }
            for (int i = 0; i < 2; i++) {
                if (!fds[i].revents)
                    continue;
                char buf[8192];
                auto n = read(fds[i].fd, buf, sizeof buf);
                if (n < 0 && errno == EINTR)
                    continue;
                if (n < 0)
                    fail("read child");
                if (!n)
                    fds[i].fd = -1;
                else
                    (i ? result.err : result.out).append(buf, n);
            }
        }
    } catch (...) {
        kill(pid, SIGKILL);
        wait_child(pid);
        throw;
    }
    result.status = wait_child(pid);
    return result;
}
} // namespace goonmux
