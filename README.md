# SeamlessSkyrim

An SKSE plugin for Skyrim SE and AE that takes the loading screens out of doors: the space behind a
load door is seen through its open doorway, live, and the player walks through.

https://www.nexusmods.com/skyrimspecialedition/mods/199801

## What it does

- **Doors open and shut like doors.** They swing when the player or an NPC uses them; locked ones
  still need their key or a lockpick. City gates stand open. Doors that location mods add work too,
  without a patch.
- **The other side is really there**, from the street into a room, from a room out to the street,
  between rooms and through city gates: with its own light, weather and people. The street's rain is
  heard indoors.
- **People use the doorways.** NPCs walk through at their own pace. Enemies see the player through an
  open doorway, shoot through it and follow through the door.
- **So do things.** Arrows, bolts, lightning and spells like Firebolt fly through; what is thrown,
  dropped or carried comes out on the other side.
- **Scripts that wait for the player** to use a door or to arrive in a place still run.

Trapdoors and hatches, cave mouths that take the player in by themselves, and doors that lead one way
only stay as the game has them. Flames don't hurt anyone beyond a doorway, and things can't be thrown
through a city gate. Open bugs are in [docs/KNOWN-ISSUES.md](docs/KNOWN-ISSUES.md), what changed in
each release in [CHANGELOG.md](CHANGELOG.md).

## Requirements

- Skyrim AE 1.7.104, 1.6.1170 or 1.6.353, or SE 1.5.97
- SKSE and Address Library for that version
- Optional: SKSE Menu Framework, for the in-game menu

It runs on the game's own shaders, with ENB too. With Community Shaders, Bottled Shaders or Open
Shaders it needs a patched build of that mod, which the installer offers for exactly these versions:

| Shader mod | Version | Branch of the [patch's source](https://github.com/OneManMonkeySquad/CommunityShaders-Seamless) |
|---|---|---|
| Community Shaders | 1.9.1 | `seamless-portal` |
| Community Shaders | 2.2.2 | `seamless-portal-2.0` |
| Bottled Shaders | 2.0.19 | `seamless-portal-bs-2.0` |
| Open Shaders | 2.29.0 | `seamless-portal-os-2.29` |

SeamlessSkyrim must win its file conflicts with the shader mod. With a patch, up to four rooms are
shown behind open doors at once (two unless set otherwise); without a shader mod one is, and the other
open doors show a picture.

## Settings

The in-game menu has the common settings, and a page for the door the player stands at: whether it is
seamless, always open, which way and how far it swings, and how its two sides line up. Those are kept
in `SKSE\Plugins\SeamlessSkyrim_Doors_User.ini`, which updates leave alone. All other settings are
explained in `SKSE\Plugins\SeamlessSkyrim.ini`.

## For mod authors

- [docs/EVENTS.md](docs/EVENTS.md): what scripts and other SKSE plugins are told when the player walks
  through a door, and when, compared with the game's own trip.
- [docs/DOOR-DRIVE.md](docs/DOOR-DRIVE.md): an API for a plugin that moves the doors itself, such as
  one that lets the player push them open.

## Building

[docs/BUILD.md](docs/BUILD.md). How the mod works: [docs/APPROACHES.md](docs/APPROACHES.md) and
[docs/ENGINE.md](docs/ENGINE.md).

## Translating the in-game menu

The menu comes in English, French, German, Italian, Spanish, Polish, Russian, Japanese and Chinese.
Its text is in `SKSE\Plugins\SeamlessSkyrim_Translations\english.json`. For another language, copy
that to a file named after the game's language (`sLanguage` in Skyrim.ini, lower case:
`czech.json`, ...) and translate the values, not the keys. Keep every `{}`: a number or name goes
there. What the file lacks, or gets wrong, stays in English and is named in `SeamlessSkyrim.log`.
The menu is in the game's language; another one can be picked in the list at the top of its pages.

## License

GPL-3.0-or-later: SeamlessSkyrim is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the Free Software Foundation,
either version 3 of the License, or (at your option) any later version. See `LICENSE`.

The plugin is built with code under other licenses, each kept with that code: CommonLibSSE NG
(GPL-3.0-or-later with exceptions, parts MIT and BSD) and SKSE Menu Framework (MIT) in `extern/`,
and through vcpkg DirectXMath, DirectXTK, fmt, nlohmann/json, spdlog (MIT), rapidcsv and xbyak
(BSD-3-Clause). The release archive's `THIRD-PARTY-NOTICES.txt` holds all their notices, and
those of the libraries in the patched Community Shaders, Bottled Shaders and Open Shaders.
