# SPDX-License-Identifier: MPL-2.0

import argparse
from dataclasses import dataclass
import gzip
import json
from pathlib import Path
import struct
import sys
import zlib


@dataclass(frozen=True)
class ProtocolLayout:
    word_counts: bool
    void_air: int
    cave_air: int
    fluid_count: bool = False
    direct_bits: int = 15
    registry_codec: bool = False
    sea_level: bool = True
    login_registry: bool = False
    inline_dimension: bool = False
    trust_edges: bool = False
    masked: str = ""
    numeric_dimension: bool = False
    legacy: bool = False
    block_entity_array: bool = True
    dimension_byte: bool = False
    arrays: str = ""
    reduced_debug: bool = True


FORMATS = {
    4: ProtocolLayout(False, 0, 0, masked="embedded", numeric_dimension=True, legacy=True, block_entity_array=False, dimension_byte=True, arrays="17", reduced_debug=False),
    5: ProtocolLayout(False, 0, 0, masked="embedded", numeric_dimension=True, legacy=True, block_entity_array=False, dimension_byte=True, arrays="17", reduced_debug=False),
    47: ProtocolLayout(False, 0, 0, masked="embedded", numeric_dimension=True, legacy=True, block_entity_array=False, dimension_byte=True, arrays="18"),
    107: ProtocolLayout(True, 0, 0, direct_bits=13, masked="embedded", numeric_dimension=True, legacy=True, block_entity_array=False, dimension_byte=True),
    108: ProtocolLayout(True, 0, 0, direct_bits=13, masked="embedded", numeric_dimension=True, legacy=True, block_entity_array=False),
    109: ProtocolLayout(True, 0, 0, direct_bits=13, masked="embedded", numeric_dimension=True, legacy=True, block_entity_array=False),
    110: ProtocolLayout(True, 0, 0, direct_bits=13, masked="embedded", numeric_dimension=True, legacy=True),
    210: ProtocolLayout(True, 0, 0, direct_bits=13, masked="embedded", numeric_dimension=True, legacy=True),
    315: ProtocolLayout(True, 0, 0, direct_bits=13, masked="embedded", numeric_dimension=True, legacy=True),
    316: ProtocolLayout(True, 0, 0, direct_bits=13, masked="embedded", numeric_dimension=True, legacy=True),
    335: ProtocolLayout(True, 0, 0, direct_bits=13, masked="embedded", numeric_dimension=True, legacy=True),
    338: ProtocolLayout(True, 0, 0, direct_bits=13, masked="embedded", numeric_dimension=True, legacy=True),
    340: ProtocolLayout(True, 0, 0, direct_bits=13, masked="embedded", numeric_dimension=True, legacy=True),
    393: ProtocolLayout(True, 8574, 8575, direct_bits=14, masked="embedded", numeric_dimension=True),
    401: ProtocolLayout(True, 8591, 8592, direct_bits=14, masked="embedded", numeric_dimension=True),
    404: ProtocolLayout(True, 8591, 8592, direct_bits=14, masked="embedded", numeric_dimension=True),
    477: ProtocolLayout(True, 9129, 9130, direct_bits=14, masked="2d", numeric_dimension=True),
    480: ProtocolLayout(True, 9129, 9130, direct_bits=14, masked="2d", numeric_dimension=True),
    485: ProtocolLayout(True, 9129, 9130, direct_bits=14, masked="2d", numeric_dimension=True),
    490: ProtocolLayout(True, 9129, 9130, direct_bits=14, masked="2d", numeric_dimension=True),
    498: ProtocolLayout(True, 9129, 9130, direct_bits=14, masked="2d", numeric_dimension=True),
    573: ProtocolLayout(True, 9129, 9130, direct_bits=14, masked="3d", numeric_dimension=True),
    575: ProtocolLayout(True, 9129, 9130, direct_bits=14, masked="3d", numeric_dimension=True),
    578: ProtocolLayout(True, 9129, 9130, direct_bits=14, masked="3d", numeric_dimension=True),
    735: ProtocolLayout(True, 9665, 9666, registry_codec=True, sea_level=False, login_registry=True, masked="fixed"),
    736: ProtocolLayout(True, 9665, 9666, registry_codec=True, sea_level=False, login_registry=True, masked="fixed"),
    751: ProtocolLayout(True, 9669, 9670, registry_codec=True, sea_level=False, login_registry=True, inline_dimension=True, masked="varint"),
    753: ProtocolLayout(True, 9669, 9670, registry_codec=True, sea_level=False, login_registry=True, inline_dimension=True, masked="varint"),
    754: ProtocolLayout(True, 9669, 9670, registry_codec=True, sea_level=False, login_registry=True, inline_dimension=True, masked="varint"),
    755: ProtocolLayout(True, 9915, 9916, registry_codec=True, sea_level=False, login_registry=True, inline_dimension=True, masked="bitset"),
    756: ProtocolLayout(True, 9915, 9916, registry_codec=True, sea_level=False, login_registry=True, inline_dimension=True, masked="bitset"),
    757: ProtocolLayout(True, 9915, 9916, registry_codec=True, sea_level=False, login_registry=True, inline_dimension=True, trust_edges=True),
    758: ProtocolLayout(True, 9915, 9916, registry_codec=True, sea_level=False, login_registry=True, inline_dimension=True, trust_edges=True),
    759: ProtocolLayout(True, 10546, 10547, registry_codec=True, sea_level=False, login_registry=True, trust_edges=True),
    760: ProtocolLayout(True, 10546, 10547, registry_codec=True, sea_level=False, login_registry=True, trust_edges=True),
    761: ProtocolLayout(True, 12330, 12331, registry_codec=True, sea_level=False, login_registry=True, trust_edges=True),
    762: ProtocolLayout(True, 12799, 12800, registry_codec=True, sea_level=False, login_registry=True, trust_edges=True),
    763: ProtocolLayout(True, 12817, 12818, registry_codec=True, sea_level=False, login_registry=True),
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
BLOCK_REPORT = json.loads(gzip.decompress((Path(__file__).parents[3] / "src/protocol/data/BlockStates.json.gz").read_bytes()))


def main():
    parser = argparse.ArgumentParser(description="Generate the synthetic world protocol fixtures.")
    parser.add_argument("protocols", nargs="*", type=int, help="Protocol IDs to generate; defaults to all supported fixture layouts.")
    parser.add_argument("--check", action="store_true", help="Compare generated JSON with existing fixtures without writing files.")
    parser.add_argument("--output-dir", type=Path, default=Path(__file__).parent, help="Fixture directory to write or check.")
    arguments = parser.parse_args()
    protocols = arguments.protocols or FORMATS

    for protocol in protocols:
        if protocol not in FORMATS:
            parser.error(f"Unsupported fixture protocol: {protocol}")

    if not arguments.check:
        arguments.output_dir.mkdir(parents=True, exist_ok=True)

    matches = True

    for protocol in protocols:
        fixture = make_fixture(protocol)
        encoded = json.dumps(fixture, separators=(",", ":")).encode()
        output = arguments.output_dir / f"{protocol}.json.gz"

        if arguments.check:
            try:
                existing = gzip.decompress(output.read_bytes())
            except (OSError, EOFError, zlib.error) as error:
                print(f"Cannot read {output}: {error}", file=sys.stderr)
                matches = False
                continue

            try:
                identical = fixture_contents(protocol, existing) == fixture_contents(protocol, encoded)
            except (ValueError, KeyError, TypeError, struct.error, zlib.error) as error:
                print(f"Invalid fixture {output}: {error}", file=sys.stderr)
                matches = False
                continue

            if not identical:
                print(f"Generated fixture differs: {output} (zlib {zlib.ZLIB_RUNTIME_VERSION})", file=sys.stderr)
                matches = False

            continue

        output.write_bytes(gzip.compress(encoded, compresslevel=9, mtime=0))
        print(protocol, len(bytes.fromhex(fixture["chunk"])), len(encoded), output.stat().st_size)

    if arguments.check and matches:
        print(f"All {len(protocols)} generated world fixtures match.")

    return 0 if matches else 1


def fixture_contents(protocol, encoded):
    if FORMATS[protocol].arrays != "17":
        return encoded

    document = json.loads(encoded)

    if json.dumps(document, separators=(",", ":")).encode() != encoded:
        raise ValueError("Fixture JSON must retain its canonical byte representation")

    for field in ("chunk", "chunk_nether", "partial", "partial_low", "unload", "unload_biomes", "bulk", "bulk_nether"):
        normalized, compressed_end, inflated_end = legacy_packet_contents(document[field], field.startswith("bulk"))

        if field == "bulk":
            expected_offsets = {
                "data": struct.calcsize(">iiBHHi"),
                "bulk_meta": compressed_end,
                "bulk_data": struct.calcsize(">HiB"),
            }

            if document["offsets"] != expected_offsets:
                raise ValueError("Legacy fixture offsets must identify the exact packet boundaries")

            document["offsets"]["bulk_meta"] = inflated_end

        document[field] = normalized

    return json.dumps(document, separators=(",", ":")).encode()


def legacy_packet_contents(encoded, bulk):
    packet = bytes.fromhex(encoded)

    if packet.hex() != encoded:
        raise ValueError("Legacy packet bytes must use canonical lowercase hexadecimal")

    header_size = struct.calcsize(">HiB" if bulk else ">iiBHHi")

    if len(packet) < header_size:
        raise ValueError("Legacy packet header is truncated")

    length_offset = 2 if bulk else header_size - 4
    compressed_size = struct.unpack_from(">i", packet, length_offset)[0]
    compressed_end = header_size + compressed_size

    if compressed_size < 0 or compressed_end > len(packet):
        raise ValueError("Legacy compressed length exceeds the packet boundary")

    metadata = packet[compressed_end:]
    metadata_size = struct.unpack_from(">H", packet)[0] * struct.calcsize(">iiHH") if bulk else 0

    if len(metadata) != metadata_size:
        raise ValueError("Legacy packet has truncated metadata or trailing bytes")

    decoder = zlib.decompressobj()
    inflated = decoder.decompress(packet[header_size:compressed_end])

    if not decoder.eof or decoder.unused_data or decoder.unconsumed_tail:
        raise ValueError("Legacy payload must contain exactly one complete zlib stream")

    normalized = packet[:length_offset] + struct.pack(">i", len(inflated)) + packet[length_offset + 4:header_size]
    normalized += inflated + metadata

    return normalized.hex(), compressed_end, header_size + len(inflated)


def make_fixture(protocol):
    layout = FORMATS[protocol]

    if layout.arrays:
        return make_array_fixture(protocol)

    offsets = {}
    chunk, non_air = chunk_packet(protocol, offsets=offsets)

    positions = [
        (0, -64, 0),
        (15, -49, 15),
        (3, -44, 8),
        (13, -28, 1),
        (2, -7, 9),
        (11, 7, 5),
        (0, 60, 0),
        (15, 65, 15),
        (2, 100, 3),
        (15, 319, 15),
    ]

    fixture = {
        "protocol": protocol,
        "provenance": "Independent full-column protocol fixture; generated, not live-captured",
        "layout_evidence": "https://github.com/MCCTeam/UMPK/blob/a1e743b48d526f5a7645b47ec48c10b65237edf9/src/Umpk.Protocol.Java/Wire/ChunkSectionLayout.cs",
        "packet_evidence": "Bundled release-specific schemas: 757-763 carry registries in Join Game and use named NBT; 757-758 send inline dimension NBT; 757-762 carry trust flags; 763 removes those flags.",
        "login": login_packet(protocol).hex(),
        "chunk": chunk.hex(),
        "non_air": non_air,
        "samples": [[x, y, z, sample(protocol, x, y, z)] for x, y, z in positions],
    }

    if protocol >= 773:
        fixture["packet_evidence"] = "Bundled release-specific PlayPacketSchema.json: map_chunk, login, SpawnInfo; 776+ adds onlineMode in Join Game; 777 changes known-pack offer to 0x0f"
    elif protocol >= 764:
        fixture["packet_evidence"] = "Bundled release-specific PlayPacketSchema.json: map_chunk and login/respawn. 764/765 use registry codec NBT and named dimensions; 766/767 omit seaLevel; 768+ include it."

    if not layout.numeric_dimension:
        fixture["registry"] = registry_packet(protocol).hex()

        if not layout.registry_codec:
            fixture["biomes"] = (text("minecraft:worldgen/biome") + varint(64) + b"".join(text(f"minecraft:fixture_biome_{index}") + b"\x00" for index in range(64))).hex()

    fixture["respawn_nether"] = respawn_packet(protocol, 1, "minecraft:the_nether").hex()
    fixture["respawn_overworld"] = respawn_packet(protocol, 0, "minecraft:overworld").hex()

    if layout.numeric_dimension:
        fixture["respawn_end"] = respawn_packet(protocol, 2, "minecraft:the_end").hex()

    if layout.login_registry and not layout.masked:
        minimum_y, height = (-32, 128) if layout.inline_dimension else (16, 80)
        fixture["variable_world"] = {
            "minimum_y": minimum_y,
            "height": height,
            "login": login_packet(protocol, minimum_y, height).hex(),
            "chunk": chunk_packet(protocol, minimum_y, height)[0].hex(),
        }

    if layout.masked:
        fixture["offsets"] = offsets

        reference_version = "1.17" if layout.masked == "bitset" else "1.16"
        fixture["layout_evidence"] = f"https://github.com/PrismarineJS/prismarine-chunk/blob/a08dc2c689005c9630335c289d5c34175916f21a/src/pc/{reference_version}/ChunkColumn.js"
        packet_version = {"fixed": "1_16", "varint": "1_16_2", "bitset": "1_17", "embedded": "1_13", "2d": "1_14", "3d": "1_15"}[layout.masked]
        fixture["packet_layout_evidence"] = f"https://github.com/ViaVersion/ViaVersion/blob/22ea5afea51b01ec3e1d3f6d94cdf173d3dd3947/api/src/main/java/com/viaversion/viaversion/api/type/types/chunk/ChunkType{packet_version}.java"
        positions = [
            (0, 0, 0),
            (11, 7, 5),
            (15, 17, 4),
            (13, 38, 7),
            (0, 60, 0),
            (15, 65, 15),
            (2, 100, 3),
            (15, 255, 15),
        ]
        fixture["samples"] = [[x, y, z, sample(protocol, x, y, z)] for x, y, z in positions]
        fixture["packet_evidence"] = "Bundled release schemas; PrismarineJS/prismarine-chunk a08dc2c689005c9630335c289d5c34175916f21a src/pc/1.16 and 1.17/ChunkColumn.js: masked ascending sections, padded packed longs, chunk-level biomes and separate lights. Synthetic, not captured."

        if layout.numeric_dimension:
            fixture["layout_evidence"] = "https://github.com/ViaVersion/ViaVersion/blob/22ea5afea51b01ec3e1d3f6d94cdf173d3dd3947/api/src/main/java/com/viaversion/viaversion/api/type/types/chunk/ChunkSectionType1_13.java"
            fixture["packet_evidence"] = "Synthetic packets, not captures. Pinned ViaVersion ChunkType1_13/1_14/1_15 verify chunk fields, section composition, full/partial masks, biome location and lighting; ChunkSectionType1_13 verifies spanning packing. Join Game and Respawn use bundled release-specific schemas, with numeric dimensions and fixed protocol bounds; no registry packets."

            positions = [
                (4, 0, 0),
                (5, 0, 0),
                (9, 0, 0),
                (15, 0, 0),
                (0, 0, 1),
                (12, 16, 0),
                (13, 16, 0),
                (9, 32, 0),
                (10, 32, 0),
                (13, 38, 7),
                (15, 255, 15),
            ]
            fixture["samples"] = [[x, y, z, sample(protocol, x, y, z)] for x, y, z in positions]

            if layout.legacy:
                packet_version = "1_9_3" if layout.block_entity_array else "1_9_1"
                fixture["layout_evidence"] = "https://github.com/ViaVersion/ViaVersion/blob/22ea5afea51b01ec3e1d3f6d94cdf173d3dd3947/api/src/main/java/com/viaversion/viaversion/api/type/types/chunk/ChunkSectionType1_9.java"
                fixture["packet_layout_evidence"] = f"https://github.com/ViaVersion/ViaVersion/blob/22ea5afea51b01ec3e1d3f6d94cdf173d3dd3947/api/src/main/java/com/viaversion/viaversion/api/type/types/chunk/ChunkType{packet_version}.java"
                fixture["packet_evidence"] = "Synthetic, not captured. Pinned ChunkSectionType1_9 verifies 13-bit numeric states, direct palette length and spanning longs. ChunkType1_9_1/1_9_3 verify byte biomes, embedded lights and block-entity array introduction. Bundled schemas verify the 1.9 Join Game byte dimension and subsequent i32 dimensions. Raw unknown state 8191 deliberately tests lossless numeric observation."

        if layout.masked != "bitset":
            fixture["partial"] = chunk_packet(protocol, partial=True)[0].hex()

        if layout.masked == "embedded":
            fixture["chunk_nether"] = chunk_packet(protocol, skylight=False)[0].hex()
            fixture["partial_nether"] = chunk_packet(protocol, partial=True, skylight=False)[0].hex()

        light = varint(3) + varint(5) + (b"" if layout.numeric_dimension else b"\x01")
        masks = (3, 2, 4, 4)

        if layout.masked == "bitset":
            light += b"".join(varint(1) + struct.pack(">Q", mask) for mask in masks)
        else:
            light += b"".join(varint(mask) for mask in masks)

        for count in (2, 1):
            if layout.masked == "bitset":
                light += varint(count)
            light += b"".join(varint(2048) + bytes([255]) * 2048 for _ in range(count))

        if layout.masked != "embedded":
            fixture["light"] = light.hex()

    return fixture


def make_array_fixture(protocol):
    layout = FORMATS[protocol]
    chunk, offset, raw = array_packet(protocol)
    bulk, metadata_offset, data_offset = array_bulk(protocol)

    return {
        "protocol": protocol,
        "provenance": "Synthetic array-format packets; not original captures or re-encoded published traffic.",
        "layout_evidence": "https://github.com/ViaVersion/ViaRewind/blob/d43109630369701c8d0e553f419031e522ae6400/common/src/main/java/com/viaversion/viarewind/api/type/chunk/ChunkType1_7_6.java" if layout.arrays == "17" else "https://github.com/ViaVersion/ViaVersion/blob/22ea5afea51b01ec3e1d3f6d94cdf173d3dd3947/api/src/main/java/com/viaversion/viaversion/api/type/types/chunk/ChunkSectionType1_8.java",
        "bulk_evidence": "https://github.com/ViaVersion/ViaRewind/blob/d43109630369701c8d0e553f419031e522ae6400/common/src/main/java/com/viaversion/viarewind/api/type/chunk/BulkChunkType1_7_6.java" if layout.arrays == "17" else "https://github.com/ViaVersion/ViaVersion/blob/22ea5afea51b01ec3e1d3f6d94cdf173d3dd3947/api/src/main/java/com/viaversion/viaversion/api/type/types/chunk/BulkChunkType1_8.java",
        "login": login_packet(protocol).hex(),
        "chunk": chunk.hex(),
        "chunk_nether": array_packet(protocol, skylight=False)[0].hex(),
        "partial": array_packet(protocol, mask=2, full=False, fill=17)[0].hex(),
        "partial_low": array_packet(protocol, mask=1, full=False, fill=16)[0].hex(),
        "unload": array_packet(protocol, mask=0, unload_bytes=b"")[0].hex(),
        "unload_biomes": array_packet(protocol, mask=0, unload_bytes=bytes([255]) * 256)[0].hex(),
        "bulk": bulk.hex(),
        "bulk_nether": array_bulk(protocol, False)[0].hex(),
        "respawn_overworld": respawn_packet(protocol, 0, "minecraft:overworld").hex(),
        "respawn_nether": respawn_packet(protocol, 1, "minecraft:the_nether").hex(),
        "respawn_end": respawn_packet(protocol, 2, "minecraft:the_end").hex(),
        "samples": [[x, y, z, sample(protocol, x, y, z)] for x, y, z in [(1, 0, 0), (3, 0, 0), (4, 0, 0), (5, 0, 0), (15, 15, 15), (0, 32, 0), (13, 38, 7)]],
        "offsets": {"data": offset, "bulk_meta": metadata_offset, "bulk_data": data_offset},
        "inflated_size": len(raw),
    }


def chunk_packet(protocol, minimum_y=-64, height=384, partial=False, offsets=None, skylight=True):
    layout = FORMATS[protocol]

    if layout.masked:
        minimum_y, height = 0, 256

    section_mask = (1 << 0) | (1 << 1) | (1 << 2) | (1 << 3) | (1 << 4) | (1 << 15)

    if partial:
        section_mask = 1 << 1

    sections = bytearray()
    non_air = 0
    section_offsets = []
    air_states = {0, layout.void_air, layout.cave_air}

    for base in range(minimum_y, minimum_y + height, 16):
        if layout.masked and not section_mask & (1 << (base // 16)):
            continue

        section_offsets.append(len(sections))
        values = [sample(protocol, x, y, z) for y in range(base, base + 16) for z in range(16) for x in range(16)]

        if partial:
            values = [17 if layout.legacy else 9] * 4096

        count = sum(value not in air_states for value in values)
        non_air += count

        if layout.masked != "embedded":
            sections += struct.pack(">h", count)

        if layout.fluid_count:
            sections += struct.pack(">h", sum(fluid_state(protocol, value) for value in values))

        palette = sorted(set(values))

        if len(palette) == 1 and not layout.masked:
            bits = 0
        else:
            bits = max(4, (len(palette) - 1).bit_length())

        if base == 0:
            bits = layout.direct_bits
            palette = None

        sections += container(values, bits, palette, layout.word_counts, layout.numeric_dimension, layout.legacy)

        if layout.masked == "embedded":
            sections += bytes([0x23]) * 2048

            if skylight:
                sections += bytes([0xef]) * 2048

        if layout.masked:
            continue

        if base > 64:
            biome_bits = 0
        else:
            biome_bits = 2 if base < 0 else 6

        biomes = [1] * 64 if biome_bits == 0 else [index % (4 if biome_bits == 2 else 60) for index in range(64)]
        biome_palette = [0, 1, 2, 3] if biome_bits == 2 else None
        sections += container(biomes, biome_bits, biome_palette, layout.word_counts)

    heights = [max(0, min(height, 61 + (x // 4 + z // 3) % 8 - minimum_y)) for z in range(16) for x in range(16)]
    height_data = packed(heights, height.bit_length(), layout.numeric_dimension)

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

    if layout.login_registry or layout.numeric_dimension:
        heightmap = named_root(heightmap)
        block_entity_data = named_root(block_entity_data)

    if layout.masked == "embedded":
        heightmap = b""

    if layout.masked:
        block_entity = named_root(compound([
            named(8, "id", nbt_string("Chest" if layout.legacy and protocol < 315 else "minecraft:chest")),
            named(3, "x", struct.pack(">i", -46)),
            named(3, "y", struct.pack(">i", 63)),
            named(3, "z", struct.pack(">i", 83)),
            named(9, "Items", b"\x0a\x00\x00\x00\x00"),
        ]))

        header = struct.pack(">ii", -3, 5)

        if layout.masked == "bitset":
            header += varint(1) + struct.pack(">Q", section_mask)
        else:
            header += bytes([not partial])

            if layout.masked == "fixed":
                header += b"\x01"
            header += varint(section_mask)

        biomes = b""

        if not partial:
            biome_maximum = (167 if layout.masked == "embedded" else 169) if layout.numeric_dimension else 173

            ids = [1, biome_maximum] * (128 if layout.masked in {"embedded", "2d"} else 512)

            if layout.legacy:
                biomes = bytes(ids)
            elif layout.masked in {"fixed", "embedded", "2d", "3d"}:
                biomes = b"".join(struct.pack(">i", value) for value in ids)
            else:
                biomes = varint(1024) + b"".join(varint(value) for value in ids)

        section_bytes = len(sections)

        if layout.masked in {"embedded", "2d"}:
            sections += biomes
            biomes = b""

        prefix = header + heightmap + biomes + varint(len(sections))

        if offsets is not None:
            offsets["biomes"] = len(prefix) + section_bytes if layout.masked in {"embedded", "2d"} else len(header) + len(heightmap)
            offsets["heightmap"] = len(header)
            offsets["sections"] = [len(prefix) + position for position in section_offsets]
            if layout.block_entity_array:
                offsets["block_entity"] = len(prefix) + len(sections) + 1

        return prefix + sections + (varint(1) + block_entity if layout.block_entity_array else b""), non_air

    block_entity = b"\x23" + struct.pack(">h", max(minimum_y, min(minimum_y + height - 1, 63))) + varint(1) + block_entity_data

    light_sections = height // 16 + 2
    mask = (1 << light_sections) - 1

    if protocol >= 777:
        byte_count = (light_sections + 7) // 8
        encoded_mask = varint(byte_count) + mask.to_bytes(byte_count, "little")
    else:
        encoded_mask = varint(1) + struct.pack(">Q", mask)

    light = encoded_mask + b"\x00\x00" + encoded_mask

    sky_light = b"".join(varint(2048) + bytes([255 if index > 6 else 0]) * 2048 for index in range(light_sections))
    light += varint(light_sections) + sky_light + b"\x00"

    chunk = struct.pack(">ii", -3, 5) + heightmap + varint(len(sections)) + sections
    chunk += varint(1) + block_entity + (b"\x01" if layout.trust_edges else b"") + light

    return chunk, non_air


def array_packet(protocol, mask=5, full=True, skylight=True, fill=None, x=-3, z=5, unload_bytes=None):
    layout = FORMATS[protocol]
    raw, additional = array_data(protocol, mask, full, skylight, fill)

    if unload_bytes is not None:
        raw = unload_bytes

    header = struct.pack(">iiBH", x, z, full, mask)

    if layout.arrays == "17":
        header += struct.pack(">H", additional)
        data = zlib.compress(raw)
        header += struct.pack(">i", len(data))
    else:
        data = raw
        header += varint(len(data))

    return header + data, len(header), raw


def array_bulk(protocol, skylight=True):
    layout = FORMATS[protocol]
    entries = [(-3, 5, 5, None), (7, -9, 0x8000, (35 << 4) | 14), (-1, -1, 0, 0)]
    data = bytearray()
    metadata = bytearray()

    for x, z, mask, fill in entries:
        raw, additional = array_data(protocol, mask, skylight=skylight, fill=fill)
        data += raw
        metadata += struct.pack(">iiH", x, z, mask)

        if layout.arrays == "17":
            metadata += struct.pack(">H", additional)

    if layout.arrays == "17":
        compressed = zlib.compress(data)

        header = struct.pack(">HiB", len(entries), len(compressed), skylight)
        return header + compressed + metadata, len(header) + len(compressed), len(header)

    header = bytes([skylight]) + varint(len(entries))

    return header + metadata + data, len(header), len(header) + len(metadata)


def array_data(protocol, mask, full=True, skylight=True, fill=None):
    layout = FORMATS[protocol]
    sections = []

    for section in range(16):
        if mask & (1 << section):
            values = [sample(protocol, x, y, z) if fill is None else fill for y in range(section * 16, section * 16 + 16) for z in range(16) for x in range(16)]
            sections.append((section, values))

    additional = 0

    if layout.arrays == "17":
        output = b"".join(bytes((value >> 4) & 255 for value in values) for _, values in sections)
        output += b"".join(bytes((values[index] & 15) | ((values[index + 1] & 15) << 4) for index in range(0, 4096, 2)) for _, values in sections)
    else:
        output = b"".join(struct.pack("<4096H", *values) for _, values in sections)

    output += bytes([0x23]) * (len(sections) * 2048)

    if skylight:
        output += bytes([0xef]) * (len(sections) * 2048)

    if layout.arrays == "17":
        for section, values in sections:
            if any(value >> 12 for value in values):
                additional |= 1 << section
                output += bytes((values[index] >> 12) | ((values[index + 1] >> 12) << 4) for index in range(0, 4096, 2))

    if full:
        output += bytes([1, 132]) * 128

    return output, additional


def login_packet(protocol, minimum_y=-64, height=384):
    worlds = ["minecraft:overworld", "minecraft:the_nether", "minecraft:the_end"]
    layout = FORMATS[protocol]

    if layout.numeric_dimension:
        result = struct.pack(">i", 42) + b"\x00" + struct.pack(">b" if layout.dimension_byte else ">i", 0)

        if layout.masked == "embedded":
            result += b"\x02"
        if layout.masked == "3d":
            result += struct.pack(">q", 123456789)
        result += b"\x14" + text("default")

        if layout.masked != "embedded":
            result += varint(10)

        return result + (b"\x00" if layout.reduced_debug else b"") + (b"\x01" if layout.masked == "3d" else b"")

    if layout.login_registry:
        result = struct.pack(">i", 42) + (b"\x00\xff" if layout.masked == "fixed" else b"\x00\x00\xff") + varint(len(worlds))
        result += b"".join(text(name) for name in worlds)
        result += registry_packet(protocol, minimum_y, height) + historical_spawn(protocol, worlds[0], minimum_y, height) + text(worlds[0])
        result += struct.pack(">q", 123456789) + (b"\x14" if layout.masked == "fixed" else varint(20)) + varint(10)
        if not layout.masked:
            result += varint(10)
        result += b"\x00\x01\x00\x00"

        if not layout.inline_dimension and not layout.masked:
            result += b"\x00"

        if protocol == 763:
            result += varint(0)

        return result

    spawn = spawn_info(protocol, 0, worlds[0])
    login = struct.pack(">i", 42) + b"\x00" + varint(len(worlds))
    login += b"".join(text(name) for name in worlds)
    login += varint(20) + varint(10) + varint(10) + b"\x00\x01\x00" + spawn

    if not layout.registry_codec:
        login += b"\x00"

    return login + (b"\x00" if protocol >= 776 else b"")


def respawn_packet(protocol, index, name, minimum_y=-64, height=384):
    layout = FORMATS[protocol]

    if layout.numeric_dimension:
        dimension_id = {"minecraft:overworld": 0, "minecraft:the_nether": -1, "minecraft:the_end": 1}[name]
        result = struct.pack(">i", dimension_id)

        if layout.masked == "embedded":
            result += b"\x02"
        if layout.masked == "3d":
            result += struct.pack(">q", 123456789)

        return result + b"\x00" + text("default")

    if not layout.login_registry:
        return spawn_info(protocol, index, name) + b"\x00"

    result = historical_spawn(protocol, name, minimum_y, height) + text(name) + struct.pack(">q", 123456789)
    result += b"\x00\xff\x00\x00\x00"

    if not layout.inline_dimension and not layout.masked:
        result += b"\x00"

    if protocol == 763:
        result += varint(0)

    return result


def registry_packet(protocol, minimum_y=-64, height=384):
    layout = FORMATS[protocol]

    if layout.masked:
        minimum_y, height = 0, 256

    registry = text("minecraft:dimension_type") + varint(3)

    dimensions = [
        ("minecraft:overworld", dimension(minimum_y, height, bounds=layout.masked not in {"fixed", "varint"})),
        ("minecraft:the_nether", dimension(0, 256, True, bounds=layout.masked not in {"fixed", "varint"})),
        ("minecraft:the_end", dimension(0, 256, bounds=layout.masked not in {"fixed", "varint"})),
    ]

    if layout.masked == "fixed":
        entries = [named(8, "name", nbt_string(name)) + data[1:] for name, data in dimensions]
        return named_root(compound([named(9, "dimension", b"\x0a" + struct.pack(">i", len(entries)) + b"".join(entries))]))

    if layout.registry_codec:
        biomes = [(f"minecraft:fixture_biome_{index}", compound([])) for index in range(64)]

        if layout.masked:
            biomes = [(f"minecraft:fixture_biome_{index}", compound([]), index) for index in (0, 1, 173)]
        result = compound([codec_registry("minecraft:dimension_type", dimensions), codec_registry("minecraft:worldgen/biome", biomes)])
        return named_root(result) if layout.login_registry else result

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


def historical_spawn(protocol, name, minimum_y=-64, height=384):
    layout = FORMATS[protocol]

    if layout.masked:
        minimum_y, height = 0, 256

    if layout.inline_dimension:
        bounds = (0, 256) if name != "minecraft:overworld" else (minimum_y, height)
        return named_root(dimension(*bounds, name == "minecraft:the_nether", bounds=layout.masked != "varint"))

    return text(name)


def codec_registry(name, entries):
    values = []

    for index, entry in enumerate(entries):
        key, data = entry[:2]
        if len(entry) == 3:
            index = entry[2]

        values.append(compound([
            named(8, "name", nbt_string(key)),
            named(3, "id", struct.pack(">i", index)),
            named(10, "element", data[1:]),
        ])[1:])

    return named(10, name, compound([
        named(8, "type", nbt_string(name)),
        named(9, "value", b"\x0a" + struct.pack(">i", len(values)) + b"".join(values)),
    ])[1:])


def sample(protocol, x, y, z):
    layout = FORMATS[protocol]

    if layout.arrays and y < 16:
        return [0, 17, 18, (53 << 4) | 3, 65535, (0xabc << 4) | 5][(x + z * 3 + y) % 6]

    if layout.legacy:
        if y < 16:
            return [0, 17, 18, (53 << 4) | ((x + y + z) % 8), 8191][(x + z * 3 + y) % 5]

        if y < 32:
            index = (x + z * 3 + y) % 17
            if index == 0:
                return 16
            if index == 1:
                return 17
            return (35 << 4) + index - 2

        if y < 48:
            return (1 + (x + z * 9 + y * 13) % 65) << 4

        surface = 60 + (x // 4 + z // 3) % 8

        if y > surface:
            return 0

        if y == surface:
            return 32

        return 48 if y > surface - 3 else 16

    cave_air = layout.cave_air

    if layout.masked:
        if y < 16:
            start = 5001 if layout.numeric_dimension else 12001
            return [0, cave_air, start + (x * 71 + z * 29 + y * 17) % 3000][(x + z + y) % 3]

        if y < 32:
            return (x * 7 + z * 3 + y) % 17

        if y < 48:
            return (x + z * 9 + y * 13) % (65 if layout.numeric_dimension else 129)

    if y < -48:
        return 1

    if y < -32:
        return [1, 9, 10, 0][(x + z * 3 + y) % 4]

    if y < -16:
        return (x * 7 + z * 3 + y) % 17

    if y < 0:
        return (x + z * 9 + y * 13) % 129

    if y < 16:
        start = 35000 if protocol == 777 else 12001
        count = 700 if protocol == 777 else 6000
        states = [0, cave_air, start + (x * 71 + z * 29 + y * 17) % count]
        return states[(x + z + y) % 3]

    surface = 60 + (x // 4 + z // 3) % 8

    if y > surface:
        return 0

    if y == surface:
        return 9

    return 10 if y > surface - 3 else 1


def fluid_state(protocol, state):
    report = next(item for item in BLOCK_REPORT["releases"] if item["protocol"] == protocol)
    name, properties = BLOCK_REPORT["tables"][report["table"]][state]

    return name in {
        "minecraft:water",
        "minecraft:lava",
        "minecraft:bubble_column",
        "minecraft:kelp",
        "minecraft:kelp_plant",
        "minecraft:seagrass",
        "minecraft:tall_seagrass",
    } or properties.get("waterlogged") == "true"


def dimension(minimum_y, height, nether=False, bounds=True):
    fields = [
        named(3, "min_y", struct.pack(">i", minimum_y)),
        named(3, "height", struct.pack(">i", height)),
        named(3, "logical_height", struct.pack(">i", 128 if nether else height)),
        named(6, "coordinate_scale", struct.pack(">d", 8.0 if nether else 1.0)),
        named(5, "ambient_light", struct.pack(">f", 0.1 if nether else 0.0)),
    ]

    if not bounds:
        fields = fields[2:]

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


def container(values, bits, palette, word_counts, spanning=False, legacy=False):
    output = bytes([bits])

    if bits == 0:
        return output + varint(values[0]) + (b"\x00" if word_counts else b"")

    if palette:
        output += varint(len(palette)) + b"".join(varint(value) for value in palette)
        lookup = {value: index for index, value in enumerate(palette)}
        indices = [lookup[value] for value in values]
    else:
        indices = values
        if legacy:
            output += varint(0)

    data = packed(indices, bits, spanning)

    return output + (varint(len(data) // 8) if word_counts else b"") + data


def packed(values, bits, spanning=False):
    if spanning:
        words = [0] * ((len(values) * bits + 63) // 64)

        for index, value in enumerate(values):
            word, shift = divmod(index * bits, 64)
            words[word] |= (value << shift) & ((1 << 64) - 1)

            if shift + bits > 64:
                words[word + 1] |= value >> (64 - shift)

        return b"".join(struct.pack(">Q", word) for word in words)

    output = bytearray()
    per_word = 64 // bits

    for offset in range(0, len(values), per_word):
        word = 0
        for shift, value in enumerate(values[offset : offset + per_word]):
            word |= value << (shift * bits)

        output += struct.pack(">Q", word)

    return bytes(output)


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


def named_root(value):
    return value[:1] + b"\x00\x00" + value[1:]


def nbt_string(value):
    return struct.pack(">H", len(value)) + value.encode()


if __name__ == "__main__":
    sys.exit(main())
