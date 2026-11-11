# SPDX-License-Identifier: MPL-2.0

from dataclasses import dataclass
import gzip
import json
from pathlib import Path
import struct


@dataclass(frozen=True)
class ProtocolLayout:
    word_counts: bool
    void_air: int
    cave_air: int
    fluid_count: bool = False
    direct_bits: int = 15
    registry_codec: bool = False
    sea_level: bool = True


FORMATS = {
    764: ProtocolLayout(True, 12958, 12959, registry_codec=True, sea_level=False),
    765: ProtocolLayout(True, 12958, 12959, registry_codec=True, sea_level=False),
    766: ProtocolLayout(True, 12958, 12959, sea_level=False),
    767: ProtocolLayout(True, 12958, 12959, sea_level=False),
    768: ProtocolLayout(True, 13427, 13428),
    769: ProtocolLayout(True, 13971, 13972),
    770: ProtocolLayout(False, 13981, 13982),
    771: ProtocolLayout(False, 14013, 14014),
    772: ProtocolLayout(False, 14013, 14014),
    773: ProtocolLayout(False, 15090, 15091),
    774: ProtocolLayout(False, 15090, 15091),
    775: ProtocolLayout(False, 15292, 15293, True),
    776: ProtocolLayout(False, 15292, 15293, True),
    777: ProtocolLayout(False, 18649, 18650, True, 16),
}
LIGHT_SECTION_COUNT = 26
BLOCK_REPORT = json.loads(gzip.decompress((Path(__file__).parents[3] / "src/protocol/data/BlockStates.json.gz").read_bytes()))


def fluid_state(protocol, state):
    report = next(item for item in BLOCK_REPORT["releases"] if item["protocol"] == protocol)
    name, properties = BLOCK_REPORT["tables"][report["table"]][state]
    return name in {"minecraft:water", "minecraft:lava", "minecraft:bubble_column", "minecraft:kelp", "minecraft:kelp_plant", "minecraft:seagrass", "minecraft:tall_seagrass"} or properties.get("waterlogged") == "true"



def varint(value):
    result = bytearray()
    while value > 127:
        result.append((value & 127) | 128)
        value >>= 7
    result.append(value)
    return bytes(result)


def text(value):
    encoded = value.encode()
    return varint(len(encoded)) + encoded


def named(kind, name, value):
    encoded = name.encode()
    return bytes([kind]) + struct.pack(">H", len(encoded)) + encoded + value


def compound(fields):
    return b"\x0a" + b"".join(fields) + b"\x00"


def nbt_string(value):
    return struct.pack(">H", len(value)) + value.encode()


def dimension(minimum_y, height, nether=False):
    fields = [
        named(3, "min_y", struct.pack(">i", minimum_y)),
        named(3, "height", struct.pack(">i", height)),
        named(3, "logical_height", struct.pack(">i", 128 if nether else height)),
        named(6, "coordinate_scale", struct.pack(">d", 8.0 if nether else 1.0)),
        named(5, "ambient_light", struct.pack(">f", 0.1 if nether else 0.0)),
    ]
    flags = {
        "has_skylight": not nether,
        "has_ceiling": nether,
        "ultrawarm": nether,
        "natural": not nether,
        "bed_works": not nether,
        "respawn_anchor_works": nether,
        "piglin_safe": nether,
        "has_raids": not nether,
    }
    for key, value in flags.items():
        fields.append(named(1, key, bytes([value])))
    effects = "minecraft:the_nether" if nether else "minecraft:overworld"
    infiniburn = "#minecraft:infiniburn_nether" if nether else "#minecraft:infiniburn_overworld"
    fields.append(named(8, "effects", nbt_string(effects)))
    fields.append(named(8, "infiniburn", nbt_string(infiniburn)))
    fields.append(named(3, "monster_spawn_block_light_limit", struct.pack(">i", 15 if nether else 0)))
    fields.append(named(3, "monster_spawn_light_level", struct.pack(">i", 7)))
    return compound(fields)


def packed(values, bits):
    output = bytearray()
    per_word = 64 // bits
    for offset in range(0, len(values), per_word):
        word = 0
        for shift, value in enumerate(values[offset : offset + per_word]):
            word |= value << (shift * bits)
        output += struct.pack(">Q", word)
    return bytes(output)


def container(values, bits, palette, word_counts):
    output = bytes([bits])
    if bits == 0:
        return output + varint(values[0]) + (b"\x00" if word_counts else b"")
    if palette:
        output += varint(len(palette)) + b"".join(varint(value) for value in palette)
        lookup = {value: index for index, value in enumerate(palette)}
        indices = [lookup[value] for value in values]
    else:
        indices = values
    data = packed(indices, bits)
    return output + (varint(len(data) // 8) if word_counts else b"") + data


def sample(protocol, x, y, z):
    cave_air = FORMATS[protocol].cave_air
    if y < -48:
        return 1
    if y < -32:
        return [1, 9, 10, 0][(x + z * 3 + y) % 4]
    if y < -16:
        return (x * 7 + z * 3 + y) % 17
    if y < 0:
        return (x + z * 9 + y * 13) % 129
    if y < 16:
        return [0, cave_air, (35000 if protocol == 777 else 12001) + (x * 71 + z * 29 + y * 17) % (700 if protocol == 777 else 6000)][(x + z + y) % 3]
    surface = 60 + (x // 4 + z // 3) % 8
    if y > surface:
        return 0
    if y == surface:
        return 9
    return 10 if y > surface - 3 else 1


def chunk_packet(protocol):
    layout = FORMATS[protocol]
    sections = bytearray()
    non_air = 0
    air_states = {0, layout.void_air, layout.cave_air}
    for base in range(-64, 320, 16):
        values = [sample(protocol, x, y, z) for y in range(base, base + 16) for z in range(16) for x in range(16)]
        count = sum(value not in air_states for value in values)
        non_air += count
        sections += struct.pack(">h", count)
        if layout.fluid_count:
            sections += struct.pack(">h", sum(fluid_state(protocol, value) for value in values))
        palette = sorted(set(values))
        bits = 0 if len(palette) == 1 else max(4, (len(palette) - 1).bit_length())
        if base == 0:
            bits = layout.direct_bits
            palette = None
        sections += container(values, bits, palette, layout.word_counts)
        if base > 64:
            biome_bits = 0
        else:
            biome_bits = 2 if base < 0 else 6
        biomes = [1] * 64 if biome_bits == 0 else [index % (4 if biome_bits == 2 else 60) for index in range(64)]
        biome_palette = [0, 1, 2, 3] if biome_bits == 2 else None
        sections += container(biomes, biome_bits, biome_palette, layout.word_counts)
    heights = [61 + (x // 4 + z // 3) % 8 + 64 for z in range(16) for x in range(16)]
    height_data = packed(heights, 9)
    if layout.word_counts:
        heightmap = compound([
            named(12, key, struct.pack(">i", len(height_data) // 8) + height_data)
            for key in ["MOTION_BLOCKING", "WORLD_SURFACE"]
        ])
    else:
        heightmap = varint(2) + b"".join(varint(kind) + varint(len(height_data) // 8) + height_data for kind in [1, 4])
    block_entity_data = compound([
        named(8, "id", nbt_string("minecraft:chest")),
        named(9, "Items", b"\x0a\x00\x00\x00\x00"),
    ])
    block_entity = b"\x23" + struct.pack(">h", 63) + varint(1) + block_entity_data
    mask = (1 << LIGHT_SECTION_COUNT) - 1
    light = varint(1) + struct.pack(">Q", mask) + b"\x00\x00" + varint(1) + struct.pack(">Q", mask)
    sky_light = b"".join(varint(2048) + bytes([255 if index > 6 else 0]) * 2048 for index in range(LIGHT_SECTION_COUNT))
    light += varint(LIGHT_SECTION_COUNT) + sky_light + b"\x00"
    chunk = struct.pack(">ii", -3, 5) + heightmap + varint(len(sections)) + sections + varint(1) + block_entity + light
    return chunk, non_air


def codec_registry(name, entries):
    values = []
    for index, (key, data) in enumerate(entries):
        values.append(compound([
            named(8, "name", nbt_string(key)),
            named(3, "id", struct.pack(">i", index)),
            named(10, "element", data[1:]),
        ])[1:])
    return named(10, name, compound([
        named(8, "type", nbt_string(name)),
        named(9, "value", b"\x0a" + struct.pack(">i", len(values)) + b"".join(values)),
    ])[1:])


def registry_packet(protocol):
    registry = text("minecraft:dimension_type") + varint(3)
    dimensions = [
        ("minecraft:overworld", dimension(-64, 384)),
        ("minecraft:the_nether", dimension(0, 256, True)),
        ("minecraft:the_end", dimension(0, 256)),
    ]
    if FORMATS[protocol].registry_codec:
        biomes = [(f"minecraft:fixture_biome_{index}", compound([])) for index in range(64)]
        return compound([codec_registry("minecraft:dimension_type", dimensions), codec_registry("minecraft:worldgen/biome", biomes)])
    for name, data in dimensions:
        registry += text(name) + b"\x01" + data
    return registry


def spawn_info(protocol, index, name):
    layout = FORMATS[protocol]
    spawn = (text(name) if layout.registry_codec else varint(index)) + text(name)
    spawn += struct.pack(">q", 123456789) + b"\x00\xff\x00\x00\x00" + varint(0)
    if layout.sea_level:
        spawn += varint(63)
    return spawn


def login_packet(protocol):
    worlds = ["minecraft:overworld", "minecraft:the_nether", "minecraft:the_end"]
    layout = FORMATS[protocol]
    spawn = spawn_info(protocol, 0, worlds[0])
    login = struct.pack(">i", 42) + b"\x00" + varint(len(worlds))
    login += b"".join(text(name) for name in worlds)
    login += varint(20) + varint(10) + varint(10) + b"\x00\x01\x00" + spawn
    if not layout.registry_codec:
        login += b"\x00"
    return login + (b"\x00" if protocol >= 776 else b"")


def make_fixture(protocol):
    chunk, non_air = chunk_packet(protocol)
    positions = [
        (0, -64, 0), (15, -49, 15), (3, -44, 8), (13, -28, 1), (2, -7, 9),
        (11, 7, 5), (0, 60, 0), (15, 65, 15), (2, 100, 3), (15, 319, 15),
    ]
    fixture = {
        "protocol": protocol,
        "provenance": "Independent full-column protocol fixture; generated, not live-captured",
        "layout_evidence": "https://github.com/MCCTeam/UMPK/blob/a1e743b48d526f5a7645b47ec48c10b65237edf9/src/Umpk.Protocol.Java/Wire/ChunkSectionLayout.cs",
        "packet_evidence": "Bundled release-specific PlayPacketSchema.json: map_chunk and login/respawn. 764/765 use registry codec NBT and named dimensions; 766/767 omit seaLevel; 768+ include it.",
        "registry": registry_packet(protocol).hex(),
        "biomes": (text("minecraft:worldgen/biome") + varint(64) + b"".join(text(f"minecraft:fixture_biome_{index}") + b"\x00" for index in range(64))).hex(),
        "login": login_packet(protocol).hex(),
        "chunk": chunk.hex(),
        "non_air": non_air,
        "samples": [[x, y, z, sample(protocol, x, y, z)] for x, y, z in positions],
    }
    if FORMATS[protocol].registry_codec:
        del fixture["biomes"]
    fixture["respawn_nether"] = (spawn_info(protocol, 1, "minecraft:the_nether") + b"\x00").hex()
    fixture["respawn_overworld"] = (spawn_info(protocol, 0, "minecraft:overworld") + b"\x00").hex()
    encoded = json.dumps(fixture, separators=(",", ":")).encode()
    output = Path(__file__).parent / f"{protocol}.json.gz"
    output.write_bytes(gzip.compress(encoded, mtime=0))
    print(protocol, len(chunk), len(encoded), output.stat().st_size)


def main():
    import sys
    for protocol in (map(int, sys.argv[1:]) if len(sys.argv) > 1 else FORMATS):
        make_fixture(protocol)


if __name__ == "__main__":
    main()
