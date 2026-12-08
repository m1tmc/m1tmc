// SPDX-License-Identifier: MPL-2.0

#include "platform/Files.hpp"
#include "platform/AgentSocketRecord.hpp"

#include <windows.h>
#include <aclapi.h>
#include <bcrypt.h>
#include <sddl.h>

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

namespace m1tmc {

using std::expected;
using std::string;
using std::string_view;
using std::unexpected;
using std::filesystem::path;

namespace {

void check_windows(bool success, const char* message) {
    if (!success) {
        throw std::system_error(GetLastError(), std::system_category(), message);
    }
}

struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;

    ~Handle() {
        if (value != INVALID_HANDLE_VALUE) {
            CloseHandle(value);
        }
    }
};

struct LocalMemory {
    void* value = nullptr;

    ~LocalMemory() {
        LocalFree(value);
    }
};

string sid_text(PSID sid) {
    if (!sid) {
        return "missing";
    }

    LPSTR text = nullptr;

    if (!ConvertSidToStringSidA(sid, &text)) {
        return "unreadable";
    }

    LocalMemory encoded{text};
    return text;
}

class PrivateSecurity {
public:
    PrivateSecurity() {
        Handle token;
        check_windows(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.value), "Could not inspect the current Windows user");

        DWORD bytes = 0;
        GetTokenInformation(token.value, TokenUser, nullptr, 0, &bytes);
        user.resize(bytes);
        check_windows(GetTokenInformation(token.value, TokenUser, user.data(), bytes, &bytes), "Could not read the current Windows user");

        LPWSTR sid = nullptr;
        check_windows(ConvertSidToStringSidW(owner(), &sid), "Could not encode the current Windows user");
        LocalMemory encoded{sid};

        const std::wstring sddl = std::wstring(L"O:") + sid + L"D:P(A;OICI;FA;;;" + sid + L")";
        check_windows(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, reinterpret_cast<PSECURITY_DESCRIPTOR*>(&descriptor.value), nullptr), "Could not create a private Windows ACL");
        attributes = {sizeof(SECURITY_ATTRIBUTES), descriptor.value, FALSE};
    }

    PSID owner() const {
        return reinterpret_cast<const TOKEN_USER*>(user.data())->User.Sid;
    }

    void verify_private_access(HANDLE object, const char* object_name, bool directory) const {
        PSID object_owner = nullptr;
        PACL acl = nullptr;
        LocalMemory descriptor;
        const DWORD result = GetSecurityInfo(object, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &object_owner, nullptr, &acl, nullptr, reinterpret_cast<PSECURITY_DESCRIPTOR*>(&descriptor.value));

        if (result != ERROR_SUCCESS) {
            throw std::system_error(result, std::system_category(), string("Could not read the ") + object_name + " ACL");
        }

        if (!object_owner || !trusted_identity(object_owner)) {
            reject(object_name, "Untrusted or missing owner SID", object_owner, descriptor.value);
        }

        if (!acl) {
            reject(object_name, "Missing or null DACL", object_owner, descriptor.value);
        }

        if (!acl->AceCount) {
            reject(object_name, "Empty DACL", object_owner, descriptor.value);
        }

        for (DWORD index = 0; index < acl->AceCount; ++index) {
            void* entry = nullptr;
            check_windows(GetAce(acl, index, &entry), "Could not inspect the agent IPC ACL");
            const auto* header = static_cast<const ACE_HEADER*>(entry);

            if ((!directory && (header->AceFlags & INHERIT_ONLY_ACE)) || header->AceType == ACCESS_DENIED_ACE_TYPE) {
                continue;
            }

            if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) {
                reject(object_name, "Unsupported ACE type at index " + std::to_string(index), object_owner, descriptor.value);
            }

            const auto* ace = static_cast<const ACCESS_ALLOWED_ACE*>(entry);

            if (!trusted_identity(const_cast<DWORD*>(&ace->SidStart))) {
                DWORD access = ace->Mask;
                GENERIC_MAPPING mapping{FILE_GENERIC_READ, FILE_GENERIC_WRITE, FILE_GENERIC_EXECUTE, FILE_ALL_ACCESS};
                MapGenericMask(&access, &mapping);
                constexpr DWORD metadata_access = READ_CONTROL | SYNCHRONIZE | FILE_READ_ATTRIBUTES | FILE_READ_EA;

                if (access & ~metadata_access) {
                    reject(object_name, "Unsafe access grant at ACE index " + std::to_string(index), object_owner, descriptor.value);
                }
            }
        }

        Handle token;
        Handle client;
        check_windows(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &token.value), "Could not inspect the current Windows token");
        check_windows(DuplicateToken(token.value, SecurityImpersonation, &client.value), "Could not create an agent IPC access-check token");

        GENERIC_MAPPING mapping{FILE_GENERIC_READ, FILE_GENERIC_WRITE, FILE_GENERIC_EXECUTE, FILE_ALL_ACCESS};
        PRIVILEGE_SET privileges{};
        DWORD privilege_size = sizeof(privileges);
        DWORD granted = 0;
        BOOL allowed = FALSE;
        check_windows(AccessCheck(descriptor.value, client.value, FILE_WRITE_DATA, &mapping, &privileges, &privilege_size, &granted, &allowed), "Could not check the effective agent IPC permissions");

        if (!allowed) {
            reject(object_name, "Current user has no effective write access", object_owner, descriptor.value);
        }
    }

    SECURITY_ATTRIBUTES attributes{};

private:
    bool trusted_identity(PSID sid) const {
        return EqualSid(sid, owner()) || IsWellKnownSid(sid, WinLocalSystemSid) || IsWellKnownSid(sid, WinBuiltinAdministratorsSid);
    }

    [[noreturn]] void reject(const char* object_name, const string& reason, PSID object_owner, PSECURITY_DESCRIPTOR security) const {
        LPSTR text = nullptr;
        const BOOL encoded = ConvertSecurityDescriptorToStringSecurityDescriptorA(security, SDDL_REVISION_1, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &text, nullptr);
        LocalMemory description{text};

        throw std::runtime_error(string(object_name) + ": " + reason + "; current_user_sid=" + sid_text(owner()) +
            "; owner_sid=" + sid_text(object_owner) + "; acl_sddl=" + (encoded ? text : "unavailable"));
    }

    std::vector<unsigned char> user;
    LocalMemory descriptor;
};

path local_app_data() {
    const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);

    if (!size) {
        return {};
    }

    std::wstring value(size, L'\0');
    const DWORD count = GetEnvironmentVariableW(L"LOCALAPPDATA", value.data(), size);

    if (!count || count >= size) {
        return {};
    }

    value.resize(count);
    const path directory(value);
    return directory.is_absolute() ? directory : path{};
}

struct TemporaryFile {
    path file;
    bool created = false;

    ~TemporaryFile() {
        if (created) {
            std::error_code ignored;
            std::filesystem::remove(file, ignored);
        }
    }
};

}

path configuration_directory() {
    const auto directory = local_app_data();
    return directory.empty() ? path{} : directory / L"m1tmc";
}

path data_directory() {
    return configuration_directory();
}

path default_agent_socket() {
    const auto directory = configuration_directory();
    return directory.empty() ? path{} : directory / L"run/agent.sock";
}

expected<void, string> atomic_save(const path& file, string_view data) {
    try {
        if (!file.parent_path().empty()) {
            std::filesystem::create_directories(file.parent_path());
        }

        PrivateSecurity security;
        std::array<unsigned char, 16> random{};

        if (BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
            return unexpected("Could not generate a private temporary filename.");
        }

        std::wstring suffix = L".save-";

        for (const auto value : random) {
            suffix += L"0123456789abcdef"[value >> 4];
            suffix += L"0123456789abcdef"[value & 15];
        }

        TemporaryFile temporary{file.parent_path() / (file.filename().wstring() + suffix)};
        Handle output;
        output.value = CreateFileW(temporary.file.c_str(), GENERIC_WRITE, 0, &security.attributes, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        check_windows(output.value != INVALID_HANDLE_VALUE, "Could not create a private temporary file");
        temporary.created = true;

        std::size_t offset = 0;

        while (offset < data.size()) {
            const auto count = static_cast<DWORD>(std::min<std::size_t>(data.size() - offset, 1024 * 1024));
            DWORD written = 0;
            check_windows(WriteFile(output.value, data.data() + offset, count, &written, nullptr), "Could not write the temporary file");

            if (!written) {
                return unexpected("Could not complete the file write; previous contents were kept.");
            }

            offset += written;
        }

        check_windows(FlushFileBuffers(output.value), "Could not flush the temporary file");
        const HANDLE output_handle = std::exchange(output.value, INVALID_HANDLE_VALUE);
        check_windows(CloseHandle(output_handle), "Could not close the temporary file");

        check_windows(MoveFileExW(temporary.file.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH), "Could not replace the file");

        return {};
    } catch (const std::exception& error) {
        return unexpected(error.what());
    }
}

void create_private_directory(const path& directory) {
    if (directory.empty() || !directory.is_absolute()) {
        throw std::runtime_error("Agent socket requires an absolute path in a private directory");
    }

    const auto drive = directory.root_name().native();

    if (drive.size() != 2 || drive[1] != L':' || GetDriveTypeW(directory.root_path().c_str()) == DRIVE_REMOTE) {
        throw std::runtime_error("Agent socket requires a short local drive path, not a network location");
    }

    std::filesystem::create_directories(directory.parent_path());
    PrivateSecurity security;

    if (!CreateDirectoryW(directory.c_str(), &security.attributes) && GetLastError() != ERROR_ALREADY_EXISTS) {
        check_windows(false, "Could not create the private agent socket directory");
    }

    Handle folder;
    folder.value = CreateFileW(directory.c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    check_windows(folder.value != INVALID_HANDLE_VALUE, "Could not inspect the agent socket directory");

    BY_HANDLE_FILE_INFORMATION information{};
    check_windows(GetFileInformationByHandle(folder.value, &information), "Could not inspect the agent socket directory");

    if (!(information.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (information.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        throw std::runtime_error("Agent socket directory must be a real directory, not a reparse point");
    }

    security.verify_private_access(folder.value, "Agent socket directory", true);
}

namespace {

constexpr DWORD socket_open_flags = FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS;
constexpr DWORD socket_share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

string file_identity(HANDLE socket) {
    FILE_ID_INFO id{};
    BY_HANDLE_FILE_INFORMATION info{};
    check_windows(GetFileInformationByHandleEx(socket, FileIdInfo, &id, sizeof(id)), "Could not inspect the agent socket file ID");
    check_windows(GetFileInformationByHandle(socket, &info), "Could not inspect the agent socket timestamps");

    string result = std::to_string(id.VolumeSerialNumber) + " " + std::to_string(info.ftLastWriteTime.dwHighDateTime) + " " +
        std::to_string(info.ftLastWriteTime.dwLowDateTime) + " ";

    for (const auto value : id.FileId.Identifier) {
        result += "0123456789abcdef"[value >> 4];
        result += "0123456789abcdef"[value & 15];
    }
    return result;
}

string socket_identity(HANDLE socket) {
    FILE_ATTRIBUTE_TAG_INFO tag{};
    check_windows(GetFileInformationByHandleEx(socket, FileAttributeTagInfo, &tag, sizeof(tag)), "Could not inspect the agent socket type");

    if (tag.ReparseTag != IO_REPARSE_TAG_AF_UNIX || (tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        return {};
    }

    return file_identity(socket);
}

string read_receipt(const path& file) {
    const auto receipt = AgentSocketRecord::record_path(file);
    Handle input;
    input.value = CreateFileW(receipt.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (input.value == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND) {
            return {};
        }
        throw std::system_error(error, std::system_category(), "Could not read agent socket ownership");
    }

    BY_HANDLE_FILE_INFORMATION info{};
    check_windows(GetFileInformationByHandle(input.value, &info), "Could not inspect the agent socket ownership record");
    if ((info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) || info.nNumberOfLinks != 1) {
        throw std::runtime_error("Agent socket ownership record must be a private regular file");
    }
    PrivateSecurity{}.verify_private_access(input.value, "Agent socket ownership record", false);

    std::array<char, AgentSocketRecord::maximum_size + 1> bytes{};
    DWORD count = 0;
    check_windows(ReadFile(input.value, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr), "Could not read the agent socket ownership record");
    if (!count || count > AgentSocketRecord::maximum_size) {
        throw std::runtime_error("Unrecognized agent socket ownership file: " + receipt.string());
    }
    return string(bytes.data(), count);
}

void remove_socket(const path& file, const string& identity, bool verify_access) {
    Handle socket;
    socket.value = CreateFileW(file.c_str(), FILE_READ_ATTRIBUTES | READ_CONTROL, socket_share, nullptr, OPEN_EXISTING, socket_open_flags, nullptr);
    if (socket.value == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            return;
        }
        throw std::system_error(error, std::system_category(), "Could not inspect agent socket " + file.string());
    }
    if (socket_identity(socket.value) != identity) {
        return;
    }

    Handle deletion;
    deletion.value = CreateFileW(file.c_str(), DELETE | FILE_READ_ATTRIBUTES | READ_CONTROL, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, socket_open_flags, nullptr);
    check_windows(deletion.value != INVALID_HANDLE_VALUE, "Could not open the recorded agent socket for deletion");
    if (socket_identity(deletion.value) != identity) {
        return;
    }
    if (verify_access) {
        PrivateSecurity{}.verify_private_access(deletion.value, "Agent socket endpoint", false);
    }

    FILE_DISPOSITION_INFO_EX disposition{FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS};
    if (!SetFileInformationByHandle(deletion.value, FileDispositionInfoEx, &disposition, sizeof(disposition))) {
        const auto error = GetLastError();
        if (error != ERROR_NOT_SUPPORTED && error != ERROR_INVALID_PARAMETER && error != ERROR_INVALID_FUNCTION) {
            throw std::system_error(error, std::system_category(), "Could not remove the recorded agent socket");
        }

        FILE_DISPOSITION_INFO legacy{TRUE};
        check_windows(SetFileInformationByHandle(deletion.value, FileDispositionInfo, &legacy, sizeof(legacy)), "Could not remove the recorded agent socket");
    }

    CloseHandle(std::exchange(deletion.value, INVALID_HANDLE_VALUE));
    CloseHandle(std::exchange(socket.value, INVALID_HANDLE_VALUE));
    Handle remaining;
    remaining.value = CreateFileW(file.c_str(), FILE_READ_ATTRIBUTES, socket_share, nullptr, OPEN_EXISTING, socket_open_flags, nullptr);
    if (remaining.value == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            return;
        }
        throw std::system_error(error, std::system_category(), "Could not verify removal of agent socket " + file.string());
    }
    if (socket_identity(remaining.value) == identity) {
        throw std::runtime_error("The agent socket still occupies " + file.string() + " after the deletion request");
    }
}

}

struct AgentSocketFile::State {
    path file;
    path stage;
    string identity;
    string lock_id;
    string receipt;
    Handle lock;
    bool published = false;

    void save_receipt(const string& bytes) {
        if (read_receipt(file) != receipt) {
            throw std::runtime_error("Agent socket ownership record was replaced");
        }
        AgentSocketRecord::save(file, bytes);
        receipt = bytes;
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
    create_private_directory(state->file.parent_path());
    const path lock_file = state->file.native() + L".lock";

    PrivateSecurity security;
    state->lock.value = CreateFileW(lock_file.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, &security.attributes, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (state->lock.value == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        const auto reason = error == ERROR_SHARING_VIOLATION ? "Agent socket ownership lock is in use. Stop the other listener or choose a separate private path" : "Could not open the agent socket ownership lock";
        throw std::system_error(error, std::system_category(), reason);
    }

    BY_HANDLE_FILE_INFORMATION info{};
    check_windows(GetFileInformationByHandle(state->lock.value, &info), "Could not inspect the agent socket ownership lock");
    if ((info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) || info.nNumberOfLinks != 1) {
        throw std::runtime_error("Agent socket ownership lock must be a private regular file");
    }
    security.verify_private_access(state->lock.value, "Agent socket ownership lock", false);

    if (info.nFileSizeHigh || info.nFileSizeLow) {
        throw std::runtime_error("Unrecognized agent socket ownership lock: " + lock_file.string());
    }

    state->lock_id = file_identity(state->lock.value);
    state->receipt = read_receipt(state->file);
    if (!state->receipt.empty() && state->receipt != AgentSocketRecord::idle) {
        const auto record = AgentSocketRecord::decode(state->receipt);
        if (record.lock_id != state->lock_id || record.name.empty() || record.identity.empty()) {
            throw std::runtime_error("Agent socket ownership record does not match the endpoint lock");
        }

        const auto stage = state->file.parent_path() / record.name;
        remove_socket(state->file, record.identity, true);
        remove_socket(stage, record.identity, true);
        state->save_receipt(string(AgentSocketRecord::idle));
    }

    state->stage = AgentSocketRecord::new_stage(state->file, maximum_path_bytes);
    return state->stage;
}

void AgentSocketFile::claim() {
    Handle socket;
    socket.value = CreateFileW(state->stage.c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES, socket_share, nullptr, OPEN_EXISTING, socket_open_flags, nullptr);
    check_windows(socket.value != INVALID_HANDLE_VALUE, "Could not claim the bound agent socket");

    state->identity = socket_identity(socket.value);
    if (state->identity.empty()) {
        throw std::runtime_error("Agent socket path was replaced during startup");
    }
    PrivateSecurity{}.verify_private_access(socket.value, "Agent socket endpoint", false);

    state->save_receipt(AgentSocketRecord{state->lock_id, state->stage.filename().string(), state->identity}.encode());
}

void AgentSocketFile::publish() {
    Handle socket;
    socket.value = CreateFileW(state->stage.c_str(), DELETE | FILE_READ_ATTRIBUTES, socket_share, nullptr, OPEN_EXISTING, socket_open_flags, nullptr);
    check_windows(socket.value != INVALID_HANDLE_VALUE, "Could not open the agent socket for publication");
    if (socket_identity(socket.value) != state->identity) {
        throw std::runtime_error("Agent socket changed before publication");
    }

    const auto bytes = static_cast<DWORD>(state->file.native().size() * sizeof(wchar_t));
    std::vector<unsigned char> data(sizeof(FILE_RENAME_INFO) + bytes);
    auto* rename = reinterpret_cast<FILE_RENAME_INFO*>(data.data());
    rename->ReplaceIfExists = FALSE;
    rename->FileNameLength = bytes;
    std::copy(state->file.native().begin(), state->file.native().end(), rename->FileName);
    check_windows(SetFileInformationByHandle(socket.value, FileRenameInfo, rename, static_cast<DWORD>(data.size())), "Could not publish agent socket. Check the existing entry or choose a separate private path");
    state->published = true;
}

void AgentSocketFile::remove() {
    if (!state->identity.empty()) {
        remove_socket(state->published ? state->file : state->stage, state->identity, false);
        if (!state->receipt.empty() && state->receipt != AgentSocketRecord::idle) {
            state->save_receipt(string(AgentSocketRecord::idle));
        }
        state->identity.clear();
    }
    if (state->lock.value != INVALID_HANDLE_VALUE) {
        CloseHandle(std::exchange(state->lock.value, INVALID_HANDLE_VALUE));
    }
}

}
