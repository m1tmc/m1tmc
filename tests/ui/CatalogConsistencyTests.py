# SPDX-License-Identifier: MPL-2.0

import argparse
import json
from pathlib import Path
import re
import sys


TOKEN = re.compile(r'//[^\n]*|/\*[\s\S]*?\*/|R"([^ ()\\\t\r\n]*)\([\s\S]*?\)\1"|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|[a-zA-Z_][a-zA-Z_0-9]*|[^\s]')
KEY = re.compile(r'(cli|tui)\.[a-z0-9_.]+')
PARAMETER = re.compile(r'\{([a-zA-Z_][a-zA-Z_0-9]*)\}')

DYNAMIC_KEYS = {
    ('CaptureComparison.cpp', 'label'): r'cli.compare.(left|right)',
    ('CaptureInspection.cpp', 'label'): r'cli.capture.packet_(original|result|replacement)',
    ('FingerprintInspection.cpp', 'label'): r'cli.fingerprint.packet.source_(request|first|last)',
    ('PacketFields.cpp', 'structure_message(decoded.status)'): r'cli.packet.structure_.*',
    ('FingerprintComparison.cpp', 'side'): r'cli.fingerprint.comparison.(before|after)_snapshot',
    ('FingerprintComparison.cpp', 'string(side)+"_error"'): r'cli.fingerprint.comparison.(before|after)_snapshot_error',
    ('FingerprintComparison.cpp', 'name'): r'cli.fingerprint.comparison.side_(before|after)',
    ('TuiModelView.cpp', 'sending_key'): r'tui.model.phase_(forward_only|sending_ready|sending_unavailable)',
    ('TuiModelView.cpp', 'connection_key'): r'tui.model.connection_(2|selected|selected_last_observed|last_observed)',
    ('TuiModelView.cpp', 'origin_key'): r'tui.model.bytes_(received_traffic|injected_packet)_to_(client|server)',
    ('TuiModelView.cpp', 'memory_key'): r'tui.model.(pin_memory|history_memory_summary)',
    ('TuiByteInspectorView.cpp', 'edit_key'): r'tui.byteinspector.(no_unsaved_changes|unsaved_local_bytes)_(insert|overwrite)_nibble_(low|high)',
    ('TuiDocumentEditor.cpp', 'packet_key'): r'tui.documenteditor.(c2s|s2c)_id_protocol_bytes',
    ('CaptureBrowserView.cpp', 'index_key'): r'tui.capturebrowser.matches_records.*',
    ('TuiConnection.cpp', 'view.label_key'): r'tui.preferences.(packets_.*|repeater|interception|entities|server|scripts|runs|status|logs|byte_inspector)',
    ('TuiConnection.cpp', 'pane_views[static_cast<size_t>(pane_index)].label_key'): r'tui.preferences.(packets_.*|repeater|interception|entities|server|scripts|runs|status|logs|byte_inspector)',
    ('TuiEntitiesView.cpp', 'lifetime_key'): r'tui.entities.(open|all_retained)_lifetimes_matches_filter(_any)?',
    ('TuiEntitiesView.cpp', 'distance_key'): r'tui.entities.distance_(snapshot|observed)',
    ('TuiFingerprintView.cpp', 'coverage_key'): r'tui.fingerprint.(partial_evidence_coverage|retained_evidence)_collector_totals_all_sessions_rows_evicted.*',
    ('TuiPacketCatalog.cpp', 'reference_key'): r'tui.packetcatalog.reference_(following|manual)',
    ('TuiRepeaterView.cpp', 'draft_key'): r'tui.repeater.draft_session_(unchanged|modified_locally)_(send_unavailable|ready_to_review_send)',
    ('TuiRepeaterView.cpp', 'source_key'): r'tui.repeater.(template|packet)_source',
    ('TuiRepeaterView.cpp', 'confirmation_key'): r'tui.repeater.send_draft_to_(server|client)',
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def unique_object(items):
    result = {}

    for key, value in items:
        require(key not in result, f"Duplicate JSON key: {key}")
        result[key] = value

    return result


def parameters(pattern):
    require(isinstance(pattern, str) and pattern, "Messages and plural forms must be nonempty strings")
    remainder = PARAMETER.sub('', pattern)
    require('{' not in remainder and '}' not in remainder, f"Invalid named parameter in {pattern!r}")

    return set(PARAMETER.findall(pattern))


def read_catalog(file, english=None):
    require(file.stat().st_size <= 1024 * 1024, f"Catalog exceeds 1 MiB: {file}")
    document = json.loads(file.read_text(encoding='utf-8'), object_pairs_hook=unique_object)
    require(set(document) == {'language', 'plural_rule', 'messages'}, f"Invalid catalog fields: {file}")
    require(document['language'] == file.stem, f"Language must match filename: {file}")
    require(re.fullmatch(r'[a-z0-9]+(?:-[a-z0-9]+)*', file.stem) and len(file.stem) <= 35, f"Invalid language tag: {file}")
    rule = document['plural_rule']
    require(rule in ('one-other', 'other'), f"Unsupported plural rule: {file}")
    messages = document['messages']
    require(isinstance(messages, dict), f"Messages must be an object: {file}")

    for key, entry in messages.items():
        require(KEY.fullmatch(key), f"Invalid message key: {key}")

        if english is not None:
            require(key in english, f"Unknown message key: {key}")
            require(isinstance(entry, dict) == isinstance(english[key], dict), f"Incorrect message type: {key}")

        forms = entry.values() if isinstance(entry, dict) else [entry]

        if isinstance(entry, dict):
            require(set(entry) == ({'one', 'other'} if rule == 'one-other' else {'other'}), f"Invalid plural forms: {key}")

        names = [parameters(form) for form in forms]
        require(all(value == names[0] for value in names), f"Inconsistent plural parameters: {key}")

        if english is not None:
            source = english[key]
            source = source['other'] if isinstance(source, dict) else source
            require(names[0] == parameters(source), f"Incorrect translation parameters: {key}")

    return document


def split_arguments(tokens):
    arguments = [[]]
    depth = 0

    for token in tokens:
        if token in ('(', '{', '['):
            depth += 1
        elif token in (')', '}', ']'):
            depth -= 1

        if token == ',' and depth == 0:
            arguments.append([])
        else:
            arguments[-1].append(token)

    return arguments


def check_sources(source, messages):
    references = set()
    calls = 0
    dynamic = []

    for file in sorted((source / 'src').rglob('*')):
        if file.suffix not in ('.cpp', '.hpp'):
            continue

        tokens = [match.group() for match in TOKEN.finditer(file.read_text(encoding='utf-8')) if not match.group().startswith(('//', '/*'))]
        references.update(token[1:-1] for token in tokens if token.startswith('"') and KEY.fullmatch(token[1:-1]))

        for index in range(len(tokens) - 6):
            if tokens[index:index + 6] != ['community_messages', '(', ')', '.', 'text', '(']:
                continue

            end = index + 6
            depth = 1

            while depth:
                require(end < len(tokens), f"Unclosed localization call: {file}")
                depth += (tokens[end] == '(') - (tokens[end] == ')')
                end += 1

            arguments = split_arguments(tokens[index + 6:end - 1])
            key = arguments[0][0][1:-1] if len(arguments[0]) == 1 and arguments[0][0].startswith('"') else None

            literal = key is not None

            if key is None:
                identity = (file.name, ''.join(arguments[0]))
                require(identity in DYNAMIC_KEYS, f"Unreviewed dynamic localization call: {file}: {identity[1]}")
                dynamic.append(identity)
                candidates = [key for key in messages if re.fullmatch(DYNAMIC_KEYS[identity], key)]
                require(candidates, f"Empty dynamic message family: {identity}")
            else:
                candidates = [key]
                calls += 1

            supplied = set()

            if len(arguments) > 1:
                pairs = arguments[1]
                supplied = {pairs[i + 1][1:-1] for i in range(len(pairs) - 2) if pairs[i] == '{' and pairs[i + 1].startswith('"') and pairs[i + 2] == ','}

            if len(arguments) == 3:
                supplied.add('count')

            for key in candidates:
                require(key in messages, f"Missing message {key}: {file}")
                entry = messages[key]
                required = parameters(entry['other'] if isinstance(entry, dict) else entry)
                require(not literal or supplied <= required | ({'count'} if isinstance(entry, dict) else set()), f"Unexpected parameters for {key}: {file}")
                require(required <= supplied, f"Missing parameters {required - supplied} for {key}: {file}")
                require(len(arguments) == 3 if isinstance(entry, dict) else len(arguments) < 3, f"Incorrect plural call: {key}: {file}")

    references.update({'cli.fingerprint.comparison.before_snapshot_error', 'cli.fingerprint.comparison.after_snapshot_error'})
    require(references == set(messages), f"Catalog/source mismatch: missing={sorted(references - set(messages))}; obsolete={sorted(set(messages) - references)}")

    require(set(dynamic) == set(DYNAMIC_KEYS), "Obsolete dynamic localization call inventory")

    return calls, len(dynamic)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--source', type=Path, default=Path(__file__).resolve().parents[2])
    parser.add_argument('--embedded', type=Path)
    parser.add_argument('--catalog', type=Path)
    options = parser.parse_args()
    canonical_file = options.source / 'translations/en.json'
    canonical = read_catalog(canonical_file)
    require(canonical['plural_rule'] == 'one-other', 'Canonical English must use one-other')
    messages = canonical['messages']

    for file in sorted((options.source / 'translations').glob('*.json')):
        read_catalog(file, messages)

    if options.catalog:
        read_catalog(options.catalog, messages)

    if options.embedded:
        header = options.embedded.read_text(encoding='utf-8')
        initializer = header.split('ENGLISH_CATALOG_DATA[] = {', 1)[1].split('};', 1)[0]
        require(re.fullmatch(r"(?:\s*'\\x[0-9a-f]{2}',)+\s*", initializer), 'Embedded English must use individual byte character literals')
        embedded = bytes(int(value, 16) for value in re.findall(r"'\\x([0-9a-f]{2})'", initializer))
        require(embedded == canonical_file.read_bytes(), 'Embedded English differs from the canonical catalog; reconfigure the build')

    calls, dynamic = check_sources(options.source, messages)
    plurals = sum(isinstance(entry, dict) for entry in messages.values())
    print(f"Validated {len(messages)} messages ({plurals} plural), {calls} literal calls and {dynamic} dynamic calls")


if __name__ == '__main__':
    try:
        main()
    except (ValueError, KeyError, TypeError, IndexError, OSError) as error:
        sys.exit(str(error))
