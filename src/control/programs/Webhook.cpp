// SPDX-License-Identifier: MPL-2.0

#include "codec/FloatParsing.hpp"
#include "control/ProgramData.hpp"
#include "control/ProgramValue.hpp"
#include "control/programs/DeliveryContext.hpp"
#include "platform/Files.hpp"

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <regex>
#include <sstream>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::string;
namespace asio = boost::asio;
using asio::ip::tcp;
using namespace std::chrono_literals;

namespace {

struct Endpoint {
    bool tls;
    string host;
    string port;
    string authority;
    string resource;
};

std::optional<Endpoint> parse_endpoint(const WebhookDestination& destination) {
    const auto& url = destination.endpoint;

    if (url.size() > 4096 || url.find_first_of("#\\") != string::npos ||
        std::ranges::any_of(url, [](unsigned char ch) { return ch <= 32 || ch >= 127; })) {
        return {};
    }

    const bool tls = url.starts_with("https://");
    if (!tls && !url.starts_with("http://")) {
        return {};
    }

    const auto start = tls ? 8u : 7u;
    const auto end = url.find_first_of("/?", start);
    const auto authority = url.substr(start, end - start);
    auto resource = end == string::npos ? "/" : url.substr(end);

    if (resource.starts_with('?')) {
        resource.insert(0, "/");
    }

    static const std::regex host_pattern(R"((\[[0-9A-Fa-f:.]+\]|[A-Za-z0-9.-]{1,253})(?::([0-9]{1,5}))?)");
    std::smatch match;

    if (!std::regex_match(authority, match, host_pattern)) {
        return {};
    }

    auto host = dataset_identifier_key(match[1].str());
    if (host.front() == '.' || host.back() == '.' || host.contains("..")) {
        return {};
    }

    const auto port = match[2].matched ? match[2].str() : string(tls ? "443" : "80");

    if (std::stoi(port) == 0 || std::stoi(port) > 65535) {
        return {};
    }

    if (host.front() == '[') {
        host = host.substr(1, host.size() - 2);
    }

    boost::system::error_code error;
    const auto address = asio::ip::make_address(host, error);

    if (!tls && host != "localhost" && (error || !address.is_loopback())) {
        return {};
    }

    if (destination.kind == WebhookKind::Discord) {
        static const std::regex route(R"(/api(/v[0-9]+)?/webhooks/[0-9]+/[a-zA-Z0-9_-]+)");

        if (!tls || port != "443" || !destination.authorization.empty() ||
            (host != "discord.com" && host != "canary.discord.com" && host != "ptb.discord.com") ||
            !std::regex_match(resource, route)) {
            return {};
        }

        resource += "?wait=true";
    }

    return Endpoint{tls, host, port, authority, resource};
}

std::int64_t delay_ms(double seconds) {
    return std::isfinite(seconds) && seconds > 0 ? static_cast<std::int64_t>(std::ceil(std::min(seconds, 604800.0) * 1000)) : 0;
}

std::int64_t retry_delay(const string& text) {
    double seconds = 0;
    const auto end = text.data() + text.size();
    const auto parsed = parse_float(text.data(), end, seconds);

    if (parsed.ec == std::errc{} && parsed.ptr == end) {
        return delay_ms(seconds);
    }

    std::tm date{};
    std::istringstream input(text);
    input.imbue(std::locale::classic());
    input >> std::get_time(&date, "%a, %d %b %Y %H:%M:%S GMT");

    if (input.fail()) {
        return 0;
    }

    using namespace std::chrono;
    const auto day = sys_days(year(date.tm_year + 1900) / (date.tm_mon + 1) / date.tm_mday);
    const auto time = day + hours(date.tm_hour) + minutes(date.tm_min) + std::chrono::seconds(date.tm_sec);
    return std::clamp<std::int64_t>(ceil<milliseconds>(time - system_clock::now()).count(), 0, 604800000);
}

WebhookResponse decode_response(const string& response, std::size_t discarded) {
    auto split = response.find("\r\n\r\n");
    std::istringstream input(response.substr(0, split));
    string version;
    int status = 0;

    if (split > 16384 || !(input >> version >> status) || (version != "HTTP/1.1" && version != "HTTP/1.0") || status < 200 || status > 599) {
        return {0, true};
    }

    string line;
    std::getline(input, line);

    if (!line.empty() && line.front() != ' ' && line.front() != '\r') {
        return {0, true};
    }

    std::map<string, string> headers;

    while (std::getline(input, line)) {
        const auto colon = line.find(':');
        if (colon == string::npos) {
            return {0, true};
        }

        const auto begin = line.find_first_not_of(" \t", colon + 1);
        const auto end = line.find_last_not_of(" \r\t");

        if (begin <= end) {
            headers[dataset_identifier_key(line.substr(0, colon))] = line.substr(begin, end - begin + 1);
        }
    }

    auto body = response.substr(split + 4);

    if (headers.contains("content-length")) {
        const auto& length = headers.at("content-length");
        const auto end = length.data() + length.size();
        std::size_t count = 0;
        const auto parsed = std::from_chars(length.data(), end, count);

        if (parsed.ec != std::errc{} || parsed.ptr != end || count < body.size() || count - body.size() != discarded) {
            return {0, true};
        }
    }

    if (discarded) {
        if (!headers.contains("content-length") || headers.contains("transfer-encoding")) {
            return {0, true};
        }

        return parse_webhook_response(status, headers, {});
    }

    if (dataset_identifier_key(headers["transfer-encoding"]) == "chunked") {
        string decoded;
        std::size_t offset = 0;

        while (true) {
            const auto end = body.find("\r\n", offset);
            std::size_t length = 0;

            if (end == string::npos || std::from_chars(body.data() + offset, body.data() + end, length, 16).ec != std::errc{} ||
                length > body.size() - end - 2 || body.compare(end + 2 + length, 2, "\r\n") != 0) {
                return {0, true};
            }

            if (!length) {
                break;
            }

            decoded.append(body, end + 2, length);
            offset = end + length + 4;
        }

        body = std::move(decoded);
    }

    return parse_webhook_response(status, headers, body);
}

}

std::expected<void, string> validate_destination(const WebhookDestination& destination) {
    if (destination.interval_ms < 1000 || destination.interval_ms > 3600000 || !parse_endpoint(destination)) {
        return std::unexpected("Use a valid HTTPS destination or loopback HTTP endpoint and a 1 to 3600 second interval.");
    }

    if (destination.authorization.size() > 4096 || std::ranges::any_of(destination.authorization, [](unsigned char ch) { return ch < 32 || ch == 127; })) {
        return std::unexpected("Authorization must be a single header value of up to 4096 bytes.");
    }

    return {};
}

std::expected<string, string> encode_webhook(WebhookKind kind, const json& message) {
    if (!validate_program_native_value(message)) {
        return std::unexpected("Invalid webhook value.");
    }

    string body;

    if (kind == WebhookKind::Discord) {
        if (!message.is_string()) {
            return std::unexpected("Discord requires text.");
        }

        const auto& text = message.get_ref<const string&>();
        std::size_t length = 0;

        for (unsigned char ch : text) {
            if ((ch & 0xc0) != 0x80) {
                length += ch >= 0xf0 ? 2 : 1;
            }
        }

        if (text.find_first_not_of(" \t\r\n") == string::npos || length > 2000) {
            return std::unexpected("Discord messages require 1 to 2000 characters.");
        }

        body = json{{"content", text}, {"allowed_mentions", {{"parse", json::array()}}}, {"tts", false}}.dump();
    } else {
        if (!message.is_object()) {
            return std::unexpected("An HTTP webhook requires an object.");
        }

        body = message.dump();
    }

    if (body.size() > 16384) {
        return std::unexpected("Webhook messages must fit within 16 KiB.");
    }

    return body;
}

WebhookResponse parse_webhook_response(int status, const std::map<string, string>& headers, const string& body) {
    const auto header = [&](const string& key) { return headers.contains(key) ? headers.at(key) : string{}; };
    WebhookResponse result{status};
    result.retry_after_ms = retry_delay(header("retry-after"));
    result.reset_after_ms = retry_delay(header("x-ratelimit-reset-after"));
    result.exhausted = header("x-ratelimit-remaining") == "0";
    result.global_limit = header("x-ratelimit-global") == "true";

    if (status == 429 && body.size() <= 16384) {
        const auto data = json::parse(body, nullptr, false);

        if (data.is_object()) {
            if (data.contains("retry_after") && data.at("retry_after").is_number()) {
                result.retry_after_ms = std::max(result.retry_after_ms, delay_ms(data.at("retry_after").get<double>()));
            }

            result.global_limit |= data.contains("global") && data.at("global") == true;
        }
    }

    return result;
}

WebhookResponse post_webhook(const WebhookDestination& destination, const string& body, const string& key, const std::atomic<bool>& cancelled) {
    if (!validate_destination(destination) || body.size() > 16384 || key.find_first_not_of("0123456789abcdefABCDEF-") != string::npos) {
        return {0, true};
    }

    const auto endpoint = *parse_endpoint(destination);
    string request = "POST " + endpoint.resource + " HTTP/1.1\r\nHost: " + endpoint.authority +
        "\r\nContent-Type: application/json\r\nConnection: close\r\nIdempotency-Key: " + key + "\r\n";

    if (!destination.authorization.empty()) {
        request += "Authorization: " + destination.authorization + "\r\n";
    }

    request += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    std::optional<asio::io_context> local_context;
    auto& context = delivery_context ? *delivery_context : local_context.emplace();
    tcp::resolver resolver(context);
    tcp::socket socket(context);
    string response;
    const auto deadline = std::chrono::steady_clock::now() + 8s;
    boost::system::error_code error;

    const auto wait = [&] {
        context.restart();

        while (!context.stopped()) {
            if (cancelled || std::chrono::steady_clock::now() >= deadline) {
                resolver.cancel();
                boost::system::error_code ignored;
                socket.close(ignored);
                context.run();
                return false;
            }

            context.run_for(25ms);
        }

        return true;
    };

    const auto failure = [&] {
        return WebhookResponse{0, true, std::chrono::steady_clock::now() >= deadline, cancelled.load()};
    };

    tcp::resolver::results_type peers;
    resolver.async_resolve(endpoint.host, endpoint.port, [&](auto code, auto entries) {
        error = code;
        peers = std::move(entries);
    });

    if (!wait() || error || (!endpoint.tls && !std::ranges::all_of(peers, [](const auto& peer) { return peer.endpoint().address().is_loopback(); }))) {
        return failure();
    }

    asio::async_connect(socket, peers, [&](auto code, auto) { error = code; });

    if (!wait() || error) {
        return failure();
    }

    const auto exchange = [&](auto& channel) {
        asio::async_write(channel, asio::buffer(request), [&](auto code, auto) { error = code; });

        if (!wait() || error) {
            return failure();
        }

        asio::async_read(channel, asio::dynamic_buffer(response, 32768), [&](auto code, auto) { error = code; });

        if (!wait()) {
            return failure();
        }

        std::size_t discarded = 0;
        std::array<char, 8192> overflow;

        while (!error) {
            asio::async_read(channel, asio::buffer(overflow), [&](auto code, std::size_t count) {
                error = code;
                discarded += count;
            });

            if (!wait()) {
                return failure();
            }
        }

        if (error != asio::error::eof && error != asio::ssl::error::stream_truncated) {
            return failure();
        }

        return decode_response(response, discarded);
    };

    if (!endpoint.tls) {
        return exchange(socket);
    }

    asio::ssl::context ssl(asio::ssl::context::tls_client);
    ssl.set_default_verify_paths();
#if defined(_WIN32) && OPENSSL_VERSION_NUMBER >= 0x30200000L
    auto* roots = SSL_CTX_get_cert_store(ssl.native_handle());
    if (X509_STORE_load_store(roots, "org.openssl.winstore:") != 1) {
        ERR_clear_error();
    }
#endif
    asio::ssl::stream<tcp::socket&> stream(socket, ssl);
    stream.set_verify_mode(asio::ssl::verify_peer);
    stream.set_verify_callback(asio::ssl::host_name_verification(endpoint.host));

    if (!SSL_set_tlsext_host_name(stream.native_handle(), endpoint.host.c_str())) {
        return failure();
    }

    stream.async_handshake(asio::ssl::stream_base::client, [&](auto code) { error = code; });
    return wait() && !error ? exchange(stream) : failure();
}

std::expected<ProgramAccess, string> load_program_access(const std::filesystem::path& file) {
    const auto text = read_bounded_file(file, 64 * 1024);

    if (!text) {
        return std::unexpected("Cannot read program access settings.");
    }

    try {
        const auto config = json::parse(*text);
        const auto paths = config.value("datasets", json::object());
        const auto webhooks = config.value("webhooks", json::object());

        if (!paths.is_object() || !webhooks.is_object() || paths.size() > 16 || webhooks.size() > 16) {
            return std::unexpected("Use up to 16 dataset locations and 16 named destinations.");
        }

        ProgramAccess access;

        for (const auto& [name, path] : paths.items()) {
            const auto& value = path.get_ref<const string&>();
            const std::filesystem::path location(std::u8string(value.begin(), value.end()));

            if (!location.is_absolute() || value.find('\0') != string::npos) {
                return std::unexpected("Dataset locations must be absolute.");
            }

            access.datasets.emplace(name, location);
        }

        for (const auto& [name, settings] : webhooks.items()) {
            const auto kind = settings.at("kind").get<string>();

            if (kind != "http" && kind != "discord") {
                return std::unexpected("Choose http or discord.");
            }

            const auto interval = settings.value("interval_ms", json(10000));

            if (!interval.is_number_integer() || interval < 1000 || interval > 3600000) {
                return std::unexpected("Use a whole number of milliseconds from 1000 to 3600000.");
            }

            WebhookDestination target{
                kind == "http" ? WebhookKind::Http : WebhookKind::Discord,
                settings.at("endpoint").get<string>(),
                settings.value("authorization", ""),
                interval.get<int>(),
                settings.value("retry_uncertain", false)
            };

            if (const auto valid = validate_destination(target); !valid) {
                return std::unexpected(valid.error());
            }

            access.destinations[name] = {target.kind, target.interval_ms, target.retry_uncertain, [target](const auto& body, const auto& id, const auto& cancelled) {
                return post_webhook(target, body, id, cancelled);
            }};
        }

        if (config.contains("webhook_bindings")) {
            const auto& bindings = config.at("webhook_bindings");
            if (!bindings.is_object() || bindings.size() > 16) {
                return std::unexpected("Use up to 16 local webhook bindings.");
            }

            const auto local = std::exchange(access.destinations, {});
            for (const auto& [name, id] : bindings.items()) {
                const auto& key = id.get_ref<const string&>();
                const auto found = local.find(key);
                if (name.empty() || name.size() > 64 || key.empty() || found == local.end()) {
                    return std::unexpected("Bind each webhook requirement to a configured local destination.");
                }

                auto binding = found->second;
                binding.destination = key;
                access.destinations.emplace(name, std::move(binding));
            }
        }

        if (!access.destinations.empty()) {
            access.delivery = std::make_shared<DeliveryQueue>();
        }

        return access;
    } catch (...) {
        return std::unexpected("Invalid private program access settings.");
    }
}

}
