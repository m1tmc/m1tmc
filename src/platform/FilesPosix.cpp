// SPDX-License-Identifier: MPL-2.0

#include "platform/Files.hpp"
#include "platform/AgentSocketRecord.hpp"

#include <array>
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <optional>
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

namespace {

std::optional<struct stat> socket_identity(const path& file) {
    struct stat status{};
    if (::lstat(file.c_str(), &status) != 0) {
        if (errno == ENOENT) {
            return {};
        }
        throw std::system_error(errno, std::generic_category(), "Could not inspect agent socket " + file.string());
    }
    return status;
}

string inode_id(const struct stat& status) {
    return std::to_string(status.st_dev) + " " + std::to_string(status.st_ino);
}

string socket_id(const struct stat& status) {
#ifdef __APPLE__
    const auto changed = status.st_ctimespec;
#else
    const auto changed = status.st_ctim;
#endif

    return inode_id(status) + " " + std::to_string(changed.tv_sec) + " " + std::to_string(changed.tv_nsec);
}

string socket_proof([[maybe_unused]] const path& file, const struct stat& status) {
#ifdef __APPLE__
    const auto birth = status.st_birthtimespec;
    if (birth.tv_sec || birth.tv_nsec) {
        return inode_id(status) + " birth " + std::to_string(birth.tv_sec) + " " + std::to_string(birth.tv_nsec);
    }
#elif defined(__linux__) && defined(STATX_BTIME)
    struct statx info{};
    if (::statx(AT_FDCWD, file.c_str(), AT_SYMLINK_NOFOLLOW, STATX_INO | STATX_BTIME, &info) == 0 &&
        (info.stx_mask & STATX_BTIME) && info.stx_ino == status.st_ino) {
        return inode_id(status) + " birth " + std::to_string(info.stx_btime.tv_sec) + " " + std::to_string(info.stx_btime.tv_nsec);
    }
#endif
    return socket_id(status);
}

bool owned_socket(const std::optional<struct stat>& status) {
    return status && S_ISSOCK(status->st_mode) && status->st_uid == getuid();
}

void unlink_socket(const path& file, const struct stat& identity) {
    const auto checked = socket_identity(file);
    if (owned_socket(checked) && socket_id(*checked) == socket_id(identity) && ::unlink(file.c_str()) != 0 && errno != ENOENT) {
        throw std::system_error(errno, std::generic_category(), "Could not remove agent socket " + file.string());
    }
}

string read_receipt(const path& file) {
    const path receipt = AgentSocketRecord::record_path(file);
    const int fd = ::open(receipt.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        if (errno == ENOENT) {
            return {};
        }
        throw std::system_error(errno, std::generic_category(), "Could not read agent socket ownership");
    }

    struct stat status{};
    std::array<char, AgentSocketRecord::maximum_size + 1> bytes{};
    const bool valid = ::fstat(fd, &status) == 0 && S_ISREG(status.st_mode) && status.st_uid == getuid() &&
        status.st_nlink == 1 && (status.st_mode & 0077) == 0;
    const auto count = valid ? ::read(fd, bytes.data(), bytes.size()) : -1;
    ::close(fd);
    if (count <= 0 || count > static_cast<ssize_t>(AgentSocketRecord::maximum_size)) {
        throw std::runtime_error("Unrecognized agent socket ownership file: " + receipt.string());
    }
    return string(bytes.data(), static_cast<std::size_t>(count));
}

}

struct AgentSocketFile::State {
    path file;
    path stage;
    string identity;
    string lock_id;
    string receipt;
    int lock_descriptor = -1;

    ~State() {
        release_lock();
    }

    void release_lock() {
        if (lock_descriptor >= 0) {
            ::close(std::exchange(lock_descriptor, -1));
        }
    }

    void verify_lock() const {
        const auto current = socket_identity(file.string() + ".lock");
        if (!current || !S_ISREG(current->st_mode) || current->st_nlink != 1 || inode_id(*current) != lock_id) {
            throw std::runtime_error("Agent socket ownership lock was replaced");
        }
    }

    void save_receipt(const string& bytes) {
        verify_lock();
        if (read_receipt(file) != receipt) {
            throw std::runtime_error("Agent socket ownership record was replaced");
        }
        AgentSocketRecord::save(file, bytes);
        receipt = bytes;
    }

    void cleanup() {
        if (identity.empty()) {
            return;
        }

        auto staged = socket_identity(stage);
        const auto published = socket_identity(file);
        const bool same_inode = owned_socket(staged) && owned_socket(published) && inode_id(*published) == inode_id(*staged);
        const bool changed_by_link = same_inode && !identity.contains(" birth ") && staged->st_nlink == 2 && identity.starts_with(inode_id(*staged) + " ");
        const bool linked = same_inode && (changed_by_link || socket_proof(stage, *staged) == identity);
        const bool recorded_public = owned_socket(published) && socket_proof(file, *published) == identity;
        if (linked || recorded_public) {
            unlink_socket(file, *published);
            const auto remaining = socket_identity(stage);
            if (linked && owned_socket(remaining) && inode_id(*remaining) == inode_id(*staged)) {
                staged = remaining;
                identity = socket_proof(stage, *remaining);
            }
        }

        if (owned_socket(staged) && socket_proof(stage, *staged) == identity) {
            unlink_socket(stage, *staged);
        }
        identity.clear();
    }
};

AgentSocketFile::AgentSocketFile(path file) : state(std::make_unique<State>()) {
    state->file = std::move(file);
}

AgentSocketFile::~AgentSocketFile() {
    try {
        remove();
    } catch (const std::exception& error) {
        std::cerr << "Agent socket cleanup failed: " << error.what() << '\n';
    }
}

path AgentSocketFile::prepare(std::size_t maximum_path_bytes) {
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

    const auto parent = state->file.has_parent_path() ? state->file.parent_path() : path(".");
    create_private_directory(parent);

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
        const auto error = errno;
        const auto reason = error == EWOULDBLOCK ? "Agent socket ownership lock is in use. Stop the other listener or choose a separate private path" : "Could not lock the agent socket";
        throw std::system_error(error, std::generic_category(), reason);
    }

    std::array<char, AgentSocketRecord::maximum_size + 1> bytes{};
    const auto count = ::pread(state->lock_descriptor, bytes.data(), bytes.size(), 0);
    if (count < 0) {
        throw std::system_error(errno, std::generic_category(), "Could not read agent socket ownership");
    }

    const string_view previous(bytes.data(), static_cast<std::size_t>(count));
    state->lock_id = inode_id(lock_status);
    state->verify_lock();
    if (previous.starts_with("m1tmc-agent-socket-v1 ")) {
        const auto current = socket_identity(state->file);
        if (owned_socket(current) && "m1tmc-agent-socket-v1 " + socket_id(*current) + "\n" == previous) {
            unlink_socket(state->file, *current);
            if (::ftruncate(state->lock_descriptor, 0) != 0) {
                throw std::system_error(errno, std::generic_category(), "Could not retire the previous agent socket ownership record");
            }
        }
    } else if (!previous.empty()) {
        throw std::runtime_error("Unrecognized agent socket ownership lock: " + lock_file.string());
    }

    state->receipt = read_receipt(state->file);
    if (!state->receipt.empty() && state->receipt != AgentSocketRecord::idle) {
        const auto record = AgentSocketRecord::decode(state->receipt);
        if (record.lock_id != state->lock_id || record.name.empty() || record.identity.empty() || record.name == state->file.filename().string()) {
            throw std::runtime_error("Agent socket ownership record does not match the endpoint lock");
        }
        state->stage = parent / record.name;
        state->identity = record.identity;
        state->cleanup();
        state->save_receipt(string(AgentSocketRecord::idle));
    }

    state->stage = AgentSocketRecord::new_stage(state->file, maximum_path_bytes);
    return state->stage;
}

void AgentSocketFile::claim() {
    const auto initial = socket_identity(state->stage);
    if (!owned_socket(initial)) {
        throw std::runtime_error("Agent socket path was replaced during startup");
    }

    state->identity = socket_proof(state->stage, *initial);
    std::filesystem::permissions(state->stage, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    const auto current = socket_identity(state->stage);
    if (!owned_socket(current) || inode_id(*current) != inode_id(*initial)) {
        throw std::runtime_error("Agent socket path changed while setting permissions");
    }

    state->identity = socket_proof(state->stage, *current);
    state->save_receipt(AgentSocketRecord{state->lock_id, state->stage.filename().string(), state->identity}.encode());
}

void AgentSocketFile::publish() {
    state->verify_lock();
    const auto staged = socket_identity(state->stage);
    if (!owned_socket(staged) || socket_proof(state->stage, *staged) != state->identity) {
        throw std::runtime_error("Agent socket path changed before publication");
    }

    if (::link(state->stage.c_str(), state->file.c_str()) != 0) {
        throw std::system_error(errno, std::generic_category(), "Could not publish agent socket. Check the existing entry or choose a separate private path");
    }
}

void AgentSocketFile::remove() {
    const bool claimed = !state->identity.empty();
    state->cleanup();
    if (claimed && !state->receipt.empty() && state->receipt != AgentSocketRecord::idle) {
        state->save_receipt(string(AgentSocketRecord::idle));
    }

    state->release_lock();
}

}
