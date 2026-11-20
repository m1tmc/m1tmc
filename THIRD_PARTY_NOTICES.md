# Licensing scope and third-party notices

Original m1tmc Community source, tests and build files are licensed under
MPL 2.0; see [LICENSE](LICENSE) and their SPDX headers. Third-party material
keeps its existing terms.

## Source inventory

- `third_party/quickjs-ng/`: vendored QuickJS-NG, including its generated
  sources. MIT and Unicode-3.0 notices remain in `LICENSE` and
  `UNICODE-LICENSE`; `UPSTREAM` records the version and commit.
- `agent/gradlew`, `agent/gradlew.bat` and `agent/gradle/wrapper/`: generated
  Gradle wrapper scripts, binary and configuration. The scripts and JAR retain
  their Apache-2.0 notices; the complete license is in `agent/gradle/LICENSE`
  and inside the JAR. The project-specific wrapper configuration has an MPL
  header. Gradle itself is a build dependency, not part of the binary bundles.
- `src/protocol/versions/v*/PlayPacketSchema.json` and
  `src/protocol/data/{EntityTypes.json,BlockStates.json.gz}`: imported or derived
  PrismarineJS minecraft-data, declared MIT upstream. Embedded source URLs,
  hashes, attribution and provenance caveats are preserved. The packet-name
  tables in `src/protocol/versions/ProtocolCatalog.hpp.in` and
  `src/protocol/versions/v772/PacketDefinitions.hpp` also derive from that data.
  See the adjacent `src/protocol/data/LICENSE`, `src/protocol/versions/LICENSE`
  and `third_party/minecraft-data/LICENSE` for scope and the MIT terms.
- `data-generation/ExtractGeometry.java`, `GeometrySetup.java`,
  `GenerateLegacyMappings.py` and `GenerateEntityReferences.py`: original MPL-2.0 tools for generation from
  official Minecraft runtimes and version mappings. Community and Pro generate
  block geometry and entity reference measurements locally from verified runtime
  artifacts. The source and binary distributions include generation code and
  provenance pins. Minecraft runtime files and generated geometry and entity
  measurements stay in the user's local directories.
- `tests/fixtures/world/*.json.gz`: synthetic protocol fixtures produced by
  the original `generate.py`, except the re-encoded published registry and
  Join Game fixtures (`*-registry.json.gz` and `*-join.json.gz`). These
  published reference fixtures retain their embedded minecraft-data source
  hashes, MIT attribution and provenance caveat. None are original wire
  captures. The adjacent `LICENSE` applies MPL-2.0 to the synthetic fixtures;
  minecraft-data MIT terms are in `third_party/minecraft-data/LICENSE`.
- Original `*.hpp.in` integration templates carry MPL notices, except the
  mixed imported catalog covered by its adjacent notice. Embedded external
  data retains its terms.

## Binary bundle dependencies

`data-generation/LegacyGeometryMappings.json` contains reflection adapters
derived from Legacy Fabric Yarn and Fabric intermediary mappings (CC0-1.0).
The registry retains source URLs, revisions, checksums and attribution for each
release, including pins for official client mappings under their own terms.
The generator checks these pins against the mapping archives; no Minecraft
bytecode or game assets are distributed with the adapter. Its legacy selection
bindings are also packaged in the agent at
`META-INF/m1tmc/LegacyGeometryMappings.json`, retaining these pins and attribution.
The four GLFW selections derived through the official 1.14.4 mapping bridge
are omitted from this snapshot. The registry retains exact-release Fabric
intermediary (CC0-1.0) and official source hashes and attribution. Official
client mappings are acquired under
the Microsoft/Mojang terms included in those mapping files; their exact source
URLs, SHA-1 and SHA-256 pins are retained. Complete official mappings and game
bytecode are not bundled in the agent.
Official unobfuscated clients use names and input constants verified directly
against the checksum-identified client artifact, without an obfuscation mapping file.
Additional exact-release intermediary bindings use the upstream CC0-1.0 v2 tree
at revision `04d5556a2ef685b4c8ac94e291f42174890745b0`. Their individual source
URLs and SHA-256 hashes, including namespace bridge files, remain in that registry.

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
| Byte Buddy 1.18.14 | Apache-2.0; retained `META-INF/LICENSE`, `META-INF/NOTICE` and bundled ASM's BSD notice at `META-INF/licenses/ASM` in the agent JAR |
| Gson 2.11.0 | Apache-2.0; `META-INF/m1tmc/gson/LICENSE` and the original Maven metadata in the agent JAR |
| junixsocket 2.11.1 (common and native-common) | Apache-2.0; upstream `LICENSE`, `NOTICE` and pinned source/artifact identities in `META-INF/m1tmc/junixsocket/` in the agent JAR |
| GCC runtime (Linux) | GPL-3.0 with GCC Runtime Library Exception and other terms recorded in `gcc-14-base/copyright` |

Community's native Linux executables resolve runtime libraries from the
recipient's system; Community's Windows executables statically link the selected
dependencies and C++ runtime. The agent JAR bundles junixsocket native libraries
for multiple platforms, extracted locally when needed. Pro's Windows bundle also
ships Qt and other runtime DLLs with their package notices under `licenses/`.
Preserve the notices for the actual versions and components shipped. The agent JAR
keeps Byte Buddy's notices and includes Community's MPL in
`META-INF/m1tmc/LICENSE`. Bundle `SOURCE.txt` identifies the corresponding
Community source revision and download location.

## Data provenance

PrismarineJS minecraft-data contributors are credited in the imported data.
Its upstream [license declaration](https://github.com/PrismarineJS/minecraft-data/blob/201ca802a1b2c968b02e7fa5b31dd74e8bff3d8b/README.md#license)
states MIT, with this caveat, also retained in the data:

> Some of the data was extracted manually or automatically from wiki.vg and minecraft.gamepedia.com. If required by one of the sources the license might change to something more appropriate.

`EntityTypes.json` and the corrected historical metadata schemas record official
Minecraft release JAR and mapping hashes for static verification of shared
metadata indices, player/zombie inheritance, serializers, poses and flags.
No release JARs, bytecode or official mapping files are redistributed.

`BlockStates.json.gz` also records Minecraft server-report hashes. Some
upstream URLs use a moving branch; content hashes are recorded in the data.

### Local geometry caches

Standalone entity references contain locally extracted dimensions. The separate
detailed geometry cache contains Minecraft-derived reference boxes, flags,
identifiers and entity dimensions. Both caches stay in the user's application
data directory. No MPL grant or ownership of Minecraft content is asserted.
Local extraction does not establish redistribution permission or guarantee legal
compliance.
