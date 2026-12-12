<!--
AGMM AUTOMATIC DOCUMENTATION
Source: PatchDesign.cpp
-->

# PatchDesign

## 1. Overview

`PatchDesign` is a 48 HP visualiser of the current patch, and — since the freeform canvas was added — also a manual block-diagram editor. It can be used in five different modes:

- **Freeform sketch** (default) — a miniature patch canvas you build yourself. It is *not* connected to the real patch: you add blocks, rename them, add sockets, connect sockets with AUDIO / CV / GATE cables, and lay it out by hand. Grid snapping, orthogonal cable routing that avoids block overlap, branching, feedback and undo are all supported.
- **Layered** — a live diagram of the real patch, sources on one side and sinks on the other, with straight or curved orthogonal arrows. Feedback edges are drawn but do not create layers.
- **Star topology** — a live diagram where one central module fans out to all its consumers, or all sources converge on one module.
- **Circuit board** — a live diagram styled as a PCB: chip-like modules with pins, copper traces with 45° corners, solder pads and a green board by default.
- **Tree** — a live diagram that emphasises the main signal path; non-tree cables are drawn dashed.

All five share the same colour presets, text sizes, line widths and PNG export. The freeform sketch is the only one that persists user-created structure; the other four are derived from the engine's cable list on every structure change.

Key features:
- 5 diagram styles, switchable from the right-click menu
- Freeform sketch: add, rename, recolour, delete blocks; add / delete sockets; drag from a socket to another to create a cable; AUDIO / CV / GATE cable types (colour and line style differ)
- Orthogonal routing with rounded corners that avoids crossing and avoids block interiors
- Grid snap (20 units), background drag to pan, wheel zoom around the pointer
- Undo / redo of sketch edits
- Right-click a block / socket / cable / background for its menu
- "Import real patch" builds a sketch from the current engine state
- "Load example" builds a small demo patch
- Live diagrams (layered / star / circuit / tree) rebuild on any cable or module change, with layer ordering, cable routing through inter-layer channels, and crossing minimisation
- Per-module drag offsets, per-instance zoom and pan, saved with the patch
- PNG export at 1× / 2× / 4× via an off-screen NanoVG framebuffer (graceful fallback when the build lacks the GL headers)
- Colours: background, fill ("By brand" default), outline ("Auto"), text ("Auto"), arrows; the circuit style defaults to a green board with copper traces
- Header readouts ("N MODULES", "M CABLES") on the live diagrams

## Module Screenshot

![PatchDesign VCV Rack Module](images/PatchDesign.png)

## 2. Architecture

### Main Classes

- `PatchDesign` — Rack module, inherits `rack::Module`; holds style, view state, per-module offsets, the freeform `pg::Sketch`, its view, its active cable type and its revision counter
- `Style` — struct holding the persisted presentation state
- `Preset` — one named colour
- `pg::Graph`, `pg::Node`, `pg::Edge`, `pg::P2` — from `PatchGraph.hpp`, for the live diagrams
- `pg::Sketch`, `pg::SkNode`, `pg::SkCable` — from the same header, for the freeform canvas
- `SketchOverlay` — the extra per-frame drawing info (grid, cable preview, hover, hot module)
- `PdPanelBackground` — static art: base panel and display bezel
- `PdDisplay` — the interactive display widget: graph building, layout, rendering, drag and zoom, menus, PNG export
- `PatchDesignWidget` — `ModuleWidget` that assembles the panel and display and appends the context menu

### Inheritance

- `PatchDesign` inherits from `rack::Module`
- `PdPanelBackground` and `PdDisplay` inherit from `rack::widget::TransparentWidget`
- `PatchDesignWidget` inherits from `rack::app::ModuleWidget`

### Linkage

`PatchDesign` and `modelPatchDesign` have external linkage. Everything else — presets, colour helpers, the sketch helpers, the drawing functions — lives in an anonymous namespace, so their names cannot clash.

### Constants

| Name | Value | Meaning |
|------|-------|---------|
| `PD_PANEL_W` | `RACK_GRID_WIDTH * 48` = 720 | panel width (48 HP) |
| `PD_PANEL_H` | `RACK_GRID_HEIGHT` | panel height |
| `PD_DISP_X` / `PD_DISP_Y` | 10 / 32 | display origin |
| `PD_DISP_W` / `PD_DISP_H` | `PD_PANEL_W − 20` / `PD_PANEL_H − 62` | display size |
| `TEXT_SIZES[3]` | `{11, 14, 18}` | text size options (px) |
| `LINE_WIDTHS[3]` | `{1.0, 1.6, 2.5}` | line width options (px) |
| `PNG_SCALES[3]` | `{1, 2, 4}` | PNG export scales |
| `MARGIN` | 12 | fit margin |
| `TOP` | 16 | header band height |
| `PD_HAVE_PNG_EXPORT` | build-defined | 1 if GL headers are available |

### Style fields

| Field | Values | Meaning |
|-------|--------|---------|
| `bg` | 0..7 | background colour preset index |
| `fill` | 0..8 | module fill ("By brand" at 0) |
| `outline` | 0..5 | module outline ("Auto" at 0) |
| `text` | 0..5 | module text ("Auto" at 0) |
| `arrow` | 0..7 | arrow colour preset index |
| `direction` | 0/1 | left-to-right / top-to-bottom (live diagrams only) |
| `curved` | 0/1 | curved / straight orthogonal |
| `textSize` | 0..2 | small / medium / large |
| `lineWidth` | 0..2 | thin / normal / thick |
| `pngScale` | 0..2 | 1× / 2× / 4× |
| `shape` | 0..4 | freeform / layered / star / circuit / tree |

### State

| Group | Storage |
|-------|---------|
| Style | `style` |
| Live view | `zoom`, `panX`, `panY` |
| Live per-module | `offsets` (`std::map<int64_t, pair<float,float>>`) |
| Freeform | `sketch` (a `pg::Sketch`), `skZoom`, `skPanX`, `skPanY`, `activeType` (0/1/2 = audio/CV/gate), `sketchRev` (unsigned, bumped on every edit) |
| Widget caches | `graph`, `cacheKey`, `demoStyle` (browser), `demoZoom`/`demoPanX`/`demoPanY`, `geomDirty`, bounds, drag and hover state |

## 3. Layout Theory

### Live diagrams: graph collection

On each cache-miss, `PdDisplay::collect(fresh)` iterates over `APP->engine->getCableIds()`:

- Skip cables without an output or input, and self-cables.
- Register both endpoints as nodes, using `model->name` as the label and `model->plugin->slug` as the brand.
- `graph.sortNodes()` for determinism.
- `graph.connect(out, in)` for each cable; `pg::Graph` merges parallel cables into one edge with `count > 1`.

### Live diagrams: layering

`graph.layout(lr, 64, 20)` assigns each node to a layer:

- Sources (no incoming non-feedback edges) go to layer 0.
- Each node is pushed one layer past every predecessor.
- Feedback edges do not force the source left of the sink.

`graph.route(lr)` then produces per-edge waypoints and per-side anchor points, so that:

- an arrow that skips layers runs through the inter-layer gap,
- arrows that share a side of a module are spread along it,
- cables get their own "channel" in the gap, which keeps them from crossing,
- curved arrows get two Bezier control points that respect the layer direction.

### Live diagrams: fit and transform

Fit scale:

$$
S_{\text{fit}} = \min\!\left(1.5,\ \frac{W - 2M}{b_w},\ \frac{H - \text{TOP} - M}{b_h}\right)
$$

Centre offset places the sketch centred in the display; zoom and pan are applied on top:

$$
S = S_{\text{fit}} \cdot \text{zoom},\qquad T = T_{\text{centre}} + (\text{pan}_x, \text{pan}_y)
$$

Sketch coordinates map to display by `p · S + T`.

### Freeform sketch: blocks and sockets

Each `SkNode` has `name`, `x`, `y`, `w`, `h`, `color`, `moduleId`, `ins[]`, `outs[]`. Size is estimated from the label list. Sockets live on the block's left (`ins`) and right (`outs`) sides. The block itself sits at a multiple of 20 units, so dragging snaps to the grid.

Cables are `SkCable { from, out, to, in, type, path }`, where `type ∈ {0=audio, 1=cv, 2=gate}`. `pg::Sketch::route` produces an orthogonal path that:

- exits the source socket horizontally to a "trunk" offset,
- runs vertically in the inter-block gap,
- enters the destination socket horizontally,
- avoids other blocks and the cable's own endpoints.

Audio cables are the thickest and solid; CV medium; gate dashed.

### Freeform sketch: junctions

`pg::Sketch::junctions()` returns the points where one output splits into two or more cables; they are drawn as white dots so branching is visible at a glance.

## 4. Parameters and Controls

`PatchDesign` has **no parameters, inputs, outputs or lights**. It observes the engine and, in freeform mode, keeps its own editable sketch.

### Right-click menu

- **Diagram style** submenu — Freeform sketch / Layered / Star topology / Circuit board / Tree
- **Save diagram as PNG...** — OS save dialog; PNG (built only when `PD_HAVE_PNG_EXPORT`)
- **PNG size** — 1× / 2× / 4×
- **Colors** submenu — Background (8 presets: Screen, Charcoal, Navy, Forest, White, Cream, Transparent, PCB green), Modules (9 presets: By brand, Slate, Teal, Purple, Orange, Red, Green, White, Black), Module outline (6 presets: Auto, Cyan, Warm, White, Black, None), Module text (6 presets: Auto, White, Black, Panel text, Cyan, Warm), Arrows (8 presets: Cyan, Warm, White, Black, Green, Violet, Gray, Copper)
- **Layout** submenu — Direction (Left to right / Top to bottom), Corners (Straight / Curved), Text size (Small / Medium / Large), Line width (Thin / Normal / Thick)
- **Sketch** submenu (freeform only) — Add block here, Import real patch, Load example, Clear sketch, Undo
- **Reset view (zoom and pan)** — resets both live and sketch views
- **Reset module positions** — clears `offsets`, marks geometry dirty
- **Reset style** — replaces `style` with a default-constructed `Style`
- **"Visit my youtube channel!"** — `agmm::addYouTubeLink(menu)`
- **"Visit my git repo!"** — `agmm::addGitLink(menu)`

When `PD_HAVE_PNG_EXPORT` is not defined, the PNG export items are replaced with "PNG export unavailable in this build".

### Mouse interaction

Live diagrams:

- **Left drag a module** — set a per-module drag offset keyed by module id
- **Left drag the background** — pan
- **Wheel** — zoom around the pointer

Freeform sketch:

- **Left drag a block** — move it (snaps to a 20-unit grid)
- **Left drag from a socket onto another socket of the other kind** — create a cable of the currently active type
- **Left drag the background** — pan
- **Wheel** — zoom around the pointer
- **Right click a block / socket / cable / background** — its menu (rename, add / delete sockets, colour, cable type, delete / undo)
- **Click AUDIO / CV / GATE in the header** — set the type of the next cable

Right-click anywhere on the display also opens the module's main context menu.

## 5. Inputs and Outputs

None. `PatchDesign` produces no signals. Its only engine interaction is reading `getCableIds()` / `getCable()` from the UI thread.

## 6. Signal Processing Pipeline

There is no audio thread work. Everything happens on the UI thread in `PdDisplay`.

Per frame, `PdDisplay::drawLayer`:

1. Fills the display background (or transparent for PNG) and sets a scissor.
2. Checks the cache key (`signature + "#" + direction + "," + textSize + "," + shape`). On a hit, calls `updateGeometry()` (no-op unless dirty) and returns. On a miss, rebuilds the graph, measures node text, calls `graph.layout(lr, 64, 20)`, and marks geometry dirty.
3. For the freeform sketch, applies the sketch's own `sketchRev` cache key in the same way, but for the sketch the code re-lays the blocks and re-routes every cable on every revision.
4. Draws the header ("N MODULES" / "M CABLES" on live diagrams; "AUDIO / CV / GATE" toggle on freeform) and, under a scissor that keeps the header visible, translates + scales into sketch coordinates and calls `drawDiagram(...)` or `drawSketch(...)`.

`updateGeometry()`:

1. Short-circuits if `geomDirty == false`.
2. For each node, sets `n.x = n.baseX + dx`, `n.y = n.baseY + dy` from `offsets` and flags `n.moved`.
3. Calls `graph.route(lr)`.
4. Calls `graph.bounds(...)`.

`drawDiagram`:

1. Picks line width, font size and arrow colour from the style, and the "circuit defaults" (green board, copper traces) when `shape == 3`.
2. Draws every edge first (so modules cover the arrow tails):
   - Rounded or sharp orthogonal polyline (or chamfered for circuit).
   - Arrow head.
   - "xN" pill when `count > 1`.
   - Solder pad / dot at the source.
3. In circuit mode, draws a small metal pin at every cable end under the chip bodies.
4. Draws each node as a rounded rectangle with an optional outline, a soft shadow (not in circuit), a light vertical gradient, the name, and the brand in a smaller line.
5. In freeform mode, draws the sketch instead: grid dots, cables with type-specific colours / widths / dashes, arrow heads, junctions, blocks, sockets and the cable being dragged.

`renderPng` (when `PD_HAVE_PNG_EXPORT`):

1. Fetches the GL-aware `vg` and refreshes the graph.
2. Computes `baseW`, `baseH` from the content bounds plus a 24 px margin, then `k = PNG_SCALES[style.pngScale]` capped so the longer side stays ≤ 4096.
3. Creates an `NVGLUframebuffer` at `w × h`, binds it, sets the viewport, clears to transparent.
4. Begins a NanoVG frame, fills the background (unless transparent), scales by `k`, translates by `margin − minX, margin − minY`, calls `drawDiagram` or `drawSketch`, ends the frame.
5. `glReadPixels` into a temporary buffer, unbinds and deletes the framebuffer.
6. Flips the rows (OpenGL is bottom-up) and un-premultiplies alpha.
7. Writes the PNG via `pg::writePng`.

## 7. Important Functions

### `void Style::sanitize()`

Clamps every colour / layout index after a `fromJson`, so a bad patch file cannot index out of range.

### `json_t *PatchDesign::dataToJson() / void PatchDesign::dataFromJson(json_t *)`

Persists the style (nested under `"style"`), the live view (`"zoom"`, `"panX"`, `"panY"`), the freeform sketch (`"sketch"`), its view (`"skZoom"`, `"skPanX"`, `"skPanY"`), the active cable type (`"activeType"`), and the per-module offsets (as an array of `{id, dx, dy}` objects under `"offsets"`). On load it clamps `zoom` to `[0.1, 8]` and rebuilds the offset map.

### `void PdDisplay::collect(pg::Graph &g) const`

Reads every cable from the engine, deduplicates modules, adds a node per module and a link per cable. Skips self-cables and cables with a missing endpoint.

### `void PdDisplay::demo(pg::Graph &g)`

The module-browser fallback: LFO → VCF ← VCO, VCF → VCA → Reverb.

### `void PdDisplay::refresh(NVGcontext *vg)`

The cache-aware rebuild. On a miss, replaces `graph`, measures every node with `nvgTextBounds`, sets a minimum width of 48 px, calls `graph.layout(lr, 64, 20)` and `updateGeometry()`.

### `void PdDisplay::updateGeometry()`

Applies the per-module drag offsets on top of `baseX` / `baseY`, then re-routes and re-measures the graph. Short-circuits when `geomDirty == false`.

### `void PdDisplay::onButton / onDragMove / onDragEnd / onHoverScroll`

The interaction handlers. `onButton` handles both the live diagrams (node hit-test) and the freeform sketch (block, socket, or background). `onDragMove` decides whether the drag is a block move, a cable pull, a pan or a live node move. `onDragEnd` finalises a sketch edit and bumps `sketchRev`. `onHoverScroll` zooms about the pointer for whichever view is active.

### `json_t *sketchToJson(const pg::Sketch &sk) / void sketchFromJson(pg::Sketch &sk, json_t *j)`

Serialize / deserialize the freeform sketch: node list (id, name, x, y, color, moduleId, ins, outs) and cable list (from, out, to, in, type). On load, ids are validated, colours are clamped, and `nextId` is set to `max(maxId + 1, storedNextId)`.

### `void buildExample(pg::Sketch &sk)`

Builds the demo sketch: Clock → Sequencer → VCO → VCF → VCA → Output, with an LFO on cutoff/FM and an ADSR on the VCA CV, plus a Delay in parallel with a feedback cable from its own `Wet` back to its `In`. That feedback cable is the reason `pg::Sketch::route` must avoid its own endpoints.

### `void drawSketch(NVGcontext *vg, const pg::Sketch &sk, const Style &st, const SketchOverlay &ov)`

Draws the whole freeform canvas in canvas units: grid, cables (colour and line style per type), junctions, blocks, sockets, the dragged cable preview and the hover / hot outlines. Header toggles are drawn by `drawLayer` outside this function so they stay legible.

### `void drawDiagram(NVGcontext *vg, const pg::Graph &g, const Style &st, int64_t hotId)`

Draws the whole live diagram in layout units: cables first (with rounded / sharp / chamfered polylines and type-specific styling), then circuit pins, then blocks with gradient fills, outlines, name and brand. `hotId` triggers a bright frame + soft glow for the block whose real Rack module is under the mouse.

### `bool PdDisplay::renderPng(const std::string &path)`

The PNG exporter described in §6. Returns `false` on missing `vg`, empty graph, framebuffer allocation failure, or write failure.

### `void PdDisplay::savePng()`

Menu handler: OS save dialog, ensures `.png` extension, calls `renderPng`, shows an `osdialog_message` on failure.

### `MenuItem *PatchDesignWidget::presetMenu(...) / listMenu(...)`

Static helpers that turn a preset table or a `std::vector<std::string>` into a `MenuItem` bound to an `int` field by reference.

### `void PatchDesignWidget::appendContextMenu(Menu *menu)`

Builds the full context menu listed in §4. Uses `createIndexSubmenuItem` for every preset list and every enumerated option.

## 8. Mathematical Implementation

### Content fit (live diagrams)

$$
S_{\text{fit}} = \min\!\left(1.5,\ \frac{W - 2M}{b_w},\ \frac{H - \text{TOP} - M}{b_h}\right)
$$

### Transform (live diagrams)

$$
S = S_{\text{fit}} \cdot z,\qquad
T_{\text{centre}} = \left( \frac{W - b_w S}{2} - \min X \cdot S,\ \text{TOP} + \frac{H - \text{TOP} - M - b_h S}{2} - \min Y \cdot S \right)
$$

$$
T = T_{\text{centre}} + (\text{pan}_x, \text{pan}_y)
$$

### Zoom about the pointer

$$
g = \frac{p - T_0}{S_0},\qquad
\text{pan}'_x = p_x - g_x S_1 - (T_{\text{centre}})_x,\qquad
\text{pan}'_y = p_y - g_y S_1 - (T_{\text{centre}})_y
$$

### Arrow head (live diagrams)

With unit incoming direction `d` and head length `h = 4.5 + 2·lw`:

$$
\text{end} = p_1 - h\, d,\qquad
\text{base}_\pm = \text{end} \pm h\cdot 0.5\cdot d_\perp
$$

### Curved-arrow control points (live diagrams)

$$
d = \max(12, 0.45\,\|B - A\|),\qquad
c_0 = A + d\, t_{\text{out}},\qquad
c_1 = B - d\, t_{\text{in}}
$$

### Midpoint of an `xN` pill

For straight paths: the polyline midpoint. For curved paths: the Bezier midpoint

$$
B(0.5) = \tfrac18 a + \tfrac38 c_0 + \tfrac38 c_1 + \tfrac18 b
$$

### PNG scale

$$
k = \min\!\left(\text{PNG\_SCALES}[\text{pngScale}],\ \frac{4096}{\max(\text{baseW},\text{baseH})}\right)
$$

### Auto text colour

$$
\text{text} = \begin{cases}\text{near-black} & \text{luminance(fill)} > 0.6 \\ \text{near-white} & \text{otherwise}\end{cases}
$$

with `luminance = 0.299 r + 0.587 g + 0.114 b`.

### SkNode size

`pg::Sketch::estimateSize` sizes the block from the longest socket label plus the title, with a 20-unit minimum. The exact formula is inside `PatchGraph.hpp`.

## 9. Performance and Optimization

### CPU Usage

- **Per audio callback:** nothing. `PatchDesign` has no `process()` override.
- **Per display frame:** `refresh()` short-circuits on a cache hit. `updateGeometry()` is a no-op unless `geomDirty`. Dragging a live node re-routes the graph on the next frame, which is a few hundred nodes at most. Dragging a sketch block re-routes every cable, which is `O(blocks · cables)` — still negligible at realistic sizes.
- **PNG export:** one `glReadPixels` call per file, off the audio thread.

Rough estimate: a few hundred flops per frame in steady state, a few thousand on a structure change or a sketch edit.

### Memory Allocation

- `graph` and `sketch` are owned by the widget; rebuilt on structure change, not every frame.
- `offsets` is a `std::map` in the module, sized by the number of moved modules.
- `raw` and `img` in `renderPng` are allocated per export — never on the audio thread.
- Widget tree allocated once in the `PatchDesignWidget` constructor.

### Real-time Processing

- No audio-thread work at all.
- The engine is read with `getCableIds()` / `getCable()` from the UI thread, which is the standard pattern for observing a Rack patch.
- No locks, no atomics, no allocation in any hot path (there is no `process()`).

### Thread Safety

- `module->zoom`, `module->panX`, `module->panY`, `module->offsets`, `module->sketch`, `module->skZoom`, `module->skPanX`, `module->skPanY`, `module->activeType`, `module->sketchRev` and `module->style` are written from the UI thread (drag, wheel, menu) and read from the same thread (drawLayer).
- The audio thread never touches any of this state.
- `PdDisplay`'s caches (`graph`, `cacheKey`, `geomDirty`, etc.) are UI-thread only.

### Numerical Stability

- `sanitize()` clamps every style index after load, so a bad patch file cannot crash the widget.
- `zoom` is clamped to `[0.1, 8]` on load (and `[0.2, 8]` on wheel).
- `pg::Sketch::snap` snaps new positions to a multiple of 20, which keeps block coordinates within the coordinate range NanoVG can draw cleanly.
- `renderPng` clamps the framebuffer size and un-premultiplies alpha, so even with a transparent background the exported PNG has correct colour.

## 10. Dependencies

### Libraries/Headers

- `YouTubeLoad.hpp`, `GitLoad.hpp` — included first per project convention
- `plugin.hpp` — Rack core
- `agmm_ui.hpp` — shared AGMM UI helpers
- `PatchGraph.hpp` — `pg::Graph`, `pg::Node`, `pg::Edge`, `pg::P2`, `pg::Sketch`, `pg::SkNode`, `pg::SkCable`, `pg::writePng`, `nvgLerpRGBA`, `nvgHSL`
- `<osdialog.h>` — OS file dialogs
- `<cctype>`, `<functional>`, `<map>`, `<memory>`, `<set>` — transitively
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

`PatchDesign` is a 48 HP module that can be used in two completely different ways. In freeform mode it is a miniature block-diagram editor: you add blocks, name them, add sockets, drag AUDIO / CV / GATE cables between them, and lay the whole thing out by hand with grid snapping, orthogonal routing that avoids the blocks, branching, feedback and undo. In the four live modes (layered, star topology, circuit board, tree) it renders the actual engine patch: every module with a cable becomes a rounded rectangle, every pair of modules becomes one arrow (marked `xN` when N cables run between them), and the layout is computed automatically with crossing minimisation and routed through inter-layer channels.

All five modes share the same colour presets (background, fill with "By brand", outline and text with "Auto", arrows), the same layout options (direction, corners, text size, line width), and the same PNG export at 1×, 2× or 4×. The circuit style additionally defaults to a green PCB background with copper traces, draws each module as a chip with a pin-1 notch, and puts a metal pin at every cable end under the chip bodies.

The module has no audio, params or jacks. It observes the engine only through `getCableIds()` / `getCable()` on the UI thread and does all of its work in the display widget: it rebuilds the graph only when a structural signature changes, stores the freeform sketch as JSON in the patch, and never touches the audio path. That makes `PatchDesign` one of the least intrusive modules in the plugin and, at the same time, the one that turns a wall of cables into something you can read — or draw.