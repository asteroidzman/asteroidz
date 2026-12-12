# asteroidz

A wlroots Wayland compositor with its own Vulkan renderer. These terms name what happens to each frame on its way to a monitor.

## Presentation

**Presentation**:
Putting one frame on a monitor, from choosing how to produce it to the display accepting it.
_Avoid_: commit (that is one step of it), render

**Scanout**:
A presentation where a client's buffer goes to the display as-is, without asteroidz drawing anything.
_Avoid_: direct scanout, passthrough

**Composited frame**:
A presentation where asteroidz draws the frame itself from the scene.
_Avoid_: rendered frame, normal frame

**Torn**:
A presentation whose flip does not wait for vblank, so the display may switch buffers mid-refresh.
_Avoid_: async flip, immediate

**Synced**:
A presentation whose flip waits for vblank.
_Avoid_: vsynced, normal

**Synced retry**:
A torn presentation that the display refused, presented again as synced.
_Avoid_: fallback, tear retry
