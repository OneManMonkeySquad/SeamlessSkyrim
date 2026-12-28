# Door drive

Lets another SKSE plugin push the seamless door at the player open and shut itself, from either
side, instead of the timed swing that a use starts: a door that swings with the player walking into
it, as fast as they walk. Nothing changes until a plugin registers as the driver.

The first such plugin is SeamlessDoorPush (a separate plugin, not part of this repo): no "use" on a
seamless door; as the player walks up, the hinge-side hand reaches out (arm IK), meets the leaf and
pushes it, the leaf swinging with the player's speed against a door closer.

## The API

`src/Portal/DoorDriveApi.h`, plain C, found with `GetProcAddress` on `SeamlessSkyrim.dll`. Main
thread only (the driver calls it from its per-frame update). The driver keeps a copy of the header.

| Export | What it does |
|---|---|
| `SeamlessPortal_SetDoorDriver(bool)` | Registers a driver: the player's use of an unlocked seamless door does nothing (locked doors still go to lockpicking), and house doors set to stand open always are pushed like any other. |
| `SeamlessPortal_DoorInfo(SeamlessDoorInfo*)` | The door of the portal the player is at: the pair, whether the space behind is ready, gate, locked, how far open and which way, the doorway (centre, through-direction, size) and each leaf's closed hinge and free edge in world space. False with no portal, or for a `version` other than this plugin's `kSeamlessDoorInfoVersion` (logged once). |
| `SeamlessPortal_DriveDoor(door, linked, into, amount)` | The pair stands `amount` (0 .. 1) open, swung into the space of `into` (one of the pair), and is kept wanted open while above 0. `amount < 0` lets go: the door's own swing takes it from where it stands, still into the same space, and the direction is forgotten once it has swung shut. |

## What changes

| Where | Change |
|---|---|
| `DoorPair.h/.cpp` | `LatchSwing` / `LatchedSwing`: a pair pushed from one side swings into the space of the latched door until cleared. `SwingingDoor` returns the latch first, so the portal door, the merged room and the stand-ins all follow it. `LeafEdges`: each leaf's closed hinge and free edge in world space. |
| `PortalManager.cpp`, near `Wanted` | The drive state (`drive`, `doorDriver`, `DrivenAmount`) and `shownSwing` (how far the portal's door was last swung). `Wanted` is also true while the pair is driven above 0, so its space stays loaded and its collision off. |
| `PortalManager.cpp`, `OpenDoor` and `UpdateMerged` | While driven, `Swing` gets the driven amount instead of `SwingEase`, and the swing progress is kept where the door's opening animation stands that far open (`DrivenProgress`): let go, its own swing carries on without a jump. A pair let go and swung shut forgets its latch. Both record `shownSwing`. |
| `PortalManager.cpp`, `DoorActivateHook` | With a driver registered, the player's use of an unlocked seamless door does nothing. |
| `PortalManager.cpp`, end | The three exports. |

## Matched hinges (for every player, driver or not)

After walking through, the door drawn is the other side's door object. Many pairs are hung on
opposite jambs: both doors hinged on the right, each seen walking through it (the Sleeping Giant
Inn, the Riverwood Trader). Crossing while the door stood open, its leaf jumped to the other jamb.

So the door that isn't the pair's correction door (the outdoor one keeps its hinge) swings around its
leaf's other end (`Swing` and `LeafEdges` read `Flipped`), and its leaf is mirrored (`Mirror`,
`MirroredMesh`): turned around only, its handle sat at the hinge. 268 of the ~790 pairs of this load
order are such pairs (read from the meshes and door references, 2026-12-28).

- **Which pairs** (`Compare`, once per pair): both hinges on the same hand, seen from where one arrives
  at each door. From the door models and references alone, since the far door mostly has no 3D yet.
- **When:** as the door's 3D is built, on the loading thread (`Clone3DHook`), so nobody sees the handle
  change sides. `MatchHinges` does the same as a pair opens, for doors loaded with the portals off
  and for the menu's option.
- **Where a hinge is** (`Measure`): the end the door's animation turns the leaf around. Not animated:
  the end away from the handle, if one alone stands out of the panel (`FarmhouseDoor01`; the Unofficial
  Patch gives most of those houses the animated `FarmhouseLDoor01`). Otherwise a guess, and such a
  door is never mirrored; nor are double doors, which hinge on both jambs from either side.
- The menu's "Hinged on the other side" (`HingeSwapped`, `[DoorHingeSwapped]`) turns the pair's hinge to
  the other jamb, its doors mirrored or not to suit. A guessed hinge is only moved to the other end.

## Known gaps

- The "Open Door" prompt still shows on a seamless door while a driver is registered, though using
  it does nothing.
- NPCs still open doors by their timed use. A door an NPC opened is taken over by the driver where it
  stands when the player reaches it, unless it swings towards the player.
- Where the two sides' doors differ in model, the door still changes as the player crosses.
- With a driver registered, a house door set to stand open always ([DoorAlwaysOpen], e.g. the
  Sleeping Giant Inn's 013424) no longer stands open: snapped open each time the driver let it go
  shut, it fought the push. City gates and the global iForceDoors are unchanged.
