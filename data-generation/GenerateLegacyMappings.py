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


def generate(assets, mappings, releases=None):
    definitions = json.loads((Path(__file__).parent.parent / "src/protocol/data/EntityTypes.json").read_text())
    result = {"format": 1, "license": "CC0-1.0", "attribution": "Legacy Fabric Yarn and intermediary contributors", "releases": {}}
    for protocol, release in [(4, "1.7.2"), (5, "1.7.10"), (47, "1.8.9"), (110, "1.9.4"), (210, "1.10.2"), (316, "1.11.2"), (340, "1.12.2"), (404, "1.13.2")]:
        if releases and release not in releases:
            continue
        observation = definitions["observation_sources"][str(protocol)]
        if "releases" in observation:
            observation = next(value for value in observation["releases"] if value["release"] == release)
        sources = observation.get("mapping_sources")
        if release == "1.7.2":
            sources = [
                {"source": "https://maven.legacyfabric.net/net/legacyfabric/yarn/1.7.2+build.603/yarn-1.7.2+build.603-v2.jar",
                 "source_revision": "1.7.2+build.603", "source_sha256": "0afd73661e20d20a75163b4defedc29dd9106f95115f8a184fb3978c401feaba",
                 "license": "CC0-1.0", "license_source": "https://github.com/Legacy-Fabric/yarn#license", "attribution": "Legacy Fabric Yarn contributors"},
                {"source": "https://maven.legacyfabric.net/net/legacyfabric/intermediary/1.7.2/intermediary-1.7.2-v2.jar",
                 "source_revision": "1.7.2", "source_sha256": "f6f1f793f41f08e7edeb943c3e88575b035068353f74eac3c62d8c3b739323d7",
                 "license": "CC0-1.0", "license_source": "https://github.com/Legacy-Fabric/Legacy-Intermediaries#license", "attribution": "Legacy Fabric intermediary contributors"}]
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

        def method_binding(identifier, member, predicate=lambda value: True):
            matches = [value for value in owner(identifier)["members"] if value[0] == "m" and value[3] == "method_" + str(member) and predicate(value)]
            if len(matches) != 1:
                raise ValueError((release, identifier, member, matches))
            value = matches[0]
            return [owner(identifier)["name"], value[2], value[1]]

        def method(alias, identifier, member, predicate=lambda value: True):
            entry["methods"][alias] = method_binding(identifier, member, predicate)

        def field_binding(identifier, member):
            value = next(value for value in owner(identifier)["members"] if value[0] == "f" and value[3] == "field_" + str(member))
            return [owner(identifier)["name"], value[2]]

        def field(alias, identifier, member):
            entry["fields"][alias] = field_binding(identifier, member)

        if release == "1.13.2":
            entry["flattened"] = True
            entry["metadata_sha1"] = hashlib.sha1((assets / release / "version.json").read_bytes()).hexdigest()
            entry["members"] = {}
            aliases = {"net.minecraft.world.level.block.Block": 197, "net.minecraft.world.level.block.Block$OffsetType": "197$class_2177",
                       "net.minecraft.world.level.block.state.BlockState": 2232, "net.minecraft.core.BlockPos": 2552,
                       "net.minecraft.world.level.BlockGetter": 1158, "net.minecraft.world.level.material.FluidState": 4024,
                       "net.minecraft.world.phys.Vec3": 236, "net.minecraft.world.phys.AABB": 231,
                       "net.minecraft.world.phys.shapes.VoxelShape": 4100, "net.minecraft.core.Registry": 1366}
            for alias, identifier in aliases.items():
                entry["classes"][alias] = owner(identifier)["name"]
            for alias, signature, identifier, member in [
                    ("net.minecraft.world.level.block.state.BlockState", "getBlock()", 2232, 9028),
                    ("net.minecraft.world.level.block.state.BlockState", "getShape(net.minecraft.world.level.BlockGetter,net.minecraft.core.BlockPos)", 2232, 16898),
                    ("net.minecraft.world.level.block.state.BlockState", "getCollisionShape(net.minecraft.world.level.BlockGetter,net.minecraft.core.BlockPos)", 2232, 16900),
                    ("net.minecraft.world.level.block.state.BlockState", "getOcclusionShape(net.minecraft.world.level.BlockGetter,net.minecraft.core.BlockPos)", 2232, 16902),
                    ("net.minecraft.world.level.block.state.BlockState", "isSolidRender(net.minecraft.world.level.BlockGetter,net.minecraft.core.BlockPos)", 2232, 16896),
                    ("net.minecraft.world.level.block.state.BlockState", "getOffset(net.minecraft.world.level.BlockGetter,net.minecraft.core.BlockPos)", 2232, 16906),
                    ("net.minecraft.world.level.block.state.BlockState", "getFluidState()", 2232, 16915),
                    ("net.minecraft.world.level.block.Block", "getOffsetType()", 197, 8634),
                    ("net.minecraft.world.phys.shapes.VoxelShape", "toAabbs()", 4100, 18087),
                    ("net.minecraft.world.level.material.FluidState", "getType()", 4024, 17807),
                    ("net.minecraft.world.level.material.FluidState", "isEmpty()", 4024, 17809),
                    ("net.minecraft.world.level.material.FluidState", "getOwnHeight()", 4024, 17810),
                    ("net.minecraft.core.Registry", "getKey(java.lang.Object)", 1366, 19959)]:
                entry["members"][alias + "/" + signature] = method_binding(identifier, member)[1]
            for alias, name, identifier, member in [
                    ("net.minecraft.world.level.block.Block", "BLOCK_STATE_REGISTRY", 197, 9284),
                    ("net.minecraft.world.level.block.Block$OffsetType", "NONE", "197$class_2177", 9286),
                    ("net.minecraft.core.Registry", "ENTITY_TYPE", 1366, 21330)]:
                entry["members"][alias + "/" + name] = field_binding(identifier, member)[1]
            for axis, name in enumerate(("minX", "minY", "minZ", "maxX", "maxY", "maxZ")):
                entry["members"]["net.minecraft.world.phys.AABB/" + name] = field_binding(231, 13256 + axis)[1]
            for axis, name in enumerate(("x", "y", "z")):
                entry["members"]["net.minecraft.world.phys.Vec3/" + name] = field_binding(236, 605 + axis)[1]
            method("bootstrap", 1541, 8095)
            method("encode_state", 197, 16601)
            method("entity_create", 3460, 15616)
            method("entity_id", 1366, 12580)
            field("width", 864, 3206)
            field("height", 864, 3207)
            result["releases"][release] = entry
            continue

        if protocol < 47:
            entry["offset_cross_blocks"] = [31, 37, 38]
            entry["static_collision_append"] = [owner(identifier)["name"] for identifier in (197, 111, 117)]
            for alias, identifier in [("block", 197), ("entity", 864), ("world", 1150), ("view", 1158), ("box", 231),
                                      ("texture", 1557), ("texture_registry", 1558)]:
                entry["classes"][alias] = owner(identifier)["name"]
            for alias, identifier, member in [("bootstrap", 1541, 8095), ("get_block", 197, 6448), ("block_id", 197, 6445),
                                               ("bounds", 197, 425), ("render_type", 197, 429),
                                               ("outline", 197, 427), ("ray", 197, 414), ("append_collision", 197, 413),
                                               ("register_icons", 197, 4791), ("get_icon", 197, 395), ("texture_name", 1557, 5348),
                                               ("metadata", 1158, 3777), ("entity_create", 867, 2567), ("entity_name", 867, 2573),
                                               ("fluid_height", 153, 330), ("opaque", 197, 449), ("full_cube", 197, 6459),
                                               ("box", 231, 581), ("cross_geometry", 535, 1445), ("cross_render", 535, 1477)]:
                method(alias, identifier, member)
            for index, name in enumerate(("min_x", "min_y", "min_z", "max_x", "max_y", "max_z")):
                field("bounds_" + name, 197, 473 + index)
                field(name, 231, 582 + index)
            field("width", 864, 3206)
            field("height", 864, 3207)
            result["releases"][release] = entry
            continue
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
        if release in ("1.8.9", "1.9.4", "1.10.2"):
            entry["bounds_revision"] = 1
            entry["collision_append"] = [owner(identifier)["name"] for identifier in (197, 111, 117)]
            getter_ids = [197, 1751, 1754, 2171, 1445, 1446, 114, 115, 134, 135, 137, 151, 153,
                          169, 177, 180, 184, 202, 145, 203, 208, 207, 209, 211]
            if protocol == 47:
                getter_ids.append(116)
                entry["selection_from_bounds"] = [owner(identifier)["name"] for identifier in (197, 205)]
                entry["collision_from_bounds"] = [owner(identifier)["name"] for identifier in (197, 205)]
                entry["prepared_append"] = [owner(143)["name"]]
                method("bounds", 197, 8652)
                method("outline", 197, 8657)
                method("collision", 197, 8640)
                method("ray", 197, 414)
                method("append_collision", 197, 8642)
                for index, name in enumerate(("min_x", "min_y", "min_z", "max_x", "max_y", "max_z")):
                    field("bounds_" + name, 197, 473 + index)
                    field(name, 231, 582 + index)
            else:
                getter_ids.append(2722)
                if protocol == 210:
                    getter_ids.append(3011)
                entry["collision_uses_outline"] = [owner(identifier)["name"] for identifier in (197, 202)]
            entry["collision_getters"] = [owner(identifier)["name"] for identifier in getter_ids]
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
    parser.add_argument("--release", action="append", choices=["1.7.2", "1.7.10", "1.8.9", "1.9.4", "1.10.2", "1.11.2", "1.12.2", "1.13.2"])
    arguments = parser.parse_args()
    generated = generate(arguments.assets, arguments.mappings, arguments.release)
    if arguments.release and arguments.output.exists():
        retained = json.loads(arguments.output.read_text())
        retained["releases"].update(generated["releases"])
        generated = retained
    arguments.output.write_text(json.dumps(generated, indent=2) + "\n")
