# Licensing scope and third-party notices

The [Mozilla Public License 2.0](LICENSE) covers original m1tmc Community
source, tests and build files. Third-party material keeps its existing terms.
In release bundles, `SOURCE.txt` identifies the source revision and download
for both the native programs and the Java agent.

## Source inventory

- fast_float 8.4.0: header-only floating-point parsing, fetched from
  [upstream](https://github.com/fastfloat/fast_float/tree/v8.4.0) with an archive
  SHA-256 pin in `CMakeLists.txt`. Available under Apache-2.0, BSL-1.0 or MIT
  at the recipient's option. All three upstream license texts are installed.
- The Gradle 9.2.0 wrapper scripts in `agent/` and the wrapper JAR in
  `agent/gradle/wrapper/` retain their Apache-2.0 notices. The complete license
  is in `agent/gradle/LICENSE` and inside the JAR. The wrapper configuration
  has an MPL header. Gradle is only needed to build the agent.
- `src/protocol/versions/v*/PlayPacketSchema.json` and
  `EntityTypes.json`, `BlockStates.json.gz`, `DisplayBlocks.hpp` and
  `EffectChoices.hpp` in `src/protocol/data/` contain or derive from
  PrismarineJS minecraft-data, declared MIT upstream. The display palette
  indexes block states. Effect choices use particle and sound tables.
  The data retains source URLs, hashes, attribution and provenance caveats.
  The packet-name tables in `src/protocol/versions/ProtocolCatalog.hpp.in` and
  `src/protocol/versions/v772/PacketDefinitions.hpp` also derive from that data.
  See the adjacent `src/protocol/data/LICENSE`, `src/protocol/versions/LICENSE`
  and `third_party/minecraft-data/LICENSE` for scope and the MIT terms.
- The original tools in `data-generation/` use verified Minecraft runtimes
  and mappings to generate block geometry and entity references locally.
  The source and binary distributions include generation code and provenance
  pins. Minecraft runtimes and extracted measurements stay on the user's machine.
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

## Historical mapping provenance

`data-generation/LegacyGeometryMappings.json` combines m1tmc compatibility
metadata, historical reflection bindings and exact-source pins. The bundled
historical bindings use Legacy Fabric Yarn and intermediary mappings, whose
upstreams declare CC0-1.0. Each source record carries its applicable terms and
attribution. Additional Legacy Fabric intermediary sources retain their CC0-1.0
attribution and pins, including the v2 namespace bridges at revision
`04d5556a2ef685b4c8ac94e291f42174890745b0`.

The registry also identifies FabricMC's Fabric Loader releases under
Apache-2.0 and Fabric intermediary mappings under CC0-1.0. These records
identify compatible inputs. The bundles do not include Fabric Loader.
The verification records in `EntityTypes.json` credit the Fabric and Legacy
Fabric mapping contributors alongside the relevant source hashes.

The agent and geometry tools ship this registry with the source URLs, revisions,
checksums and attribution for the official client mappings. The Microsoft/Mojang
terms appear in the acquired mapping files. For 1.14 through 1.14.3 the agent
locally joins the verified 1.14.4 official client mappings with the exact Fabric
intermediary archives and caches the resulting GLFW bindings per user. The
registry records the bridge release and output checksum. Entity reference
generation also uses the verified bridge locally. The Java integration includes
symbolic class and member references needed for reflection and instrumentation.
Official unobfuscated clients use names and input constants verified directly
against the checksum-identified client artifact, without an obfuscation mapping file.

## Binary bundle dependencies

Community bundles keep native dependency notices in `share/licenses/m1tmc/`.
The Java agent includes its own notices in `share/m1tmc/m1tmc-agent.jar`.

| Component | License and packaged notices |
| --- | --- |
| fast_float 8.4.0 | Apache-2.0, BSL-1.0 or MIT in `fast_float/LICENSE-APACHE`, `LICENSE-BOOST` and `LICENSE-MIT` |
| FTXUI 7.0.3 | MIT in `ftxui/LICENSE` from the fetched sources or the matching copy in `third_party/ftxui/` |
| PrismarineJS minecraft-data | MIT in `minecraft-data/LICENSE` with the attribution and caveat below |
| Boost including Boost.Asio | Boost Software License 1.0 and package copyright notices |
| nlohmann/json | MIT and package copyright notices |
| SQLite 3 | Public domain and package copyright notices |
| OpenSSL 3 | Apache-2.0 and additional notices in the package copyright file |
| Zlib | Zlib license and package copyright notices |
| GCC runtime (Linux) | GPL-3.0 with GCC Runtime Library Exception and other terms recorded in `gcc-14-base/copyright` |

Linux uses system runtime libraries. Windows statically links the selected
dependencies and C++ runtime. Experimental macOS builds use static dependencies
from vcpkg and Apple's system C++ runtime.

### Java agent

The JAR includes Community's MPL in `META-INF/m1tmc/LICENSE` and these notices.

| Component | License and location inside the JAR |
| --- | --- |
| Byte Buddy 1.18.14 | Apache-2.0 in `META-INF/LICENSE` and `META-INF/NOTICE` |
| ASM bundled with Byte Buddy | BSD notice in `META-INF/licenses/ASM` |
| Gson 2.11.0 | Apache-2.0 in `META-INF/m1tmc/gson/LICENSE` and original Maven metadata |
| junixsocket 2.11.1 (common and native-common) | Apache-2.0 with upstream `LICENSE`, `NOTICE` and artifact hashes in `META-INF/m1tmc/junixsocket/` |

The agent extracts the bundled junixsocket native libraries locally when needed.
Windows and Linux bundles also include copies of Byte Buddy's license and notice
under `share/licenses/m1tmc/byte-buddy/`.

## Data provenance

PrismarineJS minecraft-data contributors are credited in the imported data.
Its upstream [license declaration](https://github.com/PrismarineJS/minecraft-data/blob/201ca802a1b2c968b02e7fa5b31dd74e8bff3d8b/README.md#license)
states MIT, with this caveat, also retained in the data:

> Some of the data was extracted manually or automatically from wiki.vg and minecraft.gamepedia.com. If required by one of the sources the license might change to something more appropriate.

`EntityTypes.json` and the corrected historical metadata schemas record official
Minecraft release JAR and mapping hashes for static verification of shared
metadata indices, player/zombie inheritance, serializers, poses and flags.
Their verification notes include class and member names used to identify the
inspected code. Release JARs, game bytecode and official mapping files stay local.

`BlockStates.json.gz` also records Minecraft server-report hashes. Some
upstream URLs use a moving branch; content hashes are recorded in the data.

### Local geometry caches

Standalone entity references contain locally extracted dimensions. The separate
detailed geometry cache contains Minecraft-derived reference boxes, flags,
identifiers and entity dimensions. Both caches stay in the user's application
data directory. No MPL grant or ownership of Minecraft content is asserted.
Local extraction does not establish redistribution permission or guarantee legal
compliance.
