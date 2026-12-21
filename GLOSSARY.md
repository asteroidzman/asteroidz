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

**Frame plan**:
What one output's composited frame is drawn with that belongs to that output: its colour path, its blur cache, and its encode settings. Every frame has one, and it never carries over to another output's frame.
_Avoid_: frame options, lent state

**Coverage**:
What each draw in a composited frame touches, and what it certainly hides below it. Culling by coverage may never change a pixel.
_Avoid_: occlusion (for the rule), visibility (for the draw)

**Frame damage**:
The part of an output a change obliges the next composited frame to redraw. A change just past the output's edge damages the output only through a blur that reaches it, as the output's own pixels that blur can change.
_Avoid_: dirty region, invalidation

**Client content**:
A client's committed pixels as asteroidz holds them for drawing: taken when the client commits, resolved for each composited frame that draws them, and let go once no frame needs them. A frame may draw a previous generation rather than wait for the newest, and then owes a repaint.
_Avoid_: client buffer (the client's object), texture

**Torn**:
A presentation whose flip does not wait for vblank, so the display may switch buffers mid-refresh.
_Avoid_: async flip, immediate

**Synced**:
A presentation whose flip waits for vblank.
_Avoid_: vsynced, normal

**Synced retry**:
A **Synced** presentation attempted after the display refuses a **Torn** flip. A refused **Scanout** test allows another attempt in the same frame. A refused commit requires a fresh frame.
_Avoid_: fallback, tear retry

## Window state

**Placement**:
Whether a window is laid out by the tag's layout (tiled) or positioned by itself (floating). Independent of size mode: un-maximizing or leaving fullscreen returns a window to its placement.
_Avoid_: float state, mode

**Size mode**:
How much of the monitor a window claims: normal, maximized or fullscreen. Exactly one at a time.
_Avoid_: state (too broad)

**Maximized**:
The size mode that fills the monitor's work area, keeping the bar and gaps.
_Avoid_: maximizescreen

**Fullscreen**:
The size mode that fills the whole monitor, with nothing drawn around it.

**Fake fullscreen**:
A window told it is fullscreen while it keeps its placement and normal size. Not a size mode; real fullscreen ends it.

**Overview**:
A grid showing all of a monitor's windows as equal cells. A window's placement and size mode are held for it while the overview is open, and it gets them back when the overview closes, except a tiled sized window when another window on its tag was picked.
_Avoid_: overview state

## Cursor

**Cursor theme replacement**:
A change of cursor theme or size that preserves the selected shape or client-provided cursor and whether the cursor is hidden.

## Monitor configuration

**Monitor rule**:
A set of settings for monitors that match all of its selection criteria. Matching rules apply in configuration order, with each later rule overriding only the settings it specifies.
