# Building, deploying and testing

How to build both halves, get them into the game, and drive a test, on this machine. Engine
facts are in ENGINE.md.

## Paths

| What | Where |
|---|---|
| Game | `E:\SteamLibrary\steamapps\common\Skyrim Special Edition` |
| Plugin log | `Documents\My Games\Skyrim Special Edition\SKSE\SeamlessSkyrim.log` |
| Community Shaders log | same folder, `CommunityShaders.log` (shader compile errors land here) |
| Crash logs | same folder, `Crashlogs\*.log` (trainwreck); `re_lookup` turns a `SkyrimSE.exe+offset` into an ID. On AE 1.7.104 a crash (a null pointer in Community Shaders 2.0, 2026-11-26) left none: the game just vanished; bisect with logging, flushed (`spdlog::default_logger()->flush()`). Trainwreck's box after a crash has no setting to turn it off: in all installs here `Data\SKSE\Plugins\trainwreck\post_mortem.exe` is an empty program, the real one next to it as `.original`; reinstalling trainwreck brings the box back |
| Plugin settings | `<game>\Data\SKSE\Plugins\SeamlessSkyrim.ini` |
| Load order | `%LOCALAPPDATA%\Skyrim Special Edition\plugins.txt` |
| Community Shaders fork | `E:\projects\CommunityShaders-Seamless`, branch `seamless-portal` (COMMUNITY-SHADERS-PATCH.md) |

## SeamlessSkyrim (this repo)

```powershell
tools\build.ps1                     # RelWithDebInfo, copied into the game
tools\build.ps1 -NoDeploy           # compile only; works while the game runs
tools\build.ps1 -CommunityShaders   # the fork's DLL too (see below)
```

The script finds `cmake`, which isn't on `PATH` (it comes with Visual Studio), and stops before
building when the game is running and the copy would fail. It doesn't run from the Bash tool
(execution policy); use the PowerShell tool.

- Output: `build/RelWithDebInfo/SeamlessSkyrim.dll` and `.pdb`.
- The sources are LF. A file rewritten by the Windows Python on `PATH` (`open(p, 'w')`) comes out
  CRLF, and `git diff` shows every line changed: write with `newline=""`.
- A source file put back with `Copy-Item` keeps its old time, and the build skips it ("built",
  with the old code). Touch it (`(Get-Item f).LastWriteTime = Get-Date`) after copying.
- The post-build step copies both into `<game>\Data\SKSE\Plugins` (`SKYRIM_PLUGINS_DIR` in
  CMakeLists.txt). The copy fails while the game runs, so quit it first. It writes into the
  existing files (`tools/copy-in-place.ps1`), so when Vortex deploys the DLL as a hard link the
  build lands in the Vortex mod too.

## As a Vortex mod

`tools/deploy-vortex-mod.ps1` puts the plugin (Release build, no PDB), its two ini files from
`package/`, and the Community Shaders fork's DLL (its ~100 MB PDB only with `-CsPdb`) and changed
files into `E:\Vortex Mods\skyrimse\SeamlessSkyrim`:

```powershell
tools\deploy-vortex-mod.ps1 -Build   # -Build: both DLLs first
```

- New mod folder: restart Vortex, enable `SeamlessSkyrim`, make it load after Community Shaders
  and Skylighting, deploy. Later runs write into the deployed files and need no redeploy unless
  the script says files were added or removed.
- Doors tuned in game land in `<game>\Data\SKSE\Plugins\SeamlessSkyrim_Doors_User.ini`, never in
  the shipped `SeamlessSkyrim_Doors.ini` (an update would replace a player's tunings with it).
  `tools/fold-door-tunings.ps1`, run by this script and `make-release.ps1`, moves them into
  `package/`'s file and the game's, and deletes the user file; commit `package/`.
- `-RestoreStockCommunityShaders` puts stock 1.9.1 back into Vortex's own Community Shaders mod.
  A `cp` into the game's Data folder writes through Vortex's hard links into whichever mod owns
  the file, which is how the fork's files once ended up in the stock mod.
- `-ClearShaderCache` empties `Data\ShaderCache`; no base needs it after a change to an include
  any more (see below).
- On this machine the mod is the release installed through Vortex, `SeamlessSkyrim 199801 0.3.0
  2026-11-22T15-32Z xDLPwUPH6`: pass it as `-ModName`. Builds only write into files already
  deployed, so a file the fork changed since that release never reaches the game until this script
  adds it and Vortex deploys. Missing `IBL\IBL.hlsli` (2026-11-26): the fork's `Lighting.hlsl` calls
  its `GetStreetDiffuseIBL`, the shader failed to compile against the stock one, and Community
  Shaders drew with the game's own shader: every doorway dark, from inside and outside.
- Vortex shows the version as `?`. A folder it finds in its staging folder gets only a name and
  an install time (`refreshMods` in Vortex's code); version, author and so on come from Nexus
  metadata of the downloaded archive, and no file in the mod folder supplies them. Don't name
  the folder like a Nexus download (`Name-12345-1-0-...`): Vortex takes a `-<number>-` in the
  name for a Nexus mod ID and may pull some other mod's metadata.

## Release archive

`tools/make-release.ps1 -Build` writes `build/release/SeamlessSkyrim-<version>.zip` (version from
`CMakeLists.txt`), a FOMOD installer (`package/fomod/`):

- `Core/`, always installed: the plugin (Release, no PDB) and `package/`'s two ini, the in-game
  door tunings folded in first (commit them).
- `CommunityShaders-1.9.1/`, `CommunityShaders-2.0/`, `BottledShaders-2.0.19/` and
  `OpenShaders-2.29.0/`, one installer choice with "None of these": each fork's DLL and the files
  it changed against its base (`-CsBase`, `-CsBase20`, `-BsBase`, `-OsBase`). A patch fits one release only: over another, or without the
  mod it patches, its DLL runs without the shaders and data it expects, rendering breaks, and
  SeamlessSkyrim picks the fork backend instead of the native one. Told apart by feature files:
  Bottled Shaders (same DLL name) by `SnowCover.ini` or `HairBacklighting.ini`, which only it
  installs, and its 2.0 by `Rainbows.ini` with `SnowCover.ini` (its patch recommended; Bottled
  Shaders 1.0 gets "None"); Community Shaders 2.0 by `ViewAtmosphere.ini` or `SceneManager.ini`,
  new in 2.0; Open Shaders (which has `SnowCover.ini` and `SceneManager.ini` too) by
  `CSUtility.ini`, `FoliageLighting.ini` or `LODShadows.ini`; otherwise an installed
  `CommunityShaders.dll` is taken for 1.9.1.
  All of this is MO2 only: Vortex answers `fileDependency` from its plugin list (`.esp`, `.esm`,
  `.esl`; read from Vortex 2.11's code), deployed or not. Where a game archive that is always there
  (`Skyrim - Interface.bsa`) reads as missing, the installer preselects "Choose one of the options
  below" instead, which installs no patch and leads to a page that sends the user back. A FOMOD
  can't refuse Next. Not yet run in Vortex or MO2.
- Each fork's branch must be on GitHub as built (SOURCE.txt links it): the script warns when the
  local branch differs from `fork/<branch>` (as last fetched).
- A change to `src/Render/ShaderData.h`'s layout or meaning, or to a fork export's, bumps
  `kShaderDataVersion` there, `SEAMLESS_VERSION` in `shaders/Common/Seamless.hlsli` (copied into
  each fork) and `kSeamlessVersion` in each fork's `src/XSEPlugin.cpp`, and every fork is built
  again: the plugin uses no patch whose version differs (COMMUNITY-SHADERS-PATCH.md, "The
  version"). The script stops when one differs.
- Files keep their last edit time in the archive (`Copy-Item`, `ZipFile`), and installers usually
  unpack them with it: a cache that compares times (Community Shaders 1.9.1 and 2.2.2 stock) can be newer
  than a file the update changed.
- `LICENSE`, `SOURCE.txt` and `THIRD-PARTY-NOTICES.txt` at the archive's root, outside both
  options: the GPL text, the GitHub links to this repo and the fork (`-SourceUrl`, `-CsSourceUrl`),
  and the license of every library in both DLLs, gathered from each build tree's
  `vcpkg_installed/<triplet>/share/*/copyright` and the license files under `extern/`.
- The version in a shader mod's menu is `git describe` as of the fork's last CMake configure, so
  `-Build` configures each fork first. Commit the fork before: otherwise it says `-dirty`, and after
  an uncommitted merge the old release.
- Quit the game first: `-Build` runs the post-build copy into the game, which fails while it runs.
  Without `-Build` a DLL older than its sources stops the script.

## Community Shaders fork

`tools\build.ps1 -CommunityShaders` does the two steps below. Its fork is 1.9.1's unless
`-CsFork` names another. Which base the game runs changes from session to session (Vortex): the
newest of `CommunityShaders.log`, `BottledShaders.log` and `OpenShaders.log` in the SKSE log folder
names it; check before deploying. The wrong fork's DLL in the game found the shader cache
"outdated", emptied it and compiled everything anew (hours under 1.9.1; 11 minutes back under Open
Shaders); Open Shaders' DLL over Bottled Shaders also rewrote `CommunityShaders\SettingsUser.json`
and the game left silently at the main menu (shaders of Open Shaders' features missing). By hand: the build tree is
`build/ALL` (Visual Studio generator), and only the `CommunityShaders` target is needed:

```sh
cd /e/projects/CommunityShaders-Seamless
cmake --build build/ALL --config Release --target CommunityShaders   # about 1.5 minutes
cp build/ALL/Release/CommunityShaders.dll build/ALL/Release/CommunityShaders.pdb \
   "/e/SteamLibrary/steamapps/common/Skyrim Special Edition/Data/SKSE/Plugins/"
```

The Community Shaders 2.0 port (`seamless-portal-2.0`, COMMUNITY-SHADERS-PATCH.md) is a git
worktree with its own build tree: `tools\build.ps1 -CommunityShaders -CsFork
E:\projects\CommunityShaders-Seamless-2.0`; the Bottled Shaders port likewise
(`seamless-portal-bs-2.0`, `E:\projects\BottledShaders-Seamless-2.0`), and the Open Shaders one
(`seamless-portal-os-2.29`, `E:\projects\OpenShaders-Seamless-2.29`). A fresh tree is configured with `cmake --preset ALL`
from the worktree with `VCPKG_ROOT` set to Visual Studio's vcpkg (`C:\Program Files\Microsoft
Visual Studio\18\Community\VC\vcpkg`), about 4 minutes. Fetch its submodules
without `--reference`: CommonLibSSE-NG's clone here is shallow and git refuses it.

In Vortex the 2.0 setup is the mod `Community Shaders 2.0 SeamlessSkyrim` (made when needed):
the whole of Community Shaders 2.0 with the patch, from `cmake --install build/ALL --config
Release --prefix <folder>`, in place of the 1.9.1 mod. The SeamlessSkyrim mod still carries the 1.9.1 fork's DLL
and shaders, so the 2.0 mod has to load after it. With 2.0 deployed, a `-CommunityShaders` build
without `-CsFork` writes the 1.9.1 fork into the game's hard link, that is into the 2.0 mod.
Open Shaders 2.29.0: the patch is in the SeamlessSkyrim mod, over the stock Open Shaders mod
(`deploy-vortex-mod.ps1 -CsFork E:\projects\OpenShaders-Seamless-2.29 -CsBase v2.29.0`).

CMake's build of the fork doesn't copy anything into the game, so do it by hand as above, or run
`tools/build.ps1 -CommunityShaders` or `tools/deploy-vortex-mod.ps1`. `cp` writes into the
existing file, which keeps the game's DLL hard link intact, and therefore also changes the Vortex
mod that file belongs to: once the SeamlessSkyrim mod is deployed that's the right one, before
it's stock Community Shaders.

Shaders aren't built; the game compiles them from `<game>\Data\Shaders`. After editing one in the
fork's `package/Shaders`, copy it over the game's file:

```sh
cp package/Shaders/Utility.hlsl "/e/SteamLibrary/steamapps/common/Skyrim Special Edition/Data/Shaders/"
```

  For a `.hlsl` nothing includes, on 1.9.1, `tools/skyrim-mcp/shader_edit.py <file>` instead: copies
  it, deletes only its own cached shaders and tells the cache the new sources, so the rest isn't
  compiled again.
- Stock Community Shaders 1.9.1 and 2.2.2 only notice a change to a shader's own file. Their
  patch drops the whole disk cache at startup when any `.hlsl` or `.hlsli` under `Data\Shaders`
  differs (`ShaderSourcesDigest`, COMMUNITY-SHADERS-PATCH.md): under 1.9.1 every copied shader
  then costs a full compile (hours); Community Shaders 2.2.2 compiles only what changed. Bottled Shaders 2.0.19 (upstream `dev`'s `ShaderDDC`, `ShaderCache\DDC\`) keys each compiled
  shader by a hash of its source and every include: it recompiles exactly the shaders an edited
  include reaches, so delete nothing there. Open Shaders 2.29.0 compiles all of them (~3200)
  before the main menu: 11-26 minutes after a change to a common include, so `game_launch` needs
  `timeout_seconds` 2400. It logs to `OpenShaders.log`, not `CommunityShaders.log`, and reads the
  settings file Community Shaders 1.9.1 left: with "Replace Original Shaders" Sky off there (the
  test game had it), its Reverse Z draws the vanilla sky over every interior, washed out. Turn
  Sky on in `SettingsUser.json`.
- The lighting pixel shaders then recompile in the background for minutes (about 10 s each,
  queued). Until they're done, the patch doesn't show.
- A shader that fails to compile is reported in `CommunityShaders.log` ("Failed to compile ...").
- A feature switched off in `SettingsUser.json` for a test may stay on: the files in
  `CommunityShaders\Overrides` are applied after it (the test game's Azurite turns IBL on there,
  log "Loaded override"). Switch it off in both. `"Log Level": 1` (Advanced) logs every shader
  loaded or compiled, with its time.
- Without the game: copy the fork's `package/Shaders` and every `features/*/Shaders` into one
  folder (the installed layout) and run the SDK's `fxc` (`Windows Kitsin\<ver>d`) on a
  shader with `/I <that folder> /T ps_5_0 /E main /D PSHADER /D LIGHTING` and the features'
  defines (`GetShaderDefineName`). Only real permutations compile: water always has one of
  `SPECULAR`, `UNDERWATER`, `SIMPLE`, `LOD`, `STENCIL`, and `REFRACTIONS` only with
  `NUM_SPECULAR_LIGHTS=0`. From Git Bash, `MSYS2_ARG_CONV_EXCL='*'` keeps `/T` from being
  read as a path.
- `shaders/Common/Seamless.hlsli` in this repo is the one copy to edit; copy it into each fork's
  `package/Shaders/Common/` (`make-release.ps1` stops when one differs). It must match
  `src/Render/ShaderData.h`.
- The shader compiler's preprocessor doesn't expand a macro written after a namespace
  (`SharedData::NAME` stays as it is, "undeclared identifier"): make such a name a function.

## Driving the game from an agent (tools/skyrim-mcp)

Launching and the bridge:
- `game_launch(save=...)` starts the game with the agent bridge and loads the save straight from
  the main menu (`SEAMLESS_AGENT_LOAD`).
- With SeamlessSkyrim disabled in Vortex its DLL is gone from the game: the game starts without a
  bridge and stays at the main menu. `game_launch` refuses to start then.
- Background mode moves the game window to a second virtual desktop **once** per launch and then
  leaves it alone. `game_window_mode("show")` brings it to the front.
- Launched games are silent (`game_audio` toggles it). The plugin mutes XAudio2 inside the game,
  never the Windows volume mixer: Windows keeps a mixer mute across runs, so a crash while muted
  left the user's own games silent.
- Changes to `server.py` only apply after the MCP server is reconnected (`/mcp` in Claude Code).
- A tool returning text and an `Image` in a list needs `@mcp.tool(structured_output=False)`: with
  the `list[Any]` annotation, mcp 1.30 tries to serialize the `Image` and the call fails after
  the work is done ("Unable to serialize unknown type"). `capture_frames` doesn't have it yet.

Tests:
- A game loaded at launch and one loaded later in the same session are not the same test (the
  persistent references, ENGINE.md). Loading saves back to back across worldspaces with portals
  on crashes now and then (KNOWN-ISSUES.md): relaunch rather than run a long reload loop.
- Walking through a door: `walk_to` a position a little past the door along its inward direction.
  Aimed at a door reference in the other space, the player crosses at an angle beside the
  doorway, and the engine moved them out of the frame's collision, under Belethor's porch.
- Routes whose quicksave is gone: `markarth-understone-walk-in-look-back`,
  `markarth-understone-walk-out`, `riften-beggars-row-out`, `riften-beggars-row-out-early`.
  Understone Keep from `SeamlessTestMarkarthMines`: walk out of the house, `player.moveto 16E47`,
  then the routes' `move` and walk steps. `place_go understone-keep-front` from inside the house
  only moves the player within the house (its cell is `Wilderness`).

Scripts beside the MCP server (for loops, and commands with no MCP tool such as `shown_rooms`,
`merged_cull`):
- The bridge serves several clients at once (127.0.0.1:47800, one JSON request per line).
- Run with `PYTHONPATH=. uv run python script.py` in `tools/skyrim-mcp`, then `import server`:
  `server.bridge.call(cmd, **args)` for a bridge command,
  `getattr(server.run_route, "fn", server.run_route)(steps=[...])` for an MCP tool.
- `re_write {offset, hex}` writes bytes at the module base + offset (a switch flipped for a
  before/after picture without a restart). `sounds`: the merged spaces' sounds as placed.
- `re_read` takes an offset from the module base. For a heap address pass `address - base`; the
  base changes between launches, and `(Get-Process SkyrimSE).MainModule.BaseAddress` gave a wrong
  one once: work it out from a vtable read with `re_read` (the base that puts all of its entries
  on function starts of the ID table in `tools/skyrim-mcp/.cache`).

`press_key` goes through the bridge (`key`): the plugin adds the press to the game's own input
queue in its keyboard read, so it needs no focus and nothing reaches other windows. A key only
does something in a menu where the menu-mode control map names it: `esc`/`tab` cancel; Enter
isn't mapped there. The wait dialog (`t`) opens, but neither `e` nor
`enter` starts the wait: a wait itself can't be driven yet. A conversation: `activate` the
person (false straight after a `move`: wait a few seconds and repeat), `get_state` then has
`menus` (every open menu) and `dialogue` (speaker, the topics on offer, the line being said);
`e` picks the first topic, `down` didn't move the choice. Route
`winterhold-frozen-hearth-walk-in-talk`. `os_input=true` falls back to Windows input (focuses
the game).

SKSE Menu Framework's menu opens on `press_key f1` but takes no other key from the bridge. Bridge
`menu_preview` (`{"show": false}` closes it) shows our pages side by side in windows of their own,
folded parts open; `{"language": "german"}` shows them in that language until the game is quit.
Answer the Survival Mode question first (`message_box`).

A modal box pauses the game: a new game's Survival Mode question, the reload prompt after dying,
boxes from mods missing their DLL (MCM, OStim), a tutorial's help ("Health Low" in a fight,
or set down too high above the ground: reading ahead then looks stuck).
`get_state` gives it as `messageBox` (menu, text, buttons; `brief` in route results names it), and
`message_box(button)` answers it by a button's text or index (route step `{"answer": "No"}`). A
message box is answered as its button would be (`MessageBoxMenu::SelectOption`): neither the
bridge's arrow keys nor Windows input moved its selection, and `e` accepted nothing with no button
selected. A tutorial's text is read off its movie's text fields; its only button, "Exit", is the
`tab` key.

`tgm` is a toggle that loading a save doesn't reset: a route that runs it after its `load` is
mortal every other run in one session (the "Health Low" tutorial then paused Fort Greymoor's
route). `player.setav health 100000` holds for each run.

A leak per crossing or attach: process private bytes (`(Get-Process SkyrimSE).PrivateMemorySize64`)
swing by ±100 MB between attaches, so tens of cycles (`portals_enable` false/true at a door, ~6 s
each) show only megabytes per cycle. For one object's cost, make a few hundred in one frame from a
temporary bridge command and compare private bytes before and after.

Bridge `pictures_delete` deletes every stored doorway picture of the game. They come back one at a
time, as a room is attached afresh behind the nearest door (its capture before the merge): rooms
kept attached or merged beside it take none.

GPU memory (bridge, from a script): `gpu_live` starts tracking every texture and buffer the
device makes and lists the live ones grouped by the stack that made them (`since`: a mark from an
earlier call, to see what a walk left behind; `until`: a later mark, to see what one of several
loads left behind; `views: true`: their live views, by the code that made the view);
`gpu_holders` scans memory for what keeps the largest of them, with the class of each holder from
MSVC RTTI; `mem_holders` does the same for any addresses. Freed memory still holds old pointers,
so a holder is a lead, not proof. `gpu_holders` with `orphans: true` (and `since`/`until`) takes
D3D textures whose engine texture is already gone: where they and their views are kept (heaps and
modules' variables), their COM counts, and every AddRef/Release on them with the count it returned
and its caller. A count below 0 is a Release by code holding no reference: Direct3D never destroys
that object (how AE 1.7's texture release leaked, ENGINE.md). The scan takes minutes: raise the
socket timeout (`server.bridge._connect().settimeout(850)`). Tracking hooks AddRef/Release of
textures: leave it off for timing measurements. `(Get-Counter "\GPU Process Memory(pid_<id>*)\Total
Committed")` shows GPU memory the game holds; private bytes follow it. What is live after a walk
includes what the space the player stands in uses: for a leak take marks A and B with the same
rounds after each, and subtract the groups since B from those since A.

Test suite (`run_suite`):
- Runs the routes listed in `tools/skyrim-mcp/suite.json`: only paths that broke more than once
  or that the user asked to keep working, not every stored route. Launches the game if needed; a route the game crashed in runs once more,
  the plugin's log of the crashed game kept beside the run's pictures (the relaunch starts it anew).
- A route step `{"check": {"name": ..., "merged": true}}` calls bridge `scene_check`: still things
  (statics, trees, furniture, containers) around the player and around the door in the merged
  space must hang in the scene where their reference puts them, and a merged street's land and
  distant LOD too. It also takes a picture. `"worldspace": "<form ID>"` also fails it when the
  player is elsewhere: walked through a city gate without the crossing, they stand in the street
  worldspace's low-detail copy of the city, and the scene check passes there.
- For behaviour rather than placement, a check also takes `"scene": false` (no scene check:
  indoors with the street merged it fails anyway), `"cell"`, `"zAbove"` (fell through the world), `"refNear"`
  (`{"name", "radius"}`: still there, form ID not cleared), `"active"` (the door holding the
  portal), `"used"` (the doors open from use), `"pursuers"` (`{"refs", "atLeast"}`: so many of them came
  to the player's cell and none turned back) and `"logPresent"` / `"logAbsent"` / `"logOrder"`:
  regexes over the plugin log since the previous check, an order entry `[regex, seconds]` at least
  that long after the one before. Events rather than step timing: a route step's wait runs long by
  bridge overhead. A swing too short to step in and out of is slowed with `sgtm 0.1` (route
  `riften-orphanage-door-bounce`).
- The game's `SeamlessSkyrim.ini` is a hard link into Vortex's staging folder: an edit that
  writes a new file (`sed -i`) cuts the link. Edit it in place, or link it again
  (`New-Item -ItemType HardLink`).
- A step `{"bridge": {"cmd": "doors", "force": 1}}` sends a bridge command; the door force is
  put back when the route ends.
- The MCP server reads `server.py` once, at its start: after a change to it, reconnect it
  (`/mcp`) or run the route from `tools/skyrim-mcp` with `uv run python` and `import server`.
- `walk_to` stops at a door crossing ("travelled through a door"): a route walking on past it
  needs a second walk step. `backwards: true` walks facing away from the goal with the "back"
  input (route `winterhold-yard-walk-backwards`).
- The pictures come back beside the last accepted ones (`accept=true` makes this run's the
  accepted ones; kept in `tools/skyrim-mcp/suite-reference/`, not in git). Look at them: the check
  can't see a wrong colour or a missing person.
- From a script: `getattr(server.run_suite, "fn", server.run_suite)()`, as for other MCP tools.

Door sweep (`tools/skyrim-mcp/sweep.py`, usage at its top; not the suite):
- Every pair that should be seamless (bridge `load_doors`: 753 of this load order's), in an order
  without regard to place: looked into, walked through and back. `--seconds 60` does the next ~5
  pairs and a later run goes on from there; all of them take about 2.5 hours.
- Finds crashes, hangs, doors that show nothing or don't let through, loading screens, long frames
  and things hanging in the wrong place. After a crash or a hang it keeps the log and relaunches.
  A new game every 40 pairs (`--fresh`) or when memory runs low: the game grows with every walk.
- A crash often comes from the pair before: run both with `--door A --door B` (they keep the
  sweep's order) under another `--name`.
- A wrong view passes (Red Eagle Redoubt's): look at `--sheets`. "Dark doorway" is also said of rooms
  that are dark (Northwatch Keep).
- Multithreaded Physics NG 1.1.3 with its default `SolverBufferMB=4` hangs or crashes the game on
  arrival at Falkreath's doors, portals off too (KNOWN-ISSUES.md); 1.2.2 doesn't.
- Detection is off, so no fights: enemies through doorways aren't tested.
- A city gate is never walked and always reported as stopped: anyone within 500 units of the far door
  counts as through. Use a route (`whiterun-gate-run-back`).
- Below 5 GB of free memory it restarts the game, and what was switched for the session
  (`portal_merge`) is back to the ini's.
- `door_go {ref}` puts the player in front of any load door of the game, facing it.

Door check (`tools/skyrim-mcp/doorcheck.py`, usage at its top): whether the floors of every pair meet.
- Without going there, by where people come out: all pairs in seconds, the worst first. Stairs and
  ramps show as steps too.
- `--go` visits the listed ones (~5 s each) and prints only those to look at: where the floor, followed
  from where people come out to the door, isn't at the height the plugin measured. `--first`, `--count`
  for a part of them. A pair it can't get right gets a shift in the shipped doors file.
- One pair: bridge `door_floors {refs}` (from its reference and model), `door_correction` (`floors`: as
  measured by the plugin, `byHand`: a height set in the menu replaces them). Also `{hide: ref}`,
  `{sideShape: n}` (this side's own doorway shape), `{reset: true}`, `{save: true}`: the last writes
  `SeamlessSkyrim_Doors_User.ini`, where the user's own settings are: try it in a game that has none.

Every frame of a moment (a flash on crossing, a door drawn closed once, low detail over the real
town falls between screenshots):
- `run_route(name, capture=true)` saves the frames of each crossing and of each merge (the one
  that follows a crossing, and a room's beside the nearest door: 40 frames, about a second) and
  lists them under `bursts`, each with its `oddFrames`: frames
  that differ from the one before and the one after, which resemble each other. A route step
  `{"frames": n}` starts a burst at that point of the route. An NPC carried through the portal's
  door starts an `npc` burst (60 frames).
- Loose things through a door: bridge `item {base, ahead, up}` puts one in front of the player,
  `item {ref | "last", velocity: [x, y, z]}` throws it, `hold: true|false` takes hold of it as the
  grab key does (within ~0.4 s of placing it, before it falls: taken off the ground the springs
  fling it) and lets go; the reply and `portal_status` `itemTravel` say where it is. Routes
  `belethors-throw-item-in-and-out`, `belethors-carry-item-in-and-out`. A route's instant
  `heading` turn can fling a held thing off its springs.
- NPCs walking through a door: route `bannered-mare-npcs-evening` (Whiterun at 19:48, timescale
  60: three or four walk into the Bannered Mare within 30 s). Papyrus `Actor.PathToReference`
  dispatched through the VM (`DispatchMethodCall1`) didn't move anyone; the schedules do.
- `capture_frames(frames, crop)` takes a burst now and returns it as one contact sheet. `crop`
  cuts to the doorway and makes the odd-frame scores more sensitive. The single frames stay in
  the burst's folder at full size: look at one with `frame(directory, index, crop)`, scaled down,
  not with Read (a 3440-wide frame read whole is a large picture).
- `capture_frames` can fail with "Unable to serialize ... Image" after the frames are saved;
  `frames_sheet` on the burst's name then shows them.
- A door's swing: bridge `capture_frames {frames, directory}` returns at once, so call it and
  then `activate {ref}` on the door; the MCP `activate` returns too late for the start of the
  swing. It also leaves the camera turned: `camera_view {firstPerson: true}` and
  `player.setangle` before the next picture. Bridge `doors {force: 0|1|2}` sets the global door
  setting for the session (2: every door shut until used). A route puts it back; a script must:
  left at 2, the user played on with every always-open door shutting after its use.
- From a script: `server.start_burst(folder, n)`, then the thing to watch (a bridge `fire`), then
  `server.wait_for_burst(folder, n)`; a new folder each time. The bridge's `capture_frames` called
  directly with a path wrote nothing.
- Not with `tfc` to watch a door from where the player isn't: the free camera stops the
  player's update, which drives `Manager::Update`, so no portal is let go or swung meanwhile.
  Behind a wall, teleport there and back and capture on return (route
  `riften-orphanage-door-bounce`).
- The odd-frame score only finds what lasts a single frame. Something wrong for several frames in
  a row (a weapon drawn black for four) has to be seen.
- Not while measuring stutter or timing anything: writing a burst out stalls the game ~2.5 s. A light
  that fades after a crossing is over by the next frame seen: take it with `record` (below).
- With frame generation on, a burst's frames were the ones recorded on screen in the same places
  (the first frame after a crossing, 2026-12-02).
- A screen recording of a locked Windows session is the lock screen; check a grabbed frame.
- The bursts are the frames the game draws, not what reaches the screen: frame generation (FSR,
  Community Shaders' `frameGenerationMode`) puts a frame of its own between every two, and a
  broken one (the user's "seen from another place for one frame" on walking into Belethor's) is
  in no burst. Record the screen instead, with the game launched in front
  (`game_launch(..., background_mode=false)`; on its own virtual desktop the screen shows
  something else) and the window's client area as the offset (the game's at x 850 on this
  machine's 5120-wide monitor):
  `ffmpeg -f lavfi -i "ddagrab=output_idx=0:framerate=240:dup_frames=0:draw_mouse=0:offset_x=850:offset_y=0:video_size=3440x1440" -t 7 -c:v h264_nvenc -preset p1 -qp 14 out.mkv`,
  in the background while the route runs; then `ffmpeg -i out.mkv -vf scale=344:144
  -fps_mode passthrough f_%04d.png` and look for frames unlike both neighbours. A walk's first
  frame turns the view at once (the steering), which also stands out.
  - From a script importing `server`, set `server.background.enabled = False` first: the walk and
    load tools' focus guard parks the game on the agent desktop and brings the user's window back,
    and the recording shows their desktop. Check one grabbed frame before a long run.
  - The grab runs faster than the game presents: drop frames equal to the one before before
    looking for odd ones, or a wrong frame shown twice in a row compares as no change.
  - Block by block (a 16 by 8 grid), not over the whole picture: a doorway is a few percent of it.
- `walk_to` straight after loading a save can stay put ("stuck"), and a route's next `move` in
  the interior's coordinates then drops the player into the street's worldspace at those
  coordinates (fell to death once). Check the cell before such a `move`, or start from `place`.

GIFs and videos of a feature (the game stays on its own desktop):
- A route step `{"record": seconds}` (bridge `record {directory, seconds, fps, mip}`) writes what
  the game shows from then on, at half size and 30 frames a second, to
  `%TEMP%\skyrim-mcp\record\<route>`, without stalling the game; `run_route` waits for the last
  file. `make_gif.py <folder> <out> --from ms --to ms --crop l,t,w,h` makes a GIF under 8 MB (the mod
  page's limit) and an MP4. Routes `gif-*` are the mod page's GIFs (cuts in their notes).
- The HUD shows unless hidden first: console `tm`, a toggle that lasts the game session.
  Saves with a weapon drawn (`SeamlessTestBelethors`, `SeamlessTestWhiterunGateOutside`) need
  the ready-weapon key (`{"bridge": {"cmd": "key", "code": 19}}`), which draws it in the others.
- A walk turns the view toward its goal at once: turn the player to it before recording. A walk
  on after a crossing turned the view at the step through (the player arrives facing the far
  door's way): `{"walk": {"ahead": units}}` walks straight on along the current heading.

Diagnostics:
- `dump_world` writes the outdoors probe to the plugin log: the sky and its colours, the computed
  outdoor lighting, the doorway, and the street references that can't be drawn and why.
- `scene_shapes`: the shapes hanging in the world's scene per cell, with each cell's state and
  chain of parents, and how many aren't hidden. Compared between two ways of getting to the same
  place it shows a cell drawn that shouldn't be, or one that lost its things.
- `travel_options {keepStreet: false}`: walking in, the street's cells are detached by the engine
  and attached again, as before; `{keepGate: false}`: through a city gate the side left is detached
  and purged, as before (also `[Portals] bKeepStreetOnEntry=0`, `bKeepGateSide=0` in the ini, not
  listed in the shipped one); `{spreadDetach: false}`: outdoor cells let go of all in one frame;
  for timing both ways in one session (two launches differ by more
  than the change does). `portal_merge {gates: false}`: city gates by the portal pass again, from the
  next attach. `{deferDeletions: false}`: through a city gate the people left are deleted in the crossing's frame. `{moveLights: false}`: lights are made anew at each crossing. `{keepInterior: false}`: the
  interior is detached and attached again at each crossing. `{moveBodies: true}`: the move of a
  street or room updates its people's bone bodies as before. `{skipAttached: false}`: on the first
  walk out after a load the grid attaches the street's cells a second time, as before.
  `{caves: true}`, `{exteriorGrid: 2}`: `bSeamlessCaves`, `iExteriorGridRadius` for the session.
  `{apart: false}`: a dungeon built as a worldspace stands in the way of the land outside its door
  and the other way round, as before (`SpacesApart`), and so do a gate's two sides; from the next
  attach on. `ray`'s `space` says whose a body is.
- Read from the ini but not listed in the shipped one, for finding bugs: `[Portals] bMergeOutdoors`,
  `bMergeInteriors`, `bMergeGates` (1; 0 = by the portal pass) and `iMergedCull` (2 = shape by shape,
  1 = the whole room or nothing, 0 = no culling).
- The first walk out after a load: alternate a switch between reloads of the save in one session
  (load, wait 14 s for the street and its prewarm, walk out). A fresh launch reads more from disk
  and varies by tens of ms from run to run.
- `portal_switches {lateStandIns: true}`: the other doors' doorway pictures are drawn after the
  whole world, as before (over the mist and glow in front of them).
- At night shops are shut: a route walks into the door. Bridge `doors {force: 1}` first.
- Jail: `re_call 40655 [{player}, {form: "0002816B"}, {bool: false}, {bool: true}]` (`GoToPrison`, Riften's crime
  faction) puts the player in a cell, a help box pauses the game (`e`), then `re_call 40657 [{player}]`
  (`ServePrisonTime`) releases them outside. The console's `gotojail` and `servetime` did nothing.
- What scripts and other mods' sinks are told: bridge `script_events {reset}` counts cell attach and
  detach, 3D loaded and move attach events per cell, and lists activations ("door by actor"),
  since the last reset. A door blocked by a script: `re_call 56148 [{int: 0}, {int: 0}, {ref},
  {bool: true}]` (false unblocks). A console command on a reference: bridge `console {command:
  "disable", ref}`; `prid` and `<id>.disable` sent through `console` did nothing.
- Quit to the main menu: `re_call 36601 [{singleton: 403449}]` (`Main::ResetGame`). The console's
  `cgf "Game.QuitToMainMenu"` did nothing.
- `wide_bounds {cell, radius}`: nodes of a cell's 3D with a bound wider than `radius`, with their
  farthest children (a stray child at the origin makes every bound above it span the map).
- `portal_status` has the active portal, the remote cell, the merged rooms and the distant LOD
  (`lod`: shapes of its land, objects and trees), and the image space blend at the doorway
  (`tone`: our blend, the interior's and the outdoors' as kept, and the engine's own).
- A piece of a merged space missing:
  - bridge `ref_3d {ref}`: the chain of parents with node types and each node's slot in its
    parent, and each node's physics body (flags, motion type, where the physics has it, its
    constraints);
  - `find_nodes {name}`: nodes by name in the world's and the portal's scene;
  - `stray_bodies`: bodies in the Havok world whose 3D is gone (an obstacle nobody sees); `ray` names
    what it hit (`object`), `{of: worldspace}` meets only what is that worldspace's, `{rays: [...]}` casts
    a thousand in one call: an obstacle nobody sees is where the other worldspace has a hit and the
    player's has none;
  - `lod_shapes {list?}`: the distant land, objects and trees: how many are hidden, taken for the
    street's, drawn; `shadow_lamps`: the lamps that cast shadows, their colour and maps,
    and how many each shape's passes were built with; `render_target_file {depth|target|cubemap, slice,
    path}`: an engine render target, raw (depth 2 the sun's shadow maps, 4 the lamps', target 18 the
    shadow mask, a channel per `mask` index of `shadow_lamps`; cubemap 0 the reflections, a slice a face);
  - `ref_3d` also gives each shape's space for the doorway mask (`room 0..3`, `-1` the player's,
    `unmasked`); `ref_node_cull {ref, name, culled}` hides a reference's nodes by name, to find
    the shape that draws something (a doorway covered black: the far door's unlit box);
  - `world_occluders {action?}`: the world scene's occlusion planes and boxes; `"clear"` takes
    them out of its list (to see whether they hide something), `"restore"` puts them back;
  - `orphans {cell?}`: the remote cells' references whose 3D hangs nowhere, and each portal
    graph's always-drawn and pending lists.

Frame rate:
- `perf {"on": true, "reset": true}`, wait, `perf {"on": false}`: per frame over the last 300,
  main-thread ms of the portal's and the manager's parts (`cpu`), GPU ms and thousands of pixels
  shaded of the world draw, the portal pass, its shadows and its submit (`gpu`), and counts. A
  long `present` means the GPU (or frame generation) holds the main thread back. Off by default:
  its queries cost a little every frame.
- 300 frames are 2.4 s at 120 fps: for something longer ago, collect `perf {"last": 300}` every second.
- A crossing frame by frame: `perf {"on": true, "reset": true}`, walk through, then
  `perf {"last": 300}`: each frame's scopes (`frame` is the time between presents), the crossing's
  frame marked by the count `crossing`; its parts are `crossing begin` (`release kept`,
  `release shown`), `teleport` (the engine's) and `arrival`, then `attach`, `merge`,
  `lights: world` / `lights: other`. The crossing is carried out after its frame's present, so it
  lands in the frame marked. Each row also has the frame's GPU sections (`gpu frame`,
  `gpu world draw`; the newest few frames' aren't read back yet) and `at mm:ss`, the minutes and
  seconds of the clock at its present, to find the plugin log's lines of a long frame.
  - A long `present` two frames after a frame with a long `gpu world draw` is the GPU behind, not
    the CPU. With Community Shaders' frame generation on (`frameGenerationMode`, the default)
    such a GPU spike turns into a present stall 2-4 times as long; without it the queue absorbs it.
  - Recording the screen (`ddagrab`, below) adds present stalls of its own: measure without it.
  - The first walk out or in after loading a save differs from later ones (reload before each).
- Route `whiterun-gate-attach` (save `SeamlessTestWhiterunGateOutside`): launched with it, the gate's
  attach queues WhiterunWorld's persistent references (log: `queued for loading`, `attach took`);
  loaded again later in the same session there is nothing to queue.
- `merged_cull` returns frame times (`frames`) and the main thread's time in the player view
  (`viewMs`, culling and draw submission). `{"mode": 3}` hides the merged room, which shows what it
  costs; `{"mode": 2}` puts it back.
- `profile {file, seconds}` samples the main thread now; `travel_profile {file}` for 1.5 s from
  the next crossing. The first second or two after a merge is the light-occlusion rays catching up
  (`lightOcclusion.raysTotal` in `portal_status`).
- Time the main thread spends waiting for the frame's jobs (ID 35409 under `EndOfFrameHook`) is
  spent in the job threads: `{allThreads: true}` on either samples every thread that ran since
  the last look, each sample ending in a frame `thread+<id>` (`--under "thread 56C4"`). Every
  thread is suspended once a sample round (~6 ms a round, the first ~30 ms after the start
  missed): the frames grow, so compare where the time goes, not how much. Threads sitting in a
  wait (ntdll under KERNELBASE, win32u) are sampled too; drop them before pooling. It answers
  while the game is frozen: each thread's stack shows who waits for whom. A file ends at 40,000 samples: 5-6 s with
  every thread, however many were asked for.
- Bridge `actors`: every actor in the high process with its cell and position, also the street's
  seen from indoors (`refs_near` sees the player's cell only). Polled at 10 Hz it shows people
  walking or standing still (people moving in jumps showed up as still between steps of 100+ units).
  Also `inCombat`, `dead`, `base`, and why someone isn't seen: `fade` (the engine's fade state
  and alpha), `culled`, `drawnAt` (its 3D), `walked` (NpcTravel is walking it through a door);
  `teammate`, and `package`, what its AI is about.
- Bridge `sight`: the doorways open to sight, the last detections across one, `worked` (all
  detections so far; standing still means none run) and `detectionOn` (off after `tdetect`).
  `sight {ref}`: that actor's line of sight to the player step by step, and in a fight its
  behaviour-tree nodes, what its group knows of its targets and its search; under `ranged` what it
  holds, the ranges it keeps (farthest, optimal, longest, the bodies' extents), `current` (the
  weapon the release asks for: empty with a bow in hand, no arrow is let go) and each aim (`P`,
  `clear`, `inReach`, `off` in degrees). `followers`: who comes through a door whose other side was
  let go. `combat.area`: the area the fight keeps to, and how far `away` from its middle.
  `combat.advance`: where its advance heads; `pursuedIn`: the
  place in the doorway it is sent to while its target is in another space.
- State that changes within a frame: `re_read` answers off the main thread (~10,000 reads/s), so
  a script polling it sees what a frame does and undoes. Who calls an engine function: patch call
  sites out one after the other with `re_write` and watch the effect go.
- Bridge `capture_events {directory}` (`""` ends it): the 60-frame burst NpcTravel takes at each
  NPC it carries through a door is written there (`npc_NN`, for `frames_sheet`).
- `tune` (bridge and tool): a number of the code changed while the game runs, for a value that
  would otherwise be tried with a build and a game start each (`Tune::Number` in `src/Tune.h`;
  so far `sight.atDoor`, `sight.standIn`). Make a constant one when a test needs to vary it.
- `spawn` (bridge and tool): someone placed at a reference and, in the same frame, put at a
  position and heading; `hold` leaves them without AI until `spawn {release}`. Placed by console
  and moved by a second command they had noticed the player, or walked off, in between.
- Bridge `fights`: every fight the engine runs (members and their cells, targets, the group's
  search: state, space, doors found). With `tdetect` a fighter loses its target and its group
  starts a search about 20 s later. `tdetect` stays off across loads in the same game: turn it
  back on (bridge `sight` says `detectionOn`). `tune fights.searchWaitMs 1e9`: a search waits for
  a held cell as before (the Pinewatch freeze, reproduced by a thread holding the cell's lock
  while asking `IsCombatTarget`, ID 38571, about the fighter).
- `scene` (bridge and tool): the hour, the weather (0000081A is clear) and detection on or off,
  set or read. At night or in fog an enemy 600 units off notices nothing, and nothing deep in a
  room is seen through its doorway.
- Bridge `bodies` {ref}: someone's position, and for each bone where it is drawn, where its physics
  body is and whether that is keyframed (4) or falls (2, 3).
- `trace_actor` (bridge `trace`): one actor every frame for some seconds, returned as the frames
  where something changed (cell, fight, target, movement node, walked through a door, hidden,
  a jump). The row where `walked` turns true is frame 0 of that crossing's `capture_events`
  burst. `eye`: the camera's place too.
- The bridge takes one command at a time: two threads of one script calling it get each other's answers.
- Enemies through a doorway: save `SeamlessTestPinewatchDoor` (in front of Pinewatch's door,
  unlocked, noon, clear; `doors {force: 1}` opens it at once). `spawn` base 0003DECC at
  00015A2D with `hold`, at the door or at `[-1900, -420, 624]` heading 94 (400 units inside,
  facing the door), release, `trace_actor`. In a town the guards have a bandit first. Wolves
  can't use doors. Routes `pinewatch-bandit-follows-out`, `pinewatch-bandits-follow-in`. A bandit fighting the player on that
  porch sometimes stands off its edge for 20 s and more without a blow ("Close Movement Idle"
  with "Attack"), also one spawned outside with portals off: the engine's, not the door's.
  Spawned above the ground they stand still for good: use a spot an NPC has walked on.
- Followers: save `SeamlessTestFollower` (in Belethor's with Lydia, 000A2C94, recruited; made for SE
  1.5.97: `SeamlessTestSE-Follower`), routes `belethors-follower-comes-in` and
  `bannered-mare-follower-side-door` (the doorway changes to the kitchen door on her way). To recruit elsewhere:
  `enable`, `moveto player` and `setrelationshiprank player 3` on her, then `activate` and pick the
  line with `press_key` (`cqf DialogueFollower SetFollower` does nothing). To order her: the
  second line, aim, `use_pick`; its `target` must be empty, or it picked her, standing in the way.
- A whole garrison after the player: routes `greymoor-chasers-follow-far-in` (the player goes on
  inside, the street is let go) and `greymoor-archers-follow-in`.
- Archers and mages through a doorway: routes `pinewatch-archer-through-doorway`,
  `pinewatch-archer-shoots-after-in-and-out`,
  `pinewatch-mage-through-doorway` and `pinewatch-storm-mage-through-doorway`. The barbarian
  downstairs (0010DE80) fights whoever is let loose in the front room and doesn't stay disabled:
  `console {command: "kill", ref: "0010DE80"}` (its body then falls without end, KNOWN-ISSUES).
  `spawn {entry}` takes a leveled list's entry (LCharWarlockFire 3: Firebolt and Fireball;
  LCharWarlockIce 0: Frostbite, 3: Ice Spike; LCharWarlockStorm 3: Lightning Bolt); any bridge
  lightning drains the player's magicka, and the "Magicka Low" tutorial pauses the game without a
  sign (`setav magicka 5000`; detection's `worked` stands still); any bridge
  command's reference can be `"last"`, whom `spawn` placed last. After a `script_events` call each
  hit is logged (`bridge: hit {target} by {attacker} with '{weapon or spell}'`), for a route's
  `logPresent`.
- A route's `doors {force}` is put back when the route ends: steps sent in a second `run_route`
  find the door shut.
- Shots through a doorway: route `belethors-shots-through-doorway`. Bridge `fire` launches one
  (options in `Commands.cpp`; `behind` starts it in the room behind a door, and needs a `shooter`
  there: the launch casts from the shooter), `shots` lists every shot (cell, where its 3D hangs)
  and `ShotTravel`'s counts; `tune shots.travel 0` stops them in the doorway as before.
  A beam from the player: `fire {spell: "0002DD2A"}` (Sparks) with `at`; seen from the side in
  third person (`press_key f`).
  - The player's arrows ignore `speed` (~530 units a second, dropping fast): use a spell. Ice
    Spike (0002B96C) has no blast; a firebolt's starts fights, and at low health the 'Health Low'
    help pauses the game. `tgm` toggles and lasts across loads: a route can't count on it.
  - Bases and references can be named by editor ID (`EncDog`; po3's Tweaks keeps them).
  - A held clone of Belethor (his base) spawned into the merged shop was drawn at its room
    coordinates, far off, until `disable`d and `enable`d; a leveled bandit wasn't.
- `frames_sheet` takes `frames: [first, last]`, `every` and `max_width` (1400): a sheet of all
  60 frames is a large picture. `read_log crash` gives the report's head (exception and stack), not the DLL list.
- `tools\build.ps1 -Quiet`: errors and the result line only. Don't cut its output short with
  `Select-Object -First`: that ends the pipeline while the compile goes on, and the next build
  fails on the locked PDB.
- Quit a game that has been through several cities (~19 GB) before compiling a fork: this machine ran
  out of memory, and the game's main thread stood still for 15 s.
- What the merged room costs: a profile with `merged_cull {"mode": 3}` and one without, compared
  function by function (the sampler takes the same number of samples per second either way).
- `sampler_report.py file --own` counts the samples by the path through our own functions they
  were under (which of our calls the time is in); `--under NAME` keeps only the samples with a
  frame of that name (the engine functions below one of ours). Several crossings' files pooled
  (the first 55 ms of each) give a crossing frame ~0.25 ms per sample.
- On SE 1.5.97 `sampler_report.py` names the engine's functions by the AE table, wrongly; our own are right.
- `sampler_report.py file [from_ms to_ms]` names the functions of every plugin whose PDB lies beside its
  DLL in the game's plugins folder; SeamlessSkyrim's and the fork's without one there from their build
  folders, so the DLLs in the game must then be those builds.
- The camera moving changes the numbers a lot. Measure with nobody at the controls.
- Left alone, the game's idle camera starts orbiting the player after a while (camera state 1 in
  bridge `camera`), so pictures and numbers taken a few seconds apart look in different
  directions. `console setini "fAutoVanityModeDelay:Camera" 100000` and bridge
  `camera_view {firstPerson: true}` before comparing.
- `merged_cull {"rooms": false}` turns the cull through an interior's portals off, for A/B
  pictures and times from the same spot.
- `move_to` across the door plane into the merged room teleports into its cell at the street's
  coordinates (the player falls in the void): load the game again.
- After `set gamehour` jumps, Community Shaders' dynamic cubemap takes seconds to catch up, and the
  outdoor IBL the street merged into an interior is lit with is taken on walking in: after a jump
  from 15:30 to 19:30 the street through the doorway was lit warm and bright. Compare lighting
  across a doorway after a fresh launch, or wait outdoors first.
- Light tests indoors: no `fw <weather>` with the timescale at 0. The change of weather stands at 0 %
  (`outdoors_probe`, `weatherPct`) and every lamp coloured by the weather stays black.
- Exposure and lighting across a crossing: `run_route` with `capture` and a `{"frames": 50}` step
  before the walk out, then the mean colour of fixed screen regions in each frame (a few lines of Python with PIL)
  (`bannered-mare-walk-out-dusk`, `bannered-mare-walk-out-afternoon`). The first frame after the
  crossing still has the old space's exposure, so it tells lighting from exposure.

## Other game versions

### SE 1.5.97

A second game at `E:\Oldrim-1.5.97` (SKSE 2.0.20, Address Library `version-1-5-97-0.bin`
copied from the AE game's plugins folder, trainwreck, no Community Shaders). It shares
`Documents\My Games\Skyrim Special Edition` with AE: logs, crash logs, ini files and saves.

- Deploy by hand: copy `build/RelWithDebInfo/SeamlessSkyrim.dll` and `.pdb` (and the two ini
  files) into `E:\Oldrim-1.5.97\Data\SKSE\Plugins`. `tools\build.ps1` deploys to AE only.
- The MCP server drives it with `SKYRIM_GAME_DIR=E:\Oldrim-1.5.97` (set when the server starts;
  from a script: `SKYRIM_GAME_DIR=... PYTHONPATH=. uv run python script.py` in `tools/skyrim-mcp`).
- The AE saves don't load in 1.5.97 (a crash after loading). `SeamlessTestSE-Riverwood` is a
  1.5.97 save (a new game in Riverwood, past the Survival Mode question); otherwise start from
  the main menu with `coc`/`place_go`. A place whose cell is `Wilderness`
  (`understone-keep-front`, `dragonsreach-porch-look-in`) can't be reached that way:
  `coc Wilderness` picks some cell of that name, here one without a worldspace, and crashes the
  engine (SkyrimSE.exe+2AEF06; on AE too, from Winterhold); go near it first (`player.moveto`) or use `cow MarkarthWorld -44 0` and `move_to`.
- A new game asks about Survival Mode some seconds after the `coc` and the prompt holds the
  player: `message_box("No")`.
- Doors start locked in a new game (the Smelter Overseer's House): a locked door gets no portal
  from outside.
  Whiterun's gate too: a script unlocks it a few seconds after the first arrival.
- Fast travel in a test: `re_call 54824` (the script function `Game.FastTravel`, SE's ID) with three
  `{int: 0}` and `{ref: <map marker>}`: 000162CE Whiterun, 00096A46 Riften, 0004D0F4 Solitude,
  0001C38A Markarth.
- Bridge commands don't run on the main thread there but beside it (the thread number in the log
  differs): what `portal_status` calls must only read.
- The user's mod list runs it through Mod Organizer 2 (`C:\Modding\MO2`, shortcut
  `moshortcut://Skyrim Special Edition 1.5.97:SKSE`). MO2 must be started with `SEAMLESS_AGENT=1`
  in its environment, or the game it launches has no bridge: an MO2 the user started has to be
  closed first. From PowerShell: set `$env:SEAMLESS_AGENT='1'` (and `_BACKGROUND`, `_MUTE`,
  `_LOAD=<save>`, which the plugin reads as with `game_launch`), then
  `Start-Process C:\Modding\MO2\ModOrganizer.exe -ArgumentList '"moshortcut://Skyrim Special Edition 1.5.97:SKSE"'`:
  the inner quotes are needed (unquoted, MO2 started nothing). Starting it again while an MO2
  runs closed both; stop MO2 after `game_quit` and start a fresh one per launch. That game has a save of its own (`Autosave1_2E8FEB0C_...`, routes `*-se`).
- ENB there is deployed by Root Builder: its files are in the game folder only while MO2 runs the
  game. Its settings are `%LOCALAPPDATA%\ModOrganizer\Skyrim Special Edition 1.5.97\overwrite\Root\enbseries.ini`,
  read at launch. `ENBSetParameter` refuses `[EFFECT]` switches. Numpad minus (`press_key 0x4A`,
  OS input) turns all ENB effects off and on in the running game; OS keys can also open the game's
  menus (Wait, Journal) when it has focus: check `paused` after.

### AE 1.6.1170

A third game at `E:\Oldrim-1.6.1170` (SKSE 2.2.6, `versionlib-1-6-1170-0.bin` from the AE game's
plugins folder, trainwreck). Same shared Documents folder.

- It closes at startup: it can't parse the `ContentCatalog.txt` that 1.7.104 writes into the
  shared `%LOCALAPPDATA%\Skyrim Special Edition` (keys `CSV2_<guid>`). Move that file aside until
  the main menu is up, then put it back.
- **It turns the AE game's mods off:** after runs of it (November, 2026-12-26) the shared `Plugins.txt`
  had all plugins but one off and another order, and 1.7.104 quit at startup. Copy the file before, put it back after
  quitting. Lost: order from `loadorder.txt` next to it (untouched), what was on from a save of that
  day (`build/se-port/loadorder/savplugins.py`; Vortex's copy in its profile can be older).
- Its exe on disk is encrypted too: `dump.py` as for 1.5.97. `addrlib.py` reads its
  `versionlib` (format 2).
- Deploy by hand like 1.5.97, into `E:\Oldrim-1.6.1170\Data\SKSE\Plugins`.

### AE 1.6.353

Not on this machine any more (2026-12-26), only its dumped exe. It was a game at `E:\Oldrim-1.6.353` (SKSE 2.1.5, `versionlib-1-6-353-0.bin`, trainwreck, no Community
Shaders), its folder copied from another install. Same shared Documents folder.

- The `ContentCatalog.txt` trap of 1.6.1170 applies: move it aside around the launch. From a
  script, `game_launch` with `SKYRIM_GAME_DIR=E:\Oldrim-1.6.353` as in `start-1170.ps1 -Bridge`;
  the MCP server's own tools then reach it through the bridge.
- It hung at startup on Creation Club files saved with a 1.71 header (newer than it reads):
  seven of them are taken out of its `Skyrim.ccc` (the original is `Skyrim.ccc.before-353-test`).
- AE 1.7.104 saves load (`SeamlessTestBelethors` and the Whiterun routes worked).
- SKSE 2.1.5 shows a dialog for a plugin it refuses ("unsupported version independence method")
  and waits on it.
- Exe encrypted: `dump.py` as above, into `build/se-port/SkyrimSE-1.6.353-mem.exe`;
  `build/se-port/check353.py` compares every hook site and checked byte pattern with 1.6.1170.

### Porting an address

Every engine address is a `REL::RelocationID(se, ae)`; call sites inside a function take
`REL::Relocate(seOffset, aeOffset)`, or `Hooks::Offset(se, ae353, ae, ae1799)` where AE before
1.6.629 or from 1.7.99 differs.

A hook site that isn't the code reversed stops the game at startup (`Hooks::RequireCall`,
`Hooks::RequireVfunc`, `Hooks::RequireBytes`, `Hooks::Require`: a `hooks: ...` critical line in the
plugin log with the bytes found there, or where the call or slot leads, and the other mod's DLL when
a jump there leads into one; a message box; then a breakpoint, which crash loggers report as
`EXCEPTION_BREAKPOINT` in SeamlessSkyrim.dll). The box blames another mod on the builds listed in
`Hooks::ReadOff`, the game version on any other: add a newly ported build there. No hook
is optional, so a wrong offset for one version shows at that version's first launch. A call or
vtable slot leading out of SkyrimSE.exe is another mod's hook: chained, and the mod named in the
log. A user's crash offset is resolved against `build/Release/SeamlessSkyrim.pdb` of that release:
`llvm-symbolizer --obj=build/Release/SeamlessSkyrim.dll 0x180000000+<offset>` (the x64 one in
Visual Studio's `VC/Tools/MSVC/*/bin/Hostx64/x64`).

- The 1.5.97 exe on disk is encrypted (Steam's DRM); its code is read from the running game:
  `python tools/se-port/dump.py <pid> build/se-port/SkyrimSE-1.5.97-mem.exe` once at the main
  menu (game started with `skse64_loader.exe`). The image keeps SKSE's few patches.
- `tools/se-port/addrlib.py <version-1-5-97-0.bin> build/se-port/se-ids.csv` decodes the SE
  Address Library (format 1; AE's `versionlib` files are a newer format, use the MCP server's
  exported table in `tools/skyrim-mcp/.cache`).
- AE->SE candidates: `se_ae.csv`, `se-ae-attempted-match.csv` (save as `attempted.csv`) and
  `offsets-1-6-318-0.csv` from github.com/alandtse/skyrim_vr_address_library into
  `build/se-port`, then `tools/se-port/fullmap.py`. They covered all but 7 of ~100 IDs and were
  right wherever checked; CommonLib's pairs differ once (77453, ENGINE.md).
- `tools/se-port/sepair.py` (run from `tools/skyrim-mcp`): `site` finds a call in SE by its
  callee and position among the calls to it, `refs` votes an SE ID for an AE global by the
  functions referencing it, `dis` shows either side.

## Graphics debugging

- RenderDoc: Community Shaders writes captures to `<game>\Data\SKSE\Plugins\CommunityShaders\Captures`
  and they are deleted when RenderDoc closes them, so copy them out first.
- From an agent: turn on "Enable RenderDoc Capture" in Community Shaders' `SettingsUser.json`,
  launch, then bridge `renderdoc_capture`. FSR frame generation breaks afterwards; relaunch.
  Community Shaders 1.9.1 then compiles every shader again with debug information before the
  main menu (its estimate: 3.5 hours), and writes over some of `ShaderCache`'s named entries
  (`Lighting/*.pso`, `DistantTree`, `Sky`, ...) as it goes: after stopping it, delete the files it
  wrote (newer than the launch, not the hashed `*.hlsl.*` ones) so that they are compiled anew.
- Without Community Shaders (SE 1.5.97): launch with `SEAMLESS_AGENT_RENDERDOC=C:\Program
  Files\RenderDoc\renderdoc.dll`; the plugin loads it before the game creates its device, and
  bridge `renderdoc_capture` works the same. Captures land in `%TEMP%\RenderDoc` (~1 GB each).
- Analysis scripts are in `tools/renderdoc/` and run in RenderDoc's own Python:
  `qrenderdoc --python script.py`, with `RDC_CAPTURE` and `RDC_OUT` set.
