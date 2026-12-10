# a2a-cc

[![License](https://img.shields.io/badge/License-Apache_2.0-blue.svg)](LICENSE)

A C++17 [Agent2Agent (A2A)](https://a2a-protocol.org) protocol SDK shipped as a shared library.
It mirrors the capabilities of the [A2A Python SDK](https://github.com/a2aproject/a2a-python)
for building A2A clients and servers on Windows, Linux, and macOS.

## Features

- **Protocol support:** A2A Specification `1.0`, with a compatibility path for `0.3`
- **Transports:** JSON-RPC, HTTP+JSON (REST), and gRPC (client and server)
- **Agent runtime:** executor model, single-flight tasks, cancel, subscribe, and streaming (SSE)
- **Persistence:** in-memory and SQLite task stores with optimistic concurrency
- **Push notifications:** config CRUD, URL safety checks, and outbound delivery hooks
- **Agent cards:** well-known card fetch, legacy field rewrite, and JWS/ES256 signing helpers
- **Plugins:** before/after hooks for request handling and push delivery

### Compatibility matrix

| Spec version | Transport | Client | Server |
| --- | --- | :---: | :---: |
| **1.0** | JSON-RPC | yes | yes |
| **1.0** | HTTP+JSON / REST | yes | yes |
| **1.0** | gRPC | yes | yes |
| **0.3** (compat) | JSON-RPC | yes | yes |
| **0.3** (compat) | HTTP+JSON / REST | yes | yes |
| **0.3** (compat) | gRPC | yes | yes |

## Requirements

- CMake 3.24 or newer
- Ninja
- A C++17 toolchain (MSVC, GCC, or Clang)
- [`VCPKG_ROOT`](https://vcpkg.io/) pointing at a working [vcpkg](https://github.com/microsoft/vcpkg) checkout

Dependencies are installed from the project `vcpkg.json` manifest:

- `protobuf`
- `grpc`
- `sqlite3`
- `openssl`

## Build

Configure once, then build. vcpkg installs the dependencies on the first configure.

### Windows (MSVC)

Use an x64 Visual Studio developer shell (for example **x64 Native Tools Command Prompt**,
or run `VsDevCmd.bat -arch=x64 -host_arch=x64` first). Ninja needs the MSVC environment
on `PATH`.

```bat
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=%VCPKG_ROOT%\scripts\buildsystems\vcpkg.cmake
cmake --build build
```

Artifacts:

- `build\a2a.dll`
- `build\hello_agent.exe`
- `build\a2a_tests.exe`

### Linux / macOS

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake
cmake --build build
```

Artifacts:

- `build/liba2a.so` (Linux) or `build/liba2a.dylib` (macOS)
- `build/hello_agent`
- `build/a2a_tests`

## Tests

The suite covers errors, util, JSON, agent cards, v0.3 compatibility, signing vectors,
task stores, runtime semantics, client transport selection, and wire-level HTTP/gRPC.

```bat
REM Windows — put the build output and vcpkg runtime DLLs on PATH
set PATH=%CD%\build;%CD%\build\vcpkg_installed\x64-windows\bin;%PATH%
build\a2a_tests.exe
```

```bash
# Linux / macOS — put the shared library search path next to the binary
# Adjust the vcpkg triplet (for example x64-linux, arm64-osx) if needed.
export LD_LIBRARY_PATH="$PWD/build:$PWD/build/vcpkg_installed/x64-linux/lib:${LD_LIBRARY_PATH:-}"
# On macOS, also set DYLD_LIBRARY_PATH the same way when required.
./build/a2a_tests
```

A successful run prints `ok` and exits with status `0`.

## Quick start

`examples/hello_agent` starts a local agent and can also act as a client.

```bash
# Terminal 1 — serve (default HTTP 41241, gRPC 50051)
./build/hello_agent serve

# Terminal 2 — call the agent card URL
./build/hello_agent call http://127.0.0.1:41241 world
```

On Windows use `build\hello_agent.exe` with the same arguments.

Minimal client sketch:

```cpp
#include "a2a/a2a.hpp"

auto client = a2a::Client::CreateFromUrl("http://127.0.0.1:41241");
lf::a2a::v1::SendMessageRequest request;
request.mutable_message()->set_role(lf::a2a::v1::ROLE_USER);
request.mutable_message()->add_parts()->set_text("world");
client->SendMessage(request, [](const lf::a2a::v1::StreamResponse& event) {
  // Handle message / task events.
  return true;  // return false to stop a stream early
});
```

Public headers live under `include/a2a/`. Start with `a2a/a2a.hpp`.

## Project layout

| Path | Purpose |
| --- | --- |
| `include/a2a/` | Public C++ API |
| `src/` | Library implementation |
| `proto/` | A2A `1.0` and `0.3` protobuf definitions |
| `examples/hello_agent/` | Sample server/client |
| `tests/` | Unit and wire tests |
| `third_party/` | Vendored helpers (for example cpp-httplib, googleapis stubs) |
| `vcpkg.json` | Dependency manifest |

## Contributing

Issues and pull requests are welcome. Please keep changes focused, follow the existing
code style, and make sure `a2a_tests` still prints `ok` before opening a PR.

## License

This project is open source under the [Apache License 2.0](LICENSE).
