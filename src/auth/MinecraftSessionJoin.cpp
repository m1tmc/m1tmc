#include "auth/MinecraftSessionJoin.hpp"

#include <curl/curl.h>
#include <nlohmann/json.hpp>

#include <expected>
#include <memory>
#include <string>
#include <string_view>

namespace m1tmc {

using nlohmann::json;
using std::expected;
using std::string;
using std::string_view;
using std::unexpected;
using std::unique_ptr;

namespace {

constexpr string_view SESSION_JOIN_URL = "https://sessionserver.mojang.com/session/minecraft/join";

struct CurlHandleDeleter {
    void operator()(CURL* curl_handle) const {
        if (curl_handle != nullptr) {
            curl_easy_cleanup(curl_handle);
        }
    }
};

using CurlHandle = unique_ptr<CURL, CurlHandleDeleter>;

}

expected<void, SessionJoinError> join_minecraft_session(const MinecraftSession& session, string_view server_hash) {
    if (session.access_token.empty() || session.profile_identifier.empty() || server_hash.empty()) {
        return unexpected(SessionJoinError::InvalidSession);
    }

    CurlHandle curl_handle(curl_easy_init());

    if (!curl_handle) {
        return unexpected(SessionJoinError::RequestInitializationFailed);
    }

    const json request_json{
        {"accessToken", session.access_token},
        {"selectedProfile", session.profile_identifier},
        {"serverId", server_hash}
    };

    const string request_body = request_json.dump();

    curl_slist* raw_headers = nullptr;
    raw_headers = curl_slist_append(raw_headers, "Content-Type: application/json");
    raw_headers = curl_slist_append(raw_headers, "Accept: application/json");

    if (raw_headers == nullptr) {
        return unexpected(SessionJoinError::RequestInitializationFailed);
    }

    unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(raw_headers, curl_slist_free_all);

    curl_easy_setopt(curl_handle.get(), CURLOPT_URL, SESSION_JOIN_URL.data());
    curl_easy_setopt(curl_handle.get(), CURLOPT_HTTPHEADER, headers.get());
    curl_easy_setopt(curl_handle.get(), CURLOPT_POSTFIELDS, request_body.data());
    curl_easy_setopt(curl_handle.get(), CURLOPT_POSTFIELDSIZE, static_cast<long>(request_body.size()));
    curl_easy_setopt(curl_handle.get(), CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl_handle.get(), CURLOPT_TIMEOUT, 10L);

    const CURLcode request_result = curl_easy_perform(curl_handle.get());

    if (request_result != CURLE_OK) {
        return unexpected(SessionJoinError::RequestFailed);
    }

    long response_status = 0;

    if (curl_easy_getinfo(curl_handle.get(), CURLINFO_RESPONSE_CODE, &response_status) != CURLE_OK) {
        return unexpected(SessionJoinError::UnexpectedResponse);
    }

    if (response_status == 204) {
        return {};
    }

    if (response_status == 401 || response_status == 403) {
        return unexpected(SessionJoinError::AuthenticationRejected);
    }

    return unexpected(SessionJoinError::UnexpectedResponse);
}

}
