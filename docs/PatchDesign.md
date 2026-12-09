<!--
AGMM AUTOMATIC DOCUMENTATION
Source: PatchDesign.cpp
-->

# PatchDesign

## 1. Overview

`PatchDesign` is a 48 HP live block diagram of the current patch. It watches the Rack engine, finds every module that has at least one cable, draws each one as a rounded rectangle with its name inside, and draws an arrow from the module that sends a signal to the module that receives it. Several cables between the same two modules collapse into a single arrow marked `xN`.

The layout is layered — sources on the left or on top, sinks on the right or on the bottom — computed from the cable graph, with feedback cables allowed (they are drawn but do not participate in the layer assignment). Arrows that skip layers route through the gaps between modules; arrows that share a side of a module are spread along it. The result is a stable, readable sketch that updates whenever a cable or module is added, removed or renamed.

The view is fully interactive: drag a module to reposition it, drag the background to pan the whole sketch, wheel to zoom around the pointer. Positions and the view are saved with the patch. The right-click menu offers a PNG export (rendered into an off-screen NanoVG framebuffer), colour presets for background / modules / outline / text / arrows, layout options (direction, arrow shape, text size, line width), and reset commands.

`PatchDesign` has no audio inputs, outputs, parameters or lights. It is a pure observer of the patch and a pure visual widget; the module struct only holds state that must be persisted.

Key features:
- 48 HP live block diagram of the patch, from the engine's cable list
- One rounded rectangle per module that has at least one cable
- One arrow per pair of modules, marked `xN` when N cables run between them
- Layered layout, sources on one side, sinks on the other; feedback edges are drawn but not layered
- Direction selectable: left-to-right (default) or top-to-bottom
- Straight or curved arrows; three text sizes; three line widths
- Colour presets for background, module fill, outline, text and arrows, plus "By brand" (fill) and "Auto" (outline / text) modes
- Per-module drag offsets, per-instance zoom and pan, all saved with the patch
- Wheel zoom around the pointer, background drag to pan, module drag to reposition
- PNG export at 1× / 2× / 4× via NanoVG GL framebuffer (with a fallback label when the build lacks GL headers)
- Detects change via a signature string so the graph is only rebuilt when the patch structure or style actually changes

## Module Screenshot

![PatchDesign VCV Rack Module](images/PatchDesign.png)

## 2. Architecture

### Main Classes

- `PatchDesign` — Rack module class inheriting from `rack::Module`; stores the persisted style and view state
- `agmm::PdPanelBackground` — static art: base panel, display bezel
- `agmm::PdDisplay` — the interactive diagram widget: engine polling, layout, rendering, drag and zoom, PNG export
- `PatchDesignWidget` — `ModuleWidget` that assembles the panel and display, and appends the context menu
- `pg::Graph`, `pg::Node`, `pg::Edge`, `pg::P2` — layout primitives from `PatchGraph.hpp` (graph building, layering, arrow routing, bounds)
- `Style` — struct holding the persisted presentation state
- `Preset` — one named colour preset
- `bgPresets()`, `fillPresets()`, `outlinePresets()`, `textPresets()`, `arrowPresets()` — the colour tables

### Inheritance

- `PatchDesign` inherits from `rack::Module`
- `PdPanelBackground` and `PdDisplay` inherit from `rack::widget::TransparentWidget`
- `PatchDesignWidget` inherits from `rack::app::ModuleWidget`

### Linkage

The module class lives at namespace scope (it is one of the two symbols the file exports, along with `modelPatchDesign`). All UI helpers live in an anonymous namespace so their names cannot clash with other module files in the plugin.

### Constants

| Name | Value | Meaning |
|------|-------|---------|
| `PD_PANEL_W` | `RACK_GRID_WIDTH * 48` = 720 | panel width (48 HP) |
| `PD_PANEL_H` | `RACK_GRID_HEIGHT` = 380 | panel height |
| `PD_DISP_X` / `PD_DISP_Y` | 10 / 32 | display origin |
| `PD_DISP_W` | `PD_PANEL_W - 20` = 700 | display width |
| `PD_DISP_H` | `PD_PANEL_H - 62` = 318 | display height |
| `TEXT_SIZES[3]` | `{11, 14, 18}` | text size options (px) |
| `LINE_WIDTHS[3]` | `{1.0, 1.6, 2.5}` | line width options (px) |
| `PNG_SCALES[3]` | `{1, 2, 4}` | PNG export scale options |
| `MARGIN` | 12 | display margin for fitting |
| `TOP` | 16 | header band height in the display |
| `PD_HAVE_PNG_EXPORT` | build-defined | 1 if `<GL/glew.h>` and `<nanovg_gl_utils.h>` are available |

### State

| Group | Storage |
|-------|---------|
| Style | `bg`, `fill`, `outline`, `text`, `arrow`, `direction`, `curved`, `textSize`, `lineWidth`, `pngScale` |
| View | `zoom`, `panX`, `panY` |
| Per-module | `offsets` (`std::map<int64_t, std::pair<float, float>>`, keyed by module id) |
| Widget-side (not persisted) | `graph`, `cacheKey`, `demoStyle` (browser), `demoZoom`/`demoPanX`/`demoPanY`, `geomDirty`, `minX`/`minY`/`maxX`/`maxY`, `dragging`, `dragNode`, `lastMouse` |

All persistable state lives in the module; the widget holds only derived caches.

## 3. Layout Theory

### Graph collection

Every frame that the display is redrawn, `PdDisplay::refresh` builds a fresh `pg::Graph` from `APP->engine`:

- For each `cableId` in `APP->engine->getCableIds()`, fetch the cable.
- Skip the cable if it has no `outputModule` or `inputModule`, or if they are the same module.
- Register both endpoints as nodes (id → module), keeping the *model name* as the node label and the *plugin slug* as the node brand.
- Add a `Link { out, in }` for the cable.

Then `graph.sortNodes()` (deterministic order by id), and each `Link` becomes `graph.connect(out, in)` — `pg::Graph` merges multiple cables between the same pair into one edge with `count > 1`.

### Layer assignment

The graph is layered from the cable structure: sources (nodes with no incoming non-feedback edges) are assigned to layer 0, and each node is pushed one layer to the right (or downward, in top-to-bottom mode) of every predecessor. Feedback edges are *not* used for layering — they are still drawn, but do not force the source to be to the left of the sink.

`graph.route(lr)` then produces per-edge waypoints and per-side anchor points, so that:

- an arrow that skips layers runs through the gaps between modules,
- arrows that share a side of a module are spread along it,
- curved arrows get two Bezier control points that respect the layer direction, while straight arrows use only the waypoints.

### Fit and transform

The content bounds `[minX, minY, maxX, maxY]` come from `graph.bounds(...)`.

The "fit" scale is

$$
S_{\text{fit}} = \min\!\left(1.5,\ \frac{W - 2M}{b_w},\ \frac{H - \text{TOP} - M}{b_h}\right)
$$

where `W` / `H` are the display size, `M = MARGIN`, `TOP` the header band, and `b_w` / `b_h` the content width and height. The 1.5 cap keeps small patches from being blown up too far.

The centre offset places the sketch centred in the display:

$$
\vec T_{\text{centre}} = \left( \frac{W - b_w S}{2} - \min X \cdot S,\ \text{TOP} + \frac{H - \text{TOP} - M - b_h S}{2} - \min Y \cdot S \right)
$$

The user's zoom and pan then apply on top:

$$
S = S_{\text{fit}} \cdot \text{zoom},\qquad \vec T = \vec T_{\text{centre}} + \vec{\text{pan}}
$$

Sketch coordinates map to display coordinates by `p · S + T`.

### Cache key

Rebuilding the graph every frame would be wasteful (and would reset the user's layout metadata). Instead, the widget builds a signature string:

$$
\text{cacheKey} = \text{graph.signature()} + \texttt{"\#"} + \text{direction} + \texttt{","} + \text{textSize}
$$

`signature()` is a stable hash of the node and edge lists. If the key is unchanged, the widget simply calls `updateGeometry()` (which is a no-op unless `geomDirty` is set) and returns. If the key changed, it rebuilds the graph, measures node sizes with `nvgTextBounds`, runs `graph.layout(...)`, and calls `updateGeometry()`.

## 4. Parameters and Controls

`PatchDesign` has **no parameters, inputs, outputs or lights**. It observes the engine's cable list and renders it.

### Right-click menu

- **Save diagram as PNG...** — opens an OS save dialog, writes the current diagram to a PNG (scale from the "PNG size" option)
- **PNG size** — `1x / 2x / 4x`
- **Colors** submenu — Background (7 presets), Modules (9 presets including "By brand"), Module outline (6 presets including "Auto"), Module text (6 presets including "Auto"), Arrows (7 presets)
- **Layout** submenu — Direction (`Left to right` / `Top to bottom`), Arrow shape (`Straight` / `Curved`), Text size (`Small / Medium / Large`), Line width (`Thin / Normal / Thick`)
- **Reset view (zoom and pan)** — resets `zoom = 1`, `panX = panY = 0`
- **Reset module positions** — clears `offsets`, marks the widget geometry dirty
- **Reset style** — replaces `style` with a default-constructed `Style`
- **"Visit my youtube channel!"** and **"Visit my git repo!"** — from `agmm::addYouTubeLink` and `agmm::addGitLink`

When the build lacks `<GL/glew.h>` or `<nanovg_gl_utils.h>`, the PNG export items are replaced with the label "PNG export unavailable in this build".

### Mouse interaction

- **Left drag on a module** — sets a per-module offset (keyed by module id) in the *sketch* frame; the widget is marked geometry-dirty so arrows re-route
- **Left drag on the background** — pans the whole sketch by adding the delta to `panX` / `panY` in display pixels
- **Wheel over the display** — zooms about the pointer: the sketch point under the pointer is kept fixed

Right-click is deliberately *not* consumed, so the module's context menu still opens.

### Colour presets

| Table | Entries |
|-------|---------|
| Background | Screen, Charcoal, Navy, Forest, White, Cream, Transparent (PNG) |
| Modules | By brand, Slate, Teal, Purple, Orange, Red, Green, White, Black |
| Outline | Auto, Cyan, Warm, White, Black, None |
| Text | Auto, White, Black, Panel text, Cyan, Warm |
| Arrows | Cyan, Warm, White, Black, Green, Violet, Gray |

`"By brand"` derives the fill colour from a hash of the plugin slug; `"Auto"` derives outline and text from the fill colour.

## 5. Inputs and Outputs

None. `PatchDesign` produces no signals. Its only interaction with the engine is reading `APP->engine->getCableIds()` and per-cable `outputModule` / `inputModule` in `collect()`.

## 6. Signal Processing Pipeline

There is no audio thread work. All computation is on the UI thread in `PdDisplay::drawLayer`.

Per frame, `drawLayer`:

1. Paints the display background (or transparent for PNG).
2. Sets a scissor to the display rectangle.
3. Calls `refresh(vg)`:
   - If the cache key did not change, calls `updateGeometry()` (no-op unless dirty) and returns.
   - Otherwise rebuilds the graph via `collect(fresh)` (or `demo(fresh)` when there is no module), measures node text, runs `graph.layout(lr, 64, 20)` and `updateGeometry()`.
4. If the graph is empty, draws a centred hint "CONNECT SOME MODULES WITH CABLES".
5. Otherwise draws the header (`N MODULES` on the left, `M CABLES` on the right) and, under a scissor that keeps the header visible, translates + scales into sketch coordinates and calls `drawDiagram(vg, graph, style)`.

`updateGeometry()`:

1. Returns early if `geomDirty` is `false`.
2. For each node, sets `n.x = n.baseX + dx`, `n.y = n.baseY + dy` from `module->offsets`, and `n.moved = (dx != 0 || dy != 0)`.
3. Calls `graph.route(lr)` to recompute waypoints and side anchors.
4. Calls `graph.bounds(...)` to record the content extents.

`drawDiagram`:

1. Picks line width, font size and arrow colour from the style.
2. Draws every edge first (so modules cover the arrow tails):
   - Builds the path from `p0`, the edge's waypoints `pts`, and `end = p1 − head·dir`.
   - Straight mode uses `nvgLineTo` between consecutive waypoints; curved mode uses `nvgBezierTo` with two control points that respect the layer direction.
   - Draws the arrow head as a filled triangle.
   - If `count > 1`, draws an `xN` pill at the arrow's midpoint.
3. Draws every node as a rounded rectangle with an optional outline, then the name centred in the chosen text colour.

`renderPng` (when `PD_HAVE_PNG_EXPORT`):

1. Fetches the GL-aware `vg = APP->window->vg`.
2. Refreshes the graph and bails out if it is empty.
3. Computes `baseW`, `baseH` from the content bounds plus `2 × 24` px of margin, then `k = PNG_SCALES[style.pngScale]` capped so the larger side stays ≤ 4096 px.
4. Creates an `NVGLUframebuffer` at `w × h`, binds it, sets the viewport, clears to transparent.
5. Begins a NanoVG frame, fills the background (unless transparent), scales by `k`, translates by `margin − minX, margin − minY`, calls `drawDiagram`, ends the frame.
6. `glReadPixels` into `raw`, unbinds and deletes the framebuffer.
7. Flips rows (OpenGL rows run bottom to top) and un-premultiplies alpha (NanoVG writes premultiplied colours).
8. Writes the PNG via `pg::writePng`.

## 7. Important Functions

### `void Style::sanitize()`

Clamps every colour / layout index after a `fromJson`, so a corrupt patch file cannot index out of range.

### `void Style::toJson() / void Style::fromJson(json_t *)`

Serializes / deserializes the ten style fields, calling `sanitize()` on load.

### `json_t *PatchDesign::dataToJson() / void PatchDesign::dataFromJson(json_t *)`

Persists the style (nested under `"style"`), the view (`"zoom"`, `"panX"`, `"panY"`) and the per-module offsets (as an array of `{id, dx, dy}` objects under `"offsets"`). On load it clamps `zoom` to `[0.1, 8]` and rebuilds the offsets map.

### `void PdDisplay::collect(pg::Graph &g) const`

Reads every cable from the engine, deduplicates modules into a `std::map<int64_t, engine::Module *>`, adds a node per surviving module (`model->name` for label, `model->plugin->slug` for brand), calls `sortNodes()`, and `connect(out, in)` for each cable. Skips self-cables and cables with a missing endpoint.

### `void PdDisplay::demo(pg::Graph &g)`

The module-browser fallback: LFO → VCF ← VCO, VCF → VCA → Reverb. Used only when `module == nullptr`.

### `void PdDisplay::refresh(NVGcontext *vg)`

The cache-aware rebuild: compares `signature() + "#" + direction + "," + textSize` with `cacheKey`. On a miss, replaces `graph`, measures every node with `nvgTextBounds`, sets a minimum width of 48 px, calls `graph.layout(lr, 64, 20)` and `updateGeometry()`.

### `void PdDisplay::updateGeometry()`

Applies the per-module drag offsets on top of `baseX` / `baseY`, then re-routes and re-measures the graph. Short-circuits when `geomDirty` is `false`.

### `void PdDisplay::onButton / onDragMove / onDragEnd / onHoverScroll`

The interaction handlers:

- `onButton` (left press only): hit-tests the graph, sets `dragNode` and `dragging = true`.
- `onDragMove`: if a node is being dragged, adds `delta / S` to its offset in `module->offsets`; otherwise adds `delta` to `panX` / `panY` in display pixels.
- `onDragEnd`: clears the drag state.
- `onHoverScroll`: zooms about the pointer, re-computing `panX` / `panY` so the sketch point under the pointer stays fixed.

### `bool PdDisplay::renderPng(const std::string &path)`

The PNG exporter described in §6. Returns `false` on missing `vg`, empty graph, framebuffer allocation failure, or write failure.

### `void PdDisplay::savePng()`

The menu handler: opens an OS save dialog, ensures a `.png` extension, and calls `renderPng`. Shows an `osdialog_message` on failure.

### `void PatchDesignWidget::appendContextMenu(Menu *menu)`

Builds the full context menu listed in §4. Uses `createIndexSubmenuItem` for every preset list and every list of enumerated options, so the current value is reflected by the tick mark.

### `MenuItem *PatchDesignWidget::presetMenu(...) / listMenu(...)`

Static helpers that turn a preset table or a `std::vector<std::string>` into a `MenuItem` bound to an `int` field by reference.

## 8. Mathematical Implementation

### Content fit

$$
S_{\text{fit}} = \min\!\left(1.5,\ \frac{W - 2M}{b_w},\ \frac{H - \text{TOP} - M}{b_h}\right)
$$

### Transform

$$
S = S_{\text{fit}} \cdot z,\qquad T = T_{\text{centre}} + \left(\text{pan}_x,\ \text{pan}_y\right)
$$

$$
T_{\text{centre}} = \left( \frac{W - b_w S}{2} - \min X \cdot S,\ \text{TOP} + \frac{H - \text{TOP} - M - b_h S}{2} - \min Y \cdot S \right)
$$

### Zoom around the pointer

Given the old transform `(S₀, T₀)`, the sketch point under the pointer is

$$
g = \frac{p - T_0}{S_0}
$$

After picking the new zoom `z'` (clamped to `[0.2, 8]` on the widget side, `[0.1, 8]` from JSON), the new transform is `S₁ = S_fit · z'`, and the pan is chosen so the pointer still maps to `g`:

$$
\text{pan}'_x = p_x - g_x S_1 - (T_{\text{centre}})_x,\qquad
\text{pan}'_y = p_y - g_y S_1 - (T_{\text{centre}})_y
$$

### Arrow head geometry

Given the incoming direction `d` (unit vector), the head length `h = 5 + 2·lw`, and the arrow head vertex at `p₁`:

$$
\text{end} = p_1 - h\, d
$$

The two base vertices are at `end ± h·0.55·d⊥`, where `d⊥ = (-d_y, d_x)`.

### Curved-arrow control points

For each segment `A → B` inside an edge's path, with the segment's "out" tangent `t_out` and "in" tangent `t_in`:

$$
d = \max\!\left(12,\ 0.45 \cdot \|B - A\|\right)
$$

$$
c_0 = A + d\, t_{\text{out}},\qquad c_1 = B - d\, t_{\text{in}}
$$

The segment is drawn with `nvgBezierTo(c0, c1, B)`.

### Midpoint of the `xN` pill

For the middle segment of a straight path, the pill is drawn at the segment midpoint. For a curved path, it is at the Bezier midpoint:

$$
B(0.5) = \tfrac18 a + \tfrac38 c_0 + \tfrac38 c_1 + \tfrac18 b
$$

### PNG scale

$$
k = \min\!\left(\text{PNG\_SCALES}[\text{pngScale}],\ \frac{4096}{\max(\text{baseW}, \text{baseH})}\right)
$$

so the exported image never exceeds 4096 px on the longer side.

### Auto text colour

$$
\text{text} = \begin{cases}
\text{near-black} & \text{luminance(fill)} > 0.6 \\
\text{near-white} & \text{otherwise}
\end{cases}
$$

with `luminance = 0.299 r + 0.587 g + 0.114 b`.

## 9. Performance and Optimization

### CPU Usage

- **Per audio callback:** nothing. `PatchDesign` has no `process()` override.
- **Per display frame:** `refresh()` is called once per frame from `drawLayer`; it short-circuits on a cache-key hit, so the engine is polled and the graph is rebuilt only when the patch structure or the (direction, textSize) style pair actually changes.
- **Per drag:** `onDragMove` only updates the offsets map and marks `geomDirty`, so a fast drag at 60 fps does no more work than the ordinary redraw.

Rough estimate: a few hundred flops per frame in steady state, a few thousand on a structure change.

### Memory Allocation

- `graph` is a plain `pg::Graph` owned by the widget; rebuilt on structure change, not every frame
- `offsets` is a `std::map` in the module, sized by the number of moved modules
- `raw` and `img` in `renderPng` are allocated per export — never on the audio thread
- Widget tree allocated once in the `PatchDesignWidget` constructor

### Real-time Processing

- No audio-thread work at all
- The engine is read with `getCableIds()` / `getCable()` from the UI thread, which is the standard pattern for observing a Rack patch
- No locks, no atomics, no allocation in any `process()` path (there is no `process()`)

### Thread Safety

- `module->zoom`, `module->panX`, `module->panY` and `module->offsets` are written from the UI thread in `onDragMove` / `onHoverScroll` and read from the same thread in `drawLayer`
- `module->style` is written from the right-click menu and read from `drawLayer` — both on the UI thread
- The audio thread never touches any of this state, so there is nothing to synchronize

### Numerical Stability

- `sanitize()` clamps every style index after load, so a bad patch file cannot crash the widget
- `zoom` is clamped to `[0.1, 8]` on load (and `[0.2, 8]` on wheel), so the transform stays invertible
- `pg::writePng` is the only file I/O and it runs from the UI thread
- `renderPng` falls back gracefully when the build lacks GL headers or the framebuffer allocation fails

## 10. Dependencies

### Libraries/Headers

- `YouTubeLoad.hpp`, `GitLoad.hpp` — included first per project convention
- `plugin.hpp` — Rack core
- `agmm_ui.hpp` — shared AGMM UI helpers
- `PatchGraph.hpp` — `pg::Graph`, `pg::Node`, `pg::Edge`, `pg::P2`, `pg::writePng`, `nvgLerpRGBA` (through the shared `agmm` header), `nvgHSL`
- `<osdialog.h>` — OS file dialogs
- `<map>`, `<memory>` — `std::map`, `std::unique_ptr`
- `<cstdio>`, `<cmath>`, `<algorithm>`, `<string>`, `<vector>` — transitively
- **Optional:** `<GL/glew.h>`, `<nanovg_gl.h>`, `<nanovg_gl_utils.h>` — for PNG export
- **On Windows:** `<windows.h>` — used only to look up the four GL 1.1 entry points at run time (`glViewport`, `glClearColor`, `glClear`, `glReadPixels`) from `opengl32.dll`, so the plugin does not need to link against it

### External Classes

- `rack::Module`, `rack::ModuleWidget`, `rack::widget::TransparentWidget`
- `rack::componentlibrary::ScrewSilver`
- `rack::osdialog_*`, `rack::asset::user`, `rack::createIndexSubmenuItem`, `rack::createSubmenuItem`, `rack::createMenuItem`, `rack::createMenuLabel`
- `engine::Module`, `engine::Cable`
- `agmm::panelBase`, `agmm::bezel`, `agmm::text`, `agmm::setFont`, `agmm::accent`, `agmm::warm`, `agmm::violet`, `agmm::dim`, `agmm::textCol`, `agmm::withA`, `agmm::ALIGN_L`, `agmm::ALIGN_R`, `agmm::ALIGN_C`
- `agmm::addYouTubeLink`, `agmm::addGitLink`

## 11. Summary

`PatchDesign` is a 48 HP module with no audio path at all. Its sole job is to draw a live, honest block diagram of the current Rack patch: one rounded rectangle per module that has at least one cable, one arrow per pair of modules, `xN` when N cables run between them. The layout is layered from the cable graph (feedback edges are drawn but not layered), and the diagram updates automatically whenever a cable or module is added, removed or renamed.

The panel is pure AGMM kit — a `panelBase` titled "PATCH DESIGN", a bezelled display, four silver screws, and a right-click menu shared with the rest of the plugin. Everything inside the display is user-adjustable: background / module / outline / text / arrow colours (with "By brand" and "Auto" defaults), direction (left-to-right or top-to-bottom), arrow shape (straight or curved), text size and line width, PNG export at 1×, 2× or 4×. Modules can be dragged to reposition them within the sketch, the background can be dragged to pan, the wheel zooms around the pointer. Every one of those choices — including per-module drag offsets — is saved in the patch JSON.

Internally the module is a pure observer: `collect()` reads the engine's cable list once per structure change, `pg::Graph` does the layering and routing, `PdDisplay::refresh` caches by a signature string so the graph is only rebuilt when it actually changed, and `PdDisplay::drawLayer` renders it with NanoVG. There is no audio-thread work, no allocation on any hot path, no locks, and no engine mutation — `PatchDesign` is one of the least intrusive modules in the plugin and, at the same time, one of the most useful, because it turns a wall of cables into something you can read.