Open bugs, by kind. One line each: what is seen, where, and what is wanted next. What was tried
goes into `issues/<name>.md`, linked from the line.

## Enemies and people

- Enemies through doorways (`Sight`): twice in one evening of tests and not since, detection stopped in the whole game (a bandit beside the player doesn't notice them; bridge `sight`: `worked` stands still while `detectionOn` is true), minutes after bandits in a fight were disabled or moved by console
- Enemies through doorways: an enemy outside rarely notices a player in a dark room. A user's bandits "running on the spot" at that door not reproduced
- Enemies through doorways: one ~2,000 units or more from the door mostly loses the fight as the player goes through, and stays (Fort Greymoor's prison)
- Enemies through doorways: the goal and place hooks of 2026-12-28 (`LastKnownHook`, `PlaceSearchHook`) were run on AE 1.7.104 only; on the others the addresses were checked, not the game
- A player: a room's door in a jarl's hall opened, they couldn't walk in, and the game froze on the fifth try. Not reproduced at 11 doors in six palaces and halls. Wanted: which door, the versions, the log. MultithreadedPhysicsNG 1.1.3 (below) freezes at Falkreath's doors
- Enemies through doorways, not run: a save made while a fighter is walked through (`HoldMovement`) or still on the way after the player (`followers`); archers and mages shooting into a room
- An NPC that wants out bumps a player standing idle in the doorway again and again; bumped past the door's plane, they are carried through (once, not back)
- Users put back into the space left by an NPC walking out: fixed for a player within ~25 units of the door; not reproduced further in; not looked at: the player set down inside an NPC in the doorway (`issues/npc-pushes-player-back.md`)
- Seen from indoors, someone walking where the floor belongs to a cell beyond the nine shown is stopped at its edge again and again (Commander Caius, Whiterun) until the player walks out: kept from falling (`NpcTravel::KeepOnGround`), the floor itself is still missing

## Things and shots

- Loose things through doorways: not through a city gate when thrown; nothing with several bodies; a paused room (out of sight) holds a thing in its doorway until seen again; a thing lands past the door plane wherever the passage ends, inside furniture standing right behind the door
- A thing held in a doorway: the engine sometimes lets go of it by itself (seen in play at Honningbrew Meadery, not with the bridge's hold); cause not found. Workaround: taken hold of again unless the activate key was used (log 'was lost in a doorway without the key')
- Standing in the doorway just walked out of with a thing held, it is pulled close to the camera until the player steps out: the engine shortens the hold by a ray, which hits the house's shell from inside
- Once: loose items woken while the yard was seen from the Hall of Countenance (the College balcony's tables in a pile by the yard door); cause unknown. Workaround: their bodies put back on hand-back (`Unmerge`), not seen working yet (`issues/loose-items-woken.md`)
- Shots through doorways (`ShotTravel`): someone within 40 units of the door plane isn't hit (the shot is flown by hand there, a beam cast past the passage); flames and cones stop at the doorway; a blast by the doorway likely reaches its own side only (not tried)

## Picture and light

- Pinewatch's doorway showed the sky and distant trees instead of the front room (merged, healthy), the game launched with `SeamlessTestPinewatchDoor`; the mage spawned inside was drawn on the sky. Loaded again in the same game, the room was there. Seen once
- Doors of a pair at different scales: the room isn't scaled (its collision can't be), so its floor lies lower or higher than the street's. Shroud Hearth Barrow (inside door 1.5, outside 1.0): its floor 51 units below the ground outside; walked in, the player drops ~46 units
- Walking out of Belethor's, arrived in WhiterunPLainsDistrict03: for 2-4 frames the porch roof, its arches, the near well and NPCs near it were missing (2 of 2, 2026-12-19). Not reproduced on 2026-12-23 (4 of 4 clean, one the first walk after launching); what changed isn't known. Route `belethors-walk-out-district03`, with capture
- The first frame after a crossing is wrong and the frame before is shown again in its place (`FrameHooks`, `HoldOverArrival`), a workaround: lighting with every shader mod but Open Shaders 2.29.0 (fixed there; causes in ENGINE.md, not ported to or looked at on the others)
- Open Shaders 2.29.0, Belethor's, for one frame: the weapon in hand too bright on the first walk out of a session; the sun's patch from the window missing on some walks in (likely the street's merge behind the player)
- Without Community Shaders, Alvor's house by day: the wardrobe, the fur on the wall and the basket are darker seen from the doorway than one step later (also in 0.16.0); likely lights that reach fewer shapes of a merged room. Not looked into
- The player's body and what they hold take the light of the side they are on, so it changes at once at the crossing (a torch's wood lit by Riften's gate lamps)
- The light the player carries on the other side of a doorway (`SeamlessPortal_PlayerLight`) was run in game on Open Shaders 2.29.0 only; Community Shaders 1.9.1, 2.0 and Bottled Shaders compiled
- Open Shaders 2.29.0, walking into the Bannered Mare by night: the first frame is darker (a lamp or the fire missing), then the walls are too bright for ~5 frames until one light's shadow comes. Both older than the fix for Pinewatch's flash (COMMUNITY-SHADERS-PATCH.md, "The first frame after a crossing"). Likely, from the code: the light's first shadow drawing gives nothing usable, and `ShadowCasterManager` tries again only 4 frames later (`kTileBackoffStepFrames`)
- Community Shaders 2.0 and Bottled Shaders fade a light's first shadow in too (`GetLocalShadowFadeIn`), so by the code walls flash after the step through as Pinewatch's did with Open Shaders; not looked at in game
- Open Shaders 2.29.0, Uthgerd's house by night (hour set from the console): the street seen from inside sometimes lacks the house's moon shadow, which then appears at the step out; not looked into
- Merged city gates (without Community Shaders, Open Shaders 2.29.0 and Community Shaders 2.1.5): the distant land moves 3-4 pixels at the crossing (the two gates are up to 390 units apart, there is one copy of it). Run without Community Shaders at Riften's, Solitude's and Whiterun's on SE 1.5.97 and Whiterun's on AE 1.7.104, with Open Shaders at Whiterun's, Solitude's, Windhelm's, Markarth's and Riften's south gate, with Community Shaders 2.1.5 (core download only) on AE 1.7.104 at Whiterun's, Solitude's (storm) and Riften's south gate; not run: AE 1.6.1170 and 1.6.353, ENB, volumetric lighting on low or medium, No Grass In Objects, water seen through a gate; with 2.1.5 also snow, a gate at night, its add-ons, Real Rain's shells and other game versions
- A merged gate in view costs a second set of the sun's shadow maps (`RenderMergedSun`): Community Shaders 2.1.5 at Whiterun's gate 26 ms a frame against 17 with the portal pass (7.5 ms CPU, 5.3 ms GPU of it these maps); looking away 13 against 15. All three cascades of all the other side's cells are drawn over the whole view. Next: only what can throw a shadow into the part seen through the gateway
- Community Shaders 2.1.5 at a merged gate: the light in the air on the other side goes by this side's shadows (Open Shaders too)
- Critters' markers made by scripts in a merged gate's cells stand where they would unmerged (Riften: 86 units off; `scene_check`)
- Light that changes at the step through (Community Shaders 1.9.1): into Whiterun by its gate ~15% darker at once (likely: the portal pass has no Skylighting); out of Belethor's the door's leaves turn from warm to blue (`issues/light-at-step-through.md`)
- Image Based Lighting: after loading indoors the street seen from inside is warmer than outside; on the first walk out its reflections change in one frame ~20 frames later. The rest fades over 2 s; run in game on Community Shaders 1.9.1 and 2.1.5 only, Bottled Shaders and Open Shaders compiled (`issues/ibl-street-from-inside.md`)
- The first walk out of a session's white frame and black shade were found and fixed on Community Shaders 1.9.1 and 2.1.5 (COMMUNITY-SHADERS-PATCH.md, `SeamlessPortal_SpaceChanged`, `GetIBLReflectionFallbackFactor`); Bottled Shaders and Open Shaders not checked for them. By the code both have the black shade 2.1.5 had: past IBL's fallback distance, until the light has faded in
- The street's trees and grass seen from inside: not in an interior built of rooms (left out on purpose, their instanced shapes hung the game there), so no distant trees through Mistveil Keep's kind of doorway; not run: No Grass In Objects after a loading screen from nearby
- The street's water seen from inside is shaded with its outdoor height (ENGINE.md, Water: Riverwood's plane -250, the water at 71 in Alvor's house): too clear or too deep through the doorway, with every backend. Read from memory, not looked at through a door
- A crash in the engine's hanging of an actor into its cell (SkyrimSE.exe+26F85E on SE 1.5.97, called from `ActorHangHook`), seen once, 0.1 s after console `pcb` typed 3 s after a `coc`: the actor's cell had no 3D any more (2026-12-26). Not seen in play; not looked into
- The tree, grass and shadow shader changes were run in game on Community Shaders 1.9.1 only; 2.0, Bottled Shaders and Open Shaders compiled
- Dynamic Wind (DynamicWind.dll) drives the sky's wind outdoors only: with it, the rain through a doorway seen from a room loaded into keeps the weather's own wind speed and the last angle, and changes on walking out
- In a storm (0010A241) the street through the Bannered Mare's doorway is dark and clear, outside it is bright with fog (`bannered-mare-rain-walk-out`); on Community Shaders 2.1.5 too
- Community Shaders 2.1.5: the smoke over Whiterun's chimneys is dark grey seen from inside the Bannered Mare, white outside. Lighting it with the street's sun and ambient in `Effect.hlsl` changed nothing; cause not found, 2.0.7 not compared. Without Community Shaders too (SE 1.5.97, Nightgate Inn and Whiterun Stables, `nightgate-look-out-se`), so likely not the patch's shaders
- Community Shaders 2.1.5: the top of the sky black, seen from inside the Bannered Mare and after walking out, twice on 2026-12-26 (storm save, clear weather forced from the console, out, `coc` back in). Not on 2026-12-27 with the same steps; cause unknown
- A door gets its picture only when its room is attached afresh as the nearest door's: rooms merged beside it, promoted from there or just walked out of are merged without one. After "delete all pictures" (or on a new install) a street's doorways can stay nearly black from afar for long (Whiterun's market)
- A door that always stands open (most shops and inns), reached before its room has loaded: the player is still held in front of an open doorway (`WalkIntoStandIns`). Doors opened by use swing with the load instead (`AjarAmount`); one seen open from afar can't
- Stand-in pictures in unmerged doorways count as the player's space when the light is measured
- A doorway picture not in memory shows the plain colour for the frame or two its file takes to read when its stand-in appears in the same frame it is first asked for: a door met on arriving through a crossing. The doors of a street shown behind a door are read ahead (`Snapshot::Prefetch`)
- kGroundToView (0.2) not checked with Linear Lighting: the street's light through a door before the street is first measured
- First walk into a room after loading, with Community Shaders' frame generation: two frames of 100-250 ms at the doorway and two after crossing (Belethor's, every reload), the GPU slow on the world draw; suspect: memory paged back in (`issues/frame-generation-first-walk.md`)

- Doors between two outdoor spaces that aren't city gates (dungeons built as worldspaces: Red Eagle Redoubt, Darkwater Pass, Labyrinthian, Blind Cliff Cave; ~10 pairs, their doors >3000 units apart where a gate's are <500) are walked through, but the space behind is drawn under the player's own sky and light: from the cave the outdoors has a black sky, from outside the cave is too bright and darkens on walking in. Red Eagle Redoubt from outside (0002B258) shows distant trees without ground. Wanted: the far worldspace's own weather, as for the street seen from a room (`StreetWeather`)
- Labyrinthian's way out (00022794) shows sky and bare land instead of the rooms of LabyrinthianWorld04, whose references hang outside its cells (ENGINE.md, Doors)
- The Falmer temple (020039AD) is drawn too high in its doorway, seen from under its floor; walked in, the player stands under it too. From inside: 'merge failed: door 02013E0B has no 3D'
- Doorways shown but not walked through, or not shown (door sweep, not looked into): Highpoint Tower (040184FF, stops 23 units short), Nchardak (04026AD5), Soul Cairn to Boneyard (02002FE1) no portal; Sky Haven Temple's three doors side by side (00065FFD, 0006DA8D) show their neighbour's space; Soul Cairn (02006731) arrives 464 units above the far door
- Community Shaders 2.0 and Bottled Shaders with Physical Sky: the street's sun seen from inside misses the air's dimming and reddening at low sun that it has outdoors (Open Shaders has it, `PhysSky::SampleSeamlessStreetTr`); not looked at in game
- City gates with Community Shaders 1.9.1 and Bottled Shaders still go through the portal pass (`Backend::CanMergeGates`): walking out backwards the city is gone for ~0.3 s (seen on 2.1.5 before its gates were merged, not run on these). Next: port them from 2.1.5, whose sun shadow is the engine's mask as theirs (COMMUNITY-SHADERS-PATCH.md, "New in 2.1.5")
- Bottled Shaders, through a city gate: the environment capture starts over (`SeamlessPortal_SpaceChanged`), which on 1.9.1 lit the city a quarter darker until it was kept there. By the code; not looked at in game
- Open Shaders 2.29.0 patch with Physical Sky and Linear Lighting on: compiled, not run in game
- Community Shaders 1.9.1, 2.0 and Bottled Shaders: by chance, shaded buildings may go black for ~9 frames on walking out of a house (seen and fixed on Open Shaders 2.29.0: `SeamlessPortal_SettleSkylighting`, COMMUNITY-SHADERS-PATCH.md); the other forks have the same code, not run

## Crashes, freezes, memory

- The dead and falling behind a door, moved at the end of the frame (`DriveRagdollHook`): run on AE 1.7.104 with Precision only; without Precision and on the other versions: by the code, not run
- Without Precision, a room behind a door is never simulated while the player is indoors too: the job its step hangs on (`StepHook`) runs outdoors only. By the code, not looked at in game
- Twice: a crash in the engine (SkyrimSE.exe+2CAA77, ID 19165+0x847, a cell's room bounds) ~1 s after a move from the Guardian Vault (ccBGSSSE013Lair, the Ratway merged behind its grate) to Red Eagle Redoubt; not again in 4 such moves. The second right after console `pcb` in the Sleeping Giant Inn, Riverwood (2026-12-28)
- Once: a crash as a save loaded (AE 1.7.104, a call to 0 under SkyrimSE.exe+BCF501, ID 63589, an animation update; FasterLoadscreens.dll on the stack, not ours; 2026-12-28)
- Once: a crash at an attach (SkyrimSE.exe+2DD0D8, ID 19486 from 19437: the cell's worldspace has no reference map, +0x138) at Blackreach's lift to Alftand (0004E504), right after moves between Labyrinthian and its maze; not again in 4 such moves
- Once: a crash loading a save from the street, ~1700 units from the shop just walked in and out of (AE 1.7.104, SkyrimSE.exe+2C5D75, ID 19118 from 13363: a freed cell in `TES::exteriorBuffer`); not again in 13 such loads (2026-12-26)
- Once: a crash in SPS.dll (another mod; +AB00D, in its player update) within a second of the street merging behind Belethor's door after loading, the player standing in the shop; not again in the next launch
- Once: the game gone without a crash log as Riften Fishery's door (00042288) was used; not again in 6 runs
- MultithreadedPhysicsNG 1.1.3 (another mod): its Havok solver (ID 64803, 64744) overruns its 4 MB buffer: hangs at Falkreath's doors 00017762 and 0001775F, crashes at SkyrimSE.exe+C26954 and +C1A66B, with portals off too. `SolverBufferMB=32` in its ini or the mod off cures it (30 of 30). 1.2.2, which no longer has that setting, holds (75 of 75 arrivals at the two doors, portals on and off); 1.2.0 and 1.2.1 not run. With 1.1.3 or older the player is told once at the main menu (OtherMods.cpp)
- Karthspire (00013124): the GPU at 100 % for minutes and no frame done, with portals off too: not ours
- A user's freeze at Heljarchen Hall (AE 1.6.1170, ENB, ~2000 mods): the main thread waits for good on the GPU in the dynamic-shape ring, mid-draw; not frame generation. Gone for the user (0.15.0) after unknown settings were edited. Asked for: the ini that works (`issues/heljarchen-freeze.md`)
- Fort Greymoor (AE): once in 14 runs of `fort-greymoor-door-use-in` the game was gone, without a crash log, walking in past the double door (bandits fighting). Once more on 2026-12-25 at the prison's door (0005149C), as a bandit was carried through right behind the player, on a test build with `KeepArea` and `GoalSpaceHook` off; not in 21 crossings with them on, cause unknown. The double cull that crashed there is fixed; a user's crash there (0.13.0, SE 1.5.97, Precision) is likely the same, no crash log
- Portal pass: the freed render passes are emptied whole now and none met since; the net for other ways a pass could be freed stays, and tells a freed pass only with Engine Fixes' pass cache (`PassLooksValid`; `issues/portal-pass-freed-passes.md`)
- Memory grows with every walk through a door: 38 MB a round of the Bannered Mare, 29 MB with portals off and loading screens; ~20 MB of it textures (FasterTextures); the other 10-20 MB and the ~10 MB more with portals not found (`issues/memory-growth.md`)
- Each new space drawn by the portal pass keeps the previous two shader accumulators, never freed (`retiredAccumulators`; code review 2026-12-03): no growth of private bytes measured over 15 attach/release cycles at Whiterun's gate

- A user's, once (SE 1.5.97, 0.16.0): a crash on the loader thread (SkyrimSE.exe, ID 18472 from 13654 + 0x820, reading a large reference) just after walking out of Riften; the cell being read had become none meanwhile. One race of that kind is closed (`LoaderStopped`), this one not known to be
- A big room read ahead is hung whole in the frame it is attached: 50-70 ms at Dragonsreach, seen with a build that read it at the door. Not measured walking up to it
- The first walk into a city after starting or arriving outside it: 70-110 ms (SE 1.5.97, Riften; later ones 22-36). The engine makes up the cells the files don't have and drops as many older ones. Next: make them up ahead while the gate is near (IDs in ENGINE.md, "Cells missing from the files")
- SE 1.5.97: a crash report on nearly every quit to the desktop, also with doorways off (IDs 19323, 12210 from 99705, 69294); seen since November

## Startup and versions

- A user's 0.10.0 stopped at startup at Main::RenderWorld's call (not an E8 call there; Precision and the Community Shaders fork loaded). Game version unknown: a build whose offset wasn't read (1.6.640 and others fall in the 1.6.1170 bucket of `Hooks::Offset`) or another mod's patch. The log now gives the version and the bytes at the site
- A user on AE 1.6.1170 with Open Shaders is told at startup that the mod won't run on 1.6.1170. 0.19.0's call sites and byte patterns match the 1.6.1170 image, so probably another mod's patch at a hook site; the message now says so. Asked for: its text, `SeamlessSkyrim.log`, their version of the mod
- AE builds not read off (1.6.640, 1.6.1130, 1.6.1179) get 1.6.1170's offsets and stop at startup at the first site that differs, with a message box saying the version isn't supported (code review 2026-12-03)
- The patch's version is read off its DLL and `Seamless.hlsli` only: its other shaders (`Lighting.hlsl` and the rest) left from another release by a lost file conflict go unnoticed; they fail to compile (doorways dark) or read the data as their release did (code review 2026-12-03)

## Users' reports not reproduced

- A user's 0.12.2 (Bottled Shaders 2.0.11): in third person the player falls out of the world after a crossing, first person fine. Wanted: their log of a fall, which door, a run without their third-person mods (`issues/third-person-fall.md`)
- A user's 0.11.2: Dragonsreach's hall through the doorway turns to sky and black pieces after ~1.5 s, gone with DynDOLOD disabled. Wanted: `DynDOLOD.esp`, load order, a run without `DynDOLOD.DLL`, whether other doors do it (`issues/dragonsreach-dyndolod.md`)
- A user's 0.11.1: conversations indoors never end and their scripts don't run (Keep It Clean, Immersive Wenches, Winterhold Bathhouse). The attach event now sent to scripts on walking in is a guess at the cause, not confirmed (`issues/conversations-never-end.md`)

## Built or read off, not run

- Rooms read ahead: the longer buffer (`GrowBuffer`) and the frame's jobs not waiting for a room being read (`HangHook`, `FinishHook`) run on AE 1.7.104 only; the other versions' call sites checked in their dumped images
- Enemies through doorways (`Sight`, `Ranged`, the beam's pick): on SE 1.5.97, AE 1.6.353 and 1.6.1170 hook sites and entries read off (`sepair.py`), of which run: a bandit through Pinewatch's door both ways on 1.6.1170; the beam's pick is hooked by its vtable slot 0xB7, taken as the same there
- Followers through doorways, and the street's people walking on while the player is indoors (`Havok::Active`): run on AE 1.7.104, 1.6.1170 and SE 1.5.97; 1.6.353 read off
- NPCs spread over a doorway's width (`DoorLanes`, `TakeAlongHook`): run on AE 1.7.104 only (Whiterun's gate, house doors, Fort Greymoor); on the other versions the entry, the call site and the request's handle read off. The navmesh is read on the main thread while path jobs may read it too
- `ShotTravel`: on SE 1.5.97, AE 1.6.1170 and 1.6.353 the hooked entry's bytes and the called functions read off the dumped images
- `ItemTravel`'s engine calls (IDs 40555, 19411, 60849 and their SE ids) were run on AE 1.7.104 only
- Enemies searching and moving at a doorway (`SearchHook`, `SearchedHook`, `CoverHook`, `ArmsLength`'s ranges, the followers' `MoveTo_Impl`, `GoalSpaceHook`, `KeepArea`'s area): run on AE 1.7.104 only, the other versions' entries and offsets read off
- The patch version check was run in game only with matching versions (Bottled Shaders: backend chosen, log names version 1); the refused patch (message box, menu line, backend None) and the 1.9.1 and 2.0 cache digest (`ShaderSourcesDigest`) are built, not run
- The quieted attach and detach events of `Prewarm` (`QuietAttachEventHook`) were run on AE 1.7.104 only; SE 1.5.97's sites (IDs 18701 + 0x3B7, 18702 + 0x84) are read off, not run. The activation sent on walking through a door an NPC opened was not run (same path as a door that stands open, which was)
- The street's Sky Sync sunlight seen from inside (`SeamlessPortal_StreetSunlight`, `SeamlessPortal_StreetSunlightScaled`) was checked in game on Open Shaders and on Bottled Shaders with Physical Sky (the Bannered Mare with Helios, dusk); the Community Shaders 1.9.1 and 2.0 ports are built, not run
- Community Shaders 2.1.5 patch: run in game on AE 1.7.104 at the Bannered Mare, Belethor's, Honningbrew Meadery, the Sleeping Giant Inn and Whiterun's gate, with the core download only (no Skylighting, Physical Sky, Screen Space GI, Exponential Height Fog). Not run: those add-ons, a light the player carries, other game versions
- Bottled Shaders 2.0.19 patch: built, not run in game; its base (`91f41a1ce`) found by upload time and changelog, not compared with the release's archive (COMMUNITY-SHADERS-PATCH.md). To check with it in game, read off its code:
  - Radiance Cascades builds the voxels of an interior in the frame the player is first in it (`InteriorVoxels::Build`, every reference of the cell): a hitch at a seamless walk in, hidden by a loading screen otherwise
  - Its scene settings for interiors (new since 2.0.7, in its default presets: Histogram Auto Exposure's range, bloom and lens flare thresholds, IBL, height fog) switch in one frame when the player's cell turns interior or exterior: a step in the picture at the crossing
  - The street merged into an interior and the rooms merged into the street get no Radiance Cascades light or occlusion (they keep their own ambient); the player's space near the doorway gets the street's light through it only from the screen, its voxels don't hold the street

## Other

- Transition physics setup (guess) failing
- A door the player used that isn't open 5 s later (its far side not shown in time) takes the engine's trip with a loading screen: a timer, not a cause (`UpdatePlayerUses`)
