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
- The player's use of a door (`OnActivate`; `TESActivateEvent` and the door's activate children,
  sent by ActivateRef before the door's own Activate, checked): it opens or shuts a seamless door
  instead of the trip. A door blocked by a script (`BlockActivation`) isn't seamless while
  blocked: shut, not opened by NPCs, the use goes to the scripts alone as in the game.
- A door whose far side can't be shown (its far door disabled or without 3D, its space not
  attached) or that isn't open 5 s after its use, used while the player stands at it: the engine's
  trip with its loading screen, everything as in the game.

## Earlier than in the game

A space shown behind a door is attached while the player is on the other side, and its people
are in high process: everything in it happens with the player elsewhere.

- Cell attached (`OnCellAttach`; `TESCellAttachDetachEvent`, one per reference: ID 19187 ->
  19362, checked) and 3D loaded (`OnLoad`; `TESObjectLoadedEvent`): to every sink, when the
  space comes up behind its door.
- 3D loaded alone, earlier still and for rooms never looked into: a room behind a nearby door,
  shut or not, is read into memory beforehand (`Preload`, the engine's own
  `bPreloadLinkedInteriors` path), `[Portals] iPreloadedRooms` of them. Not attached: no
  `OnCellAttach`, nothing runs in it. Pushed out of the buffer it unloads (`OnUnload`).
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

Walking through a door the player didn't use for this trip (it stands open, an NPC opened it, its
picture walked into): the player's activation of the door, once per trip, at the crossing
(`TellOfWalkThrough`): `TESActivateEvent` to every sink (`OnActivate`), then its activate children.
A use that opened the door, or one of a door standing open while the player stayed at it, already
sent it: nothing more. Checked: one event per walk through, used or not. A use that shuts a door
(one opened by a use, or set to stand open always) sends its activation too and counts for no trip.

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
- For a walk through without a use, what ActivateRef does after the door's Activate: its notice
  (ID 20053 -> 20037, listeners not looked at) and the end of the player's invisibility
  (`Actor::DispelAlteredStates`).
- Attach and detach (`OnCellAttach`, `OnCellDetach`) of the street cells beyond the shown ones
  that are attached for a moment to read their models ahead (`RemoteCell::Prewarm`,
  `QuietAttachEventHook`): at Belethor's 16 cells, 1590 references each way. Their 3D is loaded
  and unloaded without `TESObjectLoadedEvent` (checked, none counted).
- A door's activation (`OnActivate`) by a fighter or a follower put through a doorway, its door open
  or shut, after whom they fight or follow (`Sight`: the door's Activate alone, not ActivateRef). As in the game, where a pursuer
  is moved by the player's trip. Likewise one who comes after its side was let go (`PutThrough`, a
  MoveTo). That one's fight ended with its side and starts again on arrival, so combat state
  changes are to be expected in between (read off, the events not counted).
- Anything on saving: the spaces shown and kept stay attached (until 0.11.2 each save detached
  and attached them again, ~1860 events each way indoors with the street shown).

## Not looked at

- `OnAttachedToCell` / `OnDetachedFromCell` (`TESMoveAttachDetachEvent`): whether the engine's
  cell attach sends it, and so whether arrival should.
- The fader menu's events.
