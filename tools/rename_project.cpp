// SPDX-FileCopyrightText: 2026 goonmux contributors
// SPDX-License-Identifier: AGPL-3.0-only

// One-time macOS project migration. Keep the VM lock across both renames.
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <string_view>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;

static bool present(const fs::path &path) {
    return fs::symlink_status(path).type() != fs::file_type::not_found;
}

static void move_exclusive(const fs::path &from, const fs::path &to) {
    if (renamex_np(from.c_str(), to.c_str(), RENAME_EXCL) < 0)
        throw std::system_error(errno, std::generic_category(),
                                from.string() + " -> " + to.string());
    std::cout << "Renamed " << from << " -> " << to << std::endl;
}

static int migrate(bool wait) {
    const auto root = fs::current_path();
    const auto dest = root.parent_path() / "goonmux";
    if ((root.filename() != "ReMux" && root != dest) || !fs::is_regular_file("src/goonmux.hpp") ||
        !fs::is_regular_file("Makefile"))
        throw std::runtime_error("Run from the goonmux project root");
    const fs::path old_vm = "ReMux.vm", new_vm = "goonmux.vm";
    const bool legacy = present(old_vm);
    if (root == dest && !legacy) {
        std::cout << "Already renamed.\n";
        return 0;
    }
    if (root != dest && present(dest))
        throw std::runtime_error("Destination already exists: " + dest.string());
    if (legacy && present(new_vm))
        throw std::runtime_error("Both VM directories exist; nothing was moved");
    const auto vm = legacy ? old_vm : new_vm;
    if (present(vm)) {
        if (!fs::is_directory(fs::symlink_status(vm)))
            throw std::runtime_error("Expected a real VM directory");
        // Open the same lock held by the launcher, including during download and installation.
        int fd = open((vm / "lock").c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0)
            throw std::system_error(errno, std::generic_category(), "Open VM lock");
        if (flock(fd, LOCK_EX | LOCK_NB) < 0) {
            if (errno != EWOULDBLOCK)
                throw std::system_error(errno, std::generic_category(), "Check VM lock");
            if (!wait) {
                std::cout << "VM busy. No changes.\n";
                return 2;
            }
            std::cout << "Waiting for VM shutdown. Download and installation can continue. Ctrl+C "
                         "cancels this wait."
                      << std::endl;
            if (flock(fd, LOCK_EX) < 0)
                throw std::system_error(errno, std::generic_category(), "Wait for VM lock");
        }
        struct stat locked{}, current{};
        if (fstat(fd, &locked) || !S_ISREG(locked.st_mode) ||
            lstat((vm / "lock").c_str(), &current) || current.st_dev != locked.st_dev ||
            current.st_ino != locked.st_ino)
            throw std::runtime_error("VM lock changed. Please recheck the project directory");
        // Process exit releases fd, including on error.
    }
    if (!wait) {
        std::cout << "Ready. No changes.\n";
        return 0;
    }
    if (!fs::equivalent(root, ".") || legacy != present(old_vm) || (legacy && present(new_vm)))
        throw std::runtime_error("Project changed while waiting. Nothing was moved");
    if (root != dest)
        move_exclusive(root, dest);
    // Our cwd still denotes the same directory. An interrupted second step is retryable.
    if (legacy)
        move_exclusive(old_vm, new_vm);
    std::cout << "Project: " << dest << "\n";
    return 0;
}
int main(int argc, char **argv) {
    try {
        if (argc != 2 ||
            (std::string_view(argv[1]) != "--check" && std::string_view(argv[1]) != "--wait"))
            throw std::runtime_error("Use make rename-check or make rename-project");
        return migrate(std::string_view(argv[1]) == "--wait");
    } catch (const std::exception &error) {
        std::cerr << "goonmux: " << error.what() << "\n";
        return 1;
    }
}
