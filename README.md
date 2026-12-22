<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="./docs/m1tmc-logo-dark.svg">
    <img src="./docs/m1tmc-logo-light.svg" alt="m1tmc Community" width="224">
  </picture>
</p>

<p align="center">
  <a href="https://m1tmc.com/">Website</a> &nbsp;
  <a href="https://m1tmc.com/docs/">Documentation</a> &nbsp;
  <a href="https://github.com/m1tmc/m1tmc/releases">Releases</a>
</p>

**m1tmc Community** is an open-source protocol workbench for Minecraft Java Edition.
It runs locally between your client and the server, allowing you to inspect, modify and automate live traffic from your terminal without a mod or server plugin.

[![A block digging packet with its decoded coordinates and original bytes](./docs/m1tmc-community.png)](./docs/m1tmc-community.png)

## What you can do

### Inspect live traffic

- Filter traffic, pin packets and watch specific packet types. Pause the view while traffic continues.
- Use the [byte inspector](https://m1tmc.com/docs/packet-inspection/#byte-inspector) to trace a field to its exact bytes and bits, or select bytes to find the fields they encode.
- Open an [entity’s timeline](https://m1tmc.com/docs/entities/) and trace changes in position, health or equipment back to the original packets.
- Inspect the server’s reported brand, commands and plugin channels. [Compare sessions](https://m1tmc.com/docs/server/) to see what changed.
- [Record traffic](https://m1tmc.com/docs/captures/) as JSONL. Reopen captures offline and compare packets across sessions.
- Check connection and capture statistics in **F8 Status** and search warnings and errors in **F9 Logs**.

### Edit and test packets

- Start with a live packet or a catalog template. Edit fields or raw bytes in [Repeater](https://m1tmc.com/docs/repeater/), review the differences and send the draft.
- [Intercept](https://m1tmc.com/docs/interception/) a matching packet before it reaches its destination. Forward it unchanged, edit it or drop it.
- Generate packet variants from field values, boundary cases or byte changes. [Compare test runs](https://m1tmc.com/docs/runs/) by delivery status, subsequent traffic and timing.

### Automate with `.m1t`

Write, run and trace programs in [F6 Scripts](https://m1tmc.com/docs/scripting/), including `.m1t` files exported from [m1tmc Pro](#m1tmc-pro). From the [command line](https://m1tmc.com/docs/cli/), you can validate scripts offline or monitor several live sessions at once.

- React to [events and timers](https://m1tmc.com/docs/m1t-events/). Measure the time between a digging packet and its [acknowledgement](https://m1tmc.com/docs/m1t-examples/#measure-a-block-action-response).
- Wait for a matching packet or apply rules to modify or drop packets automatically.
- Read and write [VarInts and NBT](https://m1tmc.com/docs/m1t-binary/), compare payloads and analyze [saved recordings](https://m1tmc.com/docs/m1t-recordings/).
- Watch [block changes](https://m1tmc.com/docs/m1t-regions/), compare two areas or detect when an entity crosses a boundary.
- Track [inventory changes](https://m1tmc.com/docs/m1t-inventory/), item transfers and merchant offers. Build [clickable menus](https://m1tmc.com/docs/m1t-menus/) that update as you play.
- Show scoreboards, draw [waypoints and paths](https://m1tmc.com/docs/m1t-visuals/) or play back recorded movement on your client.
- Play sounds, emit particles and change [time and weather](https://m1tmc.com/docs/m1t-effects/) locally.
- Calculate rolling averages, save and query measurements in [SQLite](https://m1tmc.com/docs/m1t-datasets/) and send selected results to [Discord or an HTTP endpoint](https://m1tmc.com/docs/m1t-webhooks/).

## Get started

Download the archive for your platform and its `.sha256` file from [Releases](https://github.com/m1tmc/m1tmc/releases).
Check the archive's SHA-256, extract the whole folder and open a terminal there.

- On **Windows x64**, run `.\bin\m1tmc.exe` in Windows Terminal.
- On **Linux x86-64**, run `./bin/m1tmc`. The Ubuntu 24.04 build uses the system libraries for OpenSSL 3, SQLite and Zlib.
- On **macOS** (experimental), use the matching Apple Silicon or Intel build and run `./bin/m1tmc`.

Use an 80 × 24 terminal or larger. Community starts without Java.

### Connect Minecraft

1. Press **F11** for **Settings** and open **Connection**.
   Enter the **Server address**, such as `mc.example.net:25565`.
2. Choose **Online inspection** for encrypted play and set up the Java agent below.
   Use **Offline-mode inspection** for an unencrypted offline-mode server or **Relay** to forward traffic without inspecting encrypted packets.
3. Choose **Save settings**, press **F10** for **Home** and select **Start connection**.
4. Press **F10** again to check the **Local address**. The port can change.
   In Minecraft, open **Multiplayer → Direct Connection** and join that address.
5. In m1tmc, choose **Open Workbench** on **Home**, then press **F1** for **Packets**.
   Select a packet with the arrow keys. Press `?` for help.
   Press **F12** to stop the connection.

### Java agent for Online inspection

Before launching Minecraft, find `share/m1tmc/m1tmc-agent.jar` in the extracted folder.
Add the following to your Minecraft profile's **JVM arguments**, keeping the existing arguments.

```text
"-javaagent:/mc/m1tmc-agent.jar"
```

Replace the example path with the JAR's absolute path, such as `C:\Games\m1tmc\share\m1tmc\m1tmc-agent.jar` on Windows.
Keep the quotes if the path contains spaces. If your launcher takes one argument per field, omit the quotes.
Restart Minecraft as the same user running m1tmc. The agent needs Java 8 or newer and your game may require a newer version.
Sending and interception require a supported session with the agent active.

Only inspect traffic you have permission to test. Captures can contain private messages and player identifiers.

<details>
<summary>Build Community from source</summary>

On Linux, use a C++23 compiler such as GCC 14, CMake 3.20+, Make or Ninja and JDK 21 for the agent.
Install development packages for Boost.Asio, nlohmann_json, OpenSSL, SQLite 3.38+ and Zlib.
CMake fetches fast_float 8.4.0 and, if missing, FTXUI 7.0.3. The first build needs network access.
If you use Ninja, add `-G Ninja` to the first command.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build
(cd agent && ./gradlew build)
./build/m1tmc
```

Use `agent/build/libs/m1tmc-agent.jar` for Online inspection.
For Windows, see the [ClangCL and vcpkg build](https://github.com/m1tmc/m1tmc/blob/main/.github/workflows/windows-bundle.yml).

</details>

## m1tmc Pro

[m1tmc Pro](https://m1tmc.com/pro/) is the desktop edition of m1tmc. It shares Community’s protocol engine and `.m1t` scripting language.

- Explore terrain reconstructed in 3D from live packets. Use [World Inspector](https://m1tmc.com/docs/pro-world/) to find open doors in loaded chunks or inspect a block’s collision shape.
- Follow an entity or switch to its point of view. Double-click a movement or equipment change in its [history](https://m1tmc.com/docs/pro-entities/) to open the original packet.
- Compare packet counts and payload sizes in [live traffic charts](https://m1tmc.com/docs/pro-traffic/). Open a packet, [edit a copy](https://m1tmc.com/docs/pro-drafts/) using fields, JSON or hex and see exactly which bytes changed.
- Build [visual workflows](https://m1tmc.com/docs/pro-workflows/) with events, conditions and reusable functions. Select a node to see the `.m1t` code it generates and [export the program](https://m1tmc.com/docs/pro-scripts/) to run in Community.
- Right-click a block, entity or region to [run a workflow from World](https://m1tmc.com/docs/pro-world-inputs/). For example, select an area and send a [Discord alert](https://m1tmc.com/docs/pro-integrations/) when a player enters it.
- Design [inventory menus](https://m1tmc.com/docs/pro-menus/) by dragging items into slots. Connect clicks to workflow steps and update individual items as you play.
- [Test a packet handler](https://m1tmc.com/docs/pro-testing/) against a recording. During a live run, [trace a result](https://m1tmc.com/docs/pro-execution/#inspect-a-run) back to the node that produced it.
- Save measurements in SQLite and [explore the data](https://m1tmc.com/docs/pro-data/). Plot a column, run a SQL query or export filtered results as CSV.

## Contributing and license

Bug reports and focused changes are welcome. Read the [contributing guide](https://github.com/m1tmc/m1tmc/blob/main/CONTRIBUTING.md).
Community uses the [Mozilla Public License 2.0](LICENSE). See [third-party notices](THIRD_PARTY_NOTICES.md) for other licenses.
Release bundles identify the exact source revision in `SOURCE.txt`.

m1tmc is an independent project and is not affiliated with or endorsed by Mojang Studios or Microsoft.
