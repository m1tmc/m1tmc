# m1tmc Community

A Minecraft Java protocol workbench for inspecting, modifying and recording network traffic through a terminal interface.

## Features

- Live packet inspection and modification
- Encrypted session inspection using a local Java agent
- Packet captures and offline analysis
- Scripting and programmable traffic transformations
- Entity tracking and server investigation

## Build

Requires Linux, a C++23 compiler, CMake 3.20+, Boost, nlohmann_json, OpenSSL and Zlib.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

## Usage

Launch the terminal interface:

```bash
./build/m1tmc
```

Configure the upstream server in **Settings**, start the proxy and connect Minecraft to the local listening address.

For a simple command line relay:

```bash
./build/m1tmc --mode relay --tui on 127.0.0.1 25565 SERVER_HOST SERVER_PORT
```

### Encrypted connections

For packet inspection on online-mode servers, build the Java agent:

```bash
cd agent
./gradlew build
cd ..
```

Add these arguments to Minecraft's JVM configuration:

```text
-javaagent:/absolute/path/to/agent/build/libs/m1tmc-agent.jar
-Dm1tmc.agent.socket=/absolute/path/to/m1tmc-agent.sock
```

Start the proxy with the matching socket path:

```bash
./build/m1tmc --mode agent-intercept --agent-socket /absolute/path/to/m1tmc-agent.sock --tui on 127.0.0.1 25565 SERVER_HOST SERVER_PORT
```

Connect Minecraft to `127.0.0.1:25565`.

For available commands and options:

```bash
./build/m1tmc --help
```
