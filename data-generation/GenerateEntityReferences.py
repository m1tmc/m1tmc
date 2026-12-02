# SPDX-License-Identifier: MPL-2.0

import argparse
import copy
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import tempfile
import urllib.request
from pathlib import Path

import GenerateLegacyMappings as legacy


root = Path(__file__).resolve().parent.parent


def folder(release):
    return artifacts / release


def descriptor(name, classes):
    if name.endswith('[]'):
        return '[' + descriptor(name[:-2], classes)

    primitive = {'void': 'V', 'boolean': 'Z', 'byte': 'B', 'char': 'C', 'short': 'S', 'int': 'I', 'long': 'J', 'float': 'F', 'double': 'D'}

    return primitive.get(name) or 'L' + classes.get(name, name).replace('.', '/') + ';'


def bridge(definitions, release, baseline):
    legacy.verify_mapping_sources(artifacts, release, definitions['releases'][release])
    legacy.verify_mapping_sources(artifacts, baseline, definitions['releases'][baseline])

    base = legacy.selection_mappings(artifacts, definitions, baseline)
    target = legacy.selection_mappings(artifacts, definitions, release)
    by_name = {v['name']: k for k, v in base.items()}

    def owner(name):
        return target[by_name[name]]['name']

    def member(name, kind, value, signature=None):
        identity = by_name[name]
        matches = [
            candidate for candidate in base[identity]['members']
            if candidate[0] == kind and
            candidate[2] == value and
            (signature is None or candidate[1] == signature or (signature.endswith(')') and candidate[1].startswith(signature)))
        ]

        if len(matches) != 1:
            raise ValueError(('Unresolved bridge member', release, name, value, signature, matches))

        resolved = [m for m in target[identity]['members'] if m[0] == kind and m[3] == matches[0][3]]

        if len(resolved) != 1:
            raise ValueError(('Unresolved target member', release, name, value, resolved))

        return [owner(name), resolved[0][2], resolved[0][1]]

    return (base, target, by_name, owner, member)


def historical(definitions, release, metadata):
    current = definitions['releases'][release]
    baseline = current.get('selection_bridge') or ('1.7.10' if current['protocol'] < 47 else '1.8.9')
    base, target, by_name, owner, member = bridge(definitions, release, baseline)

    previous = definitions['releases'][baseline]
    entry = copy.deepcopy(current)
    entry['server_sha1'] = metadata['downloads']['server']['sha1']

    if previous['protocol'] < 393:
        entry['classes'] = {'entity': owner(previous['classes']['entity'])}
        entry['methods'] = {k: member(v[0], 'm', v[1], v[2]) for k, v in previous['methods'].items() if k in ['bootstrap', 'entity_create', 'entity_name']}
        entry['fields'] = {k: member(v[0], 'f', v[1])[:2] for k, v in previous['fields'].items() if k in ['width', 'height']}

        return {'releases': {release: entry}}

    entry['flattened'] = True
    entry['classes'] = {k: owner(v) for k, v in previous['classes'].items() if by_name.get(v) in target}
    entry['methods'] = {k: member(v[0], 'm', v[1], v[2]) for k, v in previous['methods'].items() if k in ['bootstrap', 'entity_create', 'entity_id'] and by_name.get(v[0]) in target}
    entry['fields'] = {k: member(v[0], 'f', v[1])[:2] for k, v in previous['fields'].items() if k in ['width', 'height']}
    entry['members'] = {}

    if 'net.minecraft.core.Registry' not in entry['classes']:
        entity_identity = by_name[previous['methods']['entity_create'][0]]
        entity_type = target[entity_identity]
        registries = target['net/minecraft/class_1943']

        raw = {v['name']: v for v in legacy.read_tiny(folder(release) / 'intermediary.tiny').values()}
        entity_type = raw[entity_type['name']]
        registries = raw[registries['name']]

        field = [v for v in entity_type['members'] if v[0] == 'f' and v[1] == 'L' + registries['name'] + ';']
        key = [v for v in entity_type['members'] if v[0] == 'm' and v[1].startswith('(L' + entity_type['name'] + ';)L')]
        index = [v for v in registries['members'] if v[0] == 'm' and v[1] == '(Ljava/lang/Object;)I']

        if len(field) != 1 or len(key) != 1 or len(index) != 1:
            raise ValueError('Unverified self-owned entity registry')

        entry['fields']['entity_registry'] = [entity_type['name'], field[0][2]]
        entry['methods']['entity_key'] = [entity_type['name'], key[0][2], key[0][1]]
        entry['methods']['entity_id'] = [registries['name'], index[0][2], index[0][1]]

        return {'releases': {release: entry}}

    for name, value in previous['members'].items():
        if not name.startswith('net.minecraft.core.Registry/'):
            continue

        cls, declaration = name.split('/', 1)
        signature = None

        if '(' in declaration:
            args = declaration.split('(', 1)[1][:-1]
            signature = '(' + ''.join((descriptor(a, previous['classes']) for a in args.split(',') if a)) + ')'

        entry['members'][name] = member(previous['classes'][cls], 'm' if signature else 'f', value, signature)[1]

    return {'releases': {release: entry}}


def official(definitions, release):
    baseline = definitions['releases'][release]['official_selection_bridge']
    base, target, by_name, owner, member = bridge(definitions, release, baseline)
    classes = {}
    declarations = {}
    current = None

    for line in (folder(baseline) / 'client.txt').read_text().splitlines():
        if line.startswith('#') or ' -> ' not in line:
            continue

        left, right = line.strip().split(' -> ')

        if not line.startswith(' '):
            current = left
            classes[current] = right[:-1]
        else:
            left = re.sub('^(?:\\d+:\\d+:)+', '', left)
            left = re.sub(':\\d+(?::\\d+)?$', '', left)
            declarations.setdefault(current, []).append((left, right))

    lines = []

    for cls, value in classes.items():
        if value not in by_name or by_name[value] not in target:
            continue

        lines.append(cls + ' -> ' + owner(value) + ':')

        for decl, name in declarations.get(cls, []):
            result, signature = decl.split(' ', 1)
            kind = 'm' if '(' in signature else 'f'
            desc = descriptor(result, classes)

            if kind == 'm':
                args = signature.split('(', 1)[1][:-1]
                desc = '(' + ''.join((descriptor(a, classes) for a in args.split(',') if a)) + ')' + desc

            try:
                resolved = member(value, kind, name, desc)
            except (ValueError, KeyError):
                continue

            lines.append('    ' + decl + ' -> ' + resolved[1])

    return '\n'.join(lines) + '\n'


def bounded_bytes(path, limit):
    if not path.is_file():
        raise ValueError(f'Missing artifact: {path}')

    with path.open('rb') as source:
        data = source.read(limit + 1)

    if len(data) > limit:
        raise ValueError(f'Artifact exceeds its size limit: {path}')

    return data


def release_metadata(release, pin):
    candidates = [folder(release) / 'version.json']

    if cache:
        candidates.extend(cache / (sha + '.json') for sha in pin['metadata_sha1'])

    for candidate in candidates:
        if not candidate.is_file():
            continue

        raw = bounded_bytes(candidate, 2 * 1024 * 1024)
        sha = hashlib.sha1(raw).hexdigest()

        if sha not in pin['metadata_sha1']:
            continue

        metadata = json.loads(raw)

        if (metadata['id'] != release or
            metadata['downloads']['client']['sha1'] != pin['client_sha1'] or
            metadata['downloads']['server']['sha1'] != pin['server_sha1']):
            raise ValueError(f'Metadata identity mismatch for {release}')

        return metadata, sha

    raise ValueError(f'No pinned local version metadata for {release}')


def mapping_bytes(release, pin, metadata):
    definitions = {'releases': registry}
    entry = registry[release]

    if pin['protocol'] < 477:
        if 'classes' in entry:
            return (root / 'data-generation/LegacyGeometryMappings.json').read_bytes().replace(b'\r\n', b'\n')

        adapter = historical(definitions, release, metadata)
        return json.dumps(adapter).encode()

    if 'official_selection_bridge' in entry:
        return official(definitions, release).encode()

    official_mapping = metadata['downloads'].get('client_mappings')

    if official_mapping is None:
        return b''

    if official_mapping['sha1'] != pin['mappings_sha1']:
        raise ValueError(f'Official mappings identity mismatch for {release}')

    expected_sha256 = next(source['source_sha256'] for source in entry['sources'] if source.get('file') == 'client.txt')

    candidates = [folder(release) / 'client.txt']

    if cache:
        candidates.append(cache / (official_mapping['sha1'] + '.txt'))

    for candidate in candidates:
        if candidate.is_file():
            raw = bounded_bytes(candidate, 32 * 1024 * 1024)

            if len(raw) == official_mapping['size'] and hashlib.sha256(raw).hexdigest() == expected_sha256:
                return raw

    raise ValueError(f'No pinned local client mappings for {release}')


def stage_jar(source, destination, size, sha1, sha256=None):
    if not source.is_file() or not 0 < size <= 128 * 1024 * 1024:
        raise ValueError(f'Missing or oversized runtime artifact: {source}')

    digest1 = hashlib.sha1()
    digest256 = hashlib.sha256()
    remaining = size

    with source.open('rb') as input_file, destination.open('xb') as output_file:
        while remaining and (chunk := input_file.read(min(remaining, 65536))):
            digest1.update(chunk)
            digest256.update(chunk)
            output_file.write(chunk)
            remaining -= len(chunk)

        if (remaining or
            input_file.read(1) or
            digest1.hexdigest() != sha1 or
            (sha256 is not None and digest256.hexdigest() != sha256)):
            raise ValueError(f'Runtime artifact checksum mismatch: {source}')

    return destination


def allowed_library(library):
    if 'rules' not in library:
        return True

    system = platform.system()
    if system == 'Darwin':
        version = platform.mac_ver()[0]
    elif system == 'Windows':
        version = platform.version()
    else:
        version = platform.release()

    system = {'Windows': 'windows', 'Darwin': 'osx'}.get(system, 'linux')
    allowed = False

    for rule in library['rules']:
        if 'features' in rule:
            continue

        target = rule.get('os', {})
        if (target.get('name', system) == system and
            re.fullmatch(target.get('arch', '.*'), platform.machine()) and
            re.fullmatch(target.get('version', '.*'), version)):
            allowed = rule['action'] == 'allow'

    return allowed


def stage_libraries(release, metadata, destination):
    dependencies = {}

    for library in metadata['libraries']:
        artifact = library.get('downloads', {}).get('artifact')

        if artifact and '-natives-' not in artifact['path'] and allowed_library(library):
            dependencies[artifact['path']] = artifact

    listed = {}
    listing = folder(release) / 'classpath.txt'

    if not libraries and listing.is_file():
        for entry in bounded_bytes(listing, 128 * 1024).decode().strip().split(os.pathsep):
            if not entry:
                continue

            source = folder(release) / entry
            matches = [path for path in dependencies if Path(path).name == source.name]

            if len(matches) != 1:
                raise ValueError(f'Library is absent or ambiguous in pinned release metadata: {source}')

            listed[matches[0]] = source

    staged = []

    for path, artifact in dependencies.items():
        relative = Path(path)
        if relative.is_absolute() or '..' in relative.parts or '\\' in path or ':' in path:
            raise ValueError(f'Invalid release library path: {path}')

        if not 0 < artifact['size'] <= 128 * 1024 * 1024 or not re.fullmatch('[0-9a-f]{40}', artifact['sha1']):
            raise ValueError(f'Invalid release library identity or size: {path}')

        source = libraries / path if libraries else listed.get(path, folder(release) / 'libraries' / path)
        target = destination / f'library-{len(staged)}.jar'

        if source.is_file():
            staged.append(stage_jar(source, target, artifact['size'], artifact['sha1']))
            continue

        if not download_libraries:
            raise ValueError(f'Missing release library: {path}. Supply --libraries or use --download-libraries to acquire verified dependencies.')

        url = artifact['url']
        if not url.startswith('https://libraries.minecraft.net/'):
            raise ValueError(f'Invalid official library URL: {url}')

        source.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='library-', dir=source.parent) as temporary:
            downloaded = Path(temporary) / 'download.jar'
            with urllib.request.urlopen(url, timeout=30) as response:
                with downloaded.open('xb') as output:
                    remaining = artifact['size'] + 1
                    while remaining and (chunk := response.read(min(remaining, 65536))):
                        output.write(chunk)
                        remaining -= len(chunk)

            staged.append(stage_jar(downloaded, target, artifact['size'], artifact['sha1']))
            downloaded.replace(source)

    return staged


def extractor_sha256():
    sources = root / 'data-generation'
    names = ['ExtractGeometry.java', 'GenerateEntityReferences.py', 'GenerateLegacyMappings.py', 'LegacyGeometryMappings.json']
    hashes = ''.join(hashlib.sha256((sources / name).read_bytes()).hexdigest() for name in names)

    return hashlib.sha256(hashes.encode('ascii')).hexdigest()


def java_environment():
    environment = os.environ.copy()

    for variable in ('JAVA_TOOL_OPTIONS', '_JAVA_OPTIONS', 'JDK_JAVA_OPTIONS'):
        environment.pop(variable, None)

    return environment


def geometry_java(required):
    if java:
        candidates = [java]
    else:
        candidates = []
        if os.environ.get('JAVA_HOME'):
            candidates.append(str(Path(os.environ['JAVA_HOME']) / 'bin' / ('java.exe' if os.name == 'nt' else 'java')))

        for path in os.environ.get('PATH', '').split(os.pathsep):
            candidate = shutil.which('java', path=path)
            if candidate and candidate not in candidates:
                candidates.append(candidate)

    for candidate in candidates:
        try:
            result = subprocess.run([candidate, '--list-modules'], capture_output=True, text=True, timeout=10, env=java_environment())
        except (OSError, subprocess.SubprocessError):
            continue

        match = re.search(r'^jdk\.compiler@(\d+)', result.stdout, re.MULTILINE)
        if result.returncode == 0 and match and int(match[1]) >= required:
            return candidate

    raise ValueError(f'Geometry extraction requires a JDK {required} or newer with jdk.compiler. Supply --java or configure JAVA_HOME/PATH.')


def extract(release, destination):
    pin = pins[release]
    protocol = pin['protocol']
    metadata, metadata_sha = release_metadata(release, pin)
    requirement = metadata.get('javaVersion', {}).get('majorVersion', 8)
    if not isinstance(requirement, int) or requirement <= 0:
        raise ValueError('Invalid release Java requirement')

    runtime = geometry_java(max(17, requirement))
    mapping = mapping_bytes(release, pin, metadata)
    mapping_sha = hashlib.sha1(mapping).hexdigest()

    if mapping_sha != pin['mappings_sha1']:
        raise ValueError(f'Effective extractor mapping checksum mismatch for {release}')

    client = stage_jar(folder(release) / 'client.jar', destination / 'client.jar', metadata['downloads']['client']['size'], pin['client_sha1'], pin['runtime_sha256'])
    classpath = [client, *stage_libraries(release, metadata, destination)]

    mapping_file = destination / 'mappings'
    mapping_file.write_bytes(mapping)

    provenance = {
        'release': release,
        'protocol': protocol,
        'server_sha1': pin['server_sha1'],
        'mappings_sha1': mapping_sha,
        'metadata_sha1': metadata_sha,
        'runtime_sha256': pin['runtime_sha256'],
        'client_sha1': pin['client_sha1']
    }

    provenance_file = destination / 'provenance.json'
    provenance_file.write_text(json.dumps(provenance), encoding='utf-8')

    source = destination / 'com/m1tmc/geometry/ExtractGeometry.java'
    source.parent.mkdir(parents=True)
    shutil.copyfile(root / 'data-generation/ExtractGeometry.java', source)

    report_file = destination / 'EntityGeometry.json'
    args = [
        runtime,
        '-Djava.awt.headless=true',
        '-Xmx512m',
        '-cp',
        os.pathsep.join(map(str, classpath)),
        str(source),
        release,
        str(protocol),
        str(mapping_file),
        str(provenance_file),
        str(report_file)
    ]

    if protocol < 477:
        identities = entities['registries'][entities['protocols'][str(protocol)]]['entities']
        request = {'release': release, 'protocol': protocol, 'entities': identities}
        request_file = destination / 'request.json'
        request_file.write_text(json.dumps(request), encoding='utf-8')
        args.append(str(request_file))

    args.append('--entities')
    subprocess.run(args, check=True, timeout=90, cwd=destination, env=java_environment())

    return report_file


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='Generate exact-release entity references from acquired artifacts, optionally acquiring missing official libraries.')
    parser.add_argument('--artifacts', type=Path, help='Existing per-release client.jar, version.json and pinned mapping sources')
    parser.add_argument('--cache', type=Path, help='Existing checksum-named official metadata and client mappings')
    parser.add_argument('--libraries', type=Path, help='Existing library directory using the paths in release metadata')
    parser.add_argument('--download-libraries', action='store_true', help='Acquire missing official libraries into --libraries or the per-release libraries directory; verify metadata sizes and hashes')
    parser.add_argument('--java', help='JDK 17+ or the JDK version required by this release')
    parser.add_argument('--reports', type=Path, help='Export reports for offline reference generation')
    parser.add_argument('--install', type=Path, metavar='M1TMC-GEOMETRY', help='Publish into the per-user entity reference cache')
    parser.add_argument('--resolve-bridge', type=Path, help=argparse.SUPPRESS)
    parser.add_argument('--legacy-pins', type=Path, help=argparse.SUPPRESS)
    parser.add_argument('--version-metadata', type=Path, help=argparse.SUPPRESS)
    parser.add_argument('releases', nargs='*')
    args = parser.parse_args()

    if args.resolve_bridge:
        if not args.artifacts or not args.legacy_pins or not args.version_metadata or len(args.releases) != 1:
            parser.error('bridge resolution requires exact release metadata and mapping inputs')

        artifacts = args.artifacts
        release = args.releases[0]
        definitions = json.loads(args.legacy_pins.read_text(encoding='utf-8'))
        metadata = json.loads(args.version_metadata.read_text(encoding='utf-8'))
        entry = definitions['releases'][release]

        if 'official_selection_bridge' in entry:
            mapping = official(definitions, release)
        else:
            mapping = json.dumps(historical(definitions, release, metadata))

        args.resolve_bridge.write_bytes(mapping.encode())
        raise SystemExit(0)

    if args.install and (not args.artifacts or not args.releases or args.reports):
        parser.error('--install requires --artifacts and explicit releases')

    if not args.install and not args.reports:
        parser.error('choose --install or --reports')

    registry = json.loads((root / 'data-generation/LegacyGeometryMappings.json').read_text(encoding='utf-8'))['releases']
    pins = json.loads((root / 'data-generation/EntityReferenceSources.json').read_text(encoding='utf-8'))['releases']
    entities = json.loads((root / 'src/protocol/data/EntityTypes.json').read_text(encoding='utf-8'))

    artifacts = args.artifacts.resolve() if args.artifacts else None
    cache = args.cache.resolve() if args.cache else None
    libraries = args.libraries.resolve() if args.libraries else None
    download_libraries = args.download_libraries
    java = str(Path(args.java).resolve()) if args.java and Path(args.java).is_file() else args.java

    fingerprint = extractor_sha256()

    if artifacts:
        for release in args.releases or registry:
            if release not in pins:
                parser.error(f'unsupported exact release: {release}')

            try:
                if args.install:
                    tool = str(args.install.resolve())
                    status = subprocess.run([tool, 'entity-reference-status', str(pins[release]['protocol']), release], capture_output=True, timeout=10, text=True)

                    if status.returncode == 0 and status.stdout.strip() == fingerprint:
                        print(f'Minecraft {release} entity references are already cached.', flush=True)
                        continue

                with tempfile.TemporaryDirectory(prefix='m1tmc-entity-reference-') as temporary:
                    report = extract(release, Path(temporary))

                    if args.install:
                        subprocess.run([tool, 'publish-entity-reference', str(report), fingerprint], check=True, timeout=10)
                        print(f'Minecraft {release} entity references generated and cached.', flush=True)
                    else:
                        destination = args.reports / release / report.name
                        destination.parent.mkdir(parents=True, exist_ok=True)
                        shutil.copyfile(report, destination)
                        print(destination, flush=True)
            except (ValueError, KeyError, OSError, subprocess.SubprocessError) as error:
                parser.exit(1, f'{release}: {error}\n')
