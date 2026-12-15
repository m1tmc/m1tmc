# SPDX-License-Identifier: MPL-2.0

import argparse
import hashlib
import json
import os
import subprocess
import tempfile
import zipfile
from pathlib import Path


def read_tiny(path):
    if path.suffix == ".jar":
        with zipfile.ZipFile(path) as archive:
            lines = archive.read("mappings/mappings.tiny").decode().splitlines()
    else:
        lines = path.read_text().splitlines()

    classes = {}

    if lines[0] == "v1\tofficial\tintermediary":
        official = {}

        for line in lines[1:]:
            fields = line.split("\t")

            if fields[0] == "CLASS":
                entry = {"name": fields[1], "members": []}
                classes[fields[2]] = entry
                official[fields[1]] = entry

        for line in lines[1:]:
            fields = line.split("\t")

            if fields[0] in ("METHOD", "FIELD"):
                kind = "m" if fields[0] == "METHOD" else "f"
                official[fields[1]]["members"].append([kind, *fields[2:]])

        return classes

    owner = None

    for line in lines:
        fields = line.split("\t")

        if fields[0] == "c":
            owner = fields[2]
            classes[owner] = {"name": fields[1], "members": []}
        elif len(fields) == 5 and fields[1] in ("m", "f"):
            classes[owner]["members"].append(fields[1:])

    return classes


def verify_mapping_sources(mappings, release, entry):
    for source in entry["sources"]:
        name = source.get("file")
        if name is None:
            name = "yarn.jar" if "/yarn/" in source["source"] else "intermediary.jar"

        data = (mappings / release / name).read_bytes()

        if hashlib.sha256(data).hexdigest() != source["source_sha256"]:
            raise ValueError("Pinned mapping checksum mismatch: " + release + " " + name)


def selection_mappings(mappings, definitions, release):
    entry = definitions["releases"][release]

    if "selection_bridge" not in entry:
        return read_tiny(mappings / release / "intermediary.jar")

    baseline = entry["selection_bridge"]
    verify_mapping_sources(mappings, baseline, definitions["releases"][baseline])

    canonical = read_tiny(mappings / baseline / "intermediary.jar")
    bridge = read_tiny(mappings / release / "bridge.tiny")
    target = read_tiny(mappings / release / "intermediary.tiny")

    bridge_by_official = {value["name"]: (key, value) for key, value in bridge.items()}

    result = {}

    for key, previous in canonical.items():
        converted = bridge_by_official.get(previous["name"])
        if converted is None or converted[0] not in target:
            continue

        identity, shared = converted
        current = target[identity]
        shared_members = {(value[0], value[1], value[2]): value[3] for value in shared["members"]}
        current_members = {}

        for value in current["members"]:
            current_members.setdefault((value[0], value[3]), []).append(value)

        members = []

        for value in previous["members"]:
            member_id = shared_members.get(tuple(value[:3]))

            for resolved in current_members.get((value[0], member_id), []):
                members.append([*resolved[:3], value[3]])

        result[key] = {"name": current["name"], "members": members}

    return result


def early_glfw_selection(assets, mappings, definitions, release):
    classes = selection_mappings(mappings, definitions, release)
    aliases = {
        "net.minecraft.client.Minecraft": 1600,
        "net.minecraft.world.entity.Entity": 864,
        "net.minecraft.world.level.Level": 1150,
        "net.minecraft.world.phys.HitResult": 234,
        "net.minecraft.world.phys.Vec3": 236,
        "net.minecraft.core.Vec3i": 1167,
        "net.minecraft.core.BlockPos": 2552,
        "net.minecraft.world.level.dimension.DimensionType": 3793,
        "net.minecraft.client.multiplayer.ClientPacketListener": 1845,
        "net.minecraft.network.PacketListener": 701,
        "net.minecraft.network.chat.Component": 1982,
    }

    seed = {"input": "glfw", "pre_camera": True, "client_targets": True, "classes": {}, "members": {}}

    for alias, identifier in aliases.items():
        seed["classes"][alias] = classes["net/minecraft/class_" + str(identifier)]["name"]

    bindings = {
        "net.minecraft.client.Minecraft": {
            "level": 3803,
            "player": 10310,
            "screen": 3816,
            "hitResult": 3822,
            "getConnection()": 2960,
            "getCameraEntity()": 9388,
        },
        "net.minecraft.world.entity.Entity": {"level": 3248, "getId()": 8365, "getEyePosition(float)": 10958, "getViewVector(float)": 6146},
        "net.minecraft.world.level.Level": {"getEntity(int)": 2133},
        "net.minecraft.world.phys.HitResult": {"getBlockPos()": 9344},
        "net.minecraft.world.phys.Vec3": {"x": 605, "y": 606, "z": 607},
        "net.minecraft.core.Vec3i": {"getX()": 10572, "getY()": 10573, "getZ()": 10574},
        "net.minecraft.network.PacketListener": {"onDisconnect(net.minecraft.network.chat.Component)": 7456},
    }

    for alias, members in bindings.items():
        owner = classes["net/minecraft/class_" + str(aliases[alias])]

        for name, identifier in members.items():
            kind = "m" if "(" in name else "f"
            mapped = ("method_" if kind == "m" else "field_") + str(identifier)
            matches = [value for value in owner["members"] if value[0] == kind and value[3] == mapped]

            if len(matches) != 1:
                raise ValueError((release, alias, name, matches))

            seed["members"][alias + ":" + name] = [matches[0][2], matches[0][1]]

    agent = Path(__file__).parent.parent / "agent/build"

    if (not (agent / "classes/java/compatibilityTest/com/m1tmc/agent/client/EarlyGlfwMappingTests.class").is_file() or
        not (agent / "libs/m1tmc-agent.jar").is_file()):
        raise ValueError("Build agent jar and compatibilityTestClasses before generating early GLFW bindings")

    classpath = os.pathsep.join(str(path) for path in [agent / "classes/java/compatibilityTest", agent / "libs/m1tmc-agent.jar"])

    with tempfile.TemporaryDirectory(prefix="m1tmc-early-glfw-") as temporary:
        source = Path(temporary) / "seed.json"
        output = Path(temporary) / "selection.json"
        source.write_text(json.dumps(seed))

        command = [
            "java",
            "-cp",
            classpath,
            "com.m1tmc.agent.client.EarlyGlfwMappingTests",
            str(assets / release / "client.jar"),
            str(source),
            str(output)
        ]
        subprocess.run(command, check=True)

        return json.loads(output.read_text())


def generate(assets, mappings, releases=None):
    directory = Path(__file__).parent
    definitions = json.loads((directory / "LegacyGeometryMappings.json").read_text())
    pins = json.loads((directory / "EntityReferenceSources.json").read_text())["releases"]
    result = {**definitions, "releases": {}}

    for release, current in definitions["releases"].items():
        protocol = current["protocol"]
        if protocol >= 498 or (releases and release not in releases):
            continue

        verify_mapping_sources(mappings, release, current)
        classes = selection_mappings(mappings, definitions, release)
        pin = pins[release]
        raw = (assets / release / "version.json").read_bytes()
        metadata = json.loads(raw)
        if metadata["id"] != release or hashlib.sha1(raw).hexdigest() not in pin["metadata_sha1"]:
            raise ValueError("Official metadata checksum mismatch: " + release)

        for kind in ("client", "server"):
            data = (assets / release / (kind + ".jar")).read_bytes()
            digest = hashlib.sha1(data).hexdigest()
            if digest != metadata["downloads"][kind]["sha1"] or digest != pin[kind + "_sha1"]:
                raise ValueError("Official asset checksum mismatch: " + release)

            if kind == "client" and hashlib.sha256(data).hexdigest() != current["client_sha256"]:
                raise ValueError("Client runtime checksum mismatch: " + release)

        entry = dict(current)
        entry.pop("selection_only", None)
        entry.update(server_sha1=pin["server_sha1"], classes={}, methods={}, fields={})

        def owner(identifier):
            return classes["net/minecraft/class_" + str(identifier)]

        def method_binding(identifier, member, predicate=lambda value: True):
            matches = [
                value for value in owner(identifier)["members"]
                if value[0] == "m" and
                value[3] == "method_" + str(member) and
                predicate(value)
            ]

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

        if protocol >= 393:
            entry["flattened"] = True
            entry["metadata_sha1"] = hashlib.sha1((assets / release / "version.json").read_bytes()).hexdigest()
            entry["members"] = {}
            fabric = "official_selection_bridge" in entry
            block = "net.minecraft.world.level.block.Block"
            state = "net.minecraft.world.level.block.state.BlockState"
            fluid = "net.minecraft.world.level.material.FluidState"
            registry = "net.minecraft.core.Registry"
            vector = "net.minecraft.world.phys.Vec3"
            box = "net.minecraft.world.phys.AABB"
            shape = "net.minecraft.world.phys.shapes.VoxelShape"
            context = "(net.minecraft.world.level.BlockGetter,net.minecraft.core.BlockPos)"
            aliases = {
                block: 2248 if fabric else 197,
                block + "$OffsetType": "2248$class_2250" if fabric else "197$class_2177",
                state: 2680 if fabric else 2232,
                "net.minecraft.core.BlockPos": 2338 if fabric else 2552,
                "net.minecraft.world.level.BlockGetter": 1922 if fabric else 1158,
                fluid: 3610 if fabric else 4024,
                vector: 243 if fabric else 236,
                box: 238 if fabric else 231,
                shape: 265 if fabric else 4100,
            }

            def mapped_method(alias, signature, member):
                entry["members"][alias + "/" + signature] = method_binding(aliases[alias], member)[1]

            def mapped_field(alias, name, member):
                entry["members"][alias + "/" + name] = field_binding(aliases[alias], member)[1]

            mapped_method(state, "getBlock()", 11614 if fabric else 9028)
            mapped_method(state, "getShape" + context, 17770 if fabric else 16898)
            mapped_method(state, "getCollisionShape" + context, 11628 if fabric else 16900)
            mapped_method(state, "getOcclusionShape" + context, 11615 if fabric else 16902)
            mapped_method(state, "isSolidRender" + context, 11598 if fabric else 16896)
            mapped_method(state, "getOffset" + context, 11599 if fabric else 16906)
            mapped_method(state, "getFluidState()", 11618 if fabric else 16915)
            mapped_method(block, "getOffsetType()", 16841 if fabric else 8634)
            mapped_method(shape, "toAabbs()", 1090 if fabric else 18087)
            mapped_method(fluid, "getType()", 15772 if fabric else 17807)
            mapped_method(fluid, "isEmpty()", 15769 if fabric else 17809)

            if fabric and not any(member[3] == "method_20785" for member in owner(3610)["members"]):
                mapped_method(fluid, "getHeight" + context, 15763)
            else:
                mapped_method(fluid, "getOwnHeight()", 20785 if fabric else 17810)

            mapped_field(block, "BLOCK_STATE_REGISTRY", 10651 if fabric else 9284)
            mapped_field(block + "$OffsetType", "NONE", 10656 if fabric else 9286)
            axes = (1323, 1322, 1321, 1320, 1325, 1324) if fabric else range(13256, 13262)
            for name, binding in zip(("minX", "minY", "minZ", "maxX", "maxY", "maxZ"), axes):
                mapped_field(box, name, binding)

            for name, binding in zip("xyz", (1352, 1351, 1350) if fabric else range(605, 608)):
                mapped_field(vector, name, binding)

            method("bootstrap", 2966 if fabric else 1541, 12851 if fabric else 8095)
            method("encode_state", aliases[block], 9507 if fabric else 16601)

            if fabric:
                entity = "net.minecraft.world.entity.EntityType"
                dimensions = "net.minecraft.world.entity.EntityDimensions"
                aliases[entity] = 1299
                aliases[dimensions] = 4048
                mapped_method(entity, "getDimensions()", 18386)
                mapped_field(dimensions, "width", 18067)
                mapped_field(dimensions, "height", 18068)
            else:
                method("entity_create", 3460, 15616)
                field("width", 864, 3206)
                field("height", 864, 3207)

            if fabric or "net/minecraft/class_1366" in classes:
                aliases[registry] = 2378 if fabric else 1366
                mapped_method(registry, "getKey(java.lang.Object)", 10221 if fabric else 19959)
                mapped_field(registry, "ENTITY_TYPE", 11145 if fabric else 21330)
                if not fabric:
                    method("entity_id", 1366, 12580)
            else:
                bridged = classes
                classes = read_tiny(mappings / release / "intermediary.tiny")
                field("entity_registry", 1299, "0_7393")
                method("entity_key", 1299, 5890)
                method("entity_id", 2370, 10249)
                classes = bridged

            entry["classes"] = {alias: owner(identifier)["name"] for alias, identifier in aliases.items()}

            result["releases"][release] = entry
            continue

        if protocol < 47:
            entry["offset_cross_blocks"] = [31, 37, 38]
            entry["static_collision_append"] = [owner(identifier)["name"] for identifier in (197, 111, 117)]

            for alias, identifier in [
                ("block", 197),
                ("entity", 864),
                ("world", 1150),
                ("view", 1158),
                ("box", 231),
                ("texture", 1557),
                ("texture_registry", 1558),
            ]:
                entry["classes"][alias] = owner(identifier)["name"]

            for alias, identifier, member in [
                ("bootstrap", 1541, 8095),
                ("get_block", 197, 6448),
                ("block_id", 197, 6445),
                ("bounds", 197, 425),
                ("render_type", 197, 429),
                ("outline", 197, 427),
                ("ray", 197, 414),
                ("append_collision", 197, 413),
                ("register_icons", 197, 4791),
                ("get_icon", 197, 395),
                ("texture_name", 1557, 5348),
                ("metadata", 1158, 3777),
                ("entity_create", 867, 2567),
                ("entity_name", 867, 2573),
                ("fluid_height", 153, 330),
                ("opaque", 197, 449),
                ("full_cube", 197, 6459),
                ("box", 231, 581),
                ("cross_geometry", 535, 1445),
                ("cross_render", 535, 1477),
            ]:
                method(alias, identifier, member)

            for index, name in enumerate(("min_x", "min_y", "min_z", "max_x", "max_y", "max_z")):
                field("bounds_" + name, 197, 473 + index)
                field(name, 231, 582 + index)

            field("width", 864, 3206)
            field("height", 864, 3207)

            result["releases"][release] = entry
            continue

        for alias, identifier in [
            ("block", 197),
            ("state", 2232),
            ("model_shapes", 2429),
            ("entity", 864),
            ("world", 1150),
            ("view", 1158),
            ("position", 2552),
            ("box", 231),
        ]:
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

        named = read_tiny(mappings / current.get("selection_bridge", release) / "yarn.jar")
        fluid = named["net/minecraft/block/AbstractFluidBlock"]["name"]
        method("fluid_height", int(fluid.rsplit("_", 1)[1]), 330)

        method("opaque", 197, 449 if protocol == 47 else 11562)
        method("full_cube", 197, 6459 if protocol == 47 else 11560)

        field("width", 864, 3206)
        field("height", 864, 3207)

        if protocol <= 210:
            entry["bounds_revision"] = 1
            entry["collision_append"] = [owner(identifier)["name"] for identifier in (197, 111, 117)]

            getter_ids = [
                197,
                1751,
                1754,
                2171,
                1445,
                1446,
                114,
                115,
                134,
                135,
                137,
                151,
                153,
                169,
                177,
                180,
                184,
                202,
                145,
                203,
                208,
                207,
                209,
                211,
            ]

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


def add_selection(assets, mappings, definitions, releases):
    for release in releases:
        entry = definitions["releases"][release]
        verify_mapping_sources(mappings, release, entry)

        client = (assets / release / "client.jar").read_bytes()
        if (hashlib.sha1(client).hexdigest() != entry["client_sha1"] or
            hashlib.sha256(client).hexdigest() != entry["client_sha256"]):
            raise ValueError("Exact client checksum mismatch: " + release)

        if "metadata_sha1" in entry:
            metadata = (assets / release / "version.json").read_bytes()

            if hashlib.sha1(metadata).hexdigest() != entry["metadata_sha1"]:
                raise ValueError("Official metadata checksum mismatch: " + release)

            version = json.loads(metadata)

            if version["id"] != release or version["downloads"]["client"]["sha1"] != entry["client_sha1"]:
                raise ValueError("Official metadata has a different exact client identity: " + release)

        if entry.get("structural_glfw"):
            entry["selection"] = early_glfw_selection(assets, mappings, definitions, release)
            continue

        if entry.get("client_targets"):
            continue

        classes = selection_mappings(mappings, definitions, release)
        aliases = {
            "net.minecraft.client.Minecraft": 1600,
            "legacy.Renderer": 524,
            "legacy.Entity": 864,
            "legacy.LivingEntity": 1699,
            "legacy.World": 1150,
            "legacy.Hit": 234,
            "legacy.Vector": 236,
            "legacy.Listener": 1845,
            "legacy.PacketListener": 701,
            "legacy.Text": 1982,
        }

        if entry["protocol"] >= 47:
            aliases["legacy.Position"] = 1167

        selection = {"classes": {}, "members": {}}

        def owner(identifier):
            return classes["net/minecraft/class_" + str(identifier)]

        for alias, identifier in aliases.items():
            selection["classes"][alias] = owner(identifier)["name"]

        def member(alias, name, identifier, mapped, kind):
            prefix = "method_" if kind == "m" else "field_"
            matches = [value for value in owner(identifier)["members"] if value[0] == kind and value[3] == prefix + str(mapped)]

            if len(matches) != 1:
                raise ValueError((release, alias, name, matches))
            value = matches[0]
            selection["members"][alias + ":" + name] = [value[2], value[1]]

        for alias, name, identifier, mapped in [
            ("net.minecraft.client.Minecraft", "tick()", 1600, 2954),
            ("net.minecraft.client.Minecraft", "getConnection()", 1600, 2960),
            ("legacy.Renderer", "target(float)", 524, 1323),
            ("legacy.Entity", "id()", 864, 8365),
            ("legacy.World", "entity(int)", 1150, 2133),
            ("legacy.PacketListener", "disconnect(legacy.Text)", 701, 7456),
        ]:
            member(alias, name, identifier, mapped, "m")

        mouse = [value for value in owner(1600)["members"] if value[0] == "m" and value[3] == "method_12141"]

        if mouse:
            member("net.minecraft.client.Minecraft", "poll()", 1600, 12141, "m")

        for alias, name, identifier, mapped in [
            ("net.minecraft.client.Minecraft", "world", 1600, 3803),
            ("net.minecraft.client.Minecraft", "player", 1600, 10310 if entry["protocol"] >= 47 else 3805),
            ("net.minecraft.client.Minecraft", "screen", 1600, 3816),
            ("net.minecraft.client.Minecraft", "focused", 1600, 3765),
            ("legacy.Renderer", "client", 524, 1860),
            ("legacy.Entity", "world", 864, 3248),
            ("legacy.Entity", "dimension", 864, 5323),
            ("legacy.Hit", "kind", 234, 595),
            ("legacy.Hit", "point", 234, 600),
            ("legacy.Hit", "entity", 234, 601),
            ("legacy.Vector", "x", 236, 605),
            ("legacy.Vector", "y", 236, 606),
            ("legacy.Vector", "z", 236, 607),
        ]:
            member(alias, name, identifier, mapped, "f")

        if entry["protocol"] < 47:
            member("net.minecraft.client.Minecraft", "camera", 1600, 6279, "f")
            member("net.minecraft.client.Minecraft", "hit", 1600, 3822, "f")
            member("legacy.LivingEntity", "origin(float)", 1699, 8372, "m")
            member("legacy.LivingEntity", "direction(float)", 1699, 6146, "m")
            for axis, mapped in zip("xyz", (596, 597, 598)):
                member("legacy.Hit", axis, 234, mapped, "f")
        else:
            member("net.minecraft.client.Minecraft", "camera()", 1600, 9388, "m")
            member("net.minecraft.client.Minecraft", "hit", 1600, 3822, "f")
            member("legacy.Entity", "origin(float)", 864, 10958, "m")
            member("legacy.Entity", "direction(float)", 864, 6146, "m")
            member("legacy.Hit", "position()", 234, 9344, "m")
            for axis, mapped in zip("xyz", (10572, 10573, 10574)):
                member("legacy.Position", axis + "()", 1167, mapped, "m")

        entry["selection"] = selection


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Generate the small reflection adapter from pinned legacy mappings and official assets.")
    parser.add_argument("assets", type=Path)
    parser.add_argument("mappings", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--release", action="append")
    parser.add_argument("--selection-only", action="store_true")
    arguments = parser.parse_args()

    if arguments.selection_only:
        retained = json.loads(arguments.output.read_text())
        selected = arguments.release or [
            release for release, entry in retained["releases"].items()
            if "selection" in entry or entry.get("client_targets")
        ]

        add_selection(arguments.assets, arguments.mappings, retained, selected)

        arguments.output.write_text(json.dumps(retained, indent=2) + "\n")
        raise SystemExit(0)

    generated = generate(arguments.assets, arguments.mappings, arguments.release)
    retained = json.loads((Path(__file__).parent / "LegacyGeometryMappings.json").read_text())
    retained["releases"].update(generated["releases"])
    arguments.output.write_bytes((json.dumps(retained, indent=2) + "\n").encode())
