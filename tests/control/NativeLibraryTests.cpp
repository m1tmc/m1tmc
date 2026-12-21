// SPDX-License-Identifier: MPL-2.0

#include "ProgramTestSupport.hpp"
#include "control/ProgramExpression.hpp"
#include "control/NativeLibrary.hpp"
#include "control/RegionObservation.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "research/WorldTracker.hpp"
#include "events/PlayPacketEventSource.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <set>

namespace m1tmc::test::programs {

using nlohmann::json;

ProgramSnapshot run_local(const string& source) {
    boost::asio::io_context context;
    ProgramRunner runner(context, {}, {});
    const auto started = runner.run(0, 772, source);

    require(runner.snapshot().active(), started + "\n" + source);
    context.run();

    return runner.snapshot();
}

json evaluate(const string& expression) {
    const auto result = run_local("show " + expression);

    require(
        result.phase == ProgramPhase::Completed && result.shown_values && result.shown_values->size() == 1,
        expression + " failed. " + result.message
    );

    return result.shown_values->begin()->second->value;
}

void rejects(const string& expression) {
    const auto result = run_local("show " + expression + "\nshow 777");

    require(
        result.phase == ProgramPhase::Failed && result.shown_values && !result.shown_values->contains(2),
        "Expected an execution failure before the second show. " + expression + " " + result.message
    );
}

void check_signatures() {
    std::set<string_view> names;

    for (const auto& operation : native_library()) {
        require(names.insert(operation.name).second && ProgramExpression::native_call(operation.name), operation.name);
        require(operation.result == "auto" || program_input_placeholder(operation.result).has_value(), operation.name);
        std::set<string_view> ports;
        string source = "show " + string(operation.name) + "(";

        for (const auto& port : operation.parameters) {
            require(ports.insert(port.name).second && program_name(port.name), operation.name);

            if (ports.size() > 1) {
                source += ", ";
            }

            if (port.type == "bytes") {
                source += R"(bytes("00"))";
            } else if (port.type == "auto") {
                source += "null";
            } else {
                source += program_input_placeholder(port.type).value().dump();
            }
        }

        const auto script = parse_program(source + ")");
        require(script && !program_requires_session(*script), script ? source : source + " " + script.error());
    }

    require(!parse_program("show sin()"), "Missing argument must fail validation.");
    require(!parse_program("show 1 + mean(42)"), "A typed argument must be a list.");
    require(!parse_program("show hex(sort([1, 2]))"), "A typed list cannot silently become bytes.");
    require(!parse_program("show false and matches(2, 1)"), "Validation must visit skipped operands.");
    require(!parse_program(R"(intercept c2s 52 500 as p drop when matches("a", "*"))"), "Inline rules keep their restricted operation set.");
    require(!parse_program(R"(on packet any
    let encoded = base64(event.payload)
    webhook "out" http {data: encoded}
end)"), "Encoding cannot authorize a packet payload for a webhook.");

    const auto live = parse_program("every 1s when is_null(entity_state({}))\nshow 1\nend");
    require(live && program_requires_session(*live), "A wrapper must not hide a live read.");

    const auto shadowed = run_local("function sum(x: number) -> number\nreturn x + 1\nend\nshow sum(2)");
    require(shadowed.shown_values->at(4)->value == 3, "Existing functions retain their names.");
}

void check_numbers() {
    require(evaluate("[pow(2, 63), abs(-9223372036854775808), floor(18446744073709551615)]").dump() ==
        "[9223372036854775808,9223372036854775808,18446744073709551615]", "Integral math must retain all bits.");
    require(evaluate("[sign(-4), floor(-2.2), ceil(-2.2), round(-2.5), trunc(-2.8)]") == json::array({-1, -3, -2, -3, -2}), "Rounding semantics changed.");
    require(evaluate("[hypot(3, 4), distance(1, 2, 3, 3, 5, 9), lerp(1, 3, 0.25)]") == json::array({5, 7, 1.5}), "Geometry results differ.");
    require(evaluate("distance(9007199254740993, 0, 0, 9007199254740994, 0, 0)") == 1, "Subtract exact coordinates before taking the norm.");

    const auto values = evaluate("[sqrt(9), cbrt(-8), log(e()), exp(0), log2(8), log10(100), sin(pi()/2), cos(0), tan(radians(45)), degrees(atan2(1, 0)), asin(0), acos(1), atan(0)]");
    const double expected[] = {3, -2, 1, 1, 3, 2, 1, 1, 1, 90, 0, 0, 0};

    for (size_t index = 0; index < std::size(expected); ++index) {
        require(std::abs(values.at(index).get<double>() - expected[index]) < 1e-12, values.dump());
    }

    require(evaluate("random_bits(0, 0)").dump() == "16294208416658607535", "SplitMix64 must be reproducible.");
    require(evaluate("random(5, 0) == random(5, 0) and random(5, 1) != random(5, 0)"), "Seed and index must determine the result.");

    for (const auto* invalid : {"sqrt(-1)", "log(0)", "pow(2, 64)", "sin(9007199254740993)", "exp(1000)", "random(1.25, 0)"}) {
        rejects(invalid);
    }
}

void check_statistics() {
    const auto results = evaluate("[sum([]), minimum([4, -2]), maximum([4, -2]), mean([1, 2]), median([9, 2, 5, 3]), mode([8, 3, 3, 8]), percentile([40, 10, 30, 20], 25)]");
    require(results == json::array({0, -2, 4, 1.5, 4, 3, 17.5}), results.dump());
    require(evaluate("variance([2,4,4,4,5,5,7,9])") == 4, "Expected population variance 4.");
    require(evaluate("stddev([2,4,4,4,5,5,7,9])") == 2, "Expected population deviation 2.");
    require(evaluate("covariance([1,2,3], [3,6,9])") == 2, "Expected population covariance 2.");
    require(evaluate("abs(correlation([1,2,3], [9,6,3]) + 1) < 0.000000000001"), "Expected negative correlation.");
    require(evaluate("sum([-1, 18446744073709551615])").dump() == "18446744073709551614", "Wide sums must stay exact.");
    require(evaluate("median([9007199254740993, 9007199254740995])").dump() == "9007199254740994", "Integral midpoints must stay exact.");

    for (const auto* invalid : {
        "mean([])",
        "stddev([9007199254740993])",
        "variance([true])",
        "correlation([1, 1], [1, 2])",
        "covariance([1], [1, 2])",
        "percentile([4], 101)",
        "sum([18446744073709551615, 1])"
    }) {
        rejects(invalid);
    }
}

void check_text_and_collections() {
    require(evaluate(R"([find("a\uD83D\uDE80z", "z"), characters("\u00e9"), length("\u00e9")])") == json::array({2, 1, 2}), "Index Unicode by scalar and length by byte.");
    require(evaluate(R"(codepoints(substring(from_codepoints([0, 128640, 233]), 1, 2)))") == json::array({128640, 233}), "Non-BMP text must round-trip.");
    require(evaluate(R"(matches("hello\uD83D\uDE80", "h*o?") and not matches("ab", "a"))"), "Patterns must match the complete scalar sequence.");
    require(evaluate(R"(join(split(replace_text("a::b::", "::", ","), ","), "-"))") == "a-b-", "Preserve empty split fields.");
    require(evaluate(R"(upper(trim(" ab\n")) == "AB" and starts_with(lower("AX"), "a") and ends_with("ax", "x"))"), "ASCII text operations failed.");
    require(evaluate("fixed(18446744073709551615, 2)") == "18446744073709551615.00", "Formatting must keep exact integral digits.");

    require(evaluate("sort([18446744073709551615, 1, -1, 9007199254740993])").dump() ==
        "[-1,1,9007199254740993,18446744073709551615]", "Mixed signed and unsigned ordering must be mathematical.");
    require(evaluate(R"(sort_by([{n: 2, id: "c"}, {n: 1, id: "a"}, {n: 1, id: "b"}], "n")[1].id)") == "b", "Record sorting must be stable.");
    require(evaluate("unique([3,1,3,2,1])") == json::array({3, 1, 2}), "Keep first occurrences in source order.");
    require(evaluate("reverse(remove_at(sublist(combine([1,2], [3,4]), 1, 3), 1))") == json::array({4, 2}), "List edits return copies.");
    require(evaluate(R"(index_of(["a", "b"], "b"))") == 1, "List search returns a zero-based index.");
    require(evaluate(R"(keys(remove_key({c: 3, b: 2, a: 1}, "b")))") == json::array({"a", "c"}), "Object keys have deterministic order.");
    require(evaluate("values(merge({z: 7}, {a: 1, z: 2}))") == json::array({1, 2}), "Right-side keys must win.");
    require(evaluate(R"(has({a: null}, "a") and is_null({a: null}.a))"), "Present null values differ from absent keys.");

    for (const auto* invalid : {
        "from_codepoints([55296])",
        "from_codepoints([1114112])",
        R"(split("abc", ""))",
        R"(substring("abc", 2, 2))",
        R"(sort(["a", 3]))",
        R"(sort_by([{x:1}, {}], "x"))",
        "sort([9007199254740993, 1.0])",
        "sublist([1], 0, 2)",
        "combine(range(1024), [0])"
    }) {
        rejects(invalid);
    }
}

void check_persistent_entity() {
    const string uuid = "12345678-1234-1234-1234-123456789abc";
    const auto selector = [&](const string& port) {
        return "persistent_entity(\"localhost\", " + port + ", \"" + uuid + "\")";
    };

    const auto identity = evaluate(selector("25565"));
    require(identity.at("uuid") == uuid && evaluate(selector("25565.0")) == identity, "An exactly integral port must preserve the identity.");
    require(evaluate(selector(R"(parse_json("25565"))")) == identity, "Validate dynamic selector arguments at use.");

    rejects(selector("0"));
    rejects(selector("65536"));
    rejects(selector("25565.5"));
    rejects(selector(R"(parse_json("false"))"));
    rejects(selector(R"(parse_json("null"))"));
    rejects(R"(persistent_entity("localhost", 25565, "00000000-0000-0000-0000-000000000000"))");

    ProgramWork work;
    work.remaining = 32;
    const json expression{{"operation", "persistent_entity"}, {"inputs", {"localhost", 25565, uuid}}};
    const auto result = evaluate_program_input(expression, {}, false, {}, {}, {}, nullptr, &work);
    require(!result && result.error().contains("work budget"), "Selector construction must charge input and output work.");

    ProgramWork cancelled;
    cancelled.permission = std::make_shared<std::atomic<bool>>(true);
    const auto stopped = evaluate_program_input(expression, {}, false, [&](const auto& path, const auto&, const auto&) {
        if (path == "/inputs/2") {
            cancelled.permission->store(false);
        }
    }, {}, {}, nullptr, &cancelled);

    require(!stopped && stopped.error().contains("cancelled"), "Cancel selector construction after the final operand.");
}

void check_binary() {
    require(evaluate(R"(hex(encode_integer(-32768, 2, true, "little")))") == "0080", "Little-endian signed encoding failed.");
    require(evaluate(R"(decode_integer(bytes("8000000000000000"), true, "big"))").dump() == "-9223372036854775808", "Signed minimum changed.");
    require(evaluate(R"(decode_integer(encode_integer(18446744073709551615, 8, false, "big"), false, "big"))").dump() == "18446744073709551615", "Unsigned maximum changed.");
    require(evaluate(R"(hex(encode_float(1.5, 4, "little")))") == "0000c03f", "Incorrect binary32 byte order.");
    require(evaluate(R"(decode_float(encode_float(-0.125, 8, "big"), "big"))") == -0.125, "Binary64 failed to round-trip.");
    require(evaluate(R"(find_bytes(bytes("0a02ff"), bytes("02ff")))") == 1, "Byte search failed.");
    require(evaluate(R"(decode_uuid(encode_uuid("00000000-0000-0000-0000-000000000000")))") == "00000000-0000-0000-0000-000000000000", "Nil UUIDs remain usable as binary data.");
    require(evaluate("bit_and(bit_not(0), bit_or(1, bit_xor(6, 2)))") == 5, "Bit masks failed.");
    require(evaluate("shift_right(shift_left(1, 63), 63)") == 1, "Shift must be logical.");
    require(evaluate("signed_bits(unsigned_bits(-2, 13), 13)") == -2, "Sign extension failed.");

    require(evaluate("hex(encode_varint(-1))") == "ffffffff0f", "VarInt must use the Minecraft wire format.");
    require(evaluate("decode_varint(encode_varint(-2147483648))") == -2147483648LL, "VarInt minimum changed.");
    require(evaluate("decode_varlong(encode_varlong(-9223372036854775808))").dump() == "-9223372036854775808", "VarLong minimum changed.");
    require(evaluate(R"(varint_at(bytes("01ac0200"), 1))") == json{{"value", 300}, {"size", 2}}, "VarInt prefix length changed.");
    require(evaluate(R"(varlong_at(bytes("ffffffffffffffffff0101"), 0))") == json{{"value", -1}, {"size", 10}}, "VarLong prefix length changed.");

    const auto custom = run_local(R"m1t(let data = bytes("ac0200ff")
let field = varint_at(data, 0)
show decode_integer(slice(data, field.size, 2), false, "big")
)m1t");
    require(custom.phase == ProgramPhase::Completed && custom.shown_values->at(3)->value == 255, "Use a decoded prefix size as the offset for the next field.");
    rejects(R"(slice(bytes("01"), varint_at(bytes("ac02"), 0).size, 1))");

    require(evaluate("pack_position(1, 3, 2)") == 274877915139LL, "Expected modern XZY bit layout.");
    require(evaluate("unpack_position(pack_position(-33554432, -2048, 33554431))") ==
        json{{"x", -33554432}, {"y", -2048}, {"z", 33554431}}, "Position must sign-extend each coordinate.");
    require(evaluate(R"(hex(encode_nbt({type: "int", name: "x", value: -1}, true)))") == "03000178ffffffff", "Named NBT must include a modified UTF-8 name.");
    require(evaluate(R"(decode_nbt(encode_nbt({type:"compound", value:[{name:"id",type:"long",value:9007199254740993}]}, false), false).value[0].value)").dump() ==
        "9007199254740993", "Compound NBT must retain wide long tags.");

    for (const auto* invalid : {
        R"(decode_integer(bytes(""), false, "big"))",
        R"(decode_integer(bytes("01"), true, "native"))",
        R"(encode_integer(-1, 8, false, "little"))",
        R"(encode_integer(128, 1, true, "big"))",
        R"(encode_integer(18446744073709551615, 8, true, "big"))",
        R"(encode_float(16777217, 4, "big"))",
        R"(decode_float(bytes("7fc00000"), "big"))",
        R"(decode_varint(bytes("8000")))",
        R"(decode_varint(bytes("80")))",
        R"(decode_varint(bytes("ffffffff10")))",
        R"(decode_varlong(bytes("ffffffffffffffffff02")))",
        R"(decode_varlong(bytes("0000")))",
        R"(varlong_at(bytes("01"), 1))",
        "encode_varlong(9223372036854775808)",
        "encode_varint(2147483648)",
        "pack_position(0, 2048, 0)",
        "shift_left(1, 64)",
        "signed_bits(3, 0)",
        R"(decode_nbt(bytes("0a"), false))",
        R"(decode_nbt(bytes("010100"), false))",
        R"(encode_nbt({type:"float", value:9007199254740993}, false))"
    }) {
        rejects(invalid);
    }
}

void check_encoding_and_time() {
    require(evaluate(R"(hex(unhex("0012ABff")))") == "0012abff", "Hexadecimal conversion failed.");
    require(evaluate(R"(base64(unbase64("AP8=")))") == "AP8=", "Base64 must preserve zero and high bytes.");
    require(evaluate(R"(hex(utf8(from_utf8(bytes("00f09f9a80")))))") == "00f09f9a80", "UTF-8 must retain zeros.");
    require(evaluate(R"(decode_uuid(encode_uuid("01234567-89AB-CDEF-8123-456789ABCDEF")))") == "01234567-89ab-cdef-8123-456789abcdef", "UUID text must be canonical.");
    require(evaluate(R"(to_json(parse_json("{\"id\":18446744073709551615,\"a\":null}")))") == R"({"a":null,"id":18446744073709551615})", "JSON must preserve unsigned values.");
    require(evaluate(R"(hex(zlib_decompress(zlib_compress(bytes("000102ff")))))") == "000102ff", "zlib round trip failed.");
    require(evaluate(R"(crc32(utf8("123456789")))") == 0xcbf43926, "CRC-32 reference vector changed.");
    require(evaluate(R"(hex(sha256(utf8("abc"))))") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA-256 reference vector changed.");

    require(evaluate("format_timestamp(0.0)") == "1970-01-01T00:00:00.000000Z", "An integral decimal timestamp must be accepted.");
    require(evaluate(R"(parse_timestamp("1969-12-31T23:59:59.999999Z"))") == -1, "A pre-epoch timestamp must stay signed.");
    require(evaluate(R"(format_timestamp(parse_timestamp("2000-02-29T12:34:56.7Z")))") == "2000-02-29T12:34:56.700000Z", "UTC microseconds must round-trip.");
    require(evaluate(R"(format_duration(duration_ms("120s")))") == "2m", "Duration units must follow scheduler syntax.");
    require(evaluate("elapsed_ms(9007199254740993, 9007199254742493)") == 1.5, "Elapsed differences must be exact before conversion.");

    for (const auto* invalid : {
        R"(unhex("fff"))",
        R"(unbase64("AB=="))",
        R"(unbase64("??!!"))",
        R"(from_utf8(bytes("c080")))",
        R"(from_utf8(bytes("eda080")))",
        R"(encode_uuid("123"))",
        R"(parse_json("{\"x\":1,\"x\":2}"))",
        R"(parse_json("[18446744073709551616]"))",
        R"(parse_json("0\u0000x"))",
        R"(zlib_decompress(bytes("deadbeef")))",
        R"(zlib_decompress(concat(zlib_compress(bytes("ff")), bytes("00"))))",
        R"(zlib_decompress(bytes("789cedc1010d000000c2a0f74f6d0f0714000000706f10010001")))",
        R"(parse_timestamp("1900-02-29T00:00:00Z"))",
        R"(parse_timestamp("2024-01-01T00:00:60Z"))",
        "format_timestamp(18446744073709551615)",
        R"(duration_ms("1441m"))",
        "elapsed_ms(2, 1)"
    }) {
        rejects(invalid);
    }
}

void check_region_observations() {
    const auto& protocol = supported_protocols().back();
    WorldSnapshot world;
    world.protocol = protocol.version;
    world.release = protocol.minecraft_releases.front();
    const auto mapping = builtin_block_states();
    const auto* states = mapping->states(world.protocol, world.release);
    require(states, "Use a release with a known block table.");
    const auto id = [&](std::string_view name) {
        const auto found = std::ranges::find(*states, name, &BlockStateIdentity::name);
        require(found != states->end(), "Expected an exact state mapping.");
        return static_cast<std::uint16_t>(found - states->begin());
    };
    const auto stone = id("minecraft:stone");
    const auto air = id("minecraft:air");
    WorldChunks::Storage columns;
    for (int x = -2; x < 2; ++x) {
        for (int z = -2; z < 2; ++z) {
            auto column = std::make_shared<WorldChunk>();
            column->x = x;
            column->z = z;
            column->height = 64;
            column->status = WorldChunkStatus::Decoded;
            column->blocks.assign(64 * 256, stone);
            column->blocks[0] = air;
            columns.push_back(column);
        }
    }

    world.chunks = WorldChunks(columns);
    const auto region = WorldBlockRegion::from_corners({-32, 0, -32}, {31, 63, 31});
    const auto begin = std::chrono::steady_clock::now();
    const auto reference = observe_region(world, region);
    require(reference.has_value(), "Expected a complete region.");
    const auto captured = std::chrono::steady_clock::now();
    auto changed = std::make_shared<WorldChunk>(*columns.front());
    changed->blocks[1] = air;
    columns.front() = changed;
    columns.pop_back();
    world.chunks = WorldChunks(columns);
    const auto current = observe_region(world, region);
    require(current.has_value(), "A missing chunk must remain representable.");

    ProgramInputs inputs{{"reference", *reference}, {"current", *current}};
    const auto summary = evaluate_program_expression("region_summary(current, {stone: 64})", inputs);
    require(summary && summary->at("total") == 262144 && summary->at("air") == 16 &&
        summary->at("unobserved") == 16384 && summary->at("materials").at("stone").at("quantity") == 245744 &&
        summary->at("materials").at("stone").at("stacks") == 3840, "Count observed blocks and exclude unloaded positions.");
    const auto before = std::chrono::steady_clock::now();
    const auto comparison = evaluate_program_expression("region_compare(reference, current, 3)", inputs);
    const auto elapsed = std::chrono::steady_clock::now() - before;
    require(comparison && comparison->at("counts").at("matching") == 245759 &&
        comparison->at("counts").at("unknown") == 16384 && comparison->at("counts").at("missing") == 1 &&
        comparison->at("limited") == true && comparison->at("differences").size() == 3 &&
        comparison->at("differences").at("[1,0,0]").at("status") == "missing", "Stable relative comparison must bound retained examples independently of cell count.");
    std::cout << "262144 cells. Reference " << reference->dump().size() << " bytes. Current " << current->dump().size()
              << " bytes. Capture " << std::chrono::duration_cast<std::chrono::microseconds>(captured - begin).count()
              << " us. Compare " << std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count() << " us.\n";

    std::stop_source cancellation;
    cancellation.request_stop();
    require(!observe_region(world, region, cancellation.get_token()), "Cancellation must not publish a partial snapshot.");
    const json expression{{"operation", "region_compare"}, {"inputs", {{{"object", *reference}}, {{"object", *current}}, 3}}};
    ProgramWork work;
    work.remaining = 100000;
    const auto exhausted = evaluate_program_input(expression, {}, false, {}, {}, {}, nullptr, &work);
    require(!exhausted && exhausted.error().contains("work budget"), "Page scans must consume the shared work allowance.");
    work = {};
    work.permission = std::make_shared<std::atomic<bool>>(true);
    const auto cancelled = evaluate_program_input(expression, {}, false, [&](const auto& path, const auto&, const auto&) {
        if (path == "/inputs/2") {
            work.permission->store(false);
        }
    }, {}, {}, nullptr, &work);
    require(!cancelled && cancelled.error().contains("cancelled"), "The comparison must honor execution cancellation.");
    inputs.at("current")["pages"][0] = "AAAA";
    require(!evaluate_program_expression("region_compare(reference, current, 1)", inputs), "Corrupt pages are not air or unknown terrain.");
}

void check_work_and_cancellation() {
    const string input(1024, 'x');
    const string pattern(1024, '?');
    const auto source = "let text = \"" + input + "\"\nlet pattern = \"" + pattern + "\"\n" + R"(repeat 10
    show matches(text, pattern)
end
show 123
)";
    const auto exhausted = run_local(source);

    require(
        exhausted.phase == ProgramPhase::Failed &&
        exhausted.message.contains("work budget") &&
        !exhausted.shown_values->contains(6),
        "Native work must accumulate across iterations. " + exhausted.message
    );

    rejects("matches(\"" + input + "x\", \"" + pattern + "\")");
    rejects("join([\"" + input + "\", \"" + input + "\", \"" + input + "\", \"" + input + "\"], \"-\")");

    ProgramWork work;
    work.permission = std::make_shared<std::atomic<bool>>(true);
    const json expression{{"operation", "matches"}, {"inputs", {input, pattern}}};
    const auto checked = evaluate_program_input(expression, {}, true, {}, {}, {}, nullptr, &work);
    require(checked && work.remaining == ProgramWork::limit, "Validation must spend no native work.");

    const auto cancelled = evaluate_program_input(expression, {}, false, [&](const auto& path, const auto&, const auto&) {
        if (path == "/inputs/1") {
            work.permission->store(false);
        }
    }, {}, {}, nullptr, &work);

    require(!cancelled && cancelled.error().contains("cancelled"), "Check permission again after evaluating operands.");
}

void check_numeric_history() {
    const auto timer = run_local(R"m1t(state sample = 18446744073709551615
every 20ms limit 2 when bit_and(event.tick, 1) == 1
    history samples number value sample
    window totals 5s value sample
    show {changed: samples.changed, minimum: totals.minimum, maximum: totals.maximum, sum: totals.sum}
    sample = -1
end
)m1t");

    require(timer.phase == ProgramPhase::Completed && timer.shown_values, timer.message);
    const auto& summary = timer.shown_values->begin()->second->value;

    require(
        summary.at("changed") == true &&
        summary.at("minimum") == -1 &&
        summary.at("maximum").dump() == "18446744073709551615" &&
        summary.at("sum").dump() == "18446744073709551614",
        "History and windows must distinguish -1 from the unsigned maximum. " + summary.dump()
    );

    const auto mixed = run_local(R"m1t(state sample = 9007199254740993
every 20ms limit 2
    history numbers number value sample
    show numbers.known
    sample = 1.5
end
)m1t");
    require(
        mixed.phase == ProgramPhase::Completed &&
        mixed.temporal.invalid == 1 &&
        mixed.shown_values->begin()->second->value == false,
        "An unsafe mixed comparison must leave history unknown."
    );
}

void check_slot_monitor() {
    const string program = R"m1t(protocol 772
state observations = 0
state waiting = false
state started = 0
state last = 0

on packet serverbound id 52 limit 6 when event.decodeStatus == "complete" and has(event.fields, "slotId")
    let slot = event.fields.slotId
    let now = integer(event.elapsedUs)
    observations = observations + 1
    if waiting and elapsed_ms(started, now) >= duration_ms("5s")
        show "timeout"
        waiting = false
    end
    if not waiting
        started = now
        waiting = true
    else
        if slot != last
            show {session: event.sessionId, previous: last, current: slot, count: observations}
            waiting = false
        end
    end
    last = slot
end
)m1t";

    PlayPacketEventSource source;
    SessionSnapshot session{7, ProtocolState::Play, 772, true, true};
    session.identity = source.identity();
    session.protocol_generation = 3;

    boost::asio::io_context context;
    ProgramRunner runner(context, {}, {}, {}, {}, [&](auto) { return session; });
    const auto started = runner.run(7, 772, program);
    require(runner.snapshot().active(), started);

    const auto observe = [&](unsigned slot, std::int64_t elapsed) {
        auto event = source.make_received_event({52, {std::byte{0}, static_cast<std::byte>(slot)}}, {772, ProtocolState::Play, PacketDirection::ClientToServer});
        event.protocol_generation = session.protocol_generation;
        event.elapsed_us = elapsed;
        runner.observer()(7, event);
    };

    observe(1, 0);
    observe(1, 1000);
    observe(2, 2000);
    observe(3, 3000);
    observe(4, 5003000);
    observe(5, 5004000);
    context.run_for(std::chrono::milliseconds(250));

    const auto result = runner.snapshot();
    require(result.phase == ProgramPhase::Completed && result.shown_values && result.shown_values->size() == 2, result.message);
    require(result.shown_values->begin()->second->value == "timeout", "The expired sample must start a fresh watch.");

    const auto& change = result.shown_values->rbegin()->second->value;
    require(
        change.at("session") == session.identity &&
        change.at("previous") == 4 &&
        change.at("current") == 5 &&
        change.at("count") == 6,
        "Expected the next distinct slot on the bound session. " + change.dump()
    );
}

}

int main() {
    using namespace m1tmc::test::programs;

    return m1tmc::test::run([] {
        check_signatures();
        check_numbers();
        check_statistics();
        check_text_and_collections();
        check_persistent_entity();
        check_binary();
        check_encoding_and_time();
        check_work_and_cancellation();
        check_region_observations();
        check_numeric_history();
        check_slot_monitor();

        return 0;
    });
}
