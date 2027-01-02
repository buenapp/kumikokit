# Blocks

A Kumiko Kit Block is a library in its own repository that adds one set of
related controls on top of Kumiko Kit. An app links only the Blocks it uses.
There are no Blocks yet.

## Core or Block

| Belongs in | When |
|---|---|
| Core | Most desktop systems provide the control, or it needs platform code |
| A Block | The control is specialist and can be built on the public headers alone |

Existing controls stay in the core; moving one to a Block is a separate
decision.

A Block uses only the Kit's public headers and never includes files from
`src/`. If it needs something private, the Kit gets a small general feature
through its own issue. The core never depends on a Block. A Block may use
another Block only if its README says so.

## Names

- Repository: `kumikokit-block-<name>`
- CMake target: `KumikoKit::Blocks::<Name>`
- Public headers: `kumikokit/blocks/<name>/`
- Namespace: `kumiko::blocks::<name>`

## Requirements

A Block must:

- run on the same platforms as the Kit: FreeBSD, Linux, Windows, macOS and
  Haiku, with no platform branches;
- have headless tests and a small demo;
- support keyboard use and screen reader support;
- take its colors from `Theme`;
- follow the Kit's dependency license rule: zlib, BSD, MIT or MPL compatible.

## Kit version and CMake

The app chooses the Kit version. A Block links `KumikoKit::kumikokit-core`
from the app and never brings its own copy of the Kit. Its README lists the
Kit version and commits it was tested with. See [Versioning](versioning.md).

This Block CMake example works when the app has an installed Kit or has
already added the Kit from source before adding the Block:

```cmake
cmake_minimum_required(VERSION 3.24)
project(kumikokit-block-example LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT TARGET KumikoKit::kumikokit-core)
  find_package(KumikoKit CONFIG REQUIRED)
endif()

add_library(kumikokit-block-example STATIC src/example.cpp)
add_library(KumikoKit::Blocks::Example ALIAS kumikokit-block-example)
target_include_directories(kumikokit-block-example PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_link_libraries(kumikokit-block-example PUBLIC KumikoKit::kumikokit-core)
```

## Limits today

- The styling helpers in `src/ui/widget_style.h` are private, so a Block
  cannot include them.
- `a11y::Role` has no `Table`, `Grid`, `Row`, `Cell` or `Document` entry.

## Publishing

Blocks are developed internally and published as snapshots beside the public
Kit.
