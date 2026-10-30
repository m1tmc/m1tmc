# Licensing scope and third-party notices

Original m1tmc Community source, tests, examples and build files are licensed
under MPL 2.0; see [LICENSE](LICENSE) and their SPDX headers. No new copyright
ownership claims are made. Third-party material keeps its existing terms.

## Source inventory

- `third_party/quickjs-ng/`: vendored QuickJS-NG, including its generated
  sources. MIT and Unicode-3.0 notices remain in `LICENSE` and
  `UNICODE-LICENSE`; `UPSTREAM` records the version and commit.
- `agent/gradlew`, `agent/gradlew.bat` and `agent/gradle/wrapper/`: generated
  Gradle wrapper scripts, binary and configuration. The scripts and JAR retain
  their Apache-2.0 notices; the complete license is in `agent/gradle/LICENSE`
  and inside the JAR. The project-specific wrapper configuration has an MPL
  header. Gradle itself is a build dependency, not part of the binary bundles.
- `src/protocol/versions/v*/PlayPacketSchema.json`, `EntityTypes.json` and
  `BlockStates.json.gz` under `src/protocol/`: imported or derived
  PrismarineJS minecraft-data, declared MIT upstream. Embedded source URLs,
  hashes, attribution and provenance caveats are preserved. The packet-name
  tables in `src/protocol/versions/ProtocolCatalog.hpp.in` and
  `src/protocol/versions/v772/PacketDefinitions.hpp` also derive from that data.
  See the adjacent `src/protocol/LICENSE`, `src/protocol/versions/LICENSE`
  and `third_party/minecraft-data/LICENSE` for scope and the MIT terms.
- `src/protocol/WorldGeometry772.json.gz` and `EntityGeometry772.json`:
  generated from the Minecraft 1.21.8 runtime by
  `data-generation/ExtractGeometry.java`. Runtime hashes and extraction
  context are recorded in the data. No MPL grant is asserted for the
  extracted data; the extractor's original code is MPL-2.0.
- `tests/fixtures/world/*.json.gz`: synthetic protocol fixtures produced by
  the original `generate.py`, not live captures. The adjacent `LICENSE`
  applies MPL-2.0 to these files.
- Original `*.hpp.in` integration templates carry MPL notices, except the
  mixed imported catalog covered by its adjacent notice. Files generated in
  build directories are not edited or independently relicensed; embedded
  external data retains its terms.
- `docs/m1tmc-community.png` is a documentation screenshot, not source code;
  this checkpoint does not change or assert rights over depicted content.

## Binary bundle dependencies

The existing Windows and Linux bundle jobs preserve dependency notices under
`share/licenses/m1tmc/`:

| Component | License / packaged notices |
| --- | --- |
| QuickJS-NG | MIT and Unicode-3.0; both license files |
| FTXUI 7.0.3 | MIT; fetched upstream `LICENSE`, or the pinned `third_party/ftxui/LICENSE` for an installed package |
| PrismarineJS minecraft-data | MIT; license text plus the attribution and caveat below |
| Boost.Asio / Boost | Boost Software License 1.0; package copyright notices |
| nlohmann/json | MIT; package copyright notices |
| OpenSSL 3 | Apache-2.0 and included third-party notices; package copyright notices |
| Zlib | Zlib license; package copyright notices |
| Byte Buddy 1.18.14 | Apache-2.0; unmodified JAR `META-INF/LICENSE` and `META-INF/NOTICE` |
| GCC runtime (Linux) | GPL-3.0 with GCC Runtime Library Exception and other terms recorded in `gcc-14-base/copyright` |

Linux runtime libraries are resolved from the recipient's system; Windows
bundles statically link the selected dependencies and C++ runtime. Preserve
the notices for the actual versions and components shipped. The agent JAR
keeps Byte Buddy's notices and includes Community's MPL in
`META-INF/m1tmc/LICENSE`. Bundle `SOURCE.txt` identifies the corresponding
Community source revision and download location.

## Unresolved provenance and redistribution review

PrismarineJS minecraft-data contributors are credited in the imported data.
Its upstream [license declaration](https://github.com/PrismarineJS/minecraft-data/blob/201ca802a1b2c968b02e7fa5b31dd74e8bff3d8b/README.md#license)
states MIT, with this caveat, also retained in the data:

> Some of the data was extracted manually or automatically from wiki.vg and minecraft.gamepedia.com. If required by one of the sources the license might change to something more appropriate.

The recorded MIT declarations, attribution and adjacent license notices are
consistent. No concrete contradictory license or attribution defect was
identified in this review. The inherited caveat alone is not evidence of a
license violation. `BlockStates.json.gz` also records Minecraft server-report
hashes; some upstream URLs use a moving branch, although content hashes are
present. Independent retrieval of every historical upstream file was not
possible, so the recorded hashes are not all independently revalidated.

The geometry data contains numerical reference boxes, flags, identifiers
and entity dimensions, not game code, textures or model meshes. No explicit
redistribution grant for these extracted datasets was found. Whether their
contents or compilation attract protection, and which interoperability or
other statutory rights apply, cannot be decided from extraction provenance
alone. This is an unresolved legal question, not a finding of infringement.
The corresponding source tree's `docs/data-provenance-review.md` records
the exact contents, runtime use, documentary evidence and proposed alternative.
Bundle `SOURCE.txt` identifies that source tree.
