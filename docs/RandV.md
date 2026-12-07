<!--
AGMM AUTOMATIC DOCUMENTATION
Source: RandV.cpp
-->

# RandV

## 1. Overview

`RandV` is a 40 HP polyphonic-style random voltage generator built around a fixed **8 × 8 grid** of outputs. Each rising clock edge re-rolls every one of the 64 outputs to a fresh random value inside its row's voltage range, and a global **SLEW** knob smooths the transition from the previous held value to the new one. The eight rows are pre-configured to eight different ranges — from `0..1 V` up to `±10 V` — so the module simultaneously produces 64 independent random voltages at eight different scales.

The idea is deliberately simple and tactile: one clock, one slew knob, 64 jacks. It is the kind of module that becomes a patch backbone once you want a lot of decorrelated randomness at different amplitudes without wiring eight separate `Dice` modules together.

Every output has its own two-colour LED (cyan for positive, violet for negative, brightness relative to that row's full scale) and the panel includes a live 8 × 8 bar-graph monitor with numeric readouts. The held voltages are saved with the patch, so re-opening a project keeps the exact random state.

Key features:
- 64 outputs arranged as 8 rows × 8 columns
- Each row is hard-wired to one voltage range: `0..1`, `±1`, `0..2`, `±2`, `0..5`, `±5`, `0..10`, `±10 V`
- Global clock input: one rising edge (Schmitt 0.1 V / 1 V) re-rolls all 64 outputs
- Global SLEW knob: 0 … 10000 ms/V, cubic taper for easy dialing of short values
- Linear slew towards the target, per sample, in `double` precision
- Per-output cyan (positive) / violet (negative) LEDs, brightness relative to the row scale
- 8 × 8 bar-graph monitor with zero line, sign colouring and per-cell numeric readout
- Held voltages persisted in JSON
- `onReset()` zeroes every target and every held value
- 40 HP panel, built entirely from the shared AGMM kit

## Module Screenshot

![RandV VCV Rack Module](images/RandV.png)

## 2. Architecture

### Main Classes

- `RandV` — Rack module class inheriting from `rack::Module`
- `agmm::RandVPanel` — static art: base panel, CLOCK and SLEW cells, OUTPUTS and MONITOR section headers, per-row tinted plates, 8 × 8 column numbers, screen bezel
- `agmm::VoltageMonitor` — 8 × 8 bar-graph + numeric readout of the current output voltages
- `agmm::SlewReadout` — small ms/V readout under the SLEW knob
- `agmm::CyanVioletLight` — `GrayModuleLightWidget` with accent + violet base colours (used by the per-output LEDs)
- `RandVWidget` — `ModuleWidget` that assembles the panel, screws, jacks, LEDs and monitor, and appends the context menu

### Helper Types

- `VoltageRange { float min; float max; const char* name; }`
- `RANGES[ROWS]` — the single source of truth for the eight row ranges (used by the constructor for output names, by `randomizeVoltages`, by the LED brightness scale, by the panel plate labels and by the monitor scaling)
- `SlewQuantity : ParamQuantity` — overrides `getDisplayValue`/`setDisplayValue` so the knob reads and accepts **ms/V** while the underlying parameter is the 0..1 cubic-taper knob position

### Inheritance

- `RandV` inherits from `rack::Module`
- `RandVPanel`, `VoltageMonitor`, `SlewReadout` inherit from `rack::widget::TransparentWidget`
- `CyanVioletLight` inherits from `rack::GrayModuleLightWidget`
- `RandVWidget` inherits from `rack::app::ModuleWidget`

### Linkage

The module class lives at namespace scope (along with `modelRandV`). All UI helpers live at namespace scope too, but the file has no anonymous namespace: this is a full-panel module with its own self-contained kit, and the names are specific enough not to clash in practice.

### Constants

| Name | Value | Meaning |
|------|-------|---------|
| `ROWS` | 8 | grid rows |
| `COLS` | 8 | grid columns |
| `CELLS` | 64 | total cells |
| `SLEW_MAX_MS` | 10000 | slew maximum in ms/V |
| `PANEL_HP` | 40 | panel width in HP |
| `ROW_Y` | 70 | first row centre Y |
| `ROW_STEP` | 37 | row pitch (px) |
| `COL_X` | 132 | first column centre X |
| `COL_STEP` | 33 | column pitch (px) |
| `PLATE_X` | 74 | outputs plate left |
| `PLATE_W` | 306 | outputs plate width |
| `SCREEN_X` | 386 | monitor screen left |
| `SCREEN_Y` | `ROW_Y - ROW_STEP / 2` | monitor screen top |
| `SCREEN_W` | 204 | monitor screen width |
| `SCREEN_H` | `ROWS * ROW_STEP` = 296 | monitor screen height |

### State

| Group | Storage |
|-------|---------|
| Params | `SLEW_PARAM` only |
| Inputs | `CLOCK_INPUT` |
| Outputs | `VOLT_OUTPUTS` (64, `ENUMS`) |
| Lights | `CLOCK_LIGHT` + `VOLT_LIGHTS` (128, two per cell) |
| Triggers | `clockTrigger` (Schmitt 0.1 / 1.0 V), `clockPulse` (50 ms), `lightDivider` (÷64) |
| Held state | `target[64]` (float), `current[64]` (**double**) |
| Persistence | `target[64]` in JSON |

## 3. DSP Theory

### Clock and re-roll

The clock input is read every sample through a `dsp::SchmittTrigger` with thresholds **0.1 V** (low) and **1.0 V** (high). On every rising edge (a low-to-high transition through the hysteresis band):

- every `target[i]` is re-rolled uniformly inside `RANGES[i / COLS]`
- a 50 ms `clockPulse` is triggered so the CLOCK LED flashes

The clock is *not* used to schedule the slewing — the slew starts immediately on the edge, per sample.

### Randomization

For each cell `i`, with row `r = i / COLS`:

$$
t_i \leftarrow \text{range}_r.\text{min} + U[0, 1] \cdot \left(\text{range}_r.\text{max} - \text{range}_r.\text{min}\right)
$$

`U[0, 1]` is Rack's `random::uniform()`, which is thread-local and seeded independently per module, so every RandV instance draws a different sequence.

### Cubic slew taper

The knob is stored as a 0..1 value `k` and mapped to a slew rate in **ms/V** by

$$
\text{slewMs} = 10000 \cdot k^3
$$

so the useful range (`0..10 ms/V`) occupies the first ~10 % of the travel, matching the fact that short slews are the most hand-tuned. `SlewQuantity` overrides the display so the tooltip reads and accepts ms/V directly (typing `5` sets `k = cbrt(5 / 10000)`).

### Per-sample slew

The maximum change per sample, in volts, is

$$
\Delta_{\max} = \begin{cases}
\dfrac{\text{sampleTime} \cdot 1000}{\text{slewMs}} & \text{slewMs} > 0 \\
\infty & \text{slewMs} = 0
\end{cases}
$$

For each cell:

$$
c_i \leftarrow \begin{cases}
t_i & |t_i - c_i| \le \Delta_{\max} \\
c_i \pm \Delta_{\max} & \text{otherwise}
\end{cases}
$$

This is a linear-in-time slew toward the target — the same rate for every jump regardless of size, so a large jump takes proportionally longer to complete. When `slewMs = 0` the target is applied instantly.

### Why `double`

`current[i]` is stored as **`double`**, not `float`. At `slewMs = 10000` and 48 kHz, `Δmax ≈ 2 × 10⁻⁶ V` per sample; adding that to a `float` holding, say, `5.0f` loses the increment in the mantissa. `double` preserves it, so long slews complete correctly instead of stalling at the target.

### LED brightness

Every 64 samples (once per millisecond-ish), the LEDs are updated with `setBrightnessSmooth(…, lightTime)`:

- clock LED: `clockLit ? 1 : 0`
- for each cell, with `level = c_i / range.max`:
  - cyan LED = `max(level, 0)`
  - violet LED = `max(-level, 0)`

So the two LEDs of a cell together encode the sign and magnitude of the current value, relative to that row's full scale (bipolar rows therefore light half-scale for `±10 V` and full-scale for `±10 V`).

## 4. Parameters and Controls

### Knob

| Parameter | Min | Max | Default | Display | Unit |
|-----------|-----|-----|---------|---------|------|
| `SLEW_PARAM` | 0 | 1 | 0 | cubic taper → `10000·k³` | ms/V |

Created as `RoundLargeBlackKnob` with `SlewQuantity` display. Knob arcs from `agmm::addKnobArcs(this, 2.f)`.

### Context menu

- **"Visit my youtube channel!"** — from `agmm::addYouTubeLink(menu)`
- **"Visit my git repo!"** — from `agmm::addGitLink(menu)`

## 5. Inputs and Outputs

### Inputs

| Name | Type | Range | Description |
|------|------|-------|-------------|
| `CLOCK_INPUT` | Gate | 0..10 V, Schmitt 0.1 V / 1 V | Re-rolls all 64 voltages on each rising edge |

### Outputs

64 outputs, labelled `Row r (range), column c`:

| Row | Range | Unit |
|-----|-------|------|
| 1 | `0..1 V` | 0..1 V |
| 2 | `-1..1 V` | ±1 V |
| 3 | `0..2 V` | 0..2 V |
| 4 | `-2..2 V` | ±2 V |
| 5 | `0..5 V` | 0..5 V |
| 6 | `-5..5 V` | ±5 V |
| 7 | `0..10 V` | 0..10 V |
| 8 | `-10..10 V` | ±10 V |

All 64 outputs are independent and always driven; there is no gating.

## 6. Signal Processing Pipeline

Per sample, `RandV::process` runs:

1. **Clock** — `clockTrigger.process(inputs[CLOCK_INPUT].getVoltage(), 0.1, 1.0)`; on rising edge call `randomizeVoltages()` and trigger `clockPulse(0.05)`.
2. **Slew rate** — compute `slewMs = slewFromKnob(knob)`, then `Δmax = sampleTime * 1000 / slewMs` (∞ if `slewMs == 0`).
3. **Per-cell slew** — for each of the 64 cells, step `current[i]` toward `target[i]` by at most `Δmax`, write it to `outputs[VOLT_OUTPUTS + i]`.
4. **Clock LED** — consume one sample of `clockPulse`.
5. **Lights** — every 64 samples, smooth the clock LED to the pulse state and each cyan/violet pair to `±level / range.max`.
6. **Persist** — `dataToJson` stores all 64 `target[i]` floats under the key `"values"`.

There is no filtering, no envelope, and no dependence on the sample rate other than through `args.sampleTime` in `Δmax`. The whole DSP is a pure 64-cell linear slew loop plus one Schmitt trigger.

## 7. Important Functions

### `float slewFromKnob(float knob)`

The cubic mapping `SLEW_MAX_MS * k * k * k`, shared by the parameter display and the process loop.

### `void randomizeVoltages()`

Re-rolls all 64 `target[i]` inside each row's range with `random::uniform()`. Called only on clock edges (and manually from a future UI helper, if added).

### `void process(const ProcessArgs &args) override`

The audio-thread work: clock detection, per-cell slew, output write, LED update every 64 samples.

### `json_t *dataToJson() / void dataFromJson(json_t *)`

Persist the 64 held targets under `"values"` and, on load, restore both `target[i]` and `current[i]` (so a re-opened patch shows the saved voltages immediately, not after the next clock).

### `void onReset() override`

Zeroes all 64 targets and held values.

### `void VoltageMonitor::drawLayer(const DrawArgs &args, int layer)`

Layer-1 overlay that draws the 8 × 8 grid of bar graphs: a track, a value bar coloured accent (positive) or violet (negative), a zero line, and a numeric readout per cell (`%.2f` normally, `%.1f` for |v| ≥ 9.995 V so it stays in the cell). In the module browser (when `module == nullptr`) it draws a deterministic demo pattern using `((i * 37) % 64) / 63` so the grid is not empty.

### `void SlewReadout::drawLayer(const DrawArgs &args, int layer)`

Small layer-1 text widget under the SLEW knob showing `ms/V` (one decimal below 10 ms/V, integer above), sourced from the current parameter value.

### `void RandVPanel::draw(const DrawArgs &args)`

The static art: `agmm::panelBase(vg, w, h, "RANDV")`, the CLOCK and SLEW `agmm::cell`s, the SLEW readout `agmm::screen`, the two section headers (`OUTPUTS` above the 8 × 8 jack grid, `MONITOR` above the screen), the 1..8 column labels on both grids, the eight per-row tinted `agmm::plate`s with their range labels, and finally the monitor `agmm::bezel` + `agmm::screen`.

## 8. Mathematical Implementation

### Random target per cell

$$
t_i \sim \text{Unif}\left(\text{range}_{i / 8}.\text{min},\ \text{range}_{i / 8}.\text{max}\right)
$$

### Slew rate

$$
\text{slewMs} = 10^4\, k^3,\qquad \Delta_{\max} = \frac{1000\, T_s}{\text{slewMs}}\ \text{V/sample}
$$

with `T_s = args.sampleTime` and `Δmax = ∞` when `slewMs = 0`.

### Per-cell slew (linear)

$$
c_i \leftarrow c_i + \operatorname{clamp}\!\left(t_i - c_i,\ -\Delta_{\max},\ +\Delta_{\max}\right)
$$

### LED brightness per cell

$$
\begin{aligned}
b^{\text{cyan}}_i &= \max\!\left(\frac{c_i}{\text{range}_{i/8}.\text{max}},\ 0\right) \\
b^{\text{violet}}_i &= \max\!\left(-\frac{c_i}{\text{range}_{i/8}.\text{max}},\ 0\right)
\end{aligned}
$$

### Bar-graph value scaling (monitor)

For a cell in row `r`, with `bipolar = range_r.min < 0`:

$$
\text{zeroY} = \begin{cases} y + 4 + h/2 & \text{bipolar} \\ y + 4 + h & \text{unipolar}\end{cases}
$$

$$
\text{length} = \operatorname{clamp}\!\left(\frac{v}{\text{range}_r.\text{max}},\ -1,\ 1\right) \cdot \begin{cases} h/2 & \text{bipolar} \\ h & \text{unipolar}\end{cases}
$$

with `h = cellH - 16`.

## 9. Performance and Optimization

### CPU Usage

- One Schmitt trigger, one pulse generator per sample
- One cubic computation (`slewFromKnob`) per sample — cheaper to cache, but negligible at one evaluation
- 64-cell linear slew loop — the dominant cost: ~4 flops per cell, 256 flops/sample
- LED brightness smoothing every 64 samples: 128 `setBrightnessSmooth` calls / 64 samples = ~2 per sample amortised
- No trigonometric, exponential or logarithmic calls inside the per-sample path (the cubic and the JSON serialization happen elsewhere)

Rough estimate: a few hundred flops per sample. Well under 1 % CPU on a modern machine even with all 64 outputs driven.

### Memory Allocation

- `target[64]` (256 B) + `current[64]` (512 B as `double`) + `outputs[64]` + `lights[130]` — all inline, no allocation in `process()`
- Widget tree allocated once in the `RandVWidget` constructor

### Real-time Processing

- O(CELLS) = O(64) per sample, no branching besides the per-cell magnitude test
- No `isConnected` checks in the hot loop — an unpatched output is simply written and ignored by the sink
- No locks, no atomics, no `std::function` in `process()`

### Thread Safety

- All shared UI values are plain scalars written on the audio thread and read in `drawLayer`; torn reads are cosmetic
- The `RandV* module` pointer in the widgets is set once at construction and never reassigned

### Numerical Stability

- The output voltages are bounded by construction (targets are drawn inside each row's range)
- `current` is `double`, so long slews do not stall
- `Δmax = ∞` when `slewMs = 0`, handled explicitly rather than by dividing
- `setDisplayValue` clamps to `[0, SLEW_MAX_MS]` before `cbrt`, so typing a negative or huge value cannot produce a NaN
- No feedback path, so nothing can blow up

## 10. Dependencies

### Libraries/Headers

- `plugin.hpp` — Rack core
- `agmm_ui.hpp` — shared AGMM UI helpers
- `YouTubeLoad.hpp` — included first per project convention
- `GitLoad.hpp` — same
- `Knob_arcs.hpp` — knob-arc helper used by `agmm::addKnobArcs`
- `<cmath>` (`std::cbrt`, `std::fabs`, `std::fmax`, `std::fmin`), `<string>` (`string::f`), `<vector>` (transitively)

### External Classes

- `rack::Module`, `rack::ModuleWidget`, `rack::widget::TransparentWidget`
- `rack::dsp::SchmittTrigger`, `rack::dsp::PulseGenerator`, `rack::dsp::ClockDivider`
- `rack::GrayModuleLightWidget`, `MediumLight<agmm::CyanLight>`, `SmallLight`
- `rack::componentlibrary::RoundLargeBlackKnob`, `PJ301MPort`, `ScrewBlack`
- `rack::random::uniform`, `rack::string::f`, `rack::json_*`
- `agmm::panelBase`, `agmm::cell`, `agmm::screen`, `agmm::bezel`, `agmm::plate`, `agmm::sectionHeader`, `agmm::text`
- `agmm::accent`, `agmm::violet`, `agmm::dim`, `agmm::textCol`, `agmm::withA`, `agmm::ALIGN_C`
- `agmm::addYouTubeLink`, `agmm::addGitLink`, `agmm::addKnobArcs`

## 11. Summary

`RandV` is a 40 HP 8 × 8 random voltage field. Each rising clock edge re-rolls all 64 held targets inside their row's pre-wired range — from `0..1 V` through `±10 V` in eight steps — and a global SLEW knob with a cubic taper (0 … 10000 ms/V) slews every cell linearly toward its new target at the same rate. `double` precision on the held value keeps long slews moving; a 50 ms pulse and 64-sampled LED smoothing drive the per-cell cyan/violet indicator pair and the clock LED.

The panel is pure AGMM kit: a tinted plate per row carrying the range label, an 8 × 8 jack grid with per-column numbers, the SLEW readout and the CLOCK cell on the left, and a bezelled 8 × 8 monitor screen with a track, a signed bar, a zero line and a numeric readout per cell. The held targets are saved in the patch under `"values"`, and `onReset()` zeroes everything.

The DSP is a pure 64-cell linear slew loop plus one Schmitt trigger — no filtering, no stateful feedback, no allocation, no locks. That makes `RandV` both cheap and predictable: what comes out of any jack is exactly the last clocked target, approached at a rate the user can read off the knob in ms/V, and visible per-cell on both the LED and the screen at a glance. It is the one random module you can patch to every destination on the rack without thinking about it.