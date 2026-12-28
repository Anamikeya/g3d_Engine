"""Scores the files that an agent made for the requests in requests.json.

    python3 score.py FOLDER [--validator "node validate.js"]

FOLDER has one folder per request, named after its id, with the exported GLB
files in it. The validator is a command that gets a file and fails on errors,
such as a wrapper around the Khronos glTF validator. Whether the picture matches
the request is judged by looking at it, not here.
"""
import argparse, json, pathlib, shlex, struct, subprocess

LIMITS = {"triangles": 5000, "materials": 2, "texture": 1024, "joints": 64}


def read(path):
    data = path.read_bytes()
    if len(data) < 20 or data[:4] != b"glTF" or struct.unpack("<I", data[8:12])[0] != len(data):
        raise ValueError("not a complete GLB file")
    length = struct.unpack("<I", data[12:16])[0]
    return json.loads(data[20:20 + length]), data[28 + length:]


def png_size(path, gltf, binary, image):
    if "uri" in image:
        data = (path.parent / image["uri"]).read_bytes()
    else:
        view = gltf["bufferViews"][image["bufferView"]]
        start = view.get("byteOffset", 0)
        data = binary[start:start + view["byteLength"]]
    if data[:4] == b"\x89PNG":
        return struct.unpack(">II", data[16:24])
    if data[1:4] == b"KTX":
        return struct.unpack("<II", data[20:28])
    return None


def nodes_of(gltf, scene):
    found, todo = [], list(gltf["scenes"][scene]["nodes"])
    while todo:
        node = gltf["nodes"][todo.pop()]
        found.append(node)
        todo += node.get("children", [])
    return found


def check(path, request, validator):
    problems = []
    gltf, binary = read(path)
    nodes = nodes_of(gltf, gltf.get("scene", 0))
    parts = [p for n in nodes if "mesh" in n for p in gltf["meshes"][n["mesh"]]["primitives"]]
    triangles = sum(gltf["accessors"][p["indices"]]["count"] // 3 for p in parts)
    materials = {p.get("material") for p in parts}
    if not triangles:
        problems.append("nothing in the main scene")
    if triangles > LIMITS["triangles"]:
        problems.append(f"{triangles} triangles")
    if len(materials) > request.get("materials", LIMITS["materials"]):
        problems.append(f"{len(materials)} materials")
    if None in materials or any("TEXCOORD_0" not in p["attributes"] for p in parts):
        problems.append("a part without material or UVs")
    if not any("normalTexture" in gltf["materials"][m] for m in materials if m is not None):
        problems.append("no normal map")
    for image in gltf.get("images", []):
        size = png_size(path, gltf, binary, image)
        if size and (max(size) > LIMITS["texture"] or any(s & (s - 1) for s in size)):
            problems.append(f"texture of {size[0]}x{size[1]}")
    names = [n.get("name", "") for n in gltf["nodes"]]
    versions = sum("_LOD" in n for n in names)
    if not versions:
        problems.append("no distance versions")
    if not any("_collision" in n for n in names):
        problems.append("no collision shape")
    if any(len(s["joints"]) > LIMITS["joints"] for s in gltf.get("skins", [])):
        problems.append("too many joints")
    if len(gltf.get("animations", [])) < request.get("moves", 0):
        problems.append("missing animation")
    if request.get("shared") and not all("uri" in i for i in gltf.get("images", [])):
        problems.append("textures are not shared")
    if request.get("far"):
        last = [p for n in gltf["nodes"] if "_LOD" in n.get("name", "") and "mesh" in n
                for p in [sum(gltf["accessors"][q["indices"]]["count"] // 3 for q in gltf["meshes"][n["mesh"]]["primitives"])]]
        if not last or min(last) > 200:
            problems.append("no cheap version for far away")
    low, high = [1e9] * 3, [-1e9] * 3
    for p in parts:
        box = gltf["accessors"][p["attributes"]["POSITION"]]
        low = [min(a, b) for a, b in zip(low, box["min"])]
        high = [max(a, b) for a, b in zip(high, box["max"])]
    size = max((b - a for a, b in zip(low, high)), default=0)
    if parts and not request["size"][0] <= size <= request["size"][1]:
        problems.append(f"{size:.2f} m along its longest side")
    if validator and subprocess.run(shlex.split(validator) + [str(path)], capture_output=True).returncode:
        problems.append("errors in the glTF validator")
    return triangles, len(materials), {i.get("uri") for i in gltf.get("images", [])}, problems


def main():
    options = argparse.ArgumentParser()
    options.add_argument("folder", type=pathlib.Path)
    options.add_argument("--validator")
    options = options.parse_args()
    requests = json.loads((pathlib.Path(__file__).parent / "requests.json").read_text())
    passed = 0
    for request in requests:
        files = sorted((options.folder / request["id"]).glob("*.glb"))
        problems, triangles, materials, shared = [], [], [], set()
        if len(files) != request["files"]:
            problems.append(f"{len(files)} files instead of {request['files']}")
        for path in files:
            try:
                count, used, images, found = check(path, request, options.validator)
            except (ValueError, KeyError, IndexError, OSError, struct.error) as error:
                found, count, used, images = [f"cannot be read: {error}"], 0, 0, set()
            triangles.append(count)
            materials.append(used)
            shared |= images
            problems += [f"{path.name}: {p}" for p in found]
        if request.get("shared") and len(shared) > 3:
            problems.append(f"{len(shared)} shared textures; one trim sheet has 3")
        passed += not problems
        print(f"{request['id']:7} {'ok  ' if not problems else 'FAIL'} triangles {triangles} materials {materials} {'; '.join(problems)}")
    print(f"{passed} of {len(requests)} pass")


main()
