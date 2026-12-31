# Quality test

Ten asset requests, in [tests/quality/requests.json](../tests/quality/requests.json), such as "a weathered
wooden treasure chest that opens" and "a street kit of 5 props that share one trim sheet". An agent
makes each with only the MCP server. `tests/quality/score.py` checks the files; the pictures are
judged by looking at them.

## Run 2, 2026-12-31: ten new agents

Ten Claude agents that had never seen the engine each got one request, the server's own instructions and
help, and nothing else. **9 of 10 passed**, which meets the goal. All 14 files are free of errors in the
Khronos validator, and each picture shows what was asked for.

![The assets of the ten agents](images/quality_agents.png)

| Asset | Files | Triangles | Lists sent | Lists refused |
|---|---|---|---|---|
| Treasure chest | pass | 4,958 | 7 | 1 |
| Street kit | pass | 890 to 1,912 | 11 | 0 |
| Oil drum | pass | 2,676 | 6 | 0 |
| Well | pass | 4,722 | 30 | 0 |
| Longsword | pass | 3,590 | 14 | 2 |
| Pine | pass | 3,018 | 6 | 0 |
| Door | pass | 4,219 | 9 | 1 |
| Robot | pass | 4,984 | 19 | 0 |
| Hand cart | pass | 4,068 | 7 | 0 |
| Ruined pillar | **fail**: 3 materials, limit 2 | 4,666 | 20 | 0 |

What they reported, and what changed since. The changes were tried by running the agents' commands again, not by
asking new agents:

| Problem | Said by | Change |
|---|---|---|
| `planks` draws board ends across single beams | 4 | New pattern `wood`, without joints |
| `inspect` calls hidden open edges a problem | 6 | Now a note |
| The second distance version was broken, without a warning | 5 | `export` compares pictures and warns |
| `bake` dropped glow and made see-through decals solid, silently | 2 | Warnings |
| `join` made round parts look faceted | 1 | Warning |
| Ivy and grass became two materials | 1 | The warning now names `with` |
| No way to look closely at one spot | 1 | `target` in `render` |
| Unclear error for thin strips; missing hints in the help | several | Clearer texts |

Not solved: `deform` has no dents, so the drum's were made as a list of points. Rust in a trim sheet repeats at
the same place on every part. `spin` turns one joint at a time. `render` shows one hull and not the shapes
of `collision_from`. The four assets that move were checked in the engine's own previews, not in a game engine.

## Run 1, 2026-12-28: by the engine's author

The assets were made by the same agent that wrote the engine, to fix the obvious problems before
asking others.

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
