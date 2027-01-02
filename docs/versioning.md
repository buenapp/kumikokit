# Versioning

Kumiko Kit is pre-1.0. Until 1.0:

- An addition to the public headers raises the last number (0.1.0 to 0.1.1).
  Code written for the older version still compiles.
- A change that can break existing code raises the middle number (0.1.x to
  0.2.0). The pull request says what an app has to change.
- Changes outside the public headers do not raise the version.

The CMake package uses `SameMinorVersion` compatibility: an app that asks for
`0.1` gets any `0.1.x` and is refused `0.2.0`, while an app that asks for
`0.1.1` is refused an older `0.1.0`. An app can require a minimum version with:

```cmake
find_package(KumikoKit 0.1.1 REQUIRED)
```

Authors: the pull request that changes the public headers raises the version.
