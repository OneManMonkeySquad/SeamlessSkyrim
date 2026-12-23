# Light that changes at the step through

Light that changes at the step through (Community Shaders 1.9.1, test load order): walking into
Whiterun through its gate the frame gets ~15% darker at once, more in shade than in sun, the sky not
(so not the exposure); the city through the gate is lit brighter than walked into. Not the
environment capture (now kept from outdoors to outdoors) nor the fog (the same both sides). Next to
look at: IBL's sky term, out of the engine's reflections cubemap, which may hold other things in
WhiterunWorld than in Tamriel. Likelier, from reading the shaders (no switch-off test done): the
portal pass has no Skylighting (`inWorld` is false there, so the sky counts as unoccluded), and
shaded walls and distant houses get the whole sky's light. A fix needs sky occlusion for the space
behind the door. Walking out of Belethor's the open door's leaves turn from the room's
warm light to the street's blue (the inner door's leaves give way to the outer's).

Fixed: walking in, the warm light of hearths and lamps went (Dragonsreach, the Bannered Mare). Three
causes, all in ENGINE.md, "Light scenes" and "What casts in which light": lamps coloured by the
weather shone in their bare colour until the player was in; the street's walls and trees cast
shadows in the room's round lamps; the room's lights lost their pairs with its shapes.
