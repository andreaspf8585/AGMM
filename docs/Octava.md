<!--
AGMM AUTOMATIC DOCUMENTATION
Source: Octava.cpp
-->

# Octava

## 1. Overview

`Octava` is an 8 HP polyphonic octave shifter. Its job is deliberately narrow: it adds or subtracts whole octaves (or any fraction of one, when quantize is off) to a polyphonic 1 V/oct pitch signal, per channel. Where most pitch processors multiply a CV or resample an audio-rate signal, `Octava` simply sums a knob and a CV *shift* onto the incoming 1 V/oct value — the cleanest way to transpose notes without touching timbre.

The design idea is that the knob and the CV *together* form the shift, the sum is clamped to ±4 octaves, and the knob itself is drawn at `knob + CV of channel 1`, so it visibly rotates when a CV pushes the pitch away from the stored setting. The stored parameter is never overwritten by the CV — patches keep the user's own knob value.

`Octava` is a small module with a small panel kit, but it still uses the shared AGMM UI helpers, the same 8 HP layout conventions, and the same display/knob architecture as the larger AGMM modules. The implementation is short and self-contained: one module struct, three widgets, one model registration.

Key features:
- Polyphonic 1 V/oct transpose, per channel
- Octave knob −4 … +4, snapped by default
- CV input (1 V = 1 octave) added on top of the knob
- Sum clamped to ±4 octaves
- "Quantize shift to whole octaves" context-menu option (default on)
- Knob rotates with `knob + CV` so the on-screen position matches the audible pitch
- Display: shift readout, mode chips, 9-step octave ladder, IN/OUT voltages
- Channel count = `max(V/OCT channels, CV channels, 1)`; mono inputs broadcast
- Pure CV transposer — no audio, no filtering, no state

## Module Screenshot

![Octava VCV Rack Module](images/Octava.png)

## 2. Architecture

### Main Classes

- `Octava` — Rack module class inheriting from `rack::Module`
- `agmm::OCPanel` — static art: base panel, display bezel, knob plate with 9 ticks, I/O row
- `agmm::OCDisplay` — 96×128 screen: header, big shift value, chips, octave ladder, IN/OUT voltages
- `agmm::OctKnob` — `RoundBigBlackKnob` subclass that overlays the drawn position with `knob + CV` and re-applies its rotation every frame
- `OctavaWidget` — `ModuleWidget` that assembles the panel, display, knob and jacks, and appends the context menu

### Inheritance

- `Octava` inherits from `rack::Module`
- `OCPanel` inherits from `rack::widget::TransparentWidget`
- `OCDisplay` inherits from `rack::widget::TransparentWidget`
- `OctKnob` inherits from `rack::componentlibrary::RoundBigBlackKnob`
- `OctavaWidget` inherits from `rack::app::ModuleWidget`

### Linkage

The module class lives at namespace scope (it is one of the two symbols the file exports, along with `modelOctava`). All UI helpers live in an anonymous namespace so their names cannot clash with other module files in the same plugin library. Only `modelOctava` has external linkage.

### Constants

All layout values are `static const float` at file scope.

| Name | Value | Meaning |
|------|-------|---------|
| `OC_W` | `RACK_GRID_WIDTH * 8` = 120 | panel width (8 HP) |
| `OC_H` | `RACK_GRID_HEIGHT` = 380 | panel height |
| `OC_DX` / `OC_DY` | 12 / 36 | display origin |
| `OC_DW` / `OC_DH` | 96 / 128 | display size |
| `OC_KNOB_CX` | 60 | knob centre X |
| `OC_KNOB_TOP` | 176 | knob plate top |
| `OC_KNOB_W` / `OC_KNOB_H` | 96 / 74 | knob plate size |
| `OC_KNOB_CY` | `OC_KNOB_TOP + 46` = 222 | knob centre Y |
| `OC_TICK_R0` / `OC_TICK_R1` | 23 / 27 | tick-mark radii |
| `OC_ANGLE` | `0.75π` | knob sweep, ±135° |
| `OC_IO_HDR_Y` | 258 | "I / O" header Y |
| `OC_IO_TOP` | 266 | I/O cell top |
| `OC_IO_W` / `OC_IO_H` | 34 / 52 | I/O cell size |
| `OC_IO_X[3]` | `{24, 60, 96}` | I/O cell X positions |
| `OC_IO_Y` | `OC_IO_TOP + 31` = 297 | jack centre Y |
| `OC_RANGE` | 4 | shift clamp, ±4 octaves |

### State

| Group | Storage |
|-------|---------|
| Params | `OCT_PARAM` only |
| Inputs | `PITCH_INPUT`, `CV_INPUT` |
| Outputs | `PITCH_OUTPUT` |
| Menu option | `quantize` (bool, default `true`) |
| Shared with UI | `dispCv`, `dispShift`, `dispIn`, `dispOut`, `dispCh`, `dispCvConnected` |

The display fields are written by the audio thread and read by the widgets for cosmetic purposes only; torn reads cannot affect audio.

## 3. DSP Theory

### Shift equation

For each channel `c`, the shift in octaves is

$$
s_c = \begin{cases}
\operatorname{clamp}\!\left(\operatorname{round}(\text{knob}) + \operatorname{round}(\text{CV}_c), -4, +4\right) & \text{quantize on}\\
\operatorname{clamp}\!\left(\text{knob} + \text{CV}_c, -4, +4\right) & \text{quantize off}
\end{cases}
$$

and the output is

$$
\text{OUT}_c = \text{IN}_c + s_c
$$

where `IN` and `OUT` are 1 V/oct pitch CVs and `CV` is the octave-shift CV (1 V = 1 octave).

### Channel count

The output channel count is

$$
n = \max(1,\ \text{V/OCT channels},\ \text{CV channels})
$$

`getPolyVoltage(c)` broadcasts a single-channel input to every channel, so a mono `V/OCT` or `CV` is fine. `setChannels(n)` on the output publishes the count downstream.

### Quantize

Rounding is applied *after* reading the knob and *per channel* on the CV: it is a property of the shift, not of the parameter. With quantize on, the stored knob value is still snapped at the source by `paramQuantities[OCT_PARAM]->snapEnabled = true` (so it moves in integer octaves); with quantize off, the knob parameter itself becomes continuous and the CV is added without rounding.

### Knob position

The knob is drawn at

$$
\theta = \operatorname{rescale}\!\left(s_1,\ -4,\ +4,\ -135^\circ,\ +135^\circ\right)
$$

where `s_1` is the shift for channel 1. Because `s_1` already contains the CV term (and quantize state), the knob *visibly* reflects both the user's setting and any CV modulation. The stored parameter never changes when the CV moves.

### Ladder

The display's 9-step ladder is drawn from the centre outward: if `s > 0` the bars from `0` to `+s` are lit in the accent colour; if `s < 0` the bars from `0` to `s` are lit in violet. The centre bar is always drawn with a warm underline. A fine position marker — a 1.5 px white line — is placed continuously even when quantize is on, so a fraction can be read at a glance.

## 4. Parameters and Controls

### Knob

| Parameter | Min | Max | Default | Snap | Unit |
|-----------|-----|-----|---------|------|------|
| `OCT_PARAM` ("OCTAVE") | −4 | +4 | 0 | yes (when quantize on) | oct |

The knob is created as `OctKnob : RoundBigBlackKnob`, with `minAngle = -0.75π` and `maxAngle = +0.75π`, giving a 270° sweep.

### Context menu

- **"Visit my youtube channel!"** — from `agmm::addYouTubeLink(menu)`
- **"Visit my git repo!"** — from `agmm::addGitLink(menu)`
- **"Quantize shift to whole octaves"** — checkable, default on; toggles `module->quantize` and also flips `paramQuantities[OCT_PARAM]->snapEnabled`

## 5. Inputs and Outputs

### Inputs

| Name | Type | Range | Description |
|------|------|-------|-------------|
| `PITCH_INPUT` | Pitch CV | 1 V/oct, poly | Pitch to be transposed |
| `CV_INPUT` | CV | poly, 1 V = 1 octave | Octave-shift modulation |

### Outputs

| Name | Type | Range | Description |
|------|------|-------|-------------|
| `PITCH_OUTPUT` | Pitch CV | 1 V/oct, poly | `PITCH_INPUT + shiftFor(knob, CV)` per channel |

### Bypass

`configBypass(PITCH_INPUT, PITCH_OUTPUT)` means "bypass" routes the input through unchanged (shift = 0).

## 6. Signal Processing Pipeline

Per sample, `Octava::process` runs:

1. **Read knob** — `params[OCT_PARAM].getValue()` (already snapped when quantize is on).
2. **Channel count** — `ch = max(1, max(chP, chC))`, `setChannels(ch)` on the output.
3. **Loop per channel** — `in = getPolyVoltage(c)`, `cv = getPolyVoltage(c)`, `out = in + shiftFor(knob, cv)`, `setVoltage(out, c)`.
4. **Display capture** — for channel 0 only, store `dispCv`, `dispIn`, `dispOut`, `dispShift`.
5. **Display state** — set `dispCh`, `dispCvConnected` from `inputs[CV_INPUT].isConnected()`.

There is no state, no filtering, no smoothing, and no stateful DSP. Every sample is a pure function of the current knob, the two inputs, and the quantize flag.

## 7. Important Functions

### `float shiftFor(float knob, float cv) const`

The DSP core. Rounds (`std::round`) both arguments when `quantize` is on, sums them, and clamps the result to `[-OC_RANGE, +OC_RANGE]`.

### `void setQuantize(bool q)`

Sets `quantize` and mirrors the flag onto `paramQuantities[OCT_PARAM]->snapEnabled`, so the knob snaps exactly when the shift quantizes.

### `void process(const ProcessArgs &args) override`

The only audio-thread work: reads the knob, computes the channel count, runs the per-channel transpose, publishes the output, and copies channel 1 into the display fields.

### `json_t *dataToJson() / void dataFromJson(json_t *)`

Persist `quantize` in the patch under the key `"quantize"`. The restore path defaults to `true` if the key is missing, so old patches (and the module browser) get the shipped default.

### `void OctKnob::step()`

Called every frame. Recomputes the rotation from `shownValue()` (which is `shiftFor(pq->getValue(), oct->dispCv)`), applies it to the transform, and marks `fb->dirty` only when the angle actually changed so the knob does not repaint every frame when idle.

### `void OctKnob::drawLayer(const DrawArgs &args, int layer)`

Layer-1 overlay that re-paints the tick marks in accent/violet/warm according to the shown value, so the knob looks like the octave ladder on the display.

### `void OCDisplay::drawLayer(const DrawArgs &args, int layer)`

Layer-1 overlay that draws (top to bottom) the SHIFT/OCT labels, the large `%+d` or `%+.2f` value, the three chips (`CH n`, `QNT`/`CNT`, `CV`), the 9-step ladder with fine marker and `−4 / 0 / +4` scale labels, and the `IN ±x.xxV` / `OUT ±x.xxV` readouts. In the module browser (when `module == nullptr`) it shows demo values `shift = 2`, `vin = 0.25`, `vout = 2.25`, `ch = 4`, `quant = true`, `cvOn = true`.

## 8. Mathematical Implementation

### Shift (quantized)

$$
s = \operatorname{clamp}\!\left(\operatorname{round}(k) + \operatorname{round}(v), -4, +4\right)
$$

### Shift (continuous)

$$
s = \operatorname{clamp}\!\left(k + v, -4, +4\right)
$$

### Output

$$
\text{OUT}_c = \text{IN}_c + s_c
$$

### Knob angle

$$
\theta = -135^\circ + 270^\circ \cdot \frac{s_1 + 4}{8} = \operatorname{rescale}(s_1, -4, 4, -135^\circ, +135^\circ)
$$

### Tick angle (static art)

For tick index `i ∈ [0, 8]`:

$$
\alpha_i = -\tfrac{3\pi}{4} + \tfrac{3\pi}{2} \cdot \frac{i}{8} = -\tfrac{3\pi}{4} + \tfrac{3\pi}{16}\, i
$$

Ticks are drawn at radius `[OC_TICK_R0, OC_TICK_R1]` for `i ≠ 4`, and `[OC_TICK_R0, OC_TICK_R1 + 2]` for the centre tick.

### Ladder lighting

Let `idx = clamp(round(s) + 4, 0, 8)`. The bar `i` is lit when:

$$
\begin{cases}
4 \le i \le \text{idx} & \text{idx} \ge 4 \\
\text{idx} \le i \le 4 & \text{idx} < 4
\end{cases}
$$

### Fine marker

$$
x_{\text{marker}} = x_0 + \frac{c_w}{2} + (s + 4)\cdot p
$$

with `x0 = 7.5`, `cw = 8`, `p = 9` px per octave.

## 9. Performance and Optimization

### CPU Usage

- One knob read, one channel-count reduction, and `ch` iterations of `getPolyVoltage → add → setVoltage` per sample
- `shiftFor` does two `std::round` and one `clamp` per channel — trivial
- Display writes happen only for channel 0
- Widget `step()` runs once per frame (not per sample) and only rebuilds the transform when the angle changed

Rough estimate: a handful of flops per sample per channel. `Octava` is one of the lightest modules in the plugin.

### Memory Allocation

- No buffers
- No allocation in `process()`
- The only allocation is the widget tree, built once in the `OctavaWidget` constructor

### Real-time Processing

- O(channels) per sample
- No branches on `isConnected` inside the loop; both input reads are unconditional (an unconnected input returns `getPolyVoltage = 0`, so the shift degenerates to `knob` as expected)
- No locks, no atomics, no `std::function` in the audio path

### Thread Safety

- `quantize` is a single `bool`, toggled from the UI. Reading a single byte is atomic on every platform Rack supports; the worst case is a one-sample difference between "snap" and "continuous".
- The `disp*` fields are written on the audio thread and read on the UI thread purely for display; they are documented to be cosmetic and may tear.

### Numerical Stability

- `shiftFor` clamps to ±4 before it ever reaches the output, so a user cannot produce an out-of-range pitch by riding the CV
- Rounding is `std::round`, so `-2.5` goes to `-3`, matching audio-engineer expectations rather than `floor`
- No state, no accumulators, no drift

## 10. Dependencies

### Libraries/Headers

- `YouTubeLoad.hpp` — included first per project convention (pulls in the shared helpers transitively)
- `GitLoad.hpp` — same
- `plugin.hpp` — Rack core
- `agmm_ui.hpp` — shared AGMM UI helpers
- `<cmath>` — `std::round`, `std::fabs`, `std::sin`, `std::cos`, `std::fmod`
- `<cstdio>` — `snprintf` in the display layer
- `<algorithm>` — `std::min`, `std::max` in `process`

### External Classes

- `rack::Module`, `rack::ModuleWidget`, `rack::widget::TransparentWidget`
- `rack::componentlibrary::RoundBigBlackKnob`, `DarkPJ301MPort`, `ScrewBlack`
- `agmm::panelBase`, `agmm::bezel`, `agmm::screen`, `agmm::cell`, `agmm::chip`, `agmm::sectionHeader`, `agmm::text`, `agmm::textWidth`
- `agmm::accent`, `agmm::violet`, `agmm::warm`, `agmm::bright`, `agmm::dim`, `agmm::withA`, `agmm::ALIGN_L/C/R`
- `rack::math::clamp`, `rack::math::rescale`

## 11. Summary

`Octava` is a small, focused module that does exactly one thing: it transposes a polyphonic 1 V/oct pitch CV by a shift made of a snapped octave knob plus an octave CV (1 V = 1 octave), clamped to ±4 octaves. Everything else is presentation.

The panel is 8 HP and reuses the shared AGMM kit: a bezelled 96×128 screen, a single 46 px knob plate with nine tick marks, and a three-cell I/O row. The screen shows the current shift (as an integer when quantizing, or two decimals when not), three state chips (`CH n`, `QNT`/`CNT`, `CV`), a nine-step octave ladder with a fine position marker, and the input/output voltages. The knob is an `OctKnob` that overlays the drawn angle with `knob + CV of channel 1`, so the user always sees the *effective* shift even when a CV is moving the pitch. The stored parameter never changes because of a CV.

The only state the module carries across samples is the `quantize` flag (default on, saved in the patch). The DSP is a pure function: `out = in + clamp(quantize ? round(knob) + round(cv) : knob + cv, -4, +4)`. There are no buffers, no filters, no allocations in `process()`, and no locks; the whole thing is O(channels) per sample and O(1) in memory beyond the widget tree. That makes `Octava` one of the cheapest modules in the plugin and a good building block for larger patches that need clean, consistent octave transposition without timbral side effects.