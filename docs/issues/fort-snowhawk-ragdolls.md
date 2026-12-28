# Ragdolls of the people behind a door driven without their world's lock

Crash at SkyrimSE.exe+B87474 (ID 62288+4, under Precision's `hkbRagdollDriver_DriveToPose`), or
`hkpWorld::addConstraint` (ID 61308) looping for good, right after "reading 000563E2 … into memory
behind its door" at Fort Snowhawk. AE 1.7.104 with Precision.

**Cause.** The game has one list of ragdolls to drive, for the actors of every world
(`GraphPhysicsStepListener`, ENGINE.md, Havok). Stepping the player's world drives the fort's
people too, holding only the player's world's lock, while another thread changes the fort's world
under the fort's lock. In all three crash dumps the ragdoll's world was not the stepped one.

**Tried: the graph's own world locked around each call.** Freezes at the same moment (1 of 1; the
same build with the lock left out crashed, 1 of 1). The step holds the fort's lock and waits for
Precision's own, in its drive hook; Precision's actor update holds that one and waits for the
fort's (ID 77845), adding or removing its bodies. A try-lock doesn't help: the step still waits
for Precision with the fort's lock held.

The calls to redirect, read off all four images: driving, in ID 63551 (SE 62848) at +0x95 and
+0xC9 (SE +0xCB), to 63562 (SE 62621); reading back, in 63552 (SE 62829) at +0x6D and +0xBE (SE
+0x7D, +0xDE), to 63563 (SE 62622).

**Next.** Each world's step handles only its own people: the engine's step leaves the others out
and keeps them in a list of ours, which goes back in (ID 63761) before we step their world. Those
steps run at the end of the frame with Precision, when no job is running. To check: the reading
back also makes the pose that is drawn, so people behind a door could be a frame late.
