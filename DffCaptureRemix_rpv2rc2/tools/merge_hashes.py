"""Refresh per-DFF JSON files from the runtime's append-only correlation log."""
import argparse
import json
from pathlib import Path


def merge(folder, csv_file):
    hashes = {}
    for line in csv_file.read_text(encoding="utf-8", errors="replace").splitlines():
        parts = line.split(",")
        if len(parts) != 5:
            continue
        try:
            session, token = map(int, parts[:2])
            values = tuple(f"{int(x, 16):016x}" for x in parts[2:])
        except ValueError:
            continue
        hashes.setdefault((session, token), set()).add(values)
    stats = dict(files=0, draws=0, with_hash=0, without_hash=0)
    for path in folder.rglob("*.json"):
        model = json.loads(path.read_text(encoding="utf-8"))
        if model.get("schema") != 1 or "meshes" not in model:
            continue
        changed = False
        stats["files"] += 1
        for mesh in model["meshes"]:
            calls = list(mesh.get("unmatched_draw_calls", []))
            for material in mesh["materials"]:
                calls.extend(material["draw_calls"])
            for call in calls:
                stats["draws"] += 1
                found = hashes.get((model["session"], call["token"]), set())
                # Preserve already observed variants if the runtime log was rotated.
                for previous in call.get("hashes", []):
                    found = found | {tuple(f"{int(previous[k],16):016x}" for k in
                                          ("remix_mesh_hash", "texture0_hash", "geometry_hash"))}
                if found:
                    fresh = [dict(zip(("remix_mesh_hash", "texture0_hash", "geometry_hash"), x))
                             for x in sorted(found)]
                    if call.get("hashes") != fresh or call.get("hash_status") != "observed":
                        call["hashes"] = fresh
                        call["hash_status"] = "observed"
                        changed = True
                    stats["with_hash"] += 1
                else:
                    stats["without_hash"] += 1
        if changed:
            temp = path.with_suffix(".json.tmp")
            temp.write_text(json.dumps(model, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
            temp.replace(path)
    return stats


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game", type=Path, help="Game directory; run after stopping capture")
    args = parser.parse_args()
    print(json.dumps(merge(args.game / "logs" / "DffDrawCalls",
                           args.game / "logs" / "dff_remix_hashes.csv"), indent=2))
