<h1 align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="https://raw.githubusercontent.com/m1tmc/m1tmc/HEAD/docs/m1tmc-logo-dark.svg">
    <img src="https://raw.githubusercontent.com/m1tmc/m1tmc/HEAD/docs/m1tmc-logo-light.svg" alt="m1tmc Community" width="240">
  </picture>
</h1>

<p align="center"><strong>Inspect, modify and automate live network traffic between Minecraft Java Edition and a server.</strong></p>

<p align="center">
  <a href="https://m1tmc.com/">Website</a>
  <a href="https://m1tmc.com/docs/">Documentation</a>
  <a href="https://github.com/m1tmc/m1tmc/releases">Releases</a>
</p>

**m1tmc** (pronounced *mit MC*) is an open-source protocol workbench for Minecraft Java Edition. It runs between Minecraft and a server. Use the terminal interface to inspect packet fields and bytes, edit and forward packets and run repeatable experiments.

It runs locally. You don't need a server plugin or a Minecraft mod. To inspect encrypted online-mode traffic, you do need the bundled Java agent in your Minecraft launch configuration. See [agent setup](#inspecting-encrypted-traffic).

![m1tmc Community showing live packets, decoded fields and a hex preview](https://raw.githubusercontent.com/m1tmc/m1tmc/HEAD/docs/m1tmc-community.png)

## Get started

### 1. Download and run

Check **[GitHub Releases](https://github.com/m1tmc/m1tmc/releases)** for available downloads.

| Platform | Release archive |
| --- | --- |
| Windows x64 | `m1tmc-community-windows-x64.zip` |
| Linux x86-64 (Ubuntu 24.04 build) | `m1tmc-community-linux-x86_64-ubuntu-24.04.tar.gz` |
| macOS Apple Silicon or Intel (experimental) | `m1tmc-community-macos-arm64.tar.gz` / `m1tmc-community-macos-x86_64.tar.gz` |

**Windows:** Extract the ZIP, open Windows Terminal in the extracted `m1tmc-community-windows-x64` folder and run:

```powershell
.\bin\m1tmc.exe
```

**Linux:** Extract the archive and run:

```bash
tar -xzf m1tmc-community-linux-x86_64-ubuntu-24.04.tar.gz
cd m1tmc-community-linux-x86_64-ubuntu-24.04
./bin/m1tmc
```

Use a modern terminal at least 80×24 characters in size. The native CLI and TUI start without Java. Encrypted inspection uses the Java agent in your Minecraft JVM. Optional local entity reference preparation also uses the agent JAR and Java. See [platform requirements](#platform-requirements) for details.

### 2. Tell m1tmc where to connect

Open **Settings** with **F11**, then select **Connection**.

- **Server address:** enter the address as supplied, such as `mc.example.net`, `mc.example.net:25570` or `[2001:db8::1]:25570`. The usual server port is `25565` when omitted.
- **Mode:** choose **Inspect (Java agent)** for encrypted online-mode servers, **Inspect (offline server)** for servers without online-mode encryption or **Forward only (no agent)** if you only need a relay.

If you chose **Inspect (Java agent)**, follow [the agent setup](#inspecting-encrypted-traffic) **before launching Minecraft**.

### 3. Start listening and join

Return **Home** with **F10**, select **Start** and check the **Join from Minecraft** address shown there.

In Minecraft Java Edition, open **Multiplayer → Direct Connection** and enter, for example:

```text
127.0.0.1:25565
```

Use the address shown after Start. m1tmc tries local port `25565` first and chooses a free loopback port if it is in use. To require a particular local port, set it in **Settings → Advanced**.

When the session reaches **Play**, open **F1 Packets** to see the live stream. You can select a packet with the arrow keys, inspect its fields and bytes and use **?** for help relevant to the current view.

**F10** opens Home, **F11** opens Settings, and **F12** stops the listener. You can also click the visible tabs and actions. Opening, editing or saving a draft never sends it by itself.

## Explore the workbench

**F1 Packets:** Inspect packet names, IDs, directions, sizes, decoded fields and raw bytes. Filter noisy traffic, pin packets, maintain a watchlist or pause the *view* to investigate without stopping the connection. Unknown payloads stay available as bytes.

**F2 Repeater:** Create a draft from a packet, edit supported fields or raw bytes, compare the original with your changes and send it when ready. The hex and ASCII inspector maps bytes back to decoded fields, including packed bitfields.

![m1tmc Repeater showing a locally modified packet draft and byte inspection](https://raw.githubusercontent.com/m1tmc/m1tmc/HEAD/docs/m1tmc-repeater.png)

**F3 Intercept:** Hold a matching live packet, inspect it, change a value and forward the original or edited packet, or drop it. Interception is explicit: a held packet stays held until a decision or the applicable safety rule releases it.

![m1tmc Intercept holding a packet with a locally modified coordinate](https://raw.githubusercontent.com/m1tmc/m1tmc/HEAD/docs/m1tmc-intercept.png)

**F4 Entities:** Browse observed entity types, positions and distances. Inspect movement, health, metadata and other available observations or give recurring entities local names. The list updates live, including while you select an entity.

![m1tmc Entities listing nearby entities and details for a selected cat](https://raw.githubusercontent.com/m1tmc/m1tmc/HEAD/docs/m1tmc-entities.png)

There's more under the other tabs:

- **F5 Server:** investigate observed server details, commands, channels and supporting packet evidence.
- **F6 Scripts:** open Scripts from Home to paste and run a local program. Packet scripts need a compatible connection.
- **F7 Runs:** manage saved experiments, variants, results and comparisons.
- **F8 Status and F9 Logs:** inspect connection and capture health, diagnostics and operational events.

You can also record Play traffic as JSONL, reopen captures later, inspect individual packets and compare recordings. Enable recording under **Settings → Capture**, then use **Home → Open capture** when you want to browse a saved session.

## Inspecting encrypted traffic

Minecraft online-mode connections use encryption. m1tmc includes a Java agent so the workbench can inspect packet contents while the game communicates with the server.

The agent is already in the release archive:

```text
share/m1tmc/m1tmc-agent.jar
```

Add a `-javaagent` argument to the **JVM arguments for the Minecraft profile you launch**. Use the absolute path to the extracted JAR.

**Windows example:**

```text
"-javaagent:C:\Users\USER\m1tmc-community-windows-x64\share\m1tmc\m1tmc-agent.jar"
```

**Linux example:**

```text
"-javaagent:/home/USER/m1tmc-community-linux-x86_64-ubuntu-24.04/share/m1tmc/m1tmc-agent.jar"
```

Replace `USER` and the example location with your own path. Keep the quotes if the path contains spaces. Your Minecraft profile needs **Java 8 or newer**, as well as a Java version compatible with the Minecraft release you're playing.

Restart Minecraft after changing the arguments. Launch Minecraft and m1tmc **as the same user**, start the m1tmc listener, then join its local address. In most cases, the default agent socket settings work without changes.

The same agent JAR supports Java 8, 16, 17, 21 and 25. Java 16 and newer use
the JDK's local sockets. Java 8 uses the bundled junixsocket transport and
automatically loads its native library from a temporary directory. No additional
JVM flags or separate native-library installation are needed. If the local
transport cannot initialize, the agent reports that it is disabled and ordinary
client startup continues.

If your launcher uses a different Java installation from your system default, configure the arguments in the launcher.

<details>
<summary>Advanced: custom agent socket</summary>

The default socket locations are:

- Windows: `%LOCALAPPDATA%\m1tmc\run\agent.sock`
- Linux: `$XDG_RUNTIME_DIR/m1tmc-agent.sock` when that runtime directory is available, otherwise `$HOME/.m1tmc-run/agent.sock`
- macOS: `$XDG_RUNTIME_DIR/m1tmc-agent.sock`, or `$HOME/Library/Caches/m1tmc/agent.sock` when `XDG_RUNTIME_DIR` is unset

To configure another location, set **Settings → Advanced → Agent socket** and add this *additional* JVM argument:

```text
"-Dm1tmc.agent.socket=ABSOLUTE_SOCKET_PATH"
```

Use the same absolute path in both places. JVM arguments don't expand environment variables in these paths. On Linux, m1tmc creates the fallback directory privately inside your home directory.

</details>

## Troubleshooting

| What you're seeing | What to check |
| --- | --- |
| **Listening**, but no packets | Minecraft hasn't connected yet. Join the local address shown on Home. For encrypted online-mode inspection, configure the Java agent. |
| **Address already in use** | Clear the explicit **Local port** under **Advanced** to allow automatic selection on loopback or choose another port. Join the address shown on Home. |
| **Server not found or connection refused** | Check **Server address**, including any port the server requires. |
| **No matching agent key or unreadable encrypted traffic** | Verify the `-javaagent` path, restart the correct Minecraft profile and run both programs as the same user. Check custom socket paths if applicable. |
| **Minecraft won't start with the agent** | Check the JAR path, quotation marks and Java runtime selected by your launcher. |
| **An unsupported Minecraft protocol** | Run `./bin/m1tmc protocol-coverage --list-protocols` (or `bin\m1tmc.exe` on Windows) to see supported releases. Forward-only mode can still relay traffic without encrypted packet inspection. |
| **Capture file already exists** | Choose a new filename. m1tmc won't overwrite an existing capture. |
| **The terminal looks broken** | Use a modern terminal and a window of at least 80×24 characters. |

For connection problems, **F9 Logs** is usually the best place to start. You can also open **Home → Setup help** for an in-app walkthrough.

## Command line and building

Community includes a command-line interface alongside the TUI. Try:

```bash
./bin/m1tmc --help
./bin/m1tmc protocol-coverage --list-protocols
./bin/m1tmc --mode agent-intercept 127.0.0.1 auto mc.example.net:25570
```

The CLI uses the same default agent socket as the interactive app. Pass `--agent-socket` before the addresses to override it. The optional final server port overrides an embedded port and remains supported for existing commands.

On Windows, replace `./bin/m1tmc` with `.\bin\m1tmc.exe`. From a source build, the executable is typically `./build/m1tmc`.

<details>
<summary>Build Community from source</summary>

On Linux, you'll need C and **C++23** compilers, **CMake 3.20+**, Make or Ninja and development packages for Boost headers, nlohmann_json, OpenSSL Crypto and SSL, SQLite 3.38+ and Zlib. CMake fetches **fast_float 8.4.0** for portable float and double parsing and **FTXUI 7.0.3** unless that exact FTXUI package is installed; QuickJS-NG is vendored. Downloads are pinned by SHA-256. Initial builds need network access for fetched dependencies. Python 3.8+ and Java 17+ enable optional validation and generation tests.

On macOS, use **Xcode 26+**, Ninja and the same development dependencies. The minimum deployment target is **macOS 13.3**. Select Xcode with `DEVELOPER_DIR` if needed.

From the `community/` source directory:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DM1TMC_BUILD_TUI=ON -DBUILD_TESTING=OFF
cmake --build build --parallel
./build/m1tmc
```

To build the Java agent yourself, use **JDK 21** and run from `agent/`:

```bash
./gradlew build
```

The agent is produced at `agent/build/libs/m1tmc-agent.jar`. The CMake install step does not install that JAR automatically. Prebuilt bundles include it under `share/m1tmc/`.

To stage a local installation on Linux after both builds:

```bash
cmake --install build --prefix /absolute/path/to/m1tmc
install -Dm644 agent/build/libs/m1tmc-agent.jar /absolute/path/to/m1tmc/share/m1tmc/m1tmc-agent.jar
```

CMake installs the native programs, geometry resources, English reference catalog and license notices. Linux runtime libraries remain system dependencies.

For a Windows source build, see the [Windows bundle workflow](https://github.com/m1tmc/m1tmc/blob/HEAD/.github/workflows/windows-bundle.yml) (Visual Studio 2022 with ClangCL).

</details>

<details>
<summary id="platform-requirements">Platform requirements and verifying release downloads</summary>

**Windows:** x64, support for Unix-domain sockets and a modern terminal (Windows Terminal recommended). The release executable statically links its C++ runtime and third-party libraries.

**Linux:** x86-64 with libraries compatible with the **Ubuntu 24.04** build, including glibc, libstdc++, libgcc, OpenSSL 3, SQLite 3.38+ and Zlib. Older distributions, musl, Alpine and ARM aren't established release targets.

**macOS (experimental):** macOS 13.3+ on Apple Silicon or Intel, using the matching archive. Extract it and run `./bin/m1tmc` in a modern terminal. Prebuilt native programs need only macOS system libraries, Java is optional. Development builds are ad hoc signed, without Developer ID signing or notarization, and Gatekeeper may block downloaded builds. Verify an archive before extraction with `shasum -a 256 -c ARCHIVE.tar.gz.sha256`.

**Optional Java tools:** entity-reference preparation also needs the packaged agent JAR and local Java. Geometry extraction requires JDK 17+ or the Minecraft release's Java requirement, whichever is newer, preparation may download verified runtime/artifact inputs into the user's cache. These requirements are separate from Java 8+ agent attachment. No JVM, Minecraft runtime or generated geometry cache is bundled.

**Languages:** English is embedded and shipped as a reference catalog. Optional catalogs go in the application's configuration directory under `translations/<tag>.json`; select one with a leading `--language <tag>`, `M1TMC_LANGUAGE` or Settings (next launch).

On Ubuntu 24.04, the runtime dependencies can be installed with:

```bash
sudo apt-get install libstdc++6 libgcc-s1 libssl3t64 libsqlite3-0 zlib1g
```

Each release archive has a matching SHA-256 checksum file. On Linux, keep the archive and its `.sha256` file together and run:

```bash
sha256sum --check m1tmc-community-linux-x86_64-ubuntu-24.04.tar.gz.sha256
```

On Windows, compare:

```powershell
Get-FileHash m1tmc-community-windows-x64.zip -Algorithm SHA256
Get-Content m1tmc-community-windows-x64.zip.sha256
```

Release bundles also include `LICENSE`, `THIRD_PARTY_NOTICES.md` and `SOURCE.txt`, which identifies the exact source commit.

</details>

## Contributing and license

Bug reports and focused pull requests are welcome. See [CONTRIBUTING.md](https://github.com/m1tmc/m1tmc/blob/HEAD/CONTRIBUTING.md) for contribution guidelines.

m1tmc Community is open source under the **[Mozilla Public License 2.0](LICENSE)**. Third-party components retain their own licenses. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

m1tmc is an independent project and is not affiliated with or endorsed by Mojang Studios or Microsoft.
