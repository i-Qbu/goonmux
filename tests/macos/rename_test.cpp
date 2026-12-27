// SPDX-FileCopyrightText: 2026 goonmux contributors
// SPDX-License-Identifier: AGPL-3.0-only

#include "goonmux.hpp"
#include <fstream>
#include <iostream>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace goonmux;

int main() {
    umask(0077);
    auto tool = fs::absolute("build/rename-project");
    auto here = fs::current_path();
    char tmp[] = "/tmp/goonmux-move.XXXXXXXX";
    if (!mkdtemp(tmp))
        return 1;
    auto base = fs::canonical(tmp);
    auto old = base / "ReMux";
    auto target = base / "goonmux";
    fs::create_directories(old / "src");
    fs::create_directories(old / "ReMux.vm");
    fs::current_path(old);
    std::ofstream("src/goonmux.hpp") << "test";
    std::ofstream("Makefile") << "test";
    std::ofstream("ReMux.vm/Restore.ipsw") << "test image";
    auto check = [&](bool ok, const char *message) {
        if (!ok)
            throw std::runtime_error(message);
    };
    try {
        {
            Lock active("ReMux.vm/lock");
            auto busy = run({tool, "--check"});
            check(busy.status == 2 && !fs::exists(target), "active VM must prevent rename");
        }
        fs::create_directory(target);
        check(run({tool, "--wait"}).status != 0 && fs::exists(old),
              "existing project must survive");
        fs::remove(target);
        fs::create_symlink("absent", target);
        check(run({tool, "--wait"}).status != 0 && fs::is_symlink(target),
              "dangling target must survive");
        fs::remove(target);
        fs::create_directory("goonmux.vm");
        check(run({tool, "--wait"}).status != 0 && fs::exists(old),
              "VM collision must prevent root move");
        fs::remove("goonmux.vm");
        check(run({tool, "--check"}).status == 0 && fs::exists(old), "check must not move");
        // Hold the launcher's lock until the mover actually reports waiting.
        int notice[2];
        check(pipe(notice) == 0, "pipe");
        pid_t child;
        {
            Lock active("ReMux.vm/lock");
            child = fork();
            check(child >= 0, "fork");
            if (!child) {
                close(notice[0]);
                if (dup2(notice[1], 1) < 0)
                    _exit(126);
                close(notice[1]);
                execl(tool.c_str(), tool.c_str(), "--wait", nullptr);
                _exit(127);
            }
            close(notice[1]);
            pollfd ready{notice[0], POLLIN, 0};
            char buf[512]{};
            check(poll(&ready, 1, 5000) > 0 && read(notice[0], buf, sizeof(buf) - 1) > 0 &&
                      string(buf).find("Waiting") != string::npos,
                  "did not wait for the active VM");
            check(fs::exists(old) && !fs::exists(target), "moved a running VM");
        }
        check(wait_child(child) == 0, "deferred rename failed");
        close(notice[0]);
        check(!fs::exists(old) && fs::exists(target / "src/goonmux.hpp"), "project was not moved");
        check(!fs::exists(target / "ReMux.vm") &&
                  read_file(target / "goonmux.vm/Restore.ipsw") == "test image",
              "VM data lost");
        check(run({tool, "--wait"}).status == 0, "repeat must be safe");
    } catch (const std::exception &e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
    fs::current_path(here);
    fs::remove_all(base);
    std::cout << "PASS VM lock, destination collision, dry run, rename, VM image preservation and "
                 "rerun\n";
}
