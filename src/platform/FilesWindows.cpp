// SPDX-License-Identifier: MPL-2.0

#include "platform/Files.hpp"

#include <windows.h>
#include <aclapi.h>
#include <bcrypt.h>
#include <sddl.h>

#include <algorithm>
#include <array>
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
        check_windows(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
            reinterpret_cast<PSECURITY_DESCRIPTOR*>(&descriptor.value), nullptr), "Could not create a private Windows ACL");
        attributes = {sizeof(SECURITY_ATTRIBUTES), descriptor.value, FALSE};
    }

    PSID owner() const {
        return reinterpret_cast<const TOKEN_USER*>(user.data())->User.Sid;
    }

    void verify_private_access(HANDLE object, const char* object_name, bool directory) const {
        PSID object_owner = nullptr;
        PACL acl = nullptr;
        LocalMemory descriptor;
        const DWORD result = GetSecurityInfo(object, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
            &object_owner, nullptr, &acl, nullptr, reinterpret_cast<PSECURITY_DESCRIPTOR*>(&descriptor.value));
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
        check_windows(AccessCheck(descriptor.value, client.value, FILE_WRITE_DATA, &mapping, &privileges, &privilege_size, &granted, &allowed),
            "Could not check the effective agent IPC permissions");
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
        const BOOL encoded = ConvertSecurityDescriptorToStringSecurityDescriptorA(security, SDDL_REVISION_1,
            OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &text, nullptr);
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
        output.value = CreateFileW(temporary.file.c_str(), GENERIC_WRITE, 0, &security.attributes, CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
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
        const HANDLE written = std::exchange(output.value, INVALID_HANDLE_VALUE);
        check_windows(CloseHandle(written), "Could not close the temporary file");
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
    folder.value = CreateFileW(directory.c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    check_windows(folder.value != INVALID_HANDLE_VALUE, "Could not inspect the agent socket directory");
    BY_HANDLE_FILE_INFORMATION information{};
    check_windows(GetFileInformationByHandle(folder.value, &information), "Could not inspect the agent socket directory");
    if (!(information.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (information.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        throw std::runtime_error("Agent socket directory must be a real directory, not a reparse point");
    }
    security.verify_private_access(folder.value, "Agent socket directory", true);
}

struct AgentSocketFile::State {
    path file;
    HANDLE handle = INVALID_HANDLE_VALUE;
};

AgentSocketFile::AgentSocketFile(path file) : state(std::make_unique<State>()) {
    state->file = std::move(file);
}

AgentSocketFile::~AgentSocketFile() {
    remove();
}

void AgentSocketFile::prepare() {
    create_private_directory(state->file.parent_path());
}

void AgentSocketFile::claim() {
    Handle socket;
    socket.value = CreateFileW(state->file.c_str(), DELETE | READ_CONTROL | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    check_windows(socket.value != INVALID_HANDLE_VALUE, "Could not claim the bound agent socket");
    FILE_ATTRIBUTE_TAG_INFO tag{};
    check_windows(GetFileInformationByHandleEx(socket.value, FileAttributeTagInfo, &tag, sizeof(tag)), "Could not inspect the bound agent socket");
    if (tag.ReparseTag != IO_REPARSE_TAG_AF_UNIX) {
        throw std::runtime_error("Agent socket path was replaced during startup");
    }
    state->handle = std::exchange(socket.value, INVALID_HANDLE_VALUE);
    PrivateSecurity security;
    security.verify_private_access(state->handle, "Agent socket endpoint", false);
}

void AgentSocketFile::remove() {
    if (state->handle == INVALID_HANDLE_VALUE) {
        return;
    }
    FILE_DISPOSITION_INFO disposition{TRUE};
    SetFileInformationByHandle(state->handle, FileDispositionInfo, &disposition, sizeof(disposition));
    CloseHandle(std::exchange(state->handle, INVALID_HANDLE_VALUE));
}

}
