# How it works

The game loads `d3d8.dll` and asks it for Direct3D 8. XIris answers with its own device, which does the game's drawing on
Direct3D 12 (`src/native`). The game's old vertex and pixel shaders are translated to HLSL (`sm1.cpp`), and its fixed-function
drawing is generated as HLSL.

**The game decides, XIris draws.** The game keeps its simulation, animation, effects and visibility answers. XIris takes over
drawing only where the look or the speed needs it: scenery and characters are drawn from the game's own data by XIris, so
lights can see what the game's camera doesn't. One thing is left out of the light: some zones keep plainer stand-ins of
buildings and statues for far views, which the game never draws together with the detailed pieces they stand for. XIris
finds them from the game's own camera lists, so the light doesn't meet both.

**Two programs.** The game is 32-bit, and ray tracing at this scale and DLSS need 64-bit. So `d3d8.dll` sends each finished world
picture to `xiris-helper.exe`, with its motion, its depth and the scene's models. The helper adds the light, runs DLSS or FSR
and sends the result back in the same frame. Names and the interface are drawn afterwards, at full size. If the helper stops,
the game goes on with the plain picture and the helper is started again.

**Shadow maps.** On a graphics card without ray tracing, the helper still lights the scene from the sun or moon, but finds
what blocks the light in shadow maps instead of with rays: it draws the scene's casters and the characters on screen from
the light into four depth maps ahead of the camera, each wider than the one before (`src/rtworker/look_maps.cpp`). The
same light, soft edges and light shafts follow; only the test for a blocker changes. Global illumination, ambient
occlusion, the ray-traced lamps and path tracing need rays, so they stay off.

**Finding the game's code.** XIris patches a few places in the game. It finds them in the running client by unique code patterns
and checks them before it changes anything. A place that isn't found, or is found twice, is left alone, and the log says which
feature that costs. One of them is a fix to the game itself: a safety check missing from its own code, which could crash a
zone change.

**VR.** `src/native/vr` can draw both eyes of a headset. It is off unless a setting turns it on, which is what XIris
VR, a separate project, does.
