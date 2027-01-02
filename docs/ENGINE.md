# Engine facts

Skyrim AE 1.7.104, IDs from the Address Library; where SE 1.5.97, AE 1.6.1170 and AE 1.6.353 differ is at
the end. These were expensive to find. Add new ones in the same change that needed them.

## Cells and spaces

- **One current space.** The engine runs either one interior (`TES::interiorCell`) or one exterior
  grid (`TES::gridCells` plus LOD). Rendering, lighting, AI, Havok stepping, sky and weather all
  follow it. Everything here is about keeping a second space alive beside it.
- **Leaving a cell** detaches it, and its actors leave high process. Its references stay in
  memory.
  - The first probe (Dragonsreach → street → Bannered Mare) saw cells drop to `DataLoaded` with
    their 3D freed.
  - Interiors in the interior buffer have since been seen keeping their 3D (state Unattached,
    3D yes), and an attach then has nothing to build.
- **Preloading** of the interiors behind nearby doors is in the engine but off:
  `bPreloadLinkedInteriors:General` (ID 360510) is 0 by default (console `PreloadLinkedInteriors`,
  ID 23183). On, the player's update (ID 40447 + 0xF79 -> 40847 -> 40845) queues the nearest
  `uInterior Cell Buffer` interiors (ID 13378 -> 18540) and unloads the others' (ID 13370).
  - The cell loader (`*ID 400899`, SE 514741: a `BSReadWriteLock`, then a `BSTHashMap` FormID ->
    task at +8; it also reads exterior cells ahead, ID 18541). ID 18540 (SE 18149; loader, cell,
    true) moves a cell already in the interior buffer to its front, or queues a `CellLoaderTask`
    for the IO thread: ID 18527 loads the references (19111), builds the loaded data (18978) and
    queues every reference's 3D; ID 18529 finishes on the main thread, takes the map entry out
    and puts the cell at the buffer's front, unloading the one pushed off its end. The cell ends
    Unattached with 3D, its actors with 3D and not in high process.
  - The task gone from the map is not the room read: its references' 3D comes after
    (`queuedRefCount`), up to ~3 s on (Dragonsreach), and an attach in between finds the load
    queues still empty. Attached then, the hall was merged with a tenth of its objects and no
    walls; `Preload::Reading` covers both. Attached in between and given the wait of a room
    loading now (`RemoteCell::Attach`'s `preloaded`, by `queuedRefCount` before the attach), the
    hall was ready 2 s after its 3D was in and merged whole.
  - The task holds the cell's lock (`spinLock`) while it queues its references' 3D (ID 523534 ->
    19232 -> 13057), and ID 13057 off the main thread (or on it behind a menu) hands each on there
    and then (ID 75738); on the main thread they are put aside and passed on a few a frame (ID 13064).
    Handing on files the request into a sorted list by walking it from the front (ID 75676):
    Dragonsreach's 2,500 references take 100-150 ms, the lock held. Two jobs of the frame waited for
    it, the main thread for them (ID 35409), one frame of ~150 ms: hanging queued 3D (ID 36592 ->
    19416 -> 19414) and finishing what was read (ID 36565 -> 75705). They leave the room out until it
    is free (`HangHook`, `FinishHook` in `Preload.cpp`). An NPC's load evaluates its effects' conditions (ID 34092), and
    `IsCombatTarget` takes the read lock of the subject's fight group (ID 44706, +0x160).
  - A grid shift or change of space (ID 13288 + 0x6DD) finishes the tasks done (18545), cancels
    those not begun (18543) and waits for the running ones (18544).
  - **Its lights go live:** a reference's light is made when its 3D loads, into the world's light
    scene, attached or not. Two rooms read ahead put 11 lights and 6 shadow lights at interior
    coordinates into Whiterun's scene. `Preload::BeforeView` takes them out (`LightScene::Drop`).
  - `Portal/Preload` queues the rooms itself (`[Portals] bPreloadRooms`), one at a time, and
    leaves the engine's setting alone. A room read ahead attaches in 2-3 ms instead of 2.5 s
    (Belethor's, first time), the frames meanwhile up to 21 ms from 12. Console `pcb` empties
    the buffer; they are read again.
  - An interior attached unread has all of its references queued when the attach returns
    (`queuedRefCount`, `criticalQueuedRefCount`), and the count only falls from there, but for one or
    two asked for again at the very end: seen filled, then empty for 0.1 s, it is loaded
    (`RemoteCell::Update`; Belethor's after 0.3 s, Dragonsreach after 1.4 to 2.4 s by the frame rate).
    Before, any space attached unread had to stay quiet for 1.5 s, as a street still has to.
- **Interior → exterior:** the linked door is a persistent reference with no parent cell until
  the exterior loads, so its cell has to be resolved and loaded by us.
- **Attaching a cell that isn't current** (reversed from `TES::SetCurrentCell`):
  - ID 19111 (cell) loads its temporary references.
  - ID 18976 (cell, node) attaches it under any parent node; `SetCurrentCell` passes
    `TES::objRoot`. The cell gets its own `bhkWorld`.
  - ID 19063 (cell, true) finishes: state Attached, actors in high process with 3D. Its gate
    (ID 13308) only checks the cell's state, not whether the cell is current.
  - The attach also installs the cell's room graph in the world light scene
    (`ShadowSceneNode::SetPortalGraph`, slot 0): put the world's back, or the main view culls
    with the other cell's rooms (actors vanish, crashes).
  - **The maps an outdoor cell's rooms are filed in** (`TESWorldSpace` + 0x138, reference to room, and
    + 0x140, room to reference; IDs 19171 and 19172) are made with the worldspace's portal graph by ID
    20514 (worldspace), which does nothing when there is a graph. `TES::SetWorldSpace` calls it before
    anything else. The attach itself does only as its last step (ID 18978 + 0xD36), after the rooms (+
    0xB3E: ID 19191 -> 19437 -> 19486): the first cell attached of a worldspace not entered since the
    start crashed there if it had a room marker. `RemoteCell::AttachOne` calls ID 20514 first. ID 20515
    lets the graph go but not the maps: once entered, no crash.
    - Making the graph also puts the worldspace's multibound and portal-shared nodes (+ 0x148, + 0x150)
      into slots 8 and 9 of the world scene node, over those of the worldspace the player is in. ID 20516
      puts a worldspace's back (from 13317, walking out, and 13426).
  - **Large references** are filed under their worldspace's sky cell (ID 20543, a runtime cell
    `FF000xxx 'Wilderness'`). Two places take the worldspace from `TES::worldSpace` instead of the
    cell's: null indoors, the player's in another worldspace. The loading screen waits for what is
    queued outside; a walk in doesn't, and what finished after it crashed (a user's game, twice at
    Embershard Mine):
    - Attach and detach (ID 18976 + 0xF5, ID 19130 + 0x567) call ID 18223 (worldspace + 0x250,
      cell, attached). A large reference of the cell whose 3D is still with the model loader is
      counted in or out of the cell's queued references (IDs 19159, 19160) if it stands in the
      cell, looked up in TES's worldspace (+ 0x339): ID 13641 + 0x2B. `LargeRefCellHook`.
    - A cell read from the files (ID 18224, from IDs 19111, 13427, 20460) files its loaded large
      references at once and hands the rest to a `QueuedPromoteLargeReferencesTask`, whose finish
      (ID 18269, a job thread, vtable slot 6) files them under TES's worldspace's sky cell (+ 0x44):
      ID 18263 on a null cell. `InstallLargeRefTaskFix` patches it to read the cell's (r13).
    - The other readers of `TES` among IDs 18223-18269 take the grid's centre (+0xB0) or check
      the worldspace for null; so do the reference loader's finish (ID 13023) and ID 19801.
    - Read with their cell. The worldspace's data (+0x250) also notes which cells round the player (11
      by 11) are "active" (+0xD0): ID 18236 (data, x, y) adds one (only near the grid's centre), ID
      18237 lets go of one, ID 18233 of all (every change of worldspace), ID 18235 of those out of
      range. Let go, those filed under the sky cell are *deleted*; those in ordinary cells stay.
      Their cells can stay in memory, and attached behind a gate then, they lack them (Riften's outer
      gatehouse after a trip with a loading screen): `ReadDeletedLargeRefs`, with ID 15360 ({ref,
      owner form, place}, result; SE 15187), what the loader task reads one with. ID 18224 doesn't
      help: it returns at once while large references are on.
  - **All five city worldspaces share Tamriel's sky cell** (their own `skyCell` is null). In its 3D hang
    the clouds and mountains shown from every worldspace (807) and the active worldspace's large
    references outside attached cells, near ones too. ID 19079 (+0x10F) hands those of a worldspace left
    back to their own cells (ID 20542), or lets go of their 3D.
  - **Cells missing from the files** (Riften's northern row): `LoadCell` searches every file each time
    (~0.5 ms); the grid makes them up on arrival (from ID 13427; SE 13276: 13620, 20087, 18641, 18474).
- **What is being read is noted in two globals**, the cell (ID 400461) and the worldspace (ID 400462);
  the loader thread and the main thread use the same. `LoadCell` writes the worldspace before it stops
  the loader (ID 411121; stop ID 75712, go on ID 75713, both count): `LoaderStopped`.
- **Two locks in opposite order:** ID 18906 (cell, loaded) counts loaded doors that lead into a cell
  under one global lock, then takes that cell's `spinLock`; a cell's unload (ID 19056) holds its own
  `spinLock` while its doors are counted off. A cell read ahead while its neighbour is dropped can
  hang the game (`DoorsIntoCellHook`).
- **Fading in** goes by the `BSFadeNode` at a reference's 3D root (`currentFade`, ID 19384 takes
  the 3D), and only in the cells the player is in: a remote cell's freshly loaded references stay
  at 0 unless shown by hand (`ShowFadedIn`, the topmost fade nodes only). Fade nodes inside
  another one (a model in a model: 23 in Whiterun's nine market cells) stood at 1 untouched.
- **Detaching:** take the cell's 3D off our root first, then call ID 19130 (cell, true).
  Detached with the 3D still under our root, it took `objRoot`'s first child instead, the
  temporary node manager (`TES+0x98`). The game then crashed in its update (`NiAVObject::Update`
  from ID 13292).
  - About 1.2 ms a cell of Whiterun: a gate's 25 at once were a frame of 48 ms, so outdoor cells the
    player isn't among go one a frame (`RemoteCell::DetachLeaving`), hung in no scene until then. All
    that are left go at once before outdoor cells are attached and before the engine takes over (a
    trip of its own, a load, a crossing).
- **A trip with the loading screen into a cell we hold attached** (Fort Greymoor's trapdoor into
  the prison merged behind another door): the engine makes it the player's cell as it is. Detached
  after that (released on arrival), the frame never ended: the current interior's update (ID
  18889, only for a cell in state Attached) signals frame event 13 (ID 69514), and a job of the
  frame (ID 39068) waits for it (ID 69516) while Main::Update waits for the jobs (ID 35409).
  Release before the trip: a door use (`BeforeEngineTrip`), and every trip of the engine's own
  that leaves the player's space, at its calls of ID 40438 (`Travel.cpp`, `ReleaseBeforeEngineTrip`).
  - Events: ID 69514 signals, ID 69516 (list, event) waits; tables at ID 403108. List 1's 5 to 9 are
    signalled by the main thread while it draws the world (5 by the sun's cull, ID 107132 + 0x144).
  - ID 36555 leaves the world out when the player has no parent cell or no 3D. Event 5 then never
    comes, a job (ID 39059) waits for it for good and the game hangs in ID 35409 with every other
    worker idle. A hang there means: the player was put into a cell that isn't loaded.
- **Interior buffer** (`TES+0xC8`): detaching puts a cell at its front, and the one falling off
  the end is unloaded by ID 13721. ID 13721 has about 25 callers, and a cell we still hold must
  not go through any of them: hooked at its entry (`RemoteCell::InstallGridHook`). A held cell
  unloaded the same way crashed in ID 13292.
  - Its size is `uInterior Cell Buffer` (ID 358814), read anew by everything that goes through the
    buffer. The array is made once, in `TES`'s constructor (ID 13279 + 0x51B, at least 1), from the
    game's allocator: made longer later, array and setting together, on the main thread
    (`Preload::GrowBuffer`), nothing else has to know. Entering an interior puts it at the front
    (`TES::SetCurrentCell` + 0x778), so the engine never pushes out the player's own. Our detach
    of a room let go of while the player stays can: at size 1, the next frame crashed (the sky
    update, or the player's animation graph, whose Havok world at `BShkbAnimationGraph` + 0x238
    was the unloaded cell's). Kept loaded too while we detach (`KeepHeld`). `get_state` shows
    `player.havok`: the cell's world and each graph's, which must match.
- **Persistent references** (a town's houses, porches, paving) belong to the worldspace's
  persistent cell. The grid hangs their 3D under the cell they stand in, and takes it off some
  frames after the player goes inside.
  - Loaded at game start, the save has them with 3D.
  - Loaded indoors after the player was outdoors in the same session, those around the door
    have no 3D, so there is no collision under the door either. `RemoteCell::PersistentIn` queues
    them, but not doors. Launched with a save in Tamriel, so do WhiterunWorld's (137 at its gate).
  - **Queuing a reference's 3D** as `TESObjectREFR::Enable` (ID 19800) does: ID 13057 (`*ID 400332`
    the model loader, ref, priority ID 13321 (TES, its cell, 0), false); read on the loader
    threads, set on the main thread. It counts the reference in its cell's
    `loadedData->queuedRefCount` (ID 19151): a cell without loaded data (a reference still filed
    under the persistent cell) crashed there. Both ends of the task (`QueuedReference` vtable
    slot 12, ID 13022, which sets the 3D, and slot 20 → ID 13023) count it off again (ID 19152),
    with 3D or without, so a reference whose model doesn't load doesn't hold the cell's count up.
    `Load3D(true)` is not a request to queue: it is what the loader threads call, and parks the
    3D in thread-local storage. `Load3D(false)` on the main thread: ~6 ms each from disk.
  - 3D loaded while its cell isn't attached (`Load3D`, also `Set3D` again) hangs nowhere, and the
    engine's later attach of the cell leaves it so: it hangs only the 3D it loads itself. ID 19165
    (cell, ref, true, false) hangs one reference's 3D into its cell, as the cell attach does for
    each (ID 18976 → ID 19187); the cell must have its 3D. Also after the engine's own trip with
    its loading screen: a street let go just before it came back without them (Riften's canal
    walk outside Beggar's Row, the player in the canal).
  - ID 19165 reads the cell's portal graph (ID 19167: the cell's own, else its worldspace's, ID
    20513 = `TESWorldSpace::portalGraph`). Loading a save clears the worldspace's graph, then
    moves the save's actors into their cells (ID 19799), hanging the 3D of any that has 3D into a
    cell ID 13308 (TES, cell, false) counts as loaded: kBuilding3D to kAttached. An elk with 3D in
    an unattached Tamriel cell crashed that (`RemoteCell::UnloadDetachedExteriors`).
    Only cells neither in the grid nor in the exterior buffer: those the load unloads itself, and
    unloaded beforehand they came back without their land's collision, until the game was quit.
  - Walking out once, Markarth's ground statics (`MrkDocksideLand01`, temporary references of
    MarkarthMines) became persistent references of a runtime cell `FF000A96 'Wilderness'`, whose 3D
    hangs under `TES::objRoot` outdoors: the worldspace's sky cell, where large references are
    filed (see Attaching).
  - WhiterunWorld has such a runtime cell too (`FF000A96`, its node at cell 0,0 under `objRoot`):
    Dragonsreach's entrance (00056ABF), its bridge and the walls round it are filed under it. It
    counts as attached only some frames after the player arrives outdoors. ID 19165 hangs a
    reference into it, and that survives loading a save.
  - A persistent reference with 3D that hangs nowhere stays so: no attach and no load of a save
    hangs or reloads it (the engine sees it has 3D). Bridge `scene_check` lists them ("hangs
    nowhere"); `re_call 19165 [{cell}, {ref}, {bool: true}, {bool: false}]` puts one back.
- **Land meshes** are built only when a cell is loaded into the engine's own grid (IDs 13285 and
  13427 call it right after 19063). A remote cell needs it called itself (`RemoteCell::AttachOne`),
  ~1 ms a land; it can come frames after the attach.
  - Its collision goes into the cell's Havok world by ID 18996 (SE 18537), called at the attach: a
    land built later needs it called too, or people fall through.
  - `TESObjectLAND::LoadVertices` (ID 18747) reads the heights but makes neither meshes nor collision
    while a loading screen is up (the flag ID 400336, cleared by ID 13363 as its last step). The step
    that makes them (ID 18750, SE 18334) doesn't ask; `BuildLand` calls it itself then.
  - Its material takes `kNoLODLandBlend` (property bit 46; ID 18791) from the worldspace the player
    is in: built while indoors the land came out black outside.
- **`TESWorldSpace::LoadCell`** reads a cell that isn't in memory from the plugin files on the
  calling thread (ID 20456 `TESFile::SeekCell`, the land's record decompressed): 3-6 ms for a
  Tamriel cell outside Whiterun's gate; a cell in memory is only looked up. `RemoteCell::Read`
  spreads it over the frames before an attach.
- **A cell read from the files and never attached** (`LoadCell`, with or without ID 19111's
  temporary references) crashed the AI update (ID 36031 under 35600 -> 35567), also after
  loading a game. Attached and detached again (IDs 18976, 19063, 19130) it stays kUnattached like
  a cell walked past.
- **What the save has on a cell's references is applied at the next attach, not at the read.** Reading
  (ID 18882, under `LoadCell` and 19111) queues it in `BGSSaveLoadGame` + 0x318 (count + 0x328; entries
  of 0x28 bytes, the form's pointer at + 0x10, not counted as a reference). ID 35567 applies the whole
  list, whichever cells it is for: from 18978 at an attach, from 13430 once the grid is attached, at the
  end of loading a game.
  - The engine reads and attaches in one frame. In a list left over frames, a reference the save has as
    deleted is freed by the garbage collector (ID 36480, on the AI jobs' threads; it skips one with
    more than 2 references) and the attach crashes (35567 + 0x111): `RemoteCell::CellAt` holds them.
  - ID 35567 called right after the read, the cell not attached: the game hung in the same frame (1 of
    1). An actor's animation request (callback ID 40071) was left with the lock of process data already
    freed; the AI job waits for that lock (ID 63997), the main thread for the job (36555 + 0x348).
- **A reference's 3D is a copy of a loaded one of the same model, as it is at that moment.** A
  shape hidden with `SetAppCulled` in the first instance of a model (loading a save inside The
  Drunken Huntsman: its own two doors) comes hidden in every instance loaded after (every Whiterun
  dragon door of the street attached next: leaves, handles and backing), through
  `NiObject::CreateClone` (vfunc 0x17). A collision layer too: `bhkRigidBody`'s CreateClone (ID
  78068) builds the copy's Havok body from the original's cinfo (Warmaiden's inside door came
  non-collidable, layer 15, while the inn's door was held walkable). The collision object's flags
  too: Warmaiden's inner doors, loaded while the inn's (same model) were stilled for its merge
  (`kActive` and `kSyncOnUpdate` off), came stilled, their bodies left where the inn's doors stand,
  and couldn't be used. A leaf's turn and a shape drawn two-sided would come the same way (not
  seen). What the portals change in a door's 3D goes
  through `Portal::Pristine`, which makes copies as before the change.
  - `TESObjectREFR::Load3D` (vfunc 0x6A, ID 19727) gets the copy from the base object's `Clone3D(ref)`
    (vfunc 0x4A; `TESObjectDOOR`'s own is ID 17934), mostly on a loading thread. Hooked there, a
    door's 3D is seen by nobody yet. The main thread hangs it into the scene later (`Set3D`, vfunc
    0x6C, from ID 13022); `Load3D(false)` sets it without that call.
  - The copies share one mesh (`BSGraphics::TriShape`, `rendererData`), counted by its `refCount`:
    ID 70648 (`BSTriShape`'s `CreateClone`) counts one more, a shape let go one less, and the last
    frees the buffers and the mesh's copy in memory. A shape given a mesh of its own (`MirroredMesh`) must
    get the shared one back before the engine lets go of it.
  - A vertex: position as three floats, then the bitangent's x as a fourth; normal and tangent four
    bytes each (0..255 for -1..1), the fourth of them the bitangent's y and z.

## Doors

- **A door's teleport marker isn't always square to the door.** Solitude's gate, city side:
  48° off for one of the two load-door pairs standing there (00101D9D/00101D9E), 1.4° for the
  other (00037F1B/0001C386). Markarth's Smelter Overseer's House, street side: 17°. Whiterun's
  shops: 4-11°. Most doors: under 1°. The doorway mapping takes each door's facing from its panel
  and only the side from the marker (`Doors::Compute`).
- **A load door's object bounds (OBND) are not its panel.** Its mesh also carries a box behind the
  panel that hides the void behind a shut door (`DoorToBlack*` shapes; textured as wood beams in a
  PBR replacer), handles, sometimes a frame or a piece of wall. The Nordic barrows' small load door
  (`NorDoorSmLoad01`, `Object03:3`) has it as an unlit effect-shader box whose walls start 12 units
  in front of the panel and reach 25 behind; the fork masks only Lighting and Utility shapes, so a
  merged room's box is drawn on the street's side of the doorway. Whiterun's `WRShackDoor01` is 51
  units deep in its bounds for an 8 unit panel, Belethor's dragon door 39 for 7. The two doors of
  a pair carry the box on opposite sides, so a mapping centred on the bounds put doorways 20-30
  units off (hand-made "further in" corrections of about -20 were making up for it). The panel is
  measured from the mesh (`Doors::Measure`): the leaves are the targets of the root's
  `NiMultiTargetTransformController`; vertices come from `BSGraphics::TriShape::rawVertexData` /
  `rawIndexData` (kept in memory for these meshes; position first, 4 floats, stride
  `(vertexDesc & 0xF) * 4`); along the thin axis the faces are the outermost 1-unit slices
  holding at least a quarter of the most surface facing that way, so handles hardly count.
- **A door's model isn't always upright.** Castle Dour's doors (`SDoorJail02Load.nif`, 00025199
  and 000223B2) are modelled lying down, y up; their references are turned 90° about x to stand
  them up. The door code works in the model turned so its z is up (`Upright` in `DoorPair.cpp`).
  Bridge `ref_3d` prints each node's local rotation.
- **Doors lying in a floor or ceiling** (trapdoors, hatches, floor grates, Dwemer lift platforms)
  are load doors like any other: the College of Winterhold's yard trapdoor (0002BCE6) into the
  Midden. Their base object's bounds tell them (the extent along the axis the reference's angles
  turn upwards under half the narrower one across; `Doors::IsClimbed`), loaded or not:
  `WinterholdTrapdoor01` 96 x 96 x 33, `ShipTrapdoor01` modelled standing and laid down. The
  ladders below them (`TrapdoorLadder01`, 114 x 118 x 397) are load doors too, told by being narrow
  and over three times as tall: not every ladder has a flat hatch above it (Septimus Signus's
  outpost 000E8E46, a sewer hole tilted by 58 degrees; Fort Greenwall's well 000529DE).
- **A reference's rotation from its angles** is CommonLib's `NiMatrix3(angles)`
  (`SetEulerAnglesXYZ`, = Rx(-x) Ry(-y) Rz(-z)), checked against the 3D's on Ilinalta's Deep's
  tilted trapdoor (00015E11, -30.7, -66.1, 308.4), which `EulerAnglesToAxesZXY` stood upright.
- **A panel's lower edge is not the floor.** Doors are sunk into their floor or stand on a sill, each of
  a pair its own way: Cracked Tusk Keep's floor lies 68 units below the panel's middle inside, 118
  outside. Pairs at different scales differ too (Shroud Hearth Barrow, 1.5 and 1.0: 51 units). Where
  the other door lets people out (`ExtraTeleport`) is only near the floor: mostly within ~10 units,
  far off by a stair or a ramp.
- **A door's mesh can hold the wall around its panel.** Riften's `RiftenRWDoorLoad01` (base
  0006F267, e.g. Elgrim's Elixirs) carries the stone frame filling the room's arch, wider than the
  panel; the room's own wall has an arch-shaped hole. Hiding a door means hiding its leaves (the
  animated nodes), not its whole 3D: hidden whole, the doorway was a hole into the void.
- **What closes a doorway** (a panel behind the door hiding the void: Belethor's, from a mod; the
  cap inside Solitude's Hall of the Dead's arch, `SMdDEntSol01.nif`) can be one shape with the
  frame and reveals round it, so culling shapes takes the frame too. Nothing culls them: beyond the
  door plane and seen through the doorway, the doorway mask already leaves them out per pixel.
- **The doorway mask's plane** lies `Render::Doorway::kMargin` (5 units) beyond the door's
  middle, so the two spaces' frames don't z-fight. A panel shut on the plane is drawn by
  neither space: the world's shut door was cut away (the sky showed). Shut, the mask is sent from
  behind the panel (`UpdateMerged`); open, the player's door is drawn unmasked.
- **City gates are animated doors.** Their meshes have two leaves turned by a
  `NiMultiTargetTransformController`, like a house door: Whiterun's `WRDoorMainGate01.nif`
  (`FrontGateDoor06`/`08`), Riften's `RTMainGate01.nif` (`DoorL`/`DoorR`), Solitude's
  `SGateDoor.nif` (`SGateDoorLeft`/`Right`).
- **Behind a city gate the player's own worldspace has a stand-in** for the other side, seen
  through the gateway once the gate is gone: Tamriel holds simple copies of Whiterun's and
  Riften's houses behind their gates, and Whiterun's worldspace its land beyond. Solitude's
  gatehouse is walled up behind its gate on both sides (`SMainGate.nif` in Tamriel).
- **A door's swing is its NIF's `Open` and `Close` sequences** (on the 3D root's
  `NiControllerManager`). An interpolator can be sampled at any key time with
  `NiInterpolator::Update1` into an `NiQuatTransform` (translate, quaternion, scale; CommonLib
  only declares it). Whiterun's house doors: 0.6 s each; `Open` stands still for the first
  0.15 s, then eases in and out; `Close` eases in and out. Portal doors replay them
  (`Doors::SwingAmount`), turned by the pair's own angle and towards the side they open into.
  - A door doesn't always load shut: its leaves can stand at the start of `Close`, which is the end of
    `Open` (only 2-9 degrees for a load door), and stay there. Seen on SE at Whiterun's gate and
    Understone Keep's doors, on coming back to them. The shut pose is `Open`'s at its first key
    (`ShutLocal`): the 15 or so models looked at stand exactly there when shut.
- **A door's open and close sounds** are its base form's `TESObjectDOOR::openSound` and
  `closeSound`; `BSAudioManager::GetSoundHandle`, then `SetPosition`/`SetObjectToFollow`, `Play`.
  An NPC using a load door gets its open sound from `TESObjectDOOR::Activate` (ID 17922, vfunc
  0x37, on the AI's thread) at +0x491 (SE 17521 +0x47F), whether the door was reached for or
  walked through: no handle there and `SetPosition`/`Play` do nothing.
- **A door's prompt:** `TESObjectDOOR::GetActivateText` (vfunc 0x4C, ID 17923) gets the door
  reference as its second argument (CommonLib calls it the activator). It writes
  `"<verb>\n<name>"`, with `"\n<lock word><level>"` after it for a locked door; the name is the
  destination's for a load door, the reference's display name for any other. The HUD asks again
  only when the crosshair update (ID 40620) sees the target change and sets
  `playerFlags.shouldUpdateCrosshair`; setting that flag yourself makes it ask the next frame.
- **A use of a reference** is `TESObjectREFR::ActivateRef` (ID 19796). With an activator and not
  default-only, it first sends `TESActivateEvent` (`OnActivate`; ScriptEventSourceHolder ID 14298,
  its source + 0x58, SendEvent ID 20038, at + 0x3B4..+ 0x434), then activates the reference's
  activate children (ID 20264), then the base object's Activate (vfunc 0x37, + 0x6BA); after a
  use that did something, a notice (ID 20053 -> 20037, its source global ID 401082) and
  `Actor::DispelAlteredStates` on the activator. So a use of a door the plugin opens instead has
  told scripts already. An actor's use is handed to its action (ExtraAction, type 0xD, IDs
  11996/11998/12000; ID 37864, two phases, done flag global ID 401093), which calls Activate
  again later: not a way to send only the event.
- **`BlockActivation`** (Papyrus native ID 56148: vm, stack, ref, bool) sets `kBlockActivate`
  (ExtraFlags, ID 12042) and a change flag; ActivateRef tests it (ID 12043 (list, 1), + 0x552)
  after the event and skips Activate, except for the player while their process's pending
  target (middleHigh + 0x208, ID 39916) is that reference. `re_call 56148 [{int: 0}, {int: 0},
  {ref}, {bool}]` blocks or unblocks one. ExtraFlags bit 2 is the redirect to an ash pile
  (ExtraAshPileRef 0x85, ID 11776), not a block of the player.
- **A doorway is mapped from both doors' 3D** (`Doors::TryCompute`) until its space is merged;
  merged, from the doors' measurements, kept a few seconds after a door loses its 3D
  (`Doors::ForgetUnloaded`). A pair with either door disabled isn't seamless (`PairDisabled`; ~30
  doors of the test load order have a disabled far one, e.g. Ilinalta's Deep 0003FD0B).
- **Quests swap load doors in place:** two pairs at one position, one enabled by an enable parent, the
  other by its opposite. "Loud and Clear" (TG02, stage 10) swaps the Ragged Flagon's door to the Ratway
  (00016D2E/000A1E20 for 00105CE6/00105CE4, parents 00105CE7, 00105CE5) with the player beside it. The
  old door loses its 3D at once; the new one gets its own a moment later, in the background.
- **Locked doors the player passes anyway:** `TESObjectDOOR::Activate` asks ID 17930 (SE 17529;
  door, actor, bool, bool, Activate passes true, true) whether the actor gets through a locked
  door without key or pick; then it takes them through and leaves both doors locked. For the
  player it is true where the door leads outdoors or into a public interior (cell flag 0x20; the
  lock data ID 17208 builds has the destination cell at +0x28): out of a locked house, not in.
  Measured: Smelter Overseer's House, both doors locked, true for 00016F18 inside, false for
  00016E40 outside. The console's `lock` didn't lock a door (`unlock` works).
- **Automatic load doors** (base door flag 2, `AutoLoadDoor01` 00031897: cave mouths, 307 of the
  2052 load doors in Skyrim.esm and the DLCs): nobody uses them. Loading the door's 3D (ID 17934)
  puts a `BSPlayerDistanceCheckController` on it with the callback ID 17933: with the player
  ~350 units from the 3D it opens `Mist Menu` and `Fader Menu`, the fade's callback activates the
  door for the player, and the arrival closes both menus (no loading screen, 0.5 s).
  - With the activation swallowed the Mist menu stays open: the HUD and every other menu are no
    longer drawn (only the cursor), until a game is loaded.
  - The distance is to the 3D where it stands: the door of a space merged behind a doorway fires
    from the player's side of it.
  - Moved into range (`move_to`) the player isn't sent through; walking in from outside is.
  - Their model is a marker (`AutoLoadMarker01.nif`) whose bounds in the base form are flat, as a
    trapdoor's: nothing about the cave mouth can be read off them (`Doors::IsClimbed`).
  - With `[Portals] bSeamlessCaves` the callback itself is left out for them (the hook on ID 17933,
    `Near`), so the Mist menu never opens; the doorway is measured with rays (`AutoCaveFrame`).
- **A worldspace built like a dungeon** (LabyrinthianWorld04) hangs its references, load doors too, in
  `BSMultiBoundRoom`s under a 'MultiBoundNode Node' directly in the scene, not under a cell's 3D.
  Moved into an interior, such a door's placement comes from `Manager::StreetNodePlacement`.
- **A persistent door can be filed under a cell it doesn't stand in** (Winterhold Restored's mead hall:
  WhiterunWorld's runtime cell `FF000A96`): `FarCell` goes by the coordinates.
- **Shapes in a door's mesh that are never drawn:** `EditorMarker*`, hidden by the engine itself, and
  leftovers without a shader property (`HHDoor02.nif` has a third leaf 3700 units off).
- **The player's head is ~145 units above the feet.** Doors not meant to be walked through can hang
  their lintel lower.

## Crossing: the engine's teleport

- **The teleport's cost** (ID 40438, loading screen and waits skipped): 15-40 ms into an interior,
  25-60 ms out to a street seen before, ~57 ms out of Belethor's the first time after a load
  (170 ms before `RemoteCell::Prewarm`).
- **The teleport runs `TES::Update` (ID 13291) twice** (ID 40744 + 0x72C, ID 40438 + 0x916): the
  cells' animated references and particles a frame on, on the task pool, waited for (2-5 ms). The
  frame's own (ID 39067) comes after it all the same, so a seamless trip leaves both out
  (`AnimateCellsHook`).
- **What the engine queued for deletion goes in the teleport** (`GarbageCollector`, ID 400329): its
  sink deletes the whole queue (ID 36470) on `PositionPlayerEvent` kPost (ID 40438 + 0x895), all at
  once. Otherwise only temporary effects go each frame (ID 36469); the rest waits for the
  next trip or for memory to run short (ID 36093). Through a city gate it is the large
  references of the worldspace left (ID 18237 + 0x2F0), 5 to 22 ms, done a frame later (`DeletionsHook`)
  but before the view back reads them again; through a house's door nothing.
- **A teleport with its loading screen** (`moveto`, `coc`, fast travel, a door taken the engine's
  way) runs inside ID 40438 on the main thread, which waits there for the task pool; the loading
  screen's frames are presented from another thread meanwhile. A lock held through the teleport
  and taken in `Present` hung the game for good (a `moveto` out of the Frozen Hearth).
  - The screen closes at ID 40438 + 0x952, after loading a save at ID 35780 + 0xBF (SE 34870 + 0xB5), both
    calls of ID 13363. What is attached right before and waited for with ID 75708 is complete: the wait also
    finishes on the main thread what the loader has read (ID 75705). `LoadNearestInLoadScreen` does so.
- **The change into an exterior** (ID 13317) sets the grid up around the arrival cell
  (13288 -> 13428 -> 13430) and calls ID 13427 for *every* grid cell: `TESWorldSpace::LoadCell`
  (from the plugin files if not in memory), the attach if the cell isn't in the grid yet, then
  `GetLand()` and `LoadVertices(true, true)` on its land, which reads (ID 18748) and builds
  (ID 18750) a land not loaded yet and leaves a built one alone, then the cell's auto water
  (+0x1C0, `BGSAutoWater::GeneratePlaceableWaterForCell`, once per cell: `autoWaterLoaded`), which
  needs the cell's 3D: for a cell whose attach was skipped it crashed (ID 19736 + 0x22D, Winterhold's
  coast). Each frame every cell in the grid, attached or not, gets a job that reads its references
  (ID 15963 -> 18871 -> 18889 + 0x14A, `loadedData`): a grid cell still loading (kDataLoaded, after
  a walk out soon after loading a game with the load waits skipped) and left unattached crashed it.
  A city worldspace's cells take
  their land from the parent's: `cellLand` is null until `GetLand()` makes it (flags 0x400 with
  the record found, 0x40F once loaded). It also demands the world map's clouds (ID 53142 + 0x272,
  `BSModelDB::Demand` into a global emptied indoors; the path from ID 20495, by default
  `Meshes\Sky\SkyrimWorldMapCloudBank.nif`): ~25 ms from disk.
  - Coming from an interior, it re-uses the grid buffered when the player went in
    (`TES::saveGridX/Y`, +0xE0) only if every grid cell is kUnattached (ID 15951, called at
    13317+0xF4); then it attaches the kUnattached ones and leaves attached ones alone. Otherwise it
    sets the worldspace up anew and sleeps until the task pool's loads are done (ID 75708, 50 ms
    at a time). Street cells handed over still attached failed that check and made the walk out
    slower than detaching them (`GridReadyHook` accepts them).
  - With no grid buffered (the first walk out after loading a game indoors: `saveGridX` is
    0x7FFFFFFF) the grid is set up anew, and ID 13427 attaches every cell that isn't kAttached
    *in its grid slot* (ID 15950), whatever the cell's own state: the slots are empty, so a cell
    attached by us was attached a second time (ID 15962 at +0x13A, the attach event sent for each
    reference again). `GridAttachHook` skips that attach.
    - A cell enters the engine's buffer of loaded exterior cells through ID 13434 (TES, cell):
      called for a cell attached in its slot (13427 + 0xCF) and for each cell the grid attached
      (ID 13430 + 0x346, those in state kAttaching). Loading a save unloads the cells in the
      buffer. An attached cell in a grid slot but not in the buffer stayed attached through the
      load and crashed it (ID 19165, an actor's 3D hung into it, the worldspace's room graph gone).
    - `TES::SetWorldSpace` (ID 13315, run when no worldspace is set) attaches the new
      worldspace's sky cell without looking at its state (+0x1C6), and makes the worldspace's
      room graph if it has none (ID 20514). ID 13288 + 0xCCE attaches the sky cell again unless
      it is kAttached.
    - ID 13430 + 0x364 (ID 18234 on `TESWorldSpace` + 0x250) then moves the worldspace's
      persistent actors into their cells (ID 20541 -> 19411).
    - The attach in a slot is ID 15962 (grid, root, x, y), which calls ID 18976 (cell, root); ID
      13430 then finishes each cell left kAttaching (6): ID 19063 (cell, flag at ID 400336 == 0),
      ID 13434, and an update of the cell's 3D (ID 18978) when its word at + 0x124 is 0. Mods'
      attach sinks (DynDOLOD) make it ~1 ms a cell in Whiterun. The first walk out leaves the
      grid's edge to one cell a frame afterwards (`RemoteCell::AttachDeferredGrid`): ~89 -> ~72 ms.
    - What remains of that frame is mostly the player's cell change sent to every mod
      (ID 19411 + 0x257 -> 40466 -> DynDOLOD, ~16 ms for the nine cells handed over).
  - Coming from an interior it first detaches it (+0x82: ID 19130 (cell, true)), then, the cell
    found in the interior buffer, demotes its actors (ID 19046), or else unloads it (ID 13721).
    With `bPreemptivelyUnloadCells:General` set (off by default) and more than
    `iLargeIntRefCount:General` (1000) references in the interior, it then purges every buffered
    cell and sets the worldspace up anew (+0x392: `PurgeBufferedCells`, `SetWorldSpace`).
- **The change of worldspace** (`TES::SetWorldSpace`, ID 13315; a city gate):
  - + 0x162: ID 18233 on the worldspace left + 0x250 (its large references by cell) calls ID
    18237 (that, x, y) for every cell it has (11 by 11 round Whiterun): each large reference
    standing there lets go of its 3D (ID 12358 -> `Set3D`) and leaves its cell (ID 19032). The
    city's road (`WRMainRoadPlains`) is one: kept cells without it, the player fell through.
  - + 0x22E: ID 15939 runs ID 15955 for each grid cell: ID 19130 (cell, true), then the grid
    slot cleared. Skipping both for the nine cells round the gate (`GateSideDetachHook`,
    `GateSidePersistentHook`) leaves them whole for the view back; their Havok world active flag
    set again as for the street kept on walking in. The other cells stay in the buffer half apart
    and the engine attaches them again on the trip back.
  - Both worldspaces sharing a sky cell, nobody installs the entered one's portal graph in the light
    scene (`SetPortalGraph`, ID 106385: another graph also empties the scene's queues of new geometry and
    lights and takes the old one's rooms off the lights). `InstallHandedGraph` does.
  - **Occlusion planes** (graph +0x10, raw pointers; ID 76127 adds, 76128 takes off) are taken off the
    graph of the reference's *parent cell*: large references under the shared sky cell left theirs in
    the wrong graph, and the next walk out crashed on them (ID 106380 + 0xB6). `Left::LetGo`.
- **The player's grid moves late:** ID 13288 (called by `Main::Update`) moves the centre only once the
  player is 4096 units from the middle of its middle cell, and not while cells load. A teleport centres
  it on the arrival's cell. So walking up to a gate, the grid was a row behind, and trees and fences
  6000-10000 units off changed at the crossing (`GridMoveHook`). A city's gates stand in the same cell
  on both sides, except Solitude's main gate (a column apart): merged, both sides take one common
  middle (`GateCentre`). On arrival outdoors the grid is set up from ID 13317 + 0x3BA (SE 13172 +
  0x30D), not from `Main::Update` (`ArrivalGridHook`).
- **The first-person camera trails the head on a spring** (ID 50724; last position +0x30, velocity
  +0x3C, offset +0x48), ~25 units at a run, dropped when the head jumps: the view leapt forward. AE
  also skips it for 4 frames (+0x84). `Travel` carries it over (`Trail`).
- **The change into an interior** (`TES::SetCurrentCell`, ID 13316), coming from outdoors:
  - It detaches every attached cell of the grid (+0x50E: ID 19130 (cell, false), uGridsToLoad
    squared) and the worldspace's sky cell (+0x58E, (cell, true)): 18 ms and up to 26 ms walking
    into Belethor's. The cells stay loaded (kUnattached); walking out, ID 13317 attaches them
    again, the sky cell too unless it is attached (+0x480).
  - Then it waits for the task pool (+0x6CB, +0x700: ID 75708). Usually nothing is queued: a
    cell's detach cancels its loads (ID 13059). With the grid kept attached the wait was 66 ms.
  - Can be skipped for a seamless walk in (`RemoteCell::keepGridOnEntry`, `GridDetachHook`): the
    street behind the door takes the cells as they are, and hands them back attached on the way
    out. The change still leaves the worldspace's Havok world inactive (`bhkWorld` + 0xC701 = 0,
    + 0xC5F9 before 1.7.99, `Havok::Active`; `portal_status` `havok.remoteActive`): stepped, it moves nothing, and the street's people
    stood still, now and then jumping along their paths. Detached and attached again by
    `RemoteCell::AttachOne` it was active (which call sets it isn't looked up); kept, it is set by
    hand as 18976 + 0xCE sets it.
- **Detaching or attaching a cell tells every mod's sink about each reference** (ID 19188 or
  19187 -> ID 19362, the cell attach/detach event). In the test load order DynDOLOD's sink is
  most of a cell's attach: 10 of 14 profile samples under ID 19362 on a first walk out.
  The calls: ID 19187 + 0x33A and ID 19188 + 0x86 (SE 18701 + 0x3B7, 18702 + 0x84, send 18947;
  AE 1.6.353 and 1.6.1170 as 1.7.104). The event says only the reference and attached or not:
  `OnCellAttach` / `OnCellDetach` on each. No `TESObjectLoadedEvent` with them.
- **A save made with spaces attached behind doors** loads as one made with them let go: the save
  records cells and references, not attach states; after loading, the far side's people aren't in
  high process until attached again. Saved so in a room with the street shown and in a street with
  a room merged, loaded in the session and after a fresh launch: no crash, nothing out of place.
- **Walking out with every grid cell already attached, nothing installs the world scene's room
  graph**: ID 13317 + 0x78 takes the interior's out, and the next engine attach of a cell would
  install the worldspace's (ID 20513, `TESWorldSpace` + 0x130; a cell's own if it has one, ID
  18976 + 0xFE). The first frame's actor cull then read a null graph (a crash; see Light scenes).
  `WorldLightsClearedHook` (+0x34C) installs it, before the street's lights are handed over. Later is
  too late even when an edge cell is attached at the end of the frame (`AttachDeferredGrid`): the
  change of graph dropped all the street's lights again, after the crossing.
- **Where a persistent reference's 3D hangs follows the cells' attach state.** With the street's
  cells detached on going indoors, it ends up in one node of the persistent cell's, off the
  scene. Kept attached, each stays under the cell it hangs in, which isn't always the cell it
  stands in (192 of Whiterun's stood in the nine cells round the Bannered Mare's door and hung
  in cells beyond them).
- **The exterior cell buffer** (`TES::exteriorBuffer`, +0xD0, `uExterior Cell Buffer` slots) lists
  the loaded exterior cells, attached ones first, packed (ID 13368, on a detach, stops at the
  first empty slot). ID 13434 puts a cell at its front and unloads the one pushed off the end.
  ID 13721 doesn't take the cell it unloads out of the buffer or the grid; the engine empties the
  slot itself.
  Only attached and attaching cells (states 6, 7) go to the front, others to slot 25 (grid²). So a
  grid cell left unattached for later is pushed off and unloaded while still in the grid, after a
  few walks out in the same place; the engine's per-frame jobs then read its freed `loadedData`
  (crashes at ID 13408 + 0x514, 18889 + 0x14A, 25946). `KeepHeld` refuses the unload.
- **Unloading an exterior cell frees it** when its last file is a master (`TESFile` + 0x438 bit 0)
  or it was made at runtime (ID 13721 + 0x207 -> ID 20461): out of its worldspace's cell map (ID
  20508) and deleted, read from the files again when wanted. Only a cell last changed by a plugin
  stays in memory: 16 of the 25 round Whiterun's market in the test load order. ('Wilderness' is
  the name of any unnamed exterior cell, not a sign of a runtime one.) Left in the buffer, the next
  load unloaded it again (ID 19130 + 0x891 on freed memory). Left in a grid slot (the street a room
  was walked into from), loading a game in an interior hung for good: `TES::SetCurrentCell` +
  0x347 takes the grass off every cell round the grid's centre (ID 15375 on `BGSGrassManager`), a
  slot's cell before the cell map's, and spun on the freed cell's `grassCreateLock` (+0x30).
- **Two worldspaces can share a sky cell** (Windhelm's and Solitude's). Changing between them,
  `TES::SetWorldSpace` (ID 13315 + 0x1EB) gives it the new worldspace's room graph (ID 19168)
  without looking whether it is loaded: unloaded before, a crash.
- **What the engine's attach of the cell walked into does beyond attaching** (`TES::SetCurrentCell`
  + 0x66B: ID 18976; + 0x6AA: ID 19063), for a cell that is attached already: hangs its 3D under
  `TES::objRoot`; for an interior sets its Havok world's active flag (18976 + 0xCE: `bhkWorld` +
  0xC701 = tcl is off, the byte at ID 400334); installs its room graph in the world scene (+0x140, not for
  a cell with form flag 0x2000). The rest is per reference (ID 19187, 19280: 3D queued, events to
  every mod's sink) and the cell's state. Both calls skipped for a room handed over attached
  (`RoomAttachHook`), the three things done by hand. Papyrus is `SkyrimVM`, a sink of its own
  for each event: its `ProcessEvent` can be called alone, the other mods' sinks left out
  (`TellScriptsOfArrival`, ~1.5 us a reference; EVENTS.md).
- **Walking out, the interior's detach and its actors' demotion are two calls** (ID 13317 + 0x82:
  ID 19130 (cell, true); + 0x1F3: ID 19046 (cell, true, false), when the cell is in the interior
  buffer, which the cell the player is in always is). Both skipped (`InteriorDetachHook`), the cell
  goes on as a cell attached behind a door.
- **A detached interior loses its references' 3D after a while**, its cell node staying (3D=yes):
  Arcadia's Cauldron, let go on walking into Belethor's and attached again 20 s later, took 4.7 s
  to load. Belethor's, detached by the teleport and attached again in the same frame, was whole.
- **Both changes of space end by waiting for the pathing thread** (ID 13317 + 0x781, on SE a jump
  at + 0x5FF; `TES::SetCurrentCell` + 0x7E5: ID 30451 on ID 400442, sleeping until every queued
  request is done, ID 91402). Walking out into Whiterun's market it was nothing or 45-180 ms, four
  trips in eight. Skipped for a seamless trip (`PathingWaitHook`).
- **Every change of the player's space** goes through `TES::SetCurrentCell` (ID 13316) or ID 13317.
  Their callers: the teleport (ID 40744 + 0x14E / + 0x16E, after `TES::SetWorldSpace` at + 0x15F),
  IDs 36641, 36642, 36549 (not on SE) and 35652. The player's cell event (the manager's cell sink,
  which lets go of what is held) came before them on a console `moveto` out of a room, after them
  when sent to jail from the street.
- **The player's trips go through ID 40438**, which returns at once unless `queuedTargetLoc.isValid`.
  `MoveTo` (ID 56626), doors (ID 17924), the map's fast travel (ID 53102) and others only queue the
  trip (ID 40442) for Main::Update (+0x6E). `PlayerCharacter::CenterOnCell_Impl` (ID 40437: `coc`,
  `cow`) queues it and calls ID 40438 itself (+0x270; SE, 1.6.353, 1.6.1170 +0x26A). Its other
  callers: ID 36549 (once at launch, before ID 36544's main loop starts) and ID 36642 (no code
  refers to it). Loading a save is ID 35652, which calls ID 40744 itself. ID 40438 goes by the queued worldspace if there is one,
  else the interior, or a fast-travel marker's place (+0x2EA). Within the same worldspace, up to 4096
  units away it only places the player; farther, there is a loading screen and `TES::worldSpace` is
  null while it comes up, with frames still drawn. Every trip ends in ID 40744, which
  calls `TES::SetCurrentCell` or `SetWorldSpace` + ID 13317; `SetCurrentCell` with the current
  interior only places the player (ID 13288).
- **Quitting to the main menu** is `Main::ResetGame` (ID 36601, SE 35593), called by the main loop
  (ID 36544 + 0x1A4, its other form ID 36550 + 0x163) after `Main::Update` when `Main::resetGame`
  (+0x11) is set, and from two sign-out paths (ID 36564 + 0xA41, ID 416418). No SKSE message comes
  first, and the main menu opens only once the world is gone. Its first five bytes (`mov rax, rsp;
  push rsi; push rdi`) are the same on SE 1.5.97, AE 1.6.353, 1.6.1170 and 1.7.104 (`ResetGameHook`).
- **Jail:** `Actor::GoToPrison` (player vfunc 0xB9, ID 40655) and `ServePrisonTime` (0xBA, ID 40657).
- **Teleports** onto a point below the land are lifted onto it (ID 37507 + 0xCEA).
- **The door teleport moves the player off the place queued** (ID 40744): +10 units up (+0xD8),
  then up to 100 steps of the character controller (ID 37507 at +0x4F0) until it stops falling,
  skipped only on a flying mount (ID 37901). The steps stop after the first unless the player
  is falling or inside something. Walking out of the Hall of the Elements the player came out on
  the yard door's threshold (10 above the place sent, a ray finds floor there) and ~10 aside, out
  of the far door's collision, which the place overlaps; with collision off (tcl) set down on the
  floor, 30 down, 44 aside. Sent exactly onto a floor it leaves them 10 above it, to drop in the
  next frames. `Travel.cpp` puts the player where they walked to afterwards (`settleMapped`), not
  through a city gate.
- **A character controller with its gravity at 0 still sinks** towards the ground it finds below:
  44 units in two seconds under the Hall of the Elements' yard doorway, slowing as it nears it.
  Zeroing its downward velocity each frame doesn't stop it (`HoldPassageHeight` puts the player
  back up).
- **`PlayerControls::data.moveInputVec`** (x right, y forward, relative to the player's heading)
  holds the movement keys' input and can be written each frame to steer (the bridge's backwards
  walk). Autorun (`autoMove`) is separate from it.
- **ID 400334 is the console's tcl** (1 = collision off; ID 13375 toggles it and sets the current
  Havok world's active byte, +0xC701, to its inverse). It survives loading a save.
- **A mod's hook in a profile isn't necessarily the mod's work.** Walking in or out of Whiterun's
  shops (2026-11-16), ~25 ms of the teleport sat under `po3_LightPlacer` (ID 19411+0x257 ->
  Light Placer -> ID 40466 -> ID 20039): 20039 dispatches the cell change to every mod's sink.
  There, ZeroBountyHostilityFix called `PlayerPayCrimeGold` 78 times per cell change, and
  PlayerPayCrimeGoldTweak re-read its INI and wrote two log lines on each call. Look below 20039
  before blaming Light Placer.
- **DynDOLOD does its work for newly attached cells either in the attach event's sink or in the
  player's cell change** (ID 19411 -> 40466 -> 41034 -> DynDOLOD, ~16 ms for Whiterun's grid):
  cells attached while the player was indoors moved it from the first to the second, the same
  time in all.
- **Reading the back buffer before `Present` waits for the GPU** (`Map` of a staging copy): ~3 ms
  a frame, ~7 ms in a crossing's frame. A flash guard did that for the 10 frames after each
  crossing, holding back a frame drawn almost white on the first walk outdoors of a session. That
  frame no longer came (two fresh launches walking out of Belethor's, brightness logged, 2026-11-30)
  and the guard is gone: 35 ms over the 10 frames after walking in, 18 ms after walking out.
- **The first frame drawn in the new space was lit wrongly**, the next one right (Belethor's, Open
  Shaders 2.29.0). What was stale in it, each put right (COMMUNITY-SHADERS-PATCH.md, "The first
  frame"): the sun over twice too bright walking out (divided by the room's sunlight scale); no light
  but the reflections walking in (a skylighting capture in the middle of the world's opaque pass);
  the old space's sun shadows and none of the new one's shadow casting lights (the shadow pass skips
  the frame after a `RemoveAllLights`); no sun through the windows. Not causes: Faster Shadows, the
  upscaler's history, the lights' spread, `sunVector`, fog, the sky's order after the image space.
- **The first volumetric lighting of a session drops the sun's shadow map from the shaders.** ID
  107023 makes its texture on its first run outdoors (+0x5D, cleared by ID 107235's dispatch) before
  it sets the depth target to none (+0x1E8). If the render target is marked dirty by then, that
  dispatch's state flush binds the engine's current one again, the cascades just drawn, and Direct3D
  unbinds them wherever they are read.
- **From in front of Whiterun's outer gate nothing of the city beyond its passage is drawn**, only the
  distant land and the trees. The two gates stand at nearly the same place in their worldspaces, so
  a first-person camera still held by the outer gate's stop after the crossing (62 units back) drew
  such a first frame. `Travel` drops the camera's limits before the camera is placed.
- **Each trip through Riften's south gate leaks about 2.5 GB of GPU textures** in the test load
  order (private bytes 15 GB after loading, 31 GB after ten trips; crashes after many trips came
  with the machine's memory nearly used up). Not SeamlessSkyrim's: the same with the engine's own
  trip and its loading screen, the portal hooks not installed, and with Community Shaders, Faster
  Textures, Engine Fixes' texture patch and 88 of the 91 SKSE plugins removed (left:
  SeamlessSkyrim for the bridge, trainwreck, HDT-SMP; without HDT-SMP this load order crashes on
  faces at load, ID 69192). Bridge `gpu_live` shows textures the engine still holds through
  materials after leaving for an empty cell and `pcb`, and ones whose `NiSourceTexture` and
  renderer texture are freed but whose D3D texture and view stay alive with no outside reference,
  also after `ClearState` and `Flush`. Not tried: the game without SKSE.
- **Two spikes after a walk out in the test load order aren't ours** (the first also after walking
  into Whiterun by its gate): at ~0.2 s the main thread waits
  (ID 35409) for the player's model being made anew (ID 40255, queued by ID 36947 from SKSE's Papyrus
  `QueueNiNodeUpdate`, so by another mod's script, with RaceMenu's morphs), ~30 ms; at ~0.4 s, 9-21 ms
  in "remote step", Precision puts its copies of people's skeletons into the new Havok world
  (`ActiveActor::UpdateClone`).

## Simulation

- **SMP hair and cloth** (hdtSMP64 / FSMP) keep their last positions after a teleport and are
  drawn stretched from the old place to the new one; SMP resets on the loading menu closing.
  `ResetClothPhysics` sends a loading-menu open and close to SMP's own sinks only (the sink's
  vtable inside `hdtsmp64.dll`): sent to every sink, FasterTextures did its loading-screen work
  on each trip.
- **An actor's 3D is hung back into its cell every frame:** the 3D position update (ID 37995, for
  every actor in high process, on the job threads; +0x279) calls ID 19165 (cell, actor, true, ..),
  which, when the 3D's parent isn't the cell's node for actors (ID 19339), queues the move there
  (ID 19415, a per-thread queue run by ID 19416 → ID 19414 `AttachChild`).
- **Moving a cell's 3D moves the bone bodies of its people, not its fixed bodies.** A node with a
  collision object leaves its world transform to that object (`NiAVObject::UpdateWorldData`, ID
  70539 + 0x8B: the object's vfunc +0x130). A fixed body of a static stays where it is: a street
  merged into a room has its brazier's body at the street's coordinates, its shape at the room's.
  A blend collision object (ID 78910: the bones of people and animals, the weapons they carry,
  ~500 in Whiterun's market) sets its body from the node (ID 78178 -> 78082) and the broadphase
  moves the body across the world (ID 61802 -> 64680): 80% of the update of a moved street, and
  most of moving Riften's street out of the jail on walking out (70-270 ms).
  - Which way a blend object goes is its `heirGain` (+0x28) and a thread-local mode (TLS + 0x9E8):
    gain 1, body from node, unless the mode is 2 (node from body, ID 78177); gain 0 and mode 1,
    nothing. `NiUpdateData::kDisableCollision` changes none of it.
  - Taken off its node for an update, the node works its transform out itself; the body follows at
    the person's own next update (`Portal::UpdateMoved`). That update runs on the job threads of
    the frame after the merge (ID 37371 / 41381 -> 70740 -> 70539 -> 78910): after walking into
    Belethor's the main thread waited ~15 ms for them at the end of that frame (ID 35409). Moved
    by the merge's own update instead (`moveBodies`), the crossing's frame was ~8 ms longer.
  - Killed or knocked down, the bodies lead: each frame the engine writes their place into the
    person's position, in the cell's coordinates, and hangs the 3D from there. In a merged cell the
    bodies stood where it is drawn, so they fell through nothing. The bones turn from keyframed (4)
    to dynamic (2, 3) a frame after the death, the weapon at once, and the position is taken from
    them in that same frame: the bodies are moved before it (`RemoteCell::SettleLimp`). A position
    outside the loaded cells unloads the person; one placed by script is deleted.
- **An update with a loose item's collision active reads its place back from its body** (ID 70539
  → 78177 → 78382 → ID 19826). If the body is outside the item's cell (in an interior, below its
  floor), ID 19826 treats the item as fallen out and moves it to another cell (ID 19799), or
  sets it down on one reference of its cell (ID 19075 → 19076, from the cell's grid corner, or
  the origin indoors): every item it catches lands on that same spot, a pile. Loose items' bodies
  are asleep once loaded (fresh or from the exterior buffer), stay asleep through
  `Update3DPosition(true)`, stepping the street from indoors and the table under them disabled.
  `hkpEntity::Deactivate`
  is ID 60097 / 60850 (island's `activeMark` = awake). A
  created item (FF id) has its form ID cleared there (ID 36459) and isn't saved. Put a moved cell
  back with its loose items stilled, give them their flags back afterwards, and put a body that
  moved meanwhile back at its item (`Unmerge`).
- **What floats far from the player is put to sleep every frame**, and people touching it with it. A
  reference touching water (vfunc, ID 19840 + 0x2E → ID 32117; SE 19412 → 31332) has its body
  deactivated when it is over `fSubmergedMaxWaterDistance` (~3,200 units) from a global copy of the
  player's place (ID 402386, SE 516222; Havok units, written each frame by ID 32089, read only
  there). `Deactivate` takes the whole simulation island: a bandit against a floating bucket stood
  still in mid-run, its velocity set and its body asleep. In a merged room, which keeps its own
  coordinates, everything afloat counts as far (`AfloatHook`, `ItemTravel.cpp`).
- **While a save load begins, the Havok world only queues what is added** (`MoveToWorld`); the bodies go
  in after their door's 3D has been let go of, and stay there for the session, belonging to nothing
  (`stray_bodies` lists such). `HoldBodiesForLoad` keeps them out until the load is done.
- **Moving a loose thing with its 3D into another attached cell:** `MoveTo` (ID 56626) disables a
  non-actor, which frees its 3D, and enables it again (a reload). ID 19799 (ref, interior, worldspace)
  keeps the 3D but ends with `DetachHavok` (vfunc 0x65), the body in no world; the engine uses it
  for actors and for things crossing exterior cells (one world). `TESObjectCELL::AddReference` (ID
  19411, SE 19000; cell, ref, false) does the whole move: out of the old cell's lists, into the new
  one's, `InitHavok` (the body into the new cell's world unless it is in it) and the 3D under the
  new cell's node (ID 19413). Not for a persistent cell (the reference stays in the old one too).
  `SetPosition` (ID 19790) and `SetAngle` only write the reference.
- **A loose thing's 3D hangs under its cell's `DynamicNode` while its body is awake** (the only
  loose things the engine updates each frame) and under the node for still things while it sleeps;
  the engine moves it at each waking and falling asleep. `AddReference` hung a thing whose
  collision object was stilled (`kActive` off) with the still ones: awake there, its 3D stayed put
  while its body moved on, until it next slept and woke. ID 19414 (SE 19003; cell, ref, node)
  hangs it under a given node. With the collision object's flags on during `AddReference`, the
  thing landed thousands of units off (the body set from a node not yet placed). In a cell merged
  behind a door, a thing under `DynamicNode` wasn't drawn (the user's report; the main view's cull
  leaves that slot out, Culling): there it hangs with the still ones and goes under `DynamicNode`
  when the space is let go (`ItemTravel`). Shots under the `DynamicNode` of Belethor's merged into
  the world were drawn (`ShotTravel` lists their shapes with the room's).
- **Shots** (arrows, bolts, spells' missiles) move on the job threads, one job each (ID 44122),
  after the player's update. A step is ID 44199 (SE 43008; shot, from, to): the shot's phantom
  (`unk0E0`, placed by ID 78771 / SE 76895) is cast from → to in its cell's world, and the shot put
  there or where it hit (`impacts` grows). It also runs once at the launch. Then the engine places
  the 3D (ID 44211 / SE 43020). `AddReference` moves a shot into another cell and its 3D under that
  cell's `DynamicNode`; the phantom stays in its world until `MoveToWorld`.
  - `Projectile::Launch` (ID 44108 / SE 42928) casts from the shooter to the launch point first:
    a shot from the player launched in a room behind a door (another world) burst at once.
  - An arrow launched without a bow's draw flies at a tenth of a drawn one's speed (~530 units a
    second). A `linearVelocity` set right after the launch is kept, except by the player's arrows.
- **Ownership:** a reference without an owner of its own is its cell's owner's (`GetOwner`), so
  moved into an owned cell it becomes that owner's; `SetOwner` gives it one of its own.
- **Body and node:** `bhkRigidBody::GetTransform` / `SetPositionAndRotation` (vfunc 0x3A / 0x37) speak
  of the node's transform in Havok units, for a `bhkRigidBodyT` too (it applies its own offset:
  body = node x offset). The sync (ID 78378) does nothing with `kSyncOnUpdate` clear; with `kReset`
  it sets the body from the node; with `kActive` the node from the body (ID 78177 -> 78382, which
  writes the local transform against the parent's world with `kSetLocal`, and calls ID 19826 only
  with `kNotify`). ID 19826 changes a thing's cell only while the player is outdoors.
- **The player's hold on a loose thing** (the grab key): `PlayerCharacter::StartGrabObject` (ID
  40552) takes the crosshair's reference and calls ID 40555 (SE 39478; player, ref, type 1, distance,
  false), which makes one `bhkMouseSpringAction` in the world of the *reference's* cell, on the
  crosshair's `targetCollider` if it has one (whoever's body that is), else where a ray from the
  eye lands on the reference, and measures `grabDistance` anew. It changes nothing on the body (no
  layer, no motion type). The update (ID 40556, from `PlayerCharacter::Update` with grab type 1)
  sets the springs' target to eye + direction x `grabDistance`, shortened by a ray in the
  *player's* world, and lets go (`DestroyMouseSprings`, ID 40557) when the handle is gone, the
  player stands on the thing, or the thing is too far from the target. Nothing on the teleport's
  path lets go. After loading a save the engine takes hold again with ID 40555 (ID 40542).
- **Fall damage** is measured from `fallStartHeight` (controller +0x240, world z, 0: none), taken on
  going from the ground into the air (ID 80106; a jump: 80102), raised in the air (80098), not
  cleared on landing. The landing (`kHitDamage`, read in ID 37998) costs an NPC
  ((height - 300) * 0.1)^1.65 (ID 38273). `Actor::SetPosition(.., true)` (37309) and the player's
  door teleport (40744) clear it; an NPC's door move (17922 -> 19799) and `MoveTo` place the
  controller in `MoveHavok` (vfunc 0x85, ID 37551) without. Left over it is harmless on the
  ground; in the air (state 2) with a room's height, a guard in Whiterun died on landing (252 to
  -12874 health). NPCs dropped 60 units mostly never leave the ground state. `MoveHavokHook`.
- **A floor can belong to another cell than the people on it:** Whiterun's upper district stands
  on 0002E1D7, recorded beyond the nine cells shown around Belethor's door. Without it a guard fell
  260 units as the street was first stepped; a goat fell 600 and died (`KeepOnGround`).
- **An NPC's own way can lead down a drop** (140 units off a scaffold in Fort Greymoor's yard,
  -12974,-6574): no ground right under them isn't yet a missing floor (`kLedge`).
- **High process:** `Actor::MoveToHigh()` on a remote cell's actors is accepted, and they aren't
  demoted while the cell stays attached. Never on someone already high: it looks up again what
  their hands hold (ID 16091, kind 0x20), passing over bows and crossbows, and
  `AIProcess::GetCurrentWeapon` (39806) is null from then on (`RemoteCell::RaiseToHigh`; see
  "Letting an arrow go").
- **Taken out of the high process** (ID 37622; a cell's actors: 41292), an actor's fight is over
  (`ProcessLists::StopCombatAndAlarmOnActor`, 41340). Letting a space go does that to its people.
- **The game has no step that sends fighters through a load door after the player:**
  `iNumberActorsGoThroughLoadDoorInCombat` is read by nothing.
- **An NPC's graph `Speed` is pulled, not set:** each graph update reads it from the actor's
  movement through `BSTAnimationGraphDataChannel<Actor, float, ActorSpeedChannel>` (vtable AE
  207549 / SE 260606, slot 1 `PollChannelUpdateImpl` stores it at +0x18; the actor is at +0x28),
  so `SetGraphVariableFloat("Speed")` is overwritten; an actor moved by `SetPosition` walks in place
  with its legs still. `TurnDelta`'s channel is ActorTurnDeltaChannel (207559). Writes inside
  `Actor::UpdateAnimation` (ID 37361, after its ID 37364) never ran for NPCs.
- **AI after being moved:** an NPC held on a path of our own for a second (`SetPosition` every
  frame) stood 1-2 s at the end before its AI walked on; `EvaluatePackage(true, false)` then gets
  it going within ~0.1 s, except now and then the first one after a load.
- **NPCs through a load door:** an NPC uses it ~64 units before its place in front of the door
  (`MovementMessageActivateDoor`, ID 37878). `TESObjectDOOR::HandleOpen` (ID 17926 + 0x122) then
  calls ID 41412: everyone in high process within 250 units whose path leads through the same door
  uses it too, at their next update (ID 39408, without the idle call the door idle hook sees). After
  the move the AI's path goes on from the door's marker.
- **A path through load doors** is worked out in two steps (`BSPathBuilder::Build`, ID 91713,
  SE 89237, on a job thread): first the nodes from door to door
  (`BSPathingSolution::virtualPathingNodes`, made in ID 91717, SE 89241), then the way between them
  on the navmesh. A door is two nodes, its two teleport markers (`PathingDoor`, vtable 204321, SE
  254921, slots 10 and 11), whatever its width: everyone walks to the one point. A node moved
  between the two steps is walked to instead; it has to stay on the same navmesh, which the node
  names. Who asks: the handle at +0x10 of the request's `actorAttributes.lockData`
  (`PathingLockData`).
- **An NPC whose way to a load door the player stands in bumps them along it:** it stops ~30
  units behind them and the player slides ~10 units towards the door over 3 s, with no input;
  then it steps back and comes again (the Frozen Hearth: 10 units in one run, 17 in another).
- **Havok:** the engine steps only the player's world, with `bhkWorld` vfunc 0x32 (arg 0; ID 77851
  for both classes): outdoors in a job (ID 18870), indoors in TES::Update (ID 18889 + 0x79), where
  that job doesn't run. ID 18897, the same code, has no caller.
  - `**ID 400440` is the worldspace's world, indoors too: not "the one stepped".
  - Stepping a second world from the main thread, beside that job, corrupted memory: it is
    stepped in the same job, right after the engine's.
  - With Precision loaded, that froze the game; it is stepped at the end of the frame instead.
  - A street's world (seen from indoors) is stepped at the end of the frame in either mode; in
    the job it was never tried.
  - `bhkWorld+0xC701` is the active flag, read only by the step.
  - Ragdolls are driven from one global list (`GraphPhysicsStepListener`, ID 385965), filled anew
    each frame by the animation update with the graphs of actors in **every** world. Whichever
    world is stepped, its step drives (ID 63551 → 63562) and reads back (63552 → 63563, which
    empties the list) all of them, holding only its own `worldLock` (+0xC598). Another thread
    changing the other world meanwhile: a queued constraint without owner, a crash at
    SkyrimSE.exe+B87474 (ID 62288), or `hkpWorld::addConstraint` (ID 61308) never returning. A
    graph's own world is at +0x238 (may be null). Locking it around the calls deadlocks with
    Precision, whose actor update holds a lock of its own while it waits for the world's. So a
    step does only the people of its own world, the others wait for the end of the frame
    (`DriveRagdollHook`).
  - Driving and reading back belong together: read back without a drive since the last animation
    update, the dead are drawn in their standing pose, hung from the lying body (legs in the air).
  - A worldspace's world (`bhkWorldM`) holds only what lies within its broadphase, ±73728 units
    around a centre (+0xC5B0, Havok units) that the engine moves along with the player for the
    world it steps (ID 19196 → ID 78632, which shifts only past a threshold, through ID 77837).
    Outside it every body overlaps every other (~100 collision entries on one NPC), contacts give
    no support, and NPCs fall through the floor while a ray down still hits it. Seen from indoors
    at the College of Winterhold (x 114000) the street lay outside until re-centred (`Recenter`).
    Re-centred only when first stepped, a street not stepped yet indoors (Winterhold, after loading
    a game inside) still lay outside when walked out to: the engine's first steps broke breakable
    constraints, hanging signs fell and cart wheels came off. Now re-centred from its attach.
- **Collision filter:** `bhkCollisionFilter`'s pair filter is at vtable offset 0x10, its ray
  filter at 0x28. Havok returns `hkBool` through a hidden pointer: a `bool` signature crashed.
  - Two bodies of one non-zero system group (filter info bits 16-31) don't collide, whatever
    their layers: a building put in the player's controller's group lets the player through
    while NPCs still stand on its porch. Layer 15 (non-collidable) lets everyone through: NPCs
    on the porch dropped to the ground below and stood in it waist-deep once it came back.
  - `NiAVObject::SetCollisionLayerAndGroup` (ID 78011) hands the new info to the Havok world
    (ID 77794), writing it unlocked; it changes every collision object below the node too, and a
    0 layer or group leaves that part as it is (it can't put a group back to 0).
  - The pair filter (ID 78548) is asked only when two bodies' boxes meet, not every step. To have it
    asked anew: `hkpWorld::updateCollisionFilterOnEntity` (ID 61321) or `...OnPhantom` (ID 61323),
    under `worldLock` for writing. The player's controller is a phantom (proxy), other people's are
    rigid bodies.
- **All worldspaces share one Havok world.** A city has Tamriel's coordinates; a dungeon built as a
  worldspace has its own, and some lie over the land in front of their own door (Darkwater Pass'
  upper door, its two sides 3,097 units apart). `SpacesApart` keeps the two from colliding.
  Tamriel's stand-in for a city is solid too and not always where the city has its walls: in Windhelm
  a wall (000E8EA7-000E8EAF) crosses the market. None found in the streets of
  the other four walled cities.
- **Two bodies on the same spot:** a ray names one of them only. A city's ground and Tamriel's copy of
  it (Solitude's market) pass for the other worldspace's alone; the bridge's `ray {of}` asks for one
  worldspace's.
- **Whose a land body is:** `TESHavokUtilities::FindCollidableObject` (ID 15870) looks land up in the
  player's grid by position (ID 13347), so another worldspace's land passes for the player's. A
  cell's own land bodies: `ExtraHavok::cellMopp->rigidBodies`, one per quadrant.
- **`bhkWorld::PickObject`** with a char-controller filter still hits bodies on the non-collidable
  layer (15): a door made walkable stops the ray, not the player. A ray started on a surface
  misses it. A house's own collision can close its doorway 2 units behind the door's back face
  (Sadri's Used Wares, Windhelm), a room's wall well in front of the door (Whiterun Stables: 26
  units in front of the door's centre, the player held 53 units out).
- **Third-person camera collision:** `PlayerCamera::CheckCameraCollision` (ID 50832) calls ID 33007
  (its only caller), which places a sphere phantom (layer 39, camera pick) at the head (ID 78771)
  and casts it with `hkpWorld::linearCast` (ID 61402, at +0x1CF; SE +0x1CB) into an
  `hkpAllCdPointCollector`, then walks the hits nearest first, skipping those whose node is
  app-culled (except layer 17). A walkable door (layer 15) doesn't stop it, unlike a ray. Behind a merged room's doorway it met the house around the room (Belethor's: 53
  units in), and from indoors the box behind the interior's door; `CameraLimit` drops those hits
  and runs the same cast again in the merged space's own Havok world (the phantom's transform,
  `hkpCdBody::motion`, moved there for the call), its hits mapped back into the engine's.
  With something in the way, whoever stands at the camera, or the player, is faded out (ID 37575,
  back in ID 37574), and a body fading (`BSFadeNode::currentFade` < 1) is drawn without the sun's shadows:
  the gate's far leaf, not open yet in the frame of arrival, had the player's back in full sun for
  a frame. The far door is left out of that cast.
- **Line of sight:** ID 37761 (observer, target, mode), called by detection and combat (IDs 39639,
  39640, 41246, among twelve callers). ID 53829 (`HasLineOfSight`) only dispatches to it.
- **Conditions:** `GetInWorldspace` is ID 21475 and compares exactly. Conditions run through the
  script command table (ID 29924 + 0x691 calls the entry), so replacing the entry answers every
  condition.
- **Water:** `TESWaterSystem` (ID 400450) lists water objects (+0x20, each: +0x20 shape, +0x40
  reflection) and reflections (+0x38, each: +0x14 plane, +0x40 the material of the water it was
  made for, a plain pointer set by the constructor, ID 32158, called only from `AddWater` + 0x770).
  A water joining a reflection reads that material (`AddWater`, ID 32179 + 0x685: its +0x38
  texture is copied into the new water's material). The reflection outlives its first water
  whenever others joined: the material is freed and the next join reads freed memory. Seen with
  a street's water joining a room's reflection, and across a loading screen (launch, load in the
  Hall of the Elements, `coc WinterholdExterior05`: the sea's reflection, 93 waters on it, its
  material freed; not tried without the plugin). `WaterReflections` gives each reflection a
  reference on its material. `RemoveWater`
  (ID 32182) does nothing while the system is disabled (+0xB0). Bridge `water` lists both, and
  says `FREED` for such a material.
  The height the shader measures depth from is a plane kept apart from the shape
  (`TESWaterObject` +0x10, the property's +0xA0), set when the water is added: a street moved into an
  interior keeps the outdoor one. What lies above that plane counts as no depth, and the water's
  depth properties (material +0xF0: reflections, refractions, normals, specular) say how much of
  the surface then still shows: at 1 none, so the same water is seen with one water mod and not with
  another.
- **Shader materials:** the manager (ID 403555, lock ID 415284) keeps every shared material in a
  table (+0x14 capacity, +0x30 entries of key, material, next). `BSShaderProperty::SetMaterial`
  (ID 105544) looks the new one up (ID 107719: a slot with the same key is compared through the
  stored material's vtable +0x18) and releases the old (ID 107720: at zero references the entry
  with the material's key, +0x2C, is taken out and the material deleted). A material deleted any
  other way stays in the table, and the next lookup with its key calls into freed memory. A
  reference is added under the lock. Community Shaders' PBR materials have their vtable in its
  DLL. Bridge `materials` lists entries whose material is gone (AE only).
- **The game's own crash, not ours: loading a save while an actor made during play is fading out to
  be disabled** (`disable 1`, a script's `Disable(true)`): SkyrimSE.exe+7964F2 on 1.7.104, ID 41702
  from 38065, 19801, 36991. The load lowers the actor's process level, which queues the disable (ID
  37501 -> 37267, task 0x50; read off), and deletes its form; the queue (ID 36890), worked off later,
  makes a movement controller by form ID and finds no actor. Each of three tries: the actor behind a
  merged gate, on the player's side of it, and with the portals switched off (our DLL and the other
  mods still loaded).

### Detection and fights between two spaces

- **Detection:** requests are worked off on job threads (ID 42742, SE 41659), each by ID 37774
  (SE 36758). A request is dropped, the level left at -1000, when `ProcessLists::runDetection`
  is off (console `tdetect`), when either actor is deleted or disabled, and when the observer is
  far from the player or the target: the distance between two places (ID 18517, SE 18132, of
  `{position, space}` from ID 19784), "infinite" between two spaces. ID 37774 takes the distance
  between the references (ID 19824, SE 19397, sixty other callers, among them
  `Actor::StartCombat`), the angle off the observer's heading (ID 37773) and the line of sight
  (ID 37768: `TES::Pick` in the world the player is in, between places as they are drawn; skipped
  beyond the range the angle leaves). Its call sites moved: angle and sight at +0x217 / +0x29C on
  SE, +0x217 / +0x297 on AE before 1.7.99, +0x220 / +0x2A0 on 1.7.104. Someone in a fight asks
  for its target's detection every frame. The jobs run while the main thread renders, not during
  the player's update: `Sight`'s lock, held through a whole detection, kept nobody waiting in a
  fight with five archers across a doorway.
- **Combat boundary** (ID 47331, SE 46067, `(zoneFrom, zoneTo)`): true for the same encounter
  zone (none: the default one, ID 400884) or when the first has "disable combat boundary".
  False, the target selector (IDs 47195, 47196) drops the target and the fight is stopped the
  frame it started (`Actor::UpdateCombat`, ID 38565, queues task 43). A cell's zone:
  `loadedData->encounterZone`. Callers: IDs 33218, 47195, 47196, 48547; SE has one more copy
  inlined in 45922 (+0x2F6).
- **Nobody fights across two spaces.** Who follows the player through a load door is moved by
  the door's own trip. A fighter advances on the position its own detection gave (ID 37774's
  position out, raw coordinates taken as its own space's); what its group keeps of the target
  (`CombatTarget`, written by ID 44725 after each member's detection, the place from ID 19784
  with its space) it uses when the target is lost: it searches around it within its own space
  (`searchDoors`, IDs 44765 / 30660; "Investigating Door" walks to a door and waits 3 s, never
  through). That place rewritten into the fighter's space works for one fighter; with group
  members on both sides the one already through read it and went back in through the door.
- **A fight's target in another space:** the fight takes where its target is from ID 19784 for
  each thing it works out: how far (47322, "infinite"), the place to strike from, Check
  Unreachable Target (49240, the blackboard's "TargetUnreachableDistance"; a path into the other
  space ends at its door). The fighter stands where it is. Where a member searches next: ID 44768 (SE 43542; group, actor, priority,
  age), one of `searchLocations` (+0x120; `CombatSearchLocation`, 0x20: place, time) in the
  fighter's reach (33261), null for one in the other space: then it wanders about ("Search
  Wander"). A place in sight and near counts as searched (49519, SE 48535): it only looks there.
- **A load door outdoors is in the worldspace's persistent cell**, never in the cell of whoever
  stands at it: compare spaces, not cells.
- **`IdleForceDefaultState` to a fighter with its weapon out** leaves its graph waiting: it never
  strikes again ("Attack Idle" for good, its bash state stuck). Without it, it struck 0.5 s after.
- **Fights run on a job thread**, every group each frame (ID 39044 -> 46869 -> `CombatGroup`'s
  update 44703, which holds the group's write lock, +0x160), also groups whose people are in a
  room nobody is in. A group whose targets are all lost starts a search (44760 -> 44762) and
  looks for doors around the place searched (44765 -> 30660 -> 19072) under its cell's lock: the
  target's room, or outdoors the worldspace's persistent cell (`searchTargetLoc`, +0x100). A save
  keeps fights: `SeamlessTestPinewatchDoor` brings back the barbarian inside fighting the player,
  for about half a second after loading. Against a room read on the cell loader's thread
  (Preloading) the two locks were taken in turn the other way round, and the game froze
  (`Preload::SearchDoorsHook`). The main thread looks into the persistent cell every frame.
- **`TESObjectDOOR::Activate`** (ID 17922) moves an NPC only when it has faded out in front of
  the door (`high->fadeState == kTeleportOut`, ID 39451); a first use only starts the fade.
  `ActivateRef` by an actor hands the use to the actor's action (ID 37864), which a fight puts
  off.
- **Moving a fighter by hand:** its AI goes on moving it between `SetPosition` calls (drawn at
  either place in turn). `kMovementBlocked` doesn't stop that;
  `movementController->SetControlsDriven()` does, `SetAIDriven()` gives it back.

### Followers and orders

- **A follower's package** (procedure Follow: ID 28644, SE 27911; its copy for actors outside the
  high process 28645, SE 27912; 39639 is an older kind of package) looks after its target every
  1-2.5 s and asks ID 37820 (SE 36804; actor, request, goal, cell, worldspace, radius) for a path. Into
  another space the path leads through a load door of the engine's choice (from Belethor's front door
  round to his back door) and ends the follow radius (384 or 256 units) short of the target, a door in
  between or not.
- **ID 40493** (SE 39418; the actor is the second argument): its current package follows the player
  (`AIProcess::followTarget`). No while the engine has laid a package of its own over that one
  (`runOncePackage`, 4-8 s: "React to Destroyed Object" for a follower the player pushes past in a
  doorway); `currentPackage` stays the same. A follower told to wait runs the same package as one
  who follows.
- **The player's side let go** with the follower still out there, the engine brings them in itself,
  within a second.
- **A path outlives a change of space by hand:** its end stayed in the old side's coordinates and
  the follower walked off to them indoors. `Actor::StopMoving` (ID 37817) before the change.
- **An order** ("I need you to do something", then a place): ID 40636 (SE 39550) casts the camera's
  ray (18997, SE 18538) in the player's world and puts a marker at the hit, in the space of the
  reference hit. The follower stays on that order, also with the player ~400 units off in the same street.

### Shooting and casting in a fight

- **The fight's update:** `Actor::UpdateCombat` (ID 38565, SE 37612) calls the controller's update
  with its aim (ID 33217) and without (33218), on a job thread. The aim (`CombatProjectileAimController`,
  update 44384) solves in 44396 from the target's aim point (47282: head or torso nodes as drawn,
  else the middle) and predicted place (47309), keeping `aimOffset` = aim point less the target's
  position read in place. Launch point: 44398 (only caller 44397), the bow's or hand's node less
  the position. Nothing in the way: 44389, asked before drawing (44388) and letting go (44386).
- **Range kept:** "Maintain Optimal Range" (49464) heads for the line from the target to the
  attacker at the nearest range (the combat inventory's +0x1A0; +0x1A4 when farther off; 1146 for
  a bandit archer, 1307 for a fire mage, the same on all versions); its update (49465) gives up
  when the way turns too far from the target (47339).
- **A combat inventory's ranges** (worked out in ID 44899; the same offsets on all versions):
  +0x19C farthest (a bandit archer 4124, hand to hand ~102), +0x1A0 optimal and +0x1A4 longest
  (1147; ~82), +0x1A8 the two bodies' extents (~28).
- **Combat area:** a fight keeps to one (`currentArea` of the controller; `CombatAreaStandard`,
  vtable AE 210131: place +0x30, space +0x40, radius +0x48, 4096 or 8192 just attacked). Outside
  it the movement is "Return To Combat Area" and nothing else (33257, by coordinates alone, not by
  space). Its update (44469) puts it around the fighter while just attacked, as the fighter comes
  (back) into the high process, and when the target faces the fighter close by. A load door's trip
  takes an NPC out of the high process, so in the game it starts anew there; one carried through a
  doorway stays high and wanted back to coordinates of the other space (`Sight::KeepArea`).
  Someone with a post (`CombatAreaHoldPosition`, 210133; around a reference, 210129) has another
  kind.
- **A path's goal** (50010; its update 50015) takes the place from the prediction (47309) and the
  space from the target (19814): change both or neither. The doorway's place with the target's
  space led through whichever load door was nearest; the target's own place and space ends in
  "Check Unreachable Target", nobody moves. While the fighter doesn't know where the target is
  (`CombatState` +7), 50015 takes the place its group last knew instead (44733), in the coordinates
  of the space the target was in then.
- **Places around a target** ("Advance"): a search for a free angle on the navmesh (ID 47011,
  SE 45702; run by 47016). Places taken are noted under the target's form ID (search +0x50; 47045),
  the others keep clear of them. Around a doorway there is room for one: the next goes "Circle
  Distant". The stand-off distance (50643, only when hurt less than 10 s ago) stops nobody at a door.
- **"Surround"** is what "Out of Range Movement Selector" falls back to when "Advance" found no
  path in time (`CombatPath` +0x14 = 5): its way leads towards the target too.
- **How a fighter moves:** "Ranged Movement" when ID 49454 (SE 48463; +0x19C less +0x1A8)
  is above 0, else "Close Movement". Close: with +0x1A4 beyond 1024 it only takes "Fallback To
  Ranged" (47894 / SE 46699), which moves nobody. Ranged: out of
  range (47322) it takes cover (context node's Enter 49881, search 49804), strafes and looks for
  places to shoot from, by the target's position in place: with a target in another space it ran to
  where those coordinates lie in its own.
- **Letting an arrow go:** "Ranged Attack" (update 33145) asks every 0.25 s, for 10 s at most
  (`fCombatRangedAttackMaximumHoldTime`): the target's place known (`CombatState` +7), within
  reach (44385 / SE 43163), in front and nothing in the way (44386); then the release action
  (44446). Its idle has the condition `GetWeaponAnimType`, which reads `GetCurrentWeapon`; drawing
  goes by `GetEquippedItemType`. With the first null the bow is drawn and never let go.
- **Arrows:** `TESObjectWEAP::Fire` (18102) asks the shooter (vfunc 0xA0) for the fire node's
  place and angles; a fighter's are turned towards its aim after.
- **Spells that fly** (aimed, fire and forget) are launched by ID 34450 (SE 33670), called from
  `MagicCaster::UpdateImpl` and `MagicCaster::FindTargets`; other spells find their targets
  around ID 34447's point. The origin is the caster's magic node (world), or without one its
  position and half its height, then Actor vfunc 0x117 (the player's). In a fight the direction is
  from there to the aim's point (418638, 47340). ID 34452 fills `Projectile::LaunchData` with
  `useOrigin` false: the missile is then put at the caster's magic node in its first update
  (44222, unless `kUseOrigin` or `kIsDual`), and a beam (`PBEA`, a lightning bolt) at it in every
  update (`BeamProjectile::UpdateImpl`, 43749). `useOrigin` becomes the flag in ID 44100.
- **A beam** is cast its whole length at once (speed FLT_MAX) by its target pick
  (`Projectile::RunTargetPick`, vfunc 0xB7, ID 44165 / SE 42982; at the launch and in 44222): from
  `data.location` along its angles for `range` - `distanceMoved`, in the player's cell's world
  (`GetbhkWorld(player->parentCell)`, callee 18995 / SE 18536, at +0x810 on 1.7.104, +0x7FE on
  1.6.x, +0x70C on SE). A beam in a room merged behind a door met nothing. Hits go to AddImpact
  (vfunc 0xBD); the beam is drawn to the impact's `desiredTargetLoc`.

## Rendering a second view

- **Volumetric lighting targets:** setting the quality (ID 100299 / 107016) frees the two 3D
  targets (`texture3DRenderTargets` 0 and 1) through descriptor +0x68 / +0x70 (ID 100315 / 107032),
  which are only set once volumetric lighting has rendered, then `Renderer` makes new ones (ID
  77256) over the old without a release. Community Shaders sets the quality at every change
  between indoors and outdoors (`VolumetricLighting::EarlyPrepass`); in a room without a sun nothing
  renders, so each way out leaked the pair (2 x 10.5 MB). `VolumetricTargetsHook` releases them
  after the engine's free.
- **Frame:** `Main::RenderPlayerView` (ID 36559) → shadow maps → `RenderDepth` (107139) →
  `RenderShadowmasks` (107140) → `RenderWorld` (107142, executes the accumulated draw lists) →
  `RenderFirstPersonView` (107129) → `RenderWaterEffects` (36560) → post.
- **Inside `Main::RenderWorld`:** `Renderer::StartAccumulating` (106437) draws the opaque world
  and the sky (ID 106583; Community Shaders ends its deferred pass after the blended decals at
  + 0x308), then ambient occlusion (107245), then `FinishAccumulatingPostResolveDepth` (106438,
  called at + 0x2DF, SE 100424 + 0x2B4) draws the blended shapes, effects and particles. What is
  put into the main target and depth before that call is covered by mist, glow and rain like a wall.
- **The main view's depth prepass** (`RenderDepth`) draws most statics with the Utility shader's
  shadow map technique (vertex descriptor 0xC000, RenderShadowmap | Clamped), skinned ones with
  RenderDepth (0x2004). The technique doesn't tell a shadow map from the main view; the depth
  target does (`RendererShadowState::depthStencil`, `kSHADOWMAPS` and the like).
- **Sun shadows indoors:** the frame setup (ID 36561, SE 35562) sets a "no sun" flag in the frame's
  render data (+0x51 of what ID 107121 returns) when `TES::interiorCell` is set (jne at +0x37B),
  or when `TES::GetWorldSpace` (ID 13314, SE 13169) has flag 0x40 or ID 20481 says so (calls at
  +0x37D and +0x392). With it clear indoors the engine draws the sun's shadow maps and mask. The
  lighting shader reads the mask only with `kShadowDir` (bit 13) and `kDefShadow` (bit 14) in its
  technique: outdoors every shape has both; indoors shapes have at most `kDefShadow`.
- **The technique being drawn:** `SetupAndDrawPass` (ID 107644) stores the technique it is given
  in ID 415272 (with the shader in ID 415273) before the shader's `SetupGeometry`; a hook that
  changes that argument changes it there, not in the pass's `passEnum`.
- **Dynamic shapes are copied at every draw:** `SetupAndDrawPass` (+0x190) copies a
  `BSDynamicTriShape`'s data (+0x170 its size; face parts) into a ring of three 4 MB vertex
  buffers (ID 77271, ring state at image base + 0x3286A60: queries, +0x3286A78 flags, 1.6.1170).
  Moving on to the next buffer polls its event query (`GetData`, flushing from the second try,
  `Sleep(1)` between) until the GPU is done with it, a failed `GetData` retried the same way: a GPU that stops, or a removed device, shows as the main thread
  asleep there, in the middle of a draw. High-poly heads make it cycle: a UBE head, mouth and
  hair took 641 KB a draw (a user's dump), the ring a full turn every ~19 face draws.
- **Matrices for a mask of one's own:** `RendererShadowState::cameraData` (`ViewData`) after a submit
  holds that submit's camera; `viewProjMat` maps camera-relative positions (`posAdjust`) as
  `v * M` (inverted, the same way back from depth). A `BSShadowDirectionalLight` cascade's
  `shadowmapDescriptors[i].lightTransform` maps absolute world positions as `v * M` to the map's uv
  (xy, 0..1) and depth (z); `endSplitDistances` / `startSplitDistances` are view distances along
  the camera's forward. The main view's depth prepass accumulator is ID 415008 (SE 528063).
- **Alpha test in the game's own lighting shader:** only the prepass cuts alpha-tested shapes; the
  lighting pass draws them with depth test EQUAL and a technique without `kDoAlphaTest` (bit 20),
  although `SetupAndDrawPass` gets `alphaTest` true and `RendererShadowState::alphaTestEnabled`
  and `alphaTestRef` are set. A pass without a prepass (the portal pass) draws leaves and grass as
  solid cards unless bit 20 is added to the technique; the game's shader package has those
  variants (1.5.97 checked). Community Shaders' lighting shader tests alpha anyway.
- **Camera data in the frame:** at the start of `RenderPlayerView` the NiCamera has this frame's
  transform but the renderer's camera data (`RendererShadowState::cameraData`) is still the last
  frame's; by `Main::RenderWorld` both are this frame's.
- **The main camera** is the world-root camera (ID 403513, camera at +0x128). `RenderPlayerView`
  pushes it into every light scene's culling process (ID 415016 count, ID 415022 array) and calls
  ID 107132 (camera).
- **Second views in the engine:** the local map (ID 16335 on), menu and inventory 3D (ID 52727),
  the cubemap camera (ID 107564 on), water reflections (the world a second time, with sky and LOD).
- **The reflections cubemap** (`kREFLECTIONS`, `BSCubeMapCamera::RenderCubemap`, vtable slot
  0x35: a2 is the bitmask of faces to draw, two a frame) is drawn outdoors only, and starts 13 to
  over 60 frames after the player walks out of an interior; until then it holds what it had (on the
  first walk out of a session, nothing). Community Shaders' IBL works its sky term out of it.
- **The menu-3D recipe** (ID 52727), which the portal pass uses:
  1. Culling context {accumulator, camera, scene}, then `BSCullingProcess::Process`.
  2. Set the render and depth targets: IDs 77453 / 77454, with the RenderTargetManager object
     `&ID 411451` as `this`.
  3. `Renderer::SubmitAccumulator(camera, accumulator, flags)`.
  - The accumulator (`BSShaderAccumulator::Create(0x63)`) must have an `activeShadowSceneNode`,
    or the lighting shader's `GetRenderPasses` crashes while culling.
  - It must be emptied after each submit, as `RenderPlayerView` does (ID 106597
    `ClearItemsList`, ID 106600 (acc, 6) and (acc, 5), and its batch renderer's
    `ClearAllRenderPasses`, see Render passes below), or stale passes crash the batch renderer.
  - ID 77386 (false) afterwards marks the engine's state cache dirty.
  - Render flags (`BSShaderAccumulator::RENDER_FLAG`): 0x1 jitters the projection like the main
    view's (`State::SetCameraData`, ID 77503: the cache entry is per camera and jitter); 0x400 calls
    `Renderer::UpdateViewPort(0, 0, true)` (ID 77240), the whole target, without dynamic
    resolution. Binding a target with "update viewport" (ID 77453) applies the render scale
    (`BSGraphics::State` ratios), as for the main view, which is drawn into the target's top-left
    part. The main view submits with 0x41.
- **Scissor:** `RendererShadowState::rasterStateScissorMode` (+0xA4) = 1 with
  `DIRTY_RASTER_CULL_MODE` (0x20) makes the state apply pick rasterizer states with the scissor on;
  the rectangle is whatever `RSSetScissorRects` last set on the immediate context (nothing in
  `SubmitAccumulator` sets one).
- **A culling camera narrows what is drawn, not where:** a shape the doorway-narrowed cull keeps is
  shaded across the whole target. At Solitude's gate the portal pass shaded 24 times the doorway's
  pixels (2.4 of its 3.5 ms GPU) until scissored to the doorway.
- **Render passes** (`BSRenderPass`, 0x48 bytes; AE 1.7.104 read off):
  - The game takes them from two pools of 0xFFFF made once (ID 107500; taken by ID 107497,
    unchecked). `ClearRenderPass` (ID 107498) only queues one (8192 slots); the queue goes back to
    the pools at the end of the frame's draw (ID 107502 from ID 36555 + 0x5F5, before
    `Renderer::End`), at the interface draw (ID 82084), or at once when full. A returned pass keeps its shader, property and geometry fields.
    Engine Fixes' `bOverrideRenderPassCache` (on in its default toml) replaces this with
    malloc/free: freed at once, its first field (the shader) becomes the heap's link.
  - A shape's `GetRenderPasses` rebuilds its list when its state changes and clears the old
    passes. The lighting property keeps colour passes at +0x40 and one list for shadow maps and
    depth at +0xB8, rebuilt for each of those render modes. Its state (`lastRenderPassState`) is
    render mode << 8 | the light data's mask; it also rebuilds when the light data's list changed
    (+0x20, set when a light is added or taken out) or the state is 0x7FFFFFFF
    (`DoClearRenderPasses` sets that). A pass's lights are copied in at the rebuild: the sun, the
    scene's shadow lights by the mask, then the shape's own list (ID 107784).
  - `BSBatchRenderer::RegisterPass` (vtable slot 2, ID 107636) pushes a pass onto its technique's
    list through `passGroupNext`: a pass in two lists keeps only the last link. `RenderBatches`
    (ID 107642) empties a list only when it draws it (`autoClearPasses`, +0x6C). A list a submit
    leaves undrawn (the portal pass's water techniques: 0x5C00006D-6E, kept out by
    `RefractionPassesHook`, and 0x5C000210 and 0x5C003074 in some frames) keeps its passes, and the
    next cull links its new ones in front of them, freed by then. `ClearAllRenderPasses` (ID
    107633; ID 106607 on an accumulator) empties every list; `RenderPlayerView` calls it on the
    main accumulator at its end (ID 107143). `ClearItemsList` and the group clears don't.
- **Draw submission costs ~1.4 µs per render pass** on the main thread (engine state, Community
  Shaders' hooks, D3D11), on the one immediate context: it can't move to another thread.
- **The sun's shadow maps** (`ShadowSceneNode::sunShadowDirLight`, a `BSShadowDirectionalLight`;
  every scene made with ID 106320 has one, sharing the scene's sun `NiDirectionalLight`):
  1. `UpdateCamera(camera)` (vtable +0x80, ID 108496) fits the cascades to the camera (ID 107132
     passes the world camera): split between the camera frustum's near and min(shadow distance,
     its far) by the practical split scheme (linear and logarithmic blended), so a near plane
     pushed out moves every split.
  2. `DirShadowLightCulling` (ID 108492, SE 101498; Community Shaders detours it for Interior Sun)
     culls job arrays (one `BSTArray` of top nodes per culling job, one job per entry of
     `fullFrustumCullingProcessArray`; the world's come from ID 106323) into the cascades'
     accumulators, then a last node list.
  3. `Accumulate(count, 0, nullptr)` (vtable +0x48; ID 107137).
  4. `Render(index)` (vtable +0x50; ID 107133) draws each cascade (ID 107604: binds the depth target
     slice, submits the cascade's accumulator with its own camera) into
     `kVOLUMETRIC_LIGHTING_SHADOWMAPS_ESRAM` when ID 391108 is 2 (it is in this game), then into
     `kSHADOWMAPS_ESRAM`, and writes the cascades' `lightTransform`s.
  Community Shaders builds its soft copy (Volumetric Shadows' VSM) from the shadow map bound at
  PS t4 when the main view's shadow mask is drawn, and reads `lightTransform` for t98.
  - So each cascade is drawn twice: 2 cascades at 2048 were ~27M pixels shaded, 0.8-0.9 ms GPU, for
    the portal pass. Its maps drawn at half size came out wrong (the ground beyond Solitude's gate
    all in shadow): the cascades are drawn for the engine's resolution. Fitted to the doorway's
    narrowed camera instead of the portal camera, the shadows cost 0.3 ms less main thread but
    0.25 ms more GPU (more pixels per caster).
- **Shadow distance** (ID 105631, SE 98978, `void(bool interior)`; called on a change of cell only)
  sets the interior flag (ID 390962), the distance (ID 415263, SE 528314) and its square (415264,
  528316) from `fInteriorShadowDistance` or `fShadowDistance`. The flag also chooses the passes of
  lighting shapes: with a street merged into an interior only the two distances are written.
- **What casts in which light:** the sun's cull (ID 108492) starts at whole cells; a lamp's (ID
  107602 for spots, 108626 for the parabolic ones) is handed single shapes from the light's
  `sceneAccumArray` (+0x528), so a test of whose space a shape is must climb all its parents. The
  parabolic ones use a class of their own, `BSParabolicCullingProcess` (vtable ID 255528), whose
  `Process` (slot 0x16, ID 108600) is not `BSCullingProcess`'s: a hook on one misses the other. A
  street's own smaller house stands where the interior's room does and shut out the light of its
  window lamps: `OtherSpacesLight` (`MergedCull.cpp`).
- **The frame's order for the sun:** ID 107132 lists it (`shadowLightsAccum`, scene +0x230), fits it
  and jumps to its cull; ID 107133 draws the maps; ID 107023 the light in the air; ID 107140 the depth's
  shadow mask (ID 107141, target 0x12: the sun's full-screen pass at +0x1BF, SE 100423 + 0x140, then the
  lamps, each into the channel its `maskIndex` names). `shadowLightsAccum` is empty in the frame after a
  crossing. The cull gets every cell's nodes 2, 3, 5 and 6, the loose effects and the always-drawn list,
  not the distant land.
- **The light in the air** (volumetric lighting): ID 107023 fills a 3D texture from the volumetric shadow
  maps by compute (constants at ID 414886, 0x180 bytes: view, inverse, three shadow projections, splits),
  the call after the dispatch at +0x328 (SE 100308 + 0x13E), then adds it up along depth. ID 107193
  applies it, 0.75 of it the last frame's: one wrong frame takes ~8 to fade.
- **The view is set again for every part of a frame** (ID 77503, from the State's camera cache): a change
  to the shadow state's view alone doesn't last.
- **`NiAVObject::previousWorld`** is taken over once a frame; +0x109 bit 0x40 makes it the new place, for
  a thing moved without having travelled (motion vectors).
- **Vanilla specular has no N·L:** `pow(N·H, shininess)` times the light, so a surface lit at a
  grazing angle (a low sun on tree needles) glints at full strength. In the world the shadow maps
  hide most of it; drawn without them, it shows.
- **Rain and snow** are one particle shape per weather (`Sky::precip->currentPrecip` /
  `lastPrecip`, under the world scene's "Weather" node), a cube that follows the camera.
  - The precipitation update (ID 26179, SE 25638; from `Sky::Update` and ID 26222) gives the
    emitter (`BSParticleShaderCubeEmitter`, the shader property's `particleEmitter`) density 0 and
    culls the shape unless `Sky::mode` is full: indoors nothing falls, shown or not.
  - Wind: `Sky::windSpeed` (the weathers' `windSpeed`/255, blended) and `windAngle` (radians,
    rolled from the weather's direction and range while `Sky::flags` bit 0 or 1 is set, i.e. on
    every `SetWeather`/`ForceWeather`, even of the same weather) are set by a step
    inlined in `Sky::Update` and standing alone as ID 26234 (SE 25687, `void(Sky*)`, no callers),
    both only in full mode. It sets `Flags::kUpdateWind` when the speed changes; only then does
    the precipitation update hand the emitter the wind (ID 26213 -> 18501:
    `windVelocity` = speed x (cos, sin) of the angle, in world coordinates; skipped when speed or
    angle is exactly 0). `Sky::Update` clears the flag at its end. After a load indoors both are 0.
  - The occlusion map (ID 26175, from `RenderPlayerView` after the shadow masks) is drawn every
    frame indoors too, from the main view's cull roots, as long as the weather has rain or snow.
    ID 26176 switches it (and clears it once).
  - What is drawn into it is asked per shape: `BSShaderProperty` vfunc 0x2D
    (`GetRenderPasses_Occlusion`), where a null list means not drawn (the base class's answer).
    Community Shaders' Skylighting fills its map of the sky through the same function. With a gate's
    two sides in one scene each covers the other: a worldspace has its own copy of the ground round
    its gates (Whiterun's 60 units above Tamriel's as merged), and with Skylighting the land beyond
    had no ambient light (`SkyCoverHook`).
  - The update makes the shape anew (the old one becomes `lastPrecip`) only when `Sky::flags` bit 0
    or 1 is set; `ForceWeather` (ID 26243) sets 1. Its `ResetWeather` (ID 26242) first takes both
    shapes away (ID 26180). The shape comes from `currentWeather->precipitationData` (MNAM): none, no shape.
  - Weathers keep no editor ID at runtime (`GetFormEditorID` is empty); `StreetWeather` reads them
    from the plugins' WTHR groups (22 ms for 209 weathers).
  - Rain writes no depth: a picture put over the main view later covers the rain in front of it.
  - The shape's world bound is a point at the camera: the vertex shader spreads the drops over the
    cube. Drawn by `BSParticleShader` (vtable SE 305811 / AE 255421; `SetupGeometry`, slot 6, only
    sets constants: the draw comes after it, as for the other shaders).
- **Snow is lit again after the world draw:** `BSImagespaceShader::RenderSnowSSS` (ID 107267, SE
  100537; from `Main::RenderWorld` + 0x21D, SE 100424 + 0x1F0) relights the picture's snow pixels
  with a colour picked by the global at ID 391589 (`iSnowSSSColorMode`, 2 by default: the world
  scene's sun light diffuse, `ShadowSceneNode::sunLight`); the SSAO composite (ID 107245) does the
  same with its own mode (ID 391515). Gated by the byte at ID 391105.
- **`BSLightingShader::SetupTechnique` binds default textures** (a 16x16 placeholder) in the
  slots its technique uses. `SetupAndDrawPass` calls it before `SetupMaterial` (ID 107298, vfunc 4),
  which binds the material's; a technique set up again after that (for another fog) leaves the
  placeholder unless the material is set up again too. Land shows it most: all its textures are
  the material's, so it came out black.
- **A technique the game has no shader for isn't drawn:** `BSShader::BeginTechnique` (ID 108328) looks it
  up in the shader's own maps and returns false, and the pass is dropped. Its depth is there all the
  same, from the prepass, and is fogged. The lighting shader has no variant with `kShadowDir` and
  `kDefShadow` for distant objects.
- **Grass and distant trees are lit by the world scene's sun light alone** (`ShadowSceneNode::sunLight`
  of State slot 0, whatever scene is drawn): its `diffuse`, `ambient` and `worldDir`, without its fade,
  the sunlight scale or the directional ambient. Outdoors `Sun::Update` (ID 26352) writes the weather's
  `kSunlight` and `kAmbient` there; indoors they are the cell's. `BSGrassShader` reads them in
  `SetupGeometry` (ID 106685), `BSDistantTreeShader` in `SetupTechnique` (ID 527785), once for all trees.
- **Two-sided at runtime:** setting `kTwoSided` on a shape's `BSShaderProperty` takes effect at its
  next draw. Community Shaders' lighting shader turns the normals of faces seen from behind (fading
  out past ~10000 units), so they are lit as their own side. Load doors' leaves are often modelled
  from the front only (Markarth's Dwemer doors), since their back faced the other cell.

## Light scenes

- **Our own light scene:** a `ShadowSceneNode` built like the engine's (constructor ID 106320, on
  the engine heap) and registered in `BSShaderManager::State` slot 3 with ID 105635. Slot 0 is
  the world, 1 menu 3D, 2 and 3 are free. It must be registered: shaders look scenes up by
  index (ID 105637, slot → fog property), and an unregistered one crashed the first frame.
  Each costs ~3.4 MB of the engine heap (made in a loop and measured by private bytes), most of
  it its sun's shadow light: never freed (LightScene.h says why), they are used again for the
  next space (`LightScene::Retire`, `Create`). `RemoveAllLights` (ID 106338) and `RemoveLight`
  (ID 106332) only queue the lights for removal, and not even that before the scene's first light
  update (the update, ID 106335, sets the byte at +0x300 that `RemoveLight` reads). They leave the
  active lists and their shapes at the scene's next update (ID 106333 per light), which a scene
  not shown never has. So `LightScene::Clear` runs the update itself, before and after
  `RemoveAllLights`, with `disableLightUpdate` set: that skips the update's per-light upkeep (a
  walk of the scene for every light that moved, the cull against the viewer, and dropping lights
  whose `NiLight` nothing else holds). Used again with the removal queue merely emptied, a scene
  kept its last space's lights active (the suspected cause of a crash in
  BSEffectShader::SetupGeometry, ID 107527 + 0x4EA, on a light without its NiLight in the main
  view, 3 s after walking out of Arcadia's Cauldron). The sun and cloud lights are in neither
  active list. A `BSShaderAccumulator` (`Create(0x63)`) costs no measurable memory.
- **A cell's lights:** the attach puts them into the world light scene. They are moved into ours
  (`LightScene::Adopt`). On release, call `RemoveAllLights()` on ours, or walking into the cell
  registers every light twice.
- **Lamps coloured by the weather (external emittance, XEMI)** get their colour from ID 18895, run
  each frame by a job for the player's space only: the base's colour times the source region's
  weather's `kEffectLighting`, times `Sky::currentWeatherPct` (such a lamp is black when a change of
  weather starts). Any other cell's shine in the base's bare colour (`Emittance.cpp` does it for the
  spaces behind doors). ID 18895 can't be called for them: it also sends the cell fully loaded event.
- **Lights are culled and faded against the main camera only.** For another view set
  `BSLight::frustrumCull = 0` and `lodDimmer = 1` on each light before the cull.
- **Directional ambient** is one global, set per frame by `Sky::SetDirectionalAmbientColors`
  (ID 105643). Its raw inputs are at ID 414646 (0x48 bytes), the tint at IDs 390997-390999, the
  fresnel at ID 391000.
- **Sun light and fog:** every `ShadowSceneNode` has its own sun light and fog property.
- **A torch in the player's hand is two lights**, one on each body; that of the body not shown is hidden
  (`GetAppCulled` on the `NiLight`) and still in `activeLights`.
- **No lasting eye adaptation.** The tone map multiplies by `avg.y / avg.x` (ISHDR blend), two
  copies of the frame's average luminance adapted at different speeds: once settled the exposure
  is 1. The byte ID 415053 starts it anew (`Sky::flags` 0x100, set by the player's teleport, ID 40438
  + 0xA3D, and by `Sky::SetMode`): a step in brightness at a gate, taken off there (`Travel`). Interiors and the street are each authored to look right as drawn, so a room seen from a
  sunlit street is as bright as from inside it unless something dims it (`RoomLightScale`).
- **A street in the world scene** while the player is indoors registers one of its lights anew
  every frame. Adopting each into our scene crashed in the world scene's queued removal
  (ID 106335 → 106342).
- **A light's pairs with the shapes it lights belong to the light and the shapes, not the scene**
  (`BSLight::geomList` and each shape's shader property, ID 108283), and so does its culling
  process (`BSLight` + 0x128, 0x30230 bytes; ID 106401 makes one only for a light without, and
  its constructor, ID 76551, builds a 4096-entry free list with an interlocked exchange per entry:
  about half of taking a light in). A `BSLight` moved from one scene's `activeLights` into
  another's goes on as it is, with no update of either scene (`LightScene::Take`, `Give`).
  - **Rooms note their lights unheld** (`BSMultiBoundRoom::lights`, +0x180). A scene's removal
    (ID 106333) takes the light out of them (ID 108301, SE 101308) only while the light's
    `portalGraph` is that scene's own. Left in, the freed light is read by the player's update
    (ID 106350): crash. `LightScene::Take`, `Give` and `Dispose` move lights without looking at this.
  - A scene's removal (ID 106333) doesn't undo them: the light's destructor does
    (`ClearGeometryList`, ID 108285), when its last reference goes. A reference kept past the
    removal and dropped between a frame's cull and its draw takes the light out of passes already
    built (`BSEffectShader::SetupGeometry`, ID 107527, SkyrimSE+155757A). The patched Community
    Shaders did so with the merged scenes' lights, until it let go of them at the end of the frame:
    a crash walking out of Whiterun's gate, the Bannered Mare, Battle-Born Farm (every time in a
    fresh game). `LightScene::Clear` undoes the pairs itself. A shape's light data takes a light
    out (ID 107778) only while its +0x18 is -1; otherwise +0x18 is a partition index: ID 107777
    inserts there and moves it on, and the removal returns without removing.
  - Reparenting a shape's cell out of a scene and into another undoes its pairs, and hanging it in
    a scene makes none: the scene's update pairs only the geometry registered with it (ID 106349,
    as the engine's attach does; lists +0x1C8, +0x1E0). The lights have to walk the scene again
    (+0x190, `LightScene::Refresh`): without, the Bannered Mare's had 80 pairs instead of 1558.
  - The shadow-casting lights have no pairs (`geomList` stays empty): a shape gets them by the mask
    their culls leave in its light data. The shadow mask has four channels: ID 107137 counts
    the lamps from 1 with a sun, from 0 without, and one it reaches at 4 is left out (`maskIndex` 255,
    lights nothing). The order of `activeShadowLights` changes from launch to launch: compare
    brightness over several launches, not loads. The list of accumulated lights (scene +0x230) isn't by
    channel, and `maskIndex` can be dealt out anew after ID 107137.
  - A reference that has its light already gets no new one on its cell's attach (ID 19678 looks at
    its `ExtraLight`); a cell's detach with the unload flag takes the lights away. The world scene
    gets a `BSLight` for a reference's `NiLight` when it has none, within the teleport out.
  - `RemoveLight` (ID 106332) only queues, and does nothing while the scene's byte at +0x300 is 0.
    The update's removal goes by the `NiLight`: a second `BSLight` for the same one, removed from
    the world scene, took the scene's own with it (18 of Whiterun's 53 street lights gone).
  - A shadow-casting light taken in builds culling processes for its shadow maps as well (ID 76551
    again): Belethor's four were ~4 ms in one frame.
  - The engine queues a second `BSLight` for each light of a space within a crossing; when the first
    is active already (moved in as it was), the update only walks the scene again for it. Dropped
    from the queue during the frames after a crossing (`UpdateLightsSpread`).
  - It also puts each light moved in as it was into the queue to walk again (+0x190), all within the
    teleport: 4 ms for Whiterun's 38. With Community Shaders they are taken out and walk 4 a frame,
    the nearest first (`RemoteCell::SpreadRefresh`; no difference in the frames at 22:00). The game's
    own shaders light a shape only by the lights that have walked over it, so there they stay in.
  - The update (ID 106335): the add queue (+0x160; a queued light whose `NiLight` is active already
    only walks again), a queue of lights to walk again (+0x190), the remove queue (+0x178), then
    the new geometry.
- **Taking in a light costs ~0.15-0.3 ms.** `AddLight` (ID 106327) only queues it; the scene's
  light update (ID 106335, per queued light ID 106342 → 106401, shadow lights 106400) builds a
  ~200 KB `BSParabolicCullingProcess` for it and walks the scene for the shapes it lights
  (ID 108282, pruned by `worldBound`). It dedupes by `BSLight::light` (the NiLight), not by
  BSLight. The patched Community Shaders still uses the world scene's per-shape lists (without
  them a room came out ~4% darker); our scenes don't need them.
- **Arriving in a cell queues each of its lights twice** in the world scene (Understone Keep: 306
  for 153). The update takes in the first and, finding the second's NiLight active, walks the
  scene for it again. The teleport (ID 40744 + 0x3D2) and every frame (ID 106337 + 0x2B) call the
  update; after a seamless trip `Travel.cpp` lets it take 32 lights at a time, nearest first, in
  the world scene and in ours (the space walked out of, attached again with its ~150 lights).
- **`ShadowSceneNode::SetPortalGraph` (ID 106385) with a different graph drops every light**
  (`RemoveAllLights`) and both queues. The engine's cell attach (ID 18976 + 0x140) calls it on
  the world scene with the attached cell's graph (`AttachGraphHook` skips it for our attaches).
  It also frees the old graph's list of occlusion shapes (`BSPortalGraph` + 0x10): before the
  skip, every remote attach left the street without its occlusion planes.
- **The world scene's graph must never be null in a frame:** the per-actor cull (ID 40335 ->
  ID 106433 + 0x28) reads it unchecked for every actor in the view frustum. It is set to null by
  `SetCurrentCell` + 0x37C (until the attach installs the new cell's), ID 13317 + 0x78 (walking
  out, the interior's), ID 19170 (an interior's loaded data freed while its graph is installed)
  and ID 20515 (the worldspace's graph released while installed). The attach installs null for a
  cell with no graph, but every interior has one, even with no rooms.

## Culling

- **What straddles an interior's portals hangs in a node of its own** (the parent of each
  portal's `BSPortalSharedNode`, under the cell's sixth child). The main view leaves that node
  out of a cell it culls; the rooms cull it through their portals. A merged interior's rooms cull
  the shared nodes too (`RoomCullHook`). Any other walk that reaches one culls its shapes a second
  time: they go into the view's batches twice, and a batch's pass list runs in a circle (a hang in
  `BSBatchRenderer::RenderBatches`, ID 107642) or keeps freed passes (a crash in ID 107644 drawing
  the sun's shadow map). Seen with a merged interior hung in another interior's room (culled as a
  plain subtree), and with Fort Greymoor's prison merged into the world: in the frames after the
  merge the main view's jobs and the shadow cascades' process (ID 414842) reached its shared nodes,
  ignoring multibounds (likely by the node's place, next). `MergedCull`'s per-object hook lets a merged
  cell's `BSPortalSharedNode` be culled only from its room.
- **That node is left out by its place** (the first child of slot 6), not by what it is. In a cell
  read into memory before its attach, references can have taken the place (Skybound Watch: the node
  was fifth): with the player inside it was culled both ways, and a water plane's freed pass crashed
  the first frame (`BSWaterShader::SetupGeometry`, ID 107365, SkyrimSE+154E1F0).
  `RemoteCell::SharedGeometryFirst` puts it first.
- **The main view's cull** (ID 36643) doesn't walk the scene. It hands each loaded cell's 3D to
  jobs slot by slot, leaving out:
  - slots 0, 1 and 4;
  - the first child of slot 6, an interior's "Shared Portal Geometry", culled through the portal
    graph only.

  `NiNode` and `BSMultiBoundNode` OnVisible aren't called for those nodes. `BSMultiBoundRoom`'s
  (ID 75886) is.
  Slots 0 (people) and 4 (clutter) are drawn from the portal graph's always-drawn list
  (`alwaysRenderChildren`, +0x58): the attach adds them (ID 76139 (graph, node)), the detach takes them
  off (ID 76140, which also shows them). The list's cull skips a hidden node but doesn't look at its
  parents.
- **A city's wall holds occlusion planes that close its gateway:** the land behind it was culled by them.
- **Rooms and shared nodes:** a `BSMultiBoundRoom` (ID 75886) or `BSPortalSharedNode` (ID 76448)
  culls its children only when the process's portal graph lists it or the cull mode is kAllPass /
  kIgnoreMultiBounds.
- **A portal's shared geometry:** `BSPortal::portalSharedNode`; the portals are in
  `BSMultiBoundRoom::portalList`, the rooms in the cell's `loadedData->portalGraph->rooms`.
- **A portal's rectangle:** `BSOcclusionPlane::corners` is all zeros in a loaded cell. The
  rectangle is `translation + rotation * (±size.x, 0, ±size.y)`, in the cell's own coordinates
  (Understone Keep's and Mistveil Keep's portals; size taken as half extents, which is at worst
  too big). `entranceRoom` / `exitRoom` are the rooms on either side; rooms have no names.
- **A room's `worldBound`** can be huge (Understone Keep: radius ~93000, centred half way to the
  origin); its multibound (`QPointWithin`) is the one to test points with.
- **A cell's 3D root is a `BSMultiBoundNode`** whose `worldBound` the engine's update sets from
  its box, not from its children. An interior's box is a flat placeholder at the cell's corner
  (the Warrens: centre (2048, 2048, 0), half size 3072, no height), nowhere near its rooms.
- **Objects outside the rooms** (`BSPortalGraph::alwaysRenderChildren`) hang nowhere in the scene.
  The scene's cull with the graph (ID 106322) culls them one by one.
  - 3D finished after the cell's attach waits in `pendingAlwaysRenderAdds`. It is taken in only
    while the graph is the scene's, so in a cell attached behind a door it never is: most of
    Riften's jail, Mistveil Keep's dais steps.
- **In an interior with a portal graph,** the main view tests what lies outside the rooms against
  the view through the rooms' portals (the process's compound frustum; kIgnoreMultiBounds skips
  that test). A street hung outside the rooms isn't drawn.
  - Listed as always-render with the graph, it is drawn, but then it is also in the sun's shadow
    map, which crashed (EngineFixes' alpha test fix, a pass without a shader).
  - Hung under a room, it is culled with that room's view.
- **Dead ends found while looking for the interior's cull:**
  - The ID 415022 loop isn't a cull: ID 76557 only clears each process's collected geometry.
  - The cull in `RenderDepth` (ID 107139 + 0x710) is the player's skeleton.
  - `ShadowSceneNode` vfunc 0x34 (OnVisible) is never called for the world scene indoors.
- **Occlusion:** the per-object cull (ID 76553, a culling process's vtable slot 0x16) tests an
  object against the process's compound frustum (ID 76821), which holds the occlusion planes and
  boxes of the world scene's graph, unless the cull mode is kAllPass or kIgnoreMultiBounds; then
  only against the view (ID 76564). A room merged behind a street's cliff was hidden by them
  through its doorway (`MergedCull` culls merged cells ignoring multibounds).
- **Faster Objects' Hi-Z** (`SkyrimPrecombines.dll`, `[Occlusion] bHiZ`) culls fade nodes and
  shapes against the post-prepass depth of an earlier frame (3 readback slots), whatever the cull
  mode. A room merged into a doorway whose depth still held the unmasked street behind it lost its
  far walls for 1-2 frames (`kRevealFrames`). The fade-node and bound state is not the cause: all
  fine in those frames.
- **Tree LOD in an interior's room:** the street's distant tree LOD (`BSMultiStreamInstanceTriShape`,
  shader type 9) hung in a room of the interior came into the sun's shadow map (Interior Sun)
  twice now and then: that batch's pass list then led from its last pass back to its first, and
  `BSBatchRenderer::RenderBatches` (ID 107642, from ID 107133) drew it forever. Its shapes never
  pass through a process's AppendVirtual; keeping the LOD out of the shadow maps' culls, or
  `kCastShadows` off on their shader properties, didn't stop it.
- **The main view's culling process** is a `BSGeometryListCullingProcess` (vtable ID 196460, the
  process in ID 415022), not a `BSCullingProcess` (vtable ID 238422): a hook on one vtable misses
  the other.
- **`BSCullingProcess::AppendVirtual`** (vtable slot 0x18) is hooked by SkyrimPrecombines (Faster
  Objects); the original is ID 76556.
- **A switch node's hidden child** (`NiSwitchNode`, a coin bag or mushroom picked or not) is never
  updated: its world transform stays at the origin, and the switch node's bound takes it in.
- **A skinned shape's model bound is empty** (radius 0): its world bound is the union of each
  bone's bound (`NiSkinData` bone data, in bone space) placed by the bone, made anew by the
  animation update. Worked out from the shape's own node after a move, a person's body and clothes
  were culled for one frame, their head (`BSFaceGenNiNodeSkinned`) still drawn. A shape's bones can
  still be null while the person loads.
- **`BSCullingProcess`'s constructor** (AE ID 76551; SE ID 74802, its list in ID 74824) builds a
  free list of 4096 entries in the new object, each pushed onto a lock-free ring of 8192 slots
  (ring at +0x140 + 0x20010, indices from there +0x10004 tail, +0x10008 commit, +0x1000C reserve)
  with two locked compare-exchanges: ~8 ms of the frame walking out of Belethor's, ~2.7 ms walking
  in, for the land's water (ID 32179 + 0xEEF, from `BGSTerrainChunk::AttachWater`), the lights
  taken in (ID 106401) and each new `ShadowSceneNode`. Written directly (`CullingProcess.cpp`):
  0.1 ms.

## The outdoors seen from indoors

- **Distant LOD survives indoors:** Tamriel's terrain manager stays active with its LOD loaded.
  It leaves out what stands in cells that are attached, drawn or not: with the grid kept attached on
  walking in but only nine cells drawn, everything between those and the grid's edge was missing.
  Its land, object and tree nodes are only culled (`SetAppCulled`).
  `GetLODRoot()` is 'LandLOD' (ground and objects); trees ('DistantRefLOD') and water ('WaterLOD') hang
  beside it under its parent 'LODRoot'. One copy for all worldspaces: seen through a gate whose two
  sides are 390 units apart (Riften), far trees jump 3-4 pixels at the crossing.
- **Trees with instances and grass** (`BSMultiStreamInstanceTriShape`) are culled per instance group
  by a box in outdoor coordinates (`OnVisible`, ID 76330, SE 74602). A group has one `isVisible`
  (+0x50), written by whichever cull ran last: outdoors no light culls grass, hung in an interior
  the sun's and the lamps' culls overwrote the main view's answer. Each group seen is one draw call of
  its own (`DrawIndexedInstancedTriangles`, called from ID 107637 + 0x726, SE 100847 + 0x745, and from
  nowhere else).
- **Grass** (`BGSGrassManager`): hangs under `grassNode` (+0x68), `enableGrass` (+0x88) is off
  indoors (ID 15378, SE 15210).
  - Added per cell by a queued job (ID 13277, SE 13137), taken off by ID 15375 (SE 15207);
    `ExtraCellGrassData` stays behind, empty. Going indoors takes it all off (`SetCurrentCell` +
    0x347), arriving outdoors takes it off and queues it again (ID 40744 + 0x1B4). Loading a save
    goes through there too, and needs it taken off: a cell last changed by a plugin stays in memory
    with its list from before the load.
  - Each cell's fades in from 0, at most 0.1 a frame (ID 19180, SE 18694, writes
    `BSGrassShaderProperty::fadeAlphas`, +0x160): a cell never handled starts on the first frame
    outside.
  - No Grass In Objects waits for `refsFullyLoaded` of the cell and all its neighbours in the grid.
  - One shape per kind and block of 12 by 12 cells, whatever the worldspace: a city's grass (Riften has
    its own on its copy of the land outside) went into the same shapes as Tamriel's. `CityGrassHook`
    gives a city shapes of its own. Groups are placed with the shape's *local* transform: only its
    `world` may be changed.
  - The job (ID 15372) may be called off, its cell gone, at any time but while it holds the cell's lock:
    from before it asks for a shape (ID 15383) to its end.
  - Shapes are asked for by the job and by the two readers of files made ahead it calls (IDs 15373,
    15374; SE 15205, 15206). No Grass In Objects with its extended range calls 15374 itself, without
    the job, with a made-up cell (world and coordinates only) for each cell beyond the grid. Since
    2026-12-18 (source 7027f2c) it also asks for shapes (ID 15383) itself, for grass on cliffs in a
    cell whose grass came from a file: in the queued job (`AddCellGrassTask::Run`, ID 13278, SE
    13138) without 15372, or on its own threads without the job, there for cells of
    `TES::worldSpace` only. That is null after loading a save made indoors, still the city's after
    `coc` from it into a house.
- **Below the sky's dome** the picture is filled with `Sky::skyColor[kFogFar]`.
- **The sky stays in the world scene**, but drawn only in an interior that shows the sky: there
  `Sky::mode` is 2 (dome only; the Bannered Mare), elsewhere 1 (interior, the sky's nodes culled;
  Understone Keep in the base game). `Sky::SetMode` (ID 26222, SE 25679; `(Sky*, mode)`) sets the
  mode and culls or shows the nodes for it; the engine calls it on entering a cell. A mod can give
  an interior the sky (Understone Keep had it in the AE test load order; Honningbrew Meadery and
  Elgrim's Elixirs are in dome-only mode there too, portals off).
- **The image space** (`ImageSpaceManager`): `currentBaseData` stays the engine's own while
  `overrideBaseData` is set, indoors and out. At the end of the frame of a crossing it is still
  the space's just left; the next frame's update has the new one. In the Bannered Mare (dome-only
  mode) with Helios it is Helios's indoor weather's, not the cell's (sunlight scale 0.0001, the
  cell's 1); in Belethor's it is the cell's. The sunlight scale multiplies the directional light of
  the space the player is in, nothing else.
  - The override, else the current one, is copied into the manager's data once a frame (ID 105687, SE
    99036), which the world's tone mapping then uses. The menus' 3D (ID 52727) takes an override that
    is set for the menu's own and tone maps its picture with it: an override for the world must be there
    for that copy only (`ImageSpaceReadHook`). Left set, the skills menu had no sky and the inventory
    wasn't drawn at all.
- **The weather's light in the air** (volumetric lighting) has three things the interior lacks:
  - Its values (`BSVolumetricLightingRenderData::GetCurrentRenderData`, 12 floats, copied into the
    descriptor each frame while ID 414914 is set) come from the sky's colour update (ID 26246, SE
    25699, which calls ID 26248), skipped in interior and dome-only mode: indoors they stay at the
    engine's own (ID 107010: intensity 2, density 0.3 / 300 / 15 / 0.3), which show next to nothing.
  - Its colour is the sun shadow light's `light->diffuse` (ID 107017, mixed with the form's own
    colour by its contribution), without the image space's sunlight scale.
  - `Main::RenderPlayerView` + 0x30F runs it only with `bVolumetricLightingEnable` (ID 414913),
    and ID 107023 not when its third argument (ID 415040, the state's interior flag; 0 in an
    interior with Interior Sun) and `bVolumetricLightingDisableInterior` (ID 391215) are both set.
    Community Shaders writes ID 414913 itself, at each change between indoors and outdoors.
- **A reference's looping sound** (a sound marker, a fire: `ExtraSound`) is started when its 3D
  loads or it is enabled (ID 19828: `GetSoundHandle`, `SetPosition` at the reference's own place,
  `Play`) and released when unloaded, not per frame; the distance to the listener does the rest.
- **Weather sounds** play in full and dome-only mode only, through the whole space.
  `Sky::SetMode` drops the sky's sounds (ID 26290, a hard stop) and builds the current and last
  weather's again (ID 26264, flags 0x80A, 0xA for thunder; `Sky::skySoundList`, entries of 0x28:
  handle, weather +0x10, type +0x18, sound form +0x1C). The sky's sound update (ID 26235, SE 25688)
  stops them in interior mode, else sets each one's volume through ID 26217 (SE 25674,
  called only from there, at +0x406 and +0x53E in every AE build, SE +0x415 and +0x557;
  `(SkySound*, float)`: builds the handle if invalid, fade-in play over 1 s, `SetVolume` on a
  change). Rain's volume: the current weather's `(pct - begin) / (1 - begin)` past its
  precipitation begin, the last weather's `1 - pct / end` (begin, end = byte x 0.0039176475, end
  + 0.001). So walking out, the outdoors' sounds restart from silence over a second.
- **A sound's conditions** are judged on the player when the sound is built
  (`BGSStandardSoundDef::DoResolve`, ID 21324, from `GetSoundHandle`), not while it plays. Audio
  Overhaul for Skyrim keeps outdoor rain and wind to `IsInInterior == 0` (function 300), Reverb
  Interior Sounds Expansion adds muffled rain with `IsInInterior == 1`: indoors the sky's outdoor
  rain doesn't play, whatever its mode.
- **The street can stay attached** when the player goes in (the grid's nine cells).
- **Animated references are run only in the player's cells.** TES (ID 13325) does it each frame
  for the interior the player is in, or else for the grid's cells. A cell's animated references
  are `LOADED_CELL_DATA` +0x40 (added on 3D load by ID 19419 for references whose 3D has the BSX
  "animated" bit, removed by ID 19420), filled in any attached cell. Per frame the engine runs
  their animation graphs (ID 18900, `UpdateAnimation`) and, through ID 18891 / 18875, ID 18894:
  the fade check, a visible-room check, then `UpdateSelectedDownwardPass` of the 3D with the
  frame's time (ID 400333) and flags 2, which runs the controllers. The particle systems are not
  simulated there: the update returns flag 0x100 for a 3D with some, and ID 18894 then queues it
  (ID 19366, SE 18952; at most 200 a frame) for jobs that simulate them (ID 19387 per object).
  ID 18894 skips the references of a room merged into the street; the selective update plus that
  queue run them (`RemoteCell.cpp`, `AnimateReferences`). Without the queue a merged room's fire
  had no flames: the particles stayed where they were at the merge, and their bounds there (in the
  interior's coordinates) left them out of the native backend's doorway cut.
- **Candle flames** are not shapes of their cell: every candle loaded feeds one particle system
  of the game's (`BSMasterParticleSystem`, `mpscandleflame01.nif`, no parent, at the origin), its
  add-on node (`BSValueNode`, `associatedObject`) listed in the system's `emitterObjs`. Each update
  the system drops the emitters only it still holds or that are hidden themselves (ID 76896; a
  hidden ancestor doesn't count) and emits from the nearest ones (ID 76893). One shape holds the
  flames of both sides of a doorway, so it is never masked (`IsSharedFlames`). Hiding a cell or
  masking its shapes leaves its flames burning; `MergedCull` takes the unseen candles of a merged
  room off the list and puts them back, and those of every cell kept attached but not drawn
  (`SetUnshown`): a room kept out of sight lies at its own coordinates, and its flames burned in
  the interior the player is in (Arcadia's Cauldron's in the Bannered Mare). Bridge `flames` lists
  the emitters with their owners.
- **`ShadowSceneNode::particleNodes`** (+0x1C8) is only a queue: the light update (ID 106335)
  pairs each new particle node with lights and empties it every frame. It doesn't animate.
- **Particles live in world coordinates** (`isWorldspace`), divided by their system's world scale: their
  system moved, they stay. To move them (`ParticleTravel`): positions (`NiPSysData` +0x30); a strip system's trail points too
  (`stripData` +0xA8, a ring per particle); the inherited velocity's last position (+0x38 of ID 75540's
  modifier; not divided). Births (`AddParticle`, slot 0x29, one less than CommonLib's comment) come in a job of their
  own, before or after the system's update of the same frame.
- **`BGSTerrainManager` layout:**
  - `updateNodes` are the level-32 nodes.
  - A node's `children` (+0x30) points to its 4 children inline, 0x50 apart, not to pointers.
  - The low 12 bits of `nodeState` hold one nibble per layer: terrain 0x00F, objects 0x0F0,
    trees 0xF00. The values are 2 none, 4 shown, 8 split into the children.
  - Object layers live on the level 16, 8 and 4 nodes, so a level-32 node without one is normal.

## SE 1.5.97 against AE 1.7.104

Found porting the plugin; each was checked in the code of both.

- Mostly the same code at different offsets. Where the compiler inlined differently:
  `BGSTerrainManager::Update` (SE 31017 / AE 31802) calls the node placement (31041 / 31828) once,
  where AE calls it three times; SE has the placement's body (a call to 31048 / 31835 with flags
  7 or 0x27, then three vcalls) inlined at the other two places.
- `Renderer::SetRenderTarget` AE 77453 is SE 75646, a wrapper that passes the Renderer object
  (ID 524907, AE 411393) and jumps to 75654. CommonLib pairs 77453 with 75654, which takes `this`
  in rcx; AE's 77453 ignores rcx and loads 411393 itself. Either way the object a caller passes is
  unused.
- Player layout: the actor cull's drawn bits at +0x274 (AE +0x27C); the teleport's queue at
  +0x640 and its valid flag at +0x682 (AE +0x650, +0x692). TES's worldspace at +0x140 (AE +0x148).
- `bhkWorld` is 0xC600 long before 1.7.99 (SE, AE 1.6.353, 1.6.1170), 0x108 less than from there on in
  front of its last fields: the active flag at +0xC5F9, not +0xC701. Set at the later place, it was a
  write past the object's end.
- Same in both: fog property fields (+0x38..+0x88), task pool (vfunc 0x80, +0xE0, +0xF0), the
  grid array (+0x10 size, +0x18 cells), ShadowSceneNode allocation 0x308, the Havok step call
  (`call [rax+0x190]` at +0x18 of SE 18440 / 18466), the actor cull's first 19 bytes, culling
  process vtable slots.
- ID 19384 (SE 18972), the reference fade update, takes the reference's 3D
  (`TESObjectREFR::Get3D2`, vfunc 0x70, at every call site), not the reference.

## AE 1.6.1170 against AE 1.7.104

- A renderer texture freed (ID 77322, the Renderer's vfunc 0xE0 when the count at +0x20 drops to
  0) Releases its D3D texture (+0), +8 and view (+0x10) twice from 1.7.99, once on 1.6.1170, 353
  and SE; its makers (77538 for a DDS file, 77302 for a view on a target) take one reference each.
  Direct3D mostly destroys an object at the first Release, and the second hits freed memory (once
  a crash at +0x77, rax 0). A view it doesn't destroy at once goes to -1 and stays forever: the
  street's textures drawn through a doorway, freed after a save load (not bound on the immediate
  context), kept 1-2 GB a load. `InstallTextureReleaseFix` jumps over the second round. Engine
  textures die through a ring of 32 lists emptied one per call from the main loop (ID 76079).

- Same IDs (all of the plugin's exist in 1.6.1170's table); 5 of 33 hook sites at other offsets
  (`Hooks::Offset`), the rest identical, and so are the byte patterns the plugin checks.
- From 1.7.99 the player's runtime data sits 8 bytes later (CommonLib's
  `RUNTIME_SSE_1_7_99`): the teleport's queue at +0x648 and valid flag at +0x68A on 1.6.1170.

## AE 1.6.353 against AE 1.6.1170

- Same IDs; 5 of 36 hook sites at other offsets (the terrain update's placement calls, Main::Update's
  end-of-frame call), the rest and the byte patterns the plugin checks identical.
- Before 1.6.629 references are 8 bytes shorter, so the player's offsets are SE's: drawn bits at
  +0x274, teleport queue +0x640, valid flag +0x682.
- TES's worldspace is at +0x140 before 1.6.1130 (CommonLib's TES split), +0x148 after.
- PlayerCharacter's `BSTEventSource<BGSActorCellEvent>` is at +0x2D0 as on SE (0x58 each, then
  death +0x328, position +0x380); CommonLib's `AsBGSActorCellEventSource` says +0x2D8 for every AE
  before 1.7.99. Through it, `AddEventSink` spun forever on a lock word that wasn't one: the game
  hung before the main menu.
- `BSGraphics::State`'s runtime data starts at +0x60 as on 1.6.1170 (Halton points at +0xC4,
  dynamic resolution ratios at +0x104); CommonLib's `GetRuntimeData` takes SE's +0x58 before
  1.6.629 and reads a Halton point (5/9) as the width ratio.
- SKSE 2.1.5 refuses a declaration with `kVersionIndependent_StructsPost629`; SKSE 2.2 refuses one
  without it on 1.6.629+ unless it says no struct use (`kVersionIndependentEx_NoStructUse`). One DLL
  for both declares no struct use, as Community Shaders does.
