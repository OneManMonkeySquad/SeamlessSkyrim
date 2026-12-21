# Memory that grows with every walk through a door

Memory still grows with every walk through a door: 38 MB a round of the Bannered Mare in and out, 29
MB with portals off and loading screens (Helios, Community Shaders 1.9.1, FasterTextures; private
bytes, 2026-12-04). By `gpu_live`, ~20 MB a round is textures: FasterTextures makes 10-30 on its own
thread that stay (a cache or its leak, not looked into), the rest are in use by spaces kept. What
the other ~10-20 MB is, and the ~10 MB more with portals, is not found
