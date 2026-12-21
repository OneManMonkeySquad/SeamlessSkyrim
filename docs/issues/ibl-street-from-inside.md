# Image Based Lighting on the street seen from inside

Image Based Lighting (on in the test load order through Azurite's override): after loading a game
indoors the street seen from inside has no outdoor IBL to be lit with, so it is warmer than outside;
walking out it stays so until the hold ends (`SeamlessPortal_SpaceChanged`: ~5 frames on Open
Shaders, 6 to 15 on Community Shaders 1.9.1 at Belethor's, which waits for the engine's reflections
cubemap) and then turns bluer and darker at once, one frame darker still (the exposure a frame
behind). Without a shader change the two can't be blended: with Azurite's `DALCMode` 0 the IBL
ambient doesn't use the weather's at all. Bottled Shaders at dusk: the street through the doorway
bright and bluish (the weather's ambient) until the player has been out once, and dark at the step
out.
