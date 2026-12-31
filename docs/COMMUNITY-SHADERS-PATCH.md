# Changes to Community Shaders for SeamlessSkyrim

With Community Shaders installed, SeamlessSkyrim needs this patched version of it (without
Community Shaders, on the game's own shaders or ENB, the plugin does the work itself: see
RENDER-BACKENDS.md). The fork lives in
`E:\projects\CommunityShaders-Seamless`, branch `seamless-portal`, based on release **1.9.1**
(commit `265c28f`). `git diff 265c28f..seamless-portal` is the complete patch, and a rebase onto
a newer release is the way to carry it forward.

Published source (GPL-3.0, required because releases ship the patched DLL):
https://github.com/OneManMonkeySquad/CommunityShaders-Seamless, branch `seamless-portal`, which
the local branch tracks (remote `fork`).

This file says what each change is for, so it can be redone by hand if the code around
it has moved.

Installed files that differ from stock 1.9.1 (`git diff --stat 265c28f..seamless-portal -- package
features` in the fork lists them):

- `Data/SKSE/Plugins/CommunityShaders.dll` (+ `.pdb`)
- `Data/Shaders/Lighting.hlsl`
- `Data/Shaders/Common/SharedData.hlsli`
- `Data/Shaders/Common/Permutation.hlsli`
- `Data/Shaders/Utility.hlsl`
- `Data/Shaders/Effect.hlsl`
- `Data/Shaders/ISSAOComposite.hlsl`
- `Data/Shaders/Water.hlsl`
- `Data/Shaders/Particle.hlsl`
- `Data/Shaders/Skylighting/UpdateProbesCS.hlsl`
- `Data/Shaders/DeferredCompositeCS.hlsl`
- `Data/Shaders/IBL/IBL.hlsli`
- `Data/Shaders/IBL/DiffuseIBLCS.hlsl`
- `Data/Shaders/RealRain/Layers.hlsl` (2.0 only)
- `Data/Shaders/ISVolumetricLightingAccumulateCS.hlsl` (2.0 only)

After changing an include (`Common/*.hlsli`) the shaders compile again for minutes: every base
notices it now (1.9.1 and 2.0 through `ShaderSourcesDigest`, below). BUILD.md, "Community Shaders
fork".

## On Community Shaders 2.0

Branch `seamless-portal-2.0`, in the worktree `E:\projects\CommunityShaders-Seamless-2.0` (same
repository), based on upstream's release tag `v2.2.2` (`226b1bad2`): the commits of
`seamless-portal` redone on it, one each (`git diff v2.2.2..seamless-portal-2.0`); the earlier
ports stay as the local branches `seamless-portal-2.1.5`, `seamless-portal-2.0.7`,
`seamless-portal-2.0.1` and `seamless-portal-2.0-pr3286` (the pre-release `v2.0.0-pr3286`).
The 1.9.1 base is one squashed commit with no history shared with upstream, so a commit is carried
across with `git cherry-pick`, not a rebase. A newer 2.0 tag is reached with `git rebase --onto
<tag> <old tag> seamless-portal-2.0`. Stage only the files resolved: the worktree's CommonLibSSE
submodule is still checked out at the old tag's commit, and `git add -u` put it back into the
first commit (check `git log <tag>.. -- extern`). From 2.0.1 to 2.0.7 upstream reworked code under
a third of the commits, from 2.0.7 to 2.1.5 mostly the lighting and grass shaders, from 2.1.5 to
2.2.2 little (raindrops, Sky Sync, the sun's cascades, the tag's bits); the items below say where. Bottled Shaders 2.0.19 merges upstream `dev` of 2026-12-18, between the two:
`docs/future/SHADER-BASES.md`.

Where 2.0 differs from 1.9.1, and what the port does about it:

- `ExtraShaderDescriptor` bits 7-17 are upstream's: the tag is bits 18-22 (17-21 on 2.1.5, 15-19 on 2.0.7).
- `SharedDataCB` is `src/SharedData.h` (`kSeamlessData` beside it); `SeamlessData` is its last
  field. The world's copy is upstream's `State::sharedData`, which replaces
  `lastSharedData`.
- Linear Lighting converts the engine's colours into its working space before the shaders see them.
  SeamlessSkyrim's are the game's: the plugin converts the merged rooms' directional colour and fog
  colours through `SeamlessPortal_ColorToWorking(float[3])` before sending them (`Working` in
  `Render/Backend.cpp`); the shaders use them as they are. Not the light through a doorway
  (`SeamlessRoomDaylight`, `SeamlessHostDaylight`): it is measured off the drawn scene, already in
  the working space; what goes into it from the game's colours (the street eye's tint, the street's
  ground light before it is measured) is converted where it is made (`Render::Backend::ToWorking`). Converted again, values over 1 grew faster than linearly, and what of the lit
  room the street's measurement took in ran away (Bottled Shaders, the screen white in seconds). The merged
  ambient (`SeamlessRemoteAmbientFor`) is converted in the shader after the directional blend, where
  the engine converts each axis' colour before it: close, not equal, between the axes. The portal
  pass's sun colour is built as the world's (`LightColorToWorking`, the fade, `GetSunlightScale`).
- Sky Sync gives the world's sun a colour already in the working space
  (`LinearLighting::SetSunlightColor`, no sunlight scale). SeamlessSkyrim copies that light's
  colour onto the portal scene's sun, which Linear Lighting then converted again: the city
  behind Whiterun's gate was white wherever the sun fell. New export
  `SeamlessPortal_GameLightColor(const NiLight*, float[3])`: a light's colour as the game's (the
  override undone: divided by the sunlight scale, AP1 to sRGB gamut, `LinearToSRGB`), which
  SeamlessSkyrim's outdoor snapshot takes (`Render::Backend::GameLightColor`; the light's own
  colour without the export).
- The engine's sun reaches the shaders as its converted colour times the image space's sunlight
  scale. The merged street's is sent the same way: the plugin's backend multiplies after
  `SeamlessPortal_ColorToWorking` (`SetMergedLighting`'s `a_sunScale`). Multiplied before, a scale
  of 1.6 came out as 2.8.
- IBL runs indoors too (its interior switch is gone), so its textures hold the interior's IBL there.
  The street merged into an interior reads a copy taken outdoors: `IBL::outdoorIBLTexture` (row 0
  the environment's SH, row 1 the sky's), filled at the end of each outdoor `Prepass`, bound at
  PS t29 and, for the deferred composite, CS t29 (`OutdoorIBLTexture`, `GetStreetDiffuseIBL`; t75
  until 2.0.7, now `WindowShadow.hlsli`'s).
  `BindForPortal` is gone: IBL is off in a portal pass, and the world's bindings stay.
- 2.0.7's `DiffuseIBLCS` keeps the DALC-to-IBL ratio in the fourth texel of the environment's
  texture (`GetCachedIBLRatio`), worked out against the frame's ambient. The street merged into an
  interior works its own out against its ambient (`GetIBLRatio(dalc0, ibl0)`, the same formula),
  and the hold after a walk out works it out anew from the held SH (`DiffuseIBLCS` runs then too).
- Skylighting: `SeamlessSettle` takes the padding after `AccumulateOcclusion`; a zenith frame
  (no occlusion sample) doesn't count as one of the 16 settled updates.
- Sky Sync computes vanilla's sun path itself: `OutdoorSunDirection` is `GetSunDirectionAtHour`,
  `HoldLowSunDirection` and `ClampDirection`; the vanilla position SeamlessSkyrim passes is unused.
- Terrain Shadows: `EnableTerrainShadow` is upstream's `IsShadowMapReady()`, the player's
  worldspace's; a portal pass asks the same of `portalWorldspace`. 2.0.7 loads the heightmap in a
  class of its own, `TerrainHeightMap`: `LoadForCurrentWorldspace(portalWorldspace)` takes the
  gate's worldspace where the player's has none, `IsReady(worldspace)` answers for the portal pass.
- Screen Space Shadows: 2.0.7 compiles the raymarch on its shader pool and draws no contact shadows
  until it is done. `PostPrepass` asks for it (`GetComputeRaymarch`) while the shadows aren't drawn
  (indoors), in place of 1.9.1's `PrecompileRaymarch`.
- Grass Optimizations was rewritten: its captures hold their shape and texture, so the crash fix
  in `GrassBucketStore::StageRemoval` isn't needed; the cull shader is compiled at setup upstream;
  the HiZ shaders moved to `HiZPyramid` (`CompileShaders`, called from its `SetupResources`).
- Frame generation also resets on upstream's `ShouldResetHistory()`. A camera cut still resets
  frame generation only, not the upscaler's history (`RequestHistoryReset` would do both).
- `Particle.hlsl`: refractive rain (`REFRACTIVE_RAIN`, new) in the merged street is lit by the
  street's light too, without the interior's point lights.
- Physical Sky (with View Atmosphere) draws the sky and the haze over the distance outdoors and is
  off indoors: through the doorway the street showed the vanilla dome (the Bannered Mare's sky mode
  2: a flat gradient) and its mountains without haze. `SeamlessPortal_SetStreetSky(TESWorldSpace*,
  const float[11])`, sent with `SetInteriorSun` (rows of the rotation street to interior, z scale,
  z offset; `nullptr` = none), lets `PhysicalSky::Reset` run indoors as for its own
  `forceEnableAllInteriorCells`, with the street's worldspace (whitelist, `zBottom` moved into the
  interior's coordinates) and the sun and moons from `SkySync::SeamlessStreetDirections` (where they
  stand outdoors, turned into the interior). Sky Sync itself stays off indoors: it would turn and
  recolour the interior's directional light. `LinearLighting` keeps its π directional multiplier
  indoors, so the interior's light is as before; it asks `Util::IsInterior()` for that, not
  Physical Sky's state, which is the previous frame's: in the frame the player walked out, the
  outdoor sun came in at π times, and the street flashed white. 2.0.7 runs Physical Sky indoors
  only when forced (`IsActive`), and Sky Sync then prepares the bodies' directions without steering
  the light (`interiorCelestialsRequested`; `directionalLightEnabled` off, so
  `OwnsDirectionalLight()` is false). The street counts as forced (`seamlessStreet.worldspace`),
  brings its own directions (none requested), and Physical Sky makes its colours for
  `SeamlessStreetSunlight` with no light owned (`skySync.active || seamlessStreetActive`). Sky
  Sync's `seamlessStreet` is `!active` with Interior Sun's `seamlessSun`. Indoors `LinearLighting`
  drops the π only where Physical Sky owns the light (a sunlit interior). The medium (`PostWaterComposite`) then fogs the whole
  frame, the interior's short distances included; at the Bannered Mare the room looked the same with
  it and without. `globals::game::calendar` can be null there: `Util::Climate::GetCalendar()`.
- New in 2.1.5:
  - `Lighting.hlsl` takes its ambient, IBL included, from `GetAmbientLighting` in three places.
    `SeamlessAmbientLighting` stands in for it in all three: a merged shape's own ambient (the
    street's with its IBL), then the light through the doorway, added after IBL.
  - `RunGrass.hlsl` works the sun's colour out in the vertex shader (`GetGrassSunColor`): the street's
    goes in there; the ambient is asked for twice, for a blade's front and back.
  - The probe volumes of Skylighting (about 125 MB) were freed after 60 frames indoors, the map of
    `TerrainHeightMap` after 3600: both stay. A seamless walk out has no loading screen to hide making
    them again. Physical Sky's cloud targets and View Atmosphere's are still freed after 600 idle
    frames; they come back when the street is merged in, before the player walks out.
  - Extended Materials draws the ground from pages kept by worldspace coordinates (`TerrainVT`, filled
    from what the last frames asked for), and flat grey where there is no page. A street merged into
    an interior is drawn moved and turned, and indoors no page was made: its ground was grey.
    - `Common/SeamlessGround.hlsli` turns a drawn position into the street's worldspace (from
      `ShaderData::streetGround`), for the page lookups (`ExtendedMaterialsTerrainVT.hlsli`), the
      requests (`TerrainVTFeedback.cs.hlsl`), the bake and the objects that fade into the ground
      (`Lighting.hlsl`); `State::SeamlessGroundPosition` for the DLL. Not in `Seamless.hlsli`: the
      other bases have no such pages, and their players would compile every shader again.
    - Between two doors of different sizes the street is drawn scaled (`PlacementOf`): the rows'
      length is the scale back (`Offset` for distances, `Direction` for unit vectors).
    - `Util::ForEachGridCell` gives the merged street's cells indoors (`SeamlessPortal_SetStreetCells`),
      `LodTerrain::CurrentLandWorldSpace` its worldspace.
    - Pages and the land data behind them (`LodTerrain`) stay when the player goes indoors. Thrown away
      there, the ground was blurred for some frames after every walk out, and clearing the
      20 MB of land data took 10-12 ms of each crossing's frame, both ways.
    - Distant land isn't snapped to the land heights while a street is merged into an interior.
  - The world's cascades are fitted to a sphere and snapped to texels
    (`ShadowCascadeStabilityFix`); the sun of the space behind a gate is placed the same way, or its
    shadows shifted at the crossing. (2.1.5 also kept the far cascades for up to 16 frames, which
    `SpaceChanged` and `GateCrossed` had to drop; 2.2 draws them every frame.)
  - Interior Sun's mapped windows and detected openings are off while `seamlessSun` is on: the shadow
    maps hold the street alone then.
  - Real Rain draws rain up to 40 m away on shells around the camera, over the whole frame.
    `SeamlessRainMasked` (`RealRain/Layers.hlsl`) counts only the part of a line of sight in the rain's
    own space, by the engine rain's rule (`Particle.hlsl`). Its curtains start at 200 m: not masked.
  - `Integrity` compares the installed shaders with a list made when the DLL is built: build again
    after a change to a shader, or the log and the home page call it modified. The DLL is unsigned:
    they call it no official build.
  - Merged city gates, as on Open Shaders 2.29.0 (below), but:
    - The sun's sharp shadow comes from the engine's screen-space mask (PS t14, grass t1), not from the
      cascades: `SeamlessPortal_SunFromMask` has the plugin make the merged side's mask as without
      Community Shaders (`NativeMergedSun.cpp`) and put its pixels into the engine's. Only the soft
      shadows (t98, t18) go by the shape's tag. The features don't take the maps of that second mask draw
      for the world's (`State::DrawsMergedSunMask`).
    - `SeamlessRainMasked` (`RealRain/Layers.hlsl`) leaves the shells whole while the rain shape before
      them is tagged as unmasked.
    - Not there: the light in the air (volumetric lighting) of the merged side by its own shadow maps.
- New in 2.2.2:
  - A raindrop's light is worked out in linear colour (`Raindrop::ShadeDrop`, `RealRain/NearDrop.hlsli`):
    the merged street's sun goes through `ColorManagement::SceneToLinear` as the world's does.
  - Sky Sync puts the lightning flash into the engine's ambient (`AddFlashAmbient`), not the sun. The
    street seen from inside doesn't flash, as before: its ambient comes from the weather's record.
  - Extended Materials' "Extend Terrain Into LOD" can be switched off (on by default): loaded land then
    fades to its low-detail texture by `LODBlendRingFix`'s ring round the player. Not run with it off.
- IBL past its fallback distance (1024 units, on by default) is the sky's part alone:
  - `GetIBLReflectionFallbackFactor` takes the weight of the light without IBL off the fade (texel 4 of
    IBL's textures, `HeldIBL`): that light is in the environment's part, and on the first walk out after
    loading a game indoors everything past the distance was black until it had faded.
  - `GetStreetDiffuseIBL` takes the position and does the same to the street seen from inside, which
    was brighter there than outside.
- The light in the air (Volumetric Lighting) of the street merged into an interior:
  `VolumetricLighting::EarlyPrepass` takes such an interior (`seamlessSun`) for outdoors, so the
  exterior's switch and quality stay across the door; `SetGenerateResources` binds the per-frame
  buffer without Physical Sky too (the doorways are camera-relative);
  `ISVolumetricLightingAccumulateCS.hlsl` (`IsInInterior`) lights the street's air as outdoors and
  no air of a room beside it, either way round (`SeamlessSeenRoom`; a gate's two sides as before).
  `SeamlessPortal_StreetAir` tells the plugin, which sets the weather's values and the sun's colour.
- Fog: the merged fog is applied on upstream's vanilla fog path in `Lighting.hlsl`, `Effect.hlsl`
  and `ISSAOComposite.hlsl`. With View Atmosphere composing (`PostWaterComposite`, also with the
  street's Physical Sky) the street gets the medium instead, as outdoors.

## On Bottled Shaders 2.0.19

Branch `seamless-portal-bs-2.0`, in the worktree `E:\projects\BottledShaders-Seamless-2.0` (same
repository, remote `bottled` = `InTheBottle/Bottled-Shaders`), based on `Bottle-Compendium` at
`91f41a1ce`: the commits of `seamless-portal-2.0` cherry-picked onto it. Releases have no tag; a
release's commit is the one whose shaders equal its archive's (CRLF aside; 2.0.7: all 516 source
shaders, the DLL built 20 minutes after the commit). 2.0.19 was found by date alone: the last commit
before its upload (Nexus file 860372, 2026-12-19 01:02 UTC, 33 minutes after the commit), whose
change, a DLL added to the incompatible list, is its changelog's; not compared with the archive. The
next release is reached with `git rebase --onto <commit> 91f41a1ce seamless-portal-bs-2.0`; the
earlier ports stay as the local branches `seamless-portal-bs-2.0.3` and `seamless-portal-bs-2.0.7`.
Bottled Shaders is Community Shaders 2.0 `dev` plus its own features, so everything in "On
Community Shaders 2.0" holds; on top of it:

- `ExtraShaderDescriptor` has four bits free (27, 28, 30, 31; 2.0.19 took 26 and 29): the tag is
  bits 26-30 of `ExtraFeatureDescriptor`, whose users each mask their own bits.
  `SharedData.hlsli` says so before including `Common/Seamless.hlsli` (`SEAMLESS_TAG_DESCRIPTOR`,
  `SEAMLESS_TAG_SHIFT`); `State::UpdateLightingShaderPermutation` and `LightLimitFix` write and read
  it there.
- Every texture slot is declared somewhere. `IBL::outdoorIBLTexture` is at PS t29, the one slot no
  shader `Lighting.hlsl` includes declares and no feature binds for pixel shaders; Physical Sky's
  volumetrics compute shader, which also includes `IBL.hlsli`, binds its own there. Only
  `Lighting.hlsl` reads it: the composite no longer adds the diffuse ambient.
- `Lighting.hlsl`: Snow
  Cover leaves `SeamlessShapeRemote` shapes alone (its settings are the player's space's, so a room
  merged into a snowy street would be snowed on). The world shadow takes upstream's cloud argument, and the
  directional shadow's two `DEFERRED` forms both take the portal pass.
- `Particle.hlsl`: its refractive rain has no directional term; only its point lights are left out
  in the merged street.
- Radiance Cascades (in place of 2.0.7's Screen Space GI) replaces the ambient (`ReplaceAmbient`,
  on): the composite keeps a share of the game's (0.25 indoors) and adds light traced through the
  screen and the camera space's own voxels (its interior cell's references) or Skylighting's
  probes. None of that is the merged space's: through the Bannered Mare's doorway the street was
  lit by the inn's warm room under Screen Space GI. Pixels of any merged space
  (`SeamlessPixelSpace >= 0`) take none of it and keep their ambient whole (`rcActive` in
  `DeferredCompositeCS.hlsl`), as do the eyes of merged shapes (`SeamlessShapeRemote`, drawn
  forward). A compute pass that turns a pixel into a position needs
  `FrameBuffer::DynamicResolutionParams2.xy` on its uv (an upscaler draws into a corner of the
  buffer); the composite has it.
- `TerrainHeightMap` keeps its map indoors (2.0.19 freed it after 3600 frames there): a seamless
  walk out has no loading screen to hide reading it again and Terrain Shadows' precompute.
- Sky Sync adds the aurora's light to the steered sun and the lightning flash after it
  (`ApplyLightColor`); `SteeredLightColor` is that light before the flash, which
  `SeamlessStreetSunlight` gives the street.
- Histogram Auto Exposure no longer has Interior Brightening, and with it went the 2.0.7 port's
  easing of it.
- Reverse Z-Buffer (on by default): the scene's depth runs from 1 near to 0 far. Its hooks reverse
  a camera's projection when it is put into the renderer's state (`SetCameraData`, ID 77503) with
  one of its depth targets bound (the portal pass's own target is made like `kMAIN_COPY`, so it
  counts), turn round the depth states and clears bound with such a target, the clear's value by
  the camera put there last. SeamlessSkyrim's side:
  - The portal pass puts its camera into the state before clearing its depth: after the portal's
    shadow maps the last camera was a cascade's, the depth was cleared as standard, nothing drew,
    and a city gate's picture was the bare sky (the world's own low-detail copy of the city showed
    through the masked gatehouse).
  - The doorway picture and a stand-in's capture read the portal's depth as reversed
    (`Render::SceneDepthReversed`, from the main view's matrix): empty is 0, and turned into
    standard depth (1 - depth) every distant pixel rounded to empty.
  - Their depth states stay standard; Reverse Z-Buffer turns them round itself.

## On Open Shaders 2.29.0

Branch `seamless-portal-os-2.29`, in the worktree `E:\projects\OpenShaders-Seamless-2.29` (same
repository, remote `open` = `alandtse/open-shaders`): `seamless-portal-os-2.23` (the commits of
`seamless-portal-2.0` cherry-picked onto `v2.23.1`) with the tag `v2.29.0` merged in. The next
release is merged the same way; `git diff v2.29.0` is our patch. Open Shaders is a fork of Community Shaders `dev`
(merge base 2026-11-18) with ~3900 commits of its own, not Community Shaders 2.0 or Bottled
Shaders. Where it differs from 2.0:

- `ExtraShaderDescriptor` has no five bits free: the tag is bits 26-30 of `ExtraFeatureDescriptor`,
  as on Bottled Shaders.
- `SharedDataCB` is in `State.h` (no `src/SharedData.h`), ours after `WindFieldPreviousTransientImpulses`.
  The world's copy, which a portal pass puts back, is Open Shaders' own `State::sharedData`.
- `FrameBuffer::CameraViewProjInverse` and `CameraPosAdjust` are per-eye arrays: `[0]`.
- Linear Lighting converts in the shaders (`Color::DirectionalLight`, `Color::Ambient`,
  `Color::Fog`), not on upload: the merged colours are uploaded as the game's (`working` is the
  identity) and go through the same functions as the engine's. Rain lit by the street:
  `Color::GamutTransform` and `AdjustUtilityColor`, as `GetDirLightColor`. With Physical
  Sky the engine's sun is in working colours (`isDirLightLinear`, which skips the shaders'
  conversion): `SeamlessPortal_GameLightColor` and `_StreetSunlightScaled` turn it back into the
  game's (`LinearLighting::LinearSunlightToGame`), and `isDirLightLinear` is off in a portal pass.
- The first frame after a crossing (fixed only here; by the code, Community Shaders 1.9.1 has
  the first of these too and Open Shaders 2.23 the first three):
  - `LinearLighting::GetCommonBufferData` takes the sunlight scale itself in the world: the shared
    data goes out before `Prepass` takes it, and the sun was divided by the old space's.
  - `Skylighting::Prepass` captures no occlusion indoors. Nothing reads the probes there, and drawn in
    the middle of the world it left the engine its own view and no colour target.
  - `ShadowCasterManager::DrainSessionReset`, taken out of `ScheduleShadowCasters` and called by
    `SeamlessPortal_SpaceChanged`: the scheduler does a pending reset and skips its pass.
  - `SeamlessPortal_SpaceChanged` runs `InteriorSun::EarlyPrepass`, which says whether the room has
    sun; its turn is after the frame's shadow maps are culled.
  - `ShadowCasterManager` fades a light's first shadow in over 0.25 s, for a light the player already
    sees without one. Not for as many frames after a session reset as there are shadow slots
    (`s_sessionResetFrame` in `AdmitRedraw`): with no loading screen over it, Pinewatch's lights shone
    through the walls for that long.
  - `Deferred::EarlyPrepasses` clears the engine's current depth target, or the first volumetric
    lighting of a session binds the cascades as a target again (ENGINE.md, Crossing).
- Physical Sky (since 2.29) and `SeamlessPortal_SetStreetSky`: as in 2.0. Its sunlight
  transmittance is 1 in an interior, so the street merged into one takes it from
  `PhysSky::SampleSeamlessStreetTr` (`PhysicalSky/Common.hlsli`), in `Lighting`, `RunGrass` and
  `DistantTree`. The 2.0 and Bottled Shaders ports don't have it.
- Interior Sun's window masks and opening depth are off while `seamlessSun` is on: the shadow maps
  are the street's then.
- Skylighting updates a few probe slices per capture (`EnableIncrementalProbeUpdates`):
  `SeamlessSettle` also forces every slice (`forcedFullUpdateFrames`), or most probes would not
  settle. Its CB field is `SkylightingCB::_pad4[0]` / `pad0.x`.
- IBL has `DisableInInteriors`: `Prepass` returns early indoors, so `outdoorIBLTexture` is
  bound before that check, at t108 (`kOutdoorIBLSlot`; grass wind has t108 in the vertex and its own
  compute shaders only). Texel 3 of IBL's textures is Open Shaders' cached ratio, ours is texel 4. `GetIBLRatio` takes the DALC and IBL it compares; `GetStreetDiffuseIBL` returns gamma
  space, as `GetDiffuseIBL`.
- The deferred composite reconstructs the ambient only with Screen Space GI; there is no
  `ReplaceAmbient` and no Histogram Auto Exposure interior brightening, so Bottled Shaders'
  changes to those are not ported. Snow Cover is: `snowActive` is false for `SeamlessShapeRemote`.
- Screen Space Shadows compiles in the background by itself; we only queue its variant indoors.
- Volumetric Shadows reads the shadow maps from the renderer, not from PS t4: `Build` takes the
  real views; `RestoreWorld` builds from the engine's targets again. `UploadShadowLight` also
  binds the cascades at t99 (`LightLimitFix::GetDirectionalShadow`), the portal's own in a portal pass.
- Terrain Shadows' height map is `TerrainHeightMap`'s, as in 2.0. `GetCommonBufferData` returns nothing when LOD Shadows replaces it. What LOD
  Shadows does in a portal pass (behind a city gate) is not looked at.
- Light Limit Fix: `ProcessLight(bsLight, niLight)`, then `SetPointLightTypeFlags` (spot or
  omni, which the shader reads); `eyePositionCached` is per eye. Only `LightFlags::Shadow` exists.
- Frame generation: `needsReset` is stored every present (`hdrParamsChanged || cameraCut`).
- `DistantTree.hlsl` (all four forks): with the street merged into an interior
  (`SeamlessParams().w`), every distant tree is the street's (an interior has no LOD), so it takes
  the street's directional colour, ambient and outdoor IBL (`GetStreetDiffuseIBL`), no tag needed.
  Lit by the interior's, the forest behind Whiterun Stables' doorway was black.
- **Merged city gates** (`Backend::CanMergeGates`: a fork that exports `SeamlessPortal_SetMergedSun`;
  this one and 2.1.5, whose differences are under "New in 2.1.5"; the others keep the portal pass). A gate is always room 0. No change to a common
  include:
  - Two sets of the sun's shadows, the world's and the merged side's (`State::mergedSun`), bound at
    t98, t99 and t18 by the shape's tag in `UpdateLightingShaderPermutation` (`Deferred::BindSunShadows`,
    `VolumetricShadows::ExchangeCopy`). Every shader that reads them asks for a tag, but `DistantTree`,
    which `State::Draw` gives the world's.
  - Skylighting's occlusion maps need nothing: the plugin's `SkyCoverHook` wraps the fork's hook of the
    same slot (ENGINE.md, Rendering a second view).
  - Grass is tagged (`BSGrassShader_SetupGeometry`; `RunGrass.hlsl` masks by the tag). Grass
    Optimizations draws from its own copy of the instances, where they grew: buckets of a merged
    space's grass are skipped (`SeamlessPortal_MergedGrass`) and its native shapes drawn instead
    (`NiNode_OnVisible`), the street's behind an interior's door too. `GrassBucketKey::seamlessCity`
    keeps a city's grass and the land's out of one bucket.
  - `Particle.hlsl` and `Water.hlsl` leave shapes tagged as unmasked whole: the rain, which both sides
    share, was cut at the gate and not seen beyond it.
  - `SeamlessPortal_GateCrossed` in place of `SpaceChanged` at the crossing.
- `cmake --install` refuses any prefix but `build/ALL/aio` (it empties the prefix first), and
  compares it as a string: give none.

## What the shaders read of SeamlessSkyrim

The DLL doesn't know these fields. Three things carry them, and a new field changes none in any
base, only the version below:

- **The data:** `float4 SeamlessData[64]`, the last field of the `SharedData` cbuffer (b5). The
  plugin sends it whole, `SeamlessPortal_SetShaderData(int view, const float*, int float4s)`: view 0
  is copied into the shared data by `UpdateSharedData`, view 1 by `BeginPortalSharedData` (one
  space: room 0's doorway only, the far door's clip, no daylight or front fog).
  `Render::ShaderData` (`src/Render/ShaderData.h`) is its layout, built in `Render/Backend.cpp`
  (`WorldData`, `PortalData`).
- **The include:** `Common/Seamless.hlsli`, the same file in every base, kept in SeamlessSkyrim's
  `shaders/Common/` and copied into each fork's `package/Shaders/Common/`. It holds the field
  accessors and every `Seamless*` function. `SharedData.hlsli` includes it inside its namespace
  after the cbuffer. The accessors are functions (`SharedData::SeamlessParams()`): the shader
  compiler's preprocessor doesn't expand a macro written after `SharedData::`. Open Shaders, whose
  frame buffer is per eye, defines `SEAMLESS_VIEW_PROJ_INVERSE` and `SEAMLESS_CAMERA_POS_ADJUST`
  before the include.
- **The shape's tag:** five bits of `ExtraShaderDescriptor`, from the plugin's
  `SeamlessPortal_ShapeTag(BSRenderPass*)` in `UpdateLightingShaderPermutation` (bit 0 a merged
  room's shape, 1 the player's, 2-3 which room, 4 drawn into a shadow map). A base names only
  where they start: `Permutation::ExtraFlags::SeamlessShift` and `State::kSeamlessTagShift`
  (1.9.1: 7, 2.0: 15). Bottled Shaders and Open Shaders have no five bits free there and keep
  them in `ExtraFeatureDescriptor` (from 26), named by `SEAMLESS_TAG_DESCRIPTOR` and
  `SEAMLESS_TAG_SHIFT` before the include. The include's `SeamlessShape*` macros read them.

Not a constant buffer or texture slot of the plugin's own: across the four bases every `b` slot is
taken somewhere (b3, b7, b8, b13) and Bottled Shaders uses textures up to t127.

**The version:** one number, `Render::kShaderDataVersion` (`src/Render/ShaderData.h`), repeated
as `#define SEAMLESS_VERSION` in `Seamless.hlsli` and as `kSeamlessVersion` in each base's
`src/XSEPlugin.cpp` (export `SeamlessPortal_Version`). Bump all of them, and build every base,
with any change to the data's layout or a field's meaning, or to an export's signature or meaning.
The plugin reads the DLL's through the export and the include's from the installed
`Data/Shaders/Common/Seamless.hlsli` (where the shaders are compiled from, relative to the working
directory as Community Shaders reads it), and drives the patch only when both equal its own; else
the backend is None and the player is told (RENDER-BACKENDS.md). A player gets a patch of another
release when an installer choice was kept from an older install or Community Shaders was
reinstalled over part of it; its shaders would read the block by another layout. A patch from
before the version (0.11.2 and earlier) has neither and counts as older. `make-release.ps1` stops
when one of them differs.

Carrying the patch to a new base: copy the include, add the cbuffer field and the shift, and redo
the call sites in the shaders below and the DLL changes that aren't shader fields.

## DLL

Exports used by SeamlessSkyrim (looked up with `GetProcAddress`). `SeamlessPortal_SetShaderData`
or `SeamlessPortal_BeginPass` (before 0.8) makes a Community Shaders a patch; the version (above)
whether it is used. `SetShaderData`, `BeginPass`, `EndPass` and `SetInteriorSun`, which every
base's patch of this version has, are asserted at startup and called without a check. In the table, a row named `Backend::...` is no export: it is a
field of the shader data, set through `Render::Backend`.

| Export | Purpose |
|---|---|
| `int SeamlessPortal_Version()` | `kSeamlessVersion` (above). |
| `bool SeamlessPortal_Running()` | `errors.empty()`: false when Community Shaders found a DLL it can't run with and installed none of its hooks. The plugin then uses the native backend. |
| `SeamlessPortal_SetShaderData(int view, const float*, int)` | Above. |
| `bool SeamlessPortal_StreetIBL()` | `IBL::SeamlessStreetIBL()`: the street merged into an interior can take the sky's IBL; the plugin then sends `SeamlessParams.w` 2. |
| `SeamlessPortal_ColorToWorking(float[3])` | 2.0 and Bottled Shaders only: a colour of the game's into Linear Lighting's working space. |
| `SeamlessPortal_BeginPass(NiDirectionalLight*, bool interior)` / `SeamlessPortal_EndPass()` | Around the separate portal pass: per-frame shared data (directional light, ambient SH, `InInterior`, no directional shadows) and the feature buffer describe the space behind the door, then the world's data is put back. Also starts precompiling the composite shaders. |
| `SeamlessPortal_SetStreetCells(TESObjectCELL* const*, int count)` | 2.1.5 and later: the cells of the street merged into the interior the player is in, each frame; 0: none. For the ground's pages ("New in 2.1.5"). |
| `bool SeamlessPortal_StreetAir()` | 2.1.5 and later, true: the street merged into an interior has its light in the air, kept out of the room's. |
| `bool SeamlessPortal_SunFromMask()` | 2.1.5 and later, true: the sun's sharp shadow is read from the engine's mask, so the plugin composes the merged side of a gate into that ("New in 2.1.5"). |
| `SeamlessPortal_SetMergedSun(BSShadowDirectionalLight*, ID3D11ShaderResourceView* shadowMaps, ID3D11ShaderResourceView* volumetricShadowMaps)` | Open Shaders 2.29.0 and 2.1.5 or later; having it is what lets city gates be merged. As `SetPortalShadows`, for the merged other side of a gate, before each player view; `nullptr` = none. |
| `SeamlessPortal_SetPortalShadows(BSShadowDirectionalLight*, ID3D11ShaderResourceView* shadowMaps, ID3D11ShaderResourceView* volumetricShadowMaps)` | The sun's shadows of the outdoor space the next portal passes draw: the plugin ran that space's own sun shadow light with the portal camera into shadow map arrays made like `kSHADOWMAPS_ESRAM` and `kVOLUMETRIC_LIGHTING_SHADOWMAPS_ESRAM` (`State::portalShadows`); `nullptr` = none. `BeginPortalSharedData` then sets `HasDirectionalShadows`, uploads the light to t98 (`Deferred::UploadShadowLight`, split out of `CopyShadowLightData`) and builds the VSM from those arrays (`VolumetricShadows::Build`, split out of `CopyShadowLightData`, into the same textures); `EndPortalSharedData` uploads the world's again and rebuilds the world's VSM from the view `CopyShadowLightData` last read (`VolumetricShadows::RestoreWorld`). Without it, the low sun's specular glinted on trees through a city gate that the other side's cliffs shade. |
| `SeamlessPortal_SetPortalCamera(float near, float far)` | The near and far distance of the camera the next portal passes draw with (`State::portalDepthRange`); `BeginPortalSharedData` puts them in `SharedData::CameraData`, which turns depth back into distance (`GetScreenDepth`). The world camera's were left there while `CameraViewProj` was the portal camera's, whose near plane stands at a city gate's far gate: VSM's cascade choice (`GetVSMShadow2D`) saw every pixel at a fraction of its distance, and the shadows through Whiterun's gate changed as the player walked up to it. |
| `SeamlessPortal_SetPortalWorldspace(TESWorldSpace*)` | The outdoor worldspace the portal pass draws (behind a city gate), kept until changed; `nullptr` = none (`TerrainShadows::portalWorldspace`). Terrain Shadows loads and updates its heightmap's shadows when the player's worldspace has no heightmap of its own (a city's), and the portal pass's feature data describes it (`GetCommonBufferData` while `portalSharedDataActive`). The low sun behind Solitude's gate was shaded outside by the mountains to the west, not in the gate. |
| `Backend::SetMergedDoor(room, float[12])` | Render-merge, one of up to four rooms merged at once: doorway centre, normal, horizontal axis, half width, half height (world coordinates), and 1 when the camera is in the merged space (room 0 only: `SeamlessDoor::cameraInside`, uploaded as `SeamlessParams.z`); or `nullptr` for "nothing merged behind this door". Room 0 is the one the player can walk into; 1..3 are only seen from the street. |
| `Backend::SetPortalClip(float[4])` | Portal pass: the far door's plane in world coordinates (unit normal pointing away from the portal camera, offset), stored in `State::portalClip` and copied into `SharedData::SeamlessPortalClip` by `BeginPortalSharedData`; `nullptr` = none. Pixels with `dot(P, n) < offset` are discarded in a portal pass. |
| `Backend::SetMergedLighting(room, float[19])` | Render-merge: a merged room's own directional light (3 colour, 3 direction towards the light), directional ambient (3x4 rows), world space, and a scale for the space's lights and ambient (`SeamlessRemoteDirDirection[room].w`, applied in `Lighting.hlsl` as `seamlessLightScale`); `nullptr` = lit like the world. |
| `SeamlessPortal_SetInteriorSun(bool)` | The street merged into an interior: Interior Sun's sun light and shadows on (`InteriorSun::seamlessSun`), as for an interior flagged for them; also sets `SeamlessParams.w` so `Lighting.hlsl` applies the sun's shadows to the merged street only. SeamlessSkyrim points the engine's sun shadow light (`ShadowSceneNode::sunShadowDirLight`) at the outdoor sun meanwhile by giving it a directional light of its own (`AimSunShadow` in `PortalManager.cpp`). |
| `Backend::SetGatePassage(depth)` | Room 0's doorway is a city gate, the other worldspace drawn by the portal pass up to `depth` beyond it (SeamlessSkyrim: the far gate's distance plus the portal's cells); 0: not a gate (`State::seamlessGatePassage`, uploaded as `SeamlessParams.y`). `SeamlessDoorClips` then masks the world's shapes through room 0's doorway only up to that depth, and the portal pass (`BeginPortalSharedData`) leaves room 0 out. Through Solitude's gate the city's side of the gatehouse, a brick wall, stood where the sky was. |
| `Backend::SetMergedFog(room, float[10])` | A merged space's own fog (near, far, power, most it covers, near colour, far colour): the street merged into an interior gets the weather's, a room its cell's own (most it covers 0 for an interior without fog); `nullptr` = fogged like the world. Uploaded as `SeamlessRemoteFogParam/Near/Far(room)`. Applied in `Lighting.hlsl` and `Effect.hlsl` to shapes flagged `SeamlessShapeRemote` by their room (forward), and in `ISSAOComposite.hlsl` (the deferred fog, `SeamlessPixelFog`) to pixels by the room `SeamlessSeenRoom` puts them in. Without it the interior's fog turned the distant mountains black. |
| `Backend::SetFrontFog(float[10])` | Rooms merged in, seen through their doorways: the fog of the camera's space (as `SetMergedFog`: the street's, or the interior's) for the air between the camera and their doorways, uploaded as `SeamlessFrontFogParam/Near/Far`; `nullptr` = none. `SharedData::SeamlessRoomFog` fogs a room's pixel with the room's fog beyond the doorway and this in front of it, combined (`Lighting.hlsl` forward, `ISSAOComposite.hlsl`); not the street merged into an interior, fogged as outdoors all the way, nor the world past a city gate's passage (`SetGatePassage`), fogged as the frame. Off in the portal pass. |
| `Backend::SetMergedDaylight(room, float[3])` | The light of the player's space coming in through a merged space's doorway, as the opening's radiance (rgb), `SeamlessRoomDaylight[room]`: the street's into a room merged into it, a room's into another; `nullptr` = none. `Lighting.hlsl` adds it to the ambient of the merged space's shapes times the doorway's form factor from the pixel (`SharedData::SeamlessDoorwayView`, unoccluded), after IBL (which puts the sky's in place of the ambient). 0 in the portal pass. |
| `Backend::SetHostDaylight(room, float[3])` | A space merged behind a door (a room, or the street merged into an interior): its light coming out through its doorway into the player's space, as the opening's radiance (rgb), `SharedData::SeamlessHostDaylight(room)`; `nullptr` = none. `Lighting.hlsl` adds to the ambient of every shape not merged (not `SeamlessShapeRemote`) the rooms' radiances averaged by their doorways' form factors, times the factors' sum, as `SeamlessRoomDaylight` for a merged room. 0 in the portal pass. |
| `SeamlessPortal_SettleSkylighting()` | The player walked out of a doorway: for the next 16 probe updates, Skylighting takes each probe at full confidence from its first sample (`SkylightingSettings.SeamlessSettle`, `UpdateProbesCS.hlsl`; on Open Shaders 2.29.0 for 32 updates, averaged onto the open sky counted as two samples: a sample is one random direction for a quarter of the grid, and a blocked first one alone turned that quarter's shade black for ~9 frames), stored as confident so the usual accumulation carries on. Its probes are kept by position, the player jumps from the interior's coordinates to the street's, and the usual fade-in (a loading screen hides it) lit the street under roofs and porches as if open to the sky for a second or two. |
| `SeamlessPortal_CameraCut()` | The player was carried through a doorway this frame (SeamlessSkyrim's arrival frame). FSR frame generation starts afresh at this frame's present (`FidelityFX::seamlessCameraCut`: `needsReset` and the frame ID skipped, as the fork's HDR change does), so no frame is made between the last one before the crossing and the first one after. That frame was a smear of the two pictures, seen from neither place: the door pair turns the view (Belethor's: west to south), and frame generation's own flow between the pictures doesn't follow, even with the motion vectors zeroed for the frame. |
| `SeamlessPortal_GateCrossed()` | Open Shaders 2.29.0 and 2.1.5 or later (there without `DrainSessionReset`). In place of `SpaceChanged`, through a gate whose other side was merged and stays: only `ShadowCasterManager::DrainSessionReset` and IBL's hold and fade (`seamlessSpaceChanged`; here also from outdoors to outdoors). The sky and the surroundings are the same; with the environment thrown away, shade was ~40% darker for 6-8 frames. IBL's sky term does differ: it comes from the reflections cubemap, which shows the worldspace's own distant land (Markarth's all in shade, Tamriel's round its gate sunlit: the city's shade a third darker inside, as in the unmodded game), and without the fade it changed over the six frames that draw the faces. Here and in `SpaceChanged` the engine's reflections cubemap keeps its picture until the faces are drawn anew (`WaterReflectionCubemapFix::seamlessKeep`): Open Shaders clears it when the worldspace changes, and a gate's metal leaf, which mirrors the sky, was black for those six frames. |
| `SeamlessPortal_SpaceChanged()` | The player was carried into another space without a loading screen (called after the teleport, before the first frame there). What a loading screen's close resets is reset: Dynamic Cubemaps' capture (`resetCapture`, and at once `capturesSinceReset` and the capture under way, `nextTask`, as on a jump in game time: `IBL::Prepass` runs before the capture that resets the count, and with the indoor count it let go of the hold in its first frame; on the first walk out of a session the street then had no ambient at all for ~10 frames, IBL drawn from a reflections cubemap never drawn outdoors), IBL's reflection radiance faces, on 2.1.5 (no longer on 2.2.2) the kept sun cascades. Walking out of an interior, IBL keeps the light the street had through the doorway (`IBL::seamlessHold`: `outdoorIBLTexture`, or IBL off after loading a game indoors, when there is none) until the environment cubemap has been captured outdoors twice (`DynamicCubemaps::capturesSinceReset`) and the reflections' six faces once, at most 60 frames, and doesn't copy into `outdoorIBLTexture` meanwhile. Community Shaders 2.0 and Bottled Shaders have no reflection radiance capture: only the environment cubemap is waited for. Community Shaders 1.9.1 keeps no `outdoorIBLTexture` (IBL's own textures still hold the last outdoor IBL on walking out): `Prepass` only binds them meanwhile. It has no radiance capture either: it waits for the engine's reflections cubemap to have drawn its six faces (`IBL::seamlessReflectionFaces`, from the `BSCubeMapCamera::RenderCubemap` hook), at most 300 frames. The engine starts them 13 to over 60 frames after the walk out, and IBL worked out before that had no sky term: the street under the porches black (Azurite's `DALCMode` 0). On 1.9.1, from outdoors to outdoors (a city's gate) the capture is kept (`DynamicCubemaps::capturedInterior`): reset, it held only the street ahead, and the city got darker over the next frames than it was through the gate. Both cubemaps held the interior for the first frames outdoors: the street and the weapon in the player's hand dark for ~5 frames, then blue. |
| `bool SeamlessPortal_FirstFrameRight()` | Open Shaders 2.29.0 only: the first frame drawn in a new space is lit as the next ones ("The first frame" below), and SeamlessSkyrim doesn't show the one before the crossing in its place. False with Physical Sky on, whose first frame hasn't been looked at. |
| `bool SeamlessPortal_OutdoorSunDirection(float hour, const float[3] vanillaSunPosition, float[3] towardSun)` | The street merged into an interior: the direction toward the sun outdoors at `hour`, as Sky Sync turns it (`SkySync::OutdoorSunDirection`, which repeats `Update`'s windows, the alternate sun path and `ShadowFader`'s elevation clamp without the dusk heading lock). Indoors the sky updates no sun, so SeamlessSkyrim computes vanilla's sun position itself and asks this for the light outdoors would have (`OutdoorSunDirection` in `PortalRender.cpp`). False when Sky Sync is off or doesn't place the sun (night); SeamlessSkyrim then uses vanilla's light direction, which by day is about 13 degrees flatter than Sky Sync's. |
| `bool SeamlessPortal_StreetSunlight(float altitude, float[3] sunlight)` | The street merged into an interior: the weather's sunlight in `sunlight` turned into what Sky Sync gives the street outdoors (`SkySync::SeamlessStreetSunlight`: the moon's night colour under the horizon, the horizon dim, the caster fade; no lightning). On 2.0 and Bottled Shaders, with Physical Sky's colours (`workingLightColors`), theirs as `ApplyLightColor` blends them, turned into the game's as `SeamlessPortal_GameLightColor` does; on 1.9.1 only the dim. `altitude`: the street's height above its water at the door, for Open Shaders' horizon dip (unused elsewhere). Sky Sync keeps running indoors while Interior Sun's `seamlessSun` is on (`seamlessStreet`), updating its fades without touching the sky, the sun or the room's light. Without it the street seen from a room at 19:30 had the weather's sunset orange (0.91, 0.47, 0.22) while outside the moon's (0.04, 0.04, 0.07) lit it. False when Sky Sync is off: the weather's colour stays. |
| `bool SeamlessPortal_StreetSunlightScaled(float altitude, float sunlightScale, float[3] sunlight)` | Not on 1.9.1. Taken by SeamlessSkyrim in place of the one above (which stays for an older plugin): `sunlightScale` is what the plugin multiplies the result by, the street's image space's. Physical Sky's colour is turned into the game's by dividing by it, and by Linear Lighting's pi for a legacy directional colour where the frame's has it (an interior, Physical Sky not forced there). Divided by the frame's image space's instead, the interior's, the street behind a doorway of a room of Helios (sunlight scale 0.0001) was 10000 times too bright, and the room's light through the doorway, measured off it, ran away to white. |

SeamlessSkyrim in turn exports functions the fork calls (if present):
`SeamlessPortal_ShapeTag(BSRenderPass*)` (above),
`SeamlessPortal_LightVisibility(BSGeometry*, NiLight*)`,
`bool SeamlessPortal_MergedRoomDoor(int room, float[12])` (a merged room's doorway, for Light
Limit Fix's choice of its lights; false: nothing merged there) and
`ShadowSceneNode* SeamlessPortal_MergedRoomScene(int room)` (the light
scene that room's lights are in: rooms merged at once stand in the same place in their own
coordinates and each has its own scene, while only one can be registered in `State` slot 3).
Open Shaders 2.29.0 also asks `bool SeamlessPortal_MergedGrass(const BSGeometry*)` (the pointer is only
compared: the shape may be gone) and `bool SeamlessPortal_CityGrass()` (about the shape the calling
thread is making). All ask `BSLight* SeamlessPortal_PlayerLight(int room, int index, float* brightness)`
(the lights the player carries, null after the last; `brightness` undoes the room's light scale, which
the shaders put on all its lights).

Changes by file:

- `src/Features/LightLimitFix.cpp/.h`
  - `SetupPortalStrictLights`: passes drawn with the light scene in `BSShaderManager::State` slot 3
    (the portal's) get their strict lights from that scene, nearest first; each light is
    converted (inverse-square lights) *before* its reach is tested, once per scene per frame
    (per shape, that took a third of the main thread with Understone Keep merged). For a merged
    room, lights whose reach doesn't touch the space seen through its doorway are left out for
    the frame. Shadow-casting lights are
    scaled by `SeamlessPortal_LightVisibility` and lose the shadow flag (no shadow maps there).
    Called from `BSLightingShader_SetupGeometry_After`. Also for shapes of a room merged into the
    world (main pass, the shape's tag): their lights stay
    in the plugin's slot-3 scene instead of the world's, so they don't light the street or take
    the town's shadow slots; positions use the main pass's cached eye position. Which merged room a
    shape is in is read from the room bits `UpdateLightingShaderPermutation` set for the same pass
    just before (`ExtraShaderDescriptors::SeamlessRoom`), and its lights come from the scene
    `SeamlessPortal_MergedRoomScene` names (slot 3 if the plugin doesn't export it).
  - A merged room's lights include the player's torch or light spell (`SeamlessPortal_PlayerLight`),
    converted as `UpdateLights` does for the player's own side: the colour override differs by base
    (Open Shaders `ApplyPointLightColorOverrides` and the placed light setting, the others
    `effects11`). In C++ only, no shader change. Not in Open Shaders 2.23.
  - The lights read are held for the frame (`seamlessHeldLights`) and let go in `Reset`, at its end.
    Let go at the next frame's first use, after its cull, they were destroyed while still in the
    passes built: a crash walking out of a house (ENGINE.md, Light scenes).
- `src/State.cpp/.h`
  - `lastSharedData`, `portalSharedDataActive`, `lastFeatureDataInWorld`,
    `BeginPortalSharedData` / `EndPortalSharedData`; `UpdateSharedData` keeps a copy of what it
    uploads and doesn't upload while a portal pass is active; ambient SH code factored into
    `SetAmbientSH`.
  - `ExtraShaderDescriptors::SeamlessTag`: `UpdateLightingShaderPermutation` puts the plugin's tag
    for the shape there. The utility, effect, water and particle shaders' permutations are set the
    same way from `SetupGeometry` hooks in `src/Hooks.cpp`
    (`WaterExtensions::BSWaterShader_SetupGeometry`: water had no hook, and drew with whatever the
    last lighting pass had set).
  - `seamlessData[2]` and `SharedDataCB::SeamlessData` (see "What the shaders read").
- `src/Utils/Game.cpp/.h`: `SetInteriorOverride`; `IsInterior()` honours it (features that switch
  on interior/exterior follow the space being drawn).
- `src/Features/IBL.cpp/.h`: a portal pass draws an outdoor space with the sky's IBL, none for a
  room nor while `computedOutdoors` is false (`GetCommonBufferData`), and with `UseStaticIBL` off:
  the shaders take the static menu IBL outside the world pass, and a portal pass is outside it.
  Without IBL Whiterun seen through its gate was lit by the plain ambient, paler and flatter than
  the city walked into. `computedOutdoors` (set at the end of `Prepass`) and
  `BindForPortal(bool outdoors)`, which binds the IBL textures to PS slots 76/77 (the last outdoor
  sky: the prepass doesn't run indoors, so they keep it) or unbinds them. `State::BeginPortalSharedData`
  calls it with the portal's kind, `EndPortalSharedData` with the world's (`!Util::IsInterior()`).
  Without this the street seen through a doorway from indoors was lit without IBL and didn't match the street.
  The street merged into an interior (Interior Sun on for it, `SeamlessPortal_SetInteriorSun`) gets
  the sky's IBL too: `SeamlessStreetIBL()` (IBL on in its settings, `computedOutdoors`, not in a
  loading screen or the map) binds the textures although IBL is off for the interior (in `Prepass`,
  which runs every frame and otherwise returns early indoors; `ReflectionsPrepass` runs only when a
  reflection cubemap is drawn, and `EndPortalSharedData`), and `State` sends `SeamlessParams.w` 2 for it. `Prepass` fills the sky's SH only
  outdoors (its sky term is 0 indoors anyway), so with IBL on in interiors the texture still holds
  the last outdoor sky. Without it the street seen from inside was darker and less blue than
  outside (with `DALCMode` 2 outdoors IBL adds the sky's light to the ambient), and changed in one
  frame on walking out.
- `src/Features/IBL.cpp/.h`, `DiffuseIBLCS.hlsl`, `DeferredCompositeCS.hlsl`: when the hold
  ends the light fades from the held IBL to the new one over 2 s (`seamlessFade`); it changed in
  one frame. `BeginSeamlessFade` copies the held SH, or without one (loaded indoors) makes it from the
  weather's ambient. The IBL textures are 4 texels wide: texel 3 of the held ones carries the weight, of
  the environment's the share still lit without IBL, by which the composite fades the specular. The
  textures hold mirrored SH (sampled along `-rayDir`), so the ambient's L1 band goes in negated.
  On 2.0, Bottled Shaders and Open Shaders the hold is the same blend at full weight
  (`BeginSeamlessHold` copies `outdoorIBLTexture`'s rows into the held textures), and `DiffuseIBLCS`
  makes the SH of the ambient itself. The share lit without IBL is in the last texel of both results
  and read from the sky's, the only one worked out in every `DALCMode`: texel 4 on 2.0 and Bottled
  Shaders (3 is the ratio), texel 3 on Open Shaders.
- `src/Features/DynamicCubemaps.cpp/.h`, `src/Deferred.cpp` (1.9.1): `reflectionsComputed`. Until
  the reflections variant of the environment cubemap has been worked out to its last mip once, the
  deferred composite (t7) and the BC6H binding (slot 30) take the environment cubemap. Its first
  capture comes on the first walk outdoors of a session, its mips filled a few a frame, and the
  composite's specular without IBL is divided by the last mip's luminance (none yet, so a
  thousandfold): the street was white for a frame.
- `src/Deferred.cpp/.h`: `PrecompileComposites` compiles both deferred composite compute shaders
  on a background thread (they were compiled on first use: a ~150 ms stall when walking through a
  door without a loading screen); `compositeLock` guards the two getters. Started from
  `Deferred::SetupResources` (it used to start only with the first portal pass, which the merged
  street no longer uses, so the first walk out still compiled the outdoor one).
- Other helper shaders compiled on first use (`Util::CompileShader`, no disk cache) whose first use
  is the first outdoor frame after loading indoors, a 100-300 ms frame mid-walk without a loading
  screen (main thread sampled):
  - `src/Features/GrassOptimizations.cpp`, `GrassOptimizations/HiZPyramid.cpp/.h`: the culling
    shader and the Hi-Z shaders (`HiZPyramid::CompileShaders`, split out of `Build`) are compiled in
    `SetupResources`.
  - `src/Features/GrassCollision.cpp`: `GetCollisionUpdateCS` in `SetupResources`.
  - `src/Features/ScreenSpaceShadows.cpp/.h`: `PrecompileRaymarch`, from `Prepass` while the
    shadows aren't drawn (indoors), compiles the raymarch shader on a background thread
    (`raymarchLock` guards the getter and `ClearShaderCache`). Not at startup: its sample count
    follows the dynamic resolution, which an upscaler sets only once in game; compiled at startup
    it was compiled again on the first outdoor frame.
- `src/Deferred.cpp/.h`: `UploadShadowLight(light)`, the t98 upload of `CopyShadowLightData` for
  any shadow light. `src/Features/VolumetricShadows.cpp/.h`: `Build(shadowMaps, volumetricShadowMaps)`
  and `RestoreWorld()`, `CopyShadowLightData`'s VSM build for given arrays (see
  `SeamlessPortal_SetPortalShadows`).
- `src/Features/TerrainShadows.cpp/.h`: `portalWorldspace`, `IsHeightMapReady(worldspace)` (see
  `SeamlessPortal_SetPortalWorldspace`).
- `src/Features/SkySync.cpp/.h`: `OutdoorSunDirection`, Sky Sync's sun direction for a given hour
  without a sky in exterior mode.
- `src/Features/SkySync.cpp/.h`: `SeamlessStreetSunlight` and the `seamlessStreet` mode of `Update`
  (see `SeamlessPortal_StreetSunlight`).
- `src/XSEPlugin.cpp`: the exports.
- `src/ShaderCache.cpp` (1.9.1 and 2.0 only): `ShaderSourcesDigest`, a hash of every `.hlsl` and
  `.hlsli` under `Data/Shaders`, kept in `ShaderCache\Info.ini` (`[SeamlessSkyrim] ShaderSources`);
  `ValidateDiskCache` drops the cache when it differs. Upstream keeps a compiled shader while its
  own `.hlsl` is older than it: a changed include went unnoticed, and so did a release's files,
  which unpack with the time they were last edited, not installed. After an update the shaders
  then read SeamlessSkyrim's data by the old layout. 1.9.1 then compiles everything again; 2.0
  keeps its content store (keyed by the preprocessed source), so only what changed compiles.
  Bottled Shaders (`ShaderDDC`) and Open Shaders (a per-shader digest of its source and includes)
  key the cache by content already: not changed there.
- `src/Features/InteriorSun.cpp/.h`: `seamlessSun` (see `SeamlessPortal_SetInteriorSun`).
  While it is on nothing is made two-sided in the shadow maps: that is for an interior lit by the
  sun, and here the sun is the street's alone. Two-sided, the walls of the houses around the room
  shut out the room's own lights. And a
  New Game crash fix unrelated to portals: with neither an interior cell nor a worldspace, the
  hook answers "no sun".
- `src/Features/GrassOptimizations/GrassBucketStore.cpp`: a destroyed grass shape's pending
  capture is dropped. Applied later it read the freed texture (crash in `DetectComplexGrass`):
  with a street kept loaded while the player is indoors, grass is captured and destroyed with no
  grass frame in between.
- `src/TruePBR.cpp`, `src/TruePBR/BSLightingShaderMaterialPBR*.cpp/.h`: the two tables of PBR
  materials (`All`) are locked (`AllMutex`). Upstream's fix #3137 from after 1.9.1, written out by
  hand (it doesn't apply); the 2.0 bases have it. Unlocked, loader threads and the main thread
  corrupt the tables, and cells attached while the game renders make that likelier.

## Shaders

- `Common/Permutation.hlsli`: `ExtraFlags::SeamlessShift`. The `discard` in `Lighting.hlsl` and
  `Utility.hlsl` is skipped for the player's shapes and the doorway's own door's leaves
  (`SeamlessShapeUnmasked`): the player walking through a doorway is drawn whole instead of being
  cut at the door plane, and so is the door swung across it.
- Room 0's door leaves (`SeamlessLeafCenter`/`Axis`, `SeamlessOnDoorLeaf`): the composites
  (`SeamlessPixelSpace`: `SeamlessStreetPixel`, `SeamlessOwnAmbientPixel`, `SeamlessPixelFog`)
  take a point in a leaf's box for the player's space. They tell spaces apart by position only,
  and gave a leaf beyond the door plane the street's ambient (Screen Space GI's deferred
  composite) and fog, in rectangles that moved with the swing. Not the mask: a box isn't a door,
  and inside it the floor at a leaf's foot was cut away (Arcanaeum's door, a hole onto nothing).
- `Common/SharedData.hlsli`: `SeamlessData` at the end of the cbuffer and the include. In
  `Common/Seamless.hlsli`:
  `SeamlessSeenRoom(position)` and `SeamlessDoorClips(position, mergedSpace, room = 0)`: the
  per-pixel rule that masks the spaces drawn in one pass against each other: a line of sight
  passes into a room at the first doorway it goes through (from the camera's side, to a point
  beyond the door plane), and a pixel is drawn only if it belongs to the space its line of sight
  has reached. Which space the camera is in comes from
  `SeamlessParams().z`, not from the camera's side of the door plane: behind the plane is also the
  ground beside the house, where the camera is still outdoors (the world was masked away there and
  the room drawn in its place). With the camera in room 0 only its own doorway counts, so the other
  rooms aren't seen at all. `SeamlessSeenRoom` returns the room a pixel is in (-1 the camera's own
  space). Also `SeamlessDoorPassed`, `SeamlessRoomFog`, `SeamlessDoorwayView`,
  `SeamlessPixelPosition`, `SeamlessPortalClips` (see the table above).
  The street merged into an interior is room 0 while `SeamlessParams().w` is set; rooms can be merged
  beside it, so what is the street's (the sun's shadows, the sky's IBL, its fog) goes by room:
  `SeamlessStreetShape(remote, room)` for a shape, `SeamlessStreetPixel(position)` for the
  composites' pixels, and `SeamlessOwnAmbientShape` / `SeamlessOwnAmbientPixel` (Bottled Shaders'
  ambient replacement: every merged space but the street with IBL).
  What a shader calls: `SeamlessMasks` (the `discard` test of `Lighting.hlsl`, `Utility.hlsl` and
  `Effect.hlsl`),
  `SeamlessDoorwayLight` (the daylight through a doorway, added to the ambient) and
  `SeamlessRemoteFog` (`Lighting.hlsl`, `Effect.hlsl`). They return the game's colours: the call
  site wraps them as its base wraps its own (`Color::Ambient`, `Color::Fog`, `Color::FogAlpha`).
- Changing `Seamless.hlsli` is changing an include: every shader that reads it (Lighting, Utility,
  Effect, Water, Particle, ISSAOComposite, DeferredCompositeCS) must be recompiled.
- `Lighting.hlsl`: first statements of the pixel shader `main`: `seamlessRoom` from the room bits,
  then `discard` when `SeamlessDoorClips(position, SeamlessShapeRemote,
  seamlessRoom)`; the merged lighting further down reads the arrays at `seamlessRoom`.
  Right after it `seamlessRemote` / `seamlessDirLightDirection` are defined, and every later use
  of the per-geometry `DirLightDirection` in `main` is the latter, by `#define DirLightDirection
  seamlessDirLightDirection`: no use site is patched, and a base's own features (Skin's shadows on
  Bottled Shaders) follow without a change. For a merged shape
  with own lighting: `dirLightColor` from `SeamlessRemoteDirColor`, no world shadow
  (`GetWorldShadow`), `dirDetailedShadow = dirSoftShadow = 1` before the directional light is
  evaluated (not for the street merged into an interior, `SeamlessStreetShape`: it keeps the sun's shadows),
  `directionalAmbientColor` from `SeamlessRemoteAmbientFor`, `skylightingDiffuse = 1`. Then the
  street's light through the doorway is added to it (`SeamlessRoomDaylight`, see `Backend::SetMergedDaylight`); for a shape not merged,
  each merged room's light through its doorway (`SeamlessHostDaylight`, see `Backend::SetHostDaylight`).
  For a merged shape (`SeamlessShapeRemote`) the world's clustered lights are skipped in the
  LLF light loop: its strict lights (the room's own) light it alone.
  Also for a merged shape: the IBL diffuse replacement of the ambient is skipped (it lit the room
  with the outdoor sky), except for the street merged into an interior (`SeamlessStreetShape`) with
  `SharedData::SeamlessStreetIBL()` (`SeamlessParams.w` 2), which gets
  `ImageBasedLighting::GetStreetDiffuseIBL` (`features/IBL/Shaders/IBL/IBL.hlsli`: as
  `GetDiffuseIBL`, but the sky term not zeroed indoors and the env ratio taken against the street's
  ambient); lights and ambient are multiplied by `seamlessLightScale`, and
  `psout.Reflectance` is scaled by `0.5 * seamlessLightScale` (outdoor cubemap reflections).
- `DeferredCompositeCS.hlsl` (with Screen Space GI it takes the ambient's colour again, its
  brightness from the lighting pass): for a pixel of the street merged into an interior
  (`SeamlessStreetPixel(position)`) the colour comes from the street's
  ambient (`SeamlessRemoteAmbientFor`, room 0) and, with `SeamlessStreetIBL()`, from
  `GetStreetDiffuseIBL`; it was the interior's, which tinted the street with the room's ambient.
- Both passes take the masked pixel's position from `SharedData::SeamlessPixelPosition(SV_Position)`
  in the main view (the lighting pass falls back to its interpolated position in reflections and
  cubemaps): with different sources the doorway's edge z-fights.
- Portal clip: `SharedData::SeamlessPortalClip()` and `SharedData::SeamlessPortalClips(position)`;
  `Lighting.hlsl` and `Utility.hlsl` discard when it says so, using the same position as the door
  mask (SV_Position-derived in the main and portal views). Needed because the plugin's near-plane
  push only clipped correctly when looking straight through a doorway: from close by at an angle,
  the back of the far building's doorway (a closed door) showed in the portal.
- `Utility.hlsl` (depth prepass and friends): the same `discard` in the pixel shader, so masked
  shapes don't leave depth behind. Not into shadow maps: `SeamlessShapeLightView`, which the plugin's tag carries when the depth target is a shadow map's
  (`kSHADOWMAPS`, `kSHADOWMAPS_ESRAM`, `kVOLUMETRIC_LIGHTING_SHADOWMAPS_ESRAM`,
  `kPRECIPITATION_OCCLUSION_MAP`). Not by the technique: the engine draws most statics' main-view
  depth with `RenderShadowmap` (0xC000) too, and those kept their depth through a doorway. The
  position is rebuilt from `SV_Position` with `CameraViewProjInverse`; **do not add vertex shader outputs here**: it shifts
  the vertex shader's rounding, the lighting pass (depth test EQUAL) z-fights with the prepass
  and the ground turns white and scribbled.
- `Utility.hlsl` vertex shader: the paraboloid shadow-map projection (`RENDER_SHADOWMAP_PB`) is
  tested before `LOD_LANDSCAPE`. Distant land drawn inside an interior gets into a point light's
  paraboloid shadow map; in the original order that permutation left `positionCSPerspective`
  undeclared and failed to compile.
- `Lighting.hlsl`: the world shadow (`ShadowSampling::GetWorldShadow`: terrain and cloud shadows)
  also in a portal pass, not only in the world and reflections.
- `Lighting.hlsl`: the Volumetric Shadows lookup (`ShadowSampling::GetLightingShadow`) also in a
  portal pass (`SeamlessPortalClip` set), not only in the world; it has directional shadows only
  with `SeamlessPortal_SetPortalShadows`. Forward, without the engine's shadow mask, its detailed
  value becomes `dirDetailedShadow`, which scales the sun's diffuse and specular.
- `Lighting.hlsl`: with `SeamlessParams.w` set (sun shadows on for the merged street), shapes that
  aren't the merged street get `dirSoftShadow = dirDetailedShadow = 1`: the interior keeps its
  unshadowed directional light.
- `Effect.hlsl`: effects of the street merged into an interior (`SeamlessShapeRemote`) are fogged with the merged fog (`SeamlessRemoteFog*`), as in `Lighting.hlsl`.
  The interior's fog turned the mist banks in front of the distant mountains black.
- `Effect.hlsl` pixel shader, first statement of `main`: the same `discard` (`SeamlessMasks`), by the
  shape's own `WorldPosition` (effects have no depth prepass to agree with). The light beams of the
  Temple of Kynareth, bigger inside than its house, stood in the street on its walls and in the sky.
- `Water.hlsl` pixel shader: the same `discard` (`SeamlessDoorClips`, the water's space from its
  permutation), by the water's own position (`WPosition`, the stencil variant's `WorldPosition`):
  the vertex shader pushes the water's depth (`heightMult`, `HorizonFix`), so the one rebuilt
  from `SV_Position` isn't where the water is. The street's canal, a plane running under the
  houses, showed in the Ratway's doorway over the steps down behind it. SeamlessSkyrim places
  water in room 0 while the street is merged into an interior (the water then is the street's).
- `Particle.hlsl` pixel shader, precipitation (`ENVCUBE`) only: the same `discard`
  (`SeamlessDoorClips`, by `SeamlessPixelPosition`), its space from its permutation, which the
  particle shader's `SetupGeometry` hook in `src/Hooks.cpp` now sets
  (`UpdateLightingShaderPermutation`). SeamlessSkyrim places the weather's rain and snow in room 0
  while the street is merged into an interior: they fall only beyond the doorway. Seen from the
  street they are the world's and don't fall in the merged rooms. Through a city gate (room 0
  with `SeamlessParams.y`) they aren't masked: SeamlessSkyrim draws them into the gate's picture
  too, and where the picture has no far side the world's sky, rain included, shows through. Rain
  in room 0 with lighting is lit by `SeamlessRemoteDirColor` and `SeamlessRemoteAmbientFor`, without IBL and the clustered
  lights (the interior's): lit as the interior it was dark.

Not masked in a merge: what the particle shader draws other than rain and snow, distant trees, sky.
Grass in an interior is the street's (`SeamlessStreetGrass`, all four forks): masked, also in its
depth passes (unmasked there it cut holes into the room), and lit by the street's sun and ambient.
`Utility.hlsl`'s shadow mask: with the street merged into an interior what lies beyond the shadow
distance is lit, as outdoors, not dark, as in an interior.
