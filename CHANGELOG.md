# Changelog

## Latest

- No invisible wall through the market near a city gate (Windhelm).

## 0.22.2

- No invisible walls in front of dungeons with an outdoor area of their own (Darkwater Pass).
- No crash on coming to the door of a dungeon with an outdoor area of its own (Red Eagle Redoubt).

## 0.22.1

- **The Community Shaders 2 patch is for 2.2.2** (was 2.1.5).
- No crash outdoors with No Grass In Objects when it adds grass on cliffs to grass loaded from its cache.
- Open Shaders' menu says 2.29.0 with our patch, instead of 2.23.1.

## 0.22.0

- **Edit a doorway with the mouse**: press F8 in front of a door to move, resize and turn it on the
  screen, separately for inside and outside, with undo. Needs SKSE Menu Framework.
- Without Community Shaders a doorway can also be an arch, an oval or a shape of seven points, tilted.
- Rocks that block a doorway can be hidden for that door, and others left whole in front of it.
- Cave mouths without a door can be walked through without the fade to mist (experimental, off; switch
  it on in the in-game menu).
- More of the outdoors can be loaded behind a door, up to 7 x 7 cells instead of 3 x 3 (in-game menu).
- Brightness changes gradually at the step through a doorway.
- The language of the in-game menu can be picked from a list at the top of its pages.
- No crash in the Ragged Flagon as the quest "Loud and Clear" begins.

## 0.21.0

- **Enemies come after you out of flooded rooms**, instead of stopping dead at a floating bucket or barrel
  (Fort Greymoor's back entrance).
- **No gap below the ground outside, and no drop at the step through**, where a building's two doors stand
  at different heights in their floors (Cracked Tusk Keep's main door, Shroud Hearth Barrow).
- Septimus Signus's Outpost, the well at Fort Greenwall and the sewer hole high in Fort Sungard's wall keep
  their loading screen, like trapdoors: they are climbed. Fort Sungard's can be used from outside again.
- The haze and light in the air outside is seen through a doorway from indoors too, instead of
  appearing at the step out (Community Shaders 2.1.5).
- A river or a fire is heard through an open doorway and carries on across the step through,
  instead of stopping there; it fades out within a few steps from the door.
- Trees, houses and rocks further off are no longer missing from the view out of a building after walking
  in (Honningbrew Meadery: the farm's tower).
- Rooms with several shadow-casting lamps no longer lose the light of one while a door to the street stands
  open (Belethor's; not with Open Shaders, which never had this).
- A door set to always open can be shut: use it, and it stays shut until you use it again.

## 0.20.0

- **Enemies come after you through a door between two rooms from across the room, and several at once**,
  instead of only when they are right at the door (Fort Greymoor's prison).
- **People walk through a city gate next to each other, over its whole width**, instead of all going to its
  middle, vanishing there and standing behind it for a few seconds.
- Followers standing in your way in a doorway come after you at once, instead of up to 8 seconds later.
- Someone a mod or a spell moves away from an open doorway is there at once, instead of sliding over from
  the door.
- No crash or freeze when a room with people in it loads behind its door (Fort Snowhawk).
- No crash a few seconds after loading some saves made indoors (Sleeping Giant Inn, Riverwood).
- No crash when a spell such as Firebolt flies through an open doorway indoors.
- No plain grey ground outside when you look out through a doorway, and no blurred ground for the
  first moments after you walk out (Community Shaders 2).
- **Shorter wait at a building's door when its inside hasn't loaded yet**, and the door swings open as it
  loads, instead of standing open with you stuck in front of it.
- Twice as many buildings load ahead of you, first those you walk towards (`iPreloadedRooms`).
- The building right next to where a loading screen ends is loaded with it; the screen can take a little
  longer there.
- No freeze of about 150 ms as you come near a large building such as Dragonsreach.
- Shorter hitch when you walk through a door or a city gate.
- No 30 ms hitch as you walk on into a city from its gate.
- No crash outdoors with No Grass In Objects when it extends the grass's range.
- When another mod keeps the game from starting with Seamless Skyrim, the message says so and names that mod
  if it can, instead of reading as if your version of Skyrim weren't supported.
- Seen from inside, a door no longer has its handle on the side of its hinges (most houses, the forts, the Ratway).

## 0.19.0

- **The Community Shaders 2 patch is for 2.1.5** (was 2.0.7).
- **With Community Shaders 2 too, a city stays there when you walk out of its gate and look back**, and the
  gate looks the same before and after you walk through it.
- Mountains seen through a city gate in bad weather are in the haze, instead of standing out clear (Open
  Shaders; Solitude).
- No missing land or streets behind an open city gate for the first seconds after a loading screen: the
  screen stays up until they are there, up to 10 seconds longer.
- No getting stuck in Whiterun's gateway after going through it several times.
- No crash when a script moves you far across Skyrim from an open city gate.
- No black street for two seconds when you first walk out after loading a save indoors (Community
  Shaders 2).
- No black trees and bushes outside when you look out from inside, and no flat blue mountains (without
  Community Shaders).
- Followers no longer run on the spot at an inn's front door when you have gone on towards its other door
  (the Bannered Mare).

## 0.18.0

- **Enemies who follow you through a door come after you**, instead of stopping behind it with their
  backs to you, and those far from the door run to it instead of off to another one (Fort Greymoor).
- Followers come through an open door with you, instead of waiting outside or going round to another
  door, and go in when you send them through one.
- People in the street walk on while you are indoors, instead of standing nearly still (SE 1.5.97
  and AE 1.6).
- **A city stays there when you walk out of its gate and look back**, instead of vanishing and loading
  again (without Community Shaders, and with Open Shaders).
- **A city gate looks the same before and after you walk through it**: sun and shadows, haze, brightness,
  mountains, trees and grass (without Community Shaders, and with Open Shaders).
- Torches, fires and candles keep burning as you walk through a door, instead of starting anew.
- A torch or light spell lights the other side of a doorway too.
- The skills menu and the inventory show properly when opened close to an open door, instead of the world
  covering them.
- No missing gatehouse or road behind a city gate after a loading screen.
- No leap of the view in first person, and no flash on your character in third person, at a door.
- No flash of light on Pinewatch's walls right after walking in (Open Shaders).
- Shorter hitch at city gates (without Community Shaders, and with Open Shaders).
- No hitch the first time you come near a door (without Community Shaders).
- No grass from outside standing on the floor of a room seen through its open door (without Community
  Shaders; Honningbrew Meadery).
- No invisible obstacle in a city gate after loading a save next to it.
- No rare freeze or crash near a door while the space behind it loads.
- People near a door no longer get stuck at small gaps in the ground, such as between the boards of a stair,
  or at the edge of a platform they would jump down from.

## 0.17.0

- **Enemies follow you through a door from farther away**, also when you go on inside without waiting
  for them, archers and mages included (Fort Greymoor).
- Archers outside keep shooting after you have gone in and come out again, instead of standing there
  with the bow drawn.
- A message, once, when the installed Multithreaded Physics NG is an old version that can freeze or
  crash the game at some doors: update it to 1.2.2 or newer.
- No light beams or smoke of a room showing outside, on the building's walls or in the sky, as you
  come near it (Temple of Kynareth).
- No walking inside the wall, with sky and distant trees where it should be, when you go through a door
  along the edge of its frame.
- No picture standing still for a moment as you walk through a door or a city gate (Open Shaders).
- No river water standing in basements and other low rooms (Alvor's house in Riverwood; without
  Community Shaders).
- No rare crash while the game is starting, just before the main menu.

## 0.16.0

- **Trees and grass outside are there when you look out from inside**, near and far, in the right
  light and with their shadows.
- **Enemies outside follow you in through the door** instead of standing in front of it with their
  backs to it.
- **People no longer fall through the ground and die** when you walk in or out of a building in a
  city (Whiterun).
- Patch for Open Shaders 2.29.0, in place of the one for 2.23.1.
- Someone killed or knocked down on the other side of an open doorway falls to the floor instead
  of vanishing.
- Archers and mages who can't see you through an open doorway come closer or through it instead of
  walking off the other way (Fort Greymoor's prison door).
- Fires and lamps keep their light when you walk in: a hearth's glow no longer goes out on the
  first step inside (the Bannered Mare), and none shines too bright through the doorway.
- No sudden change of the light a moment after walking out of a house.
- No shaded buildings turning black for a moment after walking out of a house (Open Shaders).
- No missing ground outside after loading a save while in a house you had walked into: people out
  there fell or stood frozen, for the rest of the session.
- Shorter hitch on walking through a city gate: Whiterun's about 45 ms on the way out (was 85) and
  75 on the way in (was 90).
- Doors you couldn't get through although they stood open now let you through (High Hrothgar's
  courtyard, ship cabins).
- An open door seen from afar no longer has a black doorway for good when its picture was taken in
  third person.
- No crash or freeze on the first step into some interiors (Skybound Watch).
- No crash on walking out of a house near smoke, fire or other effects (Battle-Born Farm).
- No crash when fast travel, a script or a quest takes you far away within seconds of using a door
  or of walking through one.
- No crash right after loading a save made outdoors.
- No crash at modded doors just outside a city's worldspace (Winterhold Restored's mead hall).
- No freeze on walking out of Labyrinthian.
- The in-game menu is tidier, with clearer explanations: settings by topic, a door's fine-tuning
  folded away, a note when a door's changes aren't saved, and a Debug page for what is best left alone.

## 0.15.0

- **Enemies inside follow you out through the door**, also after losing sight of you, and keep
  fighting once through instead of standing and looking at you.
- **Lightning reaches through open doorways**, both ways: storm mages inside cast at you outside.

## 0.14.7

- **The Bottled Shaders patch is for 2.0.19** (was 2.0.7).
- No rare freeze right after loading a game saved in front of a door with a fight going on behind it
  (Pinewatch).

## 0.14.6

- No crash some seconds after walking in from outside, which 0.14.4 didn't fully fix (Embershard
  Mine).

## 0.14.5

- No room seen through a doorway without its walls when part of it takes very long to load.

## 0.14.4

- No rare crash a few seconds after walking in from outside (Embershard Mine).

## 0.14.3

- **The Community Shaders 2.0 patch is for 2.0.7** (was 2.0.1).

## 0.14.2

- No room seen through a doorway without its walls when its door is reached before the room has
  finished loading (Dragonsreach right after loading a game).

## 0.14.1

- Whiterun seen through its gate is lit much like the city walked into, with its shadows, and the
  city no longer darkens a moment after walking in (Community Shaders 1.9.1 with Image Based
  Lighting).
- No white flash and no black shade under porches on the first walk out of a building after
  loading a game (Community Shaders 1.9.1 with Image Based Lighting).
- No crash walking out of Whiterun through its gate.
- No crash loading a game right after loading another.
- No crash going through a door after switching the doorways off in the menu.
- No video memory lost with each game loaded in a room whose doorway shows the street (1 to 2 GB a
  load), and no rare crash just after loading a game (AE 1.7).

## 0.14.0

- **Arrows, bolts and spells like Firebolt fly through open doorways**, into the room or out to the
  street, and hit whoever is there.
- **Archers and mages in a room shoot at you through its open doorway**, and keep their distance.
  Not yet storm mages' lightning.

## 0.13.1

- No black street for a moment on the first walk out of a building after loading a game
  (Image Based Lighting on).
- No crash or freeze at the doors of a fort or keep whose rooms are seen through the doorway
  (Fort Greymoor).

## 0.13.0

- **Enemies see you through an open doorway**, as everyone sees everyone there, and come through
  it after you.
- The rooms behind nearby doors are read from disk before their doors open: no wait for the room
  at a door on a slow disk or with many mods.
- An NPC bumping into you at an open door no longer sends you out through it and back in.
- No endless loading screen loading a game saved indoors after walking into a building from the
  street.
- The installer no longer says that without a shader mod the rooms behind doors aren't drawn.
- A door that swings around the side its handle is on can be set to hinge on the other side
  (the door's page in the menu).

## 0.12.2

- With ENB or without a shader mod: no crash on looking through a doorway alongside another mod
  that hooks the game's draw calls (SkyrimBottlePrototype).
- With a shader mod that switched itself off at an incompatible mod, the
  street is seen through an open doorway instead of the closed door.
- Community Shaders 2.0 and Bottled Shaders with Physical Sky: the street seen from indoors is no
  longer far too bright (white, with the whole screen following, in a room of Helios).

## 0.12.1

- With Community Shaders: 21 MB of graphics memory no longer lost every time the player leaves a
  room, through a doorway or a loading screen.
- With a plugin that pushes doors open: a door's scripts run once, not twice, when the player
  uses it and walks through, and such a plugin made for another release no longer crashes the game.
- Less memory lost with every room or street shown behind a door.

## 0.12.0

- **With Helios, the street seen through an open doorway from indoors has its sun, rain and
  snow as outside**, and its rain is heard there.
- **Mods' scripts on a door also run when the player walks through it standing open**, as when
  it is used.
- **Walking through a door while it stands open, its leaf no longer jumps to the other side of
  the doorway** (the Sleeping Giant Inn, the Riverwood Trader).
- Bottled Shaders with an upscaler (DLSS, FSR): no dark rectangle on the wall beside an open
  door, and the room seen through it is no longer too bright.
- No hang when a script, spell, fast travel or the console moves the player elsewhere while a
  room or street is shown behind a door.
- A message instead of a crash at startup on a game version the mod can't run on.
- No crash at a door that leads one way only.
- No crash at startup with the game in a folder with non-Latin letters.
- No crash at startup when the in-game menu's text file is missing (SKSE Menu Framework): the
  mod runs without its menu.
- No crash on loading a save a moment after walking through a door.
- An NPC killed or knocked down while walking through a doorway falls where it is, instead of
  being moved on past the door.
- The mod's log is no longer written to disk line by line during play.
- A shader patch from another release than the mod is reported in game instead of showing wrong
  light in doorways. Community Shaders 1.9.1 and 2.0 compile their shaders again after an update.
- With Helios: a room no longer turns bright and flatly lit near its open door after walking in.
- Less memory lost with every room or street shown behind a door over a long session.
- No candle flames floating in the air of a room after walking in from the street (the Bannered
  Mare, with Arcadia's Cauldron's candles).
- No short freeze as the pictures in other open doorways are loaded or saved, such as when the
  street is first seen from a shop.
- No crash when the graphics card's memory is full: a doorway goes without the view behind it
  until there is room.
- A door a quest or mod keeps shut stays shut, also to NPCs, until it is let open.
- A door whose other side can't be shown (its outside door removed by a mod) takes the player
  through with a loading screen when used, instead of staying shut.
- Saving, or the street being readied while indoors, no longer sets off mods' scripts in the
  street or room behind a door as if the player had left and come back.
- For plugin authors: another plugin can push seamless doors open and shut itself, such as a door
  that swings as the player walks into it (docs/DOOR-DRIVE.md).

## 0.11.2

- Mods' scripts that start when the player enters a building (bathing, inn services) or steps
  out into the street run again when walking through an open doorway.

## 0.11.1

- People no longer show in a doorway's picture.
- People standing at a door no longer sink waist-deep into its porch or step when the player
  walks through (the Frozen Hearth in Winterhold).
- The street seen from inside has the same light as outside at dusk and dawn (with Sky Sync),
  instead of sunset orange after the sun has set.

## 0.11.0

- **Things thrown, dropped or rolled into an open doorway come out on the other side** (not
  through city gates).
- **What the player holds (grab key) comes along through a door.**
- **The Community Shaders 2.0 patch is for 2.0.1** (was 2.0.0-pr3286).
- Shorter hitch walking out of a building: ~48 ms instead of ~55, the first time after loading a
  game ~72 instead of ~89.
- No wrongly lit frame when walking through a door.
- People seen through a doorway are no longer drawn as a head without a body for a frame.
- With Image Based Lighting, the street no longer goes dark for a few frames after walking out.
- Open Shaders: distant trees seen through a doorway are no longer black.
- Nordic barrows with the small iron double door show the barrow through the doorway instead of
  black (Shroud Hearth Barrow).
- Walking out soon after loading a game inside no longer drops the street's hanging signs or the
  wheels off its carts.
- No hang on trips with a loading screen (fast travel, `coc`, `moveto`).
- No crash walking out of a building soon after loading a game inside.
- No crash loading a save while a room is shown behind a door.
- No crash on saving with a small `uInterior Cell Buffer`.

## 0.10.1

- No stop at startup when another mod has hooked the engine's culling or the weather's sound.
- The log names the Skyrim and SKSE versions.

## 0.10.0

- **Indoors, the street's rain is heard through an open doorway**, fading deeper into the room.
- **The third-person camera can pass through an open doorway behind the player.**
- No more occasional hang as a room appears in an opened doorway.
- Loose items seen through a doorway no longer, rarely, end up in a pile somewhere else.
- Distant mountains seen through a city gate stay in the haze after a nearby room was shown.

## 0.9.4

- No stop at startup with Precision when another mod has patched the physics step.
- With Faster Objects, a room appearing in a doorway no longer shows the sky for a frame or two.
- Markarth's Warrens shows through its doorway again instead of the sky.
- Dragonsreach no longer shows a flat, too bright copy of the hall while it loads.

## 0.9.3

- Rain and snow seen through a doorway fall with the street's wind.
- With several doorways open, each shows its own light and fog.
- The door menu's sliders are translated.
- When the plugin can't hook the game, it stops at startup with the reason in the log instead of
  failing silently.
- No geometry missing after a quickload.

## 0.9.2

- A locked house's door can be opened from inside and walked out of without a loading screen; it
  stays locked behind the player.

## 0.9.1

- The light through an open street door no longer builds up until the screen turns white
  (Bottled Shaders, at night).
- A room's own light no longer falls out onto the street.

## 0.9.0

### Support

- **Patches for Community Shaders 2.0.0-pr3286 (was rc.2) and Bottled Shaders 2.0.7 (was
  2.0.3).**

### Walking through doors

- **Indoors, the rooms behind the nearest other doors stay loaded and show in their doorways.**
- **No jump of the view or the body on arriving through a doorway**; a street door can be backed
  into.
- Walking back through Whiterun's gate works a second after leaving instead of after ~4 s.
- About half the hitch at city gates and shop doors.
- Running into a doorway before its room has loaded holds the player there instead of showing the
  back of the door.

### Light through doorways

- **The street's light through an open door matches how bright the street is, and its weather.**
- At night the ground just outside an open door is lit like the floor inside, and a room's light
  falls out onto the street.

### Doors

- A swinging door no longer turns into the far side's door at the start and end of the swing.
- Doorways keep their pictures behind the journal, the inventory and the wait menu.
- The door menu can move a door that sticks into its frame.

### People

- NPCs walk through every open doorway that shows its room instead of popping across.
- NPCs in a street seen from indoors no longer fall through the ground (College of Winterhold).
- NPCs walking through an open door no longer play its sound; opening a shut one plays it once.

## 0.8.0

### Walking through doors

- **Walking into a building, the street and the neighbouring rooms stay loaded**, and the
  building's lights no longer go out and come back.
- **Much shorter hitch walking through street doors**, and no more stalls of up to 180 ms
  walking out.
- No long frame looking back out after walking in through a city gate.
- Whiterun Stables can be walked out of instead of stopping the player short of the door.

### Without Community Shaders

- **The street seen from inside is textured and lit as outside**, with its rain and snow.

### Doors

- People on a street seen from inside walk instead of jumping every few seconds.
- A building's other open doorway no longer shows as a black panel (the Drunken Huntsman).
- Mist and particles in front of a doorway are drawn over its picture.
- Candle flames of a room behind a door no longer float in the player's room.

### Installer and patches

- In Vortex the installer asks which shader mod you use instead of preselecting "None of these".
- Community Shaders 1.9.1 patch: includes Community Shaders' later fix for a race in its PBR
  materials.

## 0.7.3

- **Patch for Open Shaders 2.23.1.**
- A doorway across a foggy street sits in the haze instead of standing out black.
- An open street door swings shut before the next door's street loads.
- No crash loading a save after a street was shown behind a door.
- No black screen taking a trapdoor into a room shown behind another door; tilted trapdoors open
  again.

## 0.7.2

- The street's daylight falls in through an open door onto the entrance.
- No crash from water added after a loading screen.

## 0.7.1

- Trapdoors and hatches keep their loading screen.
- People across the street seen from inside no longer blink every half second.
- Without Community Shaders, the street seen from inside has sun shadows.

## 0.7.0

### Support

- **Patches for Bottled Shaders 2.0.3 and Community Shaders 2.0.0-rc.2**; in MO2 the installer
  picks the one that fits.
- **Runs on Skyrim AE 1.6.353.**
- The in-game menu is in French, German, Italian, Spanish, Polish, Russian, Japanese and Chinese.

### Doors

- **A room seen from another interior looks and is lit as from inside.**
- A seamless door's prompt says "Open Door" and "Close Door".
- The street seen from inside is lit by the sky as outside.
- Fires and particles in a room seen from the street move instead of standing still or missing.
- A door set to always open stands open before its room has loaded.

### City gates

- **Walking out through a city gate takes the player out** instead of stopping them or sending
  them back in.
- Running back in right after walking out lands in the city.
- Walking behind or above a gate no longer takes the player through it.

### Fixes

- People walked into no longer fade in after the crossing.
- With frame generation, no smeared frame when walking through a doorway.
- No flash of the shop door's prompt when walking out.
- With ENB, no faint lines over the city's shadows seen through its gate.
- Without Community Shaders: no crash looking at Whiterun's gate, sun shadows through doorways
  and gates, foliage with its cut-outs instead of solid cards, and no shapes missing for a frame.

## 0.6.1

- **Cave mouths and other automatic load doors work again, and the HUD no longer disappears.**
- An automatic door in a street seen through a doorway no longer takes the player through from
  inside (AE 1.7.104).

## 0.6.0

### Doors

- **NPCs walk through open doorways at their own pace and carry on.**
- Doors swing with their own animations.
- Exterior doors seen from inside stay shut until the outside has loaded, then swing open.

### City gates

- **Until the city behind a gate loads, the gate shows its low-detail city**: no more brick wall
  in Solitude's gate.
- Shadows seen through a gate match the city's.
- The city behind a gate loads from further away, and before the doors around it.
- Whiterun's gate view no longer sits offset.
- A gate's leaves swing the same way on both sides.

### Performance

- Shorter hitches: Whiterun's gate 21 ms instead of 79, leaving Understone Keep 30 instead of 96,
  and no 200 ms hitch on the first walk out after loading.
- Doorways cost less GPU time (2.35 ms instead of 3.96 at Solitude's gate).
- A list in rooms behind doors no longer grows every frame.

### Fixes

- **Items dropped in a room no longer vanish after walking out and back in.**
- Doors keep their leaves, handles and collision after loading a save inside.
- Doors in a room no longer have misplaced collision after it was seen from the street.
- Whiterun's gate no longer lags a frame behind, and guards no longer fall through its road.
- No blue tint a few steps past a shop door.
- A doorway just walked through shows its space without a fade.
- An always-open exterior door is open on the first frame inside.

## 0.5.0

### Doors

- **Doors open when used, without a loading screen, and shut when used again or when nobody
  stands in them.**
- Doors bounce off their frame and play their own sounds.
- NPCs open shut doors and walk through open ones.
- New setting **Doors** (`iForceDoors`): as set per door, all open, or all shut.
- Walking into a doorway before its space has loaded goes through with a loading screen.
- Door tunings from the in-game menu are kept in `SeamlessSkyrim_Doors_User.ini` and survive
  updates.

### City gates

- City gates swing open.
- A gate shows its picture until the city behind it has loaded.
- Sharper pictures of gates and double doors.
- Walking back through a gate just come out of no longer leaves you in the low-detail city.

### Looks

- **Rain and snow fall in the street seen through a doorway or gate.**
- A doorway's view is as sharp as the scene around it with upscaling or TAA.
- The outdoors seen through a door has sun shadows.

### Fixes

- The Ratway's doorway no longer shows Riften's canal.
- A door placed at a different size on each side looks like one doorway.
- Riften's arched doors leave no hole in the wall.
