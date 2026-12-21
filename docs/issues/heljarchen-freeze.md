# A user's freeze at Heljarchen Hall

A user's freeze at Heljarchen Hall (`BYOHHouse3Pale`, front door 03016E06), a game loaded inside; AE
1.6.1170, ENB on the native backend, ~2000 mods with GPU SMP Physics NG, Precision (remote stepping
mode 2), Seasons of Skyrim. 0.14.0: the walk out fine (65 ms), then, while the grid's edge cells
were attached one a frame, frame 2 took 128 ms, frame 3 1104 ms, and the log stops. 0.14.2, every
time now: the street merged into the house's view on the way to the door (11:18:55), then nothing,
no crossing. Steps of the street's world before it took 4-29 ms (none over 4 ms in the 0.14.0 log).
Not Multithreaded Physics NG (the user disabled it). Not tried here: in our save the house isn't
built, its outside door has no 3D and nothing crosses. Their dump (0.14.2): no thread holds another;
the main thread, in the main view's draw (`RenderWorld`, under our hooks), drawing the player's UBE
mouth, sleeps in the engine's wait for the GPU to free a buffer of the dynamic-shape ring (ID 77271,
ENGINE.md "Dynamic shapes"), polling with a flush, and the GPU never finishes; the device isn't
removed. So the GPU stopped or waits, without a reset. Their GPU AMD; ENB 505 (proxy d3d11.dll);
SkyrimUpscaler with AMD FSR 3 frame generation on D3D12 (its presenter and interpolation threads
idle, second and third in CPU time after the main thread); ReShade as dxgi.dll. Checked again in
WinDbg: same stack, one critical section locked (by the main thread, nobody waiting), the query a
real D3D11 one reached through ENB's context. Not frame generation: off, it freezes at the same
place (user). The wait also loops forever on a failed `GetData` (js at +0xAC goes to the sleep), so
a removed device (driver reset) looks the same; no removed-device code found stored in the dump's
heap. Asked for: a run with frame generation off, then without ENB; Event Viewer "Display" 4101 at
the freeze; `TdrLevel` in the registry; the save
