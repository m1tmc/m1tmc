// SPDX-License-Identifier: MPL-2.0

#include "app/EntityReferencePreparation.hpp"

#include "platform/Files.hpp"
#include "platform/ProcessTree.hpp"
#include "protocol/LocalEntityReference.hpp"
#include "protocol/LocalGeometry.hpp"
#include "platform/SynchronizedOutput.hpp"

#include <boost/asio/steady_timer.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <future>
#include <iostream>
#include <map>
#include <optional>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

namespace m1tmc {

namespace {

using std::filesystem::path;
using namespace std::chrono_literals;

constexpr auto preparation_timeout = 5min;
constexpr auto failed_request_delay = 1min;
constexpr auto preparation_poll_interval = 100ms;
constexpr auto completion_poll_interval = 200ms;
constexpr std::size_t diagnostic_limit = 2048;

std::expected<void, std::string> prepare_entity_reference(const GeometryDatasetVersion& version, std::stop_token stop);

}

struct EntityReferencePreparation::State {
    using Result = std::expected<void, std::string>;

    struct Failure {
        std::chrono::steady_clock::time_point time;
        std::string message;
    };

    explicit State(boost::asio::io_context& context, Generate function) : completion_check(context), generate(function ? std::move(function) : prepare_entity_reference) {}

    ~State() {
        *alive = false;
        worker.request_stop();
    }

    void start_next() {
        while (!current && !queued.empty()) {
            current = std::move(queued.front());
            queued.pop_front();

            std::packaged_task<Result(std::stop_token)> task([function = generate, version = *current](std::stop_token stop) -> Result {
                if (geometry_data::reuse_cached_entity_reference(version.protocol, version.release)) {
                    return {};
                }

                try {
                    return function(version, stop);
                } catch (const std::exception& failure) {
                    return std::unexpected(failure.what());
                }
            });

            result = task.get_future();

            try {
                worker = std::jthread(std::move(task));
            } catch (const std::system_error& error) {
                finish(std::unexpected(std::string("Could not start entity reference preparation: ") + error.what()));
                continue;
            }

            watch_completion();
        }
    }

    void finish(const Result& prepared) {
        if (!prepared) {
            failures[current->release] = {std::chrono::steady_clock::now(), prepared.error()};
            m1tmc::SynchronizedOutput(std::cout) << "[INFO] [Entity geometry] Minecraft " << current->release << ": " << prepared.error() << '\n';
        } else {
            failures.erase(current->release);
        }

        current.reset();
    }

    void watch_completion() {
        completion_check.expires_after(completion_poll_interval);
        completion_check.async_wait([this, guard = alive](const boost::system::error_code& error) {
            if (error || !*guard) {
                return;
            }

            if (result.wait_for(0s) != std::future_status::ready) {
                watch_completion();
                return;
            }

            finish(result.get());
            start_next();
        });
    }

    boost::asio::steady_timer completion_check;
    Generate generate;
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
    std::deque<GeometryDatasetVersion> queued;
    std::optional<GeometryDatasetVersion> current;
    std::map<std::string, Failure, std::less<>> failures;
    std::future<Result> result;
    std::jthread worker;
};

EntityReferencePreparation::EntityReferencePreparation(boost::asio::io_context& context, Generate generate) : state(std::make_unique<State>(context, std::move(generate))) {}

EntityReferencePreparation::~EntityReferencePreparation() = default;

void EntityReferencePreparation::request(std::int32_t protocol, std::string_view release) {
    const auto* definition = get_protocol_definition(protocol);

    if (!definition || std::ranges::find(definition->minecraft_releases, release) == definition->minecraft_releases.end()) {
        return;
    }

    const auto matches = [&](const auto& version) { return version.matches(protocol, release); };

    if ((state->current && matches(*state->current)) || std::ranges::any_of(state->queued, matches)) {
        return;
    }

    const auto failed = state->failures.find(release);

    if (failed != state->failures.end() && std::chrono::steady_clock::now() - failed->second.time < failed_request_delay) {
        return;
    }

    state->queued.push_back({protocol, std::string(release)});
    state->start_next();
}

std::string EntityReferencePreparation::status(std::int32_t protocol, std::string_view release) const {
    if (state->current && state->current->matches(protocol, release)) {
        return "Preparing entity references for Minecraft " + std::string(release);
    }

    if (const auto failed = state->failures.find(release); failed != state->failures.end()) {
        return "Minecraft " + std::string(release) + " entity references unavailable. " + failed->second.message;
    }

    return {};
}

namespace {

path executable_directory() {
#ifdef _WIN32
    std::wstring buffer(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));

    return length && length < buffer.size() ? path(buffer.substr(0, length)).parent_path() : path{};
#elif defined(__APPLE__)
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);

    std::string buffer(size, '\0');
    return _NSGetExecutablePath(buffer.data(), &size) == 0 ? std::filesystem::canonical(buffer.c_str()).parent_path() : path{};
#else
    return std::filesystem::read_symlink("/proc/self/exe").parent_path();
#endif
}

std::string diagnostics(std::string result) {
    while (!result.empty() && (result.back() == '\n' || result.back() == '\r')) {
        result.pop_back();
    }

    for (auto& c : result) {
        if (static_cast<unsigned char>(c) < 32) {
            c = ' ';
        }
    }

    return result;
}

class PreparationLock {
public:
    explicit PreparationLock(const path& file) {
#ifdef _WIN32
        handle = CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
#else
        handle = open(file.c_str(), O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_RDWR, 0600);
        if (handle < 0) {
#endif
            throw std::runtime_error("Could not open the entity reference preparation lock.");
        }
    }

    ~PreparationLock() {
#ifdef _WIN32
        CloseHandle(handle);
#else
        close(handle);
#endif
    }

    PreparationLock(const PreparationLock&) = delete;
    PreparationLock& operator=(const PreparationLock&) = delete;

    bool acquire(std::stop_token stop) const {
        const auto deadline = std::chrono::steady_clock::now() + preparation_timeout;

        while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline) {
#ifdef _WIN32
            OVERLAPPED offset{};
            if (LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &offset)) {
                return true;
            }

            if (GetLastError() != ERROR_LOCK_VIOLATION) {
#else
            if (flock(handle, LOCK_EX | LOCK_NB) == 0) {
                return true;
            }

            if (errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR) {
#endif
                throw std::runtime_error("Could not lock entity reference preparation.");
            }

            std::this_thread::sleep_for(preparation_poll_interval);
        }

        return false;
    }

private:
#ifdef _WIN32
    HANDLE handle;
#else
    int handle;
#endif
};

path bootstrap_java(const path& installed, const path& geometry) {
#ifdef _WIN32
    const auto* java_home = _wgetenv(L"JAVA_HOME");
    const auto* search = _wgetenv(L"PATH");
    const auto* home_environment = _wgetenv(L"USERPROFILE");
    const auto* launcher_data = _wgetenv(L"APPDATA");
    const path launcher = L"java.exe";
    constexpr wchar_t separator = L';';
#else
    const auto* java_home = std::getenv("JAVA_HOME");
    const auto* search = std::getenv("PATH");
    const auto* home_environment = std::getenv("HOME");
    const auto* launcher_data = std::getenv("XDG_DATA_HOME");
    const path launcher = "java";
    constexpr char separator = ':';
#endif

    std::vector<path> candidates{installed / "geometry/java/bin" / launcher};
#ifdef __APPLE__
    candidates.push_back(installed / "geometry/java/Contents/Home/bin" / launcher);
#endif

    if (java_home) {
        candidates.push_back(path(java_home) / "bin" / launcher);
#ifdef __APPLE__
        candidates.push_back(path(java_home) / "Contents/Home/bin" / launcher);
#endif
    }

    if (search) {
        std::basic_string_view<path::value_type> directories(search);
        while (!directories.empty()) {
            const auto end = directories.find(separator);
            candidates.push_back(path(directories.substr(0, end)) / launcher);

            if (end == directories.npos) {
                break;
            }

            directories.remove_prefix(end + 1);
        }
    }

    for (const auto& candidate : candidates) {
#ifdef __APPLE__
        if (candidate == "/usr/bin/java") {
            continue;
        }
#endif
        if (candidate.is_absolute() && std::filesystem::is_regular_file(candidate)) {
            return candidate;
        }
    }

    const auto home = home_environment ? path(home_environment) : path{};
    std::vector<path> roots;
    if (!home.empty() && home.is_absolute()) {
#ifdef _WIN32
        const auto data = launcher_data ? path(launcher_data) : home / "AppData/Roaming";
        roots = {data / "PrismLauncher/java", data / ".minecraft/runtime"};
#elif defined(__APPLE__)
        static_cast<void>(launcher_data);
        const auto data = home / "Library/Application Support";
        roots = {
            data / "PrismLauncher/java",
            data / "minecraft/runtime",
            data.parent_path() / "Java/JavaVirtualMachines",
            "/Library/Java/JavaVirtualMachines"
        };
#else
        const auto data = launcher_data ? path(launcher_data) : home / ".local/share";
        roots = {
            data / "PrismLauncher/java",
            home / ".local/share/PrismLauncher/java",
            home / ".minecraft/runtime",
            home / ".var/app/org.prismlauncher.PrismLauncher/data/PrismLauncher/java",
            "/usr/lib/jvm"
        };
#endif
    }

    for (const auto& major : {17, 21, 25}) {
        const auto java = geometry / ("java-" + std::to_string(major)) / "bin" / launcher;

        if (std::filesystem::is_regular_file(java)) {
            return java;
        }

#ifdef __APPLE__
        const auto bundled_java = geometry / ("java-" + std::to_string(major)) / "Contents/Home/bin" / launcher;

        if (std::filesystem::is_regular_file(bundled_java)) {
            return bundled_java;
        }
#endif
    }

    for (const auto& root : roots) {
        std::error_code error;
        std::filesystem::recursive_directory_iterator files(root, std::filesystem::directory_options::skip_permission_denied, error);

        for (; !error && files != std::filesystem::recursive_directory_iterator{}; files.increment(error)) {
            if (files.depth() >= 5) {
                files.disable_recursion_pending();
            }

            const auto& file = files->path();

            if (file.filename() == launcher && file.parent_path().filename() == "bin" && files->is_regular_file(error)) {
                return file;
            }
        }
    }

    throw std::runtime_error("No local Java runtime was found for entity extraction.");
}

std::expected<void, std::string> prepare_entity_reference(const GeometryDatasetVersion& version, std::stop_token stop) {
    const auto installed = executable_directory();
    const auto geometry = local_geometry_directory();

    if (installed.empty() || geometry.empty()) {
        return std::unexpected("Installed entity extraction resources are unavailable.");
    }

    const std::array agents{
        installed / "m1tmc-agent.jar",
        installed.parent_path() / "share/m1tmc/m1tmc-agent.jar",
#ifdef __APPLE__
        installed.parent_path() / "Resources/m1tmc-agent.jar",
#endif
        installed / "geometry" == path(M1TMC_GEOMETRY_DEV_DIRECTORY) ? path(M1TMC_GEOMETRY_DEV_AGENT) : path{}
    };
    const auto agent = std::ranges::find_if(agents, [](const auto& candidate) {
        return !candidate.empty() && std::filesystem::is_regular_file(candidate);
    });

    if (agent == agents.end()) {
        return std::unexpected("Installed entity extraction resources are unavailable.");
    }

    const auto root = geometry.parent_path() / "entity-reference-work";
    std::filesystem::create_directories(root.parent_path());
    create_private_directory(root);

    const PreparationLock lock(root / (version.release + ".lock"));

    if (!lock.acquire(stop)) {
        return std::unexpected("Entity reference preparation was cancelled or timed out while waiting for another process.");
    }

    if (reload_local_entity_reference(version.protocol, version.release)) {
        return {};
    }

    std::random_device random;
    const auto workspace = root / (version.release + '-' + std::to_string(random()) + '-' + std::to_string(random()));

    if (!std::filesystem::create_directory(workspace)) {
        return std::unexpected("Could not create the entity extraction workspace.");
    }

    struct Cleanup {
        const path& directory;
        ~Cleanup() {
            std::error_code ignored;
            std::filesystem::remove_all(directory, ignored);
        }
    } cleanup{workspace};

    if (const auto request = write_entity_reference_request(workspace / "request.json", version.protocol, version.release); !request) {
        return request;
    }

    const auto java = bootstrap_java(installed, geometry);

    if (stop.stop_requested()) {
        return std::unexpected("Entity reference preparation cancelled.");
    }

    const std::vector<path> command{java, "-Xmx512m", "-cp", *agent, "com.m1tmc.agent.reference.EntityReferenceSetup", workspace, geometry, installed};
    auto process = run_process_tree(command, preparation_timeout, stop, diagnostic_limit);

    if (stop.stop_requested()) {
        return std::unexpected("Entity reference preparation cancelled.");
    }
    if (!process.exit_code) {
        return std::unexpected("Entity reference preparation timed out.");
    }
    if (*process.exit_code != 0) {
        const auto detail = diagnostics(std::move(process.output));
        return std::unexpected(detail.empty() ? "Entity reference extraction failed." : detail);
    }

    return publish_prepared_entity_reference(workspace / "EntityGeometry.json", version.protocol, version.release);
}

}

}
