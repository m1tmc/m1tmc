<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="./docs/m1tmc-logo-dark.svg">
    <img src="./docs/m1tmc-logo-light.svg" alt="m1tmc Community" width="224">
  </picture>
</p>

<p align="center">
  <strong>Explore Minecraft packets in your terminal.</strong>
</p>

<p align="center">
  <a href="https://m1tmc.com/">Website</a> &nbsp;
  <a href="https://m1tmc.com/docs/">Documentation</a> &nbsp;
  <a href="https://github.com/m1tmc/m1tmc/releases">Releases</a>
</p>

**m1tmc Community** is an open-source protocol workbench for Minecraft Java Edition.
It runs between your client and the server, so you can inspect live packets without a mod or server plugin.

[![A block digging packet with its decoded coordinates and original bytes](./docs/m1tmc-community.png)](./docs/m1tmc-community.png)

## What you can do

- Inspect decoded fields alongside the raw bytes. Pause the view without stopping traffic.
- Track entities and see which packets changed their position or health.
- Hold a matching packet, edit its fields and decide whether to forward or drop it.
- Send packet variants on supported connections and compare test results.
- Review captures offline or automate repeatable checks with `.m1t` scripts and the CLI.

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
5. Press **F1** in m1tmc to open **Packets**. Select a packet with the arrow keys. Press `?` for help.
   Press **F12** to stop the connection.

### Java agent for Online inspection

Before launching Minecraft, find `share/m1tmc/m1tmc-agent.jar` in the extracted folder.
Add the following to your Minecraft profile's **JVM arguments**, keeping the existing arguments.

```text
"-javaagent:/mc/m1tmc-agent.jar"
```

Replace the example path with the JAR's absolute path, such as `C:\Games\m1tmc\share\m1tmc\m1tmc-agent.jar` on Windows.
Keep the quotes if the path contains spaces.
Restart Minecraft as the same user running m1tmc. The agent needs Java 8 or newer and your game may require a newer version.
Sending and interception require a supported session with the agent active.

Only inspect traffic you have permission to test. Captures can contain private messages and player identifiers.

<details>
<summary>Build Community from source</summary>

On Linux, use a C++23 compiler such as GCC 14, CMake 3.20+, Make or Ninja and JDK 21 for the agent.
Install development packages for Boost.Asio, nlohmann_json, OpenSSL, SQLite 3.38+ and Zlib.
CMake fetches fast_float 8.4.0 and, if missing, FTXUI 7.0.3. The first build needs network access.

```sh
cmake -S . -B build \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON
cmake --build build --parallel 4
ctest --test-dir build
(cd agent && ./gradlew build)
./build/m1tmc
```

Use `agent/build/libs/m1tmc-agent.jar` for Online inspection. CMake does not install the JAR.
For Windows, see the [ClangCL and vcpkg build](https://github.com/m1tmc/m1tmc/blob/main/.github/workflows/windows-bundle.yml).

</details>

## Contributing and license

Bug reports and focused changes are welcome. Read the [contributing guide](https://github.com/m1tmc/m1tmc/blob/main/CONTRIBUTING.md).
Community uses the [Mozilla Public License 2.0](LICENSE). See [third-party notices](THIRD_PARTY_NOTICES.md) for other licenses.
Release bundles identify the exact source revision in `SOURCE.txt`.

[m1tmc Pro](https://m1tmc.com/pro/) offers a desktop interface with live world reconstruction, visual workflows and advanced packet inspection.

m1tmc is an independent project and is not affiliated with or endorsed by Mojang Studios or Microsoft.
