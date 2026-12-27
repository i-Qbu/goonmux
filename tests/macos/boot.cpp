// SPDX-FileCopyrightText: 2026 goonmux contributors
// SPDX-License-Identifier: AGPL-3.0-only

#include "boot.hpp"
#include "goonmux.hpp"
namespace reboot_test {
std::filesystem::path run_directory(const std::filesystem::path &base, const std::string &boot) {
    namespace fs = std::filesystem;
    // Keep the first run in its original location for existing guest disks.
    auto dir = base;
    for (size_t n = 2;; ++n) {
        if (fs::is_symlink(dir))
            throw std::runtime_error("Refusing redirected test directory");
        auto completed = goonmux::read_file(dir / "after.boot", true);
        if (!completed)
            return dir;
        if (completed->empty() || *completed == boot)
            throw std::runtime_error("Invalid or already completed run. Check " + dir.string());
        dir = base / ("run-" + std::to_string(n));
    }
}
Step phase(const std::string &current, const std::string &saved, bool live) {
    if (current.empty())
        throw std::runtime_error("No macOS boot session ID available");
    if (!saved.empty() && current == saved)
        throw std::runtime_error(
            "Same boot session. Restart macOS in the VM, then run goonmux-check again.");
    if (live)
        throw std::runtime_error("A live session invalidates the cold-start test");
    return saved.empty() ? Step::prepare : Step::verify;
}
} // namespace reboot_test
