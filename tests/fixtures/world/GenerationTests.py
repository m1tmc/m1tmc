# SPDX-License-Identifier: MPL-2.0

import copy
import gzip
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

sys.dont_write_bytecode = True

import generate


class GenerationTests(unittest.TestCase):
    def setUp(self):
        self.fixtures = {
            protocol: json.loads(gzip.decompress((Path(__file__).parent / f"{protocol}.json.gz").read_bytes()))
            for protocol in (4, 5)
        }

    def test_alternative_compression(self):
        compress = zlib.compress

        for protocol, reference in self.fixtures.items():
            for level in (0, 1, 9):
                with self.subTest(protocol=protocol, level=level):
                    with patch.object(generate.zlib, "compress", side_effect=lambda data: compress(data, level)):
                        alternative = generate.make_fixture(protocol)

                    if level == 0:
                        self.assertNotEqual(encode(reference), encode(alternative))

                    self.assertEqual(contents(reference), contents(alternative))

    def test_changed_packet_contents(self):
        for reference in self.fixtures.values():
            for field in packet_fields():
                with self.subTest(protocol=reference["protocol"], field=field):
                    changed = copy.deepcopy(reference)
                    packet = bytes.fromhex(changed[field])
                    start, end = stream_bounds(packet, field)
                    inflated = bytearray(zlib.decompress(packet[start:end]))

                    if inflated:
                        inflated[0] ^= 1
                    else:
                        inflated.append(0)

                    replace_stream(changed, field, zlib.compress(inflated))

                    self.assertNotEqual(contents(reference), contents(changed))

                    changed = copy.deepcopy(reference)
                    packet = bytearray.fromhex(changed[field])
                    packet[6 if field.startswith("bulk") else 0] ^= 1
                    changed[field] = packet.hex()

                    self.assertNotEqual(contents(reference), contents(changed))

    def test_invalid_streams(self):
        for reference in self.fixtures.values():
            for field in packet_fields():
                packet = bytes.fromhex(reference[field])
                start, end = stream_bounds(packet, field)
                stream = packet[start:end]
                corrupt = bytearray(stream)
                corrupt[-1] ^= 1

                for payload in (stream[:-1], stream + b"\x00", stream + stream, bytes(corrupt)):
                    with self.subTest(protocol=reference["protocol"], field=field, payload_size=len(payload)):
                        changed = copy.deepcopy(reference)
                        replace_stream(changed, field, payload)

                        with self.assertRaises((ValueError, zlib.error)):
                            contents(changed)

    def test_invalid_lengths_and_metadata(self):
        for reference in self.fixtures.values():
            for field in packet_fields():
                packet = bytes.fromhex(reference[field])
                start, end = stream_bounds(packet, field)
                length_offset = 2 if field.startswith("bulk") else 13

                for size in (-1, end - start - 1, end - start + 1):
                    with self.subTest(protocol=reference["protocol"], field=field, size=size):
                        changed = copy.deepcopy(reference)
                        changed[field] = (packet[:length_offset] + struct.pack(">i", size) + packet[length_offset + 4:]).hex()

                        with self.assertRaises(ValueError):
                            contents(changed)

                for malformed in (packet[:start - 1], packet + b"\x00", packet[:-1]):
                    changed = copy.deepcopy(reference)
                    changed[field] = malformed.hex()

                    with self.assertRaises(ValueError):
                        contents(changed)

            changed = copy.deepcopy(reference)
            packet = bytearray.fromhex(changed["bulk"])
            packet[-1] ^= 1
            changed["bulk"] = packet.hex()

            self.assertNotEqual(contents(reference), contents(changed))

    def test_offsets_and_outer_document(self):
        for reference in self.fixtures.values():
            for offset in reference["offsets"]:
                changed = copy.deepcopy(reference)
                changed["offsets"][offset] += 1

                with self.assertRaises(ValueError):
                    contents(changed)

            for field in ("provenance", "login", "samples", "inflated_size"):
                changed = copy.deepcopy(reference)
                changed[field] = "changed"

                self.assertNotEqual(contents(reference), contents(changed))

            with self.assertRaises(ValueError):
                generate.fixture_contents(reference["protocol"], encode(reference) + b" ")

            with self.assertRaises(ValueError):
                generate.fixture_contents(reference["protocol"], b'{"protocol":4,' + encode(reference)[1:])

    def test_other_protocols_remain_byte_exact(self):
        for protocol in generate.FORMATS:
            if protocol in self.fixtures:
                continue

            encoded = gzip.decompress((Path(__file__).parent / f"{protocol}.json.gz").read_bytes())

            self.assertEqual(generate.fixture_contents(protocol, encoded), encoded)
            self.assertNotEqual(generate.fixture_contents(protocol, encoded + b" "), encoded)

    def test_command_line_check(self):
        compress = zlib.compress

        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)

            for protocol in self.fixtures:
                with patch.object(generate.zlib, "compress", side_effect=lambda data: compress(data, 0)):
                    alternative = generate.make_fixture(protocol)

                (directory / f"{protocol}.json.gz").write_bytes(gzip.compress(encode(alternative)))

            command = [sys.executable, str(Path(generate.__file__)), "--check", "--output-dir", str(directory), "4", "5"]
            accepted = subprocess.run(command, capture_output=True, text=True)

            self.assertEqual(accepted.returncode, 0, accepted.stdout + accepted.stderr)

            changed = copy.deepcopy(self.fixtures[4])
            changed["samples"][0][-1] += 1
            (directory / "4.json.gz").write_bytes(gzip.compress(encode(changed)))
            rejected = subprocess.run(command, capture_output=True, text=True)

            self.assertEqual(rejected.returncode, 1, rejected.stdout + rejected.stderr)
            self.assertIn("4.json.gz", rejected.stderr)


def encode(document):
    return json.dumps(document, separators=(",", ":")).encode()


def contents(document):
    return generate.fixture_contents(document["protocol"], encode(document))


def packet_fields():
    return ("chunk", "chunk_nether", "partial", "partial_low", "unload", "unload_biomes", "bulk", "bulk_nether")


def stream_bounds(packet, field):
    start = 7 if field.startswith("bulk") else 17
    length_offset = 2 if field.startswith("bulk") else 13
    size = struct.unpack_from(">i", packet, length_offset)[0]

    return start, start + size


def replace_stream(document, field, stream):
    packet = bytes.fromhex(document[field])
    start, end = stream_bounds(packet, field)
    length_offset = 2 if field.startswith("bulk") else 13
    document[field] = (packet[:length_offset] + struct.pack(">i", len(stream)) + packet[length_offset + 4:start] + stream + packet[end:]).hex()

    if field == "bulk":
        document["offsets"]["bulk_meta"] = start + len(stream)


if __name__ == "__main__":
    unittest.main()
