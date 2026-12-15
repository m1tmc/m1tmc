// SPDX-License-Identifier: MPL-2.0

#include "ProgramTestSupport.hpp"
#include "codec/MinecraftCompression.hpp"
#include "control/ProgramExpression.hpp"
#include "control/ProgramValue.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <bit>
#include <cmath>
#include <limits>

namespace m1tmc::test::programs {

void test_native_inputs() {
    using m1tmc::evaluate_program_input;
    using nlohmann::json;
    const auto operation = [](const string& name, const json& a, const json& b) {
        return json{{"operation", name}, {"inputs", json::array({a, b})}};
    };

    require(evaluate_program_input(operation("multiply", operation("add", 2, 3), 4), {}).value() == 20, "Native arithmetic must preserve actual numeric values.");
    require(evaluate_program_input(operation("equal", "ready", "ready"), {}).value() == true, "Native string comparison must not coerce values.");
    require(evaluate_program_input(operation("and", true, false), {}).value() == false, "Native boolean operations must preserve boolean types.");
    require(!evaluate_program_input(operation("equal", 1, true), {}), "Comparison must reject mismatched types.");
    require(!evaluate_program_input(operation("divide", 1, 0), {}), "Division by zero must fail explicitly.");
    require(!evaluate_program_input(operation("multiply", 9007199254740991.0, 2), {}), "Native arithmetic must enforce existing numeric limits.");

    const json bytes{{"bytes", json::array({0, 128, 255, 3})}};
    const json suffix{{"bytes", json::array({4, 0})}};
    const auto range = [](const string& operation, const json& arguments) {
        return json{{"collection", operation}, {"type", "bytes"}, {"valueType", "number"}, {"inputs", arguments}};
    };
    const auto slice = range("slice", json::array({bytes, 1, 2}));

    require(evaluate_program_input(slice, {}).value() == json::array({128, 255}), "Byte slices must use exact zero-based offset and length without string conversions.");

    const auto joined = operation("concat", slice, suffix);

    require(evaluate_program_input(joined, {}).value() == json::array({128, 255, 4, 0}), "Byte concatenation must preserve binary values including zero and high bits.");

    const auto replaced = range("replace", json::array({bytes, 1, 2, suffix}));

    require(evaluate_program_input(replaced, {}).value() == json::array({0, 4, 0, 3}), "Range replacement must preserve bytes before and after the selected range.");

    const json empty{{"bytes", json::array()}};

    require(evaluate_program_input(range("replace", json::array({bytes, 4, 0, suffix})), {}).value() == json::array({0, 128, 255, 3, 4, 0}), "An empty end range must support insertion.");
    require(evaluate_program_input(range("replace", json::array({bytes, 0, 4, empty})), {}).value().empty(), "Replacing the complete range with empty Bytes must delete it.");
    require(evaluate_program_input(range("slice", json::array({bytes, 4, 0})), {}).value().empty(), "An empty slice at the end must be valid.");

    for (const auto& arguments : {json::array({bytes, -1, 1}), json::array({bytes, 0.5, 1}), json::array({bytes, 3, 2}), json::array({bytes, 5, 0})}) {
        require(!evaluate_program_input(range("slice", arguments), {}), "Invalid offsets, fractional indices and overrunning byte ranges must fail explicitly.");
    }

    require(!evaluate_program_input(json{{"bytes", json::array({256})}}, {}) && !evaluate_program_input(json{{"bytes", json::array({1.5})}}, {}), "Byte literals must reject out-of-range and floating-point elements.");

    const json full{{"bytes", json(std::vector<unsigned>(m1tmc::MAXIMUM_NATIVE_BYTE_VALUE_BYTES, 255))}};

    require(evaluate_program_input(full, {}).has_value() && !evaluate_program_input(operation("concat", full, suffix), {}), "The exact 4 KiB byte boundary must be usable without permitting oversized intermediates.");
    require(!evaluate_program_input(range("replace", json::array({full, 0, 0, suffix})), {}), "Range insertion must enforce the same byte result budget.");
    require(!evaluate_program_input(range("replace", json::array({bytes, 0, 1, "x"})), {}), "Byte replacement must reject text instead of coercing it.");

    const auto convert = [](const string& name, const json& value) {
        return json{{"operation", name}, {"inputs", json::array({value})}};
    };

    require(evaluate_program_input(convert("to_number", "-12.5e1"), {}).value() == -125, "Explicit numeric conversion must support complete signed decimal and exponent notation.");
    require(evaluate_program_input(convert("to_number", "1.0000000000000002"), {}).value() == 0x1.0000000000001p0, "Numeric conversion must preserve full double precision.");
    require(evaluate_program_input(convert("to_number", "4.9406564584124654e-324"), {}).value() == std::numeric_limits<double>::denorm_min(), "Numeric conversion must preserve representable subnormal values.");

    const auto negative_zero = evaluate_program_input(convert("to_number", "-0"), {});

    require(negative_zero && std::signbit(negative_zero->get<double>()), "Numeric conversion must preserve signed zero.");
    require(evaluate_program_input(convert("to_string", -12.5), {}).value() == "-12.5", "Number conversion must produce a readable decimal string.");
    require(evaluate_program_input(convert("to_string", true), {}).value() == "true", "Boolean string conversion must preserve its meaning.");
    require(evaluate_program_input(convert("to_boolean", "false"), {}).value() == false, "The string false must not become a truthy boolean.");
    require(evaluate_program_input(convert("to_boolean", convert("to_string", true)), {}).value() == true, "Primitive conversions must compose without implicit coercion.");

    for (const auto& text : {"", " 5", "5 ", "5x", "0x10", "+5", "NaN", "inf", "1e999", "1e-9999", "1e+", "1,5", "9007199254740992"}) {
        require(!evaluate_program_input(convert("to_number", text), {}), "Incomplete, non-decimal, nonfinite and out-of-budget numeric conversions must fail.");
    }

    require(!evaluate_program_input(convert("to_boolean", "True"), {}) && !evaluate_program_input(convert("to_boolean", "1"), {}), "Boolean conversions must require exact lowercase true or false.");
    require(!evaluate_program_input(convert("to_number", true), {}) && !evaluate_program_input(convert("to_string", json::array()), {}), "Unsupported conversions must not silently stringify structured data or coerce booleans to numbers.");
    require(!evaluate_program_input(operation("to_number", "5", "6"), {}), "Unary conversion arity must be enforced.");
    require(evaluate_program_input(convert("to_number", "not observed yet"), {}, true).value() == 0, "Preflight must validate conversion types without parsing placeholder values.");
    require(evaluate_program_input(operation("concat", "slot: ", convert("to_string", 5)), {}).value() == "slot: 5", "Concatenation must compose native values.");
    require(evaluate_program_input(operation("contains", "Minecraft café", "café"), {}).value() == true, "Substring matching must preserve UTF-8 bytes.");
    require(
        evaluate_program_input(operation("contains", "slot", "Slot"), {}).value() == false &&
        evaluate_program_input(operation("contains", "slot", ""), {}).value() == true,
        "Contains must be case-sensitive and accept an empty search string."
    );
    require(evaluate_program_input(operation("concat", string(4095, 'x'), "y"), {}).value().get<string>().size() == 4096, "Concatenation must accept the exact string-size boundary.");
    require(!evaluate_program_input(operation("concat", string(4096, 'x'), "y"), {}), "Concatenation must fail rather than truncate oversized strings.");
    require(!evaluate_program_input(operation("contains", "5", 5), {}), "String operations must reject incompatible inputs.");
    require(!evaluate_program_input(json{{"input", "missing"}}, {}), "Missing dynamic values must not become zero.");

    const auto literal = json::array({1, true, "hello", -2.5});

    require(evaluate_program_input(literal, {}).value() == literal && evaluate_program_input(literal, {}, true).value() == literal, "Scalar-list literals must preserve order, exact types and values in execution and preflight.");
    require(evaluate_program_input(json::array(), {}).value().empty(), "Empty list literals must be valid values.");

    auto bounded = json::array();

    for (std::size_t index = 0; index < m1tmc::MAXIMUM_COLLECTION_ENTRIES; ++index) {
        bounded.push_back(index);
    }

    require(evaluate_program_input(bounded, {}).has_value(), "A flat literal must obey the collection bound without exhausting the expression-operation budget.");

    bounded.push_back(0);

    require(!evaluate_program_input(bounded, {}), "Oversized literals must retain the existing collection limit.");

    for (const auto& invalid : {
        json::array({nullptr}),
        json::array({json::object()}),
        json::array({json::array({1})}),
        json::array({operation("add", 1, 2)}),
        json::array({string(4097, 'x')}),
        json::array({9007199254740992.0})
    }) {
        require(!evaluate_program_input(invalid, {}), "List literals must reject unsupported nested values, expression objects and invalid scalars without evaluating them.");
    }

    json deep = 1;

    for (unsigned depth = 0; depth < 18; ++depth) {
        deep = operation("add", deep, 1);
    }

    require(!evaluate_program_input(deep, {}), "Native expression nesting must be bounded.");
    require(!parse_program("if 1\nsend c2s 52 0000\nend"), "Conditions must require booleans.");
    require(!parse_program("if true\nsend c2s 52 0000"), "Native conditionals must retain matching-block validation.");
    require(!parse_program("packet slot c2s 52 0000\nset-value slot slotId true\nsend slot"), "Packet numeric input types must be checked before execution.");

    const string source = "packet slot c2s 52 0000\nset-value slot slotId 1 / 0\nsend slot";

    require(parse_program(source).has_value(), "Validation must not evaluate runtime arithmetic.");

    boost::asio::io_context context;
    unsigned sends = 0;
    m1tmc::SessionSnapshot session{1, m1tmc::ProtocolState::Play, 772, true, true};
    ProgramRunner runner(
        context, [&](auto, const auto&, auto) -> expected<uint64_t, string> {
            return ++sends;
        },
        [](string) {
        },
        {}, {}, [&](auto) {
            return std::optional{session};
        });
    runner.run(1, 772, source);
    context.run();

    require(
        runner.snapshot().phase == m1tmc::ProgramPhase::Failed &&
        runner.snapshot().message.find("Division by zero") != string::npos &&
        sends == 0,
        "Native runtime errors must stop before subsequent sends."
    );

    const string bad_conversion = "packet slot c2s 52 0000\nset-value slot slotId to_number(\"not a number\")\nsend slot";

    require(parse_program(bad_conversion).has_value(), "Runtime conversion failure must not make a structurally valid script uneditable.");

    context.restart();
    runner.run(1, 772, bad_conversion);
    context.run();

    require(
        runner.snapshot().phase == m1tmc::ProgramPhase::Failed &&
        runner.snapshot().message.find("Number conversion") != string::npos &&
        sends == 0,
        "Failed conversion must identify the error and prevent subsequent actions."
    );
}

void test_structured_state() {
    using m1tmc::evaluate_program_input;
    using nlohmann::json;
    const auto collection = [](const string& operation, const string& type, const string& value_type, const json& arguments) {
        return json{{"collection", operation}, {"type", type}, {"valueType", value_type}, {"inputs", arguments}};
    };
    const auto empty_list = collection("empty", "list", "number", json::array());
    const auto empty_object = collection("empty", "object", "number", json::array());
    const auto list = collection("append", "list", "string", json::array({empty_list, "hello"}));
    const auto object = collection("put", "object", "list", json::array({empty_object, "items", list}));

    require(evaluate_program_input(object, {}).value() == json{{"items", json::array({"hello"})}}, "Native collections must preserve nested values without coercion.");

    const auto lookup = collection("lookup", "object", "list", json::array({object, "items"}));

    require(evaluate_program_input(collection("length", "list", "number", json::array({lookup})), {}).value() == 1, "Nested collection lookup and length must compose.");

    const auto updated = collection("put", "list", "boolean", json::array({list, 0, true}));

    require(evaluate_program_input(updated, {}).value() == json::array({true}), "List updates must retain element types.");
    require(evaluate_program_input(list, {}).value() == json::array({"hello"}), "Collection updates must not mutate their sources.");
    require(!evaluate_program_input(collection("lookup", "object", "number", json::array({object, "missing"})), {}), "Missing object properties must fail rather than invent a value.");
    require(!evaluate_program_input(collection("lookup", "object", "string", json::array({object, "items"})), {}), "Lookup result types must be checked.");
    require(!evaluate_program_input(collection("put", "list", "number", json::array({list, 1, 3})), {}), "List updates must not silently fill missing indices.");
    require(!evaluate_program_input(collection("lookup", "list", "string", json::array({list, -1})), {}), "Negative indices must fail explicitly.");
    require(!evaluate_program_input(collection("lookup", "list", "string", json::array({list, 0.5})), {}), "Fractional indices must fail explicitly.");

    const auto wrong = collection("append", "list", "number", json::array({list, true}));

    require(!evaluate_program_input(wrong, {}), "Collection values must match declared element ports.");

    m1tmc::ProgramInputs inputs{{"full", json::array()}};

    for (unsigned index = 0; index < 1024; ++index) {
        inputs["full"].push_back("item");
    }

    require(!evaluate_program_input(collection("append", "list", "number", json::array({json{{"packet", "full"}}, 1})), inputs, false), "List growth must respect its finite entry limit.");

    inputs["large"] = json::array();

    for (unsigned index = 0; index < 256; ++index) {
        inputs["large"].push_back(string(4096, 'x'));
    }

    require(!evaluate_program_input(collection("append", "list", "number", json::array({json{{"packet", "large"}}, 1})), inputs, false), "Collection results must respect the byte budget as well as their entry limit.");

    string too_many;

    for (unsigned index = 0; index < 33; ++index) {
        too_many += "let value" + std::to_string(index) + " = false\n";
    }

    require(!parse_program(too_many + "send c2s 52 0000"), "Run variable declarations must respect the shared input-count limit.");

    const json state{{"state", "saved"}, {"type", "list"}};

    require(!parse_program("let saved: list = saved\nsend c2s 52 0000"), "A variable must be initialized before it can be read.");
    require(!parse_program("if true\nlet saved: list = []\nend\nshow saved"), "Conditional initialization must not create possibly missing run variables.");
    require(!parse_program("let saved: list = []\nsaved = bytes(\"\")\nsend c2s 52 0000"), "Lists and bytes must remain distinct even when both are empty.");
    require(!parse_program("let saved: list = []\nlet other: bytes = saved\nsend c2s 52 0000"), "Variable reads must use the initialized type.");

    boost::asio::io_context context;
    m1tmc::SessionSnapshot session{7, m1tmc::ProtocolState::Play, 772, true, true};
    std::vector<MinecraftPacket> sent;
    ProgramRunner runner(
        context,
        [&](auto, const auto& packet, auto) -> expected<uint64_t, string> {
            sent.push_back(packet);

            return sent.size();
        },
        [](string) {
        },
        {}, {}, [&](auto) {
            return std::optional{session};
        });
    const string program = "packet slot c2s 52 0000\nlet saved: list = []\nsaved = append(saved, 6)\nset-value slot slotId saved[0]\nsend slot";

    require(runner.run(7, 772, program).find("Script started") != string::npos, "Run-local state must pass the existing runner's preflight checks.");

    context.run();

    require(
        runner.snapshot().phase == m1tmc::ProgramPhase::Completed &&
        sent.size() == 1 &&
        sent[0].payload[1] == std::byte{6},
        "Set and Get must execute in order and feed actual packet actions."
    );

    context.restart();
    const string object_program = "packet slot c2s 52 0000\nlet saved: list = []\nsaved = append(saved, 6)\n"
                                  "let record: object = {}\nrecord = put(record, \"items\", saved)\n"
                                  "let ready = false\nif true\nready = true\nend\nlet label = \"ready\"\n"
                                  "if ready\nset-value slot slotId record.items[0]\nsend slot\nend";
    runner.run(7, 772, object_program);
    context.run();

    require(
        runner.snapshot().phase == m1tmc::ProgramPhase::Completed &&
        sent.size() == 2 &&
        sent.back().payload[1] == std::byte{6},
        "Object properties, nested lists, string and boolean state, and conditional updates must execute through the same runner."
    );

    context.restart();
    const auto missing = collection("lookup", "list", "number", json::array({state, 1}));
    runner.run(7, 772, "let saved: list = []\nlet n = saved[0]\nsend c2s 52 0000");
    context.run();

    require(runner.snapshot().phase == m1tmc::ProgramPhase::Failed && sent.size() == 2, "A new run must not inherit the previous run's collection, and missing runtime values must prevent later sends.");
}

void test_packet_input_values() {
    using m1tmc::evaluate_program_input;
    using m1tmc::program_packet_value;
    using nlohmann::json;
    const json recorded_position{{"position", {3.0, 68.0, 0.0}}, {"session", "9007199254740993"}, {"localPlayer", false}};
    const auto snapshot = evaluate_program_input({{"object", recorded_position}}, {});

    require(snapshot && *snapshot == recorded_position, "Read-only object constants must preserve typed coordinates and exact identity strings without interpreting their contents as expressions.");

    const auto literal_nested = evaluate_program_input({{"object", {{"nested", {{"variable", "counter"}}}}}}, {});

    require(
        literal_nested &&
        literal_nested->at("nested").at("variable") == "counter" &&
        !evaluate_program_input({{"object", {{"oversized", string(4097, 'x')}}}}, {}),
        "Nested recorded objects must remain literal data while preserving the existing scalar limits."
    );

    m1tmc::PlayPacketEventSource source;
    const m1tmc::PacketContext c2s{772, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer};
    const m1tmc::PacketContext s2c{772, m1tmc::ProtocolState::Play, PacketDirection::ServerToClient};
    auto event = source.make_received_event({52, {std::byte{0}, std::byte{5}}}, c2s);
    event.protocol_generation = 3;
    event.sequence = 9007199254740993ULL;
    const auto value = program_packet_value(event);

    require(
        value &&
        value->at("id") == 52 &&
        value->at("direction") == "c2s" &&
        value->at("state") == "play" &&
        value->at("sessionId") == source.identity() &&
        value->at("sequence") == "9007199254740993" &&
        value->at("protocolGeneration") == "3",
        "Owned packet values must preserve context and large identities without numeric precision loss."
    );
    require(value->at("fields").at("slotId") == 5 && value->at("payload") == json::array({0, 5}), "Decoded values and zero-based raw payload bytes must reference the same original payload, excluding the packet ID.");

    const m1tmc::ProgramInputs inputs{{"first", *value}};
    const json read{{"get", "/fields/slotId"}, {"type", "number"}, {"input", {{"packet", "first"}}}};

    require(evaluate_program_input(read, inputs, false).value() == 5, "Read value must extract a real typed packet field.");

    const json payload_read{{"get", "/payload"}, {"type", "bytes"}, {"input", {{"packet", "first"}}}};
    auto selected_payload = evaluate_program_input(payload_read, inputs, false);

    require(selected_payload && *selected_payload == json::array({0, 5}), "Packet reads must return the exact selected bytes.");

    (*selected_payload)[1] = 9;

    require(inputs.at("first").at("payload")[1] == 5, "Editing a returned value must not mutate the immutable packet input.");

    auto unbound = read;
    unbound["input"]["packet"] = "absent";

    require(!evaluate_program_input(unbound, inputs, false) && !evaluate_program_input(unbound, inputs, true), "Direct packet reads must preserve missing-input checks during execution and validation.");

    unbound["input"]["packet"] = "invalid name";

    require(!evaluate_program_input(unbound, inputs, false), "Direct packet reads must preserve input-name validation.");

    json nested_read{{"packet", "first"}};

    for (unsigned depth = 0; depth < 16; ++depth) {
        nested_read = json{{"get", "/fields"}, {"type", "object"}, {"input", std::move(nested_read)}};
    }

    require(evaluate_program_input(nested_read, inputs, true).has_value(), "A packet reference at the expression depth limit must remain valid.");

    nested_read = json{{"get", "/fields"}, {"type", "object"}, {"input", std::move(nested_read)}};

    require(!evaluate_program_input(nested_read, inputs, true), "Borrowing a packet input must not bypass the shared expression depth limit.");

    const json mixed{{"operation", "not_equal"}, {"inputs", json::array({json{{"packet", "first"}}, "text"})}};

    require(!evaluate_program_input(mixed, inputs, false), "Native comparisons must reject packet objects rather than treating unsupported types as strings.");

    auto missing = read;
    missing["get"] = "/fields/missing";

    require(!evaluate_program_input(missing, inputs, false), "Missing fields must fail instead of becoming zero.");

    missing = read;
    missing["type"] = "boolean";

    require(!evaluate_program_input(missing, inputs, false), "Wrong field types must fail without coercion.");

    missing["get"] = "/payload/2";
    missing["type"] = "number";

    require(!evaluate_program_input(missing, inputs, false), "Raw byte indices must be range checked.");

    event.original.payload[1] = std::byte{2};

    require(inputs.at("first").at("fields").at("slotId") == 5, "Retained input values must own their packet bytes and decoded values.");

    const string text(100, 'x');
    const auto text_payload = m1tmc::test::encode_minecraft_string(text);

    const auto string_value = program_packet_value(source.make_received_event({0x2f, text_payload}, c2s));

    require(string_value && string_value->at("fields").at("name") == text, "Text fields must use complete decoded bytes, never the truncated display preview.");

    std::vector<std::byte> position;

    for (const auto coordinate : {1.25, -64.5, 12.0}) {
        m1tmc::test::append_big_endian(position, std::bit_cast<std::uint64_t>(coordinate), 8);
    }

    position.push_back(std::byte{3});
    const auto nested = program_packet_value(source.make_received_event({0x1d, position}, c2s));

    require(
        nested &&
        nested->at("fields").at("y") == -64.5 &&
        nested->at("fields").at("flags.onGround") == true,
        "Nested boolean fields and floating-point values must retain native types."
    );

    const auto unknown = program_packet_value(source.make_received_event({0x7fff, {std::byte{6}}}, s2c));

    require(
        unknown &&
        unknown->at("direction") == "s2c" &&
        unknown->at("decodeStatus") == "unknown" &&
        unknown->at("fields").empty() &&
        unknown->at("payload").at(0) == 6,
        "Unknown clientbound packets must retain raw bytes without inventing fields."
    );

    const auto malformed = program_packet_value(source.make_received_event({52, {std::byte{0}}}, c2s));

    require(
        malformed &&
        malformed->at("decodeStatus") == "malformed" &&
        malformed->at("fields").empty(),
        "Malformed structures must never expose plausible decoded values."
    );

    const auto partial = program_packet_value(source.make_received_event({0x46, {std::byte{0x81}, std::byte{1}}}, s2c));

    require(
        partial &&
        partial->at("decodeStatus") == "partial" &&
        partial->at("fields").empty(),
        "Incomplete structures must remain explicitly unavailable for field reads."
    );

    const auto spectate = m1tmc::test::play_packet_identifier(772, c2s.direction, "spectate");
    std::vector<std::byte> uuid_bytes(16);
    uuid_bytes.back() = std::byte{1};
    const auto uuid = program_packet_value(source.make_received_event({spectate, uuid_bytes}, c2s));

    require(uuid && uuid->at("fields").at("target") == "00000000-0000-0000-0000-000000000001" &&
        m1tmc::matches_packet_field_condition({spectate, uuid_bytes}, c2s, "target=00000000-0000-0000-0000-000000000001") == true,
        "UUID reads and literal equality must agree on the exact value.");

    const m1tmc::PacketContext motion{773, m1tmc::ProtocolState::Play, PacketDirection::ServerToClient};
    const auto velocity_id = m1tmc::test::play_packet_identifier(773, motion.direction, "entity_velocity");
    const auto velocity = program_packet_value(source.make_received_event(
        {velocity_id, {std::byte{42}, std::byte{245}, std::byte{255}, std::byte{0}, std::byte{0}, std::byte{255}, std::byte{255}, std::byte{1}}}, motion));

    require(velocity && velocity->at("fields").at("velocity") == json{{"x", 5}, {"y", 0}, {"z", -5}},
        "Packed velocity must export all three decoded components without parsing their display text.");

    const m1tmc::PacketContext legacy{5, m1tmc::ProtocolState::Play, PacketDirection::ServerToClient};
    const auto chunk_id = m1tmc::test::play_packet_identifier(5, legacy.direction, "map_chunk");
    std::vector<std::byte> chunk(13);
    m1tmc::test::append_big_endian(chunk, 2, 4);
    chunk.insert(chunk.end(), {std::byte{0x81}, std::byte{0x23}});
    const auto chunk_value = program_packet_value(source.make_received_event({chunk_id, chunk}, legacy));

    require(chunk_value && chunk_value->at("fields").at("compressedChunkData") == json::array({129, 35}) &&
        chunk_value->at("fields").at("compressedChunkData.length") == 2,
        "A length-prefixed buffer must expose its exact data bytes independently of its count prefix.");

    const auto tile_id = m1tmc::test::play_packet_identifier(5, legacy.direction, "tile_entity_data");
    std::vector<std::byte> tile(11);
    tile.insert(tile.end(), {std::byte{0}, std::byte{2}, std::byte{0xa1}, std::byte{0xb2}});
    const auto invalid_tile = program_packet_value(source.make_received_event({tile_id, tile}, legacy));
    require(
        invalid_tile && invalid_tile->at("decodeStatus") == "malformed" &&
        !invalid_tile->at("fields").contains("nbtData") &&
        invalid_tile->at("payload").at(13) == 161 &&
        invalid_tile->at("payload").at(14) == 178,
        "Malformed gzip must retain raw bytes without claiming a decoded field."
    );

    const std::vector<std::byte> compound{std::byte{10}, std::byte{0}, std::byte{0}, std::byte{0}};
    const auto compressed = m1tmc::compress_gzip_payload(compound).value();
    tile.resize(11);
    m1tmc::test::append_big_endian(tile, compressed.size(), 2);
    tile.insert(tile.end(), compressed.begin(), compressed.end());
    const auto tile_value = program_packet_value(source.make_received_event({tile_id, tile}, legacy));

    require(tile_value && tile_value->at("decodeStatus") == "complete", "Valid compressed NBT must be available to programs.");
    const auto& encoded = tile_value->at("fields").at("nbtData");
    require(encoded.size() == compressed.size(), "A compressed range must exclude its length prefix.");
    for (std::size_t index = 0; index < compressed.size(); ++index) {
        require(encoded[index] == std::to_integer<unsigned int>(compressed[index]), "Programs must receive the exact gzip bytes.");
    }

    tile.resize(11);
    tile.insert(tile.end(), {std::byte{0xff}, std::byte{0xff}});
    const auto absent_tile = program_packet_value(source.make_received_event({tile_id, tile}, legacy));

    require(absent_tile && absent_tile->at("decodeStatus") == "complete" && !absent_tile->at("fields").contains("nbtData"),
        "Absent compressed NBT must not be evaluated as an empty buffer.");

    const m1tmc::PacketContext status{772, m1tmc::ProtocolState::Status, PacketDirection::ServerToClient};
    const auto response = program_packet_value(source.make_received_event({0, m1tmc::test::encode_minecraft_string("{\"online\":3}")}, status));

    require(response && response->at("fields").at("response_json") == "{\"online\":3}", "Status response fields must contain the full exact string, not a parsed or truncated approximation.");

    const auto large_response = program_packet_value(source.make_received_event({0, m1tmc::test::encode_minecraft_string(string(4097, 'x'))}, status));

    require(
        large_response &&
        large_response->at("decodeStatus") == "complete" &&
        !large_response->at("fields").contains("response_json") &&
        large_response->at("unavailableFields").contains("response_json") &&
        large_response->at("payload").size() > 4097,
        "Valid strings beyond the value budget must retain raw access and an explicit unavailable reason."
    );

    std::vector<std::byte> large_ping;
    m1tmc::test::append_big_endian(large_ping, 9007199254740993ULL, 8);
    const auto ping = program_packet_value(source.make_received_event({1, large_ping}, status));

    require(
        ping &&
        ping->at("decodeStatus") == "complete" &&
        ping->at("fields").at("payload").dump() == "9007199254740993" &&
        !ping->at("unavailableFields").contains("payload") &&
        ping->at("exactFields").at("payload") == "9007199254740993",
        "Numeric and text reads must agree above the decimal precision limit."
    );

    const json read_exact{{"get", "/exactFields/payload"}, {"type", "string"}, {"input", {{"input", "packet"}}}};
    require(evaluate_program_input(read_exact, {{"packet", *ping}}, false) == "9007199254740993",
        "An exact integer property must work through the existing typed property evaluator.");
    const json adjacent{{"operation", "equal"}, {"inputs", json::array({read_exact, "9007199254740992"})}};
    require(evaluate_program_input(adjacent, {{"packet", *ping}}, false) == false,
        "Adjacent wide integers must remain distinct in native comparisons.");

    const m1tmc::PacketContext login{772, m1tmc::ProtocolState::Login, PacketDirection::ServerToClient};
    const auto threshold = program_packet_value(source.make_received_event({3, {std::byte{8}}}, login));

    require(
        threshold &&
        threshold->at("fields").at("threshold") == 8 &&
        threshold->at("payload").at(0) == 8,
        "Login compression values and raw bytes must use the same original observation."
    );

    const auto invalid_threshold = program_packet_value(source.make_received_event({3, {std::byte{0x80}}}, login));

    require(
        invalid_threshold &&
        invalid_threshold->at("decodeStatus") == "malformed" &&
        invalid_threshold->at("fields").empty() &&
        invalid_threshold->at("payload").at(0) == 128,
        "Malformed Login layouts must preserve raw bytes without exposing any fields."
    );

    const m1tmc::PacketContext configuration{772, m1tmc::ProtocolState::Configuration, PacketDirection::ServerToClient};
    auto custom_payload = m1tmc::test::encode_minecraft_string("minecraft:brand");
    const auto data_offset = custom_payload.size();
    custom_payload.insert(custom_payload.end(), {std::byte{0}, std::byte{255}, std::byte{128}, std::byte{7}});
    auto custom_event = source.make_received_event({*m1tmc::get_configuration_custom_payload_identifier(configuration), custom_payload}, configuration);
    custom_event.protocol_generation = 9;
    const auto custom = program_packet_value(custom_event);

    require(
        custom &&
        custom->at("decodeStatus") == "complete" &&
        custom->at("fields").at("channel") == "minecraft:brand" &&
        custom->at("fields").at("data") == json::array({0, 255, 128, 7}) &&
        custom->at("payload").at(data_offset + 1) == 255 &&
        custom->at("state") == "configuration" &&
        custom->at("direction") == "s2c" &&
        custom->at("protocolVersion") == 772 &&
        custom->at("protocolGeneration") == "9" &&
        custom->at("sessionId") == source.identity(),
        "Configuration values must expose the exact opaque body, channel and original metadata without invoking Play plugin decoders."
    );

    custom_event.original.payload.assign(custom_payload.size(), std::byte{42});

    require(custom->at("fields").at("data").at(1) == 255 && custom->at("payload").at(data_offset + 1) == 255, "Retained fields and raw bytes must own their data independently of the event buffer.");

    custom_payload.resize(data_offset);
    const auto empty_custom = program_packet_value(source.make_received_event({1, custom_payload}, configuration));

    require(empty_custom && empty_custom->at("fields").at("data") == json::array(), "Empty Configuration bodies must remain typed bytes.");

    const auto invalid_custom = program_packet_value(source.make_received_event({1, {std::byte{2}, std::byte{0xc0}, std::byte{0x80}}}, configuration));

    require(
        invalid_custom &&
        invalid_custom->at("decodeStatus") == "malformed" &&
        invalid_custom->at("fields").empty() &&
        invalid_custom->at("payload") == json::array({2, 192, 128}),
        "Malformed Configuration input must preserve raw access without false-positive fields."
    );

    require(!parse_program("let n = first.fields.slotId\nawait-packet first c2s 52 100\nsend c2s 52 0000"), "Reads before their named Await must fail preflight.");
    require(!parse_program("if true\nawait-packet first c2s 52 100\nend\nshow first"), "Conditional packet declarations must stay local.");

    boost::asio::io_context context;
    m1tmc::SessionSnapshot session{7, m1tmc::ProtocolState::Play, 772, true, true};
    session.identity = source.identity();
    session.protocol_generation = 3;
    std::vector<MinecraftPacket> sent;
    ProgramRunner runner(
        context,
        [&](auto, const auto& packet, auto) -> expected<uint64_t, string> {
            sent.push_back(packet);

            return sent.size();
        },
        [](string) {
        },
        {}, {}, [&](auto) {
            return std::optional{session};
        });
    const string program = "packet output c2s 52 0000\nawait-packet first c2s 52 1000\nawait-packet later s2c 32767 1000\nset-value output slotId first.fields.slotId + later.payload[0]\nsend output";
    runner.run(7, 772, program);
    m1tmc::test::run_until(context, [&] {
        return runner.snapshot().phase == m1tmc::ProgramPhase::AwaitingPacket;
    },
        "Await must be active before delivering the next observation.");
    auto first = source.make_received_event({52, {std::byte{0}, std::byte{5}}}, c2s);
    first.protocol_generation = 3;
    runner.observer()(7, first);
    context.restart();
    m1tmc::test::run_until(context, [&] {
        return runner.snapshot().phase == m1tmc::ProgramPhase::AwaitingPacket && runner.snapshot().source_line == 3;
    },
        "The later named Await must arm before the next observation.");

    require(runner.snapshot().phase == m1tmc::ProgramPhase::AwaitingPacket, "A later Await must remain a distinct future observation.");

    auto later = source.make_received_event({32767, {std::byte{1}}}, s2c);
    later.protocol_generation = 3;
    runner.observer()(7, later);
    first.original.payload.clear();
    later.original.payload.clear();
    context.restart();
    context.run();

    require(sent.size() == 1 && sent[0].payload == std::vector<std::byte>{std::byte{0}, std::byte{6}}, "Named packet values must remain immutable and independently accessible after a later Await.");

    string bounded;

    for (unsigned index = 0; index < 5; ++index) {
        bounded += "await-packet input" + std::to_string(index) + " s2c 32767 1000\n";
    }

    bounded += "send c2s 52 0000";
    context.restart();
    runner.run(7, 772, bounded);
    m1tmc::test::run_until(context, [&] {
        return runner.snapshot().phase == m1tmc::ProgramPhase::AwaitingPacket;
    },
        "Await must be active before delivering the next observation.");

    for (unsigned index = 0; index < 5 && runner.snapshot().phase == m1tmc::ProgramPhase::AwaitingPacket; ++index) {
        auto large = source.make_received_event({32767, std::vector<std::byte>(65536, std::byte{255})}, s2c);
        large.protocol_generation = 3;
        runner.observer()(7, large);
        m1tmc::test::run_until(context, [&] {
            return runner.snapshot().phase == m1tmc::ProgramPhase::AwaitingPacket || !runner.snapshot().active();
        },
            "Packet retention must reach the next Await or finish before the deadline.");
    }

    require(
        runner.snapshot().phase == m1tmc::ProgramPhase::Failed &&
        runner.snapshot().message.find("1 MiB") != string::npos &&
        sent.size() == 1,
        "Packet-value retention must fail explicitly at its shared budget without sending or queueing later work."
    );

    string replacement = "await-packet first s2c 32767 1000\n";

    for (unsigned index = 0; index < 8; ++index) {
        replacement += index == 0 ? "let saved = first\n" : "saved = first\n";
    }

    replacement += "send c2s 52 0000";
    context.restart();
    runner.run(7, 772, replacement);
    m1tmc::test::run_until(context, [&] {
        return runner.snapshot().phase == m1tmc::ProgramPhase::AwaitingPacket;
    },
        "Await must be active before delivering the next observation.");
    auto retained = source.make_received_event({32767, std::vector<std::byte>(65536, std::byte{255})}, s2c);
    retained.protocol_generation = 3;
    runner.observer()(7, retained);
    context.restart();
    context.run();

    require(runner.snapshot().phase == m1tmc::ProgramPhase::Completed && sent.size() == 2, "Replacing the same run variable must release its previous retained budget instead of accumulating it.");

    context.restart();
    runner.run(7, 772,
        "await-packet first s2c 32767 1000\nlet a = first\nlet b = first\nlet c = first\nsend c2s 52 0000");
    m1tmc::test::run_until(context, [&] {
        return runner.snapshot().phase == m1tmc::ProgramPhase::AwaitingPacket;
    },
        "Await must be active before delivering the next observation.");
    runner.observer()(7, retained);
    context.restart();
    context.run();

    require(
        runner.snapshot().phase == m1tmc::ProgramPhase::Failed &&
        runner.snapshot().message.find("1 MiB") != string::npos &&
        sent.size() == 2,
        "Packet snapshots and state copies must share one bounded retention budget."
    );
}

void test_values() {
    using m1tmc::evaluate_program_expression;
    const m1tmc::ProgramInputs variables{{"x", 5}, {"zero", 0}};

    require(evaluate_program_expression("-(x + 1) * 2 + 10 / 2", variables) == -7, "Expressions must honor precedence and unary signs.");
    require(evaluate_program_expression("1e-3 + .5", variables) == 0.501, "Decimal and scientific notation must parse.");
    require(evaluate_program_expression("2.5e-2*4+.5", variables) == 0.6, "Numeric prefix parsing must retain adjacent expression operators.");
    require(evaluate_program_expression("1.0000000000000002", variables) == 0x1.0000000000001p0, "Expressions must preserve double precision.");
    require(evaluate_program_expression("4.9406564584124654e-324", variables) == std::numeric_limits<double>::denorm_min(), "Expressions must accept representable subnormal literals.");
    require(evaluate_program_expression("9007199254740991", variables) == 9007199254740991.0, "The exact expression bound must remain accepted.");

    const auto negative_zero = evaluate_program_expression("-0", variables);

    require(negative_zero && std::signbit(negative_zero->get<double>()), "Unary negation must preserve signed zero in expressions.");

    for (const auto& expression : {
        "x / zero",
        "unknown + 1",
        "1 2",
        "(1",
        "1)",
        "1 / 0",
        "1e309",
        "1e-9999",
        "1e+",
        "1e-",
        "1.2.3",
        "1,5",
        ".",
        "9007199254740991.0 * 2",
        "nan",
        "inf",
        "1 +",
        "1;send",
        "0x20"
    }) {
        require(!evaluate_program_expression(expression, variables), "Invalid or unbounded calculations must fail.");
    }

    require(!evaluate_program_expression(string(20, '(') + "1" + string(20, ')'), variables), "Expression nesting must be bounded.");
    require(!evaluate_program_expression(string(513, ' '), variables), "Expression length must be bounded.");

    for (double value : {0.0, -0.0, 5.0, 101.23456789012345, 1e-200, 9007199254740991.0}) {
        require(evaluate_program_expression(m1tmc::format_program_value(value), {}) == value, "Formatting must preserve numeric values.");
    }

    auto event = slot_event();

    require(m1tmc::capture_program_value({52, event.original.payload}, event.original.context, "slotId") == 5, "Capture must read a decoded numeric field.");
    require(!m1tmc::capture_program_value({52, {}}, event.original.context, "slotId"), "Malformed captures must fail.");
    require(!m1tmc::capture_program_value({52, event.original.payload}, event.original.context, "absent"), "Missing capture paths must fail.");

    for (const auto number : {9007199254740993LL, 9223372036854775807LL, -9223372036854775807LL - 1}) {
        MinecraftPacket packet{0x1b, {}};
        append_big_endian(packet.payload, static_cast<std::uint64_t>(number), 8);
        const auto captured = capture_program_value(packet, event.original.context, "keepAliveId");

        require(captured && captured->is_number_integer() && captured->dump() == std::to_string(number), "Keep Alive must preserve signed 64-bit values.");
        const auto edited = edit_packet_field(packet, event.original.context, "keepAliveId=" + program_number_text(*captured));
        require(edited && *edited == packet.payload, "Writing a captured integer must preserve every bit.");
    }

    for (const auto kind : {"u64", "packed_u"}) {
        PacketField field;
        field.integer = -1;
        field.read_encoding = PacketFieldEncoding{kind, 0, 8, 0, 0, {}};

        if (field.read_encoding->kind == "packed_u") {
            field.read_encoding->bits = 64;
        }

        const MinecraftPacket packet{0, std::vector<std::byte>(8, std::byte{0xff})};
        const auto number = program_packet_field_value(packet, field);
        require(number && number->is_number_unsigned() && number->dump() == "18446744073709551615", "Unsigned encodings must preserve all 64 bits.");

        const auto encoded = encode_packet_field_value(*field.read_encoding, program_number_text(*number), packet.payload);
        require(encoded && *encoded == packet.payload, "An unsigned maximum must round-trip without changing its representation.");
    }

    std::vector<std::byte> bytes;
    const auto bits = std::bit_cast<std::uint64_t>(101.23456789012345);

    m1tmc::test::append_big_endian(bytes, bits, 8);

    bytes.resize(25);

    require(m1tmc::capture_program_value({0x1d, bytes}, event.original.context, "x") == 101.23456789012345, "Coordinate capture must preserve full floating-point precision.");
}

}
