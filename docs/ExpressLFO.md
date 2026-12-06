# ExpressLFO

## 1. Overview

`ExpressLFO` is a **24 HP (360 × 380 px) 20-output multi LFO**. A single master frequency drives four waveforms (sine, triangle, saw, pulse), each available at five ratios of the master frequency: **/4, /2, x1, x2, x4**. All outputs are derived from one master phase `psi` that runs from 0 to 4 base cycles, so every output stays perfectly phase-locked to the others, including the divided ones.

Key features:
- Master frequency **0.001 Hz – 1024 Hz** (exponential knob, default 1 Hz)
- **FM input** (1 V/oct) with an attenuverter (**−100% … +100%**, default 0%)
- **Clock input**: when patched and valid, one LFO cycle = one clock period; the FREQ knob and FM are ignored, and each clock edge re-aligns the master phase to the nearest whole base cycle (preserving the /2 and /4 counting)
- **Reset** input: rising edge restarts all phases from zero
- **PW** knob for the pulse outputs (**1% – 99%**, default 50%)
- **Chaos** knob (**0 – 100%**, default 0%): adds a smooth random wobble to the shared frequency plus smooth random noise on every output
- **BIPOLAR** latch button: lit = **−5 … +5 V** (default), unlit = **0 … +10 V**
- Live display: frequency readout, `CLK`/`INT` and `BIP`/`UNI` chips, four x1 waveform previews with playhead and dots, and a PW / chaos readout
- 4 × 5 output grid: row = waveform, column = ratio

## Module Screenshot

![ExpressLFO VCV Rack Module](images/ExpressLFO.png)

## 2. Architecture

### Main Classes

- `ExpressLFO` — core module, inherits from `rack::Module`
- `ELPanel` — static panel artwork (title, bezel, control cells, output block)
- `ELDisplay` — live frequency / chip / waveform preview
- `ExpressLFOWidget` — `ModuleWidget` that places knobs, jacks, the polarity button and the 4 × 5 output grid; adds context-menu links

### Inheritance

- `ExpressLFO` inherits from `rack::Module`
- `ELPanel`, `ELDisplay` inherit from `rack::TransparentWidget`
- `ExpressLFOWidget` inherits from `rack::ModuleWidget`

### Layout constants (source-level)

| Constant | Value | Meaning |
|----------|-------|---------|
| `EL_W`, `EL_H` | 360, 380 | 24 HP panel |
| `EL_DX`, `EL_DY`, `EL_DW`, `EL_DH` | 264, 48, 80, 112 | display origin and size |
| `EL_C_FREQ`, `EL_C_FREQ_W` | 54, 80 | FREQ / PW column |
| `EL_C_COL[3]` | {123, 175, 227} | FM IN, FM AMT / BIPOLAR, CLK / RESET columns |
| `EL_ROW_TOP0`, `EL_ROW_PITCH`, `EL_ROW_H` | 198, 38, 34 | output row geometry |
| `EL_JACK_X0`, `EL_JACK_DX` | 87, 58 | output jack columns |
| `EL_FREQ_MIN`, `EL_FREQ_MAX` | 0.001, 1024 | frequency range (Hz) |

### State (grouped)

| Group | Storage |
|-------|---------|
| Master phase | `float psi` (0 … 4 base cycles) |
| Clock | `dsp::SchmittTrigger clockTrig`, `resetTrig`; `float sinceClock`, `clockFreq`; `bool clockSeen`, `clockValid` |
| Chaos | `ChaosGen wobble`; `ChaosGen noise[20]` |
| Display | `float dispFreq`, `dispPsi`; `bool dispExt` |

## 3. DSP Theory

### Waveforms

`elWave(type, p, pw)` returns one sample in `[−1, +1]` at phase `p ∈ [0, 1)`:

- **Sine**: `sin(2π p)` — starts at 0 and rises.
- **Triangle**:
  - `p < 0.25`: `4p`
  - `p < 0.75`: `2 − 4p`
  - else: `4p − 4`
- **Saw**: `2p − 1` — ramps up from −1.
- **Pulse**: `+1` for `p < pw`, else `−1`.

All waves start at their natural zero or minimum point.

### Master phase and ratios

The master phase `psi` runs from 0 to 4 (four base cycles). The phase of an output with ratio `m` is:

$$
\text{ph} = \operatorname{frac}(\psi \cdot m)
$$

Because 4 is a multiple of every ratio's period, the divided outputs (`/4`, `/2`) remain continuous and phase-locked across `psi` wraps.

### Frequency

Free-running mode:

$$
f_{\text{base}} = 2^{\text{FREQ}} \cdot 2^{\text{FM} \cdot \text{FM\_AMT}}
$$

where `FREQ` is the knob value in log2(Hz), `FM` is the FM input voltage, and `FM_AMT ∈ [−1, +1]` is the attenuverter. The result is clamped to `[0.001, 1024] Hz`.

Clocked mode (`CLK` patched and a valid period measured):

$$
f_{\text{base}} = f_{\text{clock}} = \operatorname{clamp}\!\left(\frac{1}{T_{\text{clock}}},\, 0.001,\, 1024\right)
$$

FREQ and FM are ignored while clocked.

### Clock measurement and phase alignment

`clockTrig.process(v, 0.1f, 1.f)` detects a rising edge. `sinceClock` accumulates sample time (capped at 2000 s). On each rising edge:

- If a previous edge has been seen and `1e-4 < sinceClock < 1000`, the period is accepted and `clockValid = true`.
- The master phase is snapped to the nearest whole base cycle: `psi = round(psi)`, and if `psi ≥ 4`, `psi = 0`. This preserves the `/2` and `/4` counting while re-aligning the fundamental.

If the clock is unpatched, `clockSeen = clockValid = false` and the trigger is reset.

### Reset

A rising edge on `RESET` sets `psi = 0`. (The chaos generators are not reset.)

### Chaos

`ChaosGen` picks a new random target in `[−1, +1]` every cycle of its internal phase and glides to it with a smoothstep curve:

$$
s = t^2 (3 - 2t), \qquad \text{out} = a + (b - a)\,s
$$

- **Shared frequency wobble**: increment `baseF · 2 · dt`; the base frequency is multiplied by

$$
2^{\,\text{chaos} \cdot 0.5 \cdot \text{wobble}}
$$

so up to ±0.5 octave at 100% chaos.

- **Per-output noise**: increment `baseF · \text{mult}[c] · 8 · dt`; the waveform value is offset by `chaos · 0.6 · noise` and clamped to `[−1, +1]`.

### Output scaling

For each connected output:

$$
V = \begin{cases}
v \cdot 5 & \text{bipolar (default)}\\
(v + 1) \cdot 5 & \text{unipolar}
\end{cases}
$$

where `v` is the (possibly chaos-perturbed) waveform value in `[−1, +1]`.

### Phase advance

$$
\psi \leftarrow \psi + f \cdot \Delta t, \qquad \psi \leftarrow \psi - 4\left\lfloor \frac{\psi}{4} \right\rfloor
$$

## 4. Parameters and Controls

### Knobs

| Parameter | Min | Max | Default | Display | Description |
|-----------|-----|-----|---------|---------|-------------|
| `FREQ_PARAM` | `log2(0.001)` | `log2(1024)` | 0 | Hz (2^value) | Master frequency (0.001 – 1024 Hz) |
| `FM_AMT_PARAM` | −1 | +1 | 0 | % | FM attenuverter (1 V/oct) |
| `PW_PARAM` | 0.01 | 0.99 | 0.5 | % | Pulse width |
| `CHAOS_PARAM` | 0 | 1 | 0 | % | Chaos amount |

### Button / Light

| Parameter | Light | Description |
|-----------|-------|-------------|
| `BIPOLAR_PARAM` | `BIPOLAR_LIGHT` | Output range: lit = −5…+5 V (default), unlit = 0…+10 V |

### Enumerations

- `ParamId`: `FREQ_PARAM`, `FM_AMT_PARAM`, `PW_PARAM`, `CHAOS_PARAM`, `BIPOLAR_PARAM`
- `InputId`: `FM_INPUT`, `CLK_INPUT`, `RESET_INPUT`
- `OutputId`: `OUT_OFFSET` (0) … `OUT_MAX` (20); `OUTPUTS_LEN = 20`. Output index is `row * 5 + column`.
- `LightId`: `BIPOLAR_LIGHT`

### Output naming

Outputs are configured as `"<wave> <ratio>"`, e.g.:

| Row | Waveform | Columns |
|-----|----------|---------|
| 0 | Sine | Sine /4, Sine /2, Sine x1, Sine x2, Sine x4 |
| 1 | Triangle | Triangle /4 … Triangle x4 |
| 2 | Saw | Saw /4 … Saw x4 |
| 3 | Pulse | Pulse /4 … Pulse x4 |

## 5. Inputs and Outputs

### Inputs

| Name | Type | Range | Description |
|------|------|-------|-------------|
| `FM_INPUT` | CV | ±10 V | 1 V/oct frequency modulation |
| `CLK_INPUT` | Clock | rising edge ≈ 1 V | One LFO cycle per clock period |
| `RESET_INPUT` | Gate | rising edge ≈ 1 V | Restart all phases from zero |

### Outputs

20 audio/CV outputs, one per `(waveform, ratio)` pair, each **−5…+5 V** (bipolar, default) or **0…+10 V** (unipolar). Outputs that are not connected are skipped in the process loop.

### Bypass

No `configBypass` calls.

## 6. Signal Processing Pipeline

1. **Read controls** — BIPOLAR, PW, CHAOS.
2. **Clock measurement** — accumulate `sinceClock`; on rising edge, if a previous edge exists and the period is sane, set `clockFreq`, `clockValid`, and snap `psi` to the nearest whole base cycle.
3. **Unpatched clock** — clear `clockSeen`, `clockValid`, reset trigger.
4. **Reset** — rising edge → `psi = 0`.
5. **Master frequency** — clocked: `clockFreq`; free: `2^FREQ · 2^(FM · FM_AMT)`; clamp.
6. **Chaos wobble** — multiply `f` by `2^(chaos · 0.5 · wobble)`.
7. **Advance phase** — `psi += f · dt`, wrap to `[0, 4)`.
8. **Per-column phase** — `ph = frac(psi · mult[c])`.
9. **Per-row waveform** — `v = elWave(r, ph, pw)`.
10. **Chaos noise** — add `chaos · 0.6 · noise[r*5+c]`, clamp to `[−1, 1]`.
11. **Scale and write** — bipolar `v · 5`, unipolar `(v+1) · 5`; only if the output is connected.
12. **Display snapshot** — `dispFreq = baseF`, `dispPsi = psi`, `dispExt = ext`.

## 7. Important Functions

### `elWave(int type, float p, float pw)`

Returns one sample of waveform `type` at phase `p` (see §3).

### `ChaosGen::process(float inc)`

Advances the smooth random generator by `inc` (fraction of one random segment per sample) and returns the smoothed value in `[−1, 1]`.

### `ExpressLFO::ExpressLFO()`

Configures the frequency knob in log2 space (`configParam` display base 2, multiplier 1), the FM attenuverter, PW, CHAOS, the BIPOLAR switch (default 1), the three inputs, and the 20 named outputs.

### `ExpressLFO::process(const ProcessArgs &args)`

Main audio callback (see §6).

### `ExpressLFOWidget::appendContextMenu(ui::Menu *menu)`

Adds "Visit my git repo!" (`agmm::addGitLink`) and "Visit my youtube channel!" (`agmm::addYouTubeLink`).

## 8. Mathematical Implementation

### Waveforms

$$
\begin{aligned}
\text{sine}(p) &= \sin(2\pi p)\\
\text{tri}(p) &= \begin{cases}4p & p < 0.25\\ 2 - 4p & p < 0.75\\ 4p - 4 & \text{else}\end{cases}\\
\text{saw}(p) &= 2p - 1\\
\text{pulse}(p) &= \begin{cases}+1 & p < pw\\ -1 & \text{else}\end{cases}
\end{aligned}
$$

### Free-running frequency

$$
f = \operatorname{clamp}\!\left(2^{\text{FREQ} + \text{FM} \cdot \text{FM\_AMT}},\, 0.001,\, 1024\right)
$$

### Clocked frequency

$$
f = \operatorname{clamp}\!\left(1 / T_{\text{clock}},\, 0.001,\, 1024\right)
$$

### Phase relation

$$
\text{ph}_{r,c} = \operatorname{frac}(\psi \cdot \text{mult}[c]), \qquad \text{mult} = \{0.25,\, 0.5,\, 1,\, 2,\, 4\}
$$

### Chaos wobble

$$
f' = f \cdot 2^{\,\text{chaos} \cdot 0.5 \cdot w(t)}
$$

where `w(t) ∈ [−1, 1]` is the smoothed random shared wobble.

### Chaos noise

$$
v' = \operatorname{clamp}(v + \text{chaos} \cdot 0.6 \cdot n_{r,c}(t),\, -1,\, 1)
$$

### Output scaling

$$
V = \begin{cases}
5v & \text{bipolar}\\
5(v+1) & \text{unipolar}
\end{cases}
$$

### Clock phase snap

$$
\psi \leftarrow \operatorname{round}(\psi), \qquad \psi \leftarrow 0 \text{ if } \psi \ge 4
$$

## 9. Performance and Optimization

### CPU Usage

- Per sample: one master phase advance, one shared chaos wobble (if chaos > 0), then for each of 5 columns: phase wrap and 4 waveform evaluations (only for connected outputs), plus chaos noise per connected output. Worst case 20 waveforms + 20 noise generators ≈ a few hundred flops/sample; much less when few outputs are patched.
- Clock/reset Schmitt triggers run every sample.

### Memory Allocation

- No heap allocation in `process()`.
- `ChaosGen` state is 3 floats each; 1 shared + 20 per-output = 63 floats.

### Real-time Processing

- All loops are bounded (5 columns × 4 rows).
- No blocking calls, no locks, no allocation.
- `rack::random::uniform()` used for chaos targets.

### Thread Safety

- Audio thread writes `dispFreq`, `dispPsi`, `dispExt`; UI reads them directly. Torn reads are cosmetic.
- Knob/switch values are read from `params[]` in `process()`; the UI reads them for display.

### Numerical Stability

- `baseF` is clamped to `[0.001, 1024]`.
- Chaos noise is clamped to `[−1, 1]` before scaling.
- Phase is wrapped with `floor` so it cannot grow without bound.
- `sinceClock` is capped at 2000 s to avoid overflow.
- Clock periods outside `(1e-4, 1000)` seconds are rejected.

## 10. Dependencies

### Libraries/Headers

- `plugin.hpp` — VCV Rack core
- `agmm_ui.hpp` — shared AGMM UI helpers
- `YouTubeLoad.hpp` — adds the YouTube link menu entry
- `GitLoad.hpp` — adds the Git link menu entry
- `Knob_arcs.hpp` — shared knob-arc rendering
- Standard: `<cmath>`, `<cstdio>`, `<cstring>`, `<string>`, `<algorithm>`

### External Classes / Functions

- `rack::Module`, `rack::ModuleWidget`, `rack::TransparentWidget`, `rack::dsp::SchmittTrigger`
- `rack::random::uniform`, `rack::math::clamp`, `rack::string::f`
- `agmm::panelBase`, `agmm::bezel`, `agmm::cell`, `agmm::plate`, `agmm::sectionHeader`, `agmm::text`, `agmm::screen`, `agmm::chip`, `agmm::withA`, `agmm::accent`, `agmm::bright`, `agmm::warm`, `agmm::violet`, `agmm::dim`, `agmm::ALIGN_L/C/R`, `agmm::textWidth`
- `agmm::CyanLight`, `agmm::addKnobArcs`, `agmm::addGitLink`, `agmm::addYouTubeLink`
- Widgets: `RoundBigBlackKnob`, `RoundSmallBlackKnob`, `DarkPJ301MPort`, `VCVLightLatch`, `MediumSimpleLight`, `ScrewBlack`

## 11. Summary

`ExpressLFO` is a compact but flexible multi-LFO: one master frequency, four waveforms, five ratios each, all phase-locked through a single master phase. The clock input turns it into a tempo-locked modulation source with automatic phase re-alignment, the reset input gives you a hard sync, and the chaos control adds a musical amount of randomness — both as a slow shared frequency wobble and as per-output noise.

The display is practical: it shows the actual frequency, whether the LFO is clocked or internal, whether the output is bipolar or unipolar, and a live preview of the four x1 waveforms with a playhead and dots. The 4 × 5 output grid makes it easy to patch several related modulation signals without needing multiple LFOs.

Limitations: there is no per-output phase offset, the ratios are fixed (`/4`, `/2`, `x1`, `x2`, `x4`), the chaos generators are not reset by the RESET input, and the clock requires two edges before it is considered valid (so the first clock period falls back to the free-running frequency). For a compact, phase-locked multi-LFO with clock sync and chaos, this is exactly right.