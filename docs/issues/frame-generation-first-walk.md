# Long frames on the first walk in with frame generation

First walk into a room after loading a save, with Community Shaders' frame generation (its default):
two frames of 100-250 ms (in `present`) as the doorway is reached and two frames after crossing
(Belethor's, every reload; later walks in none). The GPU takes 50-250 ms on the world draw of those
frames with the usual pixels shaded; frame generation's present waits for it. Without frame
generation the frames stay under 60 ms. Not the camera cut, the second shown room, nor the spaces
kept attached; the game held 9.2-9.6 of the card's 10 GB, 370 MB let go on walking in: memory paged
back in is the suspect
