"""Every seamless door pair of the load order checked without going there: does the floor on one side
meet the floor on the other in the doorway?

    uv run python doorcheck.py                 all pairs, the worst first (needs the running game)
    uv run python doorcheck.py --least 20      only steps of at least that many units (default 12)
    uv run python doorcheck.py --door 00059CC0 this pair, whatever its step
    uv run python doorcheck.py --go            goes to the listed ones too (~5 s each)

The game works each door out from its reference and its model's file (bridge `door_floors`), so it is
seconds for all of them. A floor is where the pair's other door lets people out, which stands some
units off the real one: a step below ~10 says nothing, and a stair or a ramp right behind the door
shows as a step too.

The plugin measures the real floors when it shows a pair and makes them meet (Doors::MeetFloors), so a
step listed here is mostly dealt with. --go tells: on both sides it follows the floor from where people
come out to the door and lists the pairs left to look at, those where that ends at another height than
the plugin measured or the way is broken, those between two outdoors (the plugin leaves them as they are)
and those whose height was set by hand to where the floors don't meet.
"""

from __future__ import annotations

import argparse
import json
import math
import tempfile
import time
from pathlib import Path
from typing import Any

from server import BridgeError, bridge, load_game

BATCH = 40  # the game stands still for a batch
SAVE = "SeamlessTestWhiterunGateOutside"
BEFORE = 25.0  # units in front of the panel's middle: where the floor is followed to
STRIDE = 12.0
CLIMB = 40.0  # more than that up or down in a stride isn't walked
APART = 12.0  # the floor followed and the one measured: more than a stair's step under the rays
OUT = Path(tempfile.gettempdir()) / "skyrim-mcp" / "doorcheck.json"


def pairs() -> list[dict[str, Any]]:
    """Each pair once, by the door outdoors if it has one."""
    doors = {door["id"]: door for door in bridge.call("load_doors") if not door["skip"]}
    ordered = sorted(doors.values(), key=lambda door: (not door["world"], door["id"]))
    seen: set[str] = set()
    result = []
    for door in ordered:
        if door["id"] not in seen and door["linked"] in doors:
            seen |= {door["id"], door["linked"]}
            result.append(door | {"far": doors[door["linked"]]})
    return result


def step(floors: dict[str, Any]) -> float:
    """How much higher the far floor lies than the near one in the doorway, the panels' middles on one
    another (Doors::Compute)."""
    here, there = floors["here"], floors["there"]
    return (there["arrival"][2] - there["middle"][2]) - (here["arrival"][2] - here["middle"][2])


def followed(side: dict[str, Any], room: bool) -> float | None:
    """The floor right in front of a door above its panel's middle, reached from where people come out;
    None if there is no walking there straight."""
    (x, y, z), (to_x, to_y, middle) = side["arrival"], side["middle"]
    way = math.hypot(to_x - x, to_y - y)
    strides = max(1, math.ceil((way - BEFORE) / STRIDE))
    for n in range(strides + 1):
        part = n / strides * (way - BEFORE) / way
        # The ray starts 100 above the place it is given.
        hit = bridge.call("ray_down", room=room, pos=[x + (to_x - x) * part, y + (to_y - y) * part, z + CLIMB - 100.0])
        # Where people come out is now and then in the air.
        if not hit["hit"] or (n and z - hit["z"] > CLIMB):
            return None
        z = hit["z"]
    return z - middle


def visit(pair: dict[str, Any]) -> dict[str, Any] | str:
    """The pair as the plugin shows it from its first door: its floors as measured and as followed, or why
    there are none."""
    door = pair["id"]
    bridge.call("door_go", ref=door)
    bridge.call("console", command="unlock", ref=door)  # a locked door shows nothing
    started = time.monotonic()
    while time.monotonic() - started < 10.0:
        time.sleep(0.1)
        try:
            status = bridge.call("portal_status")
        except BridgeError:
            continue  # a loading screen
        if status.get("merged") and status["active"]["sourceDoor"] == door:
            correction = bridge.call("door_correction")
            return correction["floors"] | {"lifted": correction["shift"][2], "followed": [followed(pair["floors"]["here"], False), followed(pair["floors"]["there"], True)]}
    return "not shown"


def go(listed: list[dict[str, Any]], checked: list[dict[str, Any]]) -> None:
    left = 0
    for n, pair in enumerate(listed):
        # The game grows with every space it has shown.
        if n % BATCH == 0:
            load_game(SAVE)
        try:
            floors = visit(pair)
        except BridgeError as error:
            if "unreachable" in str(error):
                raise  # the game is gone
            floors = str(error)
        pair["measured"] = floors
        OUT.write_text(json.dumps(checked, indent=1))
        if isinstance(floors, str):
            verdict = floors
        elif floors["byHand"]:
            meets = floors["key"] - floors["other"]
            if abs(floors["lifted"] - meets) < APART:
                continue
            verdict = f"height set by hand {floors['lifted']:+.1f}, the floors meet at {meets:+.1f}"
        elif pair["world"] and pair["far"]["world"]:
            verdict = "both outdoors, not lined up by the plugin"
        elif not floors["key"]:
            verdict = "no floor found"
        else:
            # The pair's first door is its key.
            ends = list(zip((floors["key"], floors["other"]), floors["followed"]))
            if all(end is not None and abs(measured - end) < APART for measured, end in ends):
                continue
            verdict = ", ".join(f"measured {measured:.0f} and followed " + ("nowhere" if end is None else f"{end:.0f}") for measured, end in ends)
        left += 1
        print(f"{pair['step']:+7.1f}  {pair['id']} {pair['world'] or pair['cell']} -> {pair['linked']} {pair['far']['world'] or pair['far']['cell']}: {verdict}", flush=True)
    print(f"{len(listed)} visited, {left} left to look at")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--least", type=float, default=12.0)
    parser.add_argument("--door", action="append", default=[])
    parser.add_argument("--go", action="store_true")
    parser.add_argument("--first", type=int, default=0, help="with --go: from this one of the list")
    parser.add_argument("--count", type=int, default=10000, help="with --go: this many of them")
    options = parser.parse_args()

    checked = pairs()
    if options.door:
        checked = [pair for pair in checked if {pair["id"], pair["linked"]} & set(options.door)]
    for start in range(0, len(checked), BATCH):
        batch = checked[start : start + BATCH]
        for pair, floors in zip(batch, bridge.call("door_floors", refs=[pair["id"] for pair in batch])):
            pair["floors"] = floors
            pair["step"] = None if "error" in floors else step(floors)
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text(json.dumps(checked, indent=1))

    failed = [pair for pair in checked if pair["step"] is None]
    listed = sorted((pair for pair in checked if pair["step"] is not None and (options.door or abs(pair["step"]) >= options.least)), key=lambda pair: -abs(pair["step"]))
    print(f"{len(checked)} pairs, {len(listed)} with a step of {options.least:g} units or more, {len(failed)} not worked out; all in {OUT}")
    for pair in failed:
        print(f"  {pair['id']} {pair['floors']['error']}")
    if options.go:
        go(listed[options.first : options.first + options.count], checked)
        return
    for pair in listed:
        near, far = pair["world"] or pair["cell"], pair["far"]["world"] or pair["far"]["cell"]
        models = {Path(door["model"].replace("\\", "/")).stem for door in (pair, pair["far"])}
        print(f"{pair['step']:+7.1f}  {pair['id']} {near} -> {pair['linked']} {far}  {' / '.join(sorted(models))}")


if __name__ == "__main__":
    main()
