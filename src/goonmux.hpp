// SPDX-FileCopyrightText: 2026 goonmux contributors
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace goonmux {
namespace fs = std::filesystem;
using std::string;
using Args = std::vector<string>;
using std::optional;

struct Result {
    int status;
    string out, err;
};
Result run(const Args &args);
[[noreturn]] void replace_process(const Args &args);
int wait_child(int pid);
fs::path executable_path();
fs::path home();
fs::path state_root();
string label(const fs::path &root);
optional<string> read_file(const fs::path &file, bool private_only = false);
void atomic_write(const fs::path &file, const string &data);

class Lock {
    int fd;

  public:
    explicit Lock(const fs::path &path, bool nonblocking = false);
    Lock(const Lock &) = delete;
    Lock &operator=(const Lock &) = delete;
    ~Lock();
    bool held() const { return fd >= 0; }
    void record_pid();
};

struct Ref {
    string id, resume;
    bool direct_ssh = false;
    string track_id{};
    // A direct destination lives outside the namespace of configured IDs.
    string key() const {
        if (!track_id.empty())
            return "track=" + track_id;
        return direct_ssh ? "ssh=" + id + (resume.empty() ? "" : ":" + resume) : id;
    }
    bool operator==(const Ref &) const = default;
};
struct Pane {
    string cwd;
    optional<Ref> process;
    bool operator==(const Pane &) const = default;
};
struct Window {
    string layout;
    size_t focus;
    std::vector<Pane> panes;
    bool operator==(const Window &) const = default;
};
struct Snapshot {
    size_t focus;
    std::vector<Window> windows;
    bool operator==(const Snapshot &) const = default;
};

enum class Mode { manual, confirm, automatic };
struct Job {
    string cwd;
    Args command;
    Mode mode;
    bool read_only;
    string ssh_destination{};
    bool track_tmux = false;
};
using Config = std::map<string, Job>;
void check_ref(const Ref &);
void check_path(const string &);
Config load_config(const fs::path &root);
Job resolve(const Config &, const Ref &);
int execute(const Ref &, const Job &, bool restoring);
string new_track_id();
void forget_ssh(const fs::path &, const Ref &);
bool has_ssh_record(const Ref &, const Job &);
int tracked_ssh(const Ref &, const Job &);
int spawn_job(const Job &, int output = -1);
Snapshot decode(const string &);
string encode(const Snapshot &);

struct Backend {
    virtual ~Backend() = default;
    virtual bool live() = 0;
    virtual void validate_layout(const string &, size_t) const = 0;
    virtual Snapshot capture() = 0;
    virtual void create(const optional<Snapshot> &, const std::set<string> &start) = 0;
    virtual std::pair<string, optional<Ref>> current() = 0;
    virtual void bind(const string &pane, const optional<Ref> &) = 0;
    virtual void attach() = 0;
};

class Tmux : public Backend {
    Args prefix;

  protected:
    virtual string tm(Args args);

  public:
    explicit Tmux(const fs::path &root);
    bool live() override;
    void validate_layout(const string &, size_t) const override;
    Snapshot capture() override;
    void create(const optional<Snapshot> &, const std::set<string> &) override;
    std::pair<string, optional<Ref>> current() override;
    void bind(const string &, const optional<Ref> &) override;
    void attach() override;
};

class Workspace {
    fs::path root;
    Backend &backend;
    void validate(const Snapshot &) const;
    optional<Snapshot> read(optional<string> &raw) const;

  public:
    Workspace(fs::path root, Backend &backend) : root(std::move(root)), backend(backend) {}
    // The caller holds state.lock through publication, save and binding.
    void ensure();
    void save();
    void bind(const optional<Ref> &);
    void watch();
    void start_watcher();
    int run_pane(bool restoring);
};
} // namespace goonmux
