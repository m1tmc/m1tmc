// SPDX-License-Identifier: MPL-2.0

#include "ExperimentTestSupport.hpp"
#include "control/ExperimentValue.hpp"

namespace m1tmc::test::experiments {

void test_replacement_identity_deadline_and_framing() {
    using m1tmc::PacketReplacement;
    const auto now = PacketReplacement::Clock::now();
    const m1tmc::PacketContext context{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer};
    const m1tmc::MinecraftPacket original{52, {std::byte{0}, std::byte{5}}};
    const m1tmc::MinecraftPacket replacement{52, {std::byte{0}, std::byte{0}}};
    const std::vector<std::byte> frame{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{5}};
    PacketReplacement rule;

    require(rule.arm(replacement, context, 100, now).has_value(), "Valid replacement must arm.");
    require(!rule.arm(replacement, context, 100, now), "An active replacement must not be overwritten.");

    auto other = context;
    other.direction = PacketDirection::ServerToClient;
    auto passed = rule.offer(original, other, 1, frame, {}, now);

    require(
        passed.frame == frame &&
        !passed.completion &&
        rule.active(),
        "Wrong direction must preserve the original frame."
    );

    passed = rule.offer({53, {}}, context, 2, frame, {}, now);

    require(passed.frame == frame && !passed.completion, "Wrong packet IDs must not consume the rule.");

    auto replaced = rule.offer(original, context, 3, frame, {}, now);

    require(replaced.frame == std::vector<std::byte>{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{0}}, "Replacement must substitute exactly one framed packet.");
    require(replaced.completion.has_value(), "A substituted packet must complete its one-shot rule.");
    require(replaced.completion->has_value(), "A substituted packet must report successful completion.");
    require(**replaced.completion == 3, "Completion must identify the exact substituted packet occurrence.");
    require(!rule.active(), "A successful one-shot replacement must disarm immediately.");
    require(rule.offer(original, context, 4, frame, {}, now).frame == frame, "Later packets must remain unchanged.");
    require(rule.arm(replacement, context, 100, now).has_value(), "Replacement must rearm after completion or cancellation.");

    auto timed_out = rule.offer(original, context, 5, frame, {}, now + std::chrono::milliseconds(100));

    require(
        timed_out.frame == frame &&
        timed_out.completion &&
        !*timed_out.completion &&
        !rule.active(),
        "Deadline must preserve the original even if the timer callback is delayed."
    );
    require(rule.arm(replacement, context, 100, now).has_value(), "Replacement must rearm after completion or cancellation.");

    rule.cancel();

    require(rule.offer(original, context, 6, frame, {}, now).frame == frame, "Cancellation must leave no replacement behind.");
    require(!rule.arm({52, {std::byte{0}, std::byte{9}}}, context, 100, now), "Invalid typed replacements must be rejected before arming.");
    require(rule.arm(replacement, context, 100, now).has_value(), "Replacement must rearm after completion or cancellation.");

    other = context;
    other.protocol_version = 771;
    auto changed = rule.offer(original, other, 7, frame, {}, now);

    require(
        changed.frame == frame &&
        changed.completion &&
        !*changed.completion &&
        !rule.active(),
        "Protocol changes must disarm and preserve traffic."
    );
    require(rule.arm(replacement, context, 100, now).has_value(), "Replacement must rearm after completion or cancellation.");

    auto compressed = rule.offer(original, context, 8, frame, 256, now);

    require(compressed.frame == std::vector<std::byte>{std::byte{4}, std::byte{0}, std::byte{52}, std::byte{0}, std::byte{0}}, "Replacement must respect the compression envelope.");
}

void test_replacement_permission_isolation() {
    using m1tmc::PacketReplacement;
    const auto now = PacketReplacement::Clock::now();
    const m1tmc::PacketContext context{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer};
    const m1tmc::MinecraftPacket original{52, {std::byte{0}, std::byte{5}}};
    const std::vector<std::byte> frame{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{5}};
    PacketReplacement rule;
    const m1tmc::MinecraftPacket replacement{52, {std::byte{0}, std::byte{0}}};
    auto permission = std::make_shared<std::atomic<bool>>(false);

    require(!rule.arm(replacement, context, 100, now, permission), "Cancelled submissions must never arm a forwarding replacement.");

    permission = std::make_shared<std::atomic<bool>>(true);

    require(rule.arm(replacement, context, 100, now, permission).has_value(), "A reviewed replacement must accept its own cancellation scope.");

    permission->store(false);
    const auto cancelled = rule.offer(original, context, 9, frame, {}, now);

    require(
        cancelled.frame == frame &&
        !cancelled.replacement &&
        cancelled.completion &&
        !*cancelled.completion &&
        !rule.active(),
        "Source cancellation before the forwarding decision must preserve the original even before a queued Stop runs."
    );

    const auto next_permission = std::make_shared<std::atomic<bool>>(true);

    require(rule.arm(replacement, context, 100, now, next_permission).has_value(), "A later arm must accept an independent permission.");

    permission->store(false);

    require(rule.offer(original, context, 10, frame, {}, now).replacement.has_value() && next_permission->load(), "An old cancellation token must not invalidate a later arm.");
}

void test_conditional_one_shot_replacement() {
    using m1tmc::PacketReplacement;
    using nlohmann::json;
    const auto now = PacketReplacement::Clock::now();
    const m1tmc::PacketContext context{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer};
    const m1tmc::MinecraftPacket original{52, {std::byte{0}, std::byte{5}}};
    const std::vector<std::byte> frame{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{5}};
    PacketReplacement rule;
    const json incoming{{"packet", "incoming"}};
    const json slot_input{{"get", "/fields/slotId"}, {"type", "number"}, {"input", incoming}};
    const json slot_is_three{{"operation", "equal"}, {"inputs", json::array({slot_input, 3})}};

    for (const string decision : {"pass", "drop", "modify"}) {
        json configuration{{"input", "incoming"}, {"condition", slot_is_three}, {"decision", decision}, {"continuous", false}};

        if (decision == "modify") {
            configuration["field"] = "slotId";
            configuration["value"] = 4;
        }

        m1tmc::PacketReplacementRequest selected{original};
        selected.rule = *m1tmc::parse_packet_replacement_rule(configuration);

        require(rule.arm(selected, context, 100, now).has_value(), "Conditional one-shot decisions must arm without consuming an event.");

        auto event = slot_event();
        event.origin = m1tmc::PlayPacketOrigin::Received;

        for (unsigned value = 0; value < 3; ++value) {
            event.original.payload = {std::byte{0}, static_cast<std::byte>(value)};
            const std::vector<std::byte> original_frame{std::byte{3}, std::byte{52}, std::byte{0}, static_cast<std::byte>(value)};
            const auto passed = rule.offer({52, event.original.payload}, context, 20 + value, original_frame, {}, now + std::chrono::milliseconds(value * 40), &event);

            require(
                passed.frame == original_frame &&
                !passed.completion &&
                !passed.replacement &&
                passed.decision.empty() &&
                rule.active() &&
                rule.deadline() == now + std::chrono::milliseconds(100),
                "False predicates must forward unchanged without completing, consuming or extending a one-shot arm."
            );
        }

        event.original.payload = {std::byte{0}, std::byte{3}};
        const std::vector<std::byte> matched_frame{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{3}};
        const auto accepted = rule.offer({52, event.original.payload}, context, 23, matched_frame, {}, now + std::chrono::milliseconds(99), &event);
        auto expected_frame = matched_frame;

        if (decision == "drop") {
            expected_frame.clear();
        } else if (decision == "modify") {
            expected_frame = {std::byte{3}, std::byte{52}, std::byte{0}, std::byte{4}};
        }

        require(accepted.frame == expected_frame, "The first qualifying decision must produce its exact Pass, Drop or Modify frame.");
        require(accepted.completion.has_value(), "The first qualifying decision must consume its one-shot arm.");
        require(accepted.completion->has_value(), "The first qualifying decision must complete successfully.");
        require(**accepted.completion == 23, "Conditional completion must identify the first qualifying packet occurrence.");
        require(!rule.active(), "The first qualifying decision must disarm before another packet arrives.");

        const auto later = rule.offer({52, event.original.payload}, context, 24, matched_frame, {}, now + std::chrono::milliseconds(99), &event);

        require(
            later.frame == matched_frame &&
            !later.completion &&
            !later.replacement,
            "A second qualifying packet must pass after the one-shot has been consumed."
        );
        require(rule.arm(selected, context, 100, now).has_value(), "The deadline test must start with a fresh arm.");

        event.original.payload = {std::byte{0}, std::byte{2}};
        const std::vector<std::byte> false_frame{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{2}};

        for (const auto elapsed : {1, 50, 99}) {
            const auto ignored = rule.offer({52, event.original.payload}, context, 25, false_frame, {}, now + std::chrono::milliseconds(elapsed), &event);

            require(
                ignored.frame == false_frame &&
                !ignored.selected &&
                !ignored.completion &&
                rule.active(),
                "Repeated false predicates must leave the original deadline running."
            );
        }

        event.original.payload = {std::byte{0}, std::byte{3}};
        const auto expired = rule.offer({52, event.original.payload}, context, 26, matched_frame, {}, now + std::chrono::milliseconds(100), &event);

        require(
            expired.frame == matched_frame &&
            expired.completion &&
            !*expired.completion &&
            !rule.active(),
            "Even a qualifying packet at the exact deadline must pass unchanged and revoke the expired one-shot."
        );

        const auto allowed = std::make_shared<std::atomic<bool>>(true);

        require(rule.arm(selected, context, 100, now, allowed).has_value(), "A cancelled one-shot must not inherit earlier acceptance.");

        event.original.payload = {std::byte{0}, std::byte{2}};
        rule.offer({52, event.original.payload}, context, 27, false_frame, {}, now, &event);
        allowed->store(false);
        event.original.payload = {std::byte{0}, std::byte{3}};
        const auto revoked = rule.offer({52, event.original.payload}, context, 28, matched_frame, {}, now, &event);

        require(
            revoked.frame == matched_frame &&
            revoked.completion &&
            !*revoked.completion &&
            !rule.active(),
            "Cancellation after false predicates must still prevent the first qualifying decision."
        );
    }
}

void test_continuous_drop_across_protocols_and_directions() {
    using m1tmc::PacketReplacement;
    using nlohmann::json;
    const auto now = PacketReplacement::Clock::now();
    const std::vector<std::byte> frame{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{5}};
    PacketReplacement rule;
    const json incoming{{"packet", "incoming"}};
    const json first_byte{{"get", "/payload/0"}, {"type", "number"}, {"input", incoming}};
    const json predicate{{"operation", "equal"}, {"inputs", json::array({first_byte, 5})}};

    for (const auto protocol : {47, 772}) {
        for (const auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
            const m1tmc::PacketContext bound{protocol, m1tmc::ProtocolState::Play, direction};

            for (const auto identifier : {32767, 32766}) {
                const auto configuration = m1tmc::parse_packet_replacement_rule({{"input", "incoming"}, {"condition", predicate}, {"decision", "drop"}, {"continuous", true}});

                require(configuration.has_value(), "Native packet reads and comparisons must validate without an observation.");

                m1tmc::PacketReplacementRequest request{identifier, {}};
                request.rule = *configuration;
                const auto permission = std::make_shared<std::atomic<bool>>(true);

                require(rule.arm(request, bound, 100, now, permission).has_value(), "Unknown packet IDs must support explicit Drop across registered versions and both directions.");

                m1tmc::PlayPacketEvent event;
                event.session_id = "test-session";
                event.origin = m1tmc::PlayPacketOrigin::Received;
                event.protocol_generation = 3;
                event.original = {bound, identifier, {}, {std::byte{5}}};
                const MinecraftPacket packet{identifier, event.original.payload};
                auto passed_event = event;
                passed_event.original.payload[0] = std::byte{4};
                const auto unchanged = rule.offer({identifier, passed_event.original.payload}, bound, 11, frame, {}, now, &passed_event);

                require(
                    unchanged.frame == frame &&
                    unchanged.decision == "script_passed" &&
                    rule.active(),
                    "A false native predicate must pass the original without ending a continuous rule."
                );

                for (unsigned iteration = 0; iteration < 3; ++iteration) {
                    const auto dropped = rule.offer(packet, bound, 12 + iteration, frame, {}, now + std::chrono::hours(1), &event);

                    require(
                        dropped.frame.empty() &&
                        dropped.completion &&
                        *dropped.completion &&
                        dropped.decision == "script_dropped" &&
                        rule.active(),
                        "Continuous Drop must suppress each original, remain active and have no one-shot timeout."
                    );
                }

                permission->store(false);
                const auto cancelled = rule.offer(packet, bound, 15, frame, {}, now, &event);

                require(
                    cancelled.frame == frame &&
                    cancelled.completion &&
                    !*cancelled.completion &&
                    !rule.active(),
                    "Cancellation must win before the next decision commits."
                );
            }
        }
    }
}

void test_calculated_field_replacement_fails_open() {
    using m1tmc::PacketReplacement;
    using nlohmann::json;
    const auto now = PacketReplacement::Clock::now();
    const m1tmc::PacketContext context{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer};
    const m1tmc::MinecraftPacket original{52, {std::byte{0}, std::byte{5}}};
    const std::vector<std::byte> frame{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{5}};
    PacketReplacement rule;
    const json incoming{{"packet", "incoming"}};
    auto event = slot_event();
    event.origin = m1tmc::PlayPacketOrigin::Received;
    m1tmc::PacketReplacementRequest request{original};
    const json slot{{"get", "/fields/slotId"}, {"type", "number"}, {"input", incoming}};
    request.rule = *m1tmc::parse_packet_replacement_rule({
        {"input", "incoming"},
        {"condition", true},
        {"decision", "modify"},
        {"continuous", false},
        {"field", "slotId"},
        {"value", {{"operation", "add"}, {"inputs", json::array({slot, 1})}}}
    });

    require(rule.arm(request, context, 100, now).has_value(), "A validated native calculation must arm a one-shot field edit.");

    const auto calculated = rule.offer(original, context, 16, frame, {}, now, &event);

    require(
        calculated.replacement &&
        calculated.replacement->payload == std::vector<std::byte>{std::byte{0}, std::byte{6}} &&
        !rule.active(),
        "Modify must use the actual arriving field and the existing typed encoder, then disarm one-shot."
    );
    require(rule.arm(request, context, 100, now).has_value(), "A later arm must not inherit the previous decision.");

    event.original.payload.clear();
    const auto malformed = rule.offer({52, {}}, context, 17, frame, {}, now, &event);

    require(
        malformed.frame == frame &&
        malformed.completion &&
        !*malformed.completion &&
        !rule.active(),
        "Missing decoded fields must fail open and disarm, never fabricate a replacement."
    );
    require(rule.arm(request, context, 100, now).has_value(), "A valid expression must still enforce the arriving packet's typed field range.");

    event.original.payload = {std::byte{0}, std::byte{8}};
    const std::vector<std::byte> slot_eight{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{8}};
    const auto invalid_value = rule.offer({52, event.original.payload}, context, 18, slot_eight, {}, now, &event);

    require(
        invalid_value.selected &&
        invalid_value.frame == slot_eight &&
        invalid_value.completion &&
        !*invalid_value.completion &&
        !rule.active(),
        "An out-of-range calculated field must fail open through the existing codec, without forwarding both packets."
    );

    request.packet.identifier = 32767;

    require(rule.arm(request, context, 100, now).has_value(), "An unsupported layout can be checked safely at its first decision.");

    event.original.identifier = 32767;
    event.original.payload.clear();
    const auto unsupported = rule.offer({32767, {}}, context, 18, frame, {}, now, &event);

    require(
        unsupported.frame == frame &&
        unsupported.completion &&
        !*unsupported.completion &&
        !rule.active(),
        "Unknown layouts must not acquire a field encoder."
    );
}

void test_registry_field_replacement_with_compression() {
    using m1tmc::PacketReplacement;
    using nlohmann::json;
    const auto now = PacketReplacement::Clock::now();
    const json incoming{{"packet", "incoming"}};

    for (const auto protocol : {766, 772}) {
        const m1tmc::PacketContext metadata_context{protocol, m1tmc::ProtocolState::Play, PacketDirection::ServerToClient};
        const auto id = m1tmc::test::play_packet_identifier(protocol, metadata_context.direction, "entity_metadata");
        const auto type = protocol == 766 ? std::byte{26} : std::byte{30};
        const MinecraftPacket metadata{id, {std::byte{42}, std::byte{17}, type, std::byte{3}, std::byte{255}}};
        const json value{{"get", "/fields/metadata[0].value.variantId"}, {"type", "number"}, {"input", incoming}};
        m1tmc::PacketReplacementRequest request{metadata};
        const auto parsed = m1tmc::parse_packet_replacement_rule({
            {"input", "incoming"},
            {"condition", true},
            {"decision", "modify"},
            {"continuous", true},
            {"field", "metadata[0].value.variantId"},
            {"value", {{"operation", "add"}, {"inputs", json::array({value, 1})}}}
        });

        require(parsed.has_value(), "Registry field calculations must meet the existing inline rule validation.");

        request.rule = *parsed;
        auto observed = slot_event();
        observed.origin = m1tmc::PlayPacketOrigin::Received;
        observed.original = {metadata_context, id, {}, metadata.payload};
        PacketReplacement transformation;
        const auto permission = std::make_shared<std::atomic<bool>>(true);

        require(transformation.arm(request, metadata_context, 100, now, permission).has_value(), "Registry-aware native interception must use the existing immutable rule path.");

        for (const auto compression : {std::optional<std::int32_t>{}, std::optional<std::int32_t>{1}}) {
            const auto wire = *m1tmc::encode_injected_packet(metadata, metadata_context, compression);
            const auto modified = transformation.offer(metadata, metadata_context, 50, wire, compression, now, &observed);
            auto expected = metadata;
            expected.payload[3] = std::byte{4};

            require(
                modified.replacement &&
                modified.replacement->payload == expected.payload &&
                modified.frame == *m1tmc::encode_injected_packet(expected, metadata_context, compression) &&
                transformation.active(),
                "Incoming registry values must drive native edits and produce one correctly framed replacement with or without compression."
            );

            permission->store(false);

            require(transformation.offer(metadata, metadata_context, 51, wire, compression, now, &observed).frame == wire && !transformation.active(), "Cancelling the same rule must preserve the next original packet.");

            permission->store(true);

            require(transformation.arm(request, metadata_context, 100, now, permission).has_value(), "A later explicit arm must retain registry codec compatibility.");
        }
    }
}

void test_typed_replacement_assignments_are_atomic() {
    using m1tmc::PacketReplacement;
    using nlohmann::json;
    const auto now = PacketReplacement::Clock::now();
    const m1tmc::PacketContext context{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer};
    const m1tmc::MinecraftPacket original{52, {std::byte{0}, std::byte{5}}};
    const std::vector<std::byte> frame{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{5}};
    PacketReplacement rule;
    const json incoming{{"packet", "incoming"}};
    auto event = slot_event();
    event.origin = m1tmc::PlayPacketOrigin::Received;
    m1tmc::PacketReplacementRequest request{original};
    request.packet.identifier = 32767;
    const m1tmc::PacketContext clientbound{772, m1tmc::ProtocolState::Play, PacketDirection::ServerToClient};
    const auto difficulty_id = m1tmc::test::play_packet_identifier(772, PacketDirection::ServerToClient, "difficulty");
    m1tmc::PacketReplacementRequest difficulty{difficulty_id, {std::byte{1}, std::byte{0}}};
    difficulty.rule = *m1tmc::parse_packet_replacement_rule(
        {{"input", "incoming"}, {"condition", true}, {"decision", "modify"}, {"continuous", false}, {"field", "difficulty"}, {"value", 2}});

    require(rule.arm(difficulty, clientbound, 100, now).has_value(), "The generic transformer must accept a second known packet type and direction without packet-specific glue.");

    event.original = {clientbound, difficulty_id, {}, difficulty.packet.payload};
    const auto difficulty_edit = rule.offer(difficulty.packet, clientbound, 19, frame, {}, now, &event);

    require(difficulty_edit.replacement && difficulty_edit.replacement->payload == std::vector<std::byte>{std::byte{2}, std::byte{0}}, "Existing Difficulty encoding must work through the same rule as Held Item Slot.");

    request.rule = *m1tmc::parse_packet_replacement_rule({{"input", "incoming"}, {"condition", true}, {"decision", "pass"}, {"continuous", false}});
    event.original = {context, 32767, {}, {}};

    require(rule.arm(request, context, 100, now).has_value(), "Explicit Pass must be available without a schema.");

    const auto pass = rule.offer({32767, {}}, context, 20, frame, {}, now, &event);

    require(
        pass.frame == frame &&
        pass.completion &&
        *pass.completion &&
        pass.decision == "script_passed" &&
        !rule.active(),
        "One-shot Pass must preserve exact framing and consume only its own rule."
    );

    const json difficulty_value{{"get", "/fields/difficulty"}, {"type", "number"}, {"input", incoming}};
    const json locked{{"get", "/fields/difficultyLocked"}, {"type", "boolean"}, {"input", incoming}};
    const json assignments = json::array({
        {{"field", "difficultyLocked"}, {"value", {{"operation", "not"}, {"inputs", json::array({locked})}}}},
        {{"field", "difficulty"}, {"value", {{"operation", "add"}, {"inputs", json::array({difficulty_value, 1})}}}}
    });
    difficulty.rule = *m1tmc::parse_packet_replacement_rule(
        {{"input", "incoming"}, {"condition", true}, {"decision", "modify"}, {"continuous", true}, {"edits", assignments}});

    require(rule.arm(difficulty, clientbound, 100, now).has_value(), "Multiple typed assignments must use the existing native interception rule.");

    event.original = {clientbound, difficulty_id, {}, difficulty.packet.payload};
    const auto difficulty_frame = *m1tmc::encode_injected_packet(difficulty.packet, clientbound, {});

    for (unsigned iteration = 0; iteration < 2; ++iteration) {
        const auto modified = rule.offer(difficulty.packet, clientbound, 30 + iteration, difficulty_frame, {}, now, &event);

        require(
            modified.replacement &&
            modified.replacement->payload == std::vector<std::byte>{std::byte{2}, std::byte{1}} &&
            rule.active(),
            "Numeric and Boolean results must come from each original packet, without retaining edits from previous decisions."
        );
    }

    rule.cancel();
    difficulty.rule->edits[1].value = 9;

    require(rule.arm(difficulty, clientbound, 100, now).has_value(), "Incoming field ranges remain validated at the forwarding decision.");

    const auto rejected = rule.offer(difficulty.packet, clientbound, 32, difficulty_frame, {}, now, &event);

    require(
        rejected.frame == difficulty_frame &&
        !rejected.replacement &&
        rejected.completion &&
        !*rejected.completion &&
        !rule.active(),
        "An invalid second field must revoke the rule and forward the complete original, never the first partial edit."
    );

    m1tmc::PacketReplacementRequest rename{
        m1tmc::test::play_packet_identifier(772, PacketDirection::ClientToServer, "name_item"),
        {std::byte{1}, std::byte{'a'}}
    };
    const json name{{"get", "/fields/name"}, {"type", "string"}, {"input", incoming}};
    rename.rule = *m1tmc::parse_packet_replacement_rule({
        {"input", "incoming"},
        {"condition", true},
        {"decision", "modify"},
        {"continuous", false},
        {"edits", json::array({{{"field", "name"}, {"value", {{"operation", "concat"}, {"inputs", json::array({name, "\"\n"})}}}}})}
    });
    event.original = {context, rename.packet.identifier, {}, rename.packet.payload};

    require(rule.arm(rename, context, 100, now).has_value(), "String calculations must not require a numeric conversion.");

    const auto renamed = rule.offer(rename.packet, context, 33, *m1tmc::encode_injected_packet(rename.packet, context, {}), {}, now, &event);

    require(
        renamed.replacement &&
        renamed.replacement->payload == m1tmc::test::encode_minecraft_string("a\"\n") &&
        !rule.active(),
        "A native string operation must edit the actual incoming string through the shared encoder and consume one-shot once."
    );

    auto duplicated = assignments;
    duplicated.push_back(assignments[0]);

    require(!m1tmc::parse_packet_replacement_rule({{"input", "incoming"}, {"condition", true}, {"decision", "modify"}, {"continuous", false}, {"edits", duplicated}}), "Duplicate assignments must fail before a rule can arm.");
}

void test_raw_replacement_bounds_and_validation() {
    using m1tmc::PacketReplacement;
    using nlohmann::json;
    const auto now = PacketReplacement::Clock::now();
    const m1tmc::PacketContext context{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer};
    const m1tmc::MinecraftPacket original{52, {std::byte{0}, std::byte{5}}};
    const std::vector<std::byte> frame{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{5}};
    PacketReplacement rule;
    const json incoming{{"packet", "incoming"}};
    auto event = slot_event();
    event.origin = m1tmc::PlayPacketOrigin::Received;
    m1tmc::PacketReplacementRequest request{original};
    const json difficulty_value{{"get", "/fields/difficulty"}, {"type", "number"}, {"input", incoming}};
    const json locked{{"get", "/fields/difficultyLocked"}, {"type", "boolean"}, {"input", incoming}};
    const json assignments = json::array({
        {{"field", "difficultyLocked"}, {"value", {{"operation", "not"}, {"inputs", json::array({locked})}}}},
        {{"field", "difficulty"}, {"value", {{"operation", "add"}, {"inputs", json::array({difficulty_value, 1})}}}}
    });
    const json payload_input{{"get", "/payload"}, {"type", "bytes"}, {"input", incoming}};
    const json first_payload_byte{{"collection", "slice"}, {"type", "bytes"}, {"valueType", "number"}, {"inputs", json::array({payload_input, 0, 1})}};
    const json raw_value{{"operation", "concat"}, {"inputs", json::array({first_payload_byte, json{{"bytes", json::array({0, 255})}}})}};

    for (const auto protocol : {47, 772}) {
        for (const auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
            const m1tmc::PacketContext bound{protocol, m1tmc::ProtocolState::Play, direction};

            for (const auto identifier : {32767, 32766}) {
                for (const bool continuous : {false, true}) {
                    m1tmc::PacketReplacementRequest raw{identifier, {}};
                    const auto parsed = m1tmc::parse_packet_replacement_rule(
                        {{"input", "incoming"}, {"condition", true}, {"decision", "modify"}, {"continuous", continuous}, {"payload", raw_value}});

                    require(parsed.has_value(), "Raw rules must validate without a packet schema or live packet.");

                    raw.rule = *parsed;
                    const auto permission = std::make_shared<std::atomic<bool>>(true);

                    require(rule.arm(raw, bound, 100, now, permission).has_value(), "Raw rules must arm through existing identity and permission checks.");

                    event.original = {bound, identifier, {}, {std::byte{128}, std::byte{7}}};
                    const MinecraftPacket actual{identifier, event.original.payload};
                    const auto original_frame = *m1tmc::encode_injected_packet(actual, bound, {});
                    const auto expected = *m1tmc::encode_injected_packet({identifier, {std::byte{128}, std::byte{0}, std::byte{255}}}, bound, {});

                    for (unsigned iteration = 0; iteration < 2; ++iteration) {
                        const auto result = rule.offer(actual, bound, 40 + iteration, original_frame, {}, now, &event);
                        const bool modifies = continuous || iteration == 0;

                        require(
                            result.frame == (modifies ? expected : original_frame) &&
                            result.replacement.has_value() == modifies &&
                            (!result.replacement || result.replacement->identifier == identifier),
                            "Raw editing must preserve the packet ID and forward exactly one rebuilt frame, consuming only a one-shot."
                        );
                    }

                    if (continuous) {
                        permission->store(false);
                        const auto cancelled = rule.offer(actual, bound, 42, original_frame, {}, now, &event);

                        require(cancelled.frame == original_frame && !rule.active(), "Cancellation must revoke raw decisions before the next forwarding commit.");
                    }

                    rule.cancel();
                    raw.rule->payload =
                        json{{"collection", "slice"}, {"type", "bytes"}, {"valueType", "number"}, {"inputs", json::array({payload_input, 0, 3})}};

                    require(rule.arm(raw, bound, 100, now).has_value(), "Actual range bounds must be checked against the arriving packet.");

                    const auto invalid = rule.offer(actual, bound, 43, original_frame, {}, now, &event);

                    require(
                        invalid.frame == original_frame &&
                        !invalid.replacement &&
                        invalid.completion &&
                        !*invalid.completion &&
                        !rule.active(),
                        "Out-of-bounds raw editing must fail open and revoke without partial replacement."
                    );
                }
            }
        }
    }

    auto ambiguous =
        json{{"input", "incoming"}, {"condition", true}, {"decision", "modify"}, {"continuous", false}, {"payload", raw_value}, {"edits", assignments}};

    require(!m1tmc::parse_packet_replacement_rule(ambiguous), "Raw payload and structured assignments must not be combined ambiguously.");

    request.packet = original;
    request.rule = *m1tmc::parse_packet_replacement_rule(
        {{"input", "incoming"}, {"condition", true}, {"decision", "modify"}, {"continuous", true}, {"payload", json{{"bytes", json::array({255})}}}});
    event.original = {context, original.identifier, {}, original.payload};

    require(rule.arm(request, context, 100, now).has_value(), "Known raw payloads retain existing envelope and packet validation.");

    const auto invalid_layout = rule.offer(original, context, 44, frame, {}, now, &event);

    require(
        invalid_layout.frame == frame &&
        !invalid_layout.replacement &&
        !rule.active(),
        "Raw mode must not weaken known packet validators."
    );

    request.packet = {32767, {}};
    request.rule->payload = payload_input;
    MinecraftPacket maximum{32767, std::vector<std::byte>(4096)};

    for (std::size_t index = 0; index < maximum.payload.size(); ++index) {
        maximum.payload[index] = static_cast<std::byte>(index % 256);
    }

    event.original = {context, maximum.identifier, {}, maximum.payload};
    const auto maximum_frame = *m1tmc::encode_injected_packet(maximum, context, {});

    require(rule.arm(request, context, 100, now).has_value(), "A raw rule must retain the existing 4 KiB payload bound.");

    const auto maximum_result = rule.offer(maximum, context, 45, maximum_frame, {}, now, &event);

    require(
        maximum_result.replacement &&
        maximum_result.replacement->payload == maximum.payload &&
        maximum_result.frame == maximum_frame,
        "Reading and forwarding a maximum-size raw payload must preserve every byte and the original envelope."
    );

    maximum.payload.push_back(std::byte{1});
    event.original.payload = maximum.payload;
    const auto oversized_frame = *m1tmc::encode_injected_packet(maximum, context, {});
    const auto oversized_result = rule.offer(maximum, context, 46, oversized_frame, {}, now, &event);

    require(
        oversized_result.frame == oversized_frame &&
        !oversized_result.replacement &&
        oversized_result.completion &&
        !*oversized_result.completion &&
        !rule.active(),
        "An oversized incoming packet must fail open and revoke before building an interception value."
    );
    require(!m1tmc::parse_packet_replacement_rule({{"input", "incoming"}, {"condition", {{"variable", "x"}}}, {"decision", "drop"}, {"continuous", true}}), "Inline rules must reject state or external execution dependencies before arming.");
}

void test_replacement_runner() {
    ScriptFileFixture fixture;
    fixture.write("packet slot c2s 0x34 0000\nreplace-next slot 100\nsend slot");
    boost::asio::io_context context;
    unsigned sends = 0;
    unsigned cancellations = 0;
    unsigned arms = 0;
    ReplacementCompletion completion;
    ExperimentRunner runner(
        context, [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
            return ++sends;
        },
        [](string) {
        },
        [&](uint64_t session, const m1tmc::PacketReplacementRequest& packet, PacketDirection direction, uint64_t timeout, ReplacementCompletion done, m1tmc::ExecutionPermission) -> std::expected<void, string> {
            require(
                session == 7 &&
                packet.packet.identifier == 52 &&
                direction == PacketDirection::ClientToServer &&
                timeout == 100,
                "Replacement must bind the exact session, template and deadline."
            );

            ++arms;
            completion = std::move(done);

            return {};
        },
        [&](uint64_t session) {
            require(session == 7, "Cancellation must target the bound session.");

            ++cancellations;
            completion = {};
        }, m1tmc::test::experiments::play_session);
    const auto wait_for_replacement = [&](unsigned expected_arms) {
        m1tmc::test::run_until(context, [&] {
            return arms >= expected_arms;
        },
            "The scheduled replacement must arm before the deadline.");

        require(
            arms == expected_arms &&
            completion &&
            runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingReplacement,
            "Each run must arm exactly one replacement and wait for its outcome."
        );
    };
    runner.run(7, 772, fixture.source);
    wait_for_replacement(1);

    require(
        arms == 1 &&
        sends == 0 &&
        completion,
        "Replacement must wait before later sends."
    );

    auto stale = completion;
    completion(42);

    require(sends == 0, "Replacement completion must never send synchronously.");

    stale(42);
    context.run();

    require(sends == 1 && runner.status().contains("replaced=1"), "A completion must resume the run only once.");

    context.restart();
    runner.run(7, 772, fixture.source);
    wait_for_replacement(2);
    stale = completion;
    runner.stop();
    stale(43);
    context.run();

    require(sends == 1 && cancellations == 1, "Stop must disarm and ignore stale completions.");

    context.restart();
    runner.run(7, 772, fixture.source);
    wait_for_replacement(3);
    m1tmc::test::run_until(context, [&] {
        return runner.snapshot().phase == m1tmc::ExperimentPhase::Failed;
    },
        "The armed replacement must reach its actual timeout before the deadline.");

    require(
        sends == 1 &&
        cancellations == 2 &&
        runner.status().contains("timed out"),
        "Replacement timeout must disarm and prevent later sends."
    );

    context.restart();
    runner.run(7, 772, fixture.source);
    wait_for_replacement(4);
    completion(std::unexpected("Session closed"));
    context.run();

    require(sends == 1 && runner.status().contains("Session closed"), "Session closure must fail the script.");

    context.restart();
    runner.run(7, 772, fixture.source);
    wait_for_replacement(5);
    stale(99);

    require(runner.status().contains("waiting for replacement"), "Old generations must not complete new replacements.");

    runner.stop();
    context.run();

    for (const auto& invalid : {
        "replace-next missing 100",
        "packet slot c2s 0x34 0000\nreplace-next slot 0",
        "packet slot c2s 0x34 0000\nreplace-next slot 10001",
        "packet slot c2s 0x34 0000\nreplace-next slot 100 extra"
    }) {
        require(!parse_experiment_script(invalid), "Invalid replacement syntax must fail.");
    }

    const auto previous_run = runner.snapshot().run_id;
    auto permission = std::make_shared<std::atomic<bool>>(false);
    runner.run(7, 772, fixture.source, nullptr, permission);

    require(runner.snapshot().run_id == previous_run, "A source-invalidated queued submission must not be accepted.");

    permission = std::make_shared<std::atomic<bool>>(true);
    runner.run(7, 772, fixture.source, nullptr, permission);
    permission->store(false);
    const auto previous_arms = arms;
    context.restart();
    m1tmc::test::run_until(context, [&] {
        return runner.snapshot().phase == m1tmc::ExperimentPhase::Stopped;
    },
        "Revoked permission must stop the queued submission before the deadline.");

    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Stopped && arms == previous_arms, "Cancellation before the first scheduled step must prevent preparation and arming without becoming an execution failure.");
}

void test_inline_replacement_completion() {
    boost::asio::io_context context;
    unsigned sends = 0;
    unsigned replacements = 0;
    unsigned cancellations = 0;
    ExperimentRunner runner(
        context, [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
            return ++sends;
        },
        [](string) {
        },
        [&](uint64_t, const m1tmc::PacketReplacementRequest&, PacketDirection, uint64_t, ReplacementCompletion done, m1tmc::ExecutionPermission) -> expected<void, string> {
            ++replacements;
            done(42);
            done(43);

            require(sends == 0, "Inline replacement completion must still defer the next step.");

            return {};
        },
        [&](uint64_t) {
            ++cancellations;
        }, m1tmc::test::experiments::play_session);

    require(runner.run(7, 772, "packet slot c2s 52 0000\nreplace-next slot 100\nsend slot").contains("started"), "Inline replacement fixture must start.");

    context.run();

    require(
        sends == 1 &&
        replacements == 1 &&
        cancellations == 0,
        "Inline completion must not leave a replacement timeout armed."
    );
    require(runner.status().contains("completed") && runner.status().contains("replaced=1"), "Duplicate inline completions must count once.");
}

void test_completion_from_previous_step() {
    boost::asio::io_context context;
    unsigned sends = 0;
    std::vector<ReplacementCompletion> completions;
    ExperimentRunner runner(
        context, [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
            return ++sends;
        },
        [](string) {
        },
        [&](uint64_t, const m1tmc::PacketReplacementRequest&, PacketDirection, uint64_t, ReplacementCompletion done, m1tmc::ExecutionPermission) -> expected<void, string> {
            completions.push_back(std::move(done));

            return {};
        },
        [](uint64_t) {
        },
        [](uint64_t number) {
            return SessionSnapshot{number, ProtocolState::Play, 772, true, true};
        });

    require(runner.run(7, 772, "packet slot c2s 52 0000\nreplace-next slot 1000\nreplace-next slot 1000\nsend slot").contains("started"), "Consecutive replacements must start.");

    m1tmc::test::run_until(context, [&] {
        return !completions.empty();
    },
        "The first replacement must arm before the deadline.");

    require(completions.size() == 1, "Only the first replacement may arm initially.");
    require(sends == 0, "No packet may be sent before the first replacement completes.");

    completions[0](41);
    m1tmc::test::run_until(context, [&] {
        return completions.size() >= 2;
    },
        "The second replacement must arm after the first completes before the deadline.");

    require(completions.size() == 2 && runner.status().contains("waiting for replacement at line 3"), "The second replacement must arm after the first finishes.");

    completions[0](42);

    require(sends == 0 && runner.status().contains("replaced=1"), "An earlier step's completion must not finish the current replacement.");

    completions[1](43);
    context.run();

    require(sends == 1 && runner.status().contains("replaced=2"), "Each replacement must resume its own step exactly once.");

    const string program = R"(function stage() -> number
    packet slot c2s 52 0000
    replace-next slot 1000
    return 1
end
show stage() + stage()
)";

    context.restart();
    const auto started = runner.run(7, 772, program);
    require(runner.snapshot().active(), started);
    m1tmc::test::run_until(context, [&] { return completions.size() == 3; }, "The first call must arm its replacement.");
    completions[2](44);
    m1tmc::test::run_until(context, [&] { return completions.size() == 4; }, "The second call must arm the same source line again.");
    completions[2](45);
    require(runner.phase() == ExperimentPhase::AwaitingReplacement, "A stale callback cannot complete a later call at the same line.");

    completions[3](46);
    context.run();
    require(runner.phase() == ExperimentPhase::Completed && runner.snapshot().shown_values->at(6)->value == 2 && sends == 1, "Each staged replacement must return once without an independent send.");
}

}
