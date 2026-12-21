# A user's Dragonsreach doorway showing sky (DynDOLOD)

A user's 0.11.2 (AE 1.7.104, Bottled Shaders patch, ~250 DLLs, an open-city mod): Dragonsreach's
hall seen from the porch shows for ~1.5 s, then the doorway shows sky and a few black pieces,
flickering; walking in, ~1 s of white, then complete. Gone with DynDOLOD disabled (reporter). Looks
like the street's occlusion planes hiding the merged room (MergedCull's ProcessHook exempts it), not
confirmed. Not reproduced with Faster Objects 1.0.3/1.0.4 Hi-Z, SPS 1.0.74 hiding, Bottled Shaders'
HiZ and upscalers, Reverse Z off, eFPS, Project Optimization, Open Cities, SR Exterior Cities,
DynDOLOD regenerated, native rendering. Wanted from the reporter: `DynDOLOD.esp`, load order, a run
without `DynDOLOD.DLL`, whether other doors do it
