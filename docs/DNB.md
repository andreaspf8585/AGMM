# DNB

## 1. Overview

`DNB` is an 80 HP jungle / drum & bass percussion generator for VCV Rack 2. It is **not** a sample player: every sound is synthesized, including the three classic break voices (`AMEN`, `THINK`, `APACH`), which are drum-synth interpretations of the original recordings rather than samples.

The module contains:
- a 15-lane drum machine with per-lane pitch, level, mute/solo, trigger input, V/oct input and live pitch CV,
- a deterministic bar generator driven by style, density, chaos, swing, humanization and drift,
- a transport that runs from an internal clock or an external clock at 1/4, 1/8, 1/16 or 24 PPQN,
- a master section with state-variable filter, bit crush, parallel compression, dub delay, DC blocking and soft limiting,
- a large live display showing the bar grid, waveform, spectrum, style name and meters.

The engine (`dnb::Engine`) is pure C++11 with no Rack dependency, so it can be tested outside Rack. The Rack-facing code lives in `DNB.cpp`, while the panel, live visualizations and style selector live in `DnbView.hpp`.

Key features:
- 15 synthesized drum lanes: 3 break voices, kick, snare, ghost snare, hi-hat, rimshot, dub percussion, conga, bongo, shaker, metallic hit, glitch percussion and reverse cymbal
- Style system grouped by family, with previous / next / random style buttons and CV control
- Deterministic bar generation: the same seed and bar number always produce the same bar; turning knobs morphs that bar instead of re-rolling it
- Chaos-based slice rearrangement, density-based note removal/addition, retrigger counts, swing, human micro-timing, pitch drift
- Freeze, stutter and mutate performance controls
- Per-lane trigger replacement, V/oct tracking and live pitch CV
- External clock with automatic resolution detection and 24 PPQN support
- 80 HP panel with bar grid, waveform, spectrum and meters

## Module Screenshot

![DNB VCV Rack Module](images/DNB.png)

## 2. Architecture

### Main Classes

- `DNB` — Rack module class inheriting from `rack::Module`
- `dnb::Engine` — the entire sound engine, clock and breakbeat generator (no Rack dependencies)
- `dnb::Voice` — one synthesized drum voice per lane
- `dnb::Svf` — topology-preserving state-variable filter
- `dnb::Rng` — xorshift32 random number generator
- `dnb::Edge` — rising-edge detector with 0.1 V / 1 V hysteresis
- `DnbPanel` — static panel artwork drawn by `dnbview::drawPanel`
- `DnbDisplay` — live visualizations drawn on the light layer
- `DnbStyleSelector` — click zones for the style screen (arrows step, name opens the menu)
- `DNBWidget` — Rack module widget

### Inheritance

- `DNB` inherits from `rack::Module`
- `dnb::Engine` is a standalone struct held by value inside `DNB`
- `DnbPanel` and `DnbDisplay` inherit from `widget::TransparentWidget`
- `DnbStyleSelector` inherits from `widget::OpaqueWidget`
- `DNBWidget` inherits from `ModuleWidget`

### Structures

- `dnb::BreakMap` — 32-slice hit maps for the three synthesized breaks; stores velocity strings for kick, snare and cymbal, plus pitch/decay/drive/tone parameters
- `dnb::Voice` — per-lane voice state: type, sample rate, phase accumulators, envelopes, filter state, glitch state, RNG
- `dnb::Cell` — one step of one lane: velocity, micro-timing delay, pitch offset, break slice, retrigger count, “moved” flag
- `dnb::Controls` — all control values passed from the module to the engine
- `dnb::Inputs` / `dnb::Outputs` — per-sample input and output bundles
- `dnb::Engine::Pending` — queued hit event used for micro-timing and retriggers

### State (grouped)

| Group | Storage |
|-------|---------|
| Parameters | 15 × pitch, 15 × level, 15 × on/off, run, clock resolution, tempo, stutter, style, density, chaos, swing, human, drift, freeze, mutate, filter, crush, comp, master |
| Transport | `int step`, `int bar`, `double internalCount`, `double stepLen`, `double sinceStep`, `double sinceClock`, `double period`, `double subTimer`, `int subLeft`, `int pulseCount`, `int lastRes`, `bool wasExternal` |
| Generator | `uint32_t seed`, `int patternBar`, `bool dirty`, `int genStyle`, `float genParams[5]`, `bool stutterWas`, `int stutterStep` |
| Grid | `Cell grid[LANES][STEPS]` |
| Voices | `Voice voices[LANES]` |
| Queue | `Pending queue[192]` |
| Edges | `Edge clockEdge, resetEdge, mutateEdge, trigEdge[LANES]` |
| Per-lane runtime | `float ratio[LANES]`, `float gain[LANES]`, `float octaves[LANES]`, `float trigTime[LANES]`, `float meter[LANES]` |
| Effects / master | `std::vector<float> delayLine`, `int delayPos`, `float delayTime`, `float delayLp`, `Svf filterL`, `Svf filterR`, `int filterMode`, `float compEnv`, `float crushL`, `float crushR`, `float crushPhase`, `float dcInL`, `float dcInR`, `float dcOutL`, `float dcOutR` |
| Display | `float wave[WAVE_COLS]`, `float spec[SPEC_SIZE]`, `int specPos`, `int waveCol`, `float bpmShown` |
| RNG | `Rng hitRng` |

### Linkage and isolation

Unlike `AMB` and `AMB_MINI`, `DNB.cpp` does not wrap its symbols in an anonymous namespace. The engine, voices, view helpers and style tables live in the `dnb` namespace inside `DnbEngine.hpp` and `DnbStyles.hpp`, while the Rack module itself is the exported `modelDNB`. The module includes `DnbEngine.hpp` and `DnbView.hpp`; all engine symbols are therefore shared by the module and the view code.

## 3. DSP Theory

### Transport

The engine maintains a 16th-note grid of `STEPS` steps per bar. In internal-clock mode the step length is:

$$
\text{stepLen} = \frac{f_s \cdot 60}{\text{BPM} \cdot 4}
$$

so one bar is 16 steps. When an external clock is connected, the engine measures the clock period and derives the step length from the selected resolution:

| Resolution | Pulses per quarter | Multiplier |
|------------|-------------------|------------|
| 1/4 note | 1 | 4 |
| 1/8 note | 2 | 2 |
| 1/16 note | 4 | 1 |
| 24 PPQN | 24 | 1/6 |

The transport also supports reset, stutter and freeze. A reset restarts the bar and the step counter; a stutter holds the current step and retriggers its hits; freeze holds the generated bar while the transport continues.

### Pattern generation

The bar is generated deterministically from `seed` and `patternBar`. The RNG sequence depends only on those two values and is consumed in a fixed order, so changing a musical parameter morphs the same bar rather than generating a new one.

Generation steps:
1. Read the active style (`dnb::Style`) and decide whether the current bar is a fill bar (`(patternBar & 3) == 3`).
2. Build an 8-entry source mapping that optionally rearranges the bar in chunks of two 16ths, with probability driven by `chaos * chopBias`.
3. For each lane, choose either a break line or a style part line.
4. For each step, compute drop / add / retrigger / timing / velocity / pitch random values in a fixed order.
5. Apply density: below 50 % remove notes; above 50 % add notes using per-lane weights.
6. Apply chaos retriggers and slice movement.
7. Apply swing, human timing, human velocity and drift pitch.

The generated grid is stored in `grid[LANES][STEPS]`; each cell carries velocity, micro-timing delay, pitch offset, break slice, retrigger count and a “moved” flag.

### Voices

All 15 lanes share the same `Voice` class, but the synthesis method depends on `type`.

**Break voices (`AMEN`, `THINK`, `APACH`)**
- A break voice reads a 32-slice hit map (`BreakMap`) containing separate kick, snare and cymbal velocity strings.
- A trigger at slice `s` only retriggers the drums present at that slice; the other components continue ringing.
- Kick: sine oscillator with pitch envelope `env[3]`, amplitude envelope `env[0]`.
- Snare: sine plus band-passed noise.
- Cymbal: high-passed noise plus two square oscillators.
- The mix is driven through `tanh(drive * mix) / tanh(drive)` and then a one-pole tone control (`toneHz`) that gives each break its own record colour.

**Individual drum voices**
- `KICK`: sine body with pitch envelope plus noise transient, soft-clipped with `tanh`.
- `SNARE`: two sine tones plus two band-passed noise filters.
- `GHOST`: quiet sine plus band-passed noise.
- `HAT`: high-passed noise with a very short envelope.
- `RIM`: short metallic click built from sine and noise.
- `DUB`: three-oscillator metallic hit with a delay-like ring time derived from the step length.
- `CONGA` / `BONGO`: sine body with a second harmonic and a noise transient; every third stroke is muted / higher.
- `SHAKER`: band-passed noise with a fast attack.
- `METAL`: FM sine with a square modulator.
- `GLITCH`: sample-and-hold noise ring-modulated by a square; the fragment repeats a random number of times inside the hit.
- `REVCYM`: reverse cymbal built from a metallic oscillator bank plus noise, with a cubic swell envelope before the hit.

### Envelopes and filters

The voice envelope coefficient is:

$$
\text{dec} = e^{-1/(\tau f_s)}
$$

where `tau` is the decay time in seconds. A voice is considered active while its largest envelope exceeds a small threshold.

The state-variable filter (`dnb::Svf`) uses the topology-preserving transform:

$$
g = \tan\!\left(\frac{\pi f_c}{f_s}\right), \quad
k = \frac{1}{Q}, \quad
a_1 = \frac{1}{1 + g(g + k)}, \quad
a_2 = g a_1, \quad
a_3 = g a_2
$$

and updates:

$$
v_3 = v_0 - ic_2, \quad
v_1 = a_1 ic_1 + a_2 v_3, \quad
v_2 = ic_2 + a_2 ic_1 + a_3 v_3
$$

with `bp = v1`, `lp = v2`, `hp = v0 - k v1 - v2`. The filter is retuned every 16 samples inside each voice.

### Master section

The master section contains:
- a stereo state-variable filter whose mode depends on the sign of `FILTER` (left of centre = low-pass, right = high-pass),
- a bit-crush stage with a phase accumulator,
- a parallel compressor with an envelope follower,
- a dub delay line with a low-pass in the feedback path,
- a DC blocker,
- a soft limiter.

The master controls are `FILTER`, `CRUSH`, `COMP` and `MASTER`.

### Clock and edge detection

`dnb::Edge` implements Rack-style rising-edge detection with hysteresis:

- when high, the edge falls below 0.1 V,
- when low, the edge rises above 1 V and emits a trigger.

This is used for clock, reset, mutate and per-lane trigger inputs.

### RNG

`dnb::Rng` is xorshift32 with a seed that is never zero. The engine seed is initialized from `random::u32() | 1u` and can be persisted with the patch. `mutate()` derives a new seed from the old one and marks the grid dirty, so the next bar is a new variation.

## 4. Parameters and Controls

### Per-lane parameters (×15)

| Parameter | Min | Max | Default | Description |
|-----------|-----|-----|---------|-------------|
| `PITCH_PARAM` | −24 | +24 | 0 | Lane pitch in semitones |
| `LEVEL_PARAM` | 0 | 1 | 0.8 | Lane level |
| `ON_PARAM` | 0 / 1 | — | 1 | Muted / On switch |

The lane pitch is added to the V/oct input and to the live pitch CV. The live pitch input maps −5 V … +5 V to the full −24 … +24 semitone knob range.

### Global parameters

| Parameter | Min | Max | Default | Description |
|-----------|-----|-----|---------|-------------|
| `RUN_PARAM` | 0 / 1 | — | 1 | Stopped / Running |
| `RES_PARAM` | 0 | 3 | 2 | Clock input resolution: 1/4, 1/8, 1/16, 24 PPQN |
| `TEMPO_PARAM` | 60 | 220 | 170 | Internal tempo in BPM, snapped |
| `STUTTER_PARAM` | Button | — | — | Hold to stutter the current step |
| `STYLE_PARAM` | 0 | styleCount − 1 | 0 | Style selection |
| `PREV_PARAM` | Button | — | — | Previous style |
| `NEXT_PARAM` | Button | — | — | Next style |
| `RANDOM_PARAM` | Button | — | — | Random style (never the current one) |
| `DENSITY_PARAM` | 0 | 1 | 0.5 | Density; 50 % = pattern as written |
| `CHAOS_PARAM` | 0 | 1 | 0.25 | Rearrange and retrigger |
| `SWING_PARAM` | 0 | 1 | 0.15 | Swing amount |
| `HUMAN_PARAM` | 0 | 1 | 0.15 | Micro-timing and velocity variation |
| `DRIFT_PARAM` | 0 | 1 | 0.1 | Pitch variation per hit |
| `FREEZE_PARAM` | 0 / 1 | — | 0 | Evolving / Frozen bar |
| `MUTATE_PARAM` | Button | — | — | New variation |
| `FILTER_PARAM` | −1 | +1 | 0 | Master filter: left = LP, right = HP |
| `CRUSH_PARAM` | 0 | 1 | 0 | Bit crush |
| `COMP_PARAM` | 0 | 1 | 0.3 | Parallel compression |
| `MASTER_PARAM` | 0 | 1 | 0.8 | Mix level |

### Buttons and lights

- `PREV`, `NEXT`, `RANDOM`, `MUTATE` are momentary buttons with associated flash lights.
- `RUN_LIGHT`, `STUTTER_LIGHT`, `FREEZE_LIGHT`, `MUTATE_LIGHT` show the corresponding state.
- Each lane has an `ON_LIGHT` whose brightness follows the lane meter when the lane is on.

### Menu

The context menu provides:
- a grouped style menu (families → styles),
- random style,
- “Set tempo to the style’s typical BPM”,
- “Patched voice outputs leave the mix” (`removePatched`),
- “Reset to step 1”,
- “New variation (mutate)”,
- YouTube and Git links from `agmm_ui.hpp`.

## 5. Inputs and Outputs

### Inputs

| Name | Type | Range | Description |
|------|------|-------|-------------|
| `CLOCK_INPUT` | Clock | 0..10 V | External clock |
| `RESET_INPUT` | Gate | 0..10 V | Reset transport |
| `CHAOS_INPUT` | CV | 0..10 V | Added to the chaos knob |
| `STUTTER_INPUT` | Gate | 0..10 V | > 1 V stutters (OR with the button) |
| `MUTATE_INPUT` | Trigger | 0..10 V | New variation |
| `FREEZE_INPUT` | Gate | 0..10 V | > 1 V freezes the bar (OR with the button) |
| `STYLE_INPUT` | CV | 0..10 V | 0–10 V spans all styles, added to the style knob |
| `TRIG_INPUT` ×15 | Trigger | 0..10 V | Replaces the lane’s pattern with the external trigger |
| `VOCT_INPUT` ×15 | CV | ±10 V | 1 V/oct pitch added to the pitch knob |
| `LIVE_INPUT` ×15 | CV | −5..+5 V | Moves the lane pitch knob over its full range |

### Outputs

| Name | Type | Range | Description |
|------|------|-------|-------------|
| `CLOCK_OUTPUT` | Trigger | 0 / 10 V | 1/16 clock |
| `BAR_OUTPUT` | Trigger | 0 / 10 V | Bar start |
| `LEFT_OUTPUT` | Audio | ±5 V | Mix left |
| `RIGHT_OUTPUT` | Audio | ±5 V | Mix right |
| `TRIG_OUTPUT` ×15 | Trigger | 0 / 10 V | Lane pattern trigger |
| `VOICE_OUTPUT` ×15 | Audio | ±5 V | Lane audio |

### Lights

- `ON_LIGHT` ×15 — lane on / meter.
- `RUN_LIGHT`, `STUTTER_LIGHT`, `FREEZE_LIGHT`, `MUTATE_LIGHT`.
- `PREV_LIGHT`, `NEXT_LIGHT`, `RANDOM_LIGHT` — button flash indicators.

## 6. Signal Processing Pipeline

Per sample, `dnb::Engine::process(in, controls, out)` runs approximately:

1. **Transport** — advance the internal or external clock, detect reset, update `stepLen`, `sinceStep`, `sinceClock`, `period` and sub-step counters.
2. **Pattern advance** — on a step boundary, advance `step`; on a bar boundary, update `patternBar`, increment `bar`, mark the grid dirty and set `barPulse`.
3. **Generation** — if `needsGenerate(controls)` is true, rebuild the grid from `seed` and `patternBar`.
4. **Queue** — convert the current step’s cells into pending hits, including retrigger counts, swing delay, human delay and pitch drift. Stutter holds the current step.
5. **Fire** — pop due hits from the queue and call `Voice::trigger`.
6. **Voice rendering** — each active voice produces one sample using its oscillator/filter/envelope network.
7. **Lane routing** — per-lane gain, level, mute and `removePatched` determine how much of each voice reaches the mix and the lane output.
8. **Master chain** — sum the mix, then apply the state-variable filter, bit crush, parallel compression, dub delay, DC blocker and soft limiter.
9. **Meters and display** — update `meter[LANES]`, the bar waveform (`wave`), the spectrum (`spec`) and `bpmShown`.

The exact order inside the master chain is visible in the engine fields but not fully reproduced in the excerpt above; the master section is a serial chain of the stages listed in §3.

## 7. Important Functions

### `void DNB::process(const ProcessArgs &args)`

Rack wrapper:
- updates the engine sample rate (returns immediately if unchanged),
- handles the reset request,
- debounces and processes the mutate, previous, next and random buttons,
- reads controls every 16 samples (or immediately after a reset),
- reads live pitch CV every sample,
- builds `dnb::Inputs` and `dnb::Outputs`,
- calls `engine.process(in, controls, out)`,
- writes all outputs,
- updates lights every 16 samples.

### `void DNB::readControls()`

Copies all Rack parameters into `dnb::Controls`:
- per-lane pitch, level and on/off,
- run, clock resolution, tempo, style (knob plus style CV),
- density, chaos (knob plus CV, rounded to 1 %),
- swing, human, drift, filter, crush, comp, master,
- `removePatched`.

### `void DNB::readLive()`

For each lane with a connected `LIVE_INPUT`:
- reads the voltage,
- clamps it to −5 … +5 V,
- maps it to −24 … +24 semitones,
- writes the pitch parameter so the knob visibly turns,
- writes the same value into `controls.pitch[i]`.

### `void dnb::Engine::generate(const Controls &c)`

Builds one bar:
- selects the style,
- decides fill vs. normal,
- builds the 8-chunk source mapping for chaos rearrangement,
- fills each lane’s cells with velocity, delay, pitch offset, slice, retrigger count and “moved” flag,
- applies density, swing, humanization and drift,
- stores `genStyle` and `genParams` so that unchanged parameters do not trigger regeneration.

### `void dnb::Engine::advance(const Controls &c, bool silent)`

Moves the play position:
- increments `step` modulo `STEPS`,
- on a bar boundary updates `patternBar` and `bar`,
- regenerates the grid when needed,
- resets `sinceStep`, sets `clockPulse` and `barPulse`,
- handles stutter by holding `stutterStep`,
- converts the current step’s cells into queued hits with retriggers, swing and human timing.

### `void dnb::Engine::processClock(const Inputs &in, const Controls &c)`

Handles both internal and external clocking:
- computes the internal step length from BPM,
- detects external clock presence,
- measures the external period and derives `stepLen` from the selected resolution,
- handles reset and sub-step clock divisions,
- advances the transport when running.

### `void dnb::Voice::trigger(float v, float ratio, float knobRatio, int slice, bool accent, float stepSec)`

Starts a voice hit:
- stores velocity, pitch ratio, hit ratio and time,
- for break voices, only retriggers the components present at the slice,
- for individual voices, sets the appropriate envelopes, filter frequencies, lengths and variants,
- applies the “higher pitch, shorter hit” scaling `1 / sqrt(ratio)` to envelope times.

### `void dnb::Voice::process(float knobRatio)`

Renders one sample:
- returns residual ring-out when inactive (except `DUB`, which always runs while active),
- updates pitch ratio and filter coefficients every 16 samples,
- computes a 0.5 ms attack ramp,
- switches on the voice type,
- applies the final soft clip and returns `x`.

### `json_t *DNB::dataToJson()` / `void DNB::dataFromJson(json_t *)`

Persist and restore:
- `seed`,
- `patternBar`,
- `removePatched`.

`dataFromJson` sets `engine.dirty = true` so the restored grid is regenerated.

## 8. Mathematical Implementation

### Step length

$$
\text{stepLen} = \frac{f_s \cdot 60}{\text{BPM} \cdot 4}
$$

### External clock step length

$$
\text{stepLen} = \text{period} \cdot \frac{p}{4}
$$

where `p` is the number of external pulses per quarter note (1, 2, 4 or 24).

### Pitch ratio

$$
r = 2^{\text{semi}/12}
$$

### Voice envelope coefficient

$$
\text{dec} = e^{-1/(\tau f_s)}
$$

### Attack ramp

$$
\text{attack} = \min(t \cdot 2000, 1)
$$

### “Higher pitch, shorter hit” scaling

$$
s = \frac{1}{\sqrt{r}}
$$

### State-variable filter

$$
g = \tan\!\left(\frac{\pi f_c}{f_s}\right), \quad
k = \frac{1}{Q}, \quad
a_1 = \frac{1}{1 + g(g + k)}, \quad
a_2 = g a_1, \quad
a_3 = g a_2
$$

$$
\begin{aligned}
v_3 &= v_0 - ic_2 \\
v_1 &= a_1 ic_1 + a_2 v_3 \\
v_2 &= ic_2 + a_2 ic_1 + a_3 v_3
\end{aligned}
$$

$$
bp = v_1, \quad lp = v_2, \quad hp = v_0 - k v_1 - v_2
$$

### Swing

$$
\text{delay} =
\begin{cases}
\text{swing} \cdot 0.34 \cdot \text{stepLen}, & \text{odd step} \\
0, & \text{even step}
\end{cases}
$$

### Human micro-timing

$$
\text{delay} += \text{human} \cdot 0.16 \cdot u_{\text{time}} \cdot \text{stepLen}
$$

except for the first-step anchor.

### Human velocity

$$
\text{vel} = \text{clamp}\!\left(\text{vel} \cdot \left(1 + \text{human} \cdot 0.5 \cdot (u_{\text{vel}} - 0.5)\right), 0.05, 1\right)
$$

### Drift pitch

$$
\text{semi} = \text{drift} \cdot 3 \cdot (2 u_{\text{pitch}} - 1)
$$

### Chaos rearrangement

For each two-16th chunk `k`:

$$
\text{source}[k] =
\begin{cases}
\lfloor u_{\text{pick}} \cdot 8 \rfloor, & k > 0 \text{ and } u < \text{chaos} \cdot 0.6 \\
k, & \text{otherwise}
\end{cases}
$$

### Chaos retrigger

For a hit, with probability `chaos² · 0.35`:

$$
\text{hits} = 2 + \lfloor u_{\text{count}} \cdot 3 \rfloor
$$

and each retrigger is scaled by `0.82` in velocity.

### Retrigger queue timing

For a cell with `hits` retriggers:

$$
\text{gap} = \frac{\text{stepLen}}{\text{hits}}, \quad
\text{wait}_h = \text{delay} + h \cdot \text{gap}
$$

### Break hit digit

$$
\text{vel} =
\begin{cases}
(c - '0') / 9, & c \in ['1', '9'] \\
0, & \text{otherwise}
\end{cases}
$$

### Density note addition weights

For lanes above the break voices:

| Lane group | Weight |
|------------|--------|
| KICK | 0.08 |
| SNARE | 0.06 |
| GHOST | 0.40 |
| HAT | 0.65 |
| RIM | 0.15 |
| DUB | 0.10 |
| CONGA | 0.30 |
| BONGO | 0.30 |
| SHAKER | 0.65 |
| METAL | 0.15 |
| GLITCH | 0.20 |
| REVCYM | 0.00 |

### Freeze and stutter

- **Freeze**: on a bar boundary, `patternBar` is not advanced, so the grid remains the same. The transport continues, and `dirty` is still set so that changing a parameter can regenerate the frozen bar.
- **Stutter**: the current step is held (`stutterStep`), and each hit is forced to at least 2 retriggers with zero micro-timing delay.

## 9. Performance and Optimization

### CPU Usage

- 15 voices, only active voices are rendered.
- Break voices use 3 envelopes and 2–3 oscillators/filters.
- Individual voices use 1–3 envelopes, 1–2 SVF filters and 1–3 oscillators.
- The master chain is a fixed serial chain: one stereo SVF, crush, compression, delay, DC blocker, limiter.
- The generator runs only when `needsGenerate()` is true, i.e. when the bar number, style, density, chaos, swing, human or drift has changed.

Rough estimate: 150–400 flops per active voice per sample, dominated by the master section and break voices.

### Memory Allocation

- All buffers are allocated in `setSampleRate()`; `process()` performs no allocation.
- Delay line: `sr + 4` floats ≈ 176 KB at 44.1 kHz.
- Queue: 192 `Pending` entries.
- Grid: `15 × 16` cells.
- Waveform: 128 columns.
- Spectrum: 2048 samples.
- Voices: 15 × fixed state.

### Real-time Processing

- All inner loops are bounded by fixed constants: 15 lanes, 16 steps, 192 queue slots.
- No locks and no allocation in the audio path.
- The display reads engine state without locking; races are cosmetic.

### Numerical Stability

- `dnb::Rng` never returns zero.
- SVF cutoff is clamped to `[10 Hz, 0.45·sr]`.
- Voice envelope times are clamped to at least 0.5 ms.
- Break maps are indexed modulo 32.
- Master output is soft-limited.
- Outputs are clamped by Rack.

### Thread Safety

- Engine state is written by the audio thread.
- The UI reads `meter`, `wave`, `spec`, `bpmShown` without synchronization; this is acceptable for display data.
- `std::atomic` is used for `resetRequest` and `mutateRequest` in the module wrapper.

## 10. Dependencies

### Libraries/Headers

- `plugin.hpp` — VCV Rack core
- `DnbEngine.hpp` — engine, voices, filters, RNG
- `DnbStyles.hpp` — style tables and families
- `DnbView.hpp` — panel layout and live visualizations
- `YouTubeLoad.hpp`, `GitLoad.hpp` — context-menu links
- `Knob_arcs.hpp` — knob arc drawing
- `agmm_ui.hpp` — shared AGMM UI helpers
- `<cmath>`, `<cstdint>`, `<cstdio>`, `<cstring>`, `<algorithm>`, `<vector>`, `<atomic>`

### External Classes

- `rack::Module`, `rack::ModuleWidget`, `rack::TransparentWidget`, `rack::OpaqueWidget`
- `rack::ParamQuantity`
- `dsp::BooleanTrigger`, `dsp::ClockDivider`
- `rack::random` (seed)
- `agmm::addKnobArcs`, `agmm::addYouTubeLink`, `agmm::addGitLink`
- `dnbview::drawPanel`, `dnbview::drawLive`, `dnbview::spectrum`, `dnbview::Frame`

### Symbol Structure

The engine, voices, RNG, filters and style tables live in the `dnb` namespace. The view helpers live in `dnbview`. The Rack module is the exported `modelDNB`. Unlike `AMB_MINI`, `DNB.cpp` does not use an anonymous namespace because its engine symbols are intended to be shared with `DnbView.hpp`.

## 11. Summary

`DNB` is a complete jungle / drum & bass percussion generator in 80 HP. It synthesizes every sound, including the three classic break voices, and generates its patterns deterministically from a seed and bar number. Density, chaos, swing, humanization and drift allow the same bar to be morphed continuously without losing its identity; mutate, freeze and stutter provide performance-level variation.

The 15-lane architecture gives the user separate pitch, level, trigger and audio outputs for every instrument, while the master section provides filtering, bit crush, parallel compression, dub delay, DC blocking and soft limiting. The large display shows the bar grid, waveform, spectrum, style name and meters, and the style system is accessible from the panel, CV and context menu.

The engine is deliberately separated from Rack so that it can be tested standalone, and the deterministic generator makes the module reproducible: saving the seed and bar number is enough to restore the exact musical state.