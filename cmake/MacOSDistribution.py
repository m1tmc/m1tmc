# SPDX-License-Identifier: MPL-2.0

import argparse
import re
import subprocess
from pathlib import Path


def output(*arguments):
    return subprocess.check_output(arguments, text=True).strip()


def version(text):
    parts = tuple(int(part) for part in text.split("."))
    return parts + (0,) * (3 - len(parts))


def inside(path, root):
    return path == root or root in path.parents


def load_commands(binary, architecture):
    text = output("otool", "-arch", architecture, "-l", str(binary))
    dependencies = []
    rpaths = []
    minimums = []

    for block in text.split("Load command ")[1:]:
        command = re.search(r"\bcmd (LC_\w+)", block)
        if not command:
            continue

        name = command.group(1)
        if name in {"LC_LOAD_DYLIB", "LC_LOAD_WEAK_DYLIB", "LC_REEXPORT_DYLIB", "LC_LOAD_UPWARD_DYLIB"}:
            dependencies.append(re.search(r"\n\s+name (.+) \(offset", block).group(1))
        elif name == "LC_RPATH":
            rpaths.append(re.search(r"\n\s+path (.+) \(offset", block).group(1))
        elif name in {"LC_BUILD_VERSION", "LC_VERSION_MIN_MACOSX"}:
            minimums.append(re.search(r"\b(?:minos|version) ([\d.]+)", block).group(1))

    return dependencies, rpaths, minimums


def expand(path, binary, executable):
    return Path(path.replace("@loader_path", str(binary.parent)).replace("@executable_path", str(executable.parent)))


def inspect(root, executable, architecture, minimum):
    binaries = []

    for path in sorted(root.rglob("*")):
        if path.is_symlink():
            if not inside(path.resolve(), root) or not path.exists():
                raise ValueError(f"Broken or external symlink: {path}")
            continue

        if path.is_file() and "Mach-O" in output("file", "-b", str(path)):
            binaries.append(path)

    if executable not in binaries:
        raise ValueError(f"Missing Mach-O executable: {executable}")

    if output("lipo", "-archs", str(executable)).split() != [architecture]:
        raise ValueError("The application must match the requested native architecture")

    commands = {}
    for binary in binaries:
        slices = output("lipo", "-archs", str(binary)).split()
        if architecture not in slices:
            raise ValueError(f"Missing {architecture} slice: {binary}")

        commands[binary] = {item: load_commands(binary, item) for item in slices}

    main_rpaths = commands[executable][architecture][1]

    for binary, slices in commands.items():
        for slice_name, (dependencies, rpaths, minimums) in slices.items():
            if not minimums or any(version(item) > version(minimum) for item in minimums):
                raise ValueError(f"Deployment target exceeds {minimum}: {binary}: {slice_name}: {minimums}")

            search = [expand(item, binary, executable) for item in rpaths]
            search += [expand(item, executable, executable) for item in main_rpaths]

            if any(not path.is_absolute() or not inside(path.resolve(), root) for path in search):
                raise ValueError(f"External runtime search path: {binary}: {search}")

            for dependency in dependencies:
                if dependency.startswith(("/System/Library/", "/usr/lib/")):
                    continue

                if dependency.startswith("@rpath/"):
                    candidates = [directory / dependency[len("@rpath/"):] for directory in search]
                else:
                    candidates = [expand(dependency, binary, executable)]

                resolved = [path.resolve() for path in candidates if path.is_absolute() and path.is_file()]
                if not any(path in commands and slice_name in commands[path] for path in resolved):
                    raise ValueError(f"Unresolved or external dependency: {binary}: {slice_name}: {dependency}")

            print(f"{binary.relative_to(root)}: {slice_name}, minimum {', '.join(minimums)}")

    return binaries


def main():
    parser = argparse.ArgumentParser(description="Inspect and optionally ad hoc sign a relocated macOS distribution")
    parser.add_argument("root", type=Path)
    parser.add_argument("--executable", required=True, type=Path)
    parser.add_argument("--architecture", required=True, choices=["arm64", "x86_64"])
    parser.add_argument("--minimum", default="13.3")
    parser.add_argument("--sign", action="store_true")
    arguments = parser.parse_args()
    root = arguments.root.resolve()
    executable = root / arguments.executable
    binaries = inspect(root, executable, arguments.architecture, arguments.minimum)
    bundles = sorted(root.rglob("*.framework"), key=lambda path: len(path.parts), reverse=True)
    bundles += sorted(root.rglob("*.app"), key=lambda path: len(path.parts), reverse=True)

    if arguments.sign:
        for path in binaries + bundles:
            subprocess.run(["codesign", "--force", "--sign", "-", "--timestamp=none", str(path)], check=True)

    for path in binaries + bundles:
        subprocess.run(["codesign", "--verify", "--strict", str(path)], check=True)


if __name__ == "__main__":
    main()
