# SPDX-License-Identifier: MPL-2.0

import argparse
import copy
import hashlib
import json
import math
import os
import re
import subprocess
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


def sources(definitions, release):
    legacy.verify_mapping_sources(artifacts, release, definitions['releases'][release])


def bridge(definitions, release, baseline):
    sources(definitions, release)
    sources(definitions, baseline)
    locations = artifacts
    base = legacy.selection_mappings(locations, definitions, baseline)
    target = legacy.selection_mappings(locations, definitions, release)
    by_name = {v['name']: k for k, v in base.items()}

    def owner(name):
        return target[by_name[name]]['name']

    def member(name, kind, value, signature=None):
        identity = by_name[name]
        matches = [m for m in base[identity]['members'] if m[0] == kind and m[2] == value and (signature is None or m[1] == signature or (signature.endswith(')') and m[1].startswith(signature)))]
        if len(matches) != 1:
            raise ValueError(('Unresolved bridge member', release, name, value, signature, matches))
        resolved = [m for m in target[identity]['members'] if m[0] == kind and m[3] == matches[0][3]]
        if len(resolved) != 1:
            raise ValueError(('Unresolved target member', release, name, value, resolved))
        return [owner(name), resolved[0][2], resolved[0][1]]
    return (base, target, by_name, owner, member)


def historical(definitions, release, metadata):
    baseline = definitions['releases'][release].get('selection_bridge') or ('1.7.10' if definitions['releases'][release]['protocol'] < 47 else '1.8.9')
    base, target, by_name, owner, member = bridge(definitions, release, baseline)
    previous = definitions['releases'][baseline]
    entry = copy.deepcopy(definitions['releases'][release])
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


def extract(release):
    p = registry[release]
    protocol = p['protocol']
    dest = output / release
    dest.mkdir(exist_ok=True)
    artifact_folder = artifacts / release
    client = artifact_folder / 'client.jar'
    data = client.read_bytes()
    if hashlib.sha1(data).hexdigest() != p['client_sha1'] or hashlib.sha256(data).hexdigest() != p['client_sha256']:
        raise ValueError('Client integrity mismatch')
    entry = cache / (release + '.json')
    if entry.exists():
        e = json.loads(entry.read_text())
        meta = cache / (e['sha1'] + '.json')
        if hashlib.sha1(meta.read_bytes()).hexdigest() != e['sha1']:
            raise ValueError('Metadata integrity mismatch')
    else:
        meta = artifact_folder / 'version.json'
    metadata = json.loads(meta.read_text())
    downloads = metadata['downloads']
    if p.get('metadata_sha1') and hashlib.sha1(meta.read_bytes()).hexdigest() != p['metadata_sha1']:
        raise ValueError('Pinned metadata mismatch')
    if downloads['client']['sha1'] != p['client_sha1']:
        raise ValueError('Metadata client mismatch')
    request = {'release': release, 'protocol': protocol, 'entities': entities['registries'][entities['protocols'][str(protocol)]]['entities']}
    (dest / 'request.json').write_text(json.dumps(request))
    is_historical = protocol < 477
    mapping = root / 'data-generation/LegacyGeometryMappings.json' if is_historical else cache / (downloads.get('client_mappings', {}).get('sha1', '') + '.txt')
    if is_historical and 'classes' not in p:
        mapping = dest / 'bridged-geometry.json'
        mapping.write_text(json.dumps(historical({'releases': registry}, release, metadata)))
    if 'official_selection_bridge' in p:
        mapping = dest / 'client-bridge.txt'
        mapping.write_text(official({'releases': registry}, release))
    mapping_sha = hashlib.sha1(mapping.read_bytes()).hexdigest() if mapping.exists() else hashlib.sha1(b'').hexdigest()
    if not is_historical and 'official_selection_bridge' not in p and ('client_mappings' in downloads) and (mapping_sha != downloads['client_mappings']['sha1']):
        raise ValueError('Mappings integrity mismatch')
    if not mapping.exists():
        mapping = dest / 'empty-mappings.txt'
        mapping.write_text('')
    provenance = {'release': release, 'protocol': protocol, 'server_sha1': downloads['server']['sha1'], 'mappings_sha1': mapping_sha, 'metadata_sha1': hashlib.sha1(meta.read_bytes()).hexdigest(), 'runtime_sha256': p['client_sha256'], 'client_sha1': p['client_sha1']}
    (dest / 'provenance.json').write_text(json.dumps(provenance))
    libraries = (artifact_folder / 'classpath.txt').read_text().strip()
    cp = os.pathsep.join([str(client), libraries, str(root / 'agent/build/libs/m1tmc-agent.jar')])
    args = [java, '-Djava.awt.headless=true', '-Xmx512m', '-cp', cp, str(root / 'data-generation/ExtractGeometry.java'), release, str(protocol), str(mapping), str(dest / 'provenance.json'), str(dest / 'EntityGeometry.json')]
    if is_historical:
        args += [str(dest / 'request.json')]
    args += ['--entities']
    run = subprocess.run(args, capture_output=True, text=True, timeout=90, cwd=dest)
    if run.returncode:
        raise ValueError(run.stdout + run.stderr)
    return dest / 'EntityGeometry.json'


def bundle(reports):
    references = {'format': 1, 'source': 'Exact client runtime registries extracted by data-generation/ExtractGeometry.java', 'notice': 'Reference measurements only; runtime poses, scale, age and specialized placement may differ.', 'generator_sha256': hashlib.sha256((root / 'data-generation/ExtractGeometry.java').read_bytes()).hexdigest(), 'releases': {}, 'tables': {}}
    for release, pin in registry.items():
        path = reports / release / 'EntityGeometry.json'
        report = json.loads(path.read_text())
        if report['release'] != release or report['protocol'] != pin['protocol'] or report['runtime_sha256'] != pin['client_sha256']:
            raise ValueError('Entity report identity mismatch: ' + release)
        provenance = report['provenance']
        if provenance.get('client_sha1') != pin['client_sha1'] or provenance['runtime_sha256'] != pin['client_sha256']:
            raise ValueError('Entity report provenance mismatch: ' + release)
        if pin.get('metadata_sha1') and provenance['metadata_sha1'] != pin['metadata_sha1']:
            raise ValueError('Entity report metadata mismatch: ' + release)
        names = entities['registries'][entities['protocols'][str(pin['protocol'])]]
        valid = set(names['entities'].values()) | set(names['objects'].values()) | {'player'}
        dimensions = report['dimensions']
        if not dimensions:
            raise ValueError('Empty entity report: ' + release)
        for name, value in dimensions.items():
            if name not in valid or len(value) != 2 or any((not math.isfinite(v) or v < 0 or v > 128 for v in value)):
                raise ValueError('Invalid entity reference: ' + release + '/' + name)
        table = hashlib.sha256(json.dumps(dimensions, sort_keys=True, separators=(',', ':')).encode()).hexdigest()
        references['tables'][table] = dimensions
        references['releases'][release] = {'protocol': pin['protocol'], 'table': table, 'report_sha256': hashlib.sha256(path.read_bytes()).hexdigest(), 'provenance': provenance}
    entities['reference_geometry'] = references
    (root / 'src/protocol/data/EntityTypes.json').write_text(json.dumps(entities, indent=2) + '\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='Extract and bundle verified exact-release entity reference dimensions using existing geometry adapters.')
    parser.add_argument('--artifacts', type=Path, help='Verified per-release client.jar, version.json, classpath.txt and pinned mapping sources')
    parser.add_argument('--cache', type=Path, help='Existing verified official metadata and mapping cache')
    parser.add_argument('--java', default='java', help='JDK with source-launch support for ExtractGeometry.java')
    parser.add_argument('--reports', required=True, type=Path)
    parser.add_argument('--bundle', action='store_true', help='Validate and embed complete exact-release reports')
    parser.add_argument('releases', nargs='*')
    args = parser.parse_args()
    registry = json.loads((root / 'data-generation/LegacyGeometryMappings.json').read_text())['releases']
    entities = json.loads((root / 'src/protocol/data/EntityTypes.json').read_text())
    artifacts, cache, java, output = (args.artifacts, args.cache, args.java, args.reports)
    if args.artifacts:
        if not args.cache:
            parser.error('--artifacts requires --cache')
        output.mkdir(parents=True, exist_ok=True)
        for release in args.releases or registry:
            print(extract(release), flush=True)
    if args.bundle:
        bundle(args.reports)
