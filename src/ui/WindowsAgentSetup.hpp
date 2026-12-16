// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "platform/Files.hpp"
#include "ui/localization/Localization.hpp"

#include <windows.h>

#include <filesystem>
#include <string>

namespace m1tmc {

inline bool windows_java_argument_fits(const std::filesystem::path& file) {
    DWORD page = 0;
    const auto available = GetLocaleInfoEx(LOCALE_NAME_SYSTEM_DEFAULT, LOCALE_IDEFAULTANSICODEPAGE | LOCALE_RETURN_NUMBER, reinterpret_cast<wchar_t*>(&page), sizeof(page) / sizeof(wchar_t));
    if (!available || !page || page == CP_UTF8) {
        return file.u8string().size() < MAX_PATH;
    }

    BOOL substituted = FALSE;
    const auto bytes = WideCharToMultiByte(page, WC_NO_BEST_FIT_CHARS, file.c_str(), -1, nullptr, 0, nullptr, &substituted);
    return bytes > 0 && bytes <= MAX_PATH && !substituted;
}

inline std::string windows_agent_setup_warning(const std::filesystem::path& socket) {
    const auto automatic = default_agent_socket();
    const auto& endpoint = socket.empty() ? automatic : socket;
    if (endpoint.u8string().size() > 107 || (endpoint != automatic && !windows_java_argument_fits(endpoint))) {
        return community_messages().text("tui.connection.agent_socket_path");
    }

    static const bool compatible = [] {
        std::wstring name(32768, L'\0');
        const auto size = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
        if (!size || size >= name.size()) {
            return false;
        }

        name.resize(size);
        const auto jar = std::filesystem::path(name).parent_path().parent_path() / "share/m1tmc/m1tmc-agent.jar";
        return jar.native().find(L'=') == std::wstring::npos && windows_java_argument_fits(jar);
    }();
    return compatible ? std::string{} : community_messages().text("tui.connection.agent_jar_path");
}

}
