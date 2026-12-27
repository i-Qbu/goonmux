// SPDX-FileCopyrightText: 2026 goonmux contributors
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once
#include <filesystem>
#include <stdexcept>
#include <string>
namespace reboot_test {
enum class Step { prepare, verify };
Step phase(const std::string &current, const std::string &saved, bool live);
std::filesystem::path run_directory(const std::filesystem::path &base, const std::string &boot);
} // namespace reboot_test
