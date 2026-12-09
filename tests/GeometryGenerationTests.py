# SPDX-License-Identifier: MPL-2.0

import argparse
import hashlib
import importlib.util
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch


sys.dont_write_bytecode = True

sources = Path(__file__).resolve().parents[1] / 'data-generation'
sys.path.insert(0, str(sources))
spec = importlib.util.spec_from_file_location('generation', sources / 'GenerateEntityReferences.py')
generation = importlib.util.module_from_spec(spec)
spec.loader.exec_module(generation)

parser = argparse.ArgumentParser(add_help=False)
parser.add_argument('--java')
parser.add_argument('--vanilla-artifacts', type=Path, help='Run eye-height regressions using local 1.20.2 and 1.21.8 server bundles and official mappings')
arguments, test_arguments = parser.parse_known_args()
java = arguments.java


class GeometryGenerationTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='geometry setup ')
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        generation.artifacts = self.root / 'artifacts'
        generation.libraries = self.root / 'libraries'
        generation.download_libraries = False
        self.output = self.root / 'output'
        self.output.mkdir()
        self.data = b'verified library'
        self.artifact = {
            'path': 'example/library/2/library-2.jar',
            'size': len(self.data),
            'sha1': hashlib.sha1(self.data).hexdigest(),
            'url': 'https://libraries.minecraft.net/example/library/2/library-2.jar'
        }
        self.library = {'downloads': {'artifact': self.artifact}}
        self.metadata = {'libraries': [self.library]}

    def install_library(self):
        source = generation.libraries / self.artifact['path']
        source.parent.mkdir(parents=True, exist_ok=True)
        source.write_bytes(self.data)

        return source

    def extract_vanilla_eyes(self, release, protocol):
        artifacts = arguments.vanilla_artifacts.resolve() / release
        metadata = (artifacts / 'version.json').read_bytes()
        downloads = json.loads(metadata)['downloads']

        subprocess.run([
            java,
            str(sources / 'GeometrySetup.java'),
            '--stage', str(self.output),
            str(artifacts / 'server.jar'),
            str(self.root / 'validator'),
            str(sources / 'ExtractGeometry.java'),
            str(artifacts / 'mappings.txt'),
            release, str(protocol),
            downloads['server']['sha1'],
            downloads['server_mappings']['sha1'],
            hashlib.sha1(metadata).hexdigest()
        ], check=True, cwd=self.root, timeout=90)

        self.assertTrue((self.output / 'WorldGeometry.json.gz').is_file())
        report = json.loads((self.output / 'EntityGeometry.json').read_text())
        self.assertEqual(report['eye_height_version'], 1)

        return report['eye_heights']

    @unittest.skipUnless(java and arguments.vanilla_artifacts, 'Requires local vanilla artifacts and a JDK')
    def test_vanilla_eye_height_dispatch(self):
        eyes = self.extract_vanilla_eyes('1.21.8', 772)

        self.assertEqual(eyes['bat']['adult']['0'], [0.45, True])
        self.assertEqual(eyes['cod']['adult']['3'], [0.195, True])
        self.assertEqual(eyes['enderman']['adult']['0'], [2.55, True])
        self.assertEqual(eyes['item_frame']['adult']['0'], [0, False])
        self.assertEqual(eyes['sheep']['baby']['0'], [0.6175, True])
        self.assertEqual(eyes['zombie']['baby']['0'], [0.93, True])
        self.assertNotIn('baby', eyes['frog'])
        self.assertNotIn('baby', eyes['parrot'])

        player = eyes['player']['adult']
        self.assertEqual(player['2'], [0.2, False])
        self.assertEqual(player['3'], [0.4, True])
        self.assertEqual(player['5'], [1.27, True])

        salmon = eyes['salmon']
        self.assertNotIn('0', salmon['adult'])
        self.assertEqual(salmon['variant_serializer'], 'int')
        self.assertEqual(salmon['variants']['0']['3'], [0.13, True])
        self.assertEqual(salmon['variants']['2']['3'], [0.39, True])

    @unittest.skipUnless(java and arguments.vanilla_artifacts, 'Requires local vanilla artifacts and a JDK')
    def test_older_vanilla_eye_height_method(self):
        eyes = self.extract_vanilla_eyes('1.20.2', 764)

        self.assertEqual(eyes['item_frame'], {'reference': [0, False]})
        self.assertNotIn('player', eyes)

    def test_missing_dependency_fails_before_launch(self):
        with self.assertRaisesRegex(ValueError, 'Missing release library: example/library/2/library-2.jar'):
            generation.stage_libraries('fixture', self.metadata, self.output)

        self.assertEqual(list(self.output.iterdir()), [])

    def test_verified_dependency_and_cache_reuse(self):
        source = self.install_library()
        timestamp = source.stat().st_mtime_ns

        with patch.object(generation.urllib.request, 'urlopen', side_effect=AssertionError('Unexpected network request')):
            staged = generation.stage_libraries('fixture', self.metadata, self.output)

        self.assertEqual([path.read_bytes() for path in staged], [self.data])
        self.assertEqual(source.stat().st_mtime_ns, timestamp)

    def test_corrupt_dependency_is_rejected(self):
        self.install_library().write_bytes(b'x' * len(self.data))

        with self.assertRaisesRegex(ValueError, 'checksum mismatch'):
            generation.stage_libraries('fixture', self.metadata, self.output)

    def test_download_is_verified_before_cache_publication(self):
        generation.download_libraries = True
        source = generation.libraries / self.artifact['path']

        with patch.object(generation.urllib.request, 'urlopen', return_value=io.BytesIO(b'x' * len(self.data))):
            with self.assertRaisesRegex(ValueError, 'checksum mismatch'):
                generation.stage_libraries('fixture', self.metadata, self.output)

        self.assertFalse(source.exists())
        (self.output / 'library-0.jar').unlink()

        with patch.object(generation.urllib.request, 'urlopen', return_value=io.BytesIO(self.data)) as download:
            generation.stage_libraries('fixture', self.metadata, self.output)

        download.assert_called_once_with(self.artifact['url'], timeout=30)
        self.assertEqual(source.read_bytes(), self.data)

    def test_os_rules_and_native_artifacts(self):
        self.library['rules'] = [
            {'action': 'allow'},
            {'action': 'disallow', 'os': {'name': 'linux'}}
        ]
        with patch.object(generation.platform, 'system', return_value='Linux'):
            self.assertEqual(generation.stage_libraries('fixture', self.metadata, self.output), [])

        self.library.pop('rules')
        self.artifact['path'] = 'example/library-natives-linux.jar'
        self.assertEqual(generation.stage_libraries('fixture', self.metadata, self.output), [])

    def test_os_version_rules_use_the_operating_system_version(self):
        library = {'rules': [{'action': 'allow', 'os': {'name': 'osx', 'version': r'14\..*'}}]}

        with patch.object(generation.platform, 'system', return_value='Darwin'):
            with patch.object(generation.platform, 'mac_ver', return_value=('14.7', ('', '', ''), 'arm64')):
                self.assertTrue(generation.allowed_library(library))

        library['rules'][0]['os'] = {'name': 'windows', 'version': r'10\.0\..*'}
        with patch.object(generation.platform, 'system', return_value='Windows'):
            with patch.object(generation.platform, 'version', return_value='10.0.26100'):
                self.assertTrue(generation.allowed_library(library))

    def test_traversal_and_untrusted_download_are_rejected(self):
        self.artifact['path'] = '../escape.jar'
        with self.assertRaisesRegex(ValueError, 'Invalid release library path'):
            generation.stage_libraries('fixture', self.metadata, self.output)

        self.artifact['path'] = 'example/library.jar'
        self.artifact['url'] = 'https://example.com/library.jar'
        generation.download_libraries = True
        with self.assertRaisesRegex(ValueError, 'Invalid official library URL'):
            generation.stage_libraries('fixture', self.metadata, self.output)

    def test_metadata_size_and_hash_are_bounded(self):
        generation.download_libraries = True
        self.artifact['size'] = 128 * 1024 * 1024 + 1

        with patch.object(generation.urllib.request, 'urlopen', side_effect=AssertionError('Unexpected network request')):
            with self.assertRaisesRegex(ValueError, 'Invalid release library identity or size'):
                generation.stage_libraries('fixture', self.metadata, self.output)

        self.artifact['size'] = len(self.data)
        self.artifact['sha1'] = 'unverified'
        with self.assertRaisesRegex(ValueError, 'Invalid release library identity or size'):
            generation.stage_libraries('fixture', self.metadata, self.output)

    def test_classpath_listing_requires_complete_verified_dependencies(self):
        source = self.install_library()
        generation.libraries = None
        folder = generation.artifacts / 'fixture'
        folder.mkdir(parents=True)
        listing = folder / 'classpath.txt'
        listing.write_text(str(source))

        staged = generation.stage_libraries('fixture', self.metadata, self.output)
        self.assertEqual(staged[0].read_bytes(), self.data)

        listing.write_text('unknown.jar')
        with self.assertRaisesRegex(ValueError, 'absent or ambiguous'):
            generation.stage_libraries('fixture', self.metadata, self.output)

    def test_same_basename_dependencies_remain_distinct(self):
        first = self.install_library()
        other = dict(self.artifact, path='other/library/2/library-2.jar')
        second = generation.libraries / other['path']
        second.parent.mkdir(parents=True)
        second.write_bytes(self.data)
        self.metadata['libraries'].append({'downloads': {'artifact': other}})

        self.assertEqual(len(generation.stage_libraries('fixture', self.metadata, self.output)), 2)
        self.assertNotEqual(first, second)

    def test_runtime_selection_checks_all_candidates_and_release_minimum(self):
        generation.java = None
        old = subprocess.CompletedProcess([], 0, 'jdk.compiler@17.0.1\n', '')
        current = subprocess.CompletedProcess([], 0, 'jdk.compiler@27.0.1\n', '')

        with patch.dict(os.environ, {'JAVA_HOME': '/old', 'PATH': '/new'}):
            with patch.object(generation.shutil, 'which', return_value='/new/java'):
                with patch.object(generation.subprocess, 'run', side_effect=[old, current]):
                    self.assertEqual(generation.geometry_java(21), '/new/java')

        generation.java = '/explicit/java'
        with patch.object(generation.subprocess, 'run', return_value=old):
            with self.assertRaisesRegex(ValueError, 'JDK 21 or newer'):
                generation.geometry_java(21)

        no_compiler = subprocess.CompletedProcess([], 0, 'java.base@27.0.1\n', '')
        with patch.object(generation.subprocess, 'run', return_value=no_compiler):
            with self.assertRaisesRegex(ValueError, 'jdk.compiler'):
                generation.geometry_java(17)

    @unittest.skipUnless(java and os.name != 'nt', 'Requires a JDK and a Unix executable fixture')
    def test_setup_launches_packaged_source_from_flat_distribution(self):
        server = self.root / 'server.jar'
        with zipfile.ZipFile(server, 'w') as bundle:
            bundle.writestr('fixture', b'fixture')

        mapping = self.root / 'mappings'
        mapping.write_text('fixture')
        extractor = self.root / 'ExtractGeometry.java'
        extractor.write_text('''package com.m1tmc.geometry;
import java.nio.file.Files;
import java.nio.file.Path;

public class ExtractGeometry {
    public static void main(String[] args) throws Exception {
        Files.writeString(Path.of(args[4]), "extracted");
    }
}
''')
        cache = self.root / 'cache'
        cache.mkdir()
        validator = self.root / 'validator'
        validator.write_text(f'''#!{sys.executable}
import sys
from pathlib import Path

if sys.argv[1] == 'directory':
    print({str(cache)!r})
else:
    assert (Path(sys.argv[2]) / 'WorldGeometry.json.gz').read_text() == 'extracted'
''')
        validator.chmod(0o700)
        server_sha1 = hashlib.sha1(server.read_bytes()).hexdigest()
        mappings_sha1 = hashlib.sha1(mapping.read_bytes()).hexdigest()
        result = subprocess.run([
            java,
            str(sources / 'GeometrySetup.java'),
            str(server),
            str(validator),
            str(extractor),
            str(mapping),
            'fixture',
            '1',
            server_sha1,
            mappings_sha1,
            '0' * 40
        ], capture_output=True, text=True, timeout=30)

        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('Generation succeeded', result.stdout)
        self.assertEqual(list(cache.iterdir()), [])


if __name__ == '__main__':
    unittest.main(argv=[sys.argv[0], *test_arguments])
