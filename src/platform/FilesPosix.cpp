// SPDX-License-Identifier: MPL-2.0

#include "platform/Files.hpp"

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <stdexcept>
#include <sys/file.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace m1tmc {

using std::expected;
using std::string;
using std::string_view;
using std::unexpected;
using std::filesystem::path;

namespace {

struct TemporaryFile {
    path file;
    int descriptor;

    ~TemporaryFile() {
        if (descriptor >= 0) {
            ::close(descriptor);
        }

        std::error_code ignored;
        std::filesystem::remove(file, ignored);
    }
};

path agent_home_directory() {
    const char* home = std::getenv("HOME");
    return home && *home && path(home).is_absolute() ? path(home) : path{};
}

#ifdef __linux__
path fallback_agent_socket() {
    const auto home = agent_home_directory();
    return home.empty() ? path{} : home / ".m1tmc-run/agent.sock";
}
#endif

}

path configuration_directory() {
    const char* config = std::getenv("XDG_CONFIG_HOME");

    if (config && *config && path(config).is_absolute()) {
        return path(config) / "m1tmc";
    }

    const char* home = std::getenv("HOME");
    return home && *home ? path(home) / ".config/m1tmc" : path{};
}

path data_directory() {
    const char* data = std::getenv("XDG_DATA_HOME");

    if (data && *data && path(data).is_absolute()) {
        return path(data) / "m1tmc";
    }

    const char* home = std::getenv("HOME");
    return home && *home && path(home).is_absolute() ? path(home) / ".local/share/m1tmc" : path{};
}

path default_agent_socket() {
    const char* runtime = std::getenv("XDG_RUNTIME_DIR");

    if (runtime && *runtime && path(runtime).is_absolute()) {
#ifdef __linux__
        std::error_code error;
        if (std::filesystem::is_directory(runtime, error)) {
            return path(runtime) / "m1tmc-agent.sock";
        }
#else
        return path(runtime) / "m1tmc-agent.sock";
#endif
    }

#ifdef __APPLE__
    const auto home = agent_home_directory();
    return home.empty() ? path{} : home / "Library/Caches/m1tmc/agent.sock";
#elif defined(__linux__)
    return fallback_agent_socket();
#else
    return {};
#endif
}

expected<void, string> atomic_save(const path& file, string_view data) {
    std::error_code error;

    if (!file.parent_path().empty()) {
        std::filesystem::create_directories(file.parent_path(), error);
    }

    if (error) {
        return unexpected("Could not create the destination directory: " + error.message());
    }

    string name = file.string() + ".XXXXXX";
    const int descriptor = mkstemp(name.data());

    if (descriptor < 0) {
        return unexpected("Could not create a private temporary file.");
    }

    TemporaryFile temporary{name, descriptor};
    std::size_t offset = 0;

    while (offset < data.size()) {
        const auto count = ::write(descriptor, data.data() + offset, data.size() - offset);

        if (count < 0 && errno == EINTR) {
            continue;
        }

        if (count <= 0) {
            return unexpected("Could not write the file; previous contents were kept.");
        }

        offset += static_cast<std::size_t>(count);
    }

    const int synced = ::fsync(descriptor);
    const int closed = ::close(descriptor);
    temporary.descriptor = -1;

    if (synced != 0 || closed != 0) {
        return unexpected("Could not finish writing the file; previous contents were kept.");
    }

    std::filesystem::rename(temporary.file, file, error);

    if (error) {
        return unexpected("Could not replace the file: " + error.message());
    }

    return {};
}

void create_private_directory(const path& directory) {
    if (::mkdir(directory.c_str(), 0700) != 0 && errno != EEXIST) {
        throw std::system_error(errno, std::generic_category(), "Could not create the private directory");
    }

    struct stat status{};

    if (
        ::lstat(directory.c_str(), &status) != 0 ||
        !S_ISDIR(status.st_mode) ||
        status.st_uid != getuid() ||
        (status.st_mode & 0077) != 0
    ) {
        throw std::runtime_error("Agent socket directory must be owned by the current user with no group or other access");
    }
}

struct AgentSocketFile::State {
    path file;
    struct stat identity{};
    bool claimed = false;
    int lock_descriptor = -1;

    ~State() {
        release_lock();
    }

    void release_lock() {
        if (lock_descriptor >= 0) {
            ::close(std::exchange(lock_descriptor, -1));
        }
    }

    static string record(const struct stat& status) {
#ifdef __APPLE__
        const auto changed = status.st_ctimespec;
#else
        const auto changed = status.st_ctim;
#endif

        return "m1tmc-agent-socket-v1 " + std::to_string(status.st_dev) + " " + std::to_string(status.st_ino) + " " +
            std::to_string(changed.tv_sec) + " " + std::to_string(changed.tv_nsec) + "\n";
    }
};

AgentSocketFile::AgentSocketFile(path file) : state(std::make_unique<State>()) {
    state->file = std::move(file);
}

AgentSocketFile::~AgentSocketFile() {
    remove();
}

void AgentSocketFile::prepare() {
#ifdef __APPLE__
    if (state->file == default_agent_socket() && !state->file.empty()) {
        std::filesystem::create_directories(state->file.parent_path().parent_path());
        create_private_directory(state->file.parent_path());
    }
#elif defined(__linux__)
    if (!state->file.empty() && state->file == fallback_agent_socket()) {
        const auto directory = state->file.parent_path();
        const auto home = directory.parent_path();
        struct stat status{};

        if (::lstat(home.c_str(), &status) != 0 || !S_ISDIR(status.st_mode) || status.st_uid != getuid() || (status.st_mode & 0022) != 0) {
            throw std::runtime_error("The default agent socket needs a home directory owned by you and writable only by you. Use a private runtime directory or set an Agent socket override.");
        }

        create_private_directory(directory);
    }
#endif

    const path lock_file = state->file.string() + ".lock";
    state->lock_descriptor = ::open(lock_file.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);

    if (state->lock_descriptor < 0) {
        throw std::system_error(errno, std::generic_category(), "Could not open the agent socket ownership lock");
    }

    struct stat lock_status{};

    if (::fstat(state->lock_descriptor, &lock_status) != 0) {
        throw std::system_error(errno, std::generic_category(), "Could not inspect the agent socket ownership lock");
    }

    if (
        !S_ISREG(lock_status.st_mode) ||
        lock_status.st_uid != getuid() ||
        lock_status.st_nlink != 1 ||
        (lock_status.st_mode & 0077) != 0
    ) {
        throw std::runtime_error("Agent socket ownership lock must be a private regular file owned by the current user");
    }

    if (::flock(state->lock_descriptor, LOCK_EX | LOCK_NB) != 0) {
        throw std::system_error(errno, std::generic_category(), "Agent socket ownership lock is in use");
    }

    struct stat current{};

    if (::lstat(state->file.c_str(), &current) != 0 || !S_ISSOCK(current.st_mode) || current.st_uid != getuid()) {
        return;
    }

    const auto expected = State::record(current);
    string recorded(expected.size() + 1, '\0');
    const auto count = ::pread(state->lock_descriptor, recorded.data(), recorded.size(), 0);

    if (count != static_cast<ssize_t>(expected.size()) || string_view(recorded.data(), expected.size()) != expected) {
        return;
    }

    const auto parent = state->file.parent_path().empty() ? path(".") : state->file.parent_path();
    create_private_directory(parent);
    struct stat checked{};

    if (::lstat(state->file.c_str(), &checked) != 0 || !S_ISSOCK(checked.st_mode) || State::record(checked) != expected) {
        throw std::runtime_error("Agent socket path changed during recovery");
    }

    if (::unlink(state->file.c_str()) != 0) {
        throw std::system_error(errno, std::generic_category(), "Could not remove the abandoned agent socket");
    }
}

void AgentSocketFile::claim() {
    if (::lstat(state->file.c_str(), &state->identity) != 0) {
        throw std::system_error(errno, std::generic_category(), "Could not inspect the bound agent socket");
    }

    if (!S_ISSOCK(state->identity.st_mode)) {
        throw std::runtime_error("Agent socket path was replaced during startup");
    }

    state->claimed = true;
    std::filesystem::permissions(state->file, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write, std::filesystem::perm_options::replace);

    if (::lstat(state->file.c_str(), &state->identity) != 0) {
        throw std::system_error(errno, std::generic_category(), "Could not record the bound agent socket");
    }

    const auto record = State::record(state->identity);

    if (
        ::pwrite(state->lock_descriptor, record.data(), record.size(), 0) != static_cast<ssize_t>(record.size()) ||
        ::ftruncate(state->lock_descriptor, static_cast<off_t>(record.size())) != 0
    ) {
        throw std::runtime_error("Could not record agent socket ownership");
    }
}

void AgentSocketFile::remove() {
    if (!state->claimed) {
        state->release_lock();
        return;
    }

    struct stat current{};

    if (
        ::lstat(state->file.c_str(), &current) == 0 &&
        S_ISSOCK(current.st_mode) &&
        current.st_dev == state->identity.st_dev &&
        current.st_ino == state->identity.st_ino
    ) {
        std::error_code ignored;
        std::filesystem::remove(state->file, ignored);
    }

    state->claimed = false;

    // Keep the lock file in place so future instances always lock the same inode.
    state->release_lock();
}

}
