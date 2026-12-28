# Prompts to build g3d

Give these to a coding agent one at a time, in order, starting each in the
repository so that it reads [AGENTS.md](../AGENTS.md). Check the "Done when"
line before moving on. Prompts 1 to 7 make the first usable version. 8 to 15 add
the remaining realism, animation and compression.

**Status:** 1 to 14 are built. 15 is under way: the requests and the scorer exist, and the engine's author has made all ten
assets. The run with fresh agents is still to do.

Start every session with:

> Read AGENTS.md and follow it. Look at the existing code before writing any.
> Do only the step below. When finished, build, run the tests, and show me the
> rendered images and test results.

## First version

### 1. Mesh core

> Create the CMake project and the base of the engine: vector maths, memory,
> error reporting and file reading in `core.c`, and a polygon mesh in `mesh.c`
> where a face can have any number of corners. Include finding neighbouring faces
> by edge, normals that are smooth or hard depending on an angle, triangulation
> that handles concave faces, and a check that reports open edges, badly joined
> edges, zero-area faces, separate pieces and volume. In `shapes.c` add box,
> plane, cylinder, cone, sphere, icosphere, torus, lathe (a profile spun around
> Y), tube (a circle swept along a path) and prism (an outline given depth).

**Done when:** tests show every solid shape is closed, faces outwards, and has
the volume expected from its formula.

### 2. Modelling edits

> In `edit.c` add extrude, inset (with depth, for panels), bevel of sharp edges,
> Catmull-Clark subdivision, delete faces, mirror with the middle joined, taper,
> twist, and roughen with seeded noise. Edits work on selected faces and leave the
> new faces selected so that edits can be chained. If a bevel is too large, reduce
> it until it fits and report the size used. If an inset is too large, fail and
> say so. Weight normals by face area, so that flat faces beside a bevel stay flat
> and only the bevel looks round.

**Done when:** tests show each edit keeps a closed mesh closed, and that edits can
be chained on a box, a cylinder and a sphere.

### 3. UVs, texture sets and trim sheets

> Add UV unwrapping: a smart method that packs non-overlapping pieces, plus box,
> planar and cylinder projection. Remember the method on the mesh and recompute
> after edits. Add images: load PNG and JPEG, resize to a power of two, and
> generate tiling surfaces (planks, bricks, noise, metal and others) from two
> colours and a seed. Each generated surface is a full set made from one height
> field: color, normal map, and one image with occlusion, roughness and metallic
> packed into its channels.
>
> Add trim sheets: one texture set and one material, made of named horizontal
> strips, each with its own surface. Selected faces can be fitted to a strip, which
> repeats along its length and stays continuous across neighbouring faces.

**Done when:** tests show smart UVs stay inside 0 to 1 without overlapping, patterns
tile, trimmed faces stay inside their strip, and a crate and a barrel share one sheet.

### 4. Preview renderer

> Write a software renderer that needs no window or graphics card. It draws the
> scene from named views (iso, front, back, left, right, top, bottom) or from a
> chosen angle, several to an image, framed automatically, with smooth edges.
> Support base colour, metallic, roughness, emissive and normal maps. Add modes
> that help an agent find mistakes: wireframe showing the real polygon edges with
> selected faces highlighted, a UV checker, and normals as colours. Hide back
> faces as a game engine would, so flipped faces show up.

**Done when:** a sample scene renders correctly in every mode, and you have looked
at the images.

### 5. Commands and scripts

> Build the command table in `commands.c`: each entry has a name, a description,
> typed parameters with limits, and a function. Use it to check input, print help
> and produce a JSON Schema. Add `g3d run script.json`, face selectors (all, last,
> top, bottom, left, right, front, back, sides, by direction, by region, by
> material), `inspect` with counts, size and problems, and all-or-nothing lists
> with `undo`.

**Done when:** a script can build a crate and a barrel, and tests show that a wrong
name, type, value or parameter gives a helpful error and changes nothing.

### 6. Game-ready export

> Add `export`, which writes one GLB: objects joined into one mesh with a part per
> material, limited to the triangle and texture budget, with LODs, a collision
> shape and vertices ordered for mobile graphics chips. Use 16-bit indices when
> they fit. The default scene shows only the nearest version, linked to the others
> with the MSFT_lod extension, and a second scene holds every part by name
> (`_LOD1`, `_collision`). Textures go inside the file, or into a folder shared by
> all assets of a kit. Return a report against the mobile limits. Add `import`
> for existing glTF and GLB files, and warn about anything that is not kept.

**Done when:** exported files have no errors in the Khronos validator, and
importing an exported file gives back the same size and triangle count.

### 7. MCP server

> Add `g3d mcp`, an MCP server over stdin and stdout with two tools, `run` and
> `help`. Return rendered images inside the result so that the agent can see them.
> Support both the current protocol revision, which has no handshake, and older
> clients that start with `initialize`. Keep every file path inside `--root`.

**Done when:** the official MCP SDK can list and call the tools, a path outside the
root is refused, and an agent builds an asset using only the server.

## Realism and complete assets

### 8. Baking from high to low detail

> Add `bake`: cast rays from a low-detail mesh to a high-detail one and write a
> tangent-space normal map (MikkTSpace tangents), ambient occlusion and color. Use
> an adjustable cage distance, and match parts by name so that they do not bake
> onto each other. Fill pixels past the edge of each UV piece so that seams do not
> show when the texture shrinks. Also allow baking occlusion alone onto vertex colors.
> Export tangents when a normal map needs them.

**Done when:** a flat plane baked from a sculpted one looks the same when lit from
four directions, with no visible seams.

*As built:* `bake` works on one object at a time with a distance limit, instead of
matching parts by name. Occlusion for vertex colors is the separate `shadow` command.

### 9. Texel density, wear and atlasing

> Add a texel density check in pixels per metre, shown as colours in `render`, and
> a command that sets it for chosen objects. Add masks for edge wear, dirt in
> corners and height, and use them to blend materials or write vertex colors. Add
> atlasing, which combines the materials of an asset into one through a second,
> non-overlapping UV layout.

**Done when:** a prop with four materials exports as one draw call, looks the same in
the preview, and shows wear only on its outer edges.

*As built:* density is shown by `inspect` and by `render` with mode `density`; a command
that sets it is not there yet. Wear, dirt and atlasing are part of `bake`. A height
mask is not there yet.

### 10. Cutting and joining shapes

> Add boolean union, subtract and intersect between closed objects, for windows,
> holes and joints. Merge the leftover flat pieces into clean polygons so that the
> triangle count stays low. If the result is not closed, fail and change nothing.

**Done when:** tests show correct volumes, including when faces lie exactly on each other.

*As built:* the `boolean` command.

### 11. Decals, foliage and far distance

> Add decals: small flat pieces placed slightly above a surface that take their own
> part of the trim sheet. Add alpha cards for leaves, hair and grass: outlines cut
> close to the visible pixels, normals bent outwards for soft light, and cut-out
> alpha that keeps its coverage when the texture shrinks. Add an impostor as the last
> LOD: the asset rendered from several sides into one image.

**Done when:** a tree with leaf cards and an impostor passes the export limits, and
the report shows how much of each card is empty.

*As built:* the `cutout`, `scatter` and `decal` commands, and `impostor` in `export` and
`render`. Hair has no drawing of its own yet.

### 12. Skeleton

> Add joints with parents, and automatic weights from the distance to each bone,
> with at most 4 joints per vertex. Weights can also be set for selected faces.
> Keep weights correct through LODs. Export as a glTF skin and read skins on
> import. Let `render` show the joints and a test pose.

**Done when:** a bent arm renders cleanly in a test pose and the file passes the validator.

*As built:* the `skeleton` and `attach` commands, and `pose`, `joints` and mode `weights`
in `render`. Joints are not turned at rest, so a clip's rotations are around the axes of
the scene. Clips from imported files are converted to that.

### 13. Animation

> Add named animation clips with keyframes for joint rotation, position and scale.
> Add ready-made idle, walk, bob, spin and open or close motions that fit the
> skeleton. Let `render` show chosen moments of a clip in one image. Keep
> animation on import, and remove keyframes that change nothing on export.

**Done when:** a character walks in a loop without a jump, and the clip plays in a glTF viewer.

*As built:* the `animate` command, with `motion` or `keys` or both, and `clip` and `time` in
`render`. There is also a run. Feet stay planted: the legs are worked out backwards from where
the feet should be, and the result says how fast the game must move the character.

### 14. Compression

> Add KTX2 textures (UASTC for normal maps, ETC1S for the rest) and compressed mesh
> data as export options. Phones turn these into ASTC or ETC2. Report file size
> and graphics memory before and after. Keep plain GLB as the default, because not
> every engine reads the compressed form.

**Done when:** the compressed file passes the validator and loads in two different viewers.

*As built:* `compress` on `export`, with `textures`, `meshes` or `all`. Godot 4 reads only the
textures. Compressed files can be imported again.

### 15. Quality test for agents

> Write 10 asset requests, such as "a weathered treasure chest that opens" and "a
> street kit of 5 props that share one trim sheet". Run an agent on each using only
> the MCP server. Score whether the file is valid, fits the mobile limits, and
> matches the request in the rendered image. Fix the commands, errors or help text
> that caused the most failures, and run it again.

**Done when:** at least 9 of 10 pass, and the results are saved in `docs/`.

*So far:* see [QUALITY.md](QUALITY.md).

## Prompt for making an asset

Once version one works, this is what you give to an agent connected to g3d:

> Use the g3d tools to make **[asset or kit]** for a mobile game. Style:
> **realistic, [weathered / clean / ...]**. Size: **[size in metres]**. Limit:
> **[triangles]** triangles each.
>
> List the real materials first and make one trim sheet that covers all of them.
> Build the overall shape and render it. Compare the image with the request and fix
> the shape before adding detail. Bevel the edges that catch light, then fit each
> face to a strip of the sheet. Render from the iso, front and back views and fix
> what looks wrong. Run `inspect` and solve any problems it reports. Export with
> shared textures, check the report against the limits, and show me the final image.
