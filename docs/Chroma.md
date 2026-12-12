<!--
AGMM AUTOMATIC DOCUMENTATION
Source: Chroma.cpp
-->

# Chroma

## 1. Overview

`Chroma` is a 12 HP polyphonic chromatic tuner with two independent readouts. The upper screen (`AUDIO`) analyses the incoming audio signal with a YIN pitch detector and shows the detected note name, octave, cents deviation, frequency and a live strobe band that drifts right when sharp and left when flat. The lower screen (`V/OCT`) converts the pitch CV at the `V/OCT` input to a note name and frequency using the module's `A4 REF` setting, and — when both inputs are patched — shows how far the *audio* is from the pitch the *V/oct CV* asks for, with a sign and cent value.

The whole module is a single YIN detector running on the UI thread over 50 ms overlapping audio frames, plus a small amount of graphics. The audio thread only decimates, anti-alias filters, and publishes a frame; there is no per-sample DSP beyond that.

Key features:
- 12 HP, 4 controls: V/OCT input, A4 REF knob, AUDIO input, plus the display
- YIN detector with parabolic interpolation and multi-period refinement for sub-cent accuracy on high notes
- Noise gate at 20 mV RMS
- Runs at ~24 kHz decimated rate, 50 ms overlapping frames
- Two display panes: AUDIO (note / cents / Hz / strobe / in-tune chips) and V/OCT (note / octave / V / Hz / tracking error)
- A4 reference 420–460 Hz, default 440 Hz
- "IN TUNE" chip lights when |cents| ≤ 3
- Strobe band drifts in the direction of the tuning error and stops when in tune
- Live input level meter
- Tracking readout when both inputs are patched ("TRACKING ±x.x ct" or ">1 OCT")

## Module Screenshot

![Chroma VCV Rack Module](images/Chroma.png)

## 2. Architecture

### Main Classes

- `Chroma` — Rack module class inheriting from `rack::Module`
- `PitchDetector` — YIN detector with multi-period refinement (pure computation, UI-thread)
- `ChromaDisplay` — a full-panel `widget::Widget` that draws both screens in layer 1
- `ChromaPanel` — static faceplate art: headers, screen surrounds, control plates
- `ChromaWidget` — `ModuleWidget` that assembles the panel, border, screws, display and jacks
- `Reading` — one decoded pitch (midi note, cents, Hz) with `name()` and `octave()` helpers

### Inheritance

- `Chroma` inherits from `rack::Module`
- `ChromaDisplay` and `ChromaPanel` inherit from `rack::widget::Widget`
- `ChromaWidget` inherits from `rack::app::ModuleWidget`

### Linkage

`Chroma` and `modelChroma` have external linkage. `PitchDetector` and the drawing helpers (`tuneColor`, `hairline`, `block`) are at namespace scope, but the file has no anonymous namespace because these names are module-specific. Only `modelChroma` is exported.

### Constants

| Name | Value | Meaning |
|------|-------|---------|
| `MAX_TAU` | 1800 | maximum YIN lag (decimated samples) |
| `MAX_SIZE` | `2 * MAX_TAU` = 3600 | full detection buffer |
| `IN_TUNE_CENTS` | 3 | in-tune threshold |
| `NOTE_NAMES[12]` | C..B | pitch-class display names |
| panel size | `12 * RACK_GRID_WIDTH` × `RACK_GRID_HEIGHT` | 12 HP |

### State

| Group | Storage |
|-------|---------|
| Params | `A4_PARAM` (420–460 Hz, default 440) |
| Inputs | `VOCT_INPUT`, `AUDIO_INPUT` |
| Outputs | none |
| Audio-thread | `history[3600]`, `writeIndex`, `filled`, `sinceFrame`, `decimCount`, `factor`, `decimRate`, `frameSize`, `antiAlias[2]` |
| Audio → UI handoff | `frame[3600]`, `readySize`, `readyRate`, `std::atomic<bool> frameReady`, `std::atomic<float> voct` |
| UI display | `detector`, `recent[3]`, `recentCount`, `lastPitchTime`, `heldFreq`, `needle`, `strobePhase`, `level`, `lastMidi` |

## 3. DSP Theory

### Sample rate and decimation

On every `args.sampleRate` change, `setupSampleRate` picks an integer decimation factor:

$$
f = \max\!\left(1,\ \text{round}\!\left(\frac{f_s}{24000}\right)\right),\qquad f_d = \frac{f_s}{f}
$$

and a frame length

$$
\tau_{\max} = \min\!\left(\left\lceil \frac{f_d}{20} \right\rceil,\ 1800\right),\qquad N = 2\tau_{\max}
$$

so the frame contains at least two periods of a 20 Hz tone. The signal is anti-aliased by a two-stage 4th-order Butterworth low-pass whose cutoff is at most `0.45 × f_d` (and at most the Nyquist of the decimated signal), then decimated by `f`.

### YIN

The detector receives `N` decimated samples and works in YIN's standard three-step form:

1. **Mean removal and noise gate.** Subtract the mean, compute energy. If `sqrt(energy/N) < 0.02`, return 0 (unpitched).
2. **Cumulative mean normalized difference.** For each lag `τ ∈ [1, N/2]`:
   $$
   d(\tau) = \sum_{i=0}^{N/2 - 1} (x_i - x_{i+\tau})^2,\qquad
   d'(\tau) = \begin{cases} 1 & \tau = 0 \\ \dfrac{d(\tau)\tau}{\sum_{k=1}^{\tau} d(k)} & \tau > 0 \end{cases}
   $$
3. **Pitch pick.** The first dip of `d'` below 0.12 (taking the local minimum of that dip) is chosen as `τ_best`. If no dip is found, the global minimum is chosen and must be below 0.3.
4. **Parabolic refinement.**
   $$
   \tau = \tau_{\text{best}} + \frac{d'(\tau_{\text{best}}-1) - d'(\tau_{\text{best}}+1)}{2\left(d'(\tau_{\text{best}}-1) - 2d'(\tau_{\text{best}}) + d'(\tau_{\text{best}}+1)\right)}
   $$
5. **Multi-period refinement.** For `m = 2, 4, 8, …` while `m·τ < N/2 − 4`, measure the squared difference at `round(m·τ) ± 2`, take the minimum, refine it parabolically, and set `τ ← (lag + δ) / m`. This is what gives sub-cent accuracy on high notes: a single short period has a coarse parabolic peak, but measuring across `m` periods divides the error by `m`.
6. Return `f_s / τ`. The caller filters the result to `[19, 5000] Hz` and restarts a short median filter on jumps of more than half a semitone.

### Median filter and hold

On every 50 ms frame, if the returned frequency is valid, the UI stores the last 3 estimates in `recent[]` and takes the median when all three are present. `heldFreq` holds the last median-filtered estimate; if no new frame has arrived for 0.6 s the display reports "no pitch".

### Note conversion

Given a frequency `f` and A4 reference `a4`:

$$
m = 69 + 12 \log_2\!\left(\frac{f}{a4}\right)
$$

with `midi = round(m)` and `cents = 100 (m − midi)`. The note name is `NOTE_NAMES[((midi % 12) + 12) % 12]` and the octave is `floor(midi / 12) − 1`.

### V/oct conversion

With the Rack pitch standard (0 V = C4 = MIDI 60), and the module's A4 reference `a4`:

$$
f = a4 \cdot 2^{(v - 0.75)}
$$

where `v` is the input voltage clamped to `[−10, +10]` V. This puts 0 V exactly at C4 when `a4 = 440`.

### Tracking error

When both inputs are patched, the display computes

$$
\text{error (cents)} = 1200 \log_2\!\left(\frac{f_{\text{audio}}}{f_{\text{v/oct}}}\right)
$$

and shows "TRACKING ±x.x ct" if |error| < 1200, otherwise "TRACKING >1 OCT".

## 4. Parameters and Controls

### Knob

| Parameter | Min | Max | Default | Unit |
|-----------|-----|-----|---------|------|
| `A4_PARAM` | 420 | 460 | 440 | Hz |

Created as `RoundSmallBlackKnob`, `configParam(A4_PARAM, 420.f, 460.f, 440.f, "A4 reference", " Hz")`.

### Context menu

- **"Visit my youtube channel!"** — `agmm::addYouTubeLink(menu)`
- **"Visit my git repo!"** — `agmm::addGitLink(menu)`

### Display

The two screens are drawn every frame from layer 1 of `ChromaDisplay`. `drawAudio` renders the audio tuner and `drawVoct` renders the CV tuner.

## 5. Inputs and Outputs

### Inputs

| Name | Type | Range | Description |
|------|------|-------|-------------|
| `VOCT_INPUT` | Pitch CV | 1 V/oct | Pitch to identify (0 V = C4) |
| `AUDIO_INPUT` | Audio | ±10 V | Signal to tune |

### Outputs

None. `Chroma` is a display-only module: it reads its inputs and renders, it does not produce signals.

## 6. Signal Processing Pipeline

Audio thread, in `Chroma::process`:

1. **Rate check** — if `args.sampleRate != lastSampleRate`, call `setupSampleRate`.
2. **Publish V/oct** — `voct.store(inputs[VOCT_INPUT].getVoltage())` every sample.
3. **Bail if unpatched** — if `AUDIO_INPUT` is not connected, reset `filled` / `sinceFrame` and return.
4. **Anti-alias and decimate** — `y = antiAlias[1].process(antiAlias[0].process(in))`; increment `decimCount` and only write `y` to `history` every `factor` samples.
5. **Frame publish** — once `filled >= frameSize` and `sinceFrame >= decimRate * 0.05`, and no frame is currently pending, copy the ring buffer into `frame[]`, set `readySize` and `readyRate`, release-store `frameReady = true`.

UI thread, in `ChromaDisplay::step`:

1. **Level meter decay** — `level ← max(0, level − 2·dt)`.
2. **Frame consume** — if `frameReady`, copy `frame[0..readySize]` into `detector.x`, run `detector.detect(size, rate)`, clear `frameReady`.
3. **Median filter** — push the new frequency into `recent[3]`; on jumps > ½ semitone, restart the filter; take the median when three samples are available.
4. **Hold expiry** — `lastPitchTime` updated whenever a valid pitch arrives; the display treats pitch older than 0.6 s as gone.
5. **Needle smoothing** — on note changes, snap the needle to the new cents value; otherwise exponential smoothing toward it.
6. **Strobe phase** — accumulate `strobePhase += r.cents · dt · 2` while |cents| > 0.5, wrap into `[0, 16)`.

`drawAudio` and `drawVoct` then render the two panes from `audioReading()` and `voctReading()`.

## 7. Important Functions

### `float PitchDetector::detect(int size, float sampleRate)`

The YIN core. Runs mean removal, noise gate, cumulative mean normalized difference, first-dip-below-threshold pick (fallback: global minimum, must be < 0.3), parabolic refinement, and multi-period refinement. Returns Hz or 0 if unpitched.

### `void Chroma::setupSampleRate(float sampleRate)`

Picks the decimation factor, frame length and anti-alias cutoff; reconfigures the two `BiquadFilter` stages to a 4th-order Butterworth, resets the ring buffer and counters.

### `void Chroma::process(const ProcessArgs &args)`

The audio thread work described in §6.

### `Reading ChromaDisplay::audioReading() const`

Returns `Reading()` if audio is unpatched or the last pitch is older than 0.6 s; otherwise `Reading::fromFreq(heldFreq, a4())`.

### `Reading ChromaDisplay::voctReading() const`

Returns `Reading()` if V/oct is unpatched or the voltage is not finite; otherwise `Reading::fromFreq(a4 * 2^(v − 0.75), a4)`.

### `static Reading Reading::fromFreq(float freq, float a4)`

Converts Hz → MIDI note + cents. Sets `valid = true`.

### `void ChromaDisplay::drawAudio(NVGcontext *vg)`

Draws the audio pane: `IN` label, `A4=…` readout, input level meter, cents scale (-50..+50, 5-cent ticks), needle, note name (letter + optional # + octave), cents text, Hz text, three chips (FLAT / IN TUNE / SHARP), and the strobe band.

### `void ChromaDisplay::drawVoct(NVGcontext *vg)`

Draws the V/oct pane: horizontal cents rail at y = 274, note/octave text on the left, voltage / Hz / cents on the right, moving marker for cents, and — when audio is also valid — the "TRACKING …" line.

### `void ChromaDisplay::drawLayer(const DrawArgs &args, int layer)`

Layer 1 only: calls `drawAudio` then `drawVoct`. Static faceplate is drawn in `ChromaPanel::draw` (layer 0).

## 8. Mathematical Implementation

### Cumulative mean normalized difference

$$
d'(\tau) = \begin{cases}1 & \tau = 0 \\ \dfrac{d(\tau)\,\tau}{\sum_{k=1}^{\tau} d(k)} & \tau > 0\end{cases}
$$

### Parabolic interpolation

$$
\delta = \frac{a - c}{2(a - 2b + c)},\quad \delta \in [-1, 1]
$$

applied to the three samples around the chosen minimum.

### Multi-period refinement

For `m ∈ {2, 4, 8, …}` with `m · τ < τ_max − 4`:

$$
\ell^\star = \arg\min_{\ell \in \{\text{round}(m\tau)-2,\ …,\ \text{round}(m\tau)+2\}} d(\ell),\qquad \tau \leftarrow \frac{\ell^\star + \delta}{m}
$$

### Note and cents

$$
m = 69 + 12\log_2\!\left(\frac{f}{a4}\right),\quad
\text{midi} = \text{round}(m),\quad
\text{cents} = 100(m - \text{midi})
$$

### V/oct → Hz

$$
f = a4 \cdot 2^{(v - 0.75)}
$$

### Tracking error

$$
e = 1200\log_2\!\left(\frac{f_{\text{audio}}}{f_{\text{v/oct}}}\right)
$$

## 9. Performance and Optimization

### CPU Usage

- Audio thread: two biquad calls per sample, plus one history write and one atomic store per sample; frame copies are 2400 samples every 50 ms.
- UI thread: `detect()` runs on every 50 ms frame. Its dominant cost is `O(N · τ_max)` differences, i.e. `~N²/2 = 1.6 M` multiply-adds per frame at 24 kHz → ~32 M MAC/s, so a couple of percent of one core. Runs entirely on the UI thread, never blocks audio.
- Rendering: two screens, ~30 hairlines and ~20 text calls per frame, at 60 fps.

Rough estimate: under 5 % of one core in the worst case, and closer to 2 % when idle.

### Memory Allocation

- `Chroma` holds the ring buffer, the frame buffer and the two biquads inline (no allocations in `process`).
- `ChromaDisplay` owns the `PitchDetector`, also inline (2 × 1800 × 4 B ≈ 14 KB per instance).
- No allocation on the UI thread while drawing.

### Real-time Processing

- The audio thread is linear in `factor`: two biquad calls + one conditional history write per sample.
- The UI thread does the heavy lifting, entirely out of the audio path.
- Frame handoff uses `std::atomic<bool>` with acquire/release ordering, so the audio thread never blocks and never tears.

### Thread Safety

- `frame` is written on the audio thread and read on the UI thread; the `frameReady` flag ensures the UI only touches `frame` while the audio thread is not writing it (the audio thread only publishes when `frameReady == false`).
- `voct` is a `std::atomic<float>` read every display frame; the audio thread stores it every sample.
- `recent[3]`, `heldFreq`, `lastPitchTime`, `needle`, `strobePhase`, `level` are UI-only.

### Numerical Stability

- The noise gate at 20 mV prevents YIN from returning garbage on silence.
- `parabolicOffset` clamps the offset to `[−1, 1]` and treats near-zero denominators as zero.
- `detect()` returns 0 for anything outside `[19, 5000] Hz`, and the caller rejects anything else.
- The multi-period refinement only runs while `m · τ < τ_max − 4`, so it cannot divide by zero or run past the buffer.

## 10. Dependencies

### Libraries/Headers

- `plugin.hpp` — Rack core
- `agmm_ui.hpp` — shared AGMM UI helpers
- `YouTubeLoad.hpp`, `GitLoad.hpp` — included per project convention
- `<algorithm>`, `<atomic>`, `<cmath>`, `<string>`

### External Classes

- `rack::Module`, `rack::ModuleWidget`, `rack::widget::Widget`
- `rack::dsp::BiquadFilter`, `rack::string::f`, `rack::math::clamp`, `rack::system::getTime`, `rack::APP`
- `agmm::panelBase`, `agmm::sectionHeader`, `agmm::bezel`, `agmm::screen`, `agmm::cell`, `agmm::meter`, `agmm::chip`, `agmm::plotFrame`, `agmm::text`, `agmm::hairline` (helper), `agmm::accent`, `agmm::warm`, `agmm::violet`, `agmm::dim`, `agmm::textCol`, `agmm::withA`, `agmm::ALIGN_L`, `agmm::ALIGN_R`, `agmm::ALIGN_C`
- `agmm::addYouTubeLink`, `agmm::addGitLink`

## 11. Summary

`Chroma` is a 12 HP dual tuner. On the top screen it runs a YIN pitch detector with parabolic refinement and multi-period averaging over 50 ms decimated frames and shows the detected note, cents, Hz, a live strobe band and three in-tune chips. On the bottom screen it converts the V/oct input to the corresponding note using the A4 REF knob, and — when both inputs are patched — shows the tracking error between what the CV asks for and what the audio is actually doing.

The audio thread does only what it must: anti-alias, decimate and publish a frame. All detection and analysis happen on the UI thread, which is why the detector can afford YIN's `O(N · τ_max)` inner loop. The whole module is under 5 % of one core even with both screens lit.

`Chroma` is the companion to `Quantara` (pitch quantiser) and `Octava` (octave shifter) — those two *change* pitch, this one *measures* it — and a useful debugging aid for any patch where a pitch has to land on a specific note.