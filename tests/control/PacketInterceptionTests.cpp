// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "codec/MinecraftCompression.hpp"
#include "codec/MinecraftFrameDecoder.hpp"
#include "control/InterceptionWorkspace.hpp"
#include "control/PacketInjection.hpp"
#include "control/PacketInterception.hpp"
#include "crypto/Crypto.hpp"
#include "protocol/MinecraftPacketDecoder.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <array>
#include <stdexcept>
#include <utility>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::AesCfb8Cipher;
using m1tmc::decode_compressed_packet;
using m1tmc::decode_minecraft_packet;
using m1tmc::encode_injected_packet;
using m1tmc::InterceptionStep;
using m1tmc::MinecraftFrameDecoder;
using m1tmc::MinecraftPacket;
using m1tmc::MinecraftSharedSecret;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::PacketInterception;
using m1tmc::ProtocolState;
using std::array;
using std::byte;
using std::int32_t;
using std::nullopt;
using std::optional;
using std::string;
using std::vector;
using std::chrono::milliseconds;

constexpr PacketContext C2S{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};
constexpr PacketContext S2C{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};
const MinecraftPacket SLOT{0x34, {byte{0}, byte{5}}};
const PacketInterception::Clock::time_point NOW{};

void test_rules() {
    const auto armed = m1tmc::parse_interception_rule("c2s 0x34 30000");

    require(
        armed &&
        armed->action == m1tmc::InterceptionAction::Arm &&
        armed->direction == C2S.direction &&
        armed->identifier == 52 &&
        armed->timeout_ms == 30000,
        "Rules must retain the exact selector and timeout without a console session field."
    );

    const auto defaults = m1tmc::parse_interception_rule("s2c 10");

    require(
        defaults &&
        defaults->timeout_ms == 5000 &&
        defaults->direction == S2C.direction,
        "Default timeout must be five seconds."
    );
    require(m1tmc::parse_interception_rule("c2s 52 100").has_value(), "The minimum timeout must remain accepted.");

    for (const auto* text :
        {"", "c2s", "any 52", "c2s -1", "c2s 0x", "c2s 2147483648", "c2s 52 99", "c2s 52 30001", "c2s 52 5000 extra", "c2s 52 18446744073709551616"}) {
        require(!m1tmc::parse_interception_rule(text), string("Invalid rule accepted: ") + text);
    }

    require(!m1tmc::parse_interception_rule(string(97, ' ')), "Rule input must remain bounded.");
}

void test_hold_and_release() {
    PacketInterception queue;

    require(queue.offer(SLOT, C2S, 1, {byte{1}}, NOW).output == vector<byte>{byte{1}}, "Interception must be transparent by default.");
    require(queue.arm(C2S.direction, 52, milliseconds(5000)).has_value(), "Rule should arm.");
    require(queue.offer({53, {}}, C2S, 2, {byte{2}}, NOW).step == InterceptionStep::Pass && queue.armed(), "Nonmatching IDs must pass without disarming.");
    require(queue.offer(SLOT, S2C, 3, {byte{3}}, NOW).step == InterceptionStep::Pass, "The same ID in the other direction must pass.");

    auto packet = SLOT;

    require(queue.offer(packet, C2S, 4, {byte{4}}, NOW).step == InterceptionStep::Held, "First match must be held.");

    packet.payload[1] = byte{8};

    require(queue.head()->packet.payload == SLOT.payload && queue.head()->sequence == 4, "Held inspection must own the outgoing packet.");
    require(
        queue.blocks(C2S.direction) &&
        !queue.blocks(S2C.direction) &&
        !queue.armed(),
        "A hold must block only its direction and consume the one-shot rule."
    );
    require(!queue.arm(S2C.direction, 10, milliseconds(5000)), "Rearming must not replace a held packet.");
    require(queue.offer({99, {}}, C2S, 5, {byte{5}}, NOW).step == InterceptionStep::Buffered, "Nonmatching followers must wait behind the head.");
    require(queue.offer(SLOT, S2C, 6, {byte{6}}, NOW).output == vector<byte>{byte{6}}, "Opposite traffic must continue while held.");
    require(!queue.release(5, true) && queue.queued_frames() == 2, "Stale or follower sequences must not release the head.");

    const auto released = queue.release(4, true);

    require(released && *released == vector<byte>{byte{5}}, "Drop must remove only the head, retaining followers in order.");
    require(
        !queue.head() &&
        !queue.armed() &&
        queue.queued_bytes() == 0,
        "Release must disarm and reset budgets."
    );
    require(queue.offer(SLOT, C2S, 7, {byte{7}}, NOW).step == InterceptionStep::Pass, "One-shot release must not intercept the next match.");
    require(queue.arm(C2S.direction, 52, milliseconds(5000)).has_value(), "Rearming after release should work.");

    queue.offer(SLOT, C2S, 8, {byte{8}}, NOW);

    require(!queue.release(4, true) && queue.head()->sequence == 8, "An earlier hold command must not affect a newly held packet.");
    require(queue.disable() == vector<byte>{byte{8}} && !queue.head(), "Disable must release unchanged.");
    require(!queue.arm(C2S.direction, -1, milliseconds(5000)) && !queue.arm(C2S.direction, 52, milliseconds(99)), "Invalid rules must be rejected by the backend too.");
}

void test_limits_and_deadline() {
    PacketInterception queue(2, 3);

    require(queue.arm(C2S.direction, 52, milliseconds(100)).has_value(), "Short timeout should arm.");

    queue.offer(SLOT, C2S, 1, {byte{1}}, NOW);
    queue.offer({99, {}}, C2S, 2, {byte{2}}, NOW + milliseconds(99));

    require(!queue.expired(NOW + milliseconds(99)) && queue.expired(NOW + milliseconds(100)), "Followers must not extend the head deadline.");

    const auto timeout = queue.offer({99, {}}, C2S, 3, {byte{3}}, NOW + milliseconds(100));

    require(timeout.step == InterceptionStep::TimeoutForward && timeout.output == vector<byte>{byte{1}, byte{2}, byte{3}}, "Timeout must forward the held prefix before the current frame.");
    require(!queue.head() && !queue.armed(), "Timeout must disarm.");

    for (const bool byte_limit : {false, true}) {
        require(queue.arm(C2S.direction, 52, milliseconds(100)).has_value(), "Limit test should arm.");

        queue.offer(SLOT, C2S, 4, {byte{4}}, NOW);

        if (!byte_limit) {
            queue.offer({99, {}}, C2S, 5, {byte{5}}, NOW);
        }

        const auto result = queue.offer({99, {}}, C2S, 6, byte_limit ? vector<byte>{byte{5}, byte{6}, byte{7}} : vector<byte>{byte{6}}, NOW);

        require(result.step == InterceptionStep::OverflowForward, "Both frame and byte limits must forward on overflow.");
        require(result.output == (byte_limit ? vector<byte>{byte{4}, byte{5}, byte{6}, byte{7}} : vector<byte>{byte{4}, byte{5}, byte{6}}), "Overflow must preserve the full prefix and current frame in order.");
        require(
            !queue.armed() &&
            !queue.head() &&
            queue.queued_bytes() == 0,
            "Overflow must release all held memory and disarm."
        );
    }

    require(queue.arm(C2S.direction, 52, milliseconds(100)).has_value(), "Oversized test should arm.");

    const auto oversized = queue.offer({52, vector<byte>(65537)}, C2S, 7, {byte{7}}, NOW);

    require(oversized.step == InterceptionStep::OverflowForward && oversized.output == vector<byte>{byte{7}}, "Compressed large payloads must not bypass the inspection payload limit.");
    require(queue.arm(C2S.direction, 52, milliseconds(100)).has_value(), "Clear test should arm.");

    queue.offer(SLOT, C2S, 8, {byte{8}}, NOW);
    queue.clear();

    require(
        !queue.head() &&
        !queue.blocks(C2S.direction) &&
        queue.disable().empty(),
        "Session closure must discard retained frames without forwarding."
    );
}

void test_small_packet_burst() {
    PacketInterception queue;

    require(queue.frame_limit() == 4096 && queue.byte_limit() == 1024 * 1024, "Default budgets must allow small-packet bursts while retaining the byte cap.");
    require(queue.arm(C2S.direction, 52, milliseconds(30000)).has_value(), "Burst fixture should arm.");

    queue.offer(SLOT, C2S, 1, {byte{1}}, NOW);

    for (std::uint64_t sequence = 2; sequence <= 1000; ++sequence) {
        const auto step = queue.offer({99, {}}, C2S, sequence, {byte{2}}, NOW + milliseconds(sequence * 20));

        require(step.step == InterceptionStep::Buffered, "1000 tiny packets over 20 seconds must not trigger the previous 128-frame overflow.");
    }

    require(queue.head() && queue.queued_bytes() == 1000, "Tiny packet inspection must remain available within its timeout.");

    for (std::uint64_t sequence = 1001; sequence <= 4096; ++sequence) {
        queue.offer({99, {}}, C2S, sequence, {byte{2}}, NOW + milliseconds(20000));
    }

    const auto overflow = queue.offer({99, {}}, C2S, 4097, {byte{3}}, NOW + milliseconds(20000));

    require(
        overflow.step == InterceptionStep::OverflowForward &&
        overflow.output.size() == 4097 &&
        overflow.output.front() == byte{1} &&
        overflow.output.back() == byte{3},
        "The larger frame budget must still enforce ordered overflow release."
    );
}

void test_disconnect_and_old_deadline() {
    PacketInterception queue;

    require(queue.arm(C2S.direction, 52, milliseconds(5000)).has_value(), "Lifecycle fixture must arm.");

    queue.offer(SLOT, C2S, 1, {byte{1}}, NOW);

    require(queue.edit_field(1, "slotId=8").has_value(), "Lifecycle fixture must edit.");

    const auto old_deadline = queue.deadline();
    queue.clear();

    require(
        !queue.head() &&
        !queue.edited() &&
        queue.queued_frames() == 0 &&
        queue.queued_bytes() == 0 &&
        queue.revision() == 0,
        "Close must clear the held frame, edits, followers and revision."
    );
    require(!queue.expired(*old_deadline) && !queue.forward(1, nullopt), "A delayed timeout or command must not release a closed hold.");
    require(queue.arm(C2S.direction, 52, milliseconds(5000)).has_value(), "A fresh lifecycle must arm independently.");

    queue.offer(SLOT, C2S, 2, {byte{2}}, NOW + milliseconds(1000));

    require(!queue.expired(*old_deadline), "An old timer callback must not expire a newer hold early.");
    require(!queue.edit_field(1, "slotId=3") && queue.head()->sequence == 2, "An old edit must not touch a fresh hold.");
    require(queue.release(2, true)->empty() && !queue.head(), "Dropping a lone head must produce no socket bytes.");
}

void test_unlimited_holds() {
    for (const auto action : {m1tmc::InterceptionAction::Forward, m1tmc::InterceptionAction::Drop, m1tmc::InterceptionAction::Disable}) {
        PacketInterception queue;

        require(queue.arm(C2S.direction, SLOT.identifier, nullopt).has_value(), "An unlimited hold must arm explicitly without a duration.");

        queue.offer(SLOT, C2S, 1, {byte{1}}, NOW);
        queue.offer(SLOT, C2S, 2, {byte{2}}, NOW + milliseconds(60000));

        require(
            queue.head() &&
            !queue.deadline() &&
            !queue.expired(NOW + std::chrono::hours(24)),
            "Unlimited holds must have no deadline and remain held beyond the former maximum."
        );

        const auto output = action == m1tmc::InterceptionAction::Disable ? queue.disable() : *queue.release(1, action == m1tmc::InterceptionAction::Drop);

        require(output == (action == m1tmc::InterceptionAction::Drop ? vector<byte>{byte{2}} : vector<byte>{byte{1}, byte{2}}) && !queue.head(), "Forward, Drop and Disable must release an unlimited hold and its ordered followers.");
    }

    PacketInterception queue(1, 16);

    require(queue.arm(C2S.direction, SLOT.identifier, nullopt).has_value(), "Overflow fixture must arm without a deadline.");

    queue.offer(SLOT, C2S, 3, {byte{3}}, NOW);

    require(queue.edit_field(3, "slotId=8").has_value(), "Unlimited holds must support local editing.");

    const auto overflow = queue.offer(SLOT, C2S, 4, {byte{4}}, NOW + milliseconds(60000));

    require(
        overflow.step == InterceptionStep::OverflowForward &&
        overflow.output == vector<byte>{byte{3}, byte{4}} &&
        !queue.head(),
        "Buffer overflow must forward original traffic even after an unlimited hold was edited."
    );
    require(queue.arm(C2S.direction, SLOT.identifier, milliseconds(100)).has_value(), "Timed mode must remain available.");

    queue.offer(SLOT, C2S, 5, {byte{5}}, NOW);
    const auto old_deadline = queue.deadline();
    queue.disable();

    require(queue.arm(C2S.direction, SLOT.identifier, nullopt).has_value(), "A timed hold must be replaceable with an unlimited hold.");

    queue.offer(SLOT, C2S, 6, {byte{6}}, NOW);

    require(!queue.expired(*old_deadline) && queue.head()->sequence == 6, "An old timed deadline must not expire the later unlimited hold.");

    queue.clear();

    require(
        !queue.head() &&
        !queue.deadline() &&
        queue.queued_bytes() == 0 &&
        !queue.armed(),
        "Disconnect cleanup must discard unlimited holds and pending bytes."
    );

    const auto parsed = m1tmc::parse_interception_rule("s2c 0x34 unlimited");

    require(parsed && parsed->hold_mode == m1tmc::InterceptionHoldMode::UntilReleased, "Manual parsing must explicitly represent unlimited mode.");
}

void test_edit_lifecycle() {
    PacketInterception queue;

    require(queue.arm(C2S.direction, 52, milliseconds(30000)).has_value(), "Edit fixture must arm.");

    queue.offer(SLOT, C2S, 42, {byte{1}}, NOW);
    queue.offer({99, {}}, C2S, 43, {byte{2}}, NOW);
    const auto deadline = queue.deadline();

    require(queue.edit_field(42, "slotId=7").has_value(), "Typed held editing must use schema fields.");
    require(
        queue.edited() &&
        queue.edited()->payload == vector<byte>{byte{0}, byte{7}} &&
        queue.head()->packet.payload == SLOT.payload,
        "Edits must preserve the original held packet."
    );

    const auto revision = queue.revision();

    require(
        !queue.edit_field(42, "slotId=9") &&
        queue.revision() == revision &&
        queue.edited()->payload[1] == byte{7},
        "Invalid edits must roll back without changing revision."
    );
    require(!queue.edit(41, {}) && !queue.edit(42, vector<byte>(65537)), "Stale or oversized edits must fail.");
    require(queue.deadline() == deadline && queue.queued_bytes() == 2, "Editing must not extend the timeout or replace the original wire queue.");
    require(
        queue.reset(42).has_value() &&
        !queue.edited() &&
        queue.revision() > revision,
        "Reset must restore the original working copy."
    );
    require(queue.edit(42, {byte{0}, byte{8}}).has_value(), "Valid raw edit must save locally.");
    require(queue.disable() == vector<byte>{byte{1}, byte{2}} && !queue.edited(), "Disable must discard edits and release original frames.");

    for (const bool timeout : {false, true}) {
        PacketInterception bounded(1, 100);

        require(bounded.arm(C2S.direction, 52, milliseconds(100)).has_value(), "Automatic release fixture must arm.");

        bounded.offer(SLOT, C2S, 1, {byte{1}}, NOW);

        require(bounded.edit_field(1, "slotId=8").has_value(), "Automatic release fixture must edit.");

        const auto result = bounded.offer({99, {}}, C2S, 2, {byte{2}}, NOW + milliseconds(timeout ? 100 : 0));

        require(result.output == vector<byte>{byte{1}, byte{2}} && !bounded.edited(), "Timeout and overflow must discard unsent edits and preserve original bytes.");
    }

    PacketInterception budget(2, 4);

    require(budget.arm(C2S.direction, 0x7FFF, milliseconds(5000)).has_value(), "Budget fixture must arm.");

    budget.offer({0x7FFF, {}}, C2S, 1, {byte{1}}, NOW);

    require(budget.edit(1, vector<byte>(100)).has_value(), "A local edit may exceed the remaining wire budget.");
    require(
        !budget.forward(1, nullopt) &&
        budget.head() &&
        budget.edited(),
        "Oversized edited forwarding must fail atomically with the hold intact."
    );
    require(budget.disable() == vector<byte>{byte{1}}, "Failed edited forwarding must leave the original queue intact.");
}

void test_selective_hold_policy() {
    using m1tmc::InterceptionPolicy;

    for (const auto timeout : {optional<milliseconds>{milliseconds(100)}, optional<milliseconds>{}}) {
        PacketInterception queue;

        require(queue.arm(C2S.direction, SLOT.identifier, timeout, InterceptionPolicy::SelectedOnly).has_value(), "Selective interception must support both duration modes.");
        require(queue.offer(SLOT, C2S, 1, {byte{1}}, NOW).step == InterceptionStep::Held, "The first match must be held.");

        for (uint64_t sequence = 2; sequence <= 3; ++sequence) {
            const auto passed = queue.offer(SLOT, C2S, sequence, {static_cast<byte>(sequence)}, NOW + milliseconds(10));

            require(passed.step == InterceptionStep::Pass && passed.output == vector<byte>{static_cast<byte>(sequence)}, "Even later matching packets must pass unchanged without followers.");
        }

        require(
            queue.queued_frames() == 1 &&
            queue.queued_bytes() == 1 &&
            queue.frame_limit() == 1,
            "Selective mode must retain only the bounded head frame."
        );

        if (timeout) {
            const auto expired = queue.offer(SLOT, C2S, 4, {byte{4}}, NOW + milliseconds(100));

            require(expired.step == InterceptionStep::TimeoutForward && expired.output == vector<byte>{byte{1}, byte{4}}, "Timed selective holds must fail open once at the current stream position.");

        } else {
            require(!queue.expired(NOW + std::chrono::hours(24)), "Unlimited selective holds must not expire.");
            require(queue.release(1, true)->empty() && !queue.release(1, false), "Drop must discard only the selected packet and reject stale release.");
        }

        require(queue.arm(C2S.direction, SLOT.identifier, std::nullopt, InterceptionPolicy::SelectedOnly).has_value(), "Selective mode must rearm.");

        queue.offer(SLOT, C2S, 5, {byte{5}}, NOW);

        require(queue.disable() == vector<byte>{byte{5}} && queue.queued_bytes() == 0, "Disable must release only the original head and clean up.");
        require(queue.arm(C2S.direction, SLOT.identifier, std::nullopt, InterceptionPolicy::SelectedOnly).has_value(), "Disconnect fixture must arm a new selective hold.");

        queue.offer(SLOT, C2S, 6, {byte{6}}, NOW);
        queue.clear();

        require(!queue.head() && !queue.armed(), "Disconnect must discard selective state.");
    }

    require(
        m1tmc::parse_interception_rule("c2s 0x34 unlimited")->policy == InterceptionPolicy::PreserveOrder &&
        m1tmc::parse_interception_rule("c2s 0x34 unlimited selected")->policy == InterceptionPolicy::SelectedOnly,
        "Existing manual consumers must retain order unless the new policy is explicit."
    );
}

void test_rejected_edit_forwards_original() {
    PacketInterception queue;
    const auto original = encode_injected_packet(SLOT, C2S, 8);

    require(original.has_value(), "The compressed original slot packet must encode.");
    require(queue.arm(C2S.direction, SLOT.identifier, std::nullopt, m1tmc::InterceptionPolicy::SelectedOnly).has_value(), "The rejected-edit fixture must arm a selective hold.");
    require(queue.offer(SLOT, C2S, 1, *original, NOW).step == InterceptionStep::Held, "The original packet must be held.");

    const auto revision = queue.revision();

    require(
        !queue.edit_field(1, "slotId=9") &&
        !queue.edited() &&
        queue.revision() == revision,
        "A rejected first edit must leave no replacement or revision change."
    );

    const auto forwarded = queue.forward(1, 8);

    require(forwarded && *forwarded == *original, "Forward after a rejected edit must retain the exact original compressed frame.");
    require(!queue.forward(1, 8), "The original packet must only be released once.");
}

void test_encrypted_stream(bool drop, optional<int32_t> threshold, const PacketContext& context, bool edit,
    m1tmc::InterceptionPolicy policy = m1tmc::InterceptionPolicy::PreserveOrder) {
    PacketInterception queue;
    const MinecraftPacket prefix{0x7FFF, {byte{1}}};
    const MinecraftPacket target{0x7FFE, vector<byte>(1024, byte{2})};
    const MinecraftPacket follower{0x7FFD, {byte{3}}};
    const MinecraftPacket suffix{0x7FFC, {byte{4}}};
    MinecraftSharedSecret secret{};
    auto encryptor = AesCfb8Cipher::create_encryptor(secret);
    auto decryptor = AesCfb8Cipher::create_decryptor(secret);

    require(encryptor && decryptor, "Ciphers must initialize.");

    MinecraftFrameDecoder decoder;
    const auto write = [&](const vector<byte>& bytes) {
        const auto encrypted = encryptor->process(bytes);

        require(encrypted.has_value(), "Released plaintext must encrypt.");

        for (const auto value : *encrypted) {
            const auto decoded = decryptor->process(array<byte, 1>{value});

            require(decoded.has_value(), "Continuous stream must decrypt through arbitrary fragmentation.");
            require(decoder.append(*decoded).has_value(), "Released stream bytes must fit in the frame buffer.");
        }
    };
    const auto frame = [&](const MinecraftPacket& packet) {
        const auto encoded = encode_injected_packet(packet, context, threshold);

        require(encoded.has_value(), "Fixture packet must encode.");

        return *encoded;
    };
    write(frame(prefix));

    require(queue.arm(context.direction, target.identifier, milliseconds(5000), policy).has_value(), "Stream test should arm.");

    const auto held = queue.offer(target, context, 2, frame(target), NOW);
    const auto buffered = queue.offer(follower, context, 3, frame(follower), NOW);

    require(held.output.empty(), "Held packets must not advance the destination cipher.");

    const bool selective = policy == m1tmc::InterceptionPolicy::SelectedOnly;

    require(selective ? buffered.step == InterceptionStep::Pass : buffered.output.empty(), "Followers must follow the selected holding policy.");

    if (selective) {
        write(buffered.output);
    }

    const MinecraftPacket edited_target{target.identifier, vector<byte>(17, byte{9})};

    if (edit) {
        require(queue.edit(2, edited_target.payload).has_value(), "Stream fixture must save an edit across the compression threshold.");
    }

    const auto released = drop ? queue.release(2, true) : queue.forward(2, threshold);

    require(released.has_value(), "Stream release should succeed.");

    write(*released);
    write(frame(suffix));
    vector<MinecraftPacket> expected;

    if (drop) {
        expected = {prefix, follower, suffix};
    } else if (selective) {
        expected = {prefix, follower, edit ? edited_target : target, suffix};
    } else {
        expected = {prefix, edit ? edited_target : target, follower, suffix};
    }

    require(!queue.forward(2, threshold), "A released packet must never be transmitted twice.");

    for (const auto& packet : expected) {
        const auto next = decoder.next_frame();

        require(next && next->has_value(), "Released ciphertext must contain complete ordered frames.");

        auto body = (**next).packet_data;

        if (threshold) {
            const auto uncompressed = decode_compressed_packet(body, *threshold);

            require(uncompressed.has_value(), "Released compression must remain valid.");

            body = *uncompressed;
        }

        const auto decoded = decode_minecraft_packet(body);

        require(
            decoded &&
            decoded->identifier == packet.identifier &&
            decoded->payload == packet.payload,
            "Dropping or forwarding the head must preserve prefix, followers, suffix and cipher state."
        );
    }

    require(!decoder.next_frame()->has_value(), "Drop must not leak an extra frame.");
}

}

int main() {
    test_selective_hold_policy();
    test_encrypted_stream(false, 256, C2S, true, m1tmc::InterceptionPolicy::SelectedOnly);
    test_encrypted_stream(false, std::nullopt, S2C, false, m1tmc::InterceptionPolicy::SelectedOnly);
    test_encrypted_stream(true, 0, C2S, false, m1tmc::InterceptionPolicy::SelectedOnly);
    test_disconnect_and_old_deadline();
    test_edit_lifecycle();
    test_rejected_edit_forwards_original();
    test_unlimited_holds();
    test_small_packet_burst();
    test_rules();
    test_hold_and_release();
    test_limits_and_deadline();

    for (const auto& context : {C2S, S2C}) {
        for (const auto threshold : array<optional<int32_t>, 3>{nullopt, 0, 256}) {
            for (const bool edit : {false, true}) {
                test_encrypted_stream(false, threshold, context, edit);
                test_encrypted_stream(true, threshold, context, edit);
            }
        }
    }
}
