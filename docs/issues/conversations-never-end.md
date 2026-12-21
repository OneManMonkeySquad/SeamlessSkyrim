# A user's conversations that never end indoors

A user's 0.11.1: conversations indoors never end and their scripts don't run (Keep It Clean,
Immersive Wenches, Winterhold Bathhouse; no bed rented at the Frozen Hearth), fine in an earlier
version. Game version and load order unknown. Not reproduced on AE 1.7.104 with the game's own
topics: Dagur rents a room and opens his shop after loading inside, after walking out and in, and
with the inn only ever attached behind its door (route `winterhold-frozen-hearth-walk-in-talk`). Not
tried: those mods, unvoiced lines, scenes, SE 1.5.97, AE 1.6.1170. Since 0.10.0 a room walked into
isn't attached again by the engine, so scripts got no attach event for its references on walking in:
now sent to Papyrus (`TellScriptsOfArrival`), a guess at the cause, not confirmed by the reporter.
What is and isn't sent at a crossing: EVENTS.md
