# Quality test

Ten asset requests, in [tests/quality/requests.json](../tests/quality/requests.json), such as "a weathered
wooden treasure chest that opens" and "a street kit of 5 props that share one trim sheet". An agent
makes each with only the MCP server. `tests/quality/score.py` checks the files; the pictures are
judged by looking at them.

## Run 1, 2026-12-28: by the engine's author

**This is not yet the real test.** The assets were made by the same agent that wrote the engine, so
it knows things that a new agent has to find out. The planned run, with a fresh agent for
each request, has not been done.

![The ten assets](images/quality.png)

| | First try | After the changes below |
|---|---|---|
| Files pass the score | 8 of 10 | 10 of 10 |
| No errors in the Khronos validator | not checked | 14 of 14 files |

The command lists are in [tests/quality/authors_run](../tests/quality/authors_run), in the final form.

What went wrong, and what changed in the engine:

| Problem | Change |
|---|---|
| After `bevel`, `inset` on the top also took the narrow bevel faces and failed | The error now shows how to leave them out |
| Bricks stood upright on the round wall of the well | `along: "around"` in `assign` |
| "Rusty" and "mossy" could only be had at edges and in corners | `patches` in `surface` and trim sheet strips |
| Ivy and grass on one asset were two materials, which with the stone made three | `with` in `cutout`, `plant` in `scatter` |
| The collision hull of the arch closed the doorway | `collision_from` in `export` |
| The pine had a bare top and a round blob in the middle | `place: "branch"` in `scatter` |

Weak spots that remain: patches can stop abruptly where the texture of a surface has a seam, and the
top rim of the dented drum shows some dark slivers. The edge of the robot's face plate is jagged, because
two coarse spheres cross there.

## Running it

```
python3 tests/quality/score.py FOLDER --validator "node validate.js"
```

`FOLDER` holds one folder per request with the exported files. The validator is optional.
