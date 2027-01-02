# g3d in Blood

`blood/` holds a second version of g3d, written in [Blood](https://github.com/anomalyco/blood). It has
the same 36 commands, MCP server, command line and help as the C version in `src/`, so scripts run in
either one. The C version is still the reference.

## Build it

1. Install Blood 0.0.30. The language changes between releases, so `package.blood` names this one.
   It also needs Clang. On Windows, Blood is experimental: see its
   [Windows guide](https://github.com/anomalyco/blood/blob/HEAD/docs/windows-bootstrap.md). With Visual
   Studio 2026, Clang must be version 22 or newer (`winget install LLVM.LLVM`).
2. Run these from the folder of the repository:

```
mkdir build
blood build -o build/g3d
blood test
build/g3d run examples/tree.json --root build
```

On Windows the program is `build\g3d.exe`. Blood builds for processors with AVX2, which most made
since 2013 have.

## What is not Blood

Three libraries stay in C and C++, as in the C version: meshoptimizer, MikkTSpace and Basis Universal.
`blood/native/` connects them. Reading and writing JSON, glTF, PNG and JPEG is done in Blood.

## Differences from the C version

- PNG files are smaller, because Blood packs them better. The pixels are the same.
- Distance versions can have a few vertices more or less, and colors can differ by 1 of 255.
- `save_script` and `run` lay out their JSON a little differently.

## Where things are

| Files | What they do |
|---|---|
| `core`, `mesh`, `shapes`, `edit`, `uv`, `boolean` | Numbers, shapes and changing them |
| `scene`, `texture`, `cutout`, `cards` | Materials, images, leaves and decals |
| `skeleton`, `animation` | Joints and clips |
| `model`, `bake`, `render` | Distance versions, baking and previews |
| `files`, `json`, `gltf_read`, `gltf_write` | Files |
| `session`, `commands_*` | What agents call; the table with all help is in `commands_table` |
| `mcp`, `main` | The MCP server and the command line |
| `checks` | Tests that go through the commands |

When a command changes in one version, change it in the other and compare what both print for
`examples/*.json`.
