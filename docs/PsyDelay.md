# PsyDelay

## 1. Overview

# PsyDelay

## 1. Overview

`PsyDelay` is a 36 HP (540 × 380 px) psychedelic stereo delay with a rich set of self-modulation features. Its core is a modulated stereo delay line (up to ~2 s) with feedback, reverse playback, ping-pong and phase-flip stereo routing, plus an input gate and a chain of character effects on the wet path: time modulation, crossfeed, glitch, ring mod, sample-rate reduction, bitcrush, feedback/howl, freeze, drive, colour (band-limiting) filtering, and an optional clock-synced tempo lock.

Signal path: 
in → input gate → [+ feedback] → lo/hi-cut → 5 V soft-clip → delay line
→ cubic read (slewed, LFO-modulated time, optional clock sync, reverse)
→ glitch, ring mod, sample-rate reduction, bitcrush → feedback
(crossfeed, howl) / freeze → drive → phase flip → dry/wet mix → out


Key features:
- Stereo delay up to ~2 s, exponential time control (Surge XT style) with tape-like glide
- Independent L/R time knobs (`TIME L`, `TIME R`)
- Optional tempo sync via a `CLOCK` input: each `TIME` knob becomes a note-division selector (14 divisions)
- Reverse playback, ping-pong, phase-flip routing
- Input gate with adjustable threshold and hysteresis
- Modulated time: sine LFO or smoothed-random "chaos"
- Crossfeed between channels in the feedback loop (or full crossfeed in ping-pong)
- Glitch: random held jumps of the read taps (30–300 ms), slewed in
- Ring mod with a pitch-swept carrier (55 Hz – 1.76 kHz)
- Sample-rate reduction (1–64 sample hold)
- Bitcrusher (quantize to 1/6 steps)
- Howl: feedback boost into self-oscillation, held by a ±5 V soft clipper
- Freeze (holds and slowly decays the buffer)
- Drive (level-preserving tanh saturation)
- Colour: 20 Hz high-pass + 2-pole low-pass inside the feedback loop
- Live delay-line timeline display with tap markers, mod wobble, glitch ring, L/R meters, and state chips
- All switches have LEDs (violet for FREEZE, cyan for the rest)

## Module Screenshot

![PsyDelay VCV Rack Module](images/PsyDelay.png)

## 2. Architecture

### Main Classes

- `PsyDelay` — core module class, inherits from `rack::Module`
- `PDPanelBackground` — static panel artwork (title, bezel, knob/switch/jack cells, captions)
- `PDDisplayWidget` — live delay-line timeline display
- `PsyDelayWidget` — `ModuleWidget` that places all controls, jacks, switches, LEDs and the display; also adds context-menu links

### Inheritance

- `PsyDelay` inherits from `rack::Module`
- `PDPanelBackground`, `PDDisplayWidget` inherit from `rack::TransparentWidget`
- `PsyDelayWidget` inherits from `rack::ModuleWidget`

### Layout constants (source-level)

| Constant | Value | Meaning |
|----------|-------|---------|
| `PD_BINS` | 130 | display overview bins (2 px each, 260 px timeline) |
| `PD_PANEL_W` | 540 (36 HP) | panel width |
| `PD_PANEL_H` | 380 | panel height |
| `PD_DISP_X/Y` | 124 / 34 | display origin |
| `PD_DISP_W/H` | 292 / 152 | display size |
| `PD_NDIV` | 14 | clock-sync note divisions |
| `PD_LCOL[2]` | {36, 88} | left block columns |
| `PD_RCOL[2]` | {452, 504} | right block columns |
| `PD_KTOP[4]` | {58, 108, 158, 208} | knob cell rows |
| `PD_SW_TOP` | 200 | switch row top |
| `PD_JACK_TOP` | 283 | jack row top |

### State (grouped)

| Group | Storage |
|-------|---------|
| Delay buffers | `std::vector<float> delayL`, `delayR` (2 s + 1 sample) |
| Write head | `int writePos` |
| Sample rate | `float sampleRate` |
| Loop filters | `float hpL, hpR`; `float lp1L, lp2L, lp1R, lp2R`; `float hpCoef, lpCoef, slewCoef, lastColor` |
| Smoothed delay times | `float delaySmL, delaySmR` (samples, `<0` = uninitialised) |
| LFO | `float lfoPhase` |
| Chaos | `float chaosTimer`; `float chaosL, chaosR, chaosTL, chaosTR` |
| Clock sync | `rack::dsp::SchmittTrigger clockTrig`; `float clockCount, clockPeriod`; `bool clockSeen, clockValid` |
| Ring mod | `float ringPhase` |
| Glitch | `std::mt19937 rng`; `std::uniform_real_distribution<float> dist`; `float glitchOffTarget, glitchOffSm, glitchSlew`; `int glitchHoldLeft` |
| SRR | `float srrCounter`, `lastWetL`, `lastWetR` |
| Input gate | `float gateEnv, gateGain`; `bool gateState` |
| Display | `float peakBins[130]`, `int peakWriteBin, lastBin`; `float dispReadAge, dispReadAgeR, dispMod`; `float dispTimeSecL, dispTimeSecR`; `int dispDivL, dispDivR`; `float glitchFlash`; `float meterL, meterR`; `bool dispGateActive, dispGateOpen` |

## 3. DSP Theory

### Delay time (free mode)

The `TIME L` / `TIME R` knob plus `TIME CV` maps exponentially to a delay time (Surge XT style):

$$
t_{\text{norm}} = \text{clamp}(\text{knob} + \text{timeCV}/10, 0, 1)
$$

$$
t_{\text{delay}} = \min\!\left(2^{-8 + 9 \cdot t_{\text{norm}}},\; \frac{N_{\text{buf}} - 4}{f_s}\right) \; \text{seconds}
$$

This gives roughly **3.9 ms to 2 s** across the knob range. The knob's own Rack display uses the same exponential mapping (`configParam` arguments: unit `" s"`, display base `512`, display multiplier `1/256`, display offset `0`).

### Delay time (clocked mode)

When a clock is patched and validated, each knob selects a **note division** (index `min(int(t_norm · 14), 13)`) into `PD_DIV_NAMES` / `PD_DIV_BEATS`:

| Index | Name | Beats |
|-------|------|-------|
| 0 | 1/32 | 0.125 |
| 1 | 1/16T | 1/6 |
| 2 | 1/16 | 0.25 |
| 3 | 1/8T | 1/3 |
| 4 | 1/16. | 0.375 |
| 5 | 1/8 | 0.5 |
| 6 | 1/4T | 2/3 |
| 7 | 1/8. | 0.75 |
| 8 | 1/4 | 1.0 |
| 9 | 1/2T | 4/3 |
| 10 | 1/4. | 1.5 |
| 11 | 1/2 | 2.0 |
| 12 | 1/2. | 3.0 |
| 13 | 1 BAR | 4.0 |

The resulting time is `clockPeriod · beats`, then halved or doubled until it fits in `[0.002 s, (bufferSize-4)/sr]`.

### Time glide

Both channels glide towards their target with a one-pole smoother:

$$
\tau_{\text{glide}} \approx 40 \text{ ms}, \qquad d_{\text{sm}} \leftarrow d_{\text{sm}} + (d_{\text{target}} - d_{\text{sm}})\cdot\bigl(1 - e^{-1/(0.04 f_s)}\bigr)
$$

### Clock measurement

`clockTrig.process(v, 0.1f, 1.f)` detects a rising edge. The period is measured as `clockCount · Δt`. If a new period is within 15% of the previous one it is blended (`0.3` weight) to reject jitter; otherwise it is replaced. After ~8 s with no pulse the clock is considered invalid and the delay falls back to free mode.

### Modulation

Two sources:

- **Sine LFO** (default): 0.6 Hz; the right channel is offset by 0.25 phase. `modL = sin(2π·lfoPhase)`, `modR = sin(2π·(lfoPhase + 0.25))`.
- **Chaos** (`CHAOS_SWITCH` on): targets are drawn from `uniform(0..1)·2 − 1` at 1.5 Hz, then smoothed by a one-pole with coefficient `min(1, 4·Δt)`.

The delay time is modulated by up to **±3%** of the current smoothed delay:

$$
d_L = d_{\text{smL}}\,(1 + m_L \cdot \text{depth} \cdot 0.03), \qquad d_R = d_{\text{smR}}\,(1 + m_R \cdot \text{depth} \cdot 0.03)
$$

### Read position

For forward playback, `readPos = writePos − d`. For reverse playback, `readPos = writePos + d` (with wrap). Both are then wrapped into the circular buffer.

### Read interpolation

Reads are performed with a **cubic Hermite** (`pdReadCubic`) interpolation, giving clean pitch glides and tape-like behaviour:

$$
\text{out} = ((c_3 f + c_2) f + c_1) f + y_1,\quad
c_1 = \tfrac{1}{2}(y_2 - y_0),\;
c_2 = y_0 - 2.5 y_1 + 2 y_2 - 0.5 y_3,\;
c_3 = \tfrac{1}{2}(y_3 - y_0) + 1.5 (y_1 - y_2)
$$

### Glitch

While no glitch is active, per sample there is a probability `glitchAmount · 8 · Δt` (up to ~8 events/s) of starting one. A new target is drawn as

$$
\text{target} = (\text{rand}\cdot 2 - 1)\cdot \text{glitchAmount}\cdot 0.5\cdot N_{\text{buf}}
$$

so up to ±1 s at maximum glitch. The hold lasts `(0.03 + 0.27·rand)·f_s` samples (30–300 ms), after which the target returns to 0. The offset is slewed into position with a ~6 ms coefficient:

$$
g_{\text{sm}} \leftarrow g_{\text{sm}} + (g_{\text{target}} - g_{\text{sm}})\cdot\bigl(1 - e^{-1/(0.006 f_s)}\bigr)
$$

The same offset is added (and clamped) to both channel delay times.

### Ring mod

The carrier sweeps with the `RING` knob:

$$
f_c = 55 \cdot 2^{5\cdot\text{ringAmount}} \;\; (55\text{ Hz} \text{ to } 1.76\text{ kHz})
$$

The effect fades in over the first quarter of the knob:

$$
\text{ringMix} = \min(1, 4\cdot\text{ringAmount})
$$

$$
\text{wet} = \text{wet}\,(1 - \text{ringMix}) + \text{wet}\cdot \sin(2\pi f_c t)\cdot \text{ringMix}
$$

### Sample-rate reduction

The wet signal is held for `step = 2^(srr·6)` samples, i.e. **1 to 64 samples**. Each time the counter passes `step`, the current wet samples are latched; otherwise the latched values are output.

### Bitcrusher

$$
\text{wet} \leftarrow \frac{\text{round}(\text{wet} \cdot 6)}{6}
$$

### Feedback / howl / crossfeed

$$
\text{fbAmt} = \text{feedback} + \text{howl}\cdot 0.5 \;\;(\text{up to } 1.7)
$$

$$
cf = \begin{cases} 1 & \text{ping-pong}\\ \text{crossMod} & \text{otherwise}\end{cases}
$$

$$
\text{fbL} = \text{fbAmt}\,[(1-cf)\,\text{wetL} + cf\,\text{wetR}], \quad
\text{fbR} = \text{fbAmt}\,[(1-cf)\,\text{wetR} + cf\,\text{wetL}]
$$

In ping-pong, the gated input is mono-summed into the left line and the right input is set to 0 (`inWL = ½(inWL+inWR)`, `inWR = 0`), so repeats bounce L → R → L.

The howl range pushes feedback above unity; the ±5 V soft clipper in the buffer holds the result in a stable self-oscillation.

### Feedback-loop band-limiting (Colour)

The signal entering the buffer is `in + fb`, then filtered:

1. **20 Hz high-pass** (DC blocker): `hp += hpCoef·(x − hp)`; `x −= hp`, with `hpCoef = 1 − e^{−2π·20/f_s}`.
2. **2-pole low-pass** cascaded one-poles, with cutoff:

$$
fc = \min\!\left(250\cdot 80^{\,t_{01}},\; 0.45\,f_s\right), \quad t_{01} = \frac{\text{color} - 0.01}{0.49}
$$

so **250 Hz to 20 kHz** as the `TONE` knob is opened. The coefficient is `lpCoef = 1 − e^{−2π fc / f_s}`.

### Delay-line write / freeze

The filtered feedback signal is soft-clipped and written into the buffer:

$$
\text{buf}[\text{writePos}] = \text{pdSoftLimit}(\text{lp2})
$$

where `pdSoftLimit` is a cubic soft-clipper saturating at ±5 V:

$$
\text{pdSoftLimit}(x) = 5\,\frac{n\,(27+n^2)}{27+9n^2},\quad n = \text{clamp}(0.2\,x,\, -3,\,3)
$$

Non-finite inputs are replaced with 0. When frozen, the buffer at `writePos` is instead multiplied by `0.999` per sample (slow decay).

### Drive

Level-preserving tanh saturation:

$$
\text{out} = \frac{5\,\tanh(0.2\cdot\text{wet}\cdot\text{drive})}{\text{drive}}, \qquad \text{drive} = 1 + \text{driveParam}
$$

So at `driveParam = 0` the stage is near-unity for small signals and caps at ±5 V; at higher settings the curve saturates but the maximum output scales down (normalised).

### Phase flip

When enabled, `outR = −outR`.

### Dry/wet mix

Linear crossfade between the ungated dry input and the wet path:

$$
\text{out} = \text{in}\,(1-\text{mix}) + \text{wet}\cdot\text{mix}
$$

### Input gate

Threshold is `gateT = clamp(gateParam + gateCv/10, 0, 1) · 5 V`. The level detector is `max(|L|,|R|)·1.5708` (sine-peak-calibrated), smoothed with attack/release coefficients 800/s and 20/s. The gate opens with 20% hysteresis:

$$
\text{open} = \text{env} \ge \bigl(\text{state} ? 0.8\cdot\text{gateT} : \text{gateT}\bigr)
$$

Gain is smoothed at 200/s. **The gate affects only the signal entering the delay line and feedback; the dry path is not gated.**

## 4. Parameters and Controls

### Knobs (left block — DELAY)

| Parameter | Min | Max | Default | Display | Description |
|-----------|-----|-----|---------|---------|-------------|
| `TIME_L_PARAM` | 0 | 1 | 0.6 | 3.9 ms–2 s (or note division) | Delay time, left |
| `TIME_R_PARAM` | 0 | 1 | 0.6 | 3.9 ms–2 s (or note division) | Delay time, right |
| `FEEDBACK_PARAM` | 0 | 1.2 | 0.5 | 0–120% | Feedback |
| `CROSS_MOD_PARAM` | 0 | 1 | 0 | 0–100% | Crossfeed between channels |
| `MIX_PARAM` | 0 | 1 | 0.5 | 0–100% | Dry/wet |
| `COLOR_PARAM` | 0.01 | 0.5 | 0.35 | 2–100% | Feedback hi-cut (250 Hz – 20 kHz) |
| `DRIVE_PARAM` | 0 | 3 | 0 | 1×–4× | Drive (saturation) |
| `MOD_DEPTH_PARAM` | 0 | 1 | 0.2 | 0–100% | Time modulation depth |

### Knobs (right block — FX)

| Parameter | Min | Max | Default | Description |
|-----------|-----|-----|---------|-------------|
| `HOWL_PARAM` | 0 | 1 | 0 | Howl (pushes feedback into self-oscillation) |
| `RING_MOD_PARAM` | 0 | 1 | 0 | Ring mod amount (carrier pitch rises with the knob) |
| `GLITCH_PARAM` | 0 | 1 | 0 | Glitch |
| `GATE_THRESH_PARAM` | 0 | 1 | 0 | Input gate threshold (0–5 V) |
| `SRR_PARAM` | 0 | 1 | 0 | Sample-rate reduction (1–64 sample hold) |

### Switches (each with an LED: violet for FREEZE, cyan for the rest)

| Switch | LED | Description |
|--------|-----|-------------|
| `REVERSE_SWITCH` | `REVERSE_LIGHT` | Reverse playback |
| `CHAOS_SWITCH` | `CHAOS_LIGHT` | Chaos (smoothed-random) time modulation |
| `PINGPONG_SWITCH` | `PINGPONG_LIGHT` | Ping-pong (mono in, full crossfeed) |
| `BITCRUSH_SWITCH` | `BITCRUSH_LIGHT` | Bitcrusher |
| `PHASE_FLIP_SWITCH` | `PHASE_FLIP_LIGHT` | Phase flip on the right output |
| `FREEZE_SWITCH` | `FREEZE_LIGHT` | Freeze |

### Enumerations

- `ParamId`: `TIME_L_PARAM`, `FEEDBACK_PARAM`, `MIX_PARAM`, `COLOR_PARAM`, `DRIVE_PARAM`, `MOD_DEPTH_PARAM`, `REVERSE_SWITCH`, `CHAOS_SWITCH`, `PINGPONG_SWITCH`, `BITCRUSH_SWITCH`, `FREEZE_SWITCH`, `PHASE_FLIP_SWITCH`, `HOWL_PARAM`, `RING_MOD_PARAM`, `GLITCH_PARAM`, `GATE_THRESH_PARAM`, `SRR_PARAM`, `CROSS_MOD_PARAM`, `TIME_R_PARAM`
- `InputId`: `LEFT_INPUT`, `RIGHT_INPUT`, `TIME_CV_INPUT`, `FREEZE_CV_INPUT`, `HOWL_CV_INPUT`, `RING_CV_INPUT`, `GLITCH_CV_INPUT`, `GATE_CV_INPUT`, `CLOCK_INPUT`
- `OutputId`: `OUT_L_OUTPUT`, `OUT_R_OUTPUT`
- `LightId`: `FREEZE_LIGHT`, `BITCRUSH_LIGHT`, `PINGPONG_LIGHT`, `REVERSE_LIGHT`, `CHAOS_LIGHT`, `PHASE_FLIP_LIGHT`

## 5. Inputs and Outputs

### Inputs

| Name | Type | Range | Description |
|------|------|-------|-------------|
| `LEFT_INPUT` | Audio | ±10 V | Left audio (also feeds the right channel if `RIGHT_INPUT` is unpatched) |
| `RIGHT_INPUT` | Audio | ±10 V | Right audio |
| `TIME_CV_INPUT` | CV | 0–10 V | Moves both `TIME` knobs (and/or selects a division) |
| `HOWL_CV_INPUT` | CV | 0–10 V | Added to the howl amount |
| `RING_CV_INPUT` | CV | 0–10 V | Added to the ring-mod amount |
| `GLITCH_CV_INPUT` | CV | 0–10 V | Added to the glitch amount |
| `GATE_CV_INPUT` | CV | 0–10 V | Added to the gate threshold |
| `FREEZE_CV_INPUT` | Gate | > 1 V | Freeze |
| `CLOCK_INPUT` | Clock | rising edge ≈ 1 V | Tempo sync: one pulse per beat |

### Outputs

| Name | Type | Range | Description |
|------|------|-------|-------------|
| `OUT_L_OUTPUT` | Audio | ±10 V | Left |
| `OUT_R_OUTPUT` | Audio | ±10 V | Right |

### Bypass

`configBypass(LEFT_INPUT, OUT_L_OUTPUT)` and `configBypass(RIGHT_INPUT, OUT_R_OUTPUT)`.

## 6. Signal Processing Pipeline

1. **Sample-rate check** — reallocate buffers if needed.
2. **Input read** — `inL`, `inR` (mono-to-stereo via `inL` when R is empty).
3. **Input gate** — envelope detector, hysteresis, smoothed gain.
4. **Clock measurement** — period tracking, validity, division selection.
5. **Delay time** — exponential (free) or division-based (clocked), with 40 ms glide.
6. **Modulation** — sine or chaos; ±3% time wobble per channel.
7. **Glitch** — random target offset, slew in, added to both taps.
8. **Read position** — forward (`write − d`) or reverse (`write + d`), wrapped.
9. **Cubic Hermite read** — `pdReadCubic` on both channels.
10. **Ring mod** — swept carrier, fades in over the first quarter.
11. **Sample-rate reduction** — hold 1–64 samples.
12. **Bitcrusher** — `round(x·6)/6`.
13. **Feedback / crossfeed** — with `fbAmt`, `cf`, ping-pong mono-sum.
14. **Band-limiting** — 20 Hz HP + 2-pole LP into the buffer.
15. **Soft clip + write** — `pdSoftLimit` into the buffer, or freeze decay.
16. **Drive** — level-preserving tanh.
17. **Phase flip** — optionally invert R.
18. **Mix** — dry (ungated input) + wet.
19. **Outputs** — write L/R.
20. **Meters + display snapshot** — peak bins, read ages, mod/glitch flash, meters, gate state.

## 7. Important Functions

### `PsyDelay::PsyDelay()`

Configures all parameters, inputs, outputs, lights, bypass, and calls `setSampleRate(44100)`.

### `setSampleRate(float sr)`

Allocates `delayL`/`delayR` to `2·sr + 1` samples and resets filters, LFOs, gate, glitch, and display state. `hpCoef` is set for 20 Hz; `slewCoef` for ~40 ms glide; `glitchSlew` for ~6 ms.

### `onSampleRateChange()`

Calls `setSampleRate(APP->engine->getSampleRate())`.

### `process(const ProcessArgs &args)`

The main audio callback (see §6). All state is written here; the UI reads snapshots through plain (possibly torn) loads.

### `PsyDelayWidget::appendContextMenu(Menu*)`

Adds "Visit my youtube channel!" (`agmm::addYouTubeLink`) and "Visit my git repo!" (`agmm::addGitLink`).

## 8. Mathematical Implementation

### Delay time (free)

$$
t_{\text{norm}} = \text{clamp}(\text{knob} + \text{cv}/10, 0, 1), \qquad t_{\text{delay}} = \min\!\left(2^{-8+9 t_{\text{norm}}},\, \frac{N_{\text{buf}}-4}{f_s}\right)
$$

### Delay time (clocked)

$$
\text{div} = \min(\lfloor 14\, t_{\text{norm}}\rfloor,\, 13), \qquad t_{\text{delay}} = \text{clockPeriod}\cdot \text{beats}[\text{div}]
$$

### Glide

$$
d_{\text{sm}} \leftarrow d_{\text{sm}} + (d_{\text{target}} - d_{\text{sm}})(1 - e^{-1/(0.04 f_s)})
$$

### Modulation (sine)

$$
m_L = \sin(2\pi\, 0.6 t),\qquad m_R = \sin(2\pi\,(0.6 t + 0.25))
$$

### Modulation (chaos)

$$
x_{\text{target}} \sim U(-1, 1) \text{ at } 1.5\text{ Hz},\quad x_{\text{sm}} \leftarrow x_{\text{sm}} + (x_{\text{target}} - x_{\text{sm}})\min(1,\,4\Delta t)
$$

### Cubic Hermite read

$$
\text{out} = ((c_3 f + c_2) f + c_1) f + y_1
$$

with the four-point slopes/spline coefficients given in §3.

### Ring mod

$$
f_c = 55\cdot 2^{5\cdot\text{amt}},\quad \text{ringMix} = \min(1, 4\cdot\text{amt}),\quad \text{wet} = \text{wet}[(1-\text{ringMix}) + \text{ringMix}\sin(2\pi f_c t)]
$$

### SRR

$$
\text{step} = 2^{6\cdot\text{srr}} \in \{1,\ldots,64\}
$$

### Bitcrusher

$$
\text{wet} \leftarrow \text{round}(\text{wet}\cdot 6)/6
$$

### Feedback / crossfeed

$$
\text{fbAmt} = \text{feedback} + 0.5\,\text{howl},\quad cf = \text{pingpong}?1:\text{crossMod}
$$

$$
\text{fbL} = \text{fbAmt}[(1-cf)\text{wetL} + cf\,\text{wetR}],\quad \text{fbR} = \text{fbAmt}[(1-cf)\text{wetR} + cf\,\text{wetL}]
$$

### Colour (LP cutoff)

$$
fc = \min(250\cdot 80^{(\text{color}-0.01)/0.49},\, 0.45 f_s)
$$

### Soft clip

$$
\text{pdSoftLimit}(x) = 5\,\frac{n\,(27+n^2)}{27+9n^2},\quad n = \text{clamp}(0.2x,-3,3)
$$

### Drive

$$
\text{out} = \frac{5\,\tanh(0.2\cdot\text{wet}\cdot\text{drive})}{\text{drive}},\quad \text{drive} = 1 + \text{driveParam}
$$

### Mix

$$
\text{out} = \text{in}(1-\text{mix}) + \text{wet}\cdot\text{mix}
$$

### Input gate

$$
\text{env} \leftarrow \text{env} + (\text{lvl} - \text{env})\min(1,\, k\Delta t),\quad k = \begin{cases}800 & \text{lvl} > \text{env}\\ 20 & \text{otherwise}\end{cases}
$$

$$
\text{open} = \text{env} \ge (\text{state} ? 0.8\,T : T),\quad \text{gain} \leftarrow \text{gain} + (\text{open} - \text{gain})\min(1,\,200\Delta t)
$$

## 9. Performance and Optimization

### CPU Usage

- Per sample: 2 cubic reads (~16 flops each), 2× (HP + 2× LP) filtering, 2 ring-mod multiplications, 2 SRR samples, 2 soft-clip evaluations, 2 drive tanhs, ~1 LFO sine. Roughly 150–250 flops/sample depending on the enabled features.
- Chaos mode adds 2 sin-free smoothed randoms; glitch adds occasional RNG calls (only when `glitchHoldLeft == 0`).

### Memory Allocation

- `delayL`, `delayR`: `2·sr + 1` floats each. At 48 kHz ≈ 768 KB total. No allocation inside `process()`.
- `peakBins`: 130 floats.

### Real-time Processing

- All loops are bounded (`PD_BINS = 130`, `PD_NDIV = 14`, 2-pole filter unrolled).
- No blocking calls, no heap allocation, no locking.
- `std::mt19937` is used for glitch/chaos RNG (fast, deterministic per-seed).

### Thread Safety

- Audio thread writes all DSP state and the display snapshot (peak bins, read ages, meters, division indices, time values, gate state).
- UI thread reads the snapshot lock-free; any inconsistency is purely cosmetic (a torn read at worst makes one frame look odd).

### Numerical Stability

- `pdSoftLimit` on the feedback path holds the loop at ±5 V and replaces non-finite values with 0.
- `tanh` in the drive stage bounds the output of the wet path.
- The 20 Hz HP prevents DC accumulation in the feedback loop.
- The 2-pole LP (Colour) darkens every repeat, which also damps high-frequency energy in long feedback chains.
- Delay buffers are reset on sample-rate change.

## 10. Dependencies

### Libraries/Headers

- `plugin.hpp` — VCV Rack core
- `agmm_ui.hpp` — shared AGMM UI helpers
- `YouTubeLoad.hpp` — adds the YouTube link menu entry
- `GitLoad.hpp` — adds the Git link menu entry
- `Knob_arcs.hpp` — shared knob-arc rendering
- Standard: `<cmath>`, `<cstdio>`, `<cstring>`, `<vector>`, `<random>`, `<algorithm>`

### External Classes

- `rack::Module`, `rack::ModuleWidget`, `rack::TransparentWidget`, `rack::dsp::SchmittTrigger`
- `agmm::panelBase`, `agmm::bezel`, `agmm::cell`, `agmm::text`, `agmm::screen`, `agmm::plotFrame`, `agmm::sectionHeader`, `agmm::chip`, `agmm::meter`, `agmm::withA`, `agmm::violet`, `agmm::accent`, `agmm::bright`, `agmm::dim`, `agmm::ALIGN_L/C/R`
- `agmm::CyanLight`, `agmm::VioletLight`
- `agmm::addKnobArcs`, `agmm::addYouTubeLink`, `agmm::addGitLink`
- `RoundSmallBlackKnob`, `CKSS`, `SmallLight`, `DarkPJ301MPort`, `ScrewBlack`

## 11. Summary

`PsyDelay` is a psychedelic stereo delay that packs a huge amount of character into a single 36 HP module: reverse, ping-pong, phase flip, chorus/modulation, ring mod, glitch, bitcrush, SRR, freeze, drive, and a colour band-limit in the feedback loop. It's the kind of module you patch when you want your delay to *do something* — not just echo, but distort and shimmer and stutter. A `CLOCK` input locks it to the beat and turns the two time knobs into note-division selectors (1/32 up to 1 bar, with triplet and dotted variants).

The display is excellent: the delay line is shown as a mirrored bar timeline, with the current read tap as a vertical line (violet for L, cyan for R), the time modulation as a wobble dot, glitch as a fading ring, and state chips (FRZ / REV / CHS / PNG / CRSH / PHS / GATE) for the switches. The header shows the actual L/R time (or note division when clocked) along with feedback and mix percentages; the footer shows drive, glitch/ring and SRR amounts. A pair of meters sits to the right of the timeline.

The main limitations are: the bitcrusher is fixed at `1/6` steps, the ring-mod carrier is tied to the knob sweep (no separate tuning), and the chaos generator is a smoothed random rather than a true chaotic map. There are also no menu options to fine-tune those parameters. For a more controlled multi-FX, look at `Pharmakon`; for a more extreme delay, this is exactly right.