# SPDX-License-Identifier: MPL-2.0

import argparse
import hashlib
import json
import re
import os
import subprocess
import tempfile
from pathlib import Path
import zipfile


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


def glfw_selection(mappings, definitions, release):
    baseline = definitions["releases"][release]["official_selection_bridge"]
    verify_mapping_sources(mappings, baseline, definitions["releases"][baseline])
    classes = {}
    declarations = {}
    owner = None
    for line in (mappings / baseline / "client.txt").read_text().splitlines():
        if line.startswith("#") or " -> " not in line:
            continue
        declaration, official = line.strip().split(" -> ")
        if not line.startswith(" "):
            owner = declaration
            classes[owner] = official.rstrip(":")
        else:
            declaration = re.sub(r"^(?:\d+:\d+:)+", "", declaration)
            result, name = declaration.split(" ", 1)
            declarations[owner, name] = (result, official)

    def descriptor(name):
        if name.endswith("[]"):
            return "[" + descriptor(name[:-2])
        primitive = {"void": "V", "boolean": "Z", "byte": "B", "char": "C", "short": "S", "int": "I", "long": "J", "float": "F", "double": "D"}
        return primitive.get(name) or "L" + classes.get(name, name).replace(".", "/") + ";"

    selected = {
        "net.minecraft.client.Minecraft": ["level", "player", "gameRenderer", "screen", "overlay", "window", "hitResult", "getConnection()", "isWindowActive()"],
        "net.minecraft.client.MouseHandler": ["minecraft", "onPress(long,int,int,int)", "turnPlayer()", "isMouseGrabbed()"],
        "net.minecraft.client.Camera": ["level", "getPosition()", "getLookVector()"],
        "net.minecraft.client.renderer.GameRenderer": ["getMainCamera()"],
        "com.mojang.blaze3d.platform.Window": ["getWindow()"],
        "net.minecraft.network.PacketListener": ["onDisconnect(net.minecraft.network.chat.Component)"],
        "net.minecraft.client.multiplayer.ClientPacketListener": [],
        "net.minecraft.world.phys.Vec3": ["x", "y", "z"],
        "net.minecraft.world.phys.HitResult": ["getType()", "getLocation()"],
        "net.minecraft.world.phys.BlockHitResult": ["getBlockPos()"],
        "net.minecraft.world.phys.EntityHitResult": ["getEntity()"],
        "net.minecraft.core.Vec3i": ["getX()", "getY()", "getZ()"],
        "net.minecraft.world.entity.Entity": ["level", "dimension", "getId()"],
        "net.minecraft.world.level.Level": ["getEntity(int)"],
        "net.minecraft.world.level.dimension.DimensionType": ["getId()"],
    }
    bridge = read_tiny(mappings / baseline / "intermediary.jar")
    target = read_tiny(mappings / release / "intermediary.jar")
    by_official = {value["name"]: key for key, value in bridge.items()}
    selection = {"input": "glfw", "client_targets": True, "classes": {}, "members": {}}
    for owner, members in selected.items():
        identity = by_official[classes[owner]]
        selection["classes"][owner] = target[identity]["name"]
        for name in members:
            result, official = declarations[owner, name]
            kind = "m" if "(" in name else "f"
            signature = descriptor(result)
            if kind == "m":
                arguments = name.split("(", 1)[1][:-1]
                signature = "(" + "".join(descriptor(argument) for argument in arguments.split(",") if argument) + ")" + signature
            shared = [value for value in bridge[identity]["members"] if value[:3] == [kind, signature, official]]
            if len(shared) != 1:
                raise ValueError((baseline, owner, name, shared))
            resolved = [value for value in target[identity]["members"] if value[0] == kind and value[3] == shared[0][3]]
            if len(resolved) != 1:
                raise ValueError((release, owner, name, resolved))
            selection["members"][owner + ":" + name] = [resolved[0][2], resolved[0][1]]
    return selection


def early_glfw_selection(assets, mappings, definitions, release):
    classes = selection_mappings(mappings, definitions, release)
    aliases = {"net.minecraft.client.Minecraft": 1600, "net.minecraft.world.entity.Entity": 864,
               "net.minecraft.world.level.Level": 1150, "net.minecraft.world.phys.HitResult": 234,
               "net.minecraft.world.phys.Vec3": 236, "net.minecraft.core.Vec3i": 1167,
               "net.minecraft.core.BlockPos": 2552, "net.minecraft.world.level.dimension.DimensionType": 3793,
               "net.minecraft.client.multiplayer.ClientPacketListener": 1845, "net.minecraft.network.PacketListener": 701,
               "net.minecraft.network.chat.Component": 1982}
    seed = {"input": "glfw", "pre_camera": True, "client_targets": True, "classes": {}, "members": {}}
    for alias, identifier in aliases.items():
        seed["classes"][alias] = classes["net/minecraft/class_" + str(identifier)]["name"]
    bindings = {
        "net.minecraft.client.Minecraft": {"level": 3803, "player": 10310, "screen": 3816, "hitResult": 3822,
                                            "getConnection()": 2960, "getCameraEntity()": 9388},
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
    if not (agent / "classes/java/compatibilityTest/dev/m1tmc/agent/EarlyGlfwMappingTests.class").is_file() or not (agent / "libs/m1tmc-agent.jar").is_file():
        raise ValueError("Build agent jar and compatibilityTestClasses before generating early GLFW bindings")
    classpath = os.pathsep.join(str(path) for path in [agent / "classes/java/compatibilityTest", agent / "libs/m1tmc-agent.jar"])
    with tempfile.TemporaryDirectory(prefix="m1tmc-early-glfw-") as temporary:
        source = Path(temporary) / "seed.json"
        output = Path(temporary) / "selection.json"
        source.write_text(json.dumps(seed))
        subprocess.run(["java", "-cp", classpath, "dev.m1tmc.agent.EarlyGlfwMappingTests",
                        str(assets / release / "client.jar"), str(source), str(output)], check=True)
        return json.loads(output.read_text())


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


def add_selection(assets, mappings, definitions, releases):
    for release in releases:
        entry = definitions["releases"][release]
        verify_mapping_sources(mappings, release, entry)
        client = (assets / release / "client.jar").read_bytes()
        if hashlib.sha1(client).hexdigest() != entry["client_sha1"] or hashlib.sha256(client).hexdigest() != entry["client_sha256"]:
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
        if "official_selection_bridge" in entry:
            entry["selection"] = glfw_selection(mappings, definitions, release)
            continue
        if entry.get("client_targets"):
            continue
        classes = selection_mappings(mappings, definitions, release)
        aliases = {"net.minecraft.client.Minecraft": 1600, "legacy.Renderer": 524,
                   "legacy.Entity": 864, "legacy.LivingEntity": 1699, "legacy.World": 1150,
                   "legacy.Hit": 234, "legacy.Vector": 236, "legacy.Listener": 1845,
                   "legacy.PacketListener": 701, "legacy.Text": 1982}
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
                ("legacy.PacketListener", "disconnect(legacy.Text)", 701, 7456)]:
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
                ("legacy.Hit", "kind", 234, 595), ("legacy.Hit", "point", 234, 600),
                ("legacy.Hit", "entity", 234, 601),
                ("legacy.Vector", "x", 236, 605), ("legacy.Vector", "y", 236, 606),
                ("legacy.Vector", "z", 236, 607)]:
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
        selected = arguments.release or [release for release, entry in retained["releases"].items()
                                        if "selection" in entry or entry.get("client_targets")]
        add_selection(arguments.assets, arguments.mappings, retained, selected)
        arguments.output.write_text(json.dumps(retained, indent=2) + "\n")
        raise SystemExit(0)
    generated = generate(arguments.assets, arguments.mappings, arguments.release)
    if arguments.output.exists():
        retained = json.loads(arguments.output.read_text())
        if not arguments.release:
            for release, entry in retained["releases"].items():
                if entry.get("selection_only"):
                    generated["releases"][release] = entry
        for release, entry in generated["releases"].items():
            previous = retained["releases"].get(release, {})
            for key in ("selection_unavailable", "structural_glfw", "client_targets"):
                if key in previous:
                    entry[key] = previous[key]
        selected = [release for release in generated["releases"] if "selection" in retained["releases"].get(release, {})
                    or retained["releases"].get(release, {}).get("client_targets")]
        add_selection(arguments.assets, arguments.mappings, generated, selected)
        if arguments.release:
            retained["releases"].update(generated["releases"])
            generated = retained
    arguments.output.write_text(json.dumps(generated, indent=2) + "\n")
