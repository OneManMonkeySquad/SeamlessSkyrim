# Approaches: what is in use, and what was tried and dropped

Read this before proposing a new approach. The engine facts behind it are in ENGINE.md.

## What is in use

| Situation | How the other side is shown |
|---|---|
| Outdoors, a door into a room | The room merged into the world scene (3), up to four at once (`[Portals] iShownRooms`) |
| Indoors, the door out to the street | The street merged into the interior (9, `[Portals] bMergeOutdoors`, on) |
| Interior ↔ interior | The room merged into the interior the player is in (3, `[Portals] bMergeInteriors`, on), up to four at once as outdoors, beside the street merged in too |
| City gates, without Community Shaders and with the forks of Open Shaders 2.29.0 and Community Shaders 2.2.2 | The other side merged (3, `[Portals] bMergeGates`, on; Gates, below) |
| City gates with the other forks; other exterior ↔ exterior doors | The portal pass (1); through a city gate the world's own shapes are masked as far as the portal pass draws (`UpdateGateMask`) |
| A room's doorway before its merge | A picture taken with the portal pass, kept per door. From inside a building, none of the street: its door stays shut until the street is shown live (`StreetShownLive`) |
| A loose thing through a merged doorway (thrown, rolling, held) | Taken out of its world short of the door plane, flown through by hand, put into the other cell and world past it (`ItemTravel`, below) |
| The land on both sides of a door between two outdoor spaces that isn't a city gate (Darkwater Pass, Red Eagle Redoubt) | The two don't collide with each other, for the player and people alike: the collision filter is asked which worldspace a body belongs to (`SpacesApart`). Before, only what stood in the doorway itself was made walkable, and the cave's walls stood unseen on the slope outside |
| The land on both sides of a city gate | Nobody walking touches what stands fixed in the other worldspace; arrows, spells, loose things and the camera do, but only on that worldspace's own side of the gate (`SpacesApart`). Before, only bodies within 200 units of the gateway were taken out of the world (`ClearPassage`, dropped), and Tamriel's stand-in for Windhelm's wall ran unseen through the market |
| An open cave mouth (automatic load door) | Nothing: the game's fade to mist. With `[Portals] bSeamlessCaves` (off, little tested) like any door, in a doorway measured with rays and always open; the menu moves and shapes it per side |
| A pair with a door lying in a floor or ceiling (trapdoor, hatch), a ladder at either end, or a door hanging out of reach above where people come out | Nothing: an ordinary door with its loading screen (`Doors::IsClimbed`). It is climbed, not walked through |

Crossing is the engine's own door teleport without its loading screen (2). A doorway standing
open before the space behind it is there to walk into (a stand-in) is taken the engine's way, with
its loading screen, when the player walks into it (`WalkIntoStandIns`); its door stays solid until
then, or the player walked on into whatever stands behind it in their own space. Whose space is
on its way (`RoomComing`: being read, or attached and still loading), the player is held short of the
doorway instead, as at a city gate, for up to 8 s: let in, they stood against the wooden panel behind
Belethor's door, the camera past the doorway's picture showing that panel until the room came.
A door the player used opens only a gap meanwhile, wider as its room loads (`AjarAmount`): swung open
at once, it was an open doorway with an invisible wall in it. One that opens away from the player
stays shut instead (`ShutUntilLoaded`: its leaf would swing behind the doorway's picture). Doors that
always stand open still have the wall.

The rooms behind the nearest doors, shut ones too, are read into memory beforehand and neither
drawn nor simulated (`Preload`, `[Portals] bPreloadRooms`; ENGINE.md, Preloading): as many as the
engine's buffer of recent interiors holds beside the player's own and one spare. The buffer is made
longer for it at startup (`iPreloadedRooms`, 4; the engine's own length is 3). First those behind the
doors walked towards, then those looked at (`ReadRank`). A room not read when the player comes to its
door is attached unread and loads there. Dropped: reading it first with the cell loader, ahead of the
others. No sooner there, and hung whole in one frame (Dragonsreach: 50-70 ms), where the attach spreads
the work (up to 34 ms). Streets aren't read ahead. The room behind a door within reach of where a loading screen ends is loaded under it
(`LoadNearestInLoadScreen`), as a city gate's other side is.

A door opens when it is used (the player, or an NPC reaching for it on its way through) and
shuts 5 s after nobody stands in it; city gates and the doors set to stand open always stand
open (`DoorUse`, `Wanted` in `PortalManager.cpp`). A portal let go with its door open (a closer
door, walked away) hands the door to its stand-in; a door out of a building has none, so it swings
shut first and the next door's space attaches after (walked back meanwhile, it swings open again
and nothing is let go). Until the city behind it is there, a gate
shows the player's own worldspace through its gateway: its low-detail copy of the city, in 3D,
under the real sky; its own leaves swing into the side the far gate's do with the portal on
(not where the gates stand apart: there they would swing into the masked passage). Where the two
gates stand more than 150 units apart (Solitude's, 370), the player's worldspace walls the
passage up between them; the gate mask (`StandInGatePassage`) hides its shapes through the
gateway up to just past the far gate. A gate set to (`[DoorFarPicture]`) shows its picture
instead. Dropped: the picture for every gate. Taken from a fixed camera and reprojected with its
depth, it never looked like the street behind (the room door's camera gave the city ~90 texels;
one 1000 units back smeared the gatehouse from close by). A doorway's picture has the doorway's
own shape when it is wider than three quarters of its height. A room loaded but not merged yet
(its picture being taken, `MergePending`) keeps the picture; the portal pass draws only for the
capture camera then, every frame, with the light measuring's budget raised to 6 ms
(`LightOcclusion::ForPicture`): the Hall of Countenance's ~4200 pairs otherwise outlast the 3 s
wait. Pictures come only from the capture camera, which hides the space's people; taken from the
player's view of a merged room (dropped), they kept whoever stood in it. The side to look from is
the door pair's, not the camera's (`BeforeDoorway`): in third person that can be past the door's
plane, and the picture was of the void outside the room. Doors between two
interiors wait for their picture too. A room merged behind a picture stays
parked for three frames with its doorway already masked, then the picture fades out over it
(`Reveal`): shown at once, occlusion culling from earlier frames' depth left its far walls out.

Of a pair's two doors only the player's side's is drawn, swung into the space the pair opens into
(`OpensAway`); the other stays hidden, also while shut. Across the doorway its leaves aren't masked
(`IsUnmaskedShape`) and the composites count their boxes as the player's space (`SetDoorLeaves`,
`SeamlessPixelSpace`); the portal's picture is put behind them (`DrawDoorQuad`, the doorway masked
as a gate's, `UpdateGateMask`). Swung into the other side's frame, made for the other door, its
leaves can stand in it: the menu moves them per pair as they open (`LeafShift`, `[DoorLeaves]`).
Walking through, the other door takes the swing over (`TakeOver`). Dropped: the door of the space
it opens into swung, the other hidden: from inside Belethor's the doorway's door changed from the
room's to the street's sunlit one at the first and last frame of every swing, its leaves cut at
the door plane. City gates keep that rule (two gates
20 units apart, at two sizes, always open). A door set to stand open always is shut by the
player's use (`OpenBySetting`, `DoorUse::KeepShut`) and then opens for a use like any other, until
the player uses it again; a gate can't be shut. Who holds a door's swing, in hand-over order: its
stand-in (`UpdateStandIns`), the portal (`OpenDoor`), the merged room (`UpdateMerged`); let go,
`LetGoOf` keeps it 3 s for the next. The door walked out of is hidden until its portal is ready
(`Travel`'s `SetArrivalDoorOpen`).

## NPCs through a doorway (`NpcTravel`, `DoorLanes`)

The engine moves an NPC from in front of the door to the marker behind it. `NpcTravel` puts them
back where they stood and walks them through in a straight line. Everyone's path leads to the
door's one marker, so `DoorLanes` moves the path's two places at the door sideways: one lane per 10
units of the doorway's width, 45 units clear of its frame, where the navmesh has ground on both
sides; which one goes by the NPC's handle. Whiterun's gate has 33 lanes (±160 units), a house door
3 (±10). Only someone the engine put on that marker came through the door: moved from in front of
it by a script, they stay where the script wanted them. Others on their way through an open doorway
aren't taken along by the first one (`TakeAlongHook`).

## Sight through a doorway (`Sight`)

Through a doorway whose space is merged and whose door stands open, actors detect each other:
detection's distance, angle and line of sight are worked out through the opening (one ray in
each world), and the two encounter zones may fight each other. A fighter is told its target is
in the doorway, and within 120 units of it is put through the door as if it had used it
(`NpcTravel` walks it).
- **Pursuit:** around the update of a fight whose target is in the other space (`Ranged`'s hook
  on it), where the target is (ID 19784) and how far (19824) are the doorway on the fighter's
  side, open door or shut: the fighter advances there instead of standing, its target
  "unreachable". Also once the target is lost: the place to search next (44768) is the doorway
  too, and never counts as searched for being in sight (49519), so the fighter comes through and
  searches there. Without the two it wandered about its own side, its back to the door.
- **Archers and mages** shoot through an open doorway, the target's place mapped for all their
  fight asks (19784), without taking cover. 4 s without the target's torso in sight, or once it is
  lost, they are pursuers too, until they see it. Their weapons then reach as far as a mace
  (`ArmsLength`, for the fight's update): they move as those who fight hand to hand.
- **The way to the doorway:** a path's goal gets the doorway's place and the fighter's own space
  (`GoalSpaceHook`), so everyone comes to this door, not to another one into the same building. Also
  while they don't know where the target is (`LastKnownHook`): the group's last known place is in the
  other space, no way led there, and only those near the door came.
- **Several at once:** each looks for a place of its own in the doorway (`PlaceSearchHook`), not one
  the others keep clear of. The second circled away from the door.
- **Through the door** the fight's area moves along (`KeepArea`); left behind, those who came in
  turned their back on the player and stood there or went out again.
- **Followers:** the player gone on, the space behind is let go, which ends the fights in it.
  Whoever was coming (up to 10 s from the door, ~2,700 units) is put through the door when they
  would have reached it, and takes the fight up again. They aren't seen walking there.
- **Dropped:** paths to the target's own place and space, through the engine's own choice of load
  door: "Check Unreachable Target", nobody moved.
- **Dropped:** only ID 49454 hooked for pursuing archers: they stood still in "Fallback To Ranged".
- **Dropped:** the place a group keeps of its target put into the doorway (sent a fighter already
  through back in).
- **Dropped:** the room just left kept merged longer for its pursuers (no faster), and no stand-off
  distance for the hurt (no difference).

## Followers through a doorway (`Sight`)

- **The way:** a path that whoever is with the player asks for into the space behind a doorway goes
  to that doorway instead (`PathHook`, at the entry of ID 37820, so also for orders).
- **Through it:** within 120 units of the doorway they use the door like a pursuer (`SendHeaded`,
  looked at every frame: their package looks only every 1-2.5 s), also while a short package of the
  engine's own covers theirs (`StaysWithPlayer`). A shut door is opened first. Not
  in the half second after the player's own crossing: they stood behind the door at once, unseen.
- **Two doors into one space** (an inn's front and kitchen door): the doorway is the one nearest the
  player, and changes while a follower is on the way. Whoever stands at the other one uses it shut, as
  any load door (waiting for it to open, they ran against it for seconds).
- **Orders:** the ray that finds the place is cast on in the space behind (`OrderHook`).
- City gates have no part in it: the follower keeps their distance there and comes when the player goes on.
- **Dropped:** hooks at the package's own calls for a path (one per procedure; orders came through none).

## How two doors are laid on one another (`Doors::Compute`, `MeetFloors`)

The panels' middles meet, then the floors: when a pair is first shown, rays down in front of each door
measure its floor, and if the two lie more than 5 units apart the far side is lifted or lowered by the
difference. Laid middle on middle only, one looked under the ground outside (Cracked Tusk Keep) or
dropped at the step through. The doorway's picture is scaled about the same point (`Doors::Pivot`).
- Not between two outdoors (gates). No floor found: middle on middle.
- A height set in the menu replaces it, counted from the middles; one of 0 is none set, so a door only
  moved sideways or further in still has its floors meet.
- Where people come out isn't used for it: too far off the floor at stairs (ENGINE.md, Doors). It is
  enough to find candidates without going there (`doorcheck.py`, BUILD.md).

## Loose things through a doorway (`ItemTravel`)

For anything with one loose physics body that isn't a person or an arrow in flight, at a doorway
whose other side is merged and whose door stands open.
- **The passage:** each world is closed behind its door (the house's shell, the box behind a
  room's door) and has no floor there. A thing heading into the doorway is taken out of its world
  its own radius short of the door plane, moved by hand (its speed, gravity, the threshold as its
  floor) and put into the other side's cell and world as far past the plane
  (`TESObjectCELL::AddReference`, ENGINE.md), keeping its 3D and its speed. A workaround for the
  collision hole a doorway would need: in the passage it touches nothing but the threshold.
- **On the far side** its body is in that space's coordinates and its 3D is drawn with the merged
  space, so the 3D is placed from the body each frame while it is awake, and so are the things it
  knocks into. Other loose things of a merged space stay still as before.
- **Held by the player** it stays in the player's world: within the doorway and beyond its plane
  it collides with nothing and isn't masked. Let go of beyond the plane it goes over. At a crossing
  it is put into the cell walked into first and taken hold of again after the teleport (the
  engine's own re-grab, ID 40555). Also through a city gate. In play the engine now and then let
  go of a thing held in a doorway by itself (why wasn't found): let go of there without the
  activate key, it is taken hold of again (`KeepHold`, a workaround).
- **Whose it is** stays as it was across the move; a thing that was nobody's becomes the player's
  (in a shop it would be the shopkeeper's, and taking it back stealing).
- **Where the player comes out:** a thing that went through ahead lies a step past the door; it
  is moved aside before the crossing (`ClearArrival`), or the engine shot it out from under them.
- **A doorway let go of** with a thing in its passage (the player walking through a moment after
  letting go) sets it down at the passage's end, on the side it was heading for. Set back where it
  came from, it lay in the space left, in sight just beyond the door plane and out of reach, until
  the door shut on it.
- **Things afloat in a merged room** are measured from the player's place as that room has it
  (`AfloatHook`): the engine compared the room's own coordinates with the player's and put them to
  sleep each frame, and who touched them with them (ENGINE.md, Simulation).
- **Not done:** thrown through a city gate (the portal pass, one Havok world), things of several
  bodies (chains, bodies).

## Shots through a doorway (`ShotTravel`)

Arrows, bolts and spells' missiles, both ways, at a doorway whose other side is merged and whose
door stands open. The engine's move of a shot by a step (ID 44199, ENGINE.md) is hooked: a step
through the opening is cast in the shot's own world up to 40 units short of the door plane, flown
by hand through the passage (each world is closed behind its door), and on the main thread moved
into the other side's cell and world, its position, velocity and heading mapped. There the engine
flies it on: hits and damage as without a door. It is drawn and masked with the side it is in, on
both while in the doorway. The plan's fallback, a copy launched on the other side, wasn't needed.
- **Beams** (lightning) are cast their whole length at once, by their target pick, which the
  engine casts in the player's world: through a doorway it is cast in the beam's own world up to
  the passage and in the other side's beyond it, the hit taken back to where it is seen for the
  beam drawn to it (`BeamPickHook`, a workaround of the engine's world for the pick).
- **Flames and cones** are only drawn through the doorway, on both sides like a beam; they hit
  nothing beyond it.
- **Not done:** hits of flames and cones; someone standing in the passage isn't hit.

## Archers and mages across a doorway (`Ranged`)

While an attacker's fight is updated (its combat controller, on a job thread) and it holds a bow,
a crossbow or a spell whose missile flies, its target is taken where it is seen through the
doorway (`Sight::AimOf`): the point aimed at (ID 47282), its predicted place (47309) and the offset
the aim keeps (44396) are mapped into the attacker's space; the check that nothing is in the way
(44389) is the line through the opening, cast in both worlds (`Sight::ClearAcross`); the range
kept (49464, 49465) is worked out from the mapped place. Someone in a space merged behind a door
is drawn elsewhere than where it is: its launch point (44398), an arrow's origin and angles
(18102) and a spell's origin (34450) are taken back to where it is, and the spell is launched to
keep to that origin (`useOrigin`; ENGINE.md). The shot then flies through the doorway, a
beam is cast through it (`ShotTravel`). Who holds such a weapon isn't walked through an open
doorway after its target (`Sight`); with a blade in hand, at a shut door, or once its fight lost
the target, it is.
- **Not done:** shooting into a room not tried.

## Overview

| # | Approach | Status | Where it fell short |
|---|---|---|---|
| 1 | Portal pass: the other space drawn by our own reduced render, put into the doorway | In use where nothing can be merged | A reduced render, never quite the real look |
| 2 | Crossing without a loading screen | In use | (kept in every design) |
| 3 | Render-merge: the room drawn by the game's own main pass, masked at the door | In use, looking in | On its own only one way |
| 4 | Walk into rooms: the game kept outdoors inside the room | Built, off | Visible switches, too many, NPCs can't interact |
| 5 | Sectors: interiors moved into the worldspace by a generator | Dropped, code removed | Houses don't fit their shells; "where is the player" faked everywhere |
| 6 | Open cities by merge | Dropped, code removed | The edge between the two worlds can't be fixed automatically |
| 7 | Open Cities (the existing mod) as a base | Not taken | A dependency; loses mods' navmesh edits |
| 8 | A second full render of the outside | Not tried | The engine switches the outdoors off while you're inside |
| 9 | The street merged into the interior | In use, looking out | (the current design) |

## 1. Portal pass

The other space is rendered from the main camera carried through the door pair into our own
colour and depth targets, then drawn on a quad in the doorway. It follows the engine's recipe
for menu 3D (ENGINE.md), since the main pipeline didn't accept a second camera. It has its own
light scene with the other cell's lights.

It isn't the game's world render. What it has, lacks and costs:
- **No deferred lighting:** the pass runs with `inWorld == false`, so Community Shaders' deferred
  path and its effects don't run.
- **Sun shadows of its own, soft:** an outdoor space's sun shadow light (its light scene's) is run
  through the engine's sequence with the portal camera into shadow maps of ours
  (`RenderPortalShadows`), and the fork lights the pass with their soft copy (Volumetric Shadows'
  VSM, 512 texels a cascade), not the world's crisp shadow mask; terrain and cloud shadows as
  outdoors (the other worldspace's heightmap). With the game's own shaders the same maps make a
  shadow mask of the portal's own, from a depth prepass of its own (RENDER-BACKENDS.md).
- **A doorway picture's capture frame** draws the pass with the capture camera into the hidden
  target set, so the doorway shows the previous frame's picture that frame. A picture that never
  came out the size asked for was retaken every other frame for good (Whiterun's gate: the view
  through it stuttered and lagged a turn by a frame half the time).
- **Drawn like the main view:** at its render resolution and with its jitter, so the upscaler
  resolves the doorway with the scene (a doorway picture's capture is drawn at full size).
- **No real sky:** a gradient is drawn instead (`DrawSky`).
- **No distant LOD and no fog.**
- **Rain and snow:** through a city gate, the main view's own rain is drawn into the picture
  with the main camera (`DrawMainPrecipitation`): the picture covers it on screen. Rain drawn from
  the portal camera was only the far, thin streaks (its near plane stands at the far gate).
- **Workarounds needed:** the accumulators' undrawn pass lists emptied by hand (they led into
  freed render passes: crashes and a freeze), motion vectors for the upscaler, and borrowed engine state that has to be saved and put back.

Each missing feature would need its own re-implementation, and it would never quite match.

## 2. Crossing without a loading screen

The engine's own door teleport, with the loading screen, its waits and the autosave skipped.
Walking in, the engine's grid stays attached and the street behind the door takes it over
(`keepGridOnEntry`): the nine cells round the door drawn whole; of the other sixteen and the
sky cell (large references, clouds) the land and statics, moved with the street (`RemoteCell::ShowOuter`)
and culled by what the doorway shows (`CullBeyond`), the rest hanging in no scene;
walking out, all of it is handed back attached. Its Havok world is marked active again by hand
(the engine left it inactive, and the street's people stood still or jumped along their paths).
Against the engine detaching the grid and the street attaching the nine cells again, Belethor's
(2026-11-30, the crossing's frame): walking in 83 -> 43 ms, out 83 -> 52 ms. The frame after
walking in is still ~35-40 ms: the job threads move the people's bone bodies to where the merge
put them (ENGINE.md, Simulation). The rooms kept behind the other doors of the space walked out
of (`RemoteCell::keptBehind`: a street's, or an interior's) stay attached while that space is shown
behind the door come in through (out of sight, paused), until it is let go and 5 s after (deep in
the building, a save). They give way first to the rooms behind the new space's own doors. Walking into Belethor's 94 -> 66 ms, out
90 -> 72 ms (the frame of the crossing, frames of 15-20 ms around it). The street's lights change scene with
it as they are (`LightScene::Take`, `Give`), instead of being made anew: another 4 ms walking in
and 9 ms walking out. A neighbouring room is
back in its doorway in the frame of walking out instead of after seconds of loading.
The interior stays attached too. Walking out, the engine's detach of it is skipped and the space
attached behind the door come out of takes the cell as it is; walking in (from a street or another
interior), the room is handed to the engine attached and the engine's attach only hangs it under
its root, wakes its Havok world and installs its room graph. Its lights change scene as they are
as well, its shadow casters the engine's way. Walking in 61 -> 51 ms, out 57 -> 56 ms. The move
of the street into the room and back leaves the bone bodies of its people where they are
(`UpdateMoved`: another 8 ms in, 6 ms out), and the engine's wait for the pathing thread at the
end of a trip is skipped (walking out was 45-180 ms longer every other time). Between
two interiors the one walked out of is still detached by the engine (`TES::SetCurrentCell` +
0x3A1) and attached again by us.

Through a city gate, the change of worldspace (`TES::SetWorldSpace`) took the cells of the
worldspace left half apart; they were purged 1.3 s after the trip and read from the files again,
and the view back was there after ~4 s (the player held in the gateway meanwhile). The cells
round the gate walked through, with the large references standing in them, now stay
attached through the trip and the view back takes them in a few frames (`keepGateSide`, every
version; nine cells for the portal pass, all 25 for a merged gate): ready ~0.2 s after the crossing,
and the crossing's frame 150-200 -> 88-110 ms.

**Gates, merged** (`MergesGate`; without Community Shaders, and with the forks of Open Shaders 2.29.0 and
Community Shaders 2.2.2: `Backend::CanMergeGates`; the other forks show the portal pass): both sides stand
in the player's scene all the time, as large as the grid, so the crossing changes neither what is there
nor how it is drawn. On SE 1.5.97 at Riften the side walked out of was gone for 3.1 s; now it never
goes, and the crossing's frame is 22-36 ms (62-86 before). What each part needs:
- Shared by both sides and never masked: the sky, the distant land with its trees, rain and snow, and
  what hangs under the sky cell beyond the merged cells (`IsSharedOutdoors`). Merged cells outside the
  player's grid are hidden, the distant land stands there.
- The sun's shadows and the light in the air: shadow maps and a mask of each side's own
  (`RenderMergedSun`, `NativeMergedSun.cpp`; the fork binds them by the shape's side). Dropped: both sides' casters in one set of maps (the walls
  of each shaded the other), and one light in the air from the larger of the two maps' values. The second
  set of maps is most of what a merged gate costs (KNOWN-ISSUES).
- Fires and torches: their particles are carried across (`ParticleTravel`).
- Grass: each city's own shapes, moved with its side (`CityGrassHook`, `StreetGrass::ShowGate`); grass
  and distant trees are cut by their groups.
- What covers the sky, for rain and for the fork's Skylighting: a shape counts when its middle is on
  its own side of the gate's plane, land only when all of it is (`SkyCoverHook`).
- The grid is held at the gate's cell while the gate is near (`GridMoveHook`), the same cell for both
  sides (`GateCentre`). With each side round its own gate, Solitude's lacked five cells after every
  crossing, and the city was gone for ~0.3 s.
- What the player carries for light shines on both sides (`PlayerLights`; at house doors too).
- What the change of worldspace would let go of, and the view back shows, goes later, a little each
  frame (`deferLargeRefs`, `LetGoLargeRefs`).
Left: the distant land isn't moved with the gate (3-4 pixels at Riften, 3440 wide), and the first frame
after a crossing is the frame before, shown again (below).

The first walk out after loading a game indoors: the engine sets its grid up anew, and a street
cell handed over attached is not attached a second time (`GridAttachHook`). Belethor's 105 ->
94 ms after a reload, 193 -> ~108 ms after launching the game; Riften's jail 148 -> 112 ms.
The sixteen cells at the grid's edge are attached one a frame after the crossing instead of in it
(`AttachDeferredGrid`; all at once if another crossing begins first): Belethor's ~89 -> ~72 ms.

Where the first frame drawn in the new space isn't right (ENGINE.md), the frame before the crossing
is shown again in its place (`FrameHooks`): a workaround, the view held a frame longer instead of
a flash. With every shader mod but the Open Shaders 2.29.0 fork, whose first frame is right
(`Backend::FirstFrameRight`).
- **Dropped: the whole grid attached beforehand** (`Prewarm` leaving its sixteen cells and the sky
  cell attached in no scene, handed over with the street). Belethor's 108 -> 130 ms (more to
  release, hang and light in the crossing's frame than the engine's attach of cells still loaded
  took), 4 ms a frame more while indoors, and three new ways to go wrong: cells the engine's grid
  didn't take, cells missing from its buffer (a crash loading a save), their lights made in the
  interior's scene.
- **Dropped (2026-12-31): the space left attached a few frames after the crossing** instead of in its
  frame (a contributor's `bSplitCrossingLoad`). 1-2 nearly black frames on walking outdoors, with
  and without Community Shaders, and no shorter hitch (worst frame out 30-39 ms with it, 32-37
  without).

## 3. Render-merge (looking in)

The room's 3D is hung into the world scene, moved by the door mapping, and the game's main pass
draws it at full quality. The render backend (RENDER-BACKENDS.md) masks the two spaces per pixel
at the door plane and lights the room's shapes with the room's own light.

Before the main view, `MergedCull` hides what the mask would throw away whole: everything when no
line of sight passes the doorway, otherwise the shapes outside the space seen through it. An
interior built of rooms is also culled through its portals, from the doorway or from the room the
camera stands in: rooms not seen through a chain of portals aren't drawn, and the others are
tested against what is seen of them (Understone Keep from Markarth's street: frame 35 to 19 ms).

On its own it only works one way: the outdoors' terrain, LOD, sky and water are global systems
and can't be moved into the interior. What made the other way possible is 9: the interior's
scene takes the street in, and the outdoors' global systems turn out to survive indoors.

Between two interiors the room hangs in the player's interior: in the room of its door when the
interior is built of rooms, else in its statics branch (`InteriorBranch`), as the street does (9);
under the world scene an interior draws none of it. Drawn by the portal pass before, the room was
flat and evenly lit (no deferred lighting, no ambient occlusion, no fog) and brighter than from
inside it. Crossing, the room left is merged back in the frame of arrival (`Travel.cpp`).
Across the doorway:
- **Image space:** the two rooms' blended by where the camera is, the weight symmetric about the
  door plane (`UpdateTone`), so walking through changes nothing.
- **Light through the doorway:** each room takes the other's in through it, as the street's light
  falls into a room (`SetMergedDaylight`, and `SetHostDaylight` for the player's room, per merged
  room; several doorways' light is added as one mean colour). Each room's
  light is measured from the frame (`Snapshot::MeasureSpaces`: what the doorway shows, and the
  rest of the view outside every merged doorway) and kept by room, not by side. Estimated from the cells' light records it
  matched nothing: inverse-square lights (Lux) keep 1 in `radius.x` and their real reach in the
  fork. 1 (the light as measured) left the doorway's sides black next to a bright hall through
  the tone map; `[Portals] fDoorwayLight` is 4. Each measurement includes the light the other
  room sends in, but the loop stays far from running away: in the Pelagius Wing's doorway, at 4
  each room's measured light rose by 35% and 1% over 0.01 (loop gain about 0.003), and at 16 by
  175% and 10%.

## 4. Walk into rooms (`[Portals] bWalkIntoRooms`, built, off)

The game keeps the player outdoors while they walk into the merged room:
- the room's collision is copied into the outdoor physics world;
- the view out is the game's own outdoors, at full quality;
- the game switches into the interior once: 420 units in, or from 220 units with the doorway out of
  view for 1.8 s, or near somebody. (Until 0.21.0 only out of view for 3 s, and back out when the
  player headed for the door.)

Why it is off (also noted in `PortalManager.cpp`; seen before the single switch, not measured since):
- **Every switch showed:** a long frame, the light stepping, the player's own head for a frame.
- **Far too many switches:** 58 in seven minutes of play, once a second on the stairs of the Hall
  of the Dead.
- **The room's people can't see, greet or fight the player** until the switch, because the player
  is in another cell.

Last tested: with the camera inside the room, the room's walls and floor weren't drawn (its
furniture was), and the outdoors showed through. Not investigated.

## 5. Sectors: interiors moved into the worldspace (dropped)

A generator (`tools/places`) moved an interior's references, navmesh and lights into the exterior
at its door. At runtime a collision filter kept the two spaces apart, per-pixel masking hid each
from the other, and a "light box" gave the inside the interior's lighting. Proven on Swindler's
Den and the Bannered Mare: people walked out of the inn onto the street, seams between rooms
worked, and line of sight worked across a seam.

Why it was dropped:
- **Houses don't fit their shells.** Rooms are larger than the building around them. Of 154
  single-cell interiors with two or more outdoor doors, 4 fit within 64 units at every door
  (Whiterun's shops are 290-410 units off). Places had to be cut into pieces joined by seams.
- **"Where is the player" is wrong everywhere.** The player's cell is the street, not the inn:
  quest conditions, location, the interior flag, ownership and trespassing, and music all need a
  faked answer. Every query that gets missed is a silent bug.
- **Size:** every house of a city puts its references and navmesh into the outdoor cells.

Worth knowing if it comes back (the code is in git history before its removal):
- **Moved references:** persistent ones keep their FormIDs, so quests and aliases still point at
  them. Temporary ones were copied, with the originals disabled.
- **Rotation:** a placed reference's rotation is `Rx(-x) Ry(-y) Rz(-z)`. A turned place needs
  the full composition; adding yaw to z left tilted rocks floating.
- **Interior occlusion data** (room and portal markers, multibounds, room links) crashed the
  engine in an exterior cell (ID 19165).
- **Navmesh:**
  - Each piece has to become more triangles of its cell's outdoor navmesh. Pathing follows links
    between navmeshes only at cell borders and load doors.
  - Every plugin's NAVI lists the navmeshes it adds or changes. A navmesh without an entry
    crashed the load.
  - Cell coordinates are stored Y first, and every navmesh carries the CRC A5E9A03C.
- **Directions into a place** come from the teleport targets, never from door rotations.
- **Floors:** a door's origin is ~50 units above its floor.

## 6. Open cities by merge (dropped)

A generator moved each city worldspace into Tamriel, and a runtime hook answered the
`GetInWorldspace` condition for the city. Whiterun worked end to end: walking through the gate,
people pathing both ways, save and load, quest conditions.

Why it was dropped:
- **The edge between the worlds.** The city worldspace and Tamriel were each built to look right
  only with their own surroundings. Along the walls, the two worlds' rocks, terrain pieces, light
  cards and water planes met: a lot of broken geometry. Open Cities fixed that edge by hand.
- **Compatibility** needed a growing list of runtime answers.
- **FormIDs:** copied references got new ones, which could shift between runs of the patcher.

Worth knowing:
- **Shared coordinates:** city worldspaces share Tamriel's coordinates. WhiterunWorld also holds
  4000+ DynDOLOD copies of Tamriel's land and objects for the view from inside.
- **Twins:** the same piece in both worlds must be kept once, not disabled as a stand-in.
- **Gates** have opening animations (ENGINE.md) and swing open like doors.
- **Pathing:** the city's navmesh must lose its door triangles, or the AI's pathing crashes on a
  gate that leads nowhere.

## 7. Open Cities as a base (not taken)

Build on Arthmoor's hand-made edge and let a patcher only forward other mods' changes onto it.
Not taken because it is a dependency, and mods' edits to a city's navmesh are lost under it.

## 8. A second full render of the outside (not tried)

Run the game's own render a second time for the doorway: the outside, from the camera carried
through the door, into our own targets.
- **Estimated cost:** 3-6 ms per frame, only while a doorway is in view. The doorway sees a
  quarter to a third of a normal view, shadows can cover only that view, and screen effects
  touch only the doorway's pixels.
- **Precedent:** water reflections render the world a second time every frame, with sky and LOD.
- **The blocker isn't cost.** Once the player is inside, the game has switched the outdoors off:
  sky and weather, the sun and its shadows, distant LOD, outdoor lights. Community Shaders also
  takes its per-frame data from a frame's first pass. (9 found most of the outdoors survives
  indoors or can be switched back on, and took this one's place.)

## 9. The street merged into the interior (in use)

Render-merge the other way round: the game is in the room, and the street's cells, the distant
LOD and the persistent references are hung into the interior's scene, moved by the door mapping.
The game's own renderer draws the view out at full quality.
- **The outdoors survives indoors** (ENGINE.md): the distant LOD is only culled, the sky stays
  in dome-only mode, and the street can stay attached.
- **Masking:** the doorway mask is sent as for a room.
- **Light:** the street is lit with the outdoor sun and ambient, worked out from the weather the
  way the sky does it (equal to the engine's to 1e-7), times the outdoor image space's sunlight
  scale (without it the street was a dull grey).
- **Sun shadows:** Community Shaders' Interior Sun is switched on (`SeamlessPortal_SetInteriorSun`),
  and the engine's sun shadow light gets a directional light of its own pointed at the outdoor
  sun. Its shadows fall on the street only; the room keeps its own unshadowed directional light.
  Each space casts in its own lights only (`OtherSpacesLight`), and the shadows reach as far as
  outdoors.
- **Trees and grass:** the engine's own, its grass switched on indoors and moved with the street
  (`StreetGrass`), their groups culled where they are shown (`GroupBoxHook`). Not in an interior
  built of rooms, where the instanced shapes could hang the game.
- **Fog:** the street's own fog.
- **Light through the doorway:** the street lights the room through it (`SetHostDaylight`): the
  street as drawn, measured as between interiors (`Snapshot::SpaceLight`, kept by worldspace:
  through the doorway from inside, all round from the steps, eased between the two), times
  `[Portals] fStreetDoorwayLight` (8), as an area light the doorway's shape, unoccluded and
  unshadowed. Seen from the street within a few steps of the doorway the room gets the same
  (`SetMergedDaylight`), so walking through changes nothing. From the street only the street is
  measured, from in front of the doorway: behind its plane, beside and behind the house, the
  street had been measured as the room and the doorway's box (the house) as the street. Until the
  street is measured, the light on its ground worked out from the weather (`StreetGroundLight`)
  stands in. Tried and dropped:
  - The outdoor ambient on a wall facing the street, times 8: right at noon in the sun, but the
    ambient is as high on a foggy day as on a clear one, and at night the threshold stood bright
    against the dark street.
  - The light on the street's ground from the weather: the street as drawn is 0.14 of it at noon
    in the sun, 0.36 overcast and 0.2 at night (Whiterun, NAT), so it was still a few times off.
  - The area light a doorway's height or two out in the street, for a softer falloff: the
    doorway's sides and the floor just inside stayed dark and the far walls took the light.
  - 1 (the light as measured): the entrance all but black next to the market at noon, the room
    having no light bounced off its lit floor.
  - The same light on the street's side of the doorway too, for the floor inside stood brighter
    than the ground outside where that lies in the building's shadow (the College of Winterhold's
    Hall of the Elements at night): it lit what the street is measured by and ran away (Whiterun's
    street at night measured 100000 within seconds, the screen white). Any light on the street must
    stay out of the street's measurement. Fork only.
- **Rain and snow:** the engine's precipitation update runs as outdoors while the street is
  merged (`PrecipitationUpdateHook`), with the engine's wind step before it and the wind's angle
  turned as the street is drawn turned; the fork's particle shader keeps the rain to the street's
  side of the doorway and lights it with the street's light. Without Community Shaders the native
  mask cuts it at the doorway.
  - Helios (Heliosphan's weather sync) forces a copy of the outdoor weather indoors
    (`Helios_<editor ID>`, the prefix from `Data/Luma/Heliosphan/*.json`), without rain or snow;
    the outdoor one is only in Heliosphan's memory. The update, the doorway's rain sound, the
    street's light (`WeatherLighting`) and its image space are given the outdoor one, paired by
    editor ID (`StreetWeather`). Heliosphan's API (MMSF services) is undocumented and not used.
- **Haze** (the weather's light in the air, Community Shaders 2.2.2 only,
  `Backend::KeepsStreetAir`): the plugin gives the engine's volumetric lighting the street's
  weather and sun colour (`SetStreetAir`, `AimSunShadow`; ENGINE.md), the fork keeps it switched as
  outdoors and its shader lights only the street's air. Elsewhere the street has none from inside.
- **Sounds** (`SpaceSounds`): a merged space's looping sounds (the river's markers, an inn's
  fire) are put where the space is drawn, as loud as its door stands open and the camera is near it
  (silent 1000 units off); in their own
  coordinates they were out of earshot, and stopped at the step through. Not: persistent
  references, a water's or a region's own sounds.
- **Rain's sound** (`WeatherSounds`): the weather's own rain loops played by the plugin while a
  door onto the outdoors stands open, by distance to its doorway and how far the door is open,
  their conditions judged on the door outside (ENGINE.md, weather sounds). The sky's own sounds
  are silenced in an interior given the dome only for the merge. Not tried: the sky's update run
  as outdoors with its volumes scaled (the outdoor rain's conditions still fail on the player).
- **Doors:** the room's door is drawn, by default swung out into the street (above). What closes the doorway
  behind the door (Belethor's backing panel) is left to the mask (ENGINE.md, Doors).
- **Doorway pictures** of other doors standing open are drawn by neither backend, after the
  opaque world and before its blended shapes (`BlendedWorldHook`; after the whole world they
  covered the mist in front of them): their pixel shader masks them at the merged doorways as the shapes of their door's
  space (`PictureMask`). Unmasked, the Drunken Huntsman's second street door stood as a black
  panel in the room seen through the first. Also behind a menu the world is drawn on (the
  journal, the inventory, the wait dialog; not the world map): left out there, those doorways
  showed the wood behind the door. Merged rooms and the portal pass (a city gate) were drawn
  behind menus already.
- **Culling:** the street hangs in the interior's statics branch, or in the door's room for an
  interior built of rooms (Riften's jail).
- **Crossing out** is the portal's, and the street is handed over to the engine attached.

How it was found to work: a RenderDoc capture inside Belethor's. The street's shapes were drawn
in the depth pre-pass and discarded by the shader, because the doorway mask was another door's.
`World::Sectors` (removed since) sent its nearest door every frame, after the portal manager had
sent its own, and Community Shaders then held only one doorway mask.

Still open: people in a room looking out are in another cell than the street's people.
