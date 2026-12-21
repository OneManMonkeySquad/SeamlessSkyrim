# Users put back into the space left by an NPC

Two users' reports (0.12.2): walking through a door together with an NPC, the player is pushed back
into the space left, other mods crashing on the quick trips; and in the Frozen Hearth, an NPC
leaving puts the player back at the door as if just entered. Reproduced only standing within ~25
units of the door: the NPC's bump carried the player out. Fixed there (route
`winterhold-frozen-hearth-npc-out-past-player`). Not reproduced: the same further inside the room
(three NPCs out, the player 180 to 700 units from the door, not moved). Not looked at: the player
set down inside an NPC standing in the doorway (`settleMapped`)
