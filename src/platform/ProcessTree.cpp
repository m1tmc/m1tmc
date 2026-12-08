// SPDX-License-Identifier: MPL-2.0

#include "platform/ProcessTree.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace m1tmc {

namespace {

using std::filesystem::path;
using namespace std::chrono_literals;

constexpr auto poll_interval = 10ms;

#ifdef _WIN32

struct Handle {
    HANDLE value = nullptr;

    ~Handle() {
        if (value && value != INVALID_HANDLE_VALUE) {
            CloseHandle(value);
        }
    }
};

std::wstring quote(const path& argument) {
    std::wstring result = L"\"";
    std::size_t backslashes = 0;

    for (const auto c : argument.native()) {
        if (c == L'\\') {
            ++backslashes;
            continue;
        }

        result.append(c == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
        backslashes = 0;
        result += c;
    }

    result.append(backslashes * 2, L'\\');
    return result + L'"';
}

using PipeReader = HANDLE;

std::size_t read_output(PipeReader input, char* buffer, std::size_t capacity) {
    DWORD available = 0;
    DWORD count = 0;
    if (PeekNamedPipe(input, nullptr, 0, nullptr, &available, nullptr) && available) {
        ReadFile(input, buffer, std::min(static_cast<DWORD>(capacity), available), &count, nullptr);
    }

    return count;
}

#else

struct Pipe {
    int descriptors[2]{-1, -1};

    ~Pipe() {
        for (const auto fd : descriptors) {
            if (fd >= 0) {
                close(fd);
            }
        }
    }
};

using PipeReader = int;

std::size_t read_output(PipeReader input, char* buffer, std::size_t capacity) {
    ssize_t count;
    do {
        count = read(input, buffer, capacity);
    } while (count < 0 && errno == EINTR);

    return count > 0 ? static_cast<std::size_t>(count) : 0;
}

#endif

bool drain_output(PipeReader input, std::string& tail, std::size_t limit) {
    std::array<char, 8192> buffer;
    constexpr std::size_t poll_bytes = 65536;

    for (std::size_t total = 0; total < poll_bytes;) {
        const auto count = read_output(input, buffer.data(), buffer.size());
        if (!count) {
            return false;
        }

        const auto kept = std::min(count, limit);
        if (tail.size() > limit - kept) {
            tail.erase(0, tail.size() - (limit - kept));
        }

        tail.append(buffer.data() + count - kept, kept);
        total += count;
    }

    return true;
}

}

ProcessTreeResult run_process_tree(const std::vector<path>& command, std::chrono::milliseconds timeout, std::stop_token stop, std::size_t output_limit) {
    ProcessTreeResult result;
    result.output.reserve(output_limit);
    const auto deadline = std::chrono::steady_clock::now() + timeout;

    if (stop.stop_requested()) {
        return result;
    }
    if (command.empty() || command.front().empty()) {
        throw std::invalid_argument("Missing process executable.");
    }

#ifdef _WIN32
    std::wstring arguments;
    for (const auto& value : command) {
        if (!arguments.empty()) {
            arguments += L' ';
        }
        arguments += quote(value);
    }

    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    Handle reader, writer;
    Handle input{CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    Handle job{CreateJobObjectW(nullptr, nullptr)};
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;

    if (
        input.value == INVALID_HANDLE_VALUE ||
        !job.value ||
        !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) ||
        !CreatePipe(&reader.value, &writer.value, &security, 0) ||
        !SetHandleInformation(reader.value, HANDLE_FLAG_INHERIT, 0)
    ) {
        throw std::runtime_error("Could not configure the local process.");
    }

    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> storage(size);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdOutput = writer.value;
    startup.StartupInfo.hStdError = writer.value;
    startup.StartupInfo.hStdInput = input.value;
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());

    if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size)) {
        throw std::runtime_error("Could not configure local process handles.");
    }

    HANDLE inherited[]{writer.value, input.value};
    PROCESS_INFORMATION process{};
    const auto started = UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited), nullptr, nullptr) &&
        CreateProcessW(nullptr, arguments.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &startup.StartupInfo, &process);
    DeleteProcThreadAttributeList(startup.lpAttributeList);

    if (!started) {
        throw std::runtime_error("Could not start the local process.");
    }

    Handle controller{process.hProcess};
    Handle thread{process.hThread};

    if (!AssignProcessToJobObject(job.value, controller.value) || ResumeThread(thread.value) == static_cast<DWORD>(-1)) {
        TerminateProcess(controller.value, 1);
        WaitForSingleObject(controller.value, INFINITE);
        throw std::runtime_error("Could not start the local process in its job.");
    }

    while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline) {
        const auto more = drain_output(reader.value, result.output, output_limit);
        const auto waited = WaitForSingleObject(controller.value, more ? 0 : static_cast<DWORD>(poll_interval.count()));

        if (waited != WAIT_TIMEOUT) {
            DWORD exit_code;
            if (waited == WAIT_OBJECT_0 && GetExitCodeProcess(controller.value, &exit_code)) {
                result.exit_code = static_cast<int>(exit_code);
            }
            break;
        }
    }

    if (!TerminateJobObject(job.value, 1)) {
        throw std::runtime_error("Could not terminate the local process job.");
    }

    for (;;) {
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting{};
        if (!QueryInformationJobObject(job.value, JobObjectBasicAccountingInformation, &accounting, sizeof(accounting), nullptr)) {
            throw std::runtime_error("Could not confirm local process job termination.");
        }
        if (!accounting.ActiveProcesses) {
            break;
        }

        std::this_thread::sleep_for(poll_interval);
    }

    while (drain_output(reader.value, result.output, output_limit)) {
    }
#else
    std::vector<char*> argv;
    for (const auto& word : command) {
        argv.push_back(const_cast<char*>(word.c_str()));
    }
    argv.push_back(nullptr);

    Pipe output;
    if (pipe(output.descriptors) < 0) {
        throw std::runtime_error("Could not create the local process output pipe.");
    }

    for (auto& fd : output.descriptors) {
        const int private_fd = fcntl(fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
        if (private_fd < 0) {
            throw std::runtime_error("Could not configure the local process output pipe.");
        }

        close(fd);
        fd = private_fd;
    }

    const int reader = output.descriptors[0];
    const int writer = output.descriptors[1];
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attributes;

    if (fcntl(reader, F_SETFL, O_NONBLOCK) < 0 || posix_spawn_file_actions_init(&actions) != 0) {
        throw std::runtime_error("Could not configure the local process.");
    }
    if (posix_spawnattr_init(&attributes) != 0) {
        posix_spawn_file_actions_destroy(&actions);
        throw std::runtime_error("Could not configure the local process.");
    }

    pid_t process = -1;
    const bool started = posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0) == 0 &&
        posix_spawn_file_actions_adddup2(&actions, writer, STDOUT_FILENO) == 0 &&
        posix_spawn_file_actions_adddup2(&actions, writer, STDERR_FILENO) == 0 &&
        posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP) == 0 &&
        posix_spawnattr_setpgroup(&attributes, 0) == 0 &&
        posix_spawnp(&process, argv.front(), &actions, &attributes, argv.data(), environ) == 0;

    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);

    if (!started) {
        throw std::runtime_error("Could not start the local process.");
    }

    while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline) {
        const bool more = drain_output(reader, result.output, output_limit);
        siginfo_t status{};
        if (waitid(P_PID, process, &status, WEXITED | WNOHANG | WNOWAIT) < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == ECHILD) {
                throw std::runtime_error("Lost ownership of the local process.");
            }
            break;
        }
        if (status.si_pid == process) {
            result.exit_code = status.si_code == CLD_EXITED ? status.si_status : 1;
            break;
        }
        if (!more) {
            std::this_thread::sleep_for(poll_interval);
        }
    }

    const int signalled = kill(-process, SIGKILL);
    const int signal_error = errno;
    int status;
    pid_t reaped;
    do {
        reaped = waitpid(process, &status, 0);
    } while (reaped < 0 && errno == EINTR);

    if ((signalled < 0 && signal_error != ESRCH) || reaped != process) {
        throw std::runtime_error("Could not confirm local process group termination.");
    }

    while (drain_output(reader, result.output, output_limit)) {
    }
#endif

    return result;
}

}
