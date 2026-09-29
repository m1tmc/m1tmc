#include "auth/MinecraftAuthenticator.hpp"

#include <curl/curl.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <expected>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace m1tmc {

using nlohmann::json;
using std::cout;
using std::expected;
using std::move;
using std::optional;
using std::string;
using std::string_view;
using std::unexpected;
using std::unique_ptr;
using std::vector;

namespace {

constexpr string_view DEVICE_CODE_URL = "https://login.microsoftonline.com/consumers/oauth2/v2.0/devicecode";
constexpr string_view MICROSOFT_TOKEN_URL = "https://login.microsoftonline.com/consumers/oauth2/v2.0/token";
constexpr string_view XBOX_AUTHENTICATION_URL = "https://user.auth.xboxlive.com/user/authenticate";
constexpr string_view XSTS_AUTHORIZATION_URL = "https://xsts.auth.xboxlive.com/xsts/authorize";
constexpr string_view MINECRAFT_AUTHENTICATION_URL = "https://api.minecraftservices.com/authentication/login_with_xbox";
constexpr string_view MINECRAFT_PROFILE_URL = "https://api.minecraftservices.com/minecraft/profile";
constexpr std::size_t MAXIMUM_HTTP_RESPONSE_BYTE_COUNT = 1024 * 1024;
constexpr char HEX_DIGITS[] = "0123456789ABCDEF";

struct HttpResponse {
    long status_code;
    string body;
};

struct DeviceAuthorization {
    string device_code;
    string user_code;
    string verification_uri;
    int expires_in_seconds;
    int polling_interval_seconds;
};

struct XboxToken {
    string token;
    string user_hash;
};

using CurlHandle = unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
using CurlHeaderList = unique_ptr<curl_slist, decltype(&curl_slist_free_all)>;

bool initialize_curl() {
    static const bool initialized = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
    return initialized;
}

std::size_t receive_response_data(char* data, std::size_t element_size, std::size_t element_count, void* output) {
    if (element_size != 0 && element_count > MAXIMUM_HTTP_RESPONSE_BYTE_COUNT / element_size) {
        return 0;
    }

    const std::size_t byte_count = element_size * element_count;
    auto& response_body = *static_cast<string*>(output);

    if (response_body.size() > MAXIMUM_HTTP_RESPONSE_BYTE_COUNT - byte_count) {
        return 0;
    }

    response_body.append(data, byte_count);
    return byte_count;
}

bool is_form_unreserved(unsigned char character) {
    return (character >= 'A' && character <= 'Z') ||
           (character >= 'a' && character <= 'z') ||
           (character >= '0' && character <= '9') ||
           character == '-' || character == '_' || character == '.' || character == '~';
}

string form_encode(string_view value) {
    string encoded_value;

    for (const unsigned char character : value) {
        if (is_form_unreserved(character)) {
            encoded_value.push_back(static_cast<char>(character));
            continue;
        }

        encoded_value.push_back('%');
        encoded_value.push_back(HEX_DIGITS[character >> 4]);
        encoded_value.push_back(HEX_DIGITS[character & 0x0F]);
    }

    return encoded_value;
}

string build_form(const vector<std::pair<string_view, string_view>>& fields) {
    string encoded_form;

    for (std::size_t field_index = 0; field_index < fields.size(); ++field_index) {
        if (field_index != 0) {
            encoded_form.push_back('&');
        }

        encoded_form += form_encode(fields[field_index].first);
        encoded_form.push_back('=');
        encoded_form += form_encode(fields[field_index].second);
    }

    return encoded_form;
}

expected<HttpResponse, MinecraftAuthenticationError> perform_http_request(string_view url, optional<string_view> request_body, const vector<string>& headers) {
    if (!initialize_curl()) {
        return unexpected(MinecraftAuthenticationError::RequestInitializationFailed);
    }

    CurlHandle curl_handle(curl_easy_init(), curl_easy_cleanup);

    if (!curl_handle) {
        return unexpected(MinecraftAuthenticationError::RequestInitializationFailed);
    }

    curl_slist* raw_header_list = nullptr;

    for (const string& header : headers) {
        curl_slist* updated_header_list = curl_slist_append(raw_header_list, header.c_str());

        if (updated_header_list == nullptr) {
            curl_slist_free_all(raw_header_list);
            return unexpected(MinecraftAuthenticationError::RequestInitializationFailed);
        }

        raw_header_list = updated_header_list;
    }

    CurlHeaderList header_list(raw_header_list, curl_slist_free_all);
    string response_body;
    const string url_string(url);

    curl_easy_setopt(curl_handle.get(), CURLOPT_URL, url_string.c_str());
    curl_easy_setopt(curl_handle.get(), CURLOPT_WRITEFUNCTION, receive_response_data);
    curl_easy_setopt(curl_handle.get(), CURLOPT_WRITEDATA, &response_body);
    curl_easy_setopt(curl_handle.get(), CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl_handle.get(), CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl_handle.get(), CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl_handle.get(), CURLOPT_NOSIGNAL, 1L);

    if (raw_header_list != nullptr) {
        curl_easy_setopt(curl_handle.get(), CURLOPT_HTTPHEADER, header_list.get());
    }

    if (request_body) {
        curl_easy_setopt(curl_handle.get(), CURLOPT_POST, 1L);
        curl_easy_setopt(curl_handle.get(), CURLOPT_POSTFIELDS, request_body->data());
        curl_easy_setopt(curl_handle.get(), CURLOPT_POSTFIELDSIZE, static_cast<long>(request_body->size()));
    }

    const CURLcode request_result = curl_easy_perform(curl_handle.get());

    if (request_result != CURLE_OK) {
        return unexpected(MinecraftAuthenticationError::RequestFailed);
    }

    long status_code = 0;

    if (curl_easy_getinfo(curl_handle.get(), CURLINFO_RESPONSE_CODE, &status_code) != CURLE_OK) {
        return unexpected(MinecraftAuthenticationError::InvalidResponse);
    }

    return HttpResponse{status_code, move(response_body)};
}

expected<json, MinecraftAuthenticationError> parse_json_response(const HttpResponse& response) {
    json response_json = json::parse(response.body, nullptr, false);

    if (response_json.is_discarded() || !response_json.is_object()) {
        return unexpected(MinecraftAuthenticationError::InvalidResponse);
    }

    return response_json;
}

expected<DeviceAuthorization, MinecraftAuthenticationError> request_device_authorization(string_view microsoft_client_identifier) {
    const string request_body = build_form({
        {"client_id", microsoft_client_identifier},
        {"scope", "XboxLive.signin"}
    });

    const auto response = perform_http_request(DEVICE_CODE_URL, request_body, {"Content-Type: application/x-www-form-urlencoded"});

    if (!response || response->status_code != 200) {
        return unexpected(MinecraftAuthenticationError::DeviceAuthorizationFailed);
    }

    const auto response_json = parse_json_response(*response);

    if (!response_json ||
        !response_json->contains("device_code") || !(*response_json)["device_code"].is_string() ||
        !response_json->contains("user_code") || !(*response_json)["user_code"].is_string() ||
        !response_json->contains("verification_uri") || !(*response_json)["verification_uri"].is_string() ||
        !response_json->contains("expires_in") || !(*response_json)["expires_in"].is_number_integer()) {
        return unexpected(MinecraftAuthenticationError::InvalidResponse);
    }

    int polling_interval_seconds = 5;

    if (response_json->contains("interval") && (*response_json)["interval"].is_number_integer()) {
        polling_interval_seconds = (*response_json)["interval"].get<int>();
    }

    if (polling_interval_seconds <= 0) {
        polling_interval_seconds = 5;
    }

    return DeviceAuthorization{
        (*response_json)["device_code"].get<string>(),
        (*response_json)["user_code"].get<string>(),
        (*response_json)["verification_uri"].get<string>(),
        (*response_json)["expires_in"].get<int>(),
        polling_interval_seconds
    };
}

expected<string, MinecraftAuthenticationError> wait_for_microsoft_access_token(string_view microsoft_client_identifier, const DeviceAuthorization& authorization) {
    using std::chrono::seconds;
    using std::chrono::steady_clock;
    using std::this_thread::sleep_for;

    int polling_interval_seconds = authorization.polling_interval_seconds;
    const auto expiration_time = steady_clock::now() + seconds(authorization.expires_in_seconds);

    while (steady_clock::now() < expiration_time) {
        sleep_for(seconds(polling_interval_seconds));

        const string request_body = build_form({
            {"grant_type", "urn:ietf:params:oauth:grant-type:device_code"},
            {"client_id", microsoft_client_identifier},
            {"device_code", authorization.device_code}
        });

        const auto response = perform_http_request(MICROSOFT_TOKEN_URL, request_body, {"Content-Type: application/x-www-form-urlencoded"});

        if (!response) {
            return unexpected(response.error());
        }

        const auto response_json = parse_json_response(*response);

        if (!response_json) {
            return unexpected(response_json.error());
        }

        if (response->status_code == 200) {
            if (!response_json->contains("access_token") || !(*response_json)["access_token"].is_string()) {
                return unexpected(MinecraftAuthenticationError::InvalidResponse);
            }

            return (*response_json)["access_token"].get<string>();
        }

        if (!response_json->contains("error") || !(*response_json)["error"].is_string()) {
            return unexpected(MinecraftAuthenticationError::MicrosoftAuthenticationFailed);
        }

        const string error = (*response_json)["error"].get<string>();

        if (error == "authorization_pending") {
            continue;
        }

        if (error == "slow_down") {
            polling_interval_seconds += 5;
            continue;
        }

        if (error == "authorization_declined") {
            return unexpected(MinecraftAuthenticationError::AuthorizationDeclined);
        }

        if (error == "expired_token") {
            return unexpected(MinecraftAuthenticationError::AuthorizationExpired);
        }

        return unexpected(MinecraftAuthenticationError::MicrosoftAuthenticationFailed);
    }

    return unexpected(MinecraftAuthenticationError::AuthorizationExpired);
}

expected<XboxToken, MinecraftAuthenticationError> parse_xbox_token(const HttpResponse& response, MinecraftAuthenticationError error) {
    if (response.status_code != 200) {
        return unexpected(error);
    }

    const auto response_json = parse_json_response(response);

    if (!response_json ||
        !response_json->contains("Token") || !(*response_json)["Token"].is_string() ||
        !response_json->contains("DisplayClaims") || !(*response_json)["DisplayClaims"].is_object()) {
        return unexpected(MinecraftAuthenticationError::InvalidResponse);
    }

    const json& display_claims = (*response_json)["DisplayClaims"];

    if (!display_claims.contains("xui") || !display_claims["xui"].is_array() || display_claims["xui"].empty()) {
        return unexpected(MinecraftAuthenticationError::InvalidResponse);
    }

    const json& first_xui = display_claims["xui"][0];

    if (!first_xui.is_object() || !first_xui.contains("uhs") || !first_xui["uhs"].is_string()) {
        return unexpected(MinecraftAuthenticationError::InvalidResponse);
    }

    return XboxToken{(*response_json)["Token"].get<string>(), first_xui["uhs"].get<string>()};
}

expected<XboxToken, MinecraftAuthenticationError> authenticate_with_xbox_live(string_view microsoft_access_token) {
    const json request_json{
        {"Properties", {
            {"AuthMethod", "RPS"},
            {"SiteName", "user.auth.xboxlive.com"},
            {"RpsTicket", "d=" + string(microsoft_access_token)}
        }},
        {"RelyingParty", "http://auth.xboxlive.com"},
        {"TokenType", "JWT"}
    };

    const string request_body = request_json.dump();
    const auto response = perform_http_request(XBOX_AUTHENTICATION_URL, request_body, {
        "Content-Type: application/json",
        "Accept: application/json",
        "x-xbl-contract-version: 1"
    });

    if (!response) {
        return unexpected(response.error());
    }

    return parse_xbox_token(*response, MinecraftAuthenticationError::XboxAuthenticationFailed);
}

expected<XboxToken, MinecraftAuthenticationError> authorize_with_xsts(string_view xbox_token) {
    const json request_json{
        {"Properties", {
            {"SandboxId", "RETAIL"},
            {"UserTokens", json::array({string(xbox_token)})}
        }},
        {"RelyingParty", "rp://api.minecraftservices.com/"},
        {"TokenType", "JWT"}
    };

    const string request_body = request_json.dump();
    const auto response = perform_http_request(XSTS_AUTHORIZATION_URL, request_body, {
        "Content-Type: application/json",
        "Accept: application/json",
        "x-xbl-contract-version: 1"
    });

    if (!response) {
        return unexpected(response.error());
    }

    return parse_xbox_token(*response, MinecraftAuthenticationError::XstsAuthenticationFailed);
}

expected<string, MinecraftAuthenticationError> authenticate_with_minecraft_services(const XboxToken& xsts_token) {
    const json request_json{
        {"identityToken", "XBL3.0 x=" + xsts_token.user_hash + ";" + xsts_token.token}
    };

    const string request_body = request_json.dump();
    const auto response = perform_http_request(MINECRAFT_AUTHENTICATION_URL, request_body, {
        "Content-Type: application/json",
        "Accept: application/json"
    });

    if (!response) {
        return unexpected(response.error());
    }

    if (response->status_code == 403) {
        return unexpected(MinecraftAuthenticationError::MinecraftApplicationNotAuthorized);
    }

    if (response->status_code != 200) {
        return unexpected(MinecraftAuthenticationError::MinecraftAuthenticationFailed);
    }

    const auto response_json = parse_json_response(*response);

    if (!response_json || !response_json->contains("access_token") || !(*response_json)["access_token"].is_string()) {
        return unexpected(MinecraftAuthenticationError::InvalidResponse);
    }

    return (*response_json)["access_token"].get<string>();
}

expected<MinecraftSession, MinecraftAuthenticationError> fetch_minecraft_profile(string minecraft_access_token) {
    const auto response = perform_http_request(MINECRAFT_PROFILE_URL, std::nullopt, {
        "Accept: application/json",
        "Authorization: Bearer " + minecraft_access_token
    });

    if (!response) {
        return unexpected(response.error());
    }

    if (response->status_code != 200) {
        return unexpected(MinecraftAuthenticationError::MinecraftProfileFailed);
    }

    const auto response_json = parse_json_response(*response);

    if (!response_json ||
        !response_json->contains("id") || !(*response_json)["id"].is_string() ||
        !response_json->contains("name") || !(*response_json)["name"].is_string()) {
        return unexpected(MinecraftAuthenticationError::InvalidResponse);
    }

    string profile_identifier = (*response_json)["id"].get<string>();
    profile_identifier.erase(std::remove(profile_identifier.begin(), profile_identifier.end(), '-'), profile_identifier.end());

    return MinecraftSession{move(minecraft_access_token), move(profile_identifier), (*response_json)["name"].get<string>()};
}

}

expected<MinecraftSession, MinecraftAuthenticationError> authenticate_minecraft_account(string_view microsoft_client_identifier) {
    if (microsoft_client_identifier.empty()) {
        return unexpected(MinecraftAuthenticationError::InvalidClientIdentifier);
    }

    const auto authorization = request_device_authorization(microsoft_client_identifier);

    if (!authorization) {
        return unexpected(authorization.error());
    }

    cout
        << "Microsoft account authentication required.\n"
        << "Open: " << authorization->verification_uri << '\n'
        << "Code: " << authorization->user_code << '\n'
        << "Waiting for authentication...\n";

    const auto microsoft_access_token = wait_for_microsoft_access_token(microsoft_client_identifier, *authorization);

    if (!microsoft_access_token) {
        return unexpected(microsoft_access_token.error());
    }

    const auto xbox_token = authenticate_with_xbox_live(*microsoft_access_token);

    if (!xbox_token) {
        return unexpected(xbox_token.error());
    }

    const auto xsts_token = authorize_with_xsts(xbox_token->token);

    if (!xsts_token) {
        return unexpected(xsts_token.error());
    }

    auto minecraft_access_token = authenticate_with_minecraft_services(*xsts_token);

    if (!minecraft_access_token) {
        return unexpected(minecraft_access_token.error());
    }

    return fetch_minecraft_profile(move(*minecraft_access_token));
}

string_view get_minecraft_authentication_error_message(MinecraftAuthenticationError error) {
    switch (error) {
        case MinecraftAuthenticationError::InvalidClientIdentifier:
            return "Microsoft client identifier is missing.";
        case MinecraftAuthenticationError::RequestInitializationFailed:
            return "Authentication HTTP client could not be initialized.";
        case MinecraftAuthenticationError::RequestFailed:
            return "Authentication HTTP request failed.";
        case MinecraftAuthenticationError::InvalidResponse:
            return "Authentication service returned an invalid response.";
        case MinecraftAuthenticationError::DeviceAuthorizationFailed:
            return "Microsoft device authorization request failed.";
        case MinecraftAuthenticationError::AuthorizationDeclined:
            return "Microsoft account authorization was declined.";
        case MinecraftAuthenticationError::AuthorizationExpired:
            return "Microsoft device authorization expired.";
        case MinecraftAuthenticationError::MicrosoftAuthenticationFailed:
            return "Microsoft account authentication failed.";
        case MinecraftAuthenticationError::XboxAuthenticationFailed:
            return "Xbox Live authentication failed.";
        case MinecraftAuthenticationError::XstsAuthenticationFailed:
            return "Xbox XSTS authorization failed.";
        case MinecraftAuthenticationError::MinecraftApplicationNotAuthorized:
            return "Minecraft Services rejected this Microsoft application client ID.";
        case MinecraftAuthenticationError::MinecraftAuthenticationFailed:
            return "Minecraft Services authentication failed.";
        case MinecraftAuthenticationError::MinecraftProfileFailed:
            return "Minecraft profile could not be retrieved.";
    }

    return "Unknown Minecraft authentication error.";
}

}
