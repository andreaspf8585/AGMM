<!--
AGMM AUTOMATIC DOCUMENTATION
Source: Voice.cpp
-->

# Voice

## 1. Overview

`Voice` is a 20 HP polyphonic VCO + ADSR voice in the spirit of Bogaudio's `FM-OP`. Each channel has its own oscillator (sine / triangle / saw / pulse), its own self-feedback loop, its own FM with through-zero phase modulation, its own chaos distortion and chaos detune (driven by a per-voice Lorenz attractor), and its own ADSR envelope driven by a gate or trigger.

The oscillator is 8× oversampled with a decimator, using PolyBLEP for the discontinuities of saw and pulse, so it stays clean up to 6 kHz without aliasing. The chaos source is a per-voice Lorenz attractor integrated at two speeds — a slow one (`DRIFT_SPEED = 1` units/s) for detune and a fast one (`GRIT_SPEED = 30` units/s) for distortion — so voices can drift apart without the module ever producing the same sound twice.

The envelope, when a gate or trigger is patched, is a full ADSR with selectable envelope-to-feedback, envelope-to-FM-depth and envelope-to-level routing. When neither is patched, the module is a free-running VCO and the envelope section is ignored.

Key features:
- Polyphonic, up to 16 voices
- Four waveforms: sine, triangle, saw (PolyBLEP), pulse (PolyBLEP, variable width)
- Frequency knob 11 Hz – 6000 Hz with note-name display (typing "C#5" or "440 Hz" both work)
- Fine tune ±1 semitone
- Self-feedback, FM depth, level, each with an optional envelope-routed switch
- Chaos distortion and chaos detune, each with an attenuverter and a CV input
- ADSR with per-stage CV (sustain only, from `SUS_INPUT`)
- Envelope stage lights (A / D / S / R)
- 8× oversampled, decimated, PolyBLEP anti-aliased
- DC blocker on the output
- V/oct tracking with 0 V = frequency knob
- 20 HP panel with a live waveform + envelope preview

## Module Screenshot

![Voice VCV Rack Module](images/Voice.png)

## 2. Architecture

### Main Classes

- `Voice` — Rack module class inheriting from `agmm::ModModule`
- `FrequencyQuantity` — `ParamQuantity` with a log frequency map, note-name display and note-name parsing
- `SegmentQuantity` — `ParamQuantity` with a square-law 0–10 s display
- `Chaos` — a 3-variable Lorenz attractor with a `step(dt)` and a `value()` in `[-1, 1]`
- `VoicePanel` — static faceplate art
- `VoiceDisplay` — screen with the current waveform and the current envelope shape
- `VoiceWidget` — `ModuleWidget` assembling the panel, display, knobs, switches, jacks
- `Channel` — per-voice oscillator + envelope + chaos state

### Inheritance

- `Voice` inherits from `agmm::ModModule` (which extends `rack::Module` with a `setMod` / `clearMod` / `shownValue` API used by the shared knob arcs)
- `VoicePanel` and `VoiceDisplay` inherit from `rack::widget::TransparentWidget`
- `VoiceWidget` inherits from `rack::app::ModuleWidget`

### Linkage

`Voice` and `modelVoice` have external linkage. The UI helpers (`VoicePanel`, `VoiceDisplay`, column constants) live in an anonymous namespace, so their names cannot clash with other modules in the plugin.

### Constants

| Name | Value | Meaning |
|------|-------|---------|
| `OVERSAMPLE` | 8 | oversampling factor |
| `DRIFT_SPEED` | 1 | attractor units per second (detune) |
| `GRIT_SPEED` | 30 | attractor units per second (distortion) |
| `VO_W` | `20 * RACK_GRID_WIDTH` | 20 HP |
| `VO_MAIN_W` | `16 * RACK_GRID_WIDTH` | width of the original 4-column layout |
| `VO_CX` | 267 | chaos column centre X |
| `VO_DX` / `VO_DY` | 14 / 30 | screen origin |
| `VO_DW` / `VO_DH` | `VO_W - 28` / 40 | screen size |
| `VO_X4[4]` | `{33, 91, 149, 207}` | 4-column centre X |
| `VO_X3[3]` | `{43, 120, 197}` | 3-column centre X |
| `VO_X5[5]` | `{28, 74, 120, 166, 212}` | 5-column centre X |

### State

| Group | Storage |
|-------|---------|
| Params | `WAVE`, `FREQ`, `FINE`, `PW`, `FEEDBACK`, `DEPTH`, `LEVEL`, `ENV_*`, `ATTACK`, `DECAY`, `SUSTAIN`, `RELEASE`, `CHAOS_DIST`, `CHAOS_DETUNE`, `CHAOS_*_CV` |
| Inputs | `PITCH`, `GATE`, `TRIG`, `FM`, `PW`, `FEEDBACK`, `DEPTH`, `LEVEL`, `SUSTAIN`, `CHAOS_DIST`, `CHAOS_DETUNE` |
| Outputs | `AUDIO` |
| Lights | `ENV_FEEDBACK`, `ENV_DEPTH`, `ENV_LEVEL`, `ATTACK`, `DECAY`, `SUSTAIN`, `RELEASE` |
| Per-voice | `Channel{phase, lastModPhase, y1, y2, lastFm, dcIn, dcOut, env, stage, gateHigh, oneShot, gate, trig, decimator, drift, grit}` |
| Module | `activeChannels`, `lightDivider` |

## 3. DSP Theory

### Oscillator

The oscillator runs at `8 × f_s` and is decimated back to `f_s` by a `Decimator<8, 8>`.

- Sine: `sin(2π·p)`
- Triangle: piecewise linear over `[0, 1)`, continuous at quarter points
- Saw: `2p − 1 − PolyBLEP(p, dt)`
- Pulse: `(p < pw ? 1 : −1) + PolyBLEP(p, dt) − PolyBLEP(wrap(p − pw), dt)`

`dt` is the *modulated* per-sample phase increment, so the PolyBLEP width follows the actual phase speed and FM does not produce aliasing.

### Phase modulation and feedback

For each oversampled sample, the FM offset is interpolated across the block:

$$
\text{offset}_k = \text{lastFm} + \left(\text{fm} - \text{lastFm}\right) \cdot \frac{k+1}{8},\qquad
\text{offset}_k \mathrel{+}= \text{feedback} \cdot 0.25 \cdot 0.5 \cdot (y_1 + y_2)
$$

so feedback is applied at a quarter of full depth and averaged over the last two samples, which keeps high feedback stable. The phase used for oscillation is `wrap(p + offset)`, so FM goes through zero — the classic FM-OP structure.

### Distortion

The chaotic distortion is a folding ripple:

$$
y = \frac{x + 0.6\,a\,\sin\!\big(\pi(\text{drive} \cdot x + \text{chaos})\big)}{1 + 0.4\,a}
$$

with `drive = 1 + 3a` and `a` the effective chaos-amount. At `a = 0` the output is `x`. The ripple is smaller than the signal, so the distortion adds harmonics without cancelling the waveform.

### Chaos sources

Two Lorenz attractors per voice:

$$
\dot x = 10(y - x),\quad
\dot y = x(28 - z) - y,\quad
\dot z = xy - \tfrac{8}{3}z
$$

- The **drift** attractor is integrated at `1 unit/s` and detunes the voice by up to ±1 semitone: `pitch += detune · drift.value() / 12`.
- The **grit** attractor is integrated at `30 units/s` and drives the distortion ripple.

Each voice starts at a different point on the attractor (`1000 + 173·c` and `1500 + 211·c` steps at `dt = 0.005`), so voices drift independently.

### Envelope

`processEnvelope` runs a four-stage ADSR with the following transitions:

- Gate rise → `ATTACK`
- Trigger → `ATTACK`; if no gate is held, set `oneShot = true` (trigger plays A → D → R)
- Gate fall (not one-shot) → `RELEASE`

Segment coefficients use `1 − exp(−t/τ)` with `τ = max(10k², 0.001)` seconds, where `k` is the 0..1 knob:

- **Attack**: `env += (1.2 − env) · attack` (the 1.2 target makes the attack finish in finite time), until `env ≥ 1`
- **Decay**: `env += (sustain − env) · decay`, until `|env − sustain| < 0.001`
- **Sustain**: `env += (sustain − env) · decay` (so sustain CV is smoothed at the decay rate)
- **Release**: `env −= env · release`, until `env < 0.0001` → `IDLE`

### DC blocking

A one-pole high-pass at 5 Hz:

$$
y_n = x_n - x_{n-1} + (1 - 2\pi \cdot 5 \cdot T_s) y_{n-1}
$$

### Output

The final output is `5 · level · y_n`, where `level = scaled(LEVEL_PARAM, LEVEL_INPUT, c) · (envLevel ? env : 1)`.

### Frequency knob

The frequency knob is `FrequencyQuantity`:

$$
f = F_{\min}\left(\frac{F_{\max}}{F_{\min}}\right)^{k},\quad
F_{\min} = 11,\ F_{\max} = 6000
$$

The display shows the nearest note name (C4 = 261.625… Hz); typing "C#5", "Bb3", "A4" or "440 Hz" sets the frequency directly.

## 4. Parameters and Controls

### Knobs

| Parameter | Min | Max | Default | Unit |
|-----------|-----|-----|---------|------|
| `WAVE_PARAM` | 0 | 3 | 0 | (switch: Sine / Triangle / Saw / Pulse) |
| `FREQ_PARAM` | 0 | 1 | C4 | Hz (log, note-name display) |
| `FINE_PARAM` | −1 | 1 | 0 | cents ×100 (i.e. ±1 semitone) |
| `PW_PARAM` | 0.05 | 0.95 | 0.5 | % |
| `FEEDBACK_PARAM` | 0 | 1 | 0 | % |
| `DEPTH_PARAM` | 0 | 1 | 0 | % |
| `LEVEL_PARAM` | 0 | 1 | 1 | % |
| `ATTACK_PARAM` | 0 | 1 | 0.03 | s (square-law, 0–10 s) |
| `DECAY_PARAM` | 0 | 1 | 0.2 | s (square-law, 0–10 s) |
| `SUSTAIN_PARAM` | 0 | 1 | 0.7 | % |
| `RELEASE_PARAM` | 0 | 1 | 0.25 | s (square-law, 0–10 s) |
| `CHAOS_DIST_PARAM` | 0 | 1 | 0 | % |
| `CHAOS_DETUNE_PARAM` | 0 | 1 | 0 | % |
| `CHAOS_DIST_CV_PARAM` | −1 | 1 | 0 | % (attenuverter) |
| `CHAOS_DETUNE_CV_PARAM` | −1 | 1 | 0 | % (attenuverter) |

### Switches

| Parameter | Values | Default |
|-----------|--------|---------|
| `ENV_FEEDBACK_PARAM` | Off / On | Off |
| `ENV_DEPTH_PARAM` | Off / On | Off |
| `ENV_LEVEL_PARAM` | Off / On | On |

### Context menu

- **"Visit my youtube channel!"** — `agmm::addYouTubeLink(menu)`
- **"Visit my git repo!"** — `agmm::addGitLink(menu)`

## 5. Inputs and Outputs

### Inputs

| Name | Type | Range | Description |
|------|------|-------|-------------|
| `PITCH_INPUT` | Pitch CV | 1 V/oct | Multiplied by the frequency knob |
| `GATE_INPUT` | Gate | 0/10 V | Envelope gate |
| `TRIG_INPUT` | Trigger | 0/10 V | Envelope trigger (one-shot without gate) |
| `FM_INPUT` | CV | ±12 V | Phase modulation, depth set by `DEPTH_PARAM` |
| `PW_INPUT` | CV | 0..10 V | Added to the pulse-width knob |
| `FEEDBACK_INPUT` | CV | 0..10 V | Scales the feedback knob |
| `DEPTH_INPUT` | CV | 0..10 V | Scales the FM depth |
| `LEVEL_INPUT` | CV | 0..10 V | Scales the level |
| `SUSTAIN_INPUT` | CV | 0..10 V | Scales the sustain level |
| `CHAOS_DIST_INPUT` | CV | −5..+5 V | Modulates `CHAOS_DIST_PARAM` via the attenuverter |
| `CHAOS_DETUNE_INPUT` | CV | −5..+5 V | Modulates `CHAOS_DETUNE_PARAM` via the attenuverter |

### Outputs

| Name | Type | Range | Description |
|------|------|-------|-------------|
| `AUDIO_OUTPUT` | Audio | ±5 V × level | Voice output |

## 6. Signal Processing Pipeline

Per sample, `Voice::process`:

1. **Channel count** — `channels = max(1, PITCH, GATE, TRIG)`; reset voices above `activeChannels`.
2. **Read static params** — wave, base frequency, fine, envelope-to-X switches.
3. **Per channel** — for `c < channels`:
   1. If gated/triggered, run `processEnvelope` and use `env`; otherwise set `env = 1`.
   2. Compute `pitch = PITCH + fine + chaos_detune · drift / 12` and `freq = base · 2^pitch`.
   3. Clamp `freq ≤ 0.45 · f_s` and compute `delta = freq · T_s / 8`.
   4. Compute `pw`, `feedback`, `depth`, `level`, `fm`, `dist`, `grit`.
   5. Inner loop over 8 oversampled samples: phase advance, interpolate FM offset, add feedback, `wrap`, PolyBLEP width, `oscillate`, apply `distort`, store.
   6. Decimate.
   7. DC block.
   8. Output `5 · level · dcOut`.
4. **Publish channel count.**
5. **Modulated knobs** — `showCv` for `FEEDBACK`, `DEPTH`, `LEVEL`, `SUSTAIN`; `setMod` / `clearMod` for `CHAOS_DIST`, `CHAOS_DETUNE`, `PW`.
6. **Lights** — every 32 samples, set the env switches and the A/D/S/R lights from the fraction of channels in each stage.

## 7. Important Functions

### `static float polyBlep(float t, float dt)`

The standard PolyBLEP correction for a unit step at `t = 0` (for `t < dt`) and `t = 1` (for `t > 1 − dt`). Returns 0 outside those bands.

### `static float oscillate(int wave, float p, float dt, float pw)`

Single-sample waveform generator. Uses `polyBlep` for saw and pulse.

### `static float distort(float in, float amount, float chaos)`

The folding-ripple distortion described in §3.

### `float scaled(int paramId, int inputId, int c)`

Multiplies a knob by `clamp(V_in / 10, 0, 1)` when the input is connected.

### `float modulated(int paramId, int inputId, int attenId, int c)`

Adds `clamp(V_in / 5, −1, 1) · atten` to the knob, then clamps to `[0, 1]`.

### `void showCv(int paramId, int inputId)`

Turns a knob in the UI (`setMod`) when its CV input is connected, clears it otherwise.

### `float segmentCoefficient(int paramId, float timeConstants, float sampleTime)`

`1 − exp(−T_s · timeConstants / τ)` where `τ = max(10k², 0.001)`.

### `void processEnvelope(Channel &v, int c, float attack, float decay, float release, float sustain)`

The ADSR state machine described in §3.

### `void Voice::process(const ProcessArgs &args)`

The audio-thread pipeline described in §6.

### `void VoiceDisplay::drawCurves(NVGcontext *vg)`

Layer-1 overlay: draws two cycles of the *effective* waveform (with feedback and distortion applied, first cycle discarded to settle the feedback loop) plus the ADSR shape whose segment widths follow the knob positions.

### `FrequencyQuantity` overrides

- `getDisplayValue()` / `setDisplayValue(f)` map between 0..1 and Hz
- `getDisplayValueString()` returns the note name (e.g. `C#5`)
- `setDisplayValueString(s)` parses a note name, then a number, then a number with "Hz"

## 8. Mathematical Implementation

### Frequency map

$$
f = 11 \cdot \left(\frac{6000}{11}\right)^{k},\qquad k \in [0, 1]
$$

### PolyBLEP

$$
\text{PB}(t, dt) = \begin{cases}
\dfrac{2t}{dt} - \dfrac{t^2}{dt^2} - 1 & t < dt \\[2pt]
-\dfrac{(t-1)^2}{dt^2} + \dfrac{2(t-1)}{dt} + 1 & t > 1 - dt \\[2pt]
0 & \text{otherwise}
\end{cases}
$$

### Saw / pulse with BLEP

$$
\begin{aligned}
\text{saw}(p) &= 2p - 1 - \text{PB}(p, dt) \\
\text{pulse}(p, pw) &= [p < pw] \cdot 2 - 1 + \text{PB}(p, dt) - \text{PB}((p - pw) \bmod 1, dt)
\end{aligned}
$$

### FM offset

$$
\text{offset}_k = \text{lastFm} + (\text{fm} - \text{lastFm})\frac{k+1}{8} + \text{fb}\cdot 0.125 (y_1 + y_2)
$$

with `fb = feedback` and `y_1`, `y_2` the last two oscillator outputs.

### Distortion

$$
y = \frac{x + 0.6\,a\,\sin\!\big(\pi(1 + 3a)x + \pi\,\text{chaos}\big)}{1 + 0.4\,a}
$$

### Lorenz

$$
\dot x = 10(y - x),\quad \dot y = x(28 - z) - y,\quad \dot z = xy - \tfrac{8}{3}z
$$

### ADSR coefficient

$$
\alpha = 1 - \exp\!\left(-\frac{T_s}{\tau}\right),\qquad \tau = \max(10k^2,\ 0.001)
$$

### DC blocker

$$
y_n = x_n - x_{n-1} + (1 - 2\pi\cdot 5\cdot T_s)y_{n-1}
$$

## 9. Performance and Optimization

### CPU Usage

- Audio thread: 8 oversampled inner steps per output sample per channel, each with one or two `sin` calls plus a `distort`. Up to 16 channels.
- With 16 channels, roughly `16 × 8 × (1 sin + 1 distort + ~10 flops)` ≈ `128 sin + 128 distort + ~1300 flops` per output sample. That is well over 100 M sin/s on a 44.1 kHz host, so this module is *not* cheap when all 16 voices are active — it is meant for moderate polyphony.
- Rendering: one live waveform (256 samples) and one ADSR preview per frame, negligible.

Rough estimate: 4–15 % of one core with 16 voices, under 2 % with 4.

### Memory Allocation

- Everything is inline: `Channel voices[16]`, the decimator rings, the two Lorenz states. No allocation in `process`.
- `VoicePanel` and `VoiceDisplay` are allocated once in the `VoiceWidget` constructor.

### Real-time Processing

- Linear in channels × oversample factor.
- Feedback averaging over the last two samples keeps the loop stable at high feedback without a transcendental.
- All parameter changes are read once per sample and do not require branching on `isConnected` in the hot loop except via `scaled`.

### Thread Safety

- The audio thread writes `activeChannels`, all `Channel` state and the `setMod` / `clearMod` values that drive the shared knob arcs.
- The UI thread reads those values in `VoiceDisplay::drawCurves` and in the shared `agmm::ModKnob::draw`, purely for drawing. Torn reads are cosmetic.

### Numerical Stability

- `freq ≤ 0.45 f_s` is enforced before `delta`.
- The DC blocker removes any offset from narrow pulses or asymmetric feedback.
- `dt` for PolyBLEP is `clamp(|step|, 1e-6, 0.5)`, so the correction is always well defined.
- `drift` and `grit` are never reset, so voices keep distinct paths; `onReset` clears them for a deterministic start.

## 10. Dependencies

### Libraries/Headers

- `plugin.hpp` — Rack core
- `agmm_ui.hpp` — shared AGMM UI helpers
- `agmm_modknob.hpp` — `agmm::ModKnob` used by the shared arc overlay
- `Knob_arcs.hpp` — `agmm::addKnobArcs`
- `YouTubeLoad.hpp`, `GitLoad.hpp`

### External Classes

- `rack::Module`, `rack::ModuleWidget`, `rack::widget::TransparentWidget`
- `rack::dsp::BiquadFilter` (via `agmm`), `rack::dsp::SchmittTrigger`, `rack::dsp::Decimator<8, 8>`, `rack::dsp::ClockDivider`
- `rack::componentlibrary::RoundBlackKnob`, `RoundBlackSnapKnob`, `RoundSmallBlackKnob`, `RoundLargeBlackKnob`, `Trimpot`, `PJ301MPort`, `DarkPJ301MPort`, `ScrewBlack`, `VCVLightLatch`, `MediumSimpleLight`, `CyanLight`
- `agmm::ModModule` (base class), `agmm::ModKnob<>`, `agmm::addKnobArcs`
- `agmm::panelBase`, `agmm::bezel`, `agmm::screen`, `agmm::cell`, `agmm::sectionHeader`, `agmm::plotFrame`, `agmm::text`, `agmm::accent`, `agmm::violet`, `agmm::warm`, `agmm::dim`, `agmm::withA`, `agmm::ALIGN_L`, `agmm::ALIGN_R`, `agmm::ALIGN_C`, `agmm::CyanLight`
- `agmm::addYouTubeLink`, `agmm::addGitLink`

## 11. Summary

`Voice` is a 20 HP polyphonic VCO + ADSR in the `FM-OP` tradition: four waveforms, a self-feedback loop, through-zero phase modulation, a variable pulse width, a per-voice ADSR driven by gate or trigger, and two per-voice Lorenz attractors that drive chaotic distortion and chaotic detune. Every knob that has a CV input also has an optional envelope-routed switch (for feedback, FM depth and level), and the shared `agmm::ModKnob` shows the effective value when a CV is patched.

The oscillator is 8× oversampled with PolyBLEP on the discontinuous waves and a decimator back to the sample rate, so it stays clean up to 6 kHz. The ADSR uses exponential segment coefficients derived from a square-law 0–10 s knob, so short times are easy to dial in. A one-pole DC blocker removes any offset from asymmetric feedback or narrow pulses.

The panel is pure AGMM kit: a bezelled screen with a live waveform (with feedback and distortion applied) and a matching ADSR preview, four knobs per row for the oscillator and the envelope, three knobs per row for the modulation plus their envelope switches, a dedicated 5-jack I/O row, and a vertical chaos column on the right with knob, attenuverter and CV jack for both chaos distortion and chaos detune.

At low polyphony `Voice` is comfortably cheap, but with all 16 voices active it becomes one of the heavier modules in the plugin — it is meant for polyphonic patches that need character more than voice count.