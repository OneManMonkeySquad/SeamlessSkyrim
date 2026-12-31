# Plan: the fork on Community Shaders 1.9.1, 2.0, Bottled Shaders 2.0.19 and Open Shaders 2.29.0

Written 2026-11-26. Steps 1 and 2 are ported (COMMUNITY-SHADERS-PATCH.md, "On Community Shaders
2.0" and "On Bottled Shaders 2.0.19"), and the installer and `tools/make-release.ps1` offer all
three. Goal: one release whose installer patches any of Community Shaders 1.9.1, Community
Shaders 2.0 and Bottled Shaders 2.0.19.

## The bases

| Base | State on 2026-11-26 | Fork branch |
|---|---|---|
| Community Shaders 1.9.1 | released | `seamless-portal` (today) |
| Community Shaders 2.0 | `v2.0.0-rc.2` tagged, not released (2.0.1 released 2026-11-30) | `seamless-portal-2.0`, on `v2.2.2` (released 2026-12-30; `v2.1.5`, `v2.0.7` and `v2.0.1` before) |
| Bottled Shaders 2.0.x | 2.0.19 on Nexus (mod 192816); source `InTheBottle/Bottled-Shaders`, branch `Bottle-Compendium` | `seamless-portal-bs-2.0`, on the commit 2.0.19 was built from (2026-12-19; 2.0.7 and 2.0.3 before) |
| Open Shaders 2.29.0 | Nexus mod 180419; source `alandtse/open-shaders`, tag `v2.29.0` | `seamless-portal-os-2.29`, merged 2026-12-23 (`seamless-portal-os-2.23` on `v2.23.1` before) |

Bottled Shaders 1.0.x (1.0.28) is not a target.

## Order

1. **Community Shaders 2.0:** branch from the upstream tag and redo our 12 commits by hand. The
   fork's 1.9.1 is one squashed commit, so nothing is shared with upstream history and a rebase
   isn't possible. Most of the work is here: from 1.9.1 to 2.0 `dev`, `Lighting.hlsl` changed
   +877/-471, `LightLimitFix.cpp` +1241/-151, `State.cpp` +838/-246, `SharedData.hlsli`
   +341/-51. Start on rc.2, move to 2.0.0 when it is released.
2. **Bottled Shaders 2.0.3:** it merges Community Shaders `dev` every few days, so it is 2.0 plus its
   own changes. Cherry-pick the 2.0 port onto its 2.0.3 commit. Its own changes in our files are
   mostly shaders: `Lighting.hlsl` +739/-157, `DeferredCompositeCS.hlsl` +328/-157,
   `SharedData.hlsli` +293/-92, `Effect.hlsl` +179/-52.
3. **Community Shaders 1.9.1:** stays on `seamless-portal`; a change made on one branch is made
   on the others.

Each branch keeps `SeamlessPortal_*` the same, so SeamlessSkyrim's backend
(`src/Render/Backend.cpp`) needs no change. `COMMUNITY-SHADERS-PATCH.md` says what each change is
for; where a base differs, it says so there.

## Bottled Shaders facts

- Its DLL is `CommunityShaders.dll`, the file layout is Community Shaders'. Its Nexus archives are
  full installs (no fomod, files at the root), 833 files in 2.0.3, 693 in 2.0.7.
- It releases often (212 commits in the 30 days before 2026-11-26). We ship the DLL and the files
  we change, as for Community Shaders, so each option fits one exact release; a Bottled Shaders
  update brings its own DLL back and SeamlessSkyrim falls to the "None" backend until our next
  release.
- 2.0.3 is `Bottle-Compendium` `e022b1c7`, 2.0.7 is `9d4e2b62` (no tags; `CMakeLists.txt` says
  2.0.0): found by comparing the archive's shaders with the branch's history, all equal there,
  the DLL built within the hour of it. The next release is found the same way. 2.0.19 is
  `91f41a1ce`, found by its upload time and changelog only (COMMUNITY-SHADERS-PATCH.md).
- Nexus lists a mod's files, with upload times, sizes and changelogs, without a login:
  `modFiles(modId: 192816, gameId: 1704)` at `https://api.nexusmods.com/v2/graphql`. The files
  page answers scripts with 403.
- GPL-3.0: publish the branch, as for the Community Shaders fork (`SOURCE.txt`).

## Open Shaders facts

- Its DLL is `CommunityShaders.dll`, the layout Community Shaders'. A fork of Community Shaders
  `dev` with many features of its own, not Bottled Shaders.
- Releases are tagged (`vX.Y.Z`), about every four days since August 2026: each update brings its
  own DLL back, and SeamlessSkyrim falls to the "None" backend until our next release.

## Installer

One group, exactly one of: Community Shaders 1.9.1, Community Shaders 2.0, Bottled Shaders 2.0.19,
none. Each option is its own folder in the archive.

- MO2 preselects with `fileDependency`: Bottled Shaders by `Shaders\Features\SnowCover.ini`
  (in use since `baa3733`), 2.0 against 1.0 by `Rainbows.ini`; Community Shaders 2.0 against 1.9
  by `ViewAtmosphere.ini` or `SceneManager.ini`. Vortex can't (it answers from its plugin list), so
  the option texts name the exact version.
- `tools/make-release.ps1` builds and gathers each branch (`$forks`). `tools/build.ps1
  -CommunityShaders -CsFork <worktree>` builds the one the test game has; `deploy-vortex-mod.ps1`
  stages one fork into the SeamlessSkyrim mod (`-CsFork`, `-CsBase`, 1.9.1 by default).

## Testing

Each base is a separate game setup. The suite has to pass on each, and the bridge can't tell them
apart today: `portal_status` should report which base the fork was built on (an export, e.g.
`SeamlessPortal_Base()`).
