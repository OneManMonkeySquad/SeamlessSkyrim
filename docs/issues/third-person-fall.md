# A user's third-person fall after a crossing

A user's 0.12.2 (Bottled Shaders 2.0.11, which no installer patch is for; ~120 SKSE plugins): in
third person the player falls out of the world after a crossing, as if set down in the wrong place;
first person fine. Not reproduced in third person (Belethor's out and in, the Hall of the Elements'
yard door twice each way) on the fork and with `sBackend=none`. Their third-person mods not in the
test load order: CINEMACAM, True Directional Movement, MISLocomotion, Animation Motion Revolution,
Skyrim Delirium. Wanted: `SeamlessSkyrim.log` of a fall (`render: backend` line, the crossing's
`teleport queued` / `put where walked to` / `arrived in`), which door, a run without those mods.
Their "invisible on touching the doorway" is by design where the pair isn't merged (camera pulled to
the head, body hidden): every door without a matching shader patch
