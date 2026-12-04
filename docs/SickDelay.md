<!--
AGMM AUTOMATIC DOCUMENTATION
Source: SickDelay.cpp
-->

# SickDelay

## 1. Overview

`SickDelay` is a **20 HP (300 × 380 px) stereo plate reverb**, built on the same algorithm as the Plateau module: **Jon Dattorro's 1997 "figure-eight" plate reverb**. Despite the name, it is a reverb, not a delay.

Signal path:
L + R → DC block → input low-cut / high-cut (HP + LP) → pre-delay
→ 4 input all-pass diffusers (optional, "DIFF IN")
→ two cross-coupled tank halves, each:
all-pass (LFO-modulated) → delay → high/low damp
→ all-pass (LFO-modulated) → delay,
with the decay gain in the loop
→ 7 output taps per side → DC block → wet L / R
out = dry · input + wet · reverb


Key features:
- Dattorro figure-eight plate reverb (Plateau-style)
- Full Plateau control set: DRY, WET, PRE-DLY, SIZE, DECAY, DIFFUSE, IN LOW / IN HIGH damp, RV LOW / RV HIGH damp (tank), MOD SPD / DEPTH / SHAPE, TUNED mode, DIFF IN, FREEZE, CLEAR
- 7 extra CV inputs (10 V = full range): pre-delay, size, diffusion, decay, mod speed, mod depth, wet
- Freeze (switch **or** gate) and Clear (momentary button **or** gate, with a 4 ms fade-out / wipe / 4 ms fade-in)
- Tuned mode: tiny, pitched tank sizes (0.0025 – 0.08)
- Stereo display: input (dim) and reverb output (bright) as a ~3.5 s scrolling history, L/R meters, pre-delay / size / RT60 estimate / wet readouts, and state chips (FRZ / TUNED / DIFF IN / CLR / MOD)
- Sample-rate independent (all filters, LFOs and buffer sizes follow the engine sample rate)
- DSP lives in `namespace sickplate` so class names cannot clash with other module files

## Module Screenshot

![SickDelay VCV Rack Module](images/SickDelay.png)

## 2. Architecture

### Main Classes

- `SickDelay` — core module, inherits from `rack::Module`
- `SDPanel` — static panel artwork (title, bezel, labelled cells)
- `SDDisplay` — live input/reverb history display
- `SickDelayWidget` — `ModuleWidget` that places the controls, switches, LEDs, jacks and display
- `sickplate::InterpDelay`, `sickplate::Allpass`, `sickplate::OnePoleLP/HP`, `sickplate::TriSawLFO`, `sickplate::Tank`, `sickplate::Dattorro` — DSP

### Inheritance

- `SickDelay` inherits from `rack::Module`
- `SDPanel`, `SDDisplay` inherit from `rack::TransparentWidget`
- `SickDelayWidget` inherits from `rack::ModuleWidget`

### State (grouped)

| Group | Storage |
|-------|---------|
| Reverb instance | `sickplate::Dattorro reverb` |
| Sample rate | `double rvRate` |
| Control cache | `int ctrlCounter`; `Cache cPre, cInLow, cInHigh, cTime, cDecay, cDiff, cRvLow, cRvHigh, cSpeed, cDepth, cShape, cDiffIn` |
| Wet level | `float wetAmount` |
| Freeze | `bool frozenState` |
| Clear | `dsp::SchmittTrigger clearTrigger`; `int clearState`; `float clearGain` |
| Display | `float inBins[118]`, `outBins[118]`; `int binWrite, binCount, binLen`; `float binIn, binOut`; `float meterL, meterR`; `float dispPreMs, dispSizePct, dispRt, dispDepth`; `bool dispFrozen, dispTuned, dispDiffuse, dispClearing` |

## 3. DSP Theory

### Pitch-to-Hz mapping

All damp knobs use a **pitch** value `p ∈ [0, 10]` mapped to Hz:

$$
f(p) = 440 \cdot 2^{\,p - 5}
$$

So `p = 0 → 13.75 Hz`, `p = 5 → 440 Hz`, `p = 10 → 14 080 Hz`.

### InterpDelay

A circular buffer with linear interpolation. `process()` writes `input`, then reads at `wp - cur` with fractional interpolation:

$$
\text{out} = \text{buf}[\text{rp}] + \varepsilon\,(\text{buf}[\text{rp}-1] - \text{buf}[\text{rp}])
$$

where `err = t − floor(t)`. `tap(i)` reads the sample written `i` samples ago (used for the tank's 7 output taps).

### Allpass (Schroeder)

Built on `InterpDelay`:

$$
\text{sum} = \text{in} + \text{delayOut}\cdot g, \quad \text{out} = \text{delayOut} - \text{sum}\cdot g, \quad \text{delayIn} = \text{sum}
$$

### One-pole low-pass / high-pass

- LP: `b = exp(−2π f / fs)`, `a = 1 − b`, `z = a·in + b·z`, `out = z`
- HP: `b1 = exp(−2π f / fs)`, `a0 = (1 + b1)/2`, `a1 = −a0`, `y = a0·x + a1·x₁ + b1·y₁`

Both clamp `f` to `[1, fs/2 − 1]` and re-apply the last cutoff on sample-rate change.

### TriSaw LFO

Adjustable reversal point `r ∈ (0.0001, 0.999)`; `riseRate = 1/r`, `fallRate = −1/(1−r)`. Output is scaled to `[−1, 1]`. Used to modulate the 4 all-pass delays in the tank.

### Tank (Dattorro)

Constants (base rate = 29 761 Hz, Dattorro's rate):

| Left chain | Right chain |
|------------|-------------|
| `kLApf1 = 672` | `kRApf1 = 908` |
| `kLDelay1 = 4453` | `kRDelay1 = 4217` |
| `kLApf2 = 1800` | `kRApf2 = 2656` |
| `kLDelay2 = 3720` | `kRDelay2 = 3163` |

Output taps (per side, 7 each): `kTapBase = {266, 2974, 1913, 1996, 1990, 187, 1066}` (scaled by `srScale = fs / 29761`).

LFO base frequencies: `{0.10, 0.15, 0.12, 0.18} Hz`; max excursion `16` samples.

**Signal path (per sample, per channel):**

1. Four LFOs update the four modulated all-pass delays: `d = LFO·excursion + baseDelay`.
2. `decay = frozen ? 1.0 : decayParam`.
3. Left chain: `leftSum += leftIn`; through `lApf1`, `lDelay1`, then a damping stage `(lDelay1.out·(1−fade) + LP(lDelay1.out)·fade)`, then `lApf2`, `lDelay2`.
4. Right chain: same, with `rightSum += rightIn`.
5. **Cross-coupling**: `rightSum = lDelay2.out·decay`, `leftSum = rDelay2.out·decay`. So the signal alternates sides on each full trip — the figure-eight.
6. **Output**: 7 taps per side summed (alternating signs) through a 20 Hz DC block, then ×0.5.

The **damping `fade`** is used only for freeze: when frozen it fades the high/low damping filters out of the loop over ~1 s (so the tank becomes a pure delay-line loop with `decay = 1`, giving an infinite hold). When unfrozen it fades them back in over ~1 s.

**Freeze**: `decay → 1`, `fadeDir = −1` (damping bypassed over ~1 s). Output is still DC-blocked, so the loop is stable.

**`setDiffusion(d)`**: gain `g = (d/10)·0.7`, assigned as `lApf1.gain = −g`, `lApf2.gain = +g`, same for R. At `d = 0` all all-passes are transparent; at `d = 10` they have gain ±0.7.

### Dattorro (full reverb)

**Input conditioning (mono feed to the tank):**

1. Each channel through a 20 Hz DC block (`lDC`, `rDC`).
2. `L + R` → one-pole LP (input high-cut) → one-pole HP (input low-cut).
3. → pre-delay (0.5 s max).
4. → four input all-passes (`taps = {141, 107, 379, 277}`, gains `{0.75, 0.75, 0.625, 0.625}`).
5. `feed = preDelay·(1 − diffIn) + inApf4·diffIn`, where `diffIn ∈ {0,1}` is the DIFF IN switch.
6. `tank.process(feed, feed, &wetL, &wetR)`.

Note the input diffusers have **fixed** gains; the DIFF IN switch only toggles whether the pre-delay is passed through them. The **tank** diffusion is controlled by the `DIFFUSION` knob.

### Control mapping (in `updateControls()`)

| Control | Mapping |
|---------|---------|
| `PREDELAY_PARAM` + CV | `clamp(knob + cv·0.5, 0, 0.5)` s |
| `IN_LOW_PARAM` | `pitch = 10 − inLow` → `inputHpf` cutoff |
| `IN_HIGH_PARAM` | `pitch = inHigh` → `inputLpf` cutoff |
| `SIZE_PARAM` + CV | normal: `timeScale = 0.01 + 3.99·size²`; tuned: `timeScale = 0.0025·2^(5·size)` |
| `DIFFUSION_PARAM` + CV | `clamp(knob + cv·10, 0, 10)` → tank diffusion |
| `DECAY_PARAM` + CV | `clamp(knob + cv·0.8999, 0.1, 0.9999)`, then `decayShaped = 2·decay − decay²` |
| `REV_LOW_PARAM` | `pitch = 10 − rvLow` → tank low-cut |
| `REV_HIGH_PARAM` | `pitch = rvHigh` → tank high-cut |
| `MOD_SPEED_PARAM` + CV | `clamp(knob + cv, 0, 1)`, `speedMul = speed²·99 + 1` (1 – 100×) |
| `MOD_DEPTH_PARAM` + CV | `clamp(knob + cv·16, 0, 16)` → tank mod depth |
| `MOD_SHAPE_PARAM` | LFO reversal point (0.5 = triangle) |
| `WET_PARAM` + CV | `clamp(knob + cv, 0, 1)` |

### Decay shaping

$$
\text{decayShaped} = 2\,\text{decay} - \text{decay}^2
$$

So `0.1 → 0.19`, `0.5 → 0.75`, `0.7 → 0.91`, `0.9999 → ~0.9999`.

### RT60 estimate (for display)

Each full figure-eight trip applies `decayShaped` four times. The trip time is `0.7254 s · timeScale`. Then:

$$
\text{RT60} = \frac{0.7254 \cdot \text{timeScale} \cdot 0.75}{|\log_{10}(\text{decayShaped})|}
$$

If `decayShaped ≥ 0.99995` (≈ infinite decay), the display shows `RT INF`.

### Freeze / Clear

- **Freeze** (switch or gate > 2 V): `reverb.freeze(true)` sets `decay → 1` and fades damping out over ~1 s. When unfrozen, `decay → decayParam` and damping fades back in.
- **Clear** (button or gate): a `dsp::SchmittTrigger` starts a 3-state machine:
  1. **Fade out** (`clearGain` 1 → 0 over 4 ms, applied to the reverb input)
  2. **Wipe** (`reverb.clear()`)
  3. **Fade in** (`clearGain` 0 → 1 over 4 ms)

### Dry / wet mix

$$
\text{out} = \text{in}\cdot\text{dry} + \text{wet}\cdot\text{wetAmount}
$$

The dry path is the **ungated** input; the reverb is fed `input·clearGain` only.

### Numerical safety

- After `process()`, if `wetL` or `wetR` is non-finite, the reverb is cleared and the wet outputs are zeroed.
- All filters are bounded; the tank never needs a soft-clip because `decay ≤ 1`, damping removes high frequencies, and the 20 Hz DC blocks prevent accumulation.

## 4. Parameters and Controls

### Knobs

| Parameter | Min | Max | Default | Unit | Description |
|-----------|-----|-----|---------|------|-------------|
| `DRY_PARAM` | 0 | 1 | 1 | % | Dry level |
| `WET_PARAM` | 0 | 1 | 0.5 | % | Wet (reverb) level |
| `PREDELAY_PARAM` | 0 | 0.5 | 0 | ms | Pre-delay |
| `IN_LOW_PARAM` | 0 | 10 | 10 | Hz (pitch) | Input low-cut cutoff (10 = off) |
| `IN_HIGH_PARAM` | 0 | 10 | 10 | Hz (pitch) | Input high-cut cutoff (10 = off) |
| `SIZE_PARAM` | 0 | 1 | 0.5 | % | Size (tank time scale) |
| `DIFFUSION_PARAM` | 0 | 10 | 10 | – | Tank diffusion (all-pass gain 0 – 0.7) |
| `DECAY_PARAM` | 0.1 | 0.9999 | 0.7 | % | Decay |
| `REV_LOW_PARAM` | 0 | 10 | 10 | Hz (pitch) | Tank low-cut cutoff (10 = off) |
| `REV_HIGH_PARAM` | 0 | 10 | 10 | Hz (pitch) | Tank high-cut cutoff (10 = off) |
| `MOD_SPEED_PARAM` | 0 | 1 | 0 | % | Modulation speed (LFO multiplier 1–100×) |
| `MOD_DEPTH_PARAM` | 0 | 16 | 0.5 | – | Modulation depth (samples) |
| `MOD_SHAPE_PARAM` | 0 | 1 | 0.5 | % | Modulation shape (LFO reversal point) |

### Switches / Button

| Parameter | LED | Description |
|-----------|-----|-------------|
| `FREEZE_SWITCH` | `FREEZE_LIGHT` (violet) | Freeze |
| `TUNED_SWITCH` | `TUNED_LIGHT` (cyan) | Tuned mode (tiny, pitched sizes) |
| `DIFFUSE_INPUT_SWITCH` | `DIFFUSE_LIGHT` (cyan) | Input diffusion on/off (default On) |
| `CLEAR_BUTTON` | `CLEAR_LIGHT` (violet) | Clear (momentary) |

### Enumerations

- `ParamId`: `DRY_PARAM`, `WET_PARAM`, `PREDELAY_PARAM`, `IN_LOW_PARAM`, `IN_HIGH_PARAM`, `SIZE_PARAM`, `DIFFUSION_PARAM`, `DECAY_PARAM`, `REV_LOW_PARAM`, `REV_HIGH_PARAM`, `MOD_SPEED_PARAM`, `MOD_DEPTH_PARAM`, `MOD_SHAPE_PARAM`, `FREEZE_SWITCH`, `CLEAR_BUTTON`, `TUNED_SWITCH`, `DIFFUSE_INPUT_SWITCH`
- `InputId`: `LEFT_INPUT`, `RIGHT_INPUT`, `FREEZE_GATE_INPUT`, `CLEAR_GATE_INPUT`, `PREDELAY_CV_INPUT`, `SIZE_CV_INPUT`, `DIFFUSION_CV_INPUT`, `DECAY_CV_INPUT`, `MOD_SPEED_CV_INPUT`, `MOD_DEPTH_CV_INPUT`, `WET_CV_INPUT`
- `OutputId`: `OUT_L_OUTPUT`, `OUT_R_OUTPUT`
- `LightId`: `FREEZE_LIGHT`, `TUNED_LIGHT`, `DIFFUSE_LIGHT`, `CLEAR_LIGHT`

## 5. Inputs and Outputs

### Inputs

| Name | Type | Range | Description |
|------|------|-------|-------------|
| `LEFT_INPUT` | Audio | ±10 V | Left (mono if R empty) |
| `RIGHT_INPUT` | Audio | ±10 V | Right |
| `FREEZE_GATE_INPUT` | Gate | > 2 V | Freeze |
| `CLEAR_GATE_INPUT` | Gate | Schmitt 0.1 / 2 V | Clear |
| `PREDELAY_CV_INPUT` | CV | 0–10 V (0.5 s) | Pre-delay |
| `SIZE_CV_INPUT` | CV | 0–10 V | Size |
| `DIFFUSION_CV_INPUT` | CV | 0–10 V (×10) | Diffusion |
| `DECAY_CV_INPUT` | CV | 0–10 V (×0.8999) | Decay |
| `MOD_SPEED_CV_INPUT` | CV | 0–10 V | Modulation speed |
| `MOD_DEPTH_CV_INPUT` | CV | 0–10 V (×16) | Modulation depth |
| `WET_CV_INPUT` | CV | 0–10 V | Wet |

### Outputs

| Name | Type | Range | Description |
|------|------|-------|-------------|
| `OUT_L_OUTPUT` | Audio | ±10 V | Left |
| `OUT_R_OUTPUT` | Audio | ±10 V | Right |

### Bypass

`configBypass(LEFT_INPUT, OUT_L_OUTPUT)` and `configBypass(RIGHT_INPUT, OUT_R_OUTPUT)`.

## 6. Signal Processing Pipeline

1. **Sample-rate check** — `initReverb(sr)` if `args.sampleRate != rvRate`.
2. **Control refresh** — `updateControls()` every 8 samples; CV-add and push changes to the reverb via `Cache` values.
3. **Input read** — `inL`, `inR`; `dryR = R if connected else L` (mono-normal dry).
4. **Freeze** — switch OR gate > 2 V → `reverb.freeze(freezeOn)`, update LED and `dispFrozen`.
5. **Clear** — button (10·param) or gate → Schmitt trigger → 3-state fade-out / wipe / fade-in; `dispClearing`.
6. **Reverb** — `reverb.process(inL·clearGain, inR·clearGain)`.
7. **Finite check** — if either wet output is non-finite, `reverb.clear()` and zero the wet.
8. **Mix** — `outL = inL·dry + wetL·wetAmount`, `outR = dryR·dry + wetR·wetAmount`.
9. **Meters** — peak decay at ~200 ms.
10. **Display binning** — peak of `max(|inL|,|inR|)` and of `max(|wetL|,|wetR|)` per 30 ms bin; 118 bins → ~3.5 s history.

## 7. Important Functions

### `sickplate::InterpDelay::resize(len)` / `setDelayTime(t)` / `process()` / `tap(i)` / `clear()`

Delay-line primitives used everywhere in the tank and input section.

### `sickplate::Allpass::process()`

Schroeder all-pass built on `InterpDelay`.

### `sickplate::Tank::init(sr, maxTimeScale, lfoPadding)`

Sizes all delay lines for `timeScale ≤ maxTimeScale` (4.0 from `Dattorro::init`) and re-applies stored parameters.

### `sickplate::Tank::process(leftIn, rightIn, *leftOut, *rightOut)`

The figure-eight tank (see §3).

### `sickplate::Dattorro::init(sr)`

Resizes pre-delay, 4 input all-passes, pre-delay, tank, resets all filters, and clears state.

### `SickDelay::initReverb(double sr)`

Calls `reverb.init(sr)`, sets `rvRate`, `binLen = max(1, 0.03·sr)`, and resets every control cache so the next `updateControls()` re-pushes all values.

### `SickDelay::onSampleRateChange()`

Calls `initReverb(APP->engine->getSampleRate())`.

### `SickDelay::onReset(const ResetEvent&)`

Calls `reverb.clear()`.

### `SickDelay::updateControls()`

Reads knobs and CVs, applies pitch-to-Hz / shaped-decay / tuned-size mapping, updates caches, and writes changed values into the reverb. Also updates display fields and the RT60 estimate.

### `SickDelay::process(const ProcessArgs&)`

Main audio callback (see §6).

### `SickDelayWidget::appendContextMenu(Menu*)`

Adds "Visit my youtube channel!" (`agmm::addYouTubeLink`) and "Visit my git repo!" (`agmm::addGitLink`).

## 8. Mathematical Implementation

### Pitch to Hz

$$
f(p) = 440\cdot 2^{\,p-5}
$$

### Size to tank time scale

Normal mode:

$$
\text{timeScale} = 0.01 + 3.99\cdot\text{size}^2 \quad (0.01 \text{–} 4.0)
$$

Tuned mode (tiny, pitched):

$$
\text{timeScale} = 0.0025\cdot 2^{\,5\cdot\text{size}} \quad (0.0025 \text{–} 0.08)
$$

### Decay shaping

$$
\text{decayShaped} = 2\,\text{decay} - \text{decay}^2
$$

### Tank diffusion

$$
g = \frac{\text{diffusion}}{10}\cdot 0.7,\quad \text{AP}_{1}.\text{gain} = -g,\quad \text{AP}_{2}.\text{gain} = +g
$$

### LFO frequencies

$$
f_i = \{0.10, 0.15, 0.12, 0.18\}\,\text{Hz}\times (s^2\cdot 99 + 1)
$$

where `s ∈ [0, 1]` is the MOD SPEED knob (so the range is 1× – 100×, i.e. 0.10 – 18 Hz base).

### LFO excursion

$$
\text{excursion} = \text{depth}\cdot 16\cdot\frac{f_s}{29761}\ \text{samples}
$$

### Delay-line read

$$
\text{out} = \text{buf}[\text{rp}] + \varepsilon\,(\text{buf}[\text{rp}-1] - \text{buf}[\text{rp}]),\quad \varepsilon = t - \lfloor t\rfloor
$$

### RT60 estimate

$$
\text{RT60} = \frac{0.7254 \cdot \text{timeScale} \cdot 0.75}{|\log_{10}(\text{decayShaped})|}
$$

### Dry/wet mix

$$
\text{out} = \text{in}\cdot\text{dry} + \text{wet}\cdot\text{wetAmount}
$$

### Clear fade

$$
\text{clearGain} \mathrel{-}= \frac{\Delta t}{0.004} \quad\text{(fade-out)},\qquad
\text{clearGain} \mathrel{+}= \frac{\Delta t}{0.004} \quad\text{(fade-in)}
$$

### Freeze fade

$$
\text{fade} \mathrel{+}= \frac{\text{fadeDir}}{f_s},\quad \text{fade} \in [0, 1],\quad \text{fadeDir} = \begin{cases}-1 & \text{freeze}\\ +1 & \text{unfreeze}\end{cases}
$$

## 9. Performance and Optimization

### CPU Usage

- Per sample: 8 delay-line reads/writes + 4 LFOs + 4 one-pole filters + 4 all-passes + 7 output taps × 2 + pre-delay + 4 input all-passes. Roughly 60–100 flops/sample at 48 kHz.
- Controls refreshed every 8 samples; CV/knob comparison is cheap (`Cache` values).
- Display binning runs once per 30 ms bin.

### Memory Allocation

- Tank: 8 delay lines sized for `timeScale ≤ 4`, plus the 7 output taps and LFO padding. Roughly **2–4 MB** at 48 kHz depending on ratio; no allocation in `process()`.
- Pre-delay: 0.5 s mono buffer.
- Input all-passes: 4 short buffers.
- Display: 2 × 118 floats.

### Real-time Processing

- All loops are bounded.
- No heap allocation, no blocking, no locks.
- `dsp::SchmittTrigger` for the clear gate.

### Thread Safety

- Audio thread writes all DSP state and display snapshots (`inBins`, `outBins`, meters, readouts, state booleans).
- UI thread reads them lock-free; any inconsistency is purely cosmetic (torn read).

### Numerical Stability

- All wet outputs are checked for `std::isfinite`; if the tank diverges, it is cleared and the wet is zeroed.
- `decay ≤ 1` (freeze holds exactly at 1).
- Damping filters remove high-frequency energy each repeat.
- 20 Hz DC blocks at the input and output prevent DC accumulation in the tank.
- All one-pole filters clamp their cutoff to `[1 Hz, fs/2 − 1]`.

## 10. Dependencies

### Libraries/Headers

- `plugin.hpp` — VCV Rack core
- `agmm_ui.hpp` — shared AGMM UI helpers
- `YouTubeLoad.hpp` — adds the YouTube link menu entry
- `GitLoad.hpp` — adds the Git link menu entry
- `Knob_arcs.hpp` — shared knob-arc rendering
- Standard: `<cmath>`, `<cstdio>`, `<cstdint>`, `<cstring>`, `<vector>`, `<algorithm>`

### External Classes

- `rack::Module`, `rack::ModuleWidget`, `rack::TransparentWidget`, `rack::dsp::SchmittTrigger`
- `agmm::panelBase`, `agmm::bezel`, `agmm::cell`, `agmm::text`, `agmm::screen`, `agmm::plotFrame`, `agmm::chip`, `agmm::meter`, `agmm::withA`, `agmm::violet`, `agmm::accent`, `agmm::bright`, `agmm::dim`, `agmm::ALIGN_L/C/R`
- `agmm::CyanLight`, `agmm::VioletLight`
- `agmm::addKnobArcs`, `agmm::addYouTubeLink`, `agmm::addGitLink`
- `RoundSmallBlackKnob`, `CKSS`, `VCVButton`, `SmallLight`, `DarkPJ301MPort`, `ScrewBlack`
- `rack::math::clamp`

## 11. Summary

Despite the name, `SickDelay` is a **Dattorro figure-eight plate reverb** — a full port of the Plateau algorithm with the same control set, plus seven CV inputs, freeze and clear. It sounds lush, wide and stereo (the tank's cross-coupling guarantees a wide image even from a mono input), and the `TUNED` mode turns it into a pitched, plate-sized resonator.

The display shows the input level (dim bars) and the reverb output (bright bars, violet when frozen) as a ~3.5 s scrolling history, with L/R meters, pre-delay / size / RT60 estimate / wet readouts, and state chips (FRZ / TUNED / DIFF IN / CLR / MOD). If the tank ever becomes non-finite, the module self-clears, and the CLEAR button / gate lets you wipe the tails at any time with a graceful 4 ms crossfade.

The main limitations are: the input diffusion gains are fixed (only on/off via DIFF IN — the diffusion knob controls the tank, not the input), there's no separate L/R size or decay, and the display's pitch→Hz readouts use a linear approximation, so the actual cutoff at a given knob position is the exponential `440·2^(p−5)` regardless of what the numeric display shows. For a more controlled multi-FX with pitch tracking, look elsewhere; for a beautiful, playable plate reverb with CV over everything that matters, this is exactly right.