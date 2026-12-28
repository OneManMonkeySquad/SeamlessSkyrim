"""The door sweep: every load door that should be seamless, looked into, walked through and back.

    uv run python sweep.py --seconds 60          the next doors not swept yet, for about that long
    uv run python sweep.py --door 0001A702       one pair (repeatable), swept or not
    uv run python sweep.py --report              what the sweep found so far, no game needed
    uv run python sweep.py --sheets              its pictures as contact sheets, no game needed: a wrong
                                                 view (another space's, no ground) passes the checks

Results are kept per door pair in %TEMP%\\skyrim-mcp\\sweep\\<name>: results.jsonl, a picture per
side, and the plugin log of a game that crashed or hung. A run goes on where the last one ended.
"""

from __future__ import annotations

import argparse
import collections
import hashlib
import json
import math
import re
import tempfile
import time
from pathlib import Path
from typing import Any

import psutil
from PIL import Image, ImageDraw

import server
from server import BridgeError, bridge

SAVE = "SeamlessTestBelethors"
READY_SECONDS = 15.0  # a big room's first load, and its picture taken before the merge
LONG_FRAME_MS = 250.0
# The game grows with every walk through a door (docs/KNOWN-ISSUES.md): begun anew before it has
# the machine's memory.
LEAST_FREE_BYTES = 5 * 1024**3


def tool(name: str) -> Any:
    fn = getattr(server, name)
    return getattr(fn, "fn", fn)


class Problem(Exception):
    """This door can't be swept further; the game is fine."""


def calm() -> None:
    # Nobody attacks or arrests the player on the way through 750 places.
    bridge.call("scene", hour=13, detection=False)


def start_game() -> None:
    tool("game_launch")(save=SAVE)
    calm()
    bridge.call("console", command="player.setav health 100000")


def pairs() -> list[dict[str, Any]]:
    """Each pair once, from its outdoor side where it has one, in an order that has nothing to do
    with places: a part of the sweep is a sample of the whole load order."""
    doors = {d["id"]: d for d in bridge.call("load_doors")}
    picked = []
    for door in doors.values():
        far = doors.get(door["linked"])
        if door["skip"] or not far:
            continue
        if (not door["world"], door["id"]) < (not far["world"], far["id"]):
            picked.append({"door": door, "far": far})
    return sorted(picked, key=lambda p: hashlib.md5(p["door"]["id"].encode()).hexdigest())


def place(door: dict[str, Any]) -> str:
    return door["cell"] or door["world"]


def state() -> dict[str, Any]:
    now = bridge.call("state")
    if box := now.get("messageBox"):
        tool("message_box")(0)
        raise Problem(f"message box: {box['text'][:80]}")
    return now


def stands_in(now: dict[str, Any], door: dict[str, Any]) -> bool:
    cell = now["player"]["cell"]
    if door["cell"]:
        return cell["editorId"] == door["cell"]
    # By place too: some doors are filed under another worldspace's cell than the one they stand in.
    return now["player"]["worldspace"] == door["worldId"] or math.dist(now["player"]["pos"], door["pos"]) < 500


def wait_ready(door: dict[str, Any]) -> dict[str, Any]:
    """Until the space behind the door is shown; the portal's mapping."""
    deadline = time.monotonic() + READY_SECONDS
    seen = "no portal"
    while time.monotonic() < deadline:
        status = bridge.call("portal_status")
        active = status["active"]
        if active and active["sourceDoor"] == door["id"]:
            remote = status["remote"] or {}
            gate = bool(door["world"]) and not status["merged"] and remote.get("fullyLoaded")
            if status["merged"] or gate and door["gate"]:
                return active["mapping"]
            seen = f"not merged (loaded: {remote.get('fullyLoaded')}; {status['lastEvent']})"
        elif active:
            seen = f"the portal is at {active['sourceDoor']}"
        time.sleep(0.4)
    raise Problem(f"nothing shown behind the door in {READY_SECONDS:.0f} s: {seen}")


def look(door: dict[str, Any], picture: Path) -> list[str]:
    server.take_picture(picture)
    with Image.open(picture) as image:
        w, h = image.size
        gray = image.convert("L")
        middle = gray.crop((w * 2 // 5, h // 3, w * 3 // 5, h * 2 // 3))
        black = lambda part: sum(part.histogram()[:6]) / (part.width * part.height)
        dark, around = black(middle), black(gray)
    # Against the whole view: a crypt is black all over.
    problems = [f"dark doorway ({dark:.0%} of the middle black, {around:.0%} of the view)"] if dark > 0.7 and around < 0.4 else []
    # Indoors with the street merged the check fails by itself (docs/BUILD.md).
    if door["world"] and not door["gate"]:
        check = bridge.call("scene_check", radius=3000)
        for part in ("here", "merged"):
            if check[part] and check[part]["problemCount"]:
                problems.append(f"scene check, {part}: {check[part]['problemCount']}, first: {check[part]['problems'][0]}")
    return problems


def cross(door: dict[str, Any], far: dict[str, Any], picture: Path) -> dict[str, Any]:
    """In front of door, through it to far's side."""
    result: dict[str, Any] = {"problems": []}
    problems = result["problems"]
    start = time.monotonic()
    mapping = wait_ready(door)
    result["readySeconds"] = round(time.monotonic() - start, 1)
    if isinstance(mapping, str):
        raise Problem(f"door pair unusable: {mapping}")
    (cx, cy, cz), (ix, iy) = mapping["center"], mapping["inward"]
    bridge.call("console", command=f"player.setangle z {math.degrees(math.atan2(ix, iy)):.1f}")
    # Still open from the way in: another use would shut it.
    if not any(door["id"] in (used["door"], used["linked"]) for used in bridge.call("doors")["used"]):
        bridge.call("activate", ref=door["id"])
    time.sleep(1.5)
    problems += look(door, picture)
    with server.LogWatcher() as log:
        bridge.call("walk_to", pos=[cx + ix * 200, cy + iy * 200, cz], stopDistance=20, timeoutSeconds=8)
        deadline = time.monotonic() + 40
        loading = False
        while True:
            time.sleep(0.15)
            now = state()
            loading |= now["loading"]
            if "player" in now and not now["loading"] and (stands_in(now, far) or not now["walk"]["active"]):
                break
            if time.monotonic() > deadline:
                raise Problem("still loading 40 s after walking into the doorway")
        bridge.call("walk_stop")
        # Only the last 120 frames are kept: read before the crossing's is gone.
        time.sleep(0.3)
        result["maxFrameMs"] = round(bridge.call("frame_stats")["maxMs"])
        time.sleep(0.5)
        now = state()
    if not stands_in(now, far):
        raise Problem(f"walked into the doorway, not through: {now['walk']['status']}, at {[round(v) for v in now['player']['pos']]}")
    if loading or any("taken the engine's way" in line for line in log.lines):
        problems.append("a loading screen at the crossing")
    if abs(now["player"]["pos"][2] - far["pos"][2]) > 300:
        problems.append(f"{now['player']['pos'][2] - far['pos'][2]:.0f} units above the far door after the crossing")
    if result["maxFrameMs"] > LONG_FRAME_MS:
        problems.append(f"a frame of {result['maxFrameMs']} ms at the crossing")
    return result


def sweep_pair(pair: dict[str, Any], folder: Path) -> dict[str, Any]:
    door, far = pair["door"], pair["far"]
    door["gate"] = far["gate"] = bool(door["world"] and far["world"])
    result: dict[str, Any] = {"door": door["id"], "far": far["id"], "from": place(door), "to": place(far), "file": door["file"], "model": door["model"],
                              "sides": {}}
    start = time.monotonic()
    begun = time.time()
    side = "arrival"
    try:
        bridge.call("door_go", ref=door["id"])
        time.sleep(0.5)
        server.wait_until_in_game(60, settle=0.6)
        for one in (door, far):
            if one["locked"]:
                bridge.call("console", command="unlock", ref=one["id"])
        for side, here, there in (("in", door, far), ("out", far, door)):
            result["sides"][side] = cross(here, there, folder / f"{door['id']}-{side}.jpg")
        result["outcome"] = "problems" if any(s["problems"] for s in result["sides"].values()) else "ok"
    except Problem as problem:
        result["outcome"], result["stopped"] = "stopped", f"{side}: {problem}"
    except BridgeError as error:
        result["stopped"] = f"{side}: {error}"
        if server.game_process() and server.main_thread_answers():
            result["outcome"] = "stopped"
        else:
            time.sleep(3)  # a crash in progress: the process still there, the crash logger writing
            game = server.game_process()
            result["outcome"] = "hung" if game else "crashed"
            crash = tool("read_log")("crash", 40)
            if crash["path"] and Path(crash["path"]).stat().st_mtime > begun:
                result["outcome"] = "crashed"
                result["crash"] = [line.strip() for line in crash["lines"] if re.match(r"Unhandled|\s+\[[0-5] \]", line)]
                result["crashLog"] = crash["path"]
            elif game:
                # Where its main thread stands or spins, for sampler_report.py.
                try:
                    bridge.call("profile", file=str(folder / f"{door['id']}-hang.samples"), seconds=1.0, allThreads=True)
                    time.sleep(3)
                except BridgeError as profile_error:
                    result["stopped"] += f"; not sampled: {profile_error}"
            (folder / f"{door['id']}-{result['outcome']}.log").write_bytes(server.PLUGIN_LOG.read_bytes())
            tool("game_quit")(force=True)
            if game:
                # Killed, it is listed a moment longer: the next pair took it for a crash of its own.
                game.wait(timeout=60)
    result["seconds"] = round(time.monotonic() - start, 1)
    return result


def report(results: list[dict[str, Any]], total: int | None = None) -> str:
    latest = {r["door"]: r for r in results}
    counts = collections.Counter(r["outcome"] for r in latest.values())
    lines = [f"{len(latest)}{f' of {total}' if total else ''} pairs: " + ", ".join(f"{n} {o}" for o, n in counts.most_common())]
    for r in sorted(latest.values(), key=lambda r: ("crashed", "hung", "stopped", "problems", "ok").index(r["outcome"])):
        if r["outcome"] != "ok":
            found = [r["stopped"]] if "stopped" in r else []
            found += [f"{side}: {p}" for side, s in r["sides"].items() for p in s["problems"]]
            lines.append(f"{r['outcome']:8} {r['door']} {r['from']} -> {r['to']}: " + "; ".join(found + r.get("crash", [])[:2])[:300])
    return "\n".join(lines)


def sheets(folder: Path, results: list[dict[str, Any]]) -> list[Path]:
    """Two pairs a row, each looked into from both sides; 20 pairs a sheet."""
    latest = [r for r in {r["door"]: r for r in results}.values() if r["sides"]]
    width, height, label = 400, 167, 16
    made = []
    for page in range(0, len(latest), 20):
        part = latest[page:page + 20]
        sheet = Image.new("RGB", (4 * width, (len(part) + 1) // 2 * (height + label)))
        draw = ImageDraw.Draw(sheet)
        for i, r in enumerate(part):
            x, y = i % 2 * 2 * width, i // 2 * (height + label)
            draw.text((x + 4, y + 2), f"{r['door']} {r['from']} -> {r['to']} ({r['outcome']})", fill=(255, 255, 255))
            for column, side in enumerate(("in", "out")):
                picture = folder / f"{r['door']}-{side}.jpg"
                if picture.exists():
                    with Image.open(picture) as image:
                        sheet.paste(image.resize((width, height)), (x + column * width, y + label))
        made.append(folder / f"sheet-{page // 20 + 1:02}.jpg")
        sheet.save(made[-1], quality=85)
    return made


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--seconds", type=float, default=60, help="no new pair is begun after this long (the launch not counted)")
    parser.add_argument("--door", action="append", default=[], help="only this door's pair, swept or not")
    parser.add_argument("--name", default="sweep", help="results folder: another name begins a new sweep")
    parser.add_argument("--report", action="store_true")
    parser.add_argument("--sheets", action="store_true")
    parser.add_argument("--fresh", type=int, default=40, help="a new game after this many pairs")
    parser.add_argument("--quit", action="store_true", help="quit the game afterwards")
    args = parser.parse_args()
    folder = Path(tempfile.gettempdir()) / "skyrim-mcp" / "sweep" / args.name
    folder.mkdir(parents=True, exist_ok=True)
    file = folder / "results.jsonl"
    results = [json.loads(line) for line in file.read_text("utf-8").splitlines()] if file.exists() else []
    if args.report or args.sheets:
        print(report(results) if args.report else "\n".join(map(str, sheets(folder, results))))
        return
    server.agent_game()  # raises when the user is playing
    if server.game_process():
        calm()
    else:
        start_game()
    todo = pairs()
    total = len(todo)
    if args.door:
        wanted = {f"{int(d, 16):08X}" for d in args.door}
        todo = [p for p in todo if {p["door"]["id"], p["far"]["id"]} & wanted]
    else:
        swept = {r["door"] for r in results}
        todo = [p for p in todo if p["door"]["id"] not in swept]
    fresh = []
    end = time.monotonic() + args.seconds
    in_this_game = 0
    for pair in todo:
        if time.monotonic() > end:
            break
        if server.game_process() and in_this_game and (in_this_game >= args.fresh or psutil.virtual_memory().available < LEAST_FREE_BYTES):
            tool("game_quit")()
        if not server.game_process():
            start_game()
            in_this_game = 0
        result = sweep_pair(pair, folder)
        in_this_game += 1
        fresh.append(result)
        with file.open("a", encoding="utf-8") as out:
            out.write(json.dumps(result) + "\n")
    print(report(fresh))
    print(f"swept in all: {len({r['door'] for r in results + fresh})} of {total}; pictures and results in {folder}")
    if args.quit and server.game_process():
        tool("game_quit")()
    elif server.game_process():
        # Outlasts loads: no enemy noticed anyone in the tests run after a sweep.
        bridge.call("scene", detection=True)


if __name__ == "__main__":
    main()
