// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "agent/AgentSocketTestSupport.hpp"
#include "platform/Files.hpp"

#include <fstream>
#include <iterator>

#ifdef _WIN32
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#endif

namespace {

using m1tmc::test::require;
using std::filesystem::path;

std::string contents(const path& file) {
    std::ifstream input(file, std::ios::binary);

    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

void test_agent_socket_path_inspection(const path& directory) {
    const auto file = directory / "agent.sock";

    require(!m1tmc::test::agent_socket_path_exists(file) && !m1tmc::test::is_agent_socket(file), "A missing endpoint must be reported as absent.");
    {
        std::ofstream output(file);
        output << "replacement";

        require(output.good(), "The fixture must create an endpoint replacement.");
    }

    require(m1tmc::test::agent_socket_path_exists(file) && !m1tmc::test::is_agent_socket(file), "An unrelated file must exist without being identified as an agent socket.");
    require(std::filesystem::remove(file) && !m1tmc::test::agent_socket_path_exists(file), "Removing the fixture must make the path absent.");
}

void verify_private_file(const path& file) {
#ifdef _WIN32
    PSID owner = nullptr;
    PACL acl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;

    const auto result = GetNamedSecurityInfoW(file.c_str(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner, nullptr, &acl, nullptr, &descriptor);

    require(
        result == ERROR_SUCCESS &&
        owner &&
        acl &&
        acl->AceCount > 0,
        "Private saves must have an owner and a nonempty ACL."
    );
    bool private_acl = true;

    for (DWORD index = 0; index < acl->AceCount; ++index) {
        void* entry = nullptr;

        require(GetAce(acl, index, &entry), "Private-file ACL entries must be readable.");

        const auto* ace = static_cast<const ACCESS_ALLOWED_ACE*>(entry);
        private_acl = private_acl && ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE && EqualSid(owner, const_cast<DWORD*>(&ace->SidStart));
    }

    LocalFree(descriptor);

    require(private_acl, "Private saves must not grant access to other Windows identities.");
#else
    const auto permissions = std::filesystem::status(file).permissions();

    require((permissions & std::filesystem::perms::all) == (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write), "Private saves must be owner-only.");
#endif
}

void test_files(const path& directory) {
    const auto file = directory / path(u8"settings space-商.json");

    require(m1tmc::atomic_save(file, "first").has_value(), "Private atomic saves must support Unicode and spaces.");
    verify_private_file(file);

    const auto saved = m1tmc::atomic_save(file, "replacement");

    require(saved.has_value(), saved ? "" : saved.error());
    require(contents(file) == "replacement", "Atomic saves must replace existing files on either platform.");

    const auto blocked = directory / "directory";
    std::filesystem::create_directory(blocked);

    require(!m1tmc::atomic_save(blocked, "invalid"), "An unsuccessful replacement must report failure.");
    require(contents(file) == "replacement" && std::filesystem::is_directory(blocked), "Failed saves must preserve unrelated files and directories.");
    require(std::distance(std::filesystem::directory_iterator(directory), std::filesystem::directory_iterator{}) == 2, "Successful and unsuccessful saves must remove their temporary files.");
    m1tmc::create_private_directory(directory);
}

#ifdef _WIN32
void test_agent_socket_path_errors(const path& directory) {
    const auto invalid = directory / L"invalid|agent.sock";

    for (const auto inspect : {m1tmc::test::agent_socket_path_exists, m1tmc::test::is_agent_socket}) {
        std::error_code error;

        try {
            inspect(invalid);
        } catch (const std::system_error& failure) {
            error = failure.code();
        }

        require(error == std::error_code(ERROR_INVALID_NAME, std::system_category()), "An unexpected endpoint inspection error must propagate instead of reporting an absent socket.");
    }
}

void test_shared_socket_directory(const path& directory) {
    const auto shared = directory / "shared";
    std::filesystem::create_directory(shared);
    PSECURITY_DESCRIPTOR descriptor = nullptr;

    require(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;OICI;FA;;;WD)", SDDL_REVISION_1, &descriptor, nullptr), "The ACL fixture must create a shared directory ACL.");
    BOOL present = FALSE;
    BOOL defaulted = FALSE;
    PACL acl = nullptr;
    GetSecurityDescriptorDacl(descriptor, &present, &acl, &defaulted);

    const auto result = SetNamedSecurityInfoW(const_cast<wchar_t*>(shared.c_str()), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, acl, nullptr);
    LocalFree(descriptor);

    require(result == ERROR_SUCCESS, "The fixture must apply the shared ACL.");
    bool rejected = false;

    try {
        m1tmc::create_private_directory(shared);
    } catch (const std::exception&) {
        rejected = true;
    }

    require(rejected, "Agent IPC must reject directories accessible to other Windows identities.");
}
#endif

}

int main() {
    const auto directory = m1tmc::test::temporary_directory("m1f-");

    try {
        test_files(directory);
        test_agent_socket_path_inspection(directory);
#ifdef _WIN32
        test_agent_socket_path_errors(directory);
        test_shared_socket_directory(directory);
#endif
    } catch (...) {
        std::filesystem::remove_all(directory);
        throw;
    }

    std::filesystem::remove_all(directory);
}
