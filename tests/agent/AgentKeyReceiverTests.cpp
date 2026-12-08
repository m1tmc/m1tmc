// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "agent/AgentSocketTestSupport.hpp"
#include "agent/AgentKeyReceiver.hpp"
#include "platform/Files.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/local/stream_protocol.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/write.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

#ifdef _WIN32
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#endif

namespace {

using boost::asio::buffer;
using boost::asio::io_context;
using boost::asio::post;
using boost::asio::write;
using boost::asio::local::stream_protocol;
using boost::system::error_code;
using m1tmc::AGENT_REGISTRATION_BYTE_COUNT;
using m1tmc::AgentKey;
using m1tmc::AgentKeyReceiver;
using m1tmc::MinecraftSharedSecret;
using m1tmc::test::agent_socket_path_exists;
using m1tmc::test::is_agent_socket;
using m1tmc::test::require;
using std::array;
using std::byte;
using std::invalid_argument;
using std::make_unique;
using std::ofstream;
using std::pair;
using std::size_t;
using std::string;
using std::uint64_t;
using std::vector;
using std::chrono::milliseconds;
using std::chrono::steady_clock;
using std::filesystem::path;
using std::filesystem::perms;
using std::this_thread::sleep_for;

using Message = array<byte, AGENT_REGISTRATION_BYTE_COUNT>;

#ifdef __linux__
void test_private_linux_default_socket() {
    struct RestoreEnvironment {
        const char* name;
        std::optional<string> previous;

        explicit RestoreEnvironment(const char* name) : name(name) {
            if (const auto* value = std::getenv(name)) {
                previous = value;
            }
        }

        ~RestoreEnvironment() {
            if (previous) {
                setenv(name, previous->c_str(), 1);
            } else {
                unsetenv(name);
            }
        }
    };

    m1tmc::test::AgentSocketDirectory fixture("m1f-");
    const auto home = fixture.socket_path().parent_path();
    const auto directory = home / ".m1tmc-run";
    const auto socket = directory / "agent.sock";

    RestoreEnvironment restore_home("HOME");
    RestoreEnvironment restore_runtime("XDG_RUNTIME_DIR");

    require(setenv("HOME", home.c_str(), 1) == 0 && unsetenv("XDG_RUNTIME_DIR") == 0, "Isolate the default socket environment.");
    require(m1tmc::default_agent_socket() == socket, "A session without a runtime directory must use the private home fallback.");
    require(setenv("XDG_RUNTIME_DIR", home.c_str(), 1) == 0, "Set an available runtime directory.");
    require(m1tmc::default_agent_socket() == home / "m1tmc-agent.sock", "An available runtime directory takes precedence.");
    require(setenv("XDG_RUNTIME_DIR", (home / "missing").c_str(), 1) == 0, "Set an unavailable runtime directory.");
    require(m1tmc::default_agent_socket() == socket, "An unavailable runtime directory must use the same fallback.");

    io_context context;
    const auto accept = [](AgentKey) { return true; };
    {
        AgentKeyReceiver receiver(context, socket, accept);
        require(is_agent_socket(socket), "Starting the receiver must create the default socket.");
        require(std::filesystem::status(directory).permissions() == perms::owner_all, "The fallback directory must be private.");
        require(std::filesystem::status(socket).permissions() == (perms::owner_read | perms::owner_write), "The fallback socket must remain owner-only.");
    }

    const auto reject_fallback = [&] {
        try {
            AgentKeyReceiver receiver(context, socket, accept);
        } catch (const std::runtime_error&) {
            return;
        }

        require(false, "The receiver must reject an unsafe fallback directory.");
    };
    std::filesystem::permissions(directory, perms::others_exec, std::filesystem::perm_options::add);
    reject_fallback();
    std::filesystem::remove_all(directory);
    const auto other = home / "other";
    m1tmc::create_private_directory(other);
    std::filesystem::create_directory_symlink(other, directory);
    reject_fallback();
    require(std::filesystem::is_empty(other), "A symlink must never redirect socket creation into another directory.");
}
#endif

#ifdef _WIN32
struct WindowsHandle {
    HANDLE value = nullptr;

    ~WindowsHandle() {
        if (value && value != INVALID_HANDLE_VALUE) {
            CloseHandle(value);
        }
    }
};

string current_user_sid() {
    WindowsHandle token;

    require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.value), "The fixture must read the current user token.");

    DWORD bytes = 0;
    GetTokenInformation(token.value, TokenUser, nullptr, 0, &bytes);

    require(bytes > 0, "The current user token must have a SID.");

    vector<byte> user(bytes);

    require(GetTokenInformation(token.value, TokenUser, user.data(), bytes, &bytes), "The fixture must read the current user SID.");

    LPSTR text = nullptr;

    require(ConvertSidToStringSidA(reinterpret_cast<const TOKEN_USER*>(user.data())->User.Sid, &text), "The fixture must encode the user SID.");

    const std::unique_ptr<void, decltype(&LocalFree)> encoded(text, LocalFree);

    return text;
}

void set_directory_acl(const path& directory, const string& sddl) {
    PSECURITY_DESCRIPTOR raw_descriptor = nullptr;

    require(ConvertStringSecurityDescriptorToSecurityDescriptorA(sddl.c_str(), SDDL_REVISION_1, &raw_descriptor, nullptr), "The fixture must create its directory ACL.");

    const std::unique_ptr<void, decltype(&LocalFree)> descriptor(raw_descriptor, LocalFree);
    BOOL present = FALSE;
    BOOL defaulted = FALSE;
    PACL acl = nullptr;

    require(
        GetSecurityDescriptorDacl(descriptor.get(), &present, &acl, &defaulted) &&
        present &&
        acl,
        "The fixture must expose its directory ACL."
    );

    const DWORD result = SetNamedSecurityInfoW(const_cast<wchar_t*>(directory.c_str()), SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, acl, nullptr);

    require(result == ERROR_SUCCESS, "The fixture must apply its directory ACL.");
}

void verify_private_socket(const path& file) {
    WindowsHandle handle;
    handle.value = CreateFileW(file.c_str(), READ_CONTROL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);

    require(handle.value != INVALID_HANDLE_VALUE, "The socket reparse point must allow security inspection without ACL write access.");

    PSECURITY_DESCRIPTOR raw_descriptor = nullptr;
    const auto result = GetSecurityInfo(handle.value, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
        nullptr, nullptr, nullptr, nullptr, &raw_descriptor);
    const std::unique_ptr<void, decltype(&LocalFree)> descriptor(raw_descriptor, LocalFree);

    require(result == ERROR_SUCCESS, "The bound socket's actual security descriptor must be readable.");

    WindowsHandle process_token;
    WindowsHandle client_token;
    WindowsHandle restricted_token;

    require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &process_token.value), "The current user token must be available.");
    require(DuplicateTokenEx(process_token.value, TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_IMPERSONATE, nullptr, SecurityImpersonation, TokenImpersonation, &client_token.value), "The access check must use an impersonation token that can be restricted.");

    SID world{SID_REVISION, 1, SECURITY_WORLD_SID_AUTHORITY, {SECURITY_WORLD_RID}};
    SID_AND_ATTRIBUTES restriction{&world, 0};

    require(CreateRestrictedToken(client_token.value, DISABLE_MAX_PRIVILEGE, 0, nullptr, 0, nullptr, 1, &restriction, &restricted_token.value), "The security fixture must create a token restricted to public access.");

    const auto can_write = [&](HANDLE token) {
        GENERIC_MAPPING mapping{FILE_GENERIC_READ, FILE_GENERIC_WRITE, FILE_GENERIC_EXECUTE, FILE_ALL_ACCESS};
        PRIVILEGE_SET privileges{};
        DWORD privilege_size = sizeof(privileges);
        DWORD granted = 0;
        BOOL allowed = FALSE;

        require(AccessCheck(descriptor.get(), token, FILE_WRITE_DATA, &mapping, &privileges, &privilege_size, &granted, &allowed), "The effective socket permissions must support an access check.");

        return allowed != FALSE;
    };

    require(can_write(client_token.value) && !can_write(restricted_token.value), "The actual socket ACL must grant user write access and deny a token restricted to public access.");
    require(is_agent_socket(file), "The secured endpoint must remain an AF_UNIX reparse point.");
}
#else
void verify_private_socket(const path& file) {
    require((std::filesystem::status(file).permissions() & perms::all) == (perms::owner_read | perms::owner_write), "Agent socket must be owner-only.");
}
#endif

Message message_for(uint64_t pid) {
    Message message{byte{'M'}, byte{'1'}, byte{'K'}, byte{'2'}};

    for (size_t index = 0; index < 8; ++index) {
        message[4 + index] = static_cast<byte>((pid >> ((7 - index) * 8)) & 0xFF);
    }

    for (size_t index = 12; index < message.size(); ++index) {
        message[index] = static_cast<byte>(index);
    }

    return message;
}

void pump(io_context& context, milliseconds duration = milliseconds(20)) {
    context.restart();
    context.run_for(duration);
}

void require_connection_closed(io_context& context, stream_protocol::socket& client, const char* message) {
    client.non_blocking(true);
    const auto deadline = steady_clock::now() + milliseconds(500);
    array<byte, 1> response{};
    error_code error;
    size_t count = 0;

    while (true) {
        count = client.read_some(buffer(response), error);

        if (count != 0 || (error != boost::asio::error::would_block && error != boost::asio::error::try_again)) {
            break;
        }

        if (steady_clock::now() >= deadline) {
            break;
        }

        pump(context, milliseconds(5));
    }

    bool closed = error == boost::asio::error::eof;
#ifdef _WIN32
    closed = closed || error == boost::asio::error::connection_reset;
    std::cerr << "Expired agent connection read: bytes=" << count << ", error=" << error.category().name() << ':' << error.value()
              << " (" << error.message() << ")\n";
#endif

    require(count == 0 && closed, string(message) + " Read bytes=" + std::to_string(count) + ", error=" + error.category().name() + ':' + std::to_string(error.value()) + " (" + error.message() + ").");
}

stream_protocol::socket send_message(io_context& context, const path& socket_path, const Message& message, size_t size = AGENT_REGISTRATION_BYTE_COUNT) {
    stream_protocol::socket client(context);
    client.connect(stream_protocol::endpoint(socket_path.string()));
    write(client, buffer(message.data(), size));

    return client;
}

void test_closed_clients_do_not_stop_acceptance() {
    for (const bool accepted_before_close : {false, true}) {
        for (const size_t bytes : {size_t{0}, size_t{3}, size_t{7}, size_t{59}, AGENT_REGISTRATION_BYTE_COUNT}) {
            m1tmc::test::AgentSocketDirectory directory("m1r-");
            io_context context;
            vector<uint64_t> received;
            AgentKeyReceiver receiver(context, directory.socket_path(), [&](AgentKey key) {
                received.push_back(key.process_identifier);

                return true;
            }, milliseconds(2000), 1);
            receiver.start();
            auto abandoned = send_message(context, directory.socket_path(), message_for(1), bytes);

            if (accepted_before_close) {
                context.poll();
            }

            abandoned.close();

            const auto operation = string(accepted_before_close ? "Accepted" : "Queued") + " client closed after " + std::to_string(bytes) + " bytes; next acknowledgement";
            context.restart();
            const auto dispatched = context.poll();
            require(is_agent_socket(directory.socket_path()), operation + ": listener socket path disappeared or changed type after the client closed.");

            stream_protocol::socket next(context);
            auto connected = std::make_shared<std::optional<error_code>>();
            next.async_connect(stream_protocol::endpoint(directory.socket_path().string()), [connected](const error_code& error) {
                *connected = error;
            });
            m1tmc::test::run_until(context, [&] { return connected->has_value(); }, operation + ": connection must complete.");

            const auto& error = connected->value();
            require(!error, operation + ": connection failed after dispatching " + std::to_string(dispatched) + " handlers after close; socket path " + (is_agent_socket(directory.socket_path()) ? "is a socket" : "is absent or is not a socket") + ", error=" + error.category().name() + ':' + std::to_string(error.value()) + " (" + error.message() + ").");

            write(next, buffer(message_for(2)));
            array<byte, 1> acknowledgement{};
            m1tmc::test::read_agent_reply(context, next, acknowledgement, operation);

            require(acknowledgement[0] == byte{1} && !received.empty() && received.back() == 2, operation + " must succeed.");
            require(received.size() == 1 || (bytes == AGENT_REGISTRATION_BYTE_COUNT && received == vector<uint64_t>{1, 2}), "Only a complete abandoned message may reach the handler, at most once and before the next registration.");
        }
    }
}

void test_half_closed_message_and_truncated_eof() {
    m1tmc::test::AgentSocketDirectory directory("m1r-");
    io_context context;
    vector<uint64_t> received;
    AgentKeyReceiver receiver(context, directory.socket_path(), [&](AgentKey key) {
        received.push_back(key.process_identifier);

        return true;
    }, milliseconds(2000), 1);
    receiver.start();

    for (const size_t bytes : {size_t{3}, size_t{59}, AGENT_REGISTRATION_BYTE_COUNT}) {
        auto client = send_message(context, directory.socket_path(), message_for(1), bytes);
        client.shutdown(stream_protocol::socket::shutdown_send);

        if (bytes == AGENT_REGISTRATION_BYTE_COUNT) {
            array<byte, 1> acknowledgement{};
            m1tmc::test::read_agent_reply(context, client, acknowledgement, "Complete registration followed by write EOF");

            require(acknowledgement[0] == byte{1} && received == vector<uint64_t>{1}, "Write EOF after a complete message must preserve delivery and acknowledgement.");
        } else {
            require_connection_closed(context, client, "Truncated header or body followed by EOF must release its slot without an acknowledgement.");

            require(received.empty(), "EOF before a complete registration must not publish a key.");
        }
    }

    auto next = send_message(context, directory.socket_path(), message_for(2));
    array<byte, 1> acknowledgement{};
    m1tmc::test::read_agent_reply(context, next, acknowledgement, "Registration after half-closed clients");

    require(acknowledgement[0] == byte{1} && received == vector<uint64_t>{1, 2}, "Every EOF and reply completion must release capacity for the next registration.");
}

void test_reply_completion_diagnostics() {
    for (const int sent : {0, 1, -1}) {
        m1tmc::test::AgentSocketDirectory directory("m1r-");
        io_context context;
        stream_protocol::acceptor acceptor(context);
        acceptor.open();
        acceptor.bind(stream_protocol::endpoint(directory.socket_path().string()));
        acceptor.listen();
        stream_protocol::socket client(context);
        client.connect(stream_protocol::endpoint(directory.socket_path().string()));
        stream_protocol::socket peer(context);
        acceptor.accept(peer);
        array<byte, 2> response{};

        if (sent >= 0) {
            write(peer, buffer(response.data(), static_cast<size_t>(sent)));
            peer.shutdown(stream_protocol::socket::shutdown_send);
        }

        string failure;

        try {
            m1tmc::test::read_agent_reply(context, client, response, "Diagnostic fixture reply");
        } catch (const std::runtime_error& error) {
            failure = error.what();
        }

        const auto expected = sent < 0 ? "timed out waiting for 2 reply bytes" : "read " + std::to_string(sent) + "/2 reply bytes";

        require(failure.contains("Diagnostic fixture reply") && failure.contains(expected), "Missing, truncated and closed replies must identify the operation and outcome: " + failure);

        peer.close();
        context.restart();
        context.poll();
    }
}

void test_fragmented_message_and_repeated_start() {
    m1tmc::test::AgentSocketDirectory directory("m1r-");
    io_context context;
    vector<pair<uint64_t, MinecraftSharedSecret>> received;
    AgentKeyReceiver receiver(context, directory.socket_path(), [&](AgentKey key) {
        received.emplace_back(key.process_identifier, key.shared_secret);

        return true;
    });

    verify_private_socket(directory.socket_path());

    receiver.start();
    receiver.start();
    stream_protocol::socket client(context);
    client.connect(stream_protocol::endpoint(directory.socket_path().string()));
    const auto message = message_for(0x0102030405060708);
    write(client, buffer(message.data(), 7));
    pump(context);

    require(received.empty(), "A partial message must not publish a key.");

    write(client, buffer(message.data() + 7, message.size() - 7));
    array<byte, 1> acknowledgement{};
    m1tmc::test::read_agent_reply(context, client, acknowledgement, "Fragmented registration acknowledgement");

    require(received.size() == 1 && received.front().first == 0x0102030405060708, "Fragmented messages must decode the big-endian PID exactly once.");

    for (size_t index = 0; index < received.front().second.size(); ++index) {
        require(received.front().second[index] == message[44 + index], "Received secret bytes must remain unchanged.");
    }

    require(acknowledgement[0] == byte{1}, "Accepted registrations must be acknowledged after the handler runs.");

    client.close();
    auto next = send_message(context, directory.socket_path(), message_for(42));
    m1tmc::test::read_agent_reply(context, next, acknowledgement, "Next registration acknowledgement");

    require(acknowledgement[0] == byte{1}, "The next complete registration must receive a success acknowledgement.");

    require(received.size() == 2 && received.back().first == 42, "Receiver must accept the next connection after a complete message.");

    receiver.stop();
    receiver.stop();
    receiver.start();
    pump(context);

    require(!agent_socket_path_exists(directory.socket_path()), "Stopping must remove the owned socket path.");
}

void test_invalid_and_truncated_messages() {
    m1tmc::test::AgentSocketDirectory directory("m1r-");
    io_context context;
    vector<uint64_t> received;
    AgentKeyReceiver receiver(context, directory.socket_path(), [&](AgentKey key) {
        received.push_back(key.process_identifier);

        return true;
    });
    receiver.start();
    auto invalid_magic = message_for(1);
    invalid_magic[3] = byte{'1'};
    send_message(context, directory.socket_path(), invalid_magic);
    send_message(context, directory.socket_path(), message_for(0));
    send_message(context, directory.socket_path(), message_for(uint64_t{1} << 63));
    send_message(context, directory.socket_path(), message_for(2), 59);
    send_message(context, directory.socket_path(), message_for(3), 0);
    auto valid = send_message(context, directory.socket_path(), message_for(99));
    array<byte, 1> acknowledgement{};
    m1tmc::test::read_agent_reply(context, valid, acknowledgement, "Registration after malformed and truncated clients");

    require(acknowledgement[0] == byte{1}, "A valid registration after malformed clients must be acknowledged.");

    require(received == vector<uint64_t>{99}, "Malformed or incomplete messages must not publish secrets or prevent subsequent valid messages.");
}

void test_idle_and_partial_connections_expire() {
    for (const size_t partial_bytes : {size_t{0}, size_t{12}}) {
        m1tmc::test::AgentSocketDirectory directory("m1r-");
        io_context context;
        vector<uint64_t> received;
        AgentKeyReceiver receiver(
            context, directory.socket_path(),
            [&](AgentKey key) {
                received.push_back(key.process_identifier);

                return true;
            },
            milliseconds(40), 1);
        receiver.start();
        stream_protocol::socket stalled(context);
        stalled.connect(stream_protocol::endpoint(directory.socket_path().string()));
        const auto partial = message_for(1);

        if (partial_bytes != 0) {
            write(stalled, buffer(partial.data(), partial_bytes));
        }

        context.poll();
        auto queued = send_message(context, directory.socket_path(), message_for(2));
        array<byte, 1> acknowledgement{};
        m1tmc::test::read_agent_reply(context, queued, acknowledgement, "Registration after an expired connection releases capacity");

        require(acknowledgement[0] == byte{1}, "The registration queued behind an expired connection must be acknowledged.");

        require(received == vector<uint64_t>{2}, "An expired connection must release its slot without publishing a partial secret.");

        require_connection_closed(context, stalled, "Timed-out agent connections must be closed.");
    }
}

void test_connection_limit_waits_for_a_slot() {
    m1tmc::test::AgentSocketDirectory directory("m1r-");
    io_context context;
    vector<uint64_t> received;
    AgentKeyReceiver receiver(
        context, directory.socket_path(),
        [&](AgentKey key) {
            received.push_back(key.process_identifier);

            return true;
        },
        milliseconds(2000), 1);
    receiver.start();
    stream_protocol::socket first(context);
    first.connect(stream_protocol::endpoint(directory.socket_path().string()));
    context.poll();
    auto queued = send_message(context, directory.socket_path(), message_for(2));
    pump(context);

    require(received.empty(), "A full receiver must not start reading additional connections.");

    write(first, buffer(message_for(1)));
    array<byte, 1> acknowledgement{};
    m1tmc::test::read_agent_reply(context, first, acknowledgement, "First registration at capacity");

    require(acknowledgement[0] == byte{1}, "The occupied connection must be acknowledged.");

    m1tmc::test::read_agent_reply(context, queued, acknowledgement, "Queued registration after capacity recovery");

    require(acknowledgement[0] == byte{1}, "The queued connection must be acknowledged after capacity recovers.");

    require(received == vector<uint64_t>({1, 2}), "Queued connections must resume when an occupied slot is released.");
}

void test_destroy_with_pending_operations_and_rebind() {
    m1tmc::test::AgentSocketDirectory directory("m1r-");
    io_context context;
    size_t callbacks = 0;
    auto receiver = make_unique<AgentKeyReceiver>(context, directory.socket_path(), [&](AgentKey) {
        ++callbacks;

        return true;
    });
    receiver->start();
    stream_protocol::socket partial(context);
    partial.connect(stream_protocol::endpoint(directory.socket_path().string()));
    const auto message = message_for(1);
    write(partial, buffer(message.data(), 4));
    pump(context);
    receiver.reset();

    require(!agent_socket_path_exists(directory.socket_path()), "Destruction must release the socket path immediately.");

    AgentKeyReceiver replacement(context, directory.socket_path(), [&](AgentKey) {
        ++callbacks;

        return true;
    });
    replacement.start();
    auto current = send_message(context, directory.socket_path(), message_for(2));
    array<byte, 1> acknowledgement{};
    m1tmc::test::read_agent_reply(context, current, acknowledgement, "Replacement receiver registration");

    require(acknowledgement[0] == byte{1}, "The replacement receiver must acknowledge its registration.");
    require(callbacks == 1, "Cancelled callbacks must not access a destroyed receiver or publish stale keys.");
    require(is_agent_socket(directory.socket_path()), "Old callbacks must not remove a replacement receiver's socket.");
}

void test_rejected_registration_acknowledgement() {
    m1tmc::test::AgentSocketDirectory directory("m1r-");
    io_context context;
    size_t callbacks = 0;
    AgentKeyReceiver receiver(context, directory.socket_path(), [&](AgentKey key) {
        ++callbacks;

        require(key.fingerprint.front() == byte{12} && key.fingerprint.back() == byte{43}, "Receiver must preserve the ciphertext fingerprint.");

        return false;
    });
    receiver.start();
    stream_protocol::socket client(context);
    client.connect(stream_protocol::endpoint(directory.socket_path().string()));
    write(client, buffer(message_for(1)));
    pump(context);
    array<byte, 1> acknowledgement{};
    m1tmc::test::read_agent_reply(context, client, acknowledgement, "Registration acknowledgement");

    require(callbacks == 1 && acknowledgement[0] == byte{0}, "Rejected registrations must not receive a success acknowledgement.");
}

void test_stop_with_ready_message() {
    m1tmc::test::AgentSocketDirectory directory("m1r-");
    io_context context;
    size_t callbacks = 0;
    auto receiver = make_unique<AgentKeyReceiver>(context, directory.socket_path(), [&](AgentKey) {
        ++callbacks;

        return true;
    });
    receiver->start();
    stream_protocol::socket client(context);
    client.connect(stream_protocol::endpoint(directory.socket_path().string()));
    context.poll();
    write(client, buffer(message_for(1)));
    receiver.reset();
    pump(context);

    require(callbacks == 0, "A completed read dispatched after shutdown must not publish a key.");
}

void test_message_dispatched_after_deadline() {
    m1tmc::test::AgentSocketDirectory directory("m1r-");
    io_context context;
    size_t callbacks = 0;
    AgentKeyReceiver receiver(
        context, directory.socket_path(),
        [&](AgentKey) {
            ++callbacks;

            return true;
        },
        milliseconds(40));
    receiver.start();
    stream_protocol::socket client(context);
    client.connect(stream_protocol::endpoint(directory.socket_path().string()));
    context.poll();
    post(context, [&] {
        write(client, buffer(message_for(1)));
        sleep_for(milliseconds(80));
    });
    pump(context, milliseconds(120));

    require(callbacks == 0, "A registration dispatched after its deadline must not publish a key even if the read completed first.");

    require_connection_closed(context, client, "An expired registration must close without a success acknowledgement.");
}

void test_handler_finishes_after_deadline() {
    m1tmc::test::AgentSocketDirectory directory("m1r-");
    io_context context;
    size_t callbacks = 0;
    AgentKeyReceiver receiver(
        context, directory.socket_path(),
        [&](AgentKey) {
            ++callbacks;
            sleep_for(milliseconds(80));

            return true;
        },
        milliseconds(40));
    receiver.start();
    stream_protocol::socket client(context);
    client.connect(stream_protocol::endpoint(directory.socket_path().string()));
    write(client, buffer(message_for(1)));
    pump(context, milliseconds(120));

    require(callbacks == 1, "The slow handler must run exactly once.");

    require_connection_closed(context, client,
        "A slow registration handler must not send success after the absolute acknowledgement deadline.");
}

void test_shutdown_preserves_replaced_path() {
    m1tmc::test::AgentSocketDirectory directory("m1r-");
    io_context context;
    size_t callbacks = 0;
    const auto handler = [&](AgentKey) {
        ++callbacks;

        return true;
    };
    {
        AgentKeyReceiver old_receiver(context, directory.socket_path(), handler);
        old_receiver.start();

        require(std::filesystem::remove(directory.socket_path()), "The test must unlink the old socket pathname.");
        require(!agent_socket_path_exists(directory.socket_path()), "Unlinking must free the pathname before binding its replacement.");

        stream_protocol::acceptor replacement(context);
        replacement.open();
        replacement.bind(stream_protocol::endpoint(directory.socket_path().string()));
        replacement.listen();
        stream_protocol::socket connection(context);
        replacement.async_accept(connection, [&](const error_code& error) {
            require(!error, "The replacement socket must accept the connection.");

            ++callbacks;
        });
        old_receiver.stop();

        require(is_agent_socket(directory.socket_path()), "Stopping an old receiver must preserve a socket bound by its replacement.");

        auto current = send_message(context, directory.socket_path(), message_for(2));
        m1tmc::test::run_until(context, [&] { return callbacks == 1; }, "The replacement socket must accept before the client closes.");

        require(callbacks == 1, "The replacement receiver must remain reachable after the old receiver stops.");
        bool rejected = false;
        try {
            AgentKeyReceiver contender(context, directory.socket_path(), handler);
        } catch (const std::system_error&) {
            rejected = true;
        }

        require(rejected && is_agent_socket(directory.socket_path()), "An obsolete ownership record must not reclaim a replacement socket.");
    }

    require(std::filesystem::remove(directory.socket_path()), "The raw replacement fixture must remove its endpoint after closing.");

    {
        AgentKeyReceiver receiver(context, directory.socket_path(), handler);

        require(std::filesystem::remove(directory.socket_path()), "The test must unlink the second socket pathname.");
        require(!agent_socket_path_exists(directory.socket_path()), "Unlinking must free the pathname before creating a replacement file.");

        {
            ofstream replacement(directory.socket_path());
            replacement << "preserve";
        }

        receiver.stop();

        require(std::filesystem::is_regular_file(directory.socket_path()), "Receiver cleanup must preserve a regular file that replaced its socket.");
    }
}

void test_invalid_configuration_and_existing_path() {
    m1tmc::test::AgentSocketDirectory directory("m1r-");
    io_context context;
    auto handler = [](AgentKey) {
        return true;
    };

    for (int invalid = 0; invalid < 3; ++invalid) {
        bool rejected = false;
        try {
            AgentKeyReceiver::KeyHandler key_handler = handler;
            milliseconds timeout(100);
            size_t connection_limit = 1;

            if (invalid == 0) {
                key_handler = {};
            } else if (invalid == 1) {
                timeout = milliseconds(0);
            } else {
                connection_limit = 0;
            }

            AgentKeyReceiver receiver(context, directory.socket_path(), key_handler, timeout, connection_limit);
        } catch (const invalid_argument&) {
            rejected = true;
        }

        require(rejected && !agent_socket_path_exists(directory.socket_path()), "Invalid configuration must fail without leaving a socket.");
    }

    {
        ofstream existing(directory.socket_path());
        existing << "preserve";
    }

    bool rejected = false;
    try {
        AgentKeyReceiver receiver(context, directory.socket_path(), handler);
    } catch (const std::system_error&) {
        rejected = true;
    }

    require(rejected && std::filesystem::is_regular_file(directory.socket_path()), "A failed bind must not remove an existing file.");

    std::filesystem::remove(directory.socket_path());
    AgentKeyReceiver first(context, directory.socket_path(), handler);
    rejected = false;
    try {
        AgentKeyReceiver second(context, directory.socket_path(), handler);
    } catch (const std::system_error&) {
        rejected = true;
    }

    require(rejected && is_agent_socket(directory.socket_path()), "A failed second receiver must not remove the first receiver's socket.");
}

void test_oversized_socket_path() {
    m1tmc::test::AgentSocketDirectory directory("m1r-");
    const auto parent = directory.socket_path().parent_path() / string(110, 'a');
    const auto socket = parent / "agent.sock";
    io_context context;
    string diagnostic;

    try {
        AgentKeyReceiver receiver(context, socket, [](AgentKey) {
            return true;
        });
    } catch (const invalid_argument& error) {
        diagnostic = error.what();
    }

    const stream_protocol::endpoint endpoint;
    const auto limit = endpoint.capacity() - endpoint.size() - 1;

    require(diagnostic.contains(std::to_string(socket.u8string().size()) + " bytes"), "An oversized path must report its encoded byte length.");
    require(diagnostic.contains("supports up to " + std::to_string(limit) + " bytes") && diagnostic.contains("-Dm1tmc.agent.socket"), "The receiver must explain the limit and matching JVM setting.");
    require(!std::filesystem::exists(parent), "Rejecting an oversized path must not create endpoint directories.");
}

#ifndef _WIN32
void test_abnormal_termination_recovery() {
    m1tmc::test::AgentSocketDirectory directory("m1r-");
    int ready[2];

    require(::pipe(ready) == 0, "The crash fixture needs a readiness pipe.");

    const auto child = ::fork();

    require(child >= 0, "The crash fixture must fork its receiver.");

    if (child == 0) {
        ::close(ready[0]);
        try {
            io_context context;
            AgentKeyReceiver receiver(context, directory.socket_path(), [](AgentKey) {
                return true;
            });
            receiver.start();
            const char started = '1';

            if (::write(ready[1], &started, 1) != 1) {
                ::_exit(2);
            }

            for (;;) {
                ::pause();
            }
        } catch (...) {
            ::_exit(1);
        }
    }

    ::close(ready[1]);
    char started = 0;
    const auto count = ::read(ready[0], &started, 1);
    ::close(ready[0]);
    try {
        require(count == 1 && started == '1', "The child receiver must bind before testing ownership.");

        io_context context;
        bool rejected = false;
        try {
            AgentKeyReceiver contender(context, directory.socket_path(), [](AgentKey) {
                return true;
            });
        } catch (const std::system_error&) {
            rejected = true;
        }

        require(rejected && is_agent_socket(directory.socket_path()), "A live process must retain its endpoint and ownership lock.");

        AgentKeyReceiver independent(context, directory.socket_path().parent_path() / "other.sock", [](AgentKey) {
            return true;
        });
        independent.start();
    } catch (...) {
        ::kill(child, SIGKILL);
        ::waitpid(child, nullptr, 0);
        throw;
    }

    require(::kill(child, SIGKILL) == 0 && ::waitpid(child, nullptr, 0) == child, "The fixture must terminate the receiver without running cleanup.");
    require(is_agent_socket(directory.socket_path()), "Abnormal termination must leave an actual abandoned endpoint.");

    io_context context;
    size_t callbacks = 0;
    AgentKeyReceiver recovered(context, directory.socket_path(), [&](AgentKey) {
        ++callbacks;

        return true;
    });
    recovered.start();
    stream_protocol::socket client(context);
    client.connect(stream_protocol::endpoint(directory.socket_path().string()));
    write(client, buffer(message_for(42)));
    pump(context);
    array<byte, 1> acknowledgement{};
    m1tmc::test::read_agent_reply(context, client, acknowledgement, "Registration acknowledgement");

    require(callbacks == 1 && acknowledgement[0] == byte{1}, "The recovered endpoint must retain registration and acknowledgement semantics.");

    client.close();
    recovered.stop();

    require(!agent_socket_path_exists(directory.socket_path()), "The recovered receiver must clean up normally.");
}

#endif

void test_unrecorded_socket_is_preserved() {
    m1tmc::test::AgentSocketDirectory directory("m1r-");
    io_context context;
    stream_protocol::acceptor bound(context);
    bound.open();
    bound.bind(stream_protocol::endpoint(directory.socket_path().string()));

    for (const bool listening : {false, true}) {
        if (listening) {
            bound.listen();
        }

        bool rejected = false;
        try {
            AgentKeyReceiver receiver(context, directory.socket_path(), [](AgentKey) {
                return true;
            });
        } catch (const std::system_error&) {
            rejected = true;
        }

        require(rejected && is_agent_socket(directory.socket_path()), "Unrecorded live sockets must survive, including before listen.");
    }

    bound.close();
    bool rejected = false;
    try {
        AgentKeyReceiver receiver(context, directory.socket_path(), [](AgentKey) {
            return true;
        });
    } catch (const std::system_error&) {
        rejected = true;
    }

    require(rejected && is_agent_socket(directory.socket_path()), "Unrecorded leftovers must remain untouched without proof of ownership.");
}

#ifdef _WIN32
void test_privileged_inherited_socket_acl() {
    m1tmc::test::AgentSocketDirectory directory("m1r-");
    const auto parent = directory.socket_path().parent_path();
    const auto user = current_user_sid();
    const auto allowed_acl = "D:P(D;OICI;FW;;;AN)(A;OICI;FA;;;" + user + ")(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;RC;;;WD)";
    set_directory_acl(parent, allowed_acl);
    io_context context;
    size_t callbacks = 0;
    AgentKeyReceiver receiver(context, directory.socket_path(), [&](AgentKey) {
        ++callbacks;

        return true;
    });
    verify_private_socket(directory.socket_path());
    receiver.start();
    stream_protocol::socket client(context);
    client.connect(stream_protocol::endpoint(directory.socket_path().string()));
    write(client, buffer(message_for(42)));
    pump(context);
    array<byte, 1> acknowledgement{};
    m1tmc::test::read_agent_reply(context, client, acknowledgement, "Registration acknowledgement");

    require(callbacks == 1 && acknowledgement[0] == byte{1}, "Inherited system/admin ACEs must preserve registration and acknowledgement.");

    client.close();
    receiver.stop();

    require(!agent_socket_path_exists(directory.socket_path()), "The initial receiver must remove its endpoint before applying the deny.");

    try {
        set_directory_acl(parent, "D:P(D;OICI;0x2;;;" + user + ")(A;OICI;FA;;;" + user + ")");
        string failure;
        try {
            AgentKeyReceiver denied(context, directory.socket_path(), [](AgentKey) {
                return true;
            });
            denied.start();
        } catch (const std::runtime_error& error) {
            failure = error.what();
        }

        require(failure.starts_with("Agent socket directory: Current user has no effective write access;"), "An effective deny must prevent startup: " + failure);
        require(!agent_socket_path_exists(directory.socket_path()), "Denied startup must not leave a socket endpoint.");

    } catch (...) {
        set_directory_acl(parent, allowed_acl);
        throw;
    }

    set_directory_acl(parent, allowed_acl);
    AgentKeyReceiver restored(context, directory.socket_path(), [](AgentKey) {
        return true;
    });
    restored.start();
    verify_private_socket(directory.socket_path());
    restored.stop();

    require(!agent_socket_path_exists(directory.socket_path()), "The restored receiver must clean up its endpoint.");
}

void test_insecure_inherited_socket_acl() {
    const auto user = current_user_sid();

    for (const auto* grant : {"(A;OICI;FA;;;WD)", "(A;OICI;WD;;;BU)", "(A;OICI;FW;;;LS)"}) {
        m1tmc::test::AgentSocketDirectory directory("m1r-");
        m1tmc::AgentSocketFile socket_file(directory.socket_path());
        const auto stage = socket_file.prepare(107);
        set_directory_acl(directory.socket_path().parent_path(), "D:P(A;OICI;FA;;;" + user + ")" + grant);

        io_context context;
        stream_protocol::acceptor acceptor(context);
        acceptor.open();
        acceptor.bind(stream_protocol::endpoint(stage.string()));
        string failure;
        try {
            socket_file.claim();
        } catch (const std::runtime_error& error) {
            failure = error.what();
        }

        require(failure.contains("Unsafe access grant"), "Claim must reject an unsafe inherited grant: " + failure);
        require(
            failure.contains("current_user_sid=" + user) &&
            failure.contains("owner_sid=S-") &&
            failure.contains("acl_sddl=") &&
            !failure.contains("unavailable"),
            "ACL rejection must retain user/owner SIDs and ACE trustees, permissions and flags: " + failure
        );

        acceptor.close();
        socket_file.remove();

        require(!agent_socket_path_exists(stage) && !agent_socket_path_exists(directory.socket_path()), "A rejected bound endpoint must still be cleaned up.");
    }
}
#endif

void test_input_protocol_on_existing_endpoint() {
    m1tmc::test::AgentSocketDirectory directory("m1r-");
    io_context context;
    AgentKeyReceiver receiver(context, directory.socket_path(), [](AgentKey) {
        return true;
    });
    std::vector<std::uint64_t> sequences;
    receiver.set_input_handler([&](const m1tmc::AgentInput& input) {
        require(input.release == "1.21.8", "Input capability must identify its exact Minecraft release.");

        sequences.push_back(input.sequence);

        return m1tmc::AgentInputControl{9, 0x0102030405060708};
    });
    receiver.start();

    for (const auto sequence : {0, 1, 2}) {
        std::array<byte, m1tmc::AGENT_INPUT_BYTE_COUNT> message{byte{'M'}, byte{'1'}, byte{'I'}, byte{'2'}};
        message[83] = static_cast<byte>(sequence);
        const std::string release = "1.21.8";

        for (size_t index = 0; index < release.size(); ++index) {
            message[140 + index] = static_cast<byte>(release[index]);
        }

        stream_protocol::socket client(context);
        client.connect(stream_protocol::endpoint(directory.socket_path().string()));
        write(client, buffer(message.data(), 3));
        pump(context);

        require(sequences.size() == static_cast<size_t>(sequence), "Partial headers must not publish input.");

        write(client, buffer(message.data() + 3, message.size() - 3));
        pump(context);
        std::array<byte, 16> response{};
        m1tmc::test::read_agent_reply(context, client, response, "Input control reply");

        require(response == std::array<byte, 16>{byte{0}, byte{0}, byte{0}, byte{0}, byte{0}, byte{0}, byte{0}, byte{9}, byte{1}, byte{2}, byte{3}, byte{4}, byte{5}, byte{6}, byte{7}, byte{8}}, "Agent controls must retain both the monotonic revision and exact big-endian request identity.");
    }

    require(sequences == std::vector<std::uint64_t>{0, 1, 2}, "The bounded existing local endpoint must accept polling and repeated distinct clicks.");

    receiver.set_input_handler([](const m1tmc::AgentInput& input) {
        require(input.target.has_value(), "The existing endpoint must deliver the client-target extension.");

        return m1tmc::AgentInputControl{9, 7, 0x1020304050607080, 0x1122334455667788};
    });
    std::array<byte, m1tmc::AGENT_TARGET_INPUT_BYTE_COUNT> extended{byte{'M'}, byte{'1'}, byte{'I'}, byte{'3'}};
    extended[140] = byte{'1'};
    stream_protocol::socket client(context);
    client.connect(stream_protocol::endpoint(directory.socket_path().string()));
    write(client, buffer(extended));
    pump(context);
    std::array<byte, 32> response{};
    m1tmc::test::read_agent_reply(context, client, response, "Extended input control reply");
    const array<byte, 32> expected{
        byte{0},
        byte{0},
        byte{0},
        byte{0},
        byte{0},
        byte{0},
        byte{0},
        byte{9},
        byte{0},
        byte{0},
        byte{0},
        byte{0},
        byte{0},
        byte{0},
        byte{0},
        byte{7},
        byte{0x10},
        byte{0x20},
        byte{0x30},
        byte{0x40},
        byte{0x50},
        byte{0x60},
        byte{0x70},
        byte{0x80},
        byte{0x11},
        byte{0x22},
        byte{0x33},
        byte{0x44},
        byte{0x55},
        byte{0x66},
        byte{0x77},
        byte{0x88}
    };

    require(response == expected, "Extended acknowledgements must bind world sequence and entity lifetime on the same bounded socket.");
}

void test_input_status_acknowledgements() {
    m1tmc::test::AgentSocketDirectory directory("m1r-");
    io_context context;
    vector<uint64_t> received;
    AgentKeyReceiver receiver(context, directory.socket_path(), [](AgentKey) {
        return true;
    });
    receiver.set_input_status_handler([&](const m1tmc::AgentInputStatus& status) {
        received.push_back(status.sequence);

        return status.sequence == 1;
    });
    receiver.start();

    const stream_protocol::endpoint endpoint(directory.socket_path().string());
    const size_t sequence_last_byte = 4 + m1tmc::AgentKeyFingerprint{}.size() + m1tmc::Sha256Digest{}.size() + sizeof(uint64_t) - 1;

    for (const auto sequence : {0, 1, 2}) {
        array<byte, m1tmc::AGENT_INPUT_STATUS_BYTE_COUNT> message{byte{'M'}, byte{'1'}, byte{'S'}, byte{'1'}};
        message[sequence_last_byte] = static_cast<byte>(sequence);
        stream_protocol::socket client(context);
        client.connect(endpoint);
        write(client, buffer(message));

        array<byte, 1> response{};
        m1tmc::test::read_agent_reply(context, client, response, "Input status acknowledgement");

        require(response[0] == (sequence == 1 ? byte{1} : byte{0}), "The status acknowledgement must reflect parsing and handler acceptance.");

        require_connection_closed(context, client, "The receiver must close the connection after acknowledging a status message.");
    }

    require(received == vector<uint64_t>{1, 2}, "The status handler must see each well-formed report exactly once and skip malformed reports.");
}

void test_unrecognized_ownership_record_is_preserved() {
    m1tmc::test::AgentSocketDirectory directory("m1r-");
    const auto file = directory.socket_path();
    auto record = file;
    record += ".owner";
    ofstream(record) << "another application";
    std::filesystem::permissions(record, perms::owner_read | perms::owner_write);

    io_context context;
    bool rejected = false;
    try {
        AgentKeyReceiver receiver(context, file, [](AgentKey) { return true; });
    } catch (const std::runtime_error&) {
        rejected = true;
    }

    std::ifstream input(record);
    string contents;
    std::getline(input, contents);
    require(rejected && contents == "another application" && !agent_socket_path_exists(file), "Unknown ownership metadata must survive a failed startup.");
}

void test_cleanup_failure_can_be_retried() {
    m1tmc::test::AgentSocketDirectory directory("m1r-");
    const auto file = directory.socket_path();
    io_context context;
    AgentKeyReceiver receiver(context, file, [](AgentKey) { return true; });

#ifdef _WIN32
    WindowsHandle reader{CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    require(reader.value != INVALID_HANDLE_VALUE, "The fixture must hold the endpoint without delete sharing.");
#else
    if (getuid() == 0) {
        return;
    }
    const auto parent = file.parent_path();
    std::filesystem::permissions(parent, perms::owner_read | perms::owner_exec);
#endif

    bool failed = false;
    try {
        receiver.stop();
    } catch (const std::system_error&) {
        failed = true;
    }

#ifdef _WIN32
    CloseHandle(std::exchange(reader.value, nullptr));
#else
    std::filesystem::permissions(parent, perms::owner_all);
#endif
    require(failed && is_agent_socket(file), "A failed removal must report the error and retain the endpoint.");

    receiver.stop();
    require(!agent_socket_path_exists(file), "Repeating cleanup must release the endpoint after the conflict ends.");
}

int endpoint_phase(const path& file, std::string_view phase, const path& ready) {
    io_context context;
    m1tmc::create_private_directory(file.parent_path());
    if (phase == "check") {
        AgentKeyReceiver receiver(context, file, [](AgentKey) { return true; });
        receiver.start();
        receiver.stop();
        return 0;
    }

    m1tmc::AgentSocketFile ownership(file);
    stream_protocol::endpoint endpoint;
    const auto stage = ownership.prepare(endpoint.capacity() - endpoint.size() - 1);
    stream_protocol::acceptor acceptor(context);

    if (phase != "prepare") {
        const auto encoded = stage.u8string();
        acceptor.open();
        acceptor.bind(stream_protocol::endpoint(string(encoded.begin(), encoded.end())));
    }

    if (phase == "claim" || phase == "listen" || phase == "publish") {
        ownership.claim();
    }
    if (phase == "listen" || phase == "publish") {
        acceptor.listen();
    }
    if (phase == "publish") {
        ownership.publish();
    }

    ofstream(ready) << stage.filename().string() << '\n';
    std::cin.get();
    return 0;
}

}

int main(int argc, char** argv) {
    if (argc == 5 && std::string_view(argv[1]) == "--endpoint-phase") {
        return m1tmc::test::run([&] { return endpoint_phase(argv[2], argv[3], argv[4]); });
    }

    return m1tmc::test::run([&] {
#ifdef __linux__
        m1tmc::test::run_case("test_private_linux_default_socket", test_private_linux_default_socket);
#endif
        m1tmc::test::run_case("test_input_protocol_on_existing_endpoint", test_input_protocol_on_existing_endpoint);
        m1tmc::test::run_case("test_input_status_acknowledgements", test_input_status_acknowledgements);
#ifndef _WIN32
        m1tmc::test::run_case("test_abnormal_termination_recovery", test_abnormal_termination_recovery);
#endif
        m1tmc::test::run_case("test_unrecorded_socket_is_preserved", test_unrecorded_socket_is_preserved);
        m1tmc::test::run_case("test_unrecognized_ownership_record_is_preserved", test_unrecognized_ownership_record_is_preserved);
        m1tmc::test::run_case("test_cleanup_failure_can_be_retried", test_cleanup_failure_can_be_retried);
        m1tmc::test::run_case("test_closed_clients_do_not_stop_acceptance", test_closed_clients_do_not_stop_acceptance);
        m1tmc::test::run_case("test_half_closed_message_and_truncated_eof", test_half_closed_message_and_truncated_eof);
        m1tmc::test::run_case("test_reply_completion_diagnostics", test_reply_completion_diagnostics);
        m1tmc::test::run_case("test_fragmented_message_and_repeated_start", test_fragmented_message_and_repeated_start);
        m1tmc::test::run_case("test_invalid_and_truncated_messages", test_invalid_and_truncated_messages);
        m1tmc::test::run_case("test_idle_and_partial_connections_expire", test_idle_and_partial_connections_expire);
        m1tmc::test::run_case("test_connection_limit_waits_for_a_slot", test_connection_limit_waits_for_a_slot);
        m1tmc::test::run_case("test_destroy_with_pending_operations_and_rebind", test_destroy_with_pending_operations_and_rebind);
        m1tmc::test::run_case("test_stop_with_ready_message", test_stop_with_ready_message);
        m1tmc::test::run_case("test_message_dispatched_after_deadline", test_message_dispatched_after_deadline);
        m1tmc::test::run_case("test_handler_finishes_after_deadline", test_handler_finishes_after_deadline);
        m1tmc::test::run_case("test_shutdown_preserves_replaced_path", test_shutdown_preserves_replaced_path);
        m1tmc::test::run_case("test_rejected_registration_acknowledgement", test_rejected_registration_acknowledgement);
        m1tmc::test::run_case("test_invalid_configuration_and_existing_path", test_invalid_configuration_and_existing_path);
        m1tmc::test::run_case("test_oversized_socket_path", test_oversized_socket_path);
#ifdef _WIN32
        m1tmc::test::run_case("test_privileged_inherited_socket_acl", test_privileged_inherited_socket_acl);
        m1tmc::test::run_case("test_insecure_inherited_socket_acl", test_insecure_inherited_socket_acl);
#endif

        return 0;
    });
}
