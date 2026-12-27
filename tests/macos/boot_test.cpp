// SPDX-FileCopyrightText: 2026 goonmux contributors
// SPDX-License-Identifier: AGPL-3.0-only

#include "boot.hpp"
#include "goonmux.hpp"
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>
using namespace reboot_test;
int main() {
    umask(0077);
    auto rejected = [](auto fn) {
        try {
            fn();
        } catch (const std::runtime_error &) {
            return true;
        }
        return false;
    };
    if (!rejected([] { phase("", "", false); }) || !rejected([] { phase("one", "one", false); }) ||
        !rejected([] { phase("two", "one", true); }) || !rejected([] { phase("one", "", true); }) ||
        phase("one", "", false) != Step::prepare || phase("two", "one", false) != Step::verify)
        return 1;
    std::cout << "PASS reboot evidence: distinct boot IDs and no live session required\n";
    namespace fs = std::filesystem;
    char path[] = "/tmp/goonmux-boot.XXXXXXXX";
    if (!mkdtemp(path))
        return 1;
    const auto base = fs::canonical(path);
    struct Cleanup {
        fs::path root;
        ~Cleanup() {
            std::error_code ec;
            fs::remove_all(root, ec);
        }
    } cleanup{base};
    const auto second = base / "run-2";
    if (run_directory(base, "one") != base)
        return 1;
    goonmux::atomic_write(base / "before.boot", "one");
    if (run_directory(base, "two") != base)
        return 1;
    goonmux::atomic_write(base / "after.boot", "two");
    if (!rejected([&] { run_directory(base, "two"); }) ||
        run_directory(base, "three") != second)
        return 1;
    fs::create_directory_symlink(base, second);
    if (!rejected([&] { run_directory(base, "three"); }))
        return 1;
    fs::remove(second);
    fs::create_directory(second);
    goonmux::atomic_write(second / "before.boot", "three");
    if (run_directory(base, "four") != second)
        return 1;
    goonmux::atomic_write(second / "after.boot", "four");
    if (run_directory(base, "five") != base / "run-3" ||
        goonmux::read_file(base / "after.boot", true) != "two")
        return 1;
    std::cout << "PASS reboot rerun: preserve evidence, reuse pending run, reject redirects\n";
}
