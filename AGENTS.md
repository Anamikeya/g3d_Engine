# g3d: context for coding agents

Read this before changing the code. It says what the engine is, how it is put
together, and the rules every change follows. The step-by-step build plan is in
[docs/PROMPTS.md](docs/PROMPTS.md).

## What it is

g3d is a headless 3D modelling engine, written in C, that **AI agents** use to
make **game-ready assets for mobile games**. Think of Blender with the window
removed: an agent sends commands, reads structured results, looks at rendered
images of its work, and exports a file a game engine can load.

- **User:** an AI agent, through an MCP server or a script file. No person models by hand.
- **Output:** `.glb` (glTF 2.0) files, one per asset. Assets made together form a
  **kit** that shares materials and texture files.
- **Look:** as realistic as a phone allows. Detail comes from textures, baking and
  light, not from triangles.
- **Reference:** [Sculta](https://github.com/wrong-nebula/sculta) is a similar
  engine in Rust, aimed at general and CAD modelling. g3d differs by finishing
  the asset for a game: textures, distance versions, collision, skeleton,
  animation and mobile limits, all in one tool. Sculta is GPL-3.0. Do not read
  its source while working here and do not copy code, docs or command syntax from it.

## What a finished asset contains

| Part | Requirement |
|---|---|
| Mesh | Clean triangles, correct outward faces, normals with hard and soft edges |
| UVs | On every mesh, without overlap unless tiling was asked for |
| Material | glTF metallic-roughness, as few materials as possible (each is a draw call) |
| Textures | Power-of-two PNG or JPEG, inside the file or shared by a kit |
| LODs | Simpler versions for distance, sharing the same materials |
| Collision | A simple closed shape: box or convex hull |
| Skeleton | For assets that bend: joints with at most 4 weights per vertex |
| Animation | Named clips on the skeleton |
| Report | Triangles, vertices, materials, texture sizes, file size, and warnings |

## Realism on a mobile budget

A phone is slowed down mostly by many draw calls, large textures, overlapping
transparent surfaces and tiny triangles. These techniques give realism without
them. "Prompt" is the step in [docs/PROMPTS.md](docs/PROMPTS.md) that adds each one.

| Technique | What it gives | Prompt |
|---|---|---|
| Bevels with weighted normals | Edges catch light like real objects, with few triangles | 2 |
| Full texture sets | Every surface has matching color, normal and roughness maps | 3 |
| Channel packing | Occlusion, roughness and metallic share one image | 3 |
| Trim sheets | One texture set of reusable strips covers a whole kit with one material | 3 |
| Tiling textures | Large surfaces stay sharp with a small image | 3 |
| Mirrored and overlapping UVs | The same pixels are used many times | 3 |
| Shared texture files | A kit loads its textures once | 6 |
| LODs and cheap vertex order | Less work for distant objects | 6 |
| High to low baking | Millions of triangles of detail become a normal map | 8 |
| Baked ambient occlusion | Soft contact shadows at no cost | 8 |
| Even texel density | No asset looks blurrier than its neighbour | 9 |
| Vertex colors | Dirt, wear and shading that hide repetition, with no texture | 9 |
| Edge wear and dirt masks | Surfaces look used instead of plastic | 9 |
| Atlasing | Many small materials become one draw call | 9 |
| Decals | Unique detail over shared textures | 11 |
| Alpha cards | Leaves, hair and grass from flat pieces, cut to waste few pixels | 11 |
| Impostors | Far objects become one flat picture | 11 |
| ASTC and KTX2 | Textures take a fraction of the memory | 14 |

Rules that follow from this:

- Prefer one material and one trim sheet for a kit over a texture per asset.
- Prefer solid surfaces, then cut-out alpha. Use blending only for glass and effects.
- Spend triangles on the outline of the shape. Put everything else in textures.
- Real materials are never pure black, pure white or evenly rough. Metallic is 0 or 1.

### Default mobile limits

These are starting values, not platform rules. Each can be changed per export.

| Limit | Default | When exceeded |
|---|---|---|
| Triangles in the nearest version | 5,000 | Simplified to fit |
| Texture width and height | 1,024 px | Scaled down |
| Materials | 2 | Warning |
| Vertices per mesh part | 65,535 | Warning, because 32-bit indices are needed |
| Joints | 64 | Warning |

## How agents use it

One program, `g3d`:

```
g3d run script.json     run a script and print results as JSON
g3d mcp --root DIR      MCP server over stdin/stdout, files kept inside DIR
g3d help [command]      command reference
```

A script is a list of commands. The same command table drives scripts, the MCP
server and the help text, so they can never disagree.

```json
[
  {"op": "add", "name": "body", "shape": "box", "size": [1, 1, 1]},
  {"op": "inset", "object": "body", "select": "sides", "amount": 0.12},
  {"op": "extrude", "object": "body", "select": "last", "distance": -0.05},
  {"op": "surface", "name": "wood", "pattern": "planks", "color": "#a8743f"},
  {"op": "assign", "object": "body", "material": "wood"},
  {"op": "render", "file": "crate.png"},
  {"op": "export", "file": "crate.glb"}
]
```

The MCP server has only two tools, to use little of the agent's context:
`run` takes a list of commands and returns results plus any rendered images, and
`help` returns the reference for one command.

### Rules for the interface

1. **All or nothing.** If one command in a list fails, the scene goes back to
   how it was before the list. `undo` reverts the last successful list.
2. **Errors teach.** Say which command and value was wrong, what is allowed, and
   how to fix it. Unknown parameters are errors, never ignored.
3. **Select by meaning.** Faces are chosen by direction, position, material or
   "the result of the last edit", so agents need not track face numbers.
4. **Report facts.** Every edit returns size and triangle count. Problems
   such as holes or a value that had to be reduced are always reported.
5. **Repeatable.** The same script gives the same model on every machine. Random
   effects take a seed.
6. **No display or graphics card.** Previews come from a software renderer.

### Conventions

- Metres, Y up, right-handed, the front of the asset faces +Z (same as glTF).
- Angles are in degrees. Colours are sRGB hex, such as `#a8743f`.
- Faces are counter-clockwise seen from outside.

## Code layout

Dependencies point downwards only. `src/` is C11, except for the small `ktx2.cpp`, in this order:

| File | Job |
|---|---|
| `main.c` | Command line |
| `mcp.c` | MCP protocol |
| `commands.c` | Command table, checking input, running lists of commands, undo |
| `gltf.c` | Reading and writing glTF |
| `render.c` | Software renderer |
| `bake.c` | Casting rays: baked textures, soft shadows, wear and dirt, far-away pictures |
| `surface.c` | Reading a material and its normal map at a point |
| `model.c` | Turning the scene into triangles; LODs; collision hull |
| `cards.c` | Flat pieces: scattering leaves and grass, laying decals, thinning them for LODs |
| `animation.c` | Clips: keys, blending, ready-made motions, leaving out needless keys |
| `skeleton.c` | Which joints move each vertex, and test poses |
| `scene.c` | Objects, materials, images, trim sheet strips, joints |
| `cutout.c` | Drawing see-through images: plants, cracks, stains, markings |
| `texture.c` | Loading, resizing, generating and encoding images |
| `ktx2.cpp` | KTX2 textures; the only file that uses Basis Universal |
| `uv.c` | UV unwrapping and fitting faces to trim sheet strips |
| `edit.c` | Extrude, inset, bevel, subdivide, mirror, deform |
| `boolean.c` | Cutting and joining closed meshes |
| `shapes.c` | Starting shapes |
| `mesh.c` | Polygon mesh, edge lookup, normals, triangulation, checks |
| `core.c` | Vectors, memory, errors, files |

While modelling, meshes hold **polygons**, because extrude, inset and bevel need
them. Triangles are made only for rendering and export. UVs are remembered as a
method and recomputed after an edit, so they never go stale. A face can instead
belong to a trim sheet strip. A scene can hold several assets: `export` takes the
objects that make up one asset, and can write textures as shared files.

Tangents are made with MikkTSpace for every part with a normal map, and are used
the same way in baking, previews and export, so all three agree. Soft shadows from
the `shadow` command are settings on the scene: they are worked out again for
each preview and export, and written as vertex colours.

LODs are made from the bare shape, and materials and UVs are then put back on it.
Imported models with painted textures are the exception: their finished triangles
are simplified, because their UV seams cannot be worked out again.

Faces cut from one flat face share a `patch` number, so a trim sheet strip runs on
around windows and holes instead of starting again on every piece.

Leaves and decals are faces marked as a `card`. Their UVs are fixed, checks for holes
skip them, and they cast no soft shadows. Leaves are lit as one soft mass, with a
separate face for each side, so no material needs to be double-sided. For LODs, cards
are thinned out and enlarged, while the solid shape is simplified.

Weights are, like UVs, worked out when needed: a vertex follows the nearest bones unless
weights were set for it or came with an imported file. New vertices from later edits are
automatic again. At rest no joint is turned, only placed, so a pose is given around the axes
of the scene. Before LODs are made the weights are fixed, and simplifying also looks at two
bent poses, which keeps the rows of vertices that elbows need.

A clip stores how each joint differs from rest: a turn, a move and a scale, as many keys with
straight blends between them. Curves are turned into such keys when the clip is made, and keys
that make no visible difference are left out at export. A joint moved by only some of the
exported clips is put back to rest by the others. Things that move without bending, like a lid,
are also joints, with `weights` naming one joint, so that the asset stays one draw call. On
import, moving parts of a model become joints in the same way.

The far-away picture (`impostor`) is drawn at export from the nearest version, front,
right, back and left, into one image. It is added to a copy of the scene, never to the
scene itself.

`compress` on `export` packs meshes with `EXT_meshopt_compression`, textures as KTX2, or
both. Positions become 16-bit numbers around the origin with one scale for all versions, kept
in the node or, for skinned meshes, in the inverse bind matrices. Normal maps use UASTC and
the rest ETC1S. The mip levels are made here, with alpha coverage kept and normals
made unit length again. Encoding uses one thread, so the same script gives the same file.
Sizes before compression come from writing the plain file without saving it.

`blood/` holds the same engine written in Blood, and [docs/BLOOD.md](docs/BLOOD.md) explains it. This file is about the C version,
which is the reference.

## Known limits

- `boolean` refuses results that are not closed, such as shapes that touch only
  along an edge. Its error says to move one slightly.
- Extruding two face groups that touch at a single point leaves an edge shared by
  four faces. The result reports it as `bad_edges`.
- `bake` freezes the UVs. Later edits that add faces leave the new ones without
  sensible texture coordinates, so baking comes last.
- `bake` fills one object at a time. Detail of a neighbouring piece within
  `distance` can be picked up; use a smaller distance or bake the pieces apart.
- Wear needs edges thicker than `edge`. Large rounded edges show little of it.
- `boolean` and `bake` refuse objects with leaves or decals. Add those last, and do not
  reshape the surface under a decal afterwards.
- Card images in a plain file have mipmaps made by the game engine. There, turn on its option to keep alpha
  coverage, or thin leaves fade in the distance.
- The far-away picture is made for looking from the side, not from above.
- A joint that twists far narrows the surface around it, as in all games. Spread large
  twists over two joints.
- glTF cannot say that a clip repeats. Layout `godot` marks it in the name, which Godot reads;
  in other engines, turn on looping there.
- Ready-made `walk` and `run` are for two legs. Animate four legs with `keys`.
- Godot 4 leaves out what is not in the main scene, and Godot 3 shows everything at once.
  Use the export layouts `godot` and `separate`.
- Godot 4 cannot read compressed meshes, so layout `godot` refuses them. Animation and collision
  shapes are never compressed.
- Compressing textures takes some seconds per asset. Leave it for the last export.
- Rust and moss from `patches` can stop abruptly where the texture of a surface has a seam.
- Imported normals are replaced by ones worked out from a 60 degree angle.

### Libraries

All are in `third_party/`, unmodified, so a build needs no download:
cJSON (JSON), cgltf (reading glTF), MikkTSpace (tangents), stb_image and stb_image_write (images),
meshoptimizer (LODs and compressed meshes; C++ inside, called through its C interface), and
Basis Universal (KTX2 textures; C++, only used by `ktx2.cpp`). Ask before
adding another. Never add one with a GPL licence.

## Coding rules

- C11, no compiler extensions. C++ only in `ktx2.cpp`, because its library is C++. Must build with MSVC, GCC and Clang, on Windows
  and Linux, without warnings at `/W3` and `-Wall -Wextra`.
- Public names start with `g3d_`. Everything else is `static`.
- A function that can fail returns `bool` and explains with `g3d_fail("...")`.
  Never print from the engine and never exit on bad input.
- Allocate with `g3d_alloc`; the caller frees what it is given.
- Treat every file and command as hostile: check counts, indices and sizes.
- Comments say why, not what.

## Definition of done for any change

1. It builds without warnings and `ctest` passes.
2. New behaviour has a test, including one for wrong input.
3. A script in `examples/` uses it, and you have **looked at the rendered image**.
4. The exported file has no errors in the Khronos glTF validator.
5. The command's help text is complete enough to use without reading the code.
