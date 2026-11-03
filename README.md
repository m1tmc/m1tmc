# m1tmc Community

m1tmc is a real-time protocol workbench for Minecraft Java Edition. It lets you inspect, modify and experiment with the network communication between Minecraft clients and servers.

Community provides an interactive terminal interface and command-line tools for analyzing live traffic, exploring the protocol and automating experiments.

Everything runs locally.

No Minecraft server plugin or game mod is required.

![m1tmc Community packet inspection](https://raw.githubusercontent.com/m1tmc/m1tmc/main/docs/m1tmc-community.png)

*Packet inspection in an earlier TUI layout; see below for current navigation shortcuts.*

## Features

### Live packet inspection

- **Real-time traffic inspection** - Monitor packets exchanged between Minecraft clients and servers, including their names, IDs, directions and sizes.
- **Packet decoding** - Explore decoded fields for supported packet types, while preserving unknown packet data as raw bytes.
- **Hex and byte inspector** - Examine complete payloads through synchronized hexadecimal and ASCII views, field boundaries, bit masks and numeric interpretations.
- **Advanced filtering** - Filter packets by name, ID, direction, origin and size. Hide packet types, maintain watchlists and pin interesting packets.
- **Packet catalog** - Browse packet definitions by protocol version, connection state and direction, and create drafts from supported templates.
- **Encrypted traffic inspection** - Inspect online-mode connections using the included Java agent, with support for Minecraft encryption and compression.

### Packet modification and experimentation

- **Packet Repeater** - Create, edit and send packet drafts, with original-versus-edited comparisons.
- **Structured packet editing** - Modify decoded fields, raw bytes, JSON and NBT data where supported, with validation of edited values.
- **Live interception** - Pause matching packets, inspect or modify their contents, then forward or drop them.
- **Custom packet sending** - Construct and send packets through the Repeater or scripting tools, independently of normal Minecraft input.
- **Mutation testing** - Generate packet variations, test boundary conditions and inspect candidate modifications.
- **Automated campaigns** - Run controlled packet experiments with configurable timing, collect responses and compare saved results.

### Scripting and automation

- **Experiment scripts** - Automate packet operations using conditions, loops, variables, timing and packet events.
- **JavaScript transformations** - Process live packet events and implement custom traffic behavior using an embedded JavaScript runtime.
- **Script execution tools** - Edit with validation and readiness feedback, save without running, or explicitly Save and run. Inspect accepted-source feedback and stop running experiments.
- **Reusable experiments** - Save and reload scripts, mutation recipes and campaign configurations.

### Investigation and research

- **Entity tracking** - Observe client-visible entities, including their types, identifiers, UUIDs, coordinates and movement.
- **Entity timelines** - Investigate entity lifetimes, packet history and observed metadata, equipment, health and effects where available.
- **Persistent entity aliases** - Assign local names to recognized entities and restore them when the same identity is observed again.
- **Server analysis** - Investigate protocol characteristics, advertised software information, custom payload channels, commands and other server behavior.
- **Evidence and comparisons** - Distinguish observations from claims and inferences, and compare saved server fingerprints and research results.

### Captures and developer tools

- **Traffic recording** - Save Minecraft Play traffic to JSONL files with configurable capture options and size limits.
- **Offline analysis** - Browse capture folders, reopen recordings, inspect packets, apply filters and examine capture statistics without a live connection.
- **Captured packet comparison** - Compare individual recorded packets at the byte and decoded-field level where the necessary data is available.
- **Session management and diagnostics** - Inspect connection sessions, encryption, compression, capture activity and application logs.

## Download

Download the latest Community release for your operating system:

**[GitHub Releases](https://github.com/m1tmc/m1tmc/releases)**

| Platform | Download |
| --- | --- |
| Windows (x64) | `m1tmc-community-windows-x64.zip` |
| Linux (x86-64) | `m1tmc-community-linux-x86_64-ubuntu-24.04.tar.gz` |

No compilation is necessary.

### Windows

1. Download and extract the ZIP.
2. Open Windows Terminal in the extracted `m1tmc-community-windows-x64` folder containing `bin` and `share`.
3. Run:

```powershell
.\bin\m1tmc.exe
```

### Linux

Download the archive and run:

```bash
tar -xzf m1tmc-community-linux-x86_64-ubuntu-24.04.tar.gz
cd m1tmc-community-linux-x86_64-ubuntu-24.04
./bin/m1tmc
```

Use a terminal window of at least 80×24 characters.

Community itself does not need Java. Use Minecraft **Java Edition**; Bedrock Edition is not supported. Online packet inspection also needs the bundled Java agent in the Minecraft profile you launch, as described below. Forward only mode (relay) can forward traffic without it.

## Quick start

### 1. Configure your connection

Launch m1tmc and press **F11** to open Settings. **Home → Setup help** (or **?** on Home) also explains these steps. Use **Tab** or **Shift+Tab** to move between controls and **Enter** to select.

Enter the Minecraft server hostname or IP address in **Server address**, without a port. Put the server's port in **Server port**; `25565` is the default. For example, split `mc.example.net:25570` into `mc.example.net` and `25570`. IPv6 addresses go in the address field without brackets.

The **Server address** and **Server port** identify the remote Minecraft server you are investigating. The separate **Local port** is the port your game connects to on your computer. Keep its default `25565` unless it is already in use. Enter the local address `127.0.0.1:25565` in Minecraft’s **Direct Connection** screen. Home shows this address under **Join from Minecraft**; Setup help shows it under **Direct Connection**.

Choose a connection mode:

- **Inspect (Java agent)** - Inspect encrypted online-mode connections using the included Java agent.
- **Forward only (no agent)** - Forward traffic without the Java agent. Encrypted packet contents remain unreadable.
- **Inspect (offline server)** - Inspect servers configured without online-mode encryption. No agent is needed for these connections.

For most online-mode servers, use **Inspect (Java agent)** and follow the Java agent instructions below.

### 2. Start m1tmc

Press **F10** to return Home and select **Start**. **Save settings** is optional: it remembers your configuration for the next launch, without starting a connection.

Wait until m1tmc is listening for connections. The Workbench opens automatically and shows the configured Minecraft server at the top. The local address to enter in Minecraft remains on Home and in Setup help. Listening means m1tmc is waiting for your game; it does not yet mean that you have joined the server. Saved settings never start the proxy automatically.

### 3. Connect Minecraft

Open Minecraft Java Edition and select **Direct Connection**.

Enter:

```text
127.0.0.1:25565
```

If you changed the local listen port, use that port instead.

Minecraft connects through m1tmc to the server you configured. If the server runs on the same computer, use different ports for the server and m1tmc.

### 4. Explore live traffic

Once connected, you can:

- Press **F1** to inspect live packets.
- Use the arrow keys to select a packet and **u** to inspect its bytes and fields.
- Press **n** to create an unsent Repeater draft from a packet.
- Use **Ctrl+F** to filter the packet display.
- Press **?** for contextual help.
- Open **F5 Server** for classified server observations, expandable command/channel groups, and their original packet evidence.
- Open **F6 Scripts** to edit saved scripts. **Ctrl+S** saves and keeps editing; **Ctrl+G** explicitly saves and runs eligible source. Unsaved buffers survive workspace navigation and listener restarts. Scripts and campaigns run one at a time.
- Open **F7 Runs** to preview saved results, settings, and generated variants, inspect original evidence, or compare runs. Saved files cannot execute.
- Open **F8 Status** for listener, selected-connection, traffic, and capture status. **d Diagnostics** exposes retention and technical counters.
- Open **F9 Logs** for operational events. Filter by severity or text, pause to inspect a message, and copy its full retained text.

The connection reaches **Play** after server login and configuration finish. Live packets should then appear in an inspection mode. Forward only keeps encrypted Play packets unreadable. A server-list ping may briefly show **Status** without joining a game. Protocol versions are detected automatically; there is no protocol number to configure for a normal connection.

To record a session, enable **Record Play packets** in Settings and choose a new filename. After stopping the connection, open the recording through **Home → Open capture**.

**F10** returns Home, **F12** stops the connection, and **Ctrl+C** or **Ctrl+D** exits m1tmc.

## Java agent

Minecraft online-mode connections use encryption. To inspect their packet contents, m1tmc includes a Java agent that integrates with Minecraft's Java runtime.

The Minecraft profile must use Java 17 or newer, as well as a runtime compatible with that Minecraft release. Check the runtime selected by your launcher, it may differ from your system Java. Prebuilt downloads do not require a JDK or an agent build.

The agent is included with every Community download:

```text
share/m1tmc/m1tmc-agent.jar
```

Add the appropriate `-javaagent` argument to your Minecraft launcher's **JVM arguments**, replacing the example path with the actual absolute path to the JAR.

**Windows example:**

```text
"-javaagent:C:\Users\USER\m1tmc-community-windows-x64\share\m1tmc\m1tmc-agent.jar"
```

**Linux example:**

```text
"-javaagent:/home/USER/m1tmc-community-linux-x86_64-ubuntu-24.04/share/m1tmc/m1tmc-agent.jar"
```

Use only the argument for your operating system. Keep the quotes if the path contains spaces.

Restart Minecraft after changing its JVM arguments. Run Minecraft and m1tmc as the same user, and start m1tmc before joining a server.

The default agent connection settings normally require no changes.

<details>
<summary>Advanced agent configuration</summary>

The default local agent socket paths are:

- Windows: `%LOCALAPPDATA%\m1tmc\run\agent.sock`
- Linux: `$XDG_RUNTIME_DIR/m1tmc-agent.sock`

To use a custom socket, change **Settings → Connection → Agent socket** with **Inspect (Java agent)** selected and add the following Minecraft JVM argument:

```text
"-Dm1tmc.agent.socket=ABSOLUTE_SOCKET_PATH"
```

Replace the placeholder with the same absolute path configured in m1tmc.

JVM arguments don't expand environment variables in these paths. Use the expanded path shown in Settings.

On Linux systems without `XDG_RUNTIME_DIR`, create a private directory owned by your user, then configure a socket path inside it. The directory must exist before starting the proxy.

</details>

## Troubleshooting

| Problem | Solution |
| --- | --- |
| Address already in use | Select another local listen port and update Minecraft's connection address. |
| Server address does not resolve | Enter only the hostname or IP in Server address, with the port in Server port. Check the spelling and your network connection. |
| Minecraft cannot join or disconnects immediately | Open **F9 Logs**. Check that the destination server is running and that its address and port are correct. Start m1tmc before joining its local Minecraft address. |
| No matching Java-agent key | Add the JVM argument to the Minecraft profile you actually launch, verify the absolute JAR path, and restart Minecraft. Run both programs as the same user; custom agent socket paths must match. |
| Agent socket is unset | Open **F11 → Connection → Agent socket** with Inspect (Java agent) selected and follow the custom socket instructions above. |
| Minecraft fails to launch after adding the agent | Check the JAR path and quotes, and the Java runtime selected by the launcher. The agent needs Java 17 or newer. |
| Encrypted packets are unreadable | Use Inspect (Java agent) with the included Java agent. |
| Minecraft version is unsupported for inspection | Run `m1tmc protocol-coverage --list-protocols` to see supported Minecraft releases. Use a listed client release compatible with the server, or choose Forward only (no agent) for forwarding without encrypted packet inspection. |
| Capture already exists | Select another filename. Existing captures aren't overwritten. |
| Terminal doesn't display correctly | Use a modern terminal with a window of at least 80×24. |
| Missing Linux libraries | Check the platform requirements below. |

To change connection settings after a failure, stop with **F12**, open **F11 Settings**, then return Home and start again. Reconnect Minecraft to the local address shown by m1tmc. Recording and scripts are optional. Most setups need no advanced settings.

For additional CLI commands, run:

```bash
./bin/m1tmc --help
```

On Windows, use `.\bin\m1tmc.exe --help`.

## Build from source

Community can also be compiled from source.

Linux requires C and C++23 compilers, CMake 3.20+, Boost, nlohmann_json, OpenSSL and Zlib. FTXUI 7.0.3 is used for the terminal interface and can be obtained automatically by CMake.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DM1TMC_BUILD_TUI=ON -DBUILD_TESTING=OFF
cmake --build build --target m1tmc --parallel
./build/m1tmc
```

To build the Minecraft Java agent, use JDK 21 and run the Gradle wrapper from `agent/`:

```bash
./gradlew build
```

The resulting JAR is `agent/build/libs/m1tmc-agent.jar`.
CMake installation does not install it. Release bundles include it under `share/m1tmc/`.

Windows source builds use Visual Studio 2022 with ClangCL. See the [build workflow](https://github.com/m1tmc/m1tmc/blob/main/.github/workflows/windows-bundle.yml) for the dependency and toolchain configuration.

<details>
<summary>Platform requirements</summary>

**Windows:** x64 with Unix-domain socket and modern terminal support. Windows Terminal is recommended. The distributed executable statically links its C++ runtime and third-party libraries, so a separate Visual C++ redistributable isn't required.

**Linux:** x86-64 with libraries compatible with the Ubuntu 24.04 build environment. The application requires compatible glibc, libstdc++, libgcc, OpenSSL 3 and Zlib. Support for older distributions, Alpine/musl and ARM isn't established.

On Ubuntu 24.04, install the runtime dependencies with:

```bash
sudo apt-get install libstdc++6 libgcc-s1 libssl3t64 zlib1g
```

The Java agent requires Java 17 or newer and a runtime compatible with the Minecraft version being launched. Java is not required to launch Community itself.

Each bundle includes `LICENSE`, `THIRD_PARTY_NOTICES.md` and `SOURCE.txt` at its root, with third-party redistribution notices under `share/licenses/m1tmc/`. `SOURCE.txt` identifies the source commit and links to its source code. Both platform archives for a release should identify the same commit as the release tag.

</details>

<details>
<summary>Verify a download (optional)</summary>

Each release includes SHA-256 checksums.

Download the `.sha256` file matching your archive and keep both files in the same directory.

**Linux:**

```bash
sha256sum --check m1tmc-community-linux-x86_64-ubuntu-24.04.tar.gz.sha256
```

**Windows:**

```powershell
Get-FileHash m1tmc-community-windows-x64.zip -Algorithm SHA256
Get-Content m1tmc-community-windows-x64.zip.sha256
```

Compare the result with the checksum published alongside the release.

</details>

---

m1tmc is an independent project and is not affiliated with or endorsed by Mojang Studios or Microsoft.
