# Changelog

## Latest

## 0.11.0

- **Loose things pass through open doorways.** A thing thrown, dropped or rolling into the doorway
  of a room or street shown behind it (not a city gate) comes out on the other side and moves on
  there; one thrown into a room is seen landing in it.
- **What the player holds comes along through a door** (the grab key), still held on the other
  side, and can be held out through an open doorway and let go there.
- **The installer's patch for Community Shaders is for 2.0.1 instead of 2.0.0-pr3286.**
- Open Shaders patch: distant trees seen through a doorway from inside are lit by the outdoors'
  light instead of the interior's, which left them black.
- Walking out of a building is a shorter hitch: ~48 ms instead of ~55 (Belethor's), and the first
  walk out after loading a game ~72 ms instead of ~89; the cells at the edge of the loaded area come
  in over the next frames.
- No wrongly lit frame on walking through a door (the street flat and bright without shadows, a
  room dark in the street's haze): the view before the step is shown one frame longer instead.
- People in a room seen through a doorway, or walked into, are no longer drawn as a head without a
  body for a frame.
- With Image Based Lighting (the Community Shaders, Bottled Shaders and Open Shaders patches),
  walking out of a building the street keeps the light it had through the doorway instead of going
  dark for a few frames (the weapon in hand black, then blue): it changes once the reflections
  have caught up with the outdoors.
- The game no longer crashes on saving (or any other moment a room behind a door is let go of)
  inside a building with a small interior cell buffer (`uInterior Cell Buffer`):
  the building the player stood in was unloaded.
- Walking out of a building soon after loading a game inside, the street's hanging signs no longer
  fall and its carts no longer lose their wheels (seen in Winterhold).
- The open doorways of Nordic barrows with the small iron double door show the barrow behind
  instead of standing black or dark (Shroud Hearth Barrow), from outside and from inside.
- The game no longer crashes loading a save while a room is shown behind a door, in the camera's
  collision with that room.
- The game no longer hangs on a trip with a loading screen (moveto, coc, fast travel, a door taken
  the engine's way).
- The game no longer crashes walking out of a building within seconds of loading a game inside,
  nor by the sea (Winterhold's Frozen Hearth) the first time after loading a game inside.

## 0.10.1

- The log names the Skyrim and SKSE versions the game runs, at its top.
- The game no longer stops at startup when another mod has hooked the engine's culling first
  (`EXCEPTION_BREAKPOINT` in SeamlessSkyrim.dll); both run, and the log names the other mod.
- The game no longer stops at startup, new in 0.10.0, when another mod has hooked the sky's
  weather sound volume.

## 0.10.0

- The game no longer hangs, now and then, as a room comes into an opened doorway.
- Indoors, the street's rain is heard through an open doorway: as loud as outside in the doorway,
  fading deeper into the room and as the door swings shut. With Audio Overhaul for Skyrim's
  outdoor rain too.
- Loose items seen through a doorway are no longer, rarely, found in a pile somewhere else after
  walking through (a College balcony's tables in the yard).
- The distant mountains seen through a city gate stand in the haze again, after a room near the
  gate had been shown through its doorway.
- The third-person camera goes through an open doorway behind the player, into the room from the
  street or out into the street from indoors, stopping at what stands there, instead of being
  pushed up against the player as if the doorway were shut.

## 0.9.4

- With Precision loaded the game no longer stops at startup when another mod has patched the
  physics step.
- A room coming into a doorway no longer shows the sky through its missing back walls for a frame
  or two with Faster Objects' Hi-Z occlusion: its picture stays three frames longer, then fades
  out over the room as meant, instead of vanishing the moment the room was merged.
- Markarth's Warrens is drawn through its doorway in the mines again, instead of the sky.
- A room keeps its doorway picture until it is merged: Dragonsreach no longer shows a flat, too
  bright copy of the hall for the seconds between loading and merging.

## 0.9.3

- Rain and snow through a doorway fall by the street's wind instead of straight down.
- With several doorways open, the light through each is measured without the others in it, and a
  doorway no longer takes the light and fog of the room shown there before.
- The open door's menu sliders are translated.
- Hooks will now exit instead of silently failing.
- Fixed geometry missing after quickload.

## 0.9.2

- A locked house's door can be opened from inside and walked out of without a loading screen:
  the space behind it shows once the player uses it, it no longer stands open by itself when set
  to, and outside it swings shut behind them and stays locked (the Smelter Overseer's House).

## 0.9.1

- The light through an open street door no longer runs away and turns the screen white: at night
  on Bottled Shaders the rooms seen from Whiterun's street and the ground at their doors no longer
  glow, and the light stays as bright as the street looks. A room's own light no longer falls out
  onto the street, which fed that loop.

## 0.9.0

### Support

- **The installer's patches are for Community Shaders 2.0.0-pr3286 instead of 2.0.0-rc.2, and
  Bottled Shaders 2.0.7 instead of 2.0.3.**

### Walking through doors

- **Indoors too, the rooms behind the nearest other doors stay loaded and their open doorways
  show the real rooms, beside the street seen through the door out.**
- **The view and the body no longer jump in the frame of arrival**: the player comes out exactly
  where they walked to, and a street door can be backed into.
- Walking back through Whiterun's gate works a second after leaving instead of after ~4 s, and
  the frames of walking through the gate or into and out of a shop are about half as long.
- Running into a shop's open doorway before its room has loaded no longer shows the wooden panel
  behind the door: the player is held at the doorway until the room is there.

### Light through doorways

- **The street's light through an open door is as bright as the street looks through it, and
  follows the weather**: the entrance lit by day, dim at night and in fog, falling off gently into
  the room from the doorway.
- At night the ground just outside an open door is lit like the floor just inside, and a room's
  own light falls out onto the street.

### Doors

- A door opening or shutting stays the door on the player's side, swung whole across the doorway,
  instead of turning into the far side's door at the first and last frame of every swing.
- Behind the journal, the inventory and the wait dialog, doorways keep their pictures instead of
  showing the wood.
- An open door that sticks into its doorframe can be moved clear of it in the door menu.

### People

- NPCs walk through every open doorway that shows its room instead of popping across.
- NPCs in the street seen from indoors no longer fall through it far from the map's centre (the
  College of Winterhold's yard).
- NPCs walking through an open seamless door no longer sound it opening, and one opening a shut
  door sounds it once instead of twice.

## 0.8.0

### Walking through doors

- **Walking into a building, the street and the rooms behind its other doors stay loaded: a
  neighbouring room is back in its doorway the moment you walk out.** The building you leave or
  enter stays loaded as it is, and its lights no longer go out and come back.
- **The hitch when walking through a street door is much shorter**: the street's lights and
  people are kept as they are instead of being made anew or moved through the physics world, and
  walking out no longer stalls for up to 180 ms at times. The first walk out after loading a game
  is shorter too.
- After walking in through a city gate, the land outside loads for the view back without one
  long frame.
- The player can walk out of a building whose own wall closes the doorway well in front of the
  door (Whiterun Stables) instead of being stopped short of it.

### Without Community Shaders

- **The street seen from inside a building is textured and lit as outside**: its ground is no
  longer black, it is lit by its own lights instead of the building's lamps by the door, snow is
  lit by the street's sun, and rain and snow fall in the street and not in the room.

### Doors

- People on a street seen from inside a building walk instead of jumping a few metres every few
  seconds, also after walking in.
- Looking into a building through one door, the picture of its other open door no longer stands
  in the room as a black panel (the Drunken Huntsman).
- Mist, glow and particles in front of another door's doorway picture are drawn over it instead
  of being covered by it.
- Candle flames of a room behind a door no longer burn in the air of the player's space (the
  Arcanaeum's in the Hall of the Elements).

### Installer and shader patches

- In Vortex the installer no longer preselects "None of these": it asks which shader mod you use.
- The Community Shaders 1.9.1 patch locks its tables of PBR materials, which threads could
  corrupt while a street or room loads (Community Shaders' own later fix).

## 0.7.3

- **Open Shaders 2.23.1: the installer offers a patch for it, and in MO2 picks it when Open
  Shaders is installed.** Rooms behind doors are drawn into the street with it.
- From inside a building, an open doorway across a foggy street sits in the street's haze
  instead of standing out black.
- Walking from an open street door to another door, it swings shut before the next door's street
  loads, and opens again if you turn back.
- Loading a save after a street was shown behind a door no longer crashes.
- Taking a trapdoor into a room shown behind another door no longer leaves a black screen (Fort
  Greymoor's prison), and tilted trapdoors such as Ilinalta's Deep's open again.

## 0.7.2

- Inside a building the street's daylight falls in through the open door onto the floor and
  walls of the entrance.
- No crash from water added after a loading screen.

## 0.7.1

- Trapdoors and hatches stay ordinary doors with their loading screen instead of being made
  seamless, and the door menu names them as a trapdoor.
- People across the street seen from inside a building stay drawn instead of vanishing and
  reappearing every half second.
- Without Community Shaders, the street seen from inside a building has its sun shadows instead
  of lying in flat light.

## 0.7.0

### Support

- **Bottled Shaders 2.0.3 and Community Shaders 2.0.0-rc.2: the installer offers a patch for
  each next to the one for Community Shaders 1.9.1, and in MO2 picks the one that fits the
  installed release.** It no longer offers the Community Shaders patch to Bottled Shaders users.
- **Runs on Skyrim AE 1.6.353 (SKSE 2.1.5), which refused to load the plugin.** A doorway's
  picture there shows in its doorway instead of floating beside it.
- The in-game menu is in French, German, Italian, Spanish, Polish, Russian, Japanese and Chinese
  when the game is. Other languages: see "Translating the in-game menu" in the README. A
  translation with a mistake in a text leaves that text in English instead of crashing the menu.

### Doors

- **A room seen through a door from another interior looks as it does from inside, its tone
  blends across the doorway, and the two rooms light each other through it.**
- A seamless door's prompt says "Open Door" and "Close Door" instead of naming where it leads,
  and changes as soon as the door is used.
- The street seen from inside a building is lit by the sky as outside, instead of darker and less
  blue until walked out into.
- Fires and other particles in a room seen from the street burn and move instead of standing
  still or missing.
- A door set to always open stands open even before its doorway has a picture, showing an
  almost black doorway until the room behind has loaded.

### City gates

- **Walking out through a city gate takes the player out, instead of stopping them short of the
  gate or sending them straight back in.**
- Running back into a city right after walking out of its gate takes the player into the city,
  instead of onto the land mounds of its low-detail copy outside or through a loading screen.
- Walking behind or above a gate's opening, in line with it, no longer takes the player through
  the gate with a loading screen.

### Fixes

- People in a room or street walked into stay solid instead of fading in after the crossing.
- With frame generation on, walking through a doorway no longer shows one smeared frame seen
  from another place.
- Walking out of a shop no longer flashes the shop door's prompt for a frame.
- With ENB, the city seen through its gate has clean shadows instead of faint lines of the
  outside's low-detail city printed over them.
- Without Community Shaders:
  - looking at Whiterun's gate from outside no longer crashes the game;
  - the street seen from inside a building and the city seen through its gate have their sun
    shadows instead of lying in flat light, and those shadows no longer flicker;
  - bushes, grass and leaves seen through a gate or in a doorway's picture have their cut-out
    shapes instead of showing as solid cards;
  - a room seen through its doorway no longer loses random shapes for a frame.

## 0.6.1

### Fixes

- **Cave mouths and other automatic load doors take the player through again (with the game's
  fade, as without the mod). The HUD and menus no longer disappear until a game is loaded.**
- An automatic door in a street shown through a doorway no longer takes the player through
  from inside the building (AE 1.7.104 only).

## 0.6.0

### Doors

- **NPCs cross an open doorway with their walk animation at their own speed, and continue to
  their destination instead of stopping at the door.**
- Doors swing with their own `Open`/`Close` animations; the scripted bounce is gone.
- Exterior doors seen from inside stay shut until the exterior is loaded, then swing open on
  the live view. The captured picture of the exterior is removed.

### City gates

- **Until it loads, a gate shows the current worldspace's LOD city instead of a captured picture.
  Fixes the brick wall in Solitude's gate.**
- Shadows seen through a gate match the city's own at any distance.
- The worldspace behind a gate loads from 4000 units (was 750), and a gate is prioritised over
  the doors around it. A house door still wins when walked up to.
- A gate pair's view is scaled by the ratio of the two doorways, and only when both sides are
  the same mesh more than 1% apart. Whiterun's gate is placed 10% larger on the city side; its
  far arch no longer sits offset.
- A gate's leaves swing in the same direction as the far gate's seen through it, and finish
  swinging before the gate is released.

### Performance

- Persistent references' 3D loads on the engine's model loader thread instead of the main
  thread: attaching at Whiterun's gate takes 21 ms instead of 79.
- After a crossing, light scenes take in 32 lights per frame for 30 frames: the frame after
  leaving Understone Keep takes 30 ms instead of 96.
- The exterior's cells and land are read while the player is still inside: no 200 ms hitch on
  the first walk out after loading a save.
- The portal pass is scissored to the doorway's screen rectangle: 2.35 ms of GPU time instead
  of 3.96 at Solitude's gate.
- A merged room's actors are listed once instead of every frame; the list grew without bound.

### Fixes

- **Items dropped in a room no longer vanish after walking out and back in.**
- A door's 3D is cloned from a loaded door of the same model, and inherited what the portals
  had changed on it. Clones are now made from the unmodified state:
  - doors keep leaves, handles and collision after loading a save inside a building with open
    doors;
  - interior doors loaded while a building with the same doors was merged into the street no
    longer have their collision misplaced.
- Whiterun's gate: the capture built a plain door's shape instead of the gate's, so it re-ran
  every other frame and the view lagged a frame.
- Whiterun's gate: guards fell through the road. Far-side collision is removed from the
  passage only where its bound's centre is on the player's side of the doorway.
- The exterior's image space no longer applies a few steps past a shop door's plane (blue
  tint); it blends in only at the doorway or inside.
- The doorway just crossed shows its space as soon as it loads, without a fade.
- An always-open exterior door is open on the first frame after entering the shop.

## 0.5.0

### Doors

- **Doors open when you use them, without a loading screen, and shut when used again or a few
  seconds after nobody stands in them. They no longer open as you walk up.**
- Doors swing with a bounce off their stop and frame, and play their own sounds.
- NPCs open shut doors on their way through and walk straight through open ones.
- New setting **Doors** (in-game menu, `iForceDoors` in `SeamlessSkyrim.ini`): as set per door,
  every door open (locked ones too), or every door shut until used.
- Walking into an open doorway before the space behind it has loaded takes you through with a
  loading screen instead of holding you at the threshold.
- Door tunings made in the in-game menu are kept in `SeamlessSkyrim_Doors_User.ini` and survive
  updating the mod.

### City gates

- City gates swing open and stand open.
- A gate shows its doorway picture from any distance until the city behind it has loaded,
  instead of the low-detail copy of the city.
- Pictures of gates and double doors are sharper: each is taken in the doorway's own shape.
- Walking back through a gate you just came out of no longer leaves you in the low-detail copy
  of the city.

### Looks

- **Rain and snow fall in the street seen through a doorway or a city gate.**
- A doorway's view is as sharp and smooth as the scene around it with upscaling or TAA, and
  follows the camera when turning.
- The outdoors seen through a door has the sun's shadows: trees behind a city gate no longer
  glint in the low sun where cliffs and mountains shade them.

### Fixes

- The Ratway's doorway no longer shows Riften's canal.
- A door placed at a different size on each side looks like one doorway.
- Riften's arched doors leave no hole in the wall.
