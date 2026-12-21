# Freed render passes in the portal pass

Portal pass: the freed render passes came from its accumulators' undrawn lists (water techniques),
now emptied whole (ENGINE.md, Render passes); none met since on the gate, rain, NPC, reload and
walk-out routes. The net stays for other ways a pass could be freed under the pass, not seen: a
shape rebuilt on another thread between the portal's cull and its submit, a pass also in another
accumulator's list (the main view's rain, `DrawMainPrecipitation`), the game's pass queue running
full mid-frame. It tells a freed pass only with Engine Fixes' render pass cache override
(`PassLooksValid`); with the game's own pool a freed pass keeps its shader and is drawn
