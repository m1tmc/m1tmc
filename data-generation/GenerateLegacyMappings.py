# SPDX-License-Identifier: MPL-2.0

import argparse
import hashlib
import json
from pathlib import Path
import zipfile


def read_tiny(path):
    with zipfile.ZipFile(path) as archive:
        lines = archive.read("mappings/mappings.tiny").decode().splitlines()
    classes = {}
    owner = None
    for line in lines:
        fields = line.split("\t")
        if fields[0] == "c":
            owner = fields[2]
            classes[owner] = {"name": fields[1], "members": []}
        elif len(fields) == 5 and fields[1] in ("m", "f"):
            classes[owner]["members"].append(fields[1:])
    return classes


def generate(assets, mappings):
    definitions = json.loads((Path(__file__).parent.parent / "src/protocol/data/EntityTypes.json").read_text())
    result = {"format": 1, "license": "CC0-1.0", "attribution": "Legacy Fabric Yarn and intermediary contributors", "releases": {}}
    for protocol, release in [(47, "1.8.9"), (110, "1.9.4"), (210, "1.10.2"), (316, "1.11.2"), (340, "1.12.2")]:
        observation = definitions["observation_sources"][str(protocol)]
        if "releases" in observation:
            observation = next(value for value in observation["releases"] if value["release"] == release)
        sources = observation["mapping_sources"]
        for kind, source in zip(("yarn", "intermediary"), sources):
            data = (mappings / release / (kind + ".jar")).read_bytes()
            if hashlib.sha256(data).hexdigest() != source["source_sha256"]:
                raise ValueError("Pinned mapping checksum mismatch: " + release + " " + kind)
        classes = read_tiny(mappings / release / "intermediary.jar")
        metadata = json.loads((assets / release / "version.json").read_text())
        client = (assets / release / "client.jar").read_bytes()
        server = (assets / release / "server.jar").read_bytes()
        if hashlib.sha1(client).hexdigest() != observation["source_sha1"] or hashlib.sha256(client).hexdigest() != observation["source_sha256"]:
            raise ValueError("Client does not match the previously verified exact-release source: " + release)
        for kind, data in [("client", client), ("server", server)]:
            if hashlib.sha1(data).hexdigest() != metadata["downloads"][kind]["sha1"]:
                raise ValueError("Official asset checksum mismatch: " + release + " " + kind)
        entry = {"protocol": protocol, "client_sha1": hashlib.sha1(client).hexdigest(), "client_sha256": hashlib.sha256(client).hexdigest(),
                 "server_sha1": hashlib.sha1(server).hexdigest(), "sources": sources, "classes": {}, "methods": {}, "fields": {}}

        def owner(identifier):
            return classes["net/minecraft/class_" + str(identifier)]

        def method(alias, identifier, member, predicate=lambda value: True):
            matches = [value for value in owner(identifier)["members"] if value[0] == "m" and value[3] == "method_" + str(member) and predicate(value)]
            if len(matches) != 1:
                raise ValueError((release, alias, matches))
            value = matches[0]
            entry["methods"][alias] = [owner(identifier)["name"], value[2], value[1]]

        def field(alias, identifier, member):
            value = next(value for value in owner(identifier)["members"] if value[0] == "f" and value[3] == "field_" + str(member))
            entry["fields"][alias] = [owner(identifier)["name"], value[2]]

        for alias, identifier in [("block", 197), ("state", 2232), ("model_shapes", 2429), ("entity", 864), ("world", 1150),
                                  ("view", 1158), ("position", 2552), ("box", 231)]:
            entry["classes"][alias] = owner(identifier)["name"]
        method("bootstrap", 1541, 8095)
        method("from_meta", 197, 8635)
        method("encode_state", 197, 8677)
        method("actual_state", 197, 8656)
        method("get_block", 197, 6448)
        method("mapper", 2429, 9939)
        method("models", 2466, 10089)
        method("entity_create", 867, 2567)
        method("entity_name", 867, 2573 if protocol <= 210 else 13942)
        named = read_tiny(mappings / release / "yarn.jar")
        fluid = named["net/minecraft/block/AbstractFluidBlock"]["name"]
        method("fluid_height", int(fluid.rsplit("_", 1)[1]), 330)
        method("opaque", 197, 449 if protocol == 47 else 11562)
        method("full_cube", 197, 6459 if protocol == 47 else 11560)
        field("width", 864, 3206)
        field("height", 864, 3207)
        if protocol != 47:
            state_name = owner(2232)["name"]
            method("outline", 197, 11554)
            method("collision", 197, 8640, lambda value: value[1].startswith("(L" + state_name + ";"))
            method("ray", 197, 414)
            method("append_collision", 197, 11553)
            for index, name in enumerate(("min_x", "min_y", "min_z", "max_x", "max_y", "max_z")):
                field(name, 231, 13256 + index)
        result["releases"][release] = entry
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Generate the small reflection adapter from pinned legacy mappings and official assets.")
    parser.add_argument("assets", type=Path)
    parser.add_argument("mappings", type=Path)
    parser.add_argument("output", type=Path)
    arguments = parser.parse_args()
    arguments.output.write_text(json.dumps(generate(arguments.assets, arguments.mappings), indent=2) + "\n")
