# Events mods see

What scripts and other mods' DLLs are told when the player walks through a door without a loading
screen, against the game's own trip. A space behind a door is attached by the engine's own
functions (ENGINE.md, Cells and spaces), so its events are the engine's, only earlier; the
crossing is the engine's door teleport with parts skipped (`Travel.cpp`).

Checked means read in the disassembly or seen in the log; the rest follows from which engine
calls run and is marked.

## As in the game

- The player's change of cell (`BGSActorCellEvent`, ID 19411 -> 40466, to every sink), and what
  the teleport (ID 40744) sends with it: location change (`OnLocationChange`, quests started by
  the story manager), `PositionPlayerEvent`. Not traced one by one: the teleport runs unhooked
  there.
- Every event of a space the engine attaches or detaches itself: a room that wasn't shown behind
  its door (locked, not loaded in time, portals off), trips with a loading screen.

## Earlier than in the game

A space shown behind a door is attached while the player is on the other side, and its people
are in high process: everything in it happens with the player elsewhere.

- Cell attached (`OnCellAttach`; `TESCellAttachDetachEvent`, one per reference: ID 19187 ->
  19362, checked) and 3D loaded (`OnLoad`; `TESObjectLoadedEvent`): to every sink, when the
  space comes up behind its door.
- Packages, scenes, trigger boxes, furniture, activation by NPCs: as they happen in there. None
  is repeated when the player arrives.
- Its detach (`OnCellDetach`, `OnUnload`) on a trip of the engine's own out of the player's space
  (a script's or the console's move, `coc`, fast travel): right before the trip, before the
  loading menu opens. Likewise before a save is loaded and before the world is torn down for the
  main menu.

## Sent again by the plugin

On arrival in a space that was already attached, the engine's attach is skipped
(`RoomAttachHook`, `RoomFinishHook`; the street's cells handed over, `GridAttachHook`,
`GridReadyHook`). Papyrus alone is told again (`TellScriptsOfArrival`: `SkyrimVM`'s own sinks
called directly), so that a script looking for the player on attach finds them:

- Cell attached and, for a reference with 3D, 3D loaded: every reference of the room walked into,
  in the crossing's frame (the Frozen Hearth: 362 references, under 1 ms); every cell of the
  street walked out into, spread over the next frames at 0.5 ms a frame (Winterhold: 26 cells,
  6679 references, 10 ms if sent at once).
- Cell fully loaded (`OnCellLoad`; `TESCellFullyLoadedEvent`) when the engine has sent it for that
  cell before. The engine sends it once, when a cell the player is in has all its references
  loaded (ID 19146): never for a space behind a door, so the first time is the engine's.

So a script gets attach and load twice with no detach between. Other mods' DLLs get them once,
at the door: told again, DynDOLOD and others did their attach work a second time (~10 ms).

## Later than in the game

- Cell detached and 3D unloaded (`OnCellDetach`, `OnUnload`; ID 19188 -> 19362) for the space
  walked out of: when it is let go (far from its door, or pushed out by a nearer one), not at the
  crossing. Its people stay in high process until then. Not sent at the crossing on purpose: a
  script that deletes or disables on detach would do so in view through the doorway.

## Never

- The loading menu's open and close (`MenuOpenCloseEvent`, Papyrus `OnMenuOpen` / `OnMenuClose`
  for "Loading Menu"): no loading screen is shown. SMP's sinks alone get an open and close after
  the crossing (`ResetClothPhysics`); sent to all, FasterTextures did its loading-screen work on
  every trip.
- The autosave on travel (`TravelAutosaveHook`).
- What closing the loading screen does besides (ID 13363 with show false: UI messages, the
  terrain manager's update, the save manager's queue, ID 35772; checked, no script event among
  them).

## Not looked at

- `OnAttachedToCell` / `OnDetachedFromCell` (`TESMoveAttachDetachEvent`): whether the engine's
  cell attach sends it, and so whether arrival should.
- The fader menu's events.
