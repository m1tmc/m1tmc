// SPDX-License-Identifier: MPL-2.0

#include "platform/Files.hpp"

#include <cerrno>
#include <cstdlib>
#include <stdexcept>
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
    return runtime && *runtime ? path(runtime) / "m1tmc-agent.sock" : path{};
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
    if (::lstat(directory.c_str(), &status) != 0 || !S_ISDIR(status.st_mode) || status.st_uid != getuid() || (status.st_mode & 0077) != 0) {
        throw std::runtime_error("Agent socket directory must be owned by the current user with no group or other access");
    }
}

struct AgentSocketFile::State {
    path file;
    struct stat identity{};
    bool claimed = false;
};

AgentSocketFile::AgentSocketFile(path file) : state(std::make_unique<State>()) {
    state->file = std::move(file);
}

AgentSocketFile::~AgentSocketFile() {
    remove();
}

void AgentSocketFile::prepare() {}

void AgentSocketFile::claim() {
    if (::lstat(state->file.c_str(), &state->identity) != 0) {
        throw std::system_error(errno, std::generic_category(), "Could not inspect the bound agent socket");
    }
    if (!S_ISSOCK(state->identity.st_mode)) {
        throw std::runtime_error("Agent socket path was replaced during startup");
    }
    state->claimed = true;
    std::filesystem::permissions(state->file, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
        std::filesystem::perm_options::replace);
}

void AgentSocketFile::remove() {
    if (!state->claimed) {
        return;
    }
    struct stat current{};
    if (::lstat(state->file.c_str(), &current) == 0 && S_ISSOCK(current.st_mode) && current.st_dev == state->identity.st_dev &&
        current.st_ino == state->identity.st_ino) {
        std::error_code ignored;
        std::filesystem::remove(state->file, ignored);
    }
    state->claimed = false;
}

}
