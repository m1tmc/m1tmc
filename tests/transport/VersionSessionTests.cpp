// SPDX-License-Identifier: MPL-2.0

#include "ProxyTestSupport.hpp"
#include "capture/CaptureReader.hpp"
#include "capture/PlayPacketCaptureWriter.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace {

using boost::asio::buffer;
using boost::asio::write;
using m1tmc::CaptureRecord;
using m1tmc::create_play_packet_capture_writer;
using m1tmc::decode_packet_structure;
using m1tmc::DraftAction;
using m1tmc::FingerprintSignal;
using m1tmc::InterceptionAction;
using m1tmc::MinecraftPacket;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::PlayPacketEventDispatcher;
using m1tmc::ProtocolDefinition;
using m1tmc::ProtocolState;
using m1tmc::ProxyMode;
using m1tmc::read_capture;
using m1tmc::StructuredDecodeStatus;
using m1tmc::supported_protocols;
using m1tmc::test::append_big_endian;
using m1tmc::test::encode_minecraft_string;
using m1tmc::test::play_packet_identifier;
using m1tmc::test::require;
using m1tmc::test::proxy::C2S;
using m1tmc::test::proxy::COMPRESSION;
using m1tmc::test::proxy::Fixture;
using m1tmc::test::proxy::framed;
using m1tmc::test::proxy::joined;
using m1tmc::test::proxy::S2C;
using std::array;
using std::byte;
using std::cout;
using std::expected;
using std::ifstream;
using std::int32_t;
using std::make_shared;
using std::nullopt;
using std::optional;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::vector;
using std::chrono::steady_clock;
using std::filesystem::path;

constexpr int32_t OPAQUE_PACKET_IDENTIFIER = 32767;
constexpr size_t OPAQUE_PAYLOAD_BYTES = 512;
constexpr array<optional<int32_t>, 4> COMPRESSION_SETTINGS{nullopt, -1, 0, 256};

class CaptureDirectory {
public:
    CaptureDirectory()
        : directory(std::filesystem::temp_directory_path() / ("m1tmc-version-sessions-" + to_string(steady_clock::now().time_since_epoch().count()))) {
        require(std::filesystem::create_directory(directory), "The version capture directory must be unique.");
    }

    ~CaptureDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(directory, ignored);
    }

    path file(int32_t version, optional<int32_t> compression) const {
        return directory / (to_string(version) + '-' + (compression ? to_string(*compression) : "none") + ".jsonl");
    }

private:
    path directory;
};

MinecraftPacket brand_packet(const ProtocolDefinition& definition, PacketDirection direction, string_view value) {
    auto payload = encode_minecraft_string(definition.brand_channel);
    const auto brand = encode_minecraft_string(value);

    if (definition.short_custom_payload) {
        append_big_endian(payload, brand.size(), 2);
    }

    payload.insert(payload.end(), brand.begin(), brand.end());

    return {play_packet_identifier(definition.version, direction, "custom_payload"), std::move(payload)};
}

void verify_capture(const path& file, const vector<PlayPacketEvent>& events, int32_t version) {
    ifstream input(file);

    require(input.is_open() && !events.empty(), "The complete session capture must be readable after flushing.");

    size_t position = 0;
    size_t redacted_login_packets = 0;
    size_t retained_packets = 0;
    const auto stats = read_capture(
        input,
        [&](const CaptureRecord& record, uint64_t) {
            require(position < events.size(), "A capture must not invent additional session events.");

            const auto& event = events[position++];

            require(
                record.session == event.session_id &&
                record.sequence == event.sequence &&
                record.context.protocol_version == version &&
                record.context.state == event.original.context.state &&
                record.context.direction == event.original.context.direction,
                "Reopened capture records must preserve their owning session, sequence, protocol, state and direction."
            );

            if (!event.delivery && !event.interception) {
                require(
                    record.original &&
                    record.original->identifier == event.original.identifier &&
                    record.original->payload_size == event.original.payload.size(),
                    "Every original observation must retain its packet identity and payload size."
                );

                if (event.original.context.state == ProtocolState::Login) {
                    ++redacted_login_packets;

                    require(
                        record.fields.at("payload_mode") == "metadata" &&
                        !record.original->payload &&
                        (!record.result || !record.result->payload) &&
                        (!record.replacement || !record.replacement->payload) &&
                        !record.fields.at("original").contains("payload_hex") &&
                        !record.fields.at("original").contains("decoded"),
                        "Login capture records must not expose payloads through original bytes, result aliases, replacements or decoded fields."
                    );
                } else {
                    ++retained_packets;

                    require(record.fields.at("payload_mode") == "full" && record.original->payload == event.original.payload, "Full capture outside Login must preserve the exact plaintext observation bytes.");
                }
            }

            if (event.interception && event.interception->replacement) {
                require(record.replacement && record.replacement->payload == event.interception->replacement->payload, "Edited interception evidence must reopen with the exact explicit replacement bytes.");
            }

            if (event.delivery) {
                require(event.delivery->written, "The completed session must contain successful socket write receipts.");
            }
        },
        [](uint64_t, string_view error) { require(false, error); });

    require(
        !stats.io_error &&
        stats.invalid == 0 &&
        stats.records == events.size() &&
        position == events.size(),
        "Every accepted capture event must reopen without loss or invalid records."
    );
    require(redacted_login_packets > 0 && retained_packets > 0, "Every session fixture must verify both Login redaction and full packet retention.");
}

void exercise_encrypted_session(const ProtocolDefinition& definition, optional<int32_t> selected_compression, const path& capture_file) {
    auto writer = create_play_packet_capture_writer(capture_file).value();

    vector<PlayPacketEvent> captured;
    auto dispatcher = make_shared<PlayPacketEventDispatcher>([writer, &captured](const PlayPacketEvent& event) {
        require(writer->write(event).has_value(), "Actual proxy events must write to the session capture.");

        captured.push_back(event);
    });
    Fixture fixture(ProxyMode::AgentIntercept, dispatcher, definition.version);
    fixture.enter_play(selected_compression);
    const auto compression = fixture.server.session_snapshots().front().compression_threshold;
    const auto client_brand = brand_packet(definition, C2S, "vanilla");
    const auto server_brand = brand_packet(definition, S2C, "vanilla");

    fixture.client_packet(framed(client_brand, compression));

    fixture.expect_upstream(framed(client_brand, compression));

    const auto history = fixture.server.history_snapshot(fixture.session_number, {C2S, client_brand.identifier});

    require(!history.entries.empty() && history.entries.front().packet.payload == client_brand.payload, "The selected protocol must retain the original client brand bytes.");

    const auto& source = history.entries.front();

    require(decode_packet_structure(source.packet, source.context).status == StructuredDecodeStatus::Complete, "Known legacy and namespaced brand envelopes must remain inspectable after decryption.");

    const auto draft = fixture.server.create_draft(fixture.session_number, source);

    require(draft.has_value(), "The active session must stage its captured brand packet as a draft.");
    require(fixture.server.change_draft(fixture.session_number, {DraftAction::EditField, *draft, {}, "data.brand=\"modded\""}).has_value(), "A typed brand edit must rebuild the selected protocol's enclosing lengths.");
    require(fixture.server.send_draft(fixture.session_number, *draft).has_value(), "The explicitly edited draft must queue through the live encrypted connection.");

    fixture.expect_upstream(framed(brand_packet(definition, C2S, "modded"), compression));

    require(fixture.server.interception_command(fixture.session_number, {InterceptionAction::Arm, S2C, server_brand.identifier}).contains("enabled"), "Every profile must arm an ordinary server-to-client observation hold.");

    const auto follower = framed({OPAQUE_PACKET_IDENTIFIER, vector<byte>(OPAQUE_PAYLOAD_BYTES, byte{0xa5})}, compression);

    fixture.server_packet(joined(framed(server_brand, compression), follower));
    fixture.until([&] { return fixture.server.interception_snapshot(fixture.session_number).frames == 2; });
    const auto held = fixture.server.interception_snapshot(fixture.session_number).held;

    require(held.has_value(), "The first native brand must be held without losing its opaque follower.");

    const string edited_brand(300, 'b');

    require(fixture.server.interception_command(fixture.session_number, {InterceptionAction::EditField, S2C, 0, held->sequence, 1000, {}, "data.brand=\"" + edited_brand + "\""}).contains("saved"), "A growing typed hold edit must remain valid across short lengths and compression boundaries.");
    require(fixture.server.interception_command(fixture.session_number, {InterceptionAction::Forward, S2C, 0, held->sequence}).contains("queued"), "Explicit forwarding must encode the edited head and retain the original followers.");

    fixture.expect_client(joined(framed(brand_packet(definition, S2C, edited_brand), compression), follower));

    const auto evidence = fixture.server.fingerprint_snapshot(fixture.session_number);

    require(std::ranges::any_of(evidence.entries, [](const auto& entry) { return entry.signal == FingerprintSignal::ServerBrand && entry.value == "vanilla"; }),
        "Passive fingerprint evidence must retain the observed server brand rather than the explicitly edited value.");

    fixture.server.stop();
    dispatcher->close();

    require(
        dispatcher->dropped_events() == 0 &&
        dispatcher->sink_failures() == 0 &&
        writer->flush().has_value(),
        "Capture shutdown must drain accepted events and flush a valid file."
    );

    verify_capture(capture_file, captured, definition.version);
}

void exercise_offline_session(const ProtocolDefinition& definition) {
    Fixture fixture(ProxyMode::OfflineIntercept, {}, definition.version);
    fixture.begin_login();

    optional<int32_t> compression;
    vector<byte> login;
    if (definition.login.set_compression) {
        compression = COMPRESSION;
        login = framed({*definition.login.set_compression, {byte{COMPRESSION}}});
    }

    const auto success = framed({definition.login.success, fixture.success_payload()}, compression);
    login = joined(login, success);
    const auto server_brand = framed(brand_packet(definition, S2C, "vanilla"), compression);
    const auto first_part = span(server_brand).first(2);
    if (definition.login.acknowledged) {
        write(fixture.peer, buffer(login));
        require(fixture.receive(fixture.client, login.size()) == login, "Offline Login Success must reach the client.");

        const auto acknowledged = framed({*definition.login.acknowledged, {}}, compression);
        write(fixture.client, buffer(acknowledged));
        require(fixture.receive(fixture.peer, acknowledged.size()) == acknowledged, "Login Acknowledged must reach the server.");

        const auto finish = framed({*definition.finish_configuration, {}}, compression);
        write(fixture.peer, buffer(finish));
        require(fixture.receive(fixture.client, finish.size()) == finish, "The client must receive Finish Configuration.");
        write(fixture.client, buffer(finish));
        require(fixture.receive(fixture.peer, finish.size()) == finish, "The server must receive the Configuration acknowledgement.");
        write(fixture.peer, buffer(first_part.data(), first_part.size()));
    } else {
        write(fixture.peer, buffer(joined(login, first_part)));
        require(fixture.receive(fixture.client, login.size()) == login, "Login Success must reach the client before the first Play frame is complete.");
    }

    const auto opaque = framed({OPAQUE_PACKET_IDENTIFIER, {byte{0xff}, byte{0}}}, compression);
    write(fixture.peer, buffer(joined(span(server_brand).subspan(first_part.size()), opaque)));
    require(fixture.receive(fixture.client, server_brand.size()) == server_brand, "The first offline Play packet must retain its prefix across the Login boundary.");
    require(fixture.receive(fixture.client, opaque.size()) == opaque, "The next unknown packet must retain every byte.");

    const auto client_brand = framed(brand_packet(definition, C2S, "vanilla"), compression);
    write(fixture.client, buffer(client_brand));
    require(fixture.receive(fixture.peer, client_brand.size()) == client_brand, "Offline Play must preserve client traffic.");

    const auto session = fixture.server.session_snapshots().front();
    require(
        session.protocol == definition.version &&
        session.state == ProtocolState::Play &&
        session.compression_threshold == compression &&
        session.inspecting &&
        !session.wire_encrypted &&
        !session.ready,
        "Offline Play must permit inspection without encrypted sending privileges."
    );
    require(!fixture.server.script_send(session.number, brand_packet(definition, C2S, "vanilla"), C2S), "Offline inspection must reject injection.");

    m1tmc::PacketHistoryFilter login_filter;
    login_filter.name = "LOGIN_SUCCESS";
    const auto history = fixture.server.history_snapshot(session.number, login_filter);
    require(history.entries.size() == 1 && history.entries.front().context.state == ProtocolState::Login, "Live name search must find the same Login Success as the recorded event.");
}

void test_registered_version_sessions() {
    CaptureDirectory captures;
    size_t sessions = 0;

    for (const auto& definition : supported_protocols()) {
        exercise_offline_session(definition);
        for (const auto compression : COMPRESSION_SETTINGS) {
            if (!definition.login.set_compression && compression) {
                continue;
            }

            cout << "Session protocol=" << definition.version << " compression=" << (compression ? to_string(*compression) : "none") << '\n';
            exercise_encrypted_session(definition, compression, captures.file(definition.version, compression));
            ++sessions;
        }
    }

    require(sessions >= supported_protocols().size(), "Every registered protocol must complete at least one encrypted session.");

    cout << "Verified " << sessions << " encrypted sessions across " << supported_protocols().size() << " registered protocols.\n";
}

void test_configuration_restarts_cancel_replacements() {
    for (const auto& definition : supported_protocols()) {
        if (!definition.finish_configuration) {
            continue;
        }

        Fixture fixture(ProxyMode::AgentIntercept, {}, definition.version);
        fixture.enter_play();

        const auto compression = fixture.server.session_snapshots().front().compression_threshold;
        unsigned completions = 0;
        const auto replacement = brand_packet(definition, C2S, "vanilla");

        const auto on_invalidated = [&](expected<uint64_t, string> result) {
            require(!result && result.error().contains("Configuration"), "A valid restart must cancel its pending replacement explicitly.");
            require(fixture.server.session_snapshots().size() == 1 && !fixture.server.session_snapshots().front().ready, "Cancellation must see the connected session with injections already paused.");
            require(!fixture.server.script_replace(fixture.session_number, replacement, C2S, 1000, {}), "Cancellation callbacks must not rearm a rule in the retired Play context.");

            ++completions;
        };

        require(fixture.server.script_replace(fixture.session_number, replacement, C2S, 1000, on_invalidated).has_value(), "Each Configuration-capable profile must arm a pending replacement.");

        const auto start = framed({play_packet_identifier(definition.version, S2C, "start_configuration"), {}}, compression);
        const auto acknowledged = framed({play_packet_identifier(definition.version, C2S, "configuration_acknowledged"), {}}, compression);
        const auto finished = framed({*definition.finish_configuration, {}}, compression);

        fixture.server_packet(start);

        fixture.expect_client(start);

        require(completions == 1, "Starting Configuration must cancel the old replacement exactly once.");

        fixture.client_packet(acknowledged);

        fixture.expect_upstream(acknowledged);

        auto configuration_brand = brand_packet(definition, S2C, "vanilla");
        configuration_brand.identifier = *definition.configuration_custom_payload;
        const auto server_configuration = joined(framed(configuration_brand, compression), finished);

        fixture.server_packet(server_configuration);

        fixture.expect_client(server_configuration);

        const auto play_brand = framed(brand_packet(definition, C2S, "vanilla"), compression);

        fixture.client_packet(joined(finished, play_brand));

        fixture.expect_upstream(joined(finished, play_brand));

        require(fixture.server.session_snapshots().front().ready && fixture.server.session_snapshots().front().state == ProtocolState::Play, "Reconfiguration must restore the same native encrypted Play connection.");
        require(fixture.server.script_send(fixture.session_number, replacement, C2S).has_value(), "Explicit injection must resume only after Configuration completes.");

        fixture.expect_upstream(framed(replacement, compression));

        fixture.server.stop();

        require(completions == 1, "Shutdown must not repeat a replacement already cancelled by reconfiguration.");
    }
}

}

int main() {
    return m1tmc::test::run([] {
        test_registered_version_sessions();
        test_configuration_restarts_cancel_replacements();
        return 0;
    });
}
