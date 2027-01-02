# g3d

A 3D modelling engine in C that AI agents use to make game-ready assets for
mobile games. It has no window: an agent sends commands, looks at rendered
images of its work, and exports a file for a game engine.

![A treasure chest made by examples/chest.json](docs/images/chest.png)

This chest is one material and 996 triangles, with lighter versions of 450 and
232. The script that makes it is [examples/chest.json](examples/chest.json).

![An ammo box as a plain shape, as a detailed model, and baked](docs/images/ammo_box.png)

Baking moves detail into textures. Left: 156 triangles without textures. Middle: a
detailed model of 4,976 triangles. Right: the 156 triangles again, with the detail, shadows,
worn edges and dirt baked on ([examples/ammo_box.json](examples/ammo_box.json)).

![A gatehouse with a passage and windows cut out](docs/images/gatehouse.png)

The passage and windows are cut out of solid walls, and the bricks run on around them.
It is 724 triangles and one material ([examples/gatehouse.json](examples/gatehouse.json)).

![A tree with leaf cards, and a brick wall with ivy, soot and a crack](docs/images/plants.png)

Leaves are flat pictures cut close to their outline and lit as one soft mass. From far
away the whole tree becomes 8 triangles ([examples/tree.json](examples/tree.json)). The soot, crack and
ivy are laid over a plain wall ([examples/old_wall.json](examples/old_wall.json)).

![A character with its skeleton, and in a running pose](docs/images/explorer.png)

A character with 17 joints. The skeleton is given as a list of points, and the engine works
out which joints move each part ([examples/explorer.json](examples/explorer.json)).

![The character walking, and a treasure chest that opens](docs/images/animation.png)

The same character with the ready-made walk, and a chest that opens
([examples/treasure.json](examples/treasure.json)).

## What works now

- **Modelling:** boxes, round shapes, lathe, tube, outlines with depth and custom
  meshes; cutting, joining and overlapping shapes; extrude, inset, bevel, subdivide, mirror, repeat, taper, twist and roughen.
- **Materials:** generated wood, bark, brick, stone and metal, each with matching color,
  normal, roughness and occlusion maps; your own PNG and JPEG files.
- **Trim sheets:** one material and one set of images for a whole kit of assets.
- **Baking:** the detail of a heavy model on a light one, all materials combined into
  one, soft shadows, worn edges and dirt.
- **Soft shadows without textures:** stored in the vertices, for trim sheet assets.
- **Plants:** generated leaves, needles and grass, spread over any shape.
- **Decals:** cracks, stains, stripes, arrows or your own images, laid over a surface.
- **UVs:** worked out automatically, and again after every edit.
- **Preview images:** from any side, with wireframe, UV, normal and texture sharpness views.
- **Skeletons:** joints, automatic weights, parts that stay stiff, and test poses.
- **Animation:** ready-made idle, walk, run, bob, spin, open and close, or your own keys,
  with previews of several moments in one image.
- **Export:** GLB with LODs, a flat picture for far away, a collision shape, and a report against mobile limits.
- **Compression:** KTX2 textures and packed meshes, for files under half the size.
- **Import:** GLB and glTF models with their skeleton and animation.

In a [test with ten new agents](docs/QUALITY.md), 9 made an asset that passes every check:

![Ten assets made by agents that had never seen the engine](docs/images/quality_agents.png)

[docs/PROMPTS.md](docs/PROMPTS.md) has the plan the engine was built from.

## Build

You need CMake 3.16 or newer and a C and C++ compiler. On Windows, Visual Studio
with "Desktop development with C++" has both. Nothing else is downloaded.

```
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release
```

The program is `build/g3d`, or `build\Release\g3d.exe` with Visual Studio.

There is also a version written in Blood, with the same commands: see [docs/BLOOD.md](docs/BLOOD.md).

## Use it from an AI agent

Add it to an MCP client, such as Claude Code, Claude Desktop or Cursor. Files are
read and written only inside the `--root` folder.

```json
{
  "mcpServers": {
    "g3d": {
      "command": "C:\\path\\to\\g3d.exe",
      "args": ["mcp", "--root", "C:\\path\\to\\assets"]
    }
  }
}
```

Then ask for an asset, for example with the prompt at the end of
[docs/PROMPTS.md](docs/PROMPTS.md).

## Use it from the command line

```
g3d run examples/kit.json --root out    run a script
g3d help                                list the commands
g3d help bevel                          explain one command
```

![A rock, crate and barrel made by examples/kit.json](docs/images/kit.png)

`examples/kit.json` makes three assets. The crate and the barrel share one trim
sheet, written once to `out/kit/textures`.

## Using the exported files

- The default scene holds the nearest version. The `all_parts` scene also has the
  LODs (`_LOD1`, `_LOD2`) and the collision shape (`_collision`).
- For Godot 4, export with `"layout": "godot"`: the collision becomes a physics body.
  Godot makes its own LODs.
- For engines that cannot pick parts out of a file, `"layout": "separate"` writes each LOD
  and the collision as its own file.
- LODs are linked with the `MSFT_lod` extension. Engines that do not know it show
  only the nearest version, so connect the LODs by name there.
- Phones cannot use PNG directly. Either let your game engine compress the textures to
  ASTC or ETC2 when it builds the game, or export with `"compress"`:

| `compress` | What it does | Opened in |
|---|---|---|
| `none` | Plain GLB, the default. Every glTF reader opens it | all below |
| `textures` | KTX2 textures, which stay compressed in the memory of a phone | Godot 4, three.js, Babylon.js |
| `meshes` | Packed vertices and triangles | three.js, Babylon.js |
| `all` | Both | three.js, Babylon.js |

The result says how big the file and its textures would have been without it.
three.js needs its `KTX2Loader` and `MeshoptDecoder` for these files. An engine that
builds its own compressed textures gives sharper ones from the plain file.

## Libraries

In `third_party/`, unmodified: [cJSON](https://github.com/DaveGamble/cJSON),
[cgltf](https://github.com/jkuhlmann/cgltf) and
[meshoptimizer](https://github.com/zeux/meshoptimizer) (MIT),
[stb](https://github.com/nothings/stb) (MIT or public domain),
[MikkTSpace](https://github.com/mmikk/MikkTSpace) (zlib), and the needed parts of
[Basis Universal](https://github.com/BinomialLLC/basis_universal) 1.16.4 (Apache 2.0, with
[Zstandard](https://github.com/facebook/zstd) under BSD).

Coding agents should read [AGENTS.md](AGENTS.md) before changing the engine.
