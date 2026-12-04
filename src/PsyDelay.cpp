#include "YouTubeLoad.hpp"
#include "GitLoad.hpp"
#include "plugin.hpp"
#include "agmm_ui.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
#include <random>
#include <algorithm>
#include "Knob_arcs.hpp"

// ============================================================
// PsyDelay
// ============================================================
//
// OVERVIEW
// --------
// PsyDelay is a 36 HP psychedelic stereo delay with a rich set of
// self-modulation features. Its core is a modulated stereo delay line
// (up to 2 seconds) with feedback, reverse playback, ping-pong and phase-flip
// stereo routing, plus an input gate and a chain of character effects on the
// wet path:
//
//   in -> input gate -> [+ feedback] -> lo/hi-cut -> 5 V soft-clip -> delay line
//   -> cubic read (slewed, LFO-modulated time, optional clock sync, reverse)
//   -> glitch, ring mod, sample-rate reduction, bitcrush -> feedback
//   (crossfeed, howl) / freeze -> drive -> phase flip -> dry/wet mix -> out.
//
//   Surge XT style: exponential delay time (about 4 ms .. 2 s), time changes
//   glide like a tape delay, crossfeed between channels, a band-limited
//   feedback loop (the tone control darkens every repeat) and a soft-clipped
//   delay line. A CLOCK input (one pulse per beat) locks the delay to the
//   tempo; the TIME L / TIME R knobs then each select a note division.
//
// Every switch has a corresponding LED, and the central display shows the
// entire delay-line contents as a mirrored bar timeline, the current read
// tap position, the tap triangle and a "now" marker, along with state chips
// and numeric readouts.
//
// File structure:
//   1. Layout constants (36 HP = 540x380 px).
//   2. pdSoftLimit() feedback-path limiter.
//   3. PsyDelay module: buffer management, gate, delay/modulation, glitch,
//      ring mod, SRR, bitcrusher, feedback, freeze, drive, colour, phase/
//      ping-pong and dry/wet mix.
//   4. Anonymous-namespace UI: PDPanelBackground and PDDisplayWidget.
//   5. PsyDelayWidget: places all controls, jacks, switches and the display.
//   6. Model registration.
// ============================================================

// ------------------------------------------------------------
// Layout constants
// ------------------------------------------------------------
static const int PD_BINS = 130;                       // display overview (2 px per bin)
static const float PD_PANEL_W = RACK_GRID_WIDTH * 36; // 540
static const float PD_PANEL_H = RACK_GRID_HEIGHT;     // 380

// Display (centre column): header, timeline, ruler, chips, footer
static const float PD_DISP_X = 124.f;
static const float PD_DISP_Y = 34.f;
static const float PD_DISP_W = 292.f;
static const float PD_DISP_H = 152.f;

// Side blocks: 2 columns x 4 rows of knob cells
static const float PD_LCOL[2] = {36.f, 88.f};
static const float PD_RCOL[2] = {452.f, 504.f};
static const float PD_KCELL_W = 48.f;
static const float PD_KCELL_H = 48.f;
static const float PD_KTOP[4] = {58.f, 108.f, 158.f, 208.f};
static const float PD_CAP1_Y = 46.f; // DELAY / FX captions
// Returns the knob centre y for knob row `row` (0..3).
static float pdKnobY(int row) { return PD_KTOP[row] + 31.f; }

// Switch row under the display
static const float PD_SW_TOP = 200.f;
static const float PD_SW_H = 52.f;
static const float PD_SW_W = 45.f;
// Returns the switch centre y for the row of on/off switches.
static float pdSwY() { return PD_SW_TOP + 34.f; }

// Jack row
static const float PD_CAP2_Y = 274.f; // INPUT / CV INPUT / OUTPUT captions
static const float PD_JACK_TOP = 283.f;
static const float PD_JACK_H = 52.f;
// Returns the jack centre y for the input/CV/output row.
static float pdJackY() { return PD_JACK_TOP + 33.f; }
// Returns the horizontal centre of the six middle columns (CV/switch row).
static float pdCenterX(int i) { return 148.f + 48.8f * i; } // 6 centre columns
// Returns the horizontal centre of the seven CV-row columns (CLOCK + 6 CVs).
static float pdCvX(int i) { return PD_DISP_X + (PD_DISP_W / 7.f) * (i + 0.5f); }
static const float PD_CV_W = 40.f;

// Clock-sync note divisions (length in beats; the clock input is one pulse
// per beat / quarter note).
static const int PD_NDIV = 14;
static const char *const PD_DIV_NAMES[PD_NDIV] = {"1/32", "1/16T", "1/16", "1/8T", "1/16.", "1/8", "1/4T",
                                                  "1/8.", "1/4", "1/2T", "1/4.", "1/2", "1/2.", "1 BAR"};
static const float PD_DIV_BEATS[PD_NDIV] = {0.125f, 1.f / 6.f, 0.25f, 1.f / 3.f, 0.375f, 0.5f, 2.f / 3.f,
                                            0.75f, 1.f, 4.f / 3.f, 1.5f, 2.f, 3.f, 4.f};

// ------------------------------------------------------------
// Delay-line soft clipper (same curve Surge uses: +/-5 V soft clip)
// ------------------------------------------------------------
// Cubic soft clip: near-linear for small signals, saturating smoothly at
// +/-5 V (reached at 15 V in). Non-finite values are replaced by 0.
static inline float pdSoftLimit(float x)
{
    if (!std::isfinite(x))
        return 0.f;
    float n = x * 0.2f;
    n = n < -3.f ? -3.f : (n > 3.f ? 3.f : n);
    return 5.f * n * (27.f + n * n) / (27.f + 9.f * n * n);
}

// Cubic Hermite read from a circular buffer at fractional position pos.
static inline float pdReadCubic(const std::vector<float> &b, float pos, int n)
{
    int i1 = (int)pos;
    float f = pos - (float)i1;
    if (i1 >= n)
        i1 -= n;
    int i0 = i1 - 1;
    if (i0 < 0)
        i0 += n;
    int i2 = i1 + 1;
    if (i2 >= n)
        i2 -= n;
    int i3 = i2 + 1;
    if (i3 >= n)
        i3 -= n;
    float y0 = b[i0], y1 = b[i1], y2 = b[i2], y3 = b[i3];
    float c1 = 0.5f * (y2 - y0);
    float c2 = y0 - 2.5f * y1 + 2.f * y2 - 0.5f * y3;
    float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * f + c2) * f + c1) * f + y1;
}

// ------------------------------------------------------------
// Module
// ------------------------------------------------------------
struct PsyDelay : Module
{
    enum ParamId
    {
        TIME_L_PARAM,
        FEEDBACK_PARAM,
        MIX_PARAM,
        COLOR_PARAM,
        DRIVE_PARAM,
        MOD_DEPTH_PARAM,
        REVERSE_SWITCH,
        CHAOS_SWITCH,
        PINGPONG_SWITCH,
        BITCRUSH_SWITCH,
        FREEZE_SWITCH,
        PHASE_FLIP_SWITCH,
        HOWL_PARAM,
        RING_MOD_PARAM,
        GLITCH_PARAM,
        GATE_THRESH_PARAM,
        SRR_PARAM,
        CROSS_MOD_PARAM,
        TIME_R_PARAM,
        PARAMS_LEN
    };
    enum InputId
    {
        LEFT_INPUT,
        RIGHT_INPUT,
        TIME_CV_INPUT,
        FREEZE_CV_INPUT,
        HOWL_CV_INPUT,
        RING_CV_INPUT,
        GLITCH_CV_INPUT,
        GATE_CV_INPUT,
        CLOCK_INPUT,
        INPUTS_LEN
    };
    enum OutputId
    {
        OUT_L_OUTPUT,
        OUT_R_OUTPUT,
        OUTPUTS_LEN
    };
    enum LightId
    {
        FREEZE_LIGHT,
        BITCRUSH_LIGHT,
        PINGPONG_LIGHT,
        REVERSE_LIGHT,
        CHAOS_LIGHT,
        PHASE_FLIP_LIGHT,
        LIGHTS_LEN
    };

    // Delay buffers
    std::vector<float> delayL, delayR;
    int writePos = 0;
    float sampleRate = 44100.0f;
    size_t bufferSize = 0;

    // Feedback-loop filters: 20 Hz high-pass + 2-pole low-pass (TONE)
    float hpL = 0.f, hpR = 0.f;
    float lp1L = 0.f, lp2L = 0.f, lp1R = 0.f, lp2R = 0.f;
    float hpCoef = 0.f, lpCoef = 0.5f, slewCoef = 0.001f;
    float lastColor = -1.f;

    // Smoothed delay time (samples; < 0 = uninitialised)
    float delaySmL = -1.f, delaySmR = -1.f;

    // LFO / Chaos (smoothed random)
    float lfoPhase = 0.0f;
    float chaosTimer = 0.f;
    float chaosL = 0.f, chaosR = 0.f, chaosTL = 0.f, chaosTR = 0.f;

    // Clock sync
    rack::dsp::SchmittTrigger clockTrig;
    float clockCount = 0.f, clockPeriod = 0.5f;
    bool clockSeen = false, clockValid = false;

    // Ring modulator phase
    float ringPhase = 0.0f;

    // Glitch RNG
    std::mt19937 rng{std::random_device{}()};
    std::uniform_real_distribution<float> dist{0.0f, 1.0f};

    // Sample rate reduction state
    float srrCounter = 0.0f;
    float lastWetL = 0.0f, lastWetR = 0.0f;

    // Glitch: held random jump of the read taps (samples), slewed
    float glitchOffTarget = 0.f, glitchOffSm = 0.f, glitchSlew = 0.01f;
    int glitchHoldLeft = 0;

    // Input gate
    float gateEnv = 0.f;
    float gateGain = 1.f;
    bool gateState = true;

    // Display data (written by the audio thread, read by the UI thread;
    // a torn read is only cosmetic)
    float peakBins[PD_BINS] = {};
    int peakWriteBin = 0;
    int lastBin = -1;
    float dispReadAge = 0.2f;  // left tap: 0 = "now", 1 = oldest sample
    float dispReadAgeR = 0.2f; // right tap
    float dispMod = 0.f;
    float dispTimeSecL = 0.25f, dispTimeSecR = 0.25f;
    int dispDivL = -1, dispDivR = -1; // note division index when clock-synced, else -1
    float glitchFlash = 0.f;
    float meterL = 0.f, meterR = 0.f;
    bool dispGateActive = false, dispGateOpen = true;

    // Constructor: configures all parameters (with display scaling),
    // switches, CV inputs, outputs, bypass, LEDs and initial buffer state.
    PsyDelay()
    {
        config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN, LIGHTS_LEN);
        configParam(TIME_L_PARAM, 0.f, 1.f, 0.6f, "Delay time L (note division when CLOCK is patched)", " s", 512.f, 1.f / 256.f, 0.f);
        configParam(TIME_R_PARAM, 0.f, 1.f, 0.6f, "Delay time R (note division when CLOCK is patched)", " s", 512.f, 1.f / 256.f, 0.f);
        configParam(FEEDBACK_PARAM, 0.f, 1.2f, 0.5f, "Feedback", "%", 0.f, 100.f);
        configParam(MIX_PARAM, 0.f, 1.f, 0.5f, "Dry/wet", "%", 0.f, 100.f);
        configParam(COLOR_PARAM, 0.01f, 0.5f, 0.35f, "Tone: feedback hi-cut (low = darker)", "%", 0.f, 200.f);
        configParam(DRIVE_PARAM, 0.f, 3.f, 0.f, "Drive (saturation)", "x", 0.f, 1.f, 1.f);
        configParam(MOD_DEPTH_PARAM, 0.f, 1.f, 0.2f, "Mod depth", "%", 0.f, 100.f);
        configSwitch(REVERSE_SWITCH, 0.f, 1.f, 0.f, "Reverse", {"Off", "On"});
        configSwitch(CHAOS_SWITCH, 0.f, 1.f, 0.f, "Chaos LFO", {"Off", "On"});
        configSwitch(PINGPONG_SWITCH, 0.f, 1.f, 0.f, "Ping-pong (mono in, full crossfeed)", {"Off", "On"});
        configSwitch(BITCRUSH_SWITCH, 0.f, 1.f, 0.f, "Bitcrusher", {"Off", "On"});
        configSwitch(FREEZE_SWITCH, 0.f, 1.f, 0.f, "Freeze", {"Off", "On"});
        configSwitch(PHASE_FLIP_SWITCH, 0.f, 1.f, 0.f, "Phase flip", {"Off", "On"});
        configParam(HOWL_PARAM, 0.f, 1.f, 0.f, "Howl (pushes feedback into self-oscillation)", "%", 0.f, 100.f);
        configParam(RING_MOD_PARAM, 0.f, 1.f, 0.f, "Ring mod (amount; carrier pitch rises with the knob)", "%", 0.f, 100.f);
        configParam(GLITCH_PARAM, 0.f, 1.f, 0.f, "Glitch", "%", 0.f, 100.f);
        configParam(GATE_THRESH_PARAM, 0.f, 1.f, 0.f, "Input gate threshold", " V", 0.f, 5.f);
        configParam(SRR_PARAM, 0.f, 1.f, 0.f, "Sample-rate reduction (hold 1 to 64 samples)", "%", 0.f, 100.f);
        configParam(CROSS_MOD_PARAM, 0.f, 1.f, 0.f, "Crossfeed", "%", 0.f, 100.f);

        configInput(LEFT_INPUT, "Left (mono if the right input is empty)");
        configInput(RIGHT_INPUT, "Right");
        configInput(TIME_CV_INPUT, "Time CV (0 to 10 V)");
        configInput(FREEZE_CV_INPUT, "Freeze gate");
        configInput(HOWL_CV_INPUT, "Howl CV (0 to 10 V)");
        configInput(RING_CV_INPUT, "Ring mod CV (0 to 10 V)");
        configInput(GLITCH_CV_INPUT, "Glitch CV (0 to 10 V)");
        configInput(GATE_CV_INPUT, "Gate threshold CV (0 to 10 V)");
        configInput(CLOCK_INPUT, "Clock (one pulse per beat)");

        configOutput(OUT_L_OUTPUT, "Left");
        configOutput(OUT_R_OUTPUT, "Right");
        configBypass(LEFT_INPUT, OUT_L_OUTPUT);
        configBypass(RIGHT_INPUT, OUT_R_OUTPUT);

        configLight(FREEZE_LIGHT, "Freeze");
        configLight(BITCRUSH_LIGHT, "Bitcrush");
        configLight(PINGPONG_LIGHT, "Ping-pong");
        configLight(REVERSE_LIGHT, "Reverse");
        configLight(CHAOS_LIGHT, "Chaos");
        configLight(PHASE_FLIP_LIGHT, "Phase flip");

        setSampleRate(44100.0f);
    }

    // Allocates the L/R delay buffers for the given sample rate (2 seconds
    // plus one sample) and resets all filter/LFO/gate/display state.
    void setSampleRate(float sr)
    {
        sampleRate = sr;
        bufferSize = (size_t)(sr * 2.0f) + 1;
        delayL.assign(bufferSize, 0.0f);
        delayR.assign(bufferSize, 0.0f);
        writePos = 0;
        hpL = hpR = lp1L = lp2L = lp1R = lp2R = 0.f;
        hpCoef = 1.f - expf(-2.f * (float)M_PI * 20.f / sr);
        slewCoef = 1.f - expf(-1.f / (0.04f * sr)); // ~40 ms glide on time changes
        lastColor = -1.f;
        delaySmL = delaySmR = -1.f;
        lfoPhase = 0.0f;
        chaosTimer = 0.f;
        chaosL = chaosR = chaosTL = chaosTR = 0.f;
        ringPhase = 0.0f;
        srrCounter = 0.0f;
        lastWetL = lastWetR = 0.0f;
        glitchOffTarget = glitchOffSm = 0.f;
        glitchHoldLeft = 0;
        glitchSlew = 1.f - expf(-1.f / (0.006f * sr)); // ~6 ms slide into a glitch jump
        for (int i = 0; i < PD_BINS; ++i)
            peakBins[i] = 0.f;
        lastBin = -1;
    }

    // Rack sample-rate-change hook: reallocates the delay buffers to match
    // the engine's new sample rate.
    void onSampleRateChange() override
    {
        setSampleRate(APP->engine->getSampleRate());
    }

    // Main audio callback: input gate, clock measurement, exponential (or
    // clock-division) delay time with glide, LFO/random time modulation, cubic
    // reads (optionally reversed), glitch/ring mod/SRR/bitcrush on the wet
    // signal, crossfeed/ping-pong feedback (with howl), band-limited and
    // soft-clipped write into the delay line (or freeze), drive, phase flip,
    // dry/wet mix, then the outputs, meters and display snapshot.
    void process(const ProcessArgs &args) override
    {
        float sr = args.sampleRate;
        if (sr != sampleRate)
            setSampleRate(sr);

        float inL = inputs[LEFT_INPUT].getVoltage();
        float inR = inputs[RIGHT_INPUT].isConnected() ? inputs[RIGHT_INPUT].getVoltage() : inL;

        // ===== 0. Input gate (threshold 0 = always open) =====
        float gateT = clamp(params[GATE_THRESH_PARAM].getValue() + inputs[GATE_CV_INPUT].getVoltage() / 10.0f, 0.0f, 1.0f) * 5.0f;
        // Level detector: rectified level scaled so a sine reads as its peak; fast attack, ~50 ms release
        float lvl = std::max(std::fabs(inL), std::fabs(inR)) * 1.5708f;
        gateEnv += (lvl - gateEnv) * std::min(1.0f, (lvl > gateEnv ? 800.0f : 20.0f) * args.sampleTime);
        bool gateOpen = gateEnv >= (gateState ? gateT * 0.8f : gateT); // 20% hysteresis
        gateState = gateOpen;
        gateGain += ((gateOpen ? 1.0f : 0.0f) - gateGain) * std::min(1.0f, 200.0f * args.sampleTime);
        dispGateActive = gateT > 0.001f;
        dispGateOpen = gateOpen;

        // ===== 1. Clock measurement (one pulse per beat) =====
        bool clockConnected = inputs[CLOCK_INPUT].isConnected();
        if (clockConnected)
        {
            clockCount += 1.f;
            if (clockTrig.process(inputs[CLOCK_INPUT].getVoltage(), 0.1f, 1.f))
            {
                if (clockSeen)
                {
                    float p = clockCount * args.sampleTime;
                    if (p > 0.002f)
                    {
                        if (clockValid && std::fabs(p - clockPeriod) < 0.15f * clockPeriod)
                            clockPeriod += 0.3f * (p - clockPeriod); // light jitter smoothing
                        else
                            clockPeriod = p;
                        clockValid = true;
                    }
                }
                clockSeen = true;
                clockCount = 0.f;
            }
            if (clockCount > 8.f * sr) // clock stopped: fall back to free time
            {
                clockSeen = false;
                clockValid = false;
            }
        }
        else
        {
            clockSeen = clockValid = false;
            clockCount = 0.f;
        }
        bool clocked = clockConnected && clockValid;

        // ===== 2. Delay times L / R (exponential, or clock division) + glide =====
        float timeCv = inputs[TIME_CV_INPUT].getVoltage() / 10.0f; // CV moves both channels
        const int n = (int)bufferSize;
        const float bs = (float)bufferSize;
        const float maxDelaySec = (bs - 4.f) / sr;
        // Returns the target delay in samples for a knob value; sets divOut to the
        // note division index when clocked (else -1).
        auto pickTime = [&](float knob, int &divOut) {
            float t = clamp(knob + timeCv, 0.0f, 1.0f);
            float sec;
            if (clocked)
            {
                divOut = std::min((int)(t * PD_NDIV), PD_NDIV - 1);
                sec = clockPeriod * PD_DIV_BEATS[divOut];
                while (sec > maxDelaySec) // too long for the 2 s buffer: halve
                    sec *= 0.5f;
                while (sec < 0.002f)
                    sec *= 2.f;
            }
            else
            {
                divOut = -1;
                sec = std::min(exp2f(-8.f + 9.f * t), maxDelaySec); // ~3.9 ms .. 2 s
            }
            return sec * sr;
        };
        int divL, divR;
        float targetL = pickTime(params[TIME_L_PARAM].getValue(), divL);
        float targetR = pickTime(params[TIME_R_PARAM].getValue(), divR);
        if (delaySmL < 0.f)
            delaySmL = targetL;
        else
            delaySmL += (targetL - delaySmL) * slewCoef; // tape-style pitch glide
        if (delaySmR < 0.f)
            delaySmR = targetR;
        else
            delaySmR += (targetR - delaySmR) * slewCoef;
        dispTimeSecL = delaySmL / sr;
        dispTimeSecR = delaySmR / sr;
        dispDivL = divL;
        dispDivR = divR;

        // ===== 3. Modulation (sine LFO or smoothed random), R is decorrelated =====
        bool chaosMode = params[CHAOS_SWITCH].getValue() > 0.5f;
        lights[CHAOS_LIGHT].setBrightness(chaosMode ? 1.0f : 0.0f);
        float modDepth = params[MOD_DEPTH_PARAM].getValue();
        float modL, modR;
        if (chaosMode)
        {
            chaosTimer += 1.5f * args.sampleTime;
            if (chaosTimer >= 1.f)
            {
                chaosTimer -= 1.f;
                chaosTL = dist(rng) * 2.f - 1.f;
                chaosTR = dist(rng) * 2.f - 1.f;
            }
            float sl = std::min(1.f, 4.f * args.sampleTime);
            chaosL += (chaosTL - chaosL) * sl;
            chaosR += (chaosTR - chaosR) * sl;
            modL = chaosL;
            modR = chaosR;
        }
        else
        {
            lfoPhase += 0.6f * args.sampleTime;
            if (lfoPhase >= 1.0f)
                lfoPhase -= 1.0f;
            modL = sinf(2.0f * (float)M_PI * lfoPhase);
            modR = sinf(2.0f * (float)M_PI * (lfoPhase + 0.25f));
        }
        dispMod = modL * modDepth;
        float dL = clamp(delaySmL * (1.0f + modL * modDepth * 0.03f), 2.0f, bs - 4.f);
        float dR = clamp(delaySmR * (1.0f + modR * modDepth * 0.03f), 2.0f, bs - 4.f);

        // ===== 3b. Glitch: random held jumps of both read taps (tape-stutter style) =====
        float glitchAmount = clamp(params[GLITCH_PARAM].getValue() + inputs[GLITCH_CV_INPUT].getVoltage() / 10.0f, 0.0f, 1.0f);
        if (glitchHoldLeft > 0)
        {
            if (--glitchHoldLeft == 0)
                glitchOffTarget = 0.f; // jump back
        }
        else if (glitchAmount > 0.f && dist(rng) < glitchAmount * 8.f * args.sampleTime) // up to ~8 events/s
        {
            glitchOffTarget = (dist(rng) * 2.f - 1.f) * glitchAmount * 0.5f * bs; // +/- up to 1 s
            glitchHoldLeft = (int)((0.03f + 0.27f * dist(rng)) * sr);             // 30..300 ms
            glitchFlash = 1.f;
        }
        glitchOffSm += (glitchOffTarget - glitchOffSm) * glitchSlew;
        glitchFlash = std::max(0.f, glitchFlash - 4.f * args.sampleTime);
        dL = clamp(dL + glitchOffSm, 2.0f, bs - 4.f);
        dR = clamp(dR + glitchOffSm, 2.0f, bs - 4.f);

        // ===== 4. Read positions (with Reverse) + cubic interpolation =====
        bool reverse = params[REVERSE_SWITCH].getValue() > 0.5f;
        lights[REVERSE_LIGHT].setBrightness(reverse ? 1.0f : 0.0f);
        auto wrapPos = [bs](float p) {
            while (p < 0.f)
                p += bs;
            while (p >= bs)
                p -= bs;
            return p;
        };
        float readPos = wrapPos(reverse ? (float)writePos + dL : (float)writePos - dL);
        float readPosR = wrapPos(reverse ? (float)writePos + dR : (float)writePos - dR);
        {
            float age = (float)writePos - readPos;
            if (age < 0.f)
                age += bs;
            dispReadAge = age / bs;
            float ageR = (float)writePos - readPosR;
            if (ageR < 0.f)
                ageR += bs;
            dispReadAgeR = ageR / bs;
        }
        float wetRawL = pdReadCubic(delayL, readPos, n);
        float wetRawR = pdReadCubic(delayR, readPosR, n);

        // ===== 5. Ring modulation =====
        float ringAmount = params[RING_MOD_PARAM].getValue();
        float ringCv = inputs[RING_CV_INPUT].getVoltage() / 10.0f;
        ringAmount = clamp(ringAmount + ringCv, 0.0f, 1.0f);
        if (ringAmount > 0.0f)
        {
            // Carrier sweeps 55 Hz .. 1.76 kHz with the knob; the effect fades in over the first quarter
            float ringHz = 55.0f * exp2f(ringAmount * 5.0f);
            ringPhase += 2.0f * (float)M_PI * ringHz * args.sampleTime;
            if (ringPhase > 2.0f * (float)M_PI)
                ringPhase -= 2.0f * (float)M_PI;
            float carrier = sinf(ringPhase);
            float ringMix = std::min(1.0f, ringAmount * 4.0f);
            wetRawL = wetRawL * (1.0f - ringMix) + wetRawL * carrier * ringMix;
            wetRawR = wetRawR * (1.0f - ringMix) + wetRawR * carrier * ringMix;
        }

        // ===== 6. Sample rate reduction (disabled by default) =====
        float srr = params[SRR_PARAM].getValue();
        if (srr > 0.0f)
        {
            float step = exp2f(srr * 6.0f); // hold each sample for 1 .. 64 samples
            srrCounter += 1.0f;
            if (srrCounter >= step)
            {
                srrCounter -= step;
                lastWetL = wetRawL;
                lastWetR = wetRawR;
            }
            else
            {
                wetRawL = lastWetL;
                wetRawR = lastWetR;
            }
        }

        // ===== 7. Bitcrusher =====
        bool bitcrush = params[BITCRUSH_SWITCH].getValue() > 0.5f;
        lights[BITCRUSH_LIGHT].setBrightness(bitcrush ? 1.0f : 0.0f);
        if (bitcrush)
        {
            float bits = 6.0f;
            wetRawL = roundf(wetRawL * bits) / bits;
            wetRawR = roundf(wetRawR * bits) / bits;
        }

        // ===== 8. Feedback with crossfeed / ping-pong (and howl) =====
        float feedback = params[FEEDBACK_PARAM].getValue();
        float howl = params[HOWL_PARAM].getValue();
        float howlCv = inputs[HOWL_CV_INPUT].getVoltage() / 10.0f;
        howl = clamp(howl + howlCv, 0.0f, 1.0f);
        float feedbackAmount = feedback + howl * 0.5f; // up to 1.7: the 5 V soft clip holds it as a howl

        bool pingpong = params[PINGPONG_SWITCH].getValue() > 0.5f;
        lights[PINGPONG_LIGHT].setBrightness(pingpong ? 1.0f : 0.0f);
        float cf = pingpong ? 1.0f : params[CROSS_MOD_PARAM].getValue();
        float fbL = feedbackAmount * ((1.f - cf) * wetRawL + cf * wetRawR);
        float fbR = feedbackAmount * ((1.f - cf) * wetRawR + cf * wetRawL);

        float inWL = inL * gateGain;
        float inWR = inR * gateGain;
        if (pingpong) // mono sum into the left line; repeats bounce L -> R -> L
        {
            inWL = 0.5f * (inWL + inWR);
            inWR = 0.f;
        }

        // ===== 9. Feedback-loop band-limiting: 20 Hz HP + 2-pole LP (TONE) =====
        float color = params[COLOR_PARAM].getValue();
        if (color != lastColor)
        {
            lastColor = color;
            float t01 = clamp((color - 0.01f) / 0.49f, 0.f, 1.f);
            float fc = std::min(250.f * powf(80.f, t01), 0.45f * sr); // 250 Hz .. 20 kHz
            lpCoef = 1.f - expf(-2.f * (float)M_PI * fc / sr);
        }
        float wL = inWL + fbL;
        float wR = inWR + fbR;
        hpL += hpCoef * (wL - hpL);
        hpR += hpCoef * (wR - hpR);
        wL -= hpL;
        wR -= hpR;
        lp1L += lpCoef * (wL - lp1L);
        lp2L += lpCoef * (lp1L - lp2L);
        lp1R += lpCoef * (wR - lp1R);
        lp2R += lpCoef * (lp1R - lp2R);

        // ===== 10. Freeze / write (soft-clipped delay line) =====
        bool freeze = (params[FREEZE_SWITCH].getValue() > 0.5f) || (inputs[FREEZE_CV_INPUT].getVoltage() > 1.0f);
        lights[FREEZE_LIGHT].setBrightness(freeze ? 1.0f : 0.0f);
        if (!freeze)
        {
            delayL[writePos] = pdSoftLimit(lp2L);
            delayR[writePos] = pdSoftLimit(lp2R);
        }
        else
        {
            delayL[writePos] = delayL[writePos] * 0.999f;
            delayR[writePos] = delayR[writePos] * 0.999f;
        }

        // Display overview of what is stored in the delay line
        {
            int bin = (int)((long long)writePos * PD_BINS / (long long)bufferSize);
            if (bin >= PD_BINS)
                bin = PD_BINS - 1;
            if (bin != lastBin)
            {
                peakBins[bin] = 0.f;
                lastBin = bin;
            }
            float wv = 0.5f * (std::fabs(delayL[writePos]) + std::fabs(delayR[writePos]));
            if (wv > peakBins[bin])
                peakBins[bin] = wv;
            peakWriteBin = bin;
        }

        writePos = (writePos + 1) % bufferSize;

        // ===== 11. Output: drive (level-preserving tanh), phase flip =====
        float drive = params[DRIVE_PARAM].getValue() + 1.0f;
        float outL = 5.f * tanhf(wetRawL * drive * 0.2f) / drive;
        float outR = 5.f * tanhf(wetRawR * drive * 0.2f) / drive;

        bool phaseFlip = params[PHASE_FLIP_SWITCH].getValue() > 0.5f;
        lights[PHASE_FLIP_LIGHT].setBrightness(phaseFlip ? 1.0f : 0.0f);
        if (phaseFlip)
            outR = -outR;

        // ===== 12. Dry/Wet mix (linear, like Surge) =====
        float mix = params[MIX_PARAM].getValue();
        float finalL = inL * (1.0f - mix) + outL * mix;
        float finalR = inR * (1.0f - mix) + outR * mix;

        outputs[OUT_L_OUTPUT].setVoltage(finalL);
        outputs[OUT_R_OUTPUT].setVoltage(finalR);

        // Meters
        float md = 1.0f - 5.0f * args.sampleTime;
        meterL = std::max(std::fabs(finalL), meterL * md);
        meterR = std::max(std::fabs(finalR), meterR * md);
    }
};

// Everything below lives in an anonymous namespace so the names cannot clash
// with the same-named helpers in the other module files.
namespace
{
    namespace ag = agmm;

    // ------------------------------------------------------------
    // Panel background: title, display frame, captions, labelled plates
    // ------------------------------------------------------------
    // Static artwork: base panel, display bezel, the left DELAY and right FX
    // knob blocks, the six-switch row, and the input/CV/output jack row with
    // its captions.
    struct PDPanelBackground : TransparentWidget
    {
        PDPanelBackground() { box.size = Vec(PD_PANEL_W, PD_PANEL_H); }

        // Section caption with hairlines, placed inside the block x0 .. x0 + w
        // Draws an agmm section header whose hairlines span only [x0, x0+w],
        // by translating the context.
        static void caption(NVGcontext *vg, float x0, float w, float y, const char *txt)
        {
            nvgSave(vg);
            nvgTranslate(vg, x0, 0.f);
            ag::sectionHeader(vg, w, y, txt, 0.f);
            nvgRestore(vg);
        }

        // Draws all static panel art: base panel, bezel, the two knob blocks,
        // the switch row plates and the input/CV/output jack row plates
        // (outputs tinted).
        void draw(const DrawArgs &args) override
        {
            NVGcontext *vg = args.vg;
            ag::panelBase(vg, PD_PANEL_W, PD_PANEL_H, "PSYDELAY");
            ag::bezel(vg, PD_DISP_X, PD_DISP_Y, PD_DISP_W, PD_DISP_H);

            // ---- knob blocks ----
            caption(vg, 12.f, 100.f, PD_CAP1_Y, "DELAY");
            caption(vg, 428.f, 100.f, PD_CAP1_Y, "FX");

            const char *leftNames[8] = {"TIME L", "TIME R", "FEEDBACK", "CROSS", "MIX", "TONE", "DRIVE", "MOD"};
            const char *rightNames[5] = {"HOWL", "RING", "GLITCH", "GATE", "SRR"};
            for (int i = 0; i < 8; ++i)
                ag::cell(vg, PD_LCOL[i % 2], PD_KTOP[i / 2], PD_KCELL_W, PD_KCELL_H, leftNames[i]);
            for (int i = 0; i < 5; ++i)
                ag::cell(vg, PD_RCOL[i % 2], PD_KTOP[i / 2], PD_KCELL_W, PD_KCELL_H, rightNames[i]);

            // ---- switch row ----
            const char *sw[6] = {"REVERSE", "CHAOS", "PINGPONG", "CRUSH", "PHASE", "FREEZE"};
            for (int i = 0; i < 6; ++i)
                ag::cell(vg, pdCenterX(i), PD_SW_TOP, PD_SW_W, PD_SW_H, sw[i]);

            // ---- jack row ----
            caption(vg, 12.f, 100.f, PD_CAP2_Y, "INPUT");
            caption(vg, PD_DISP_X, PD_DISP_W, PD_CAP2_Y, "CV INPUT");
            caption(vg, 428.f, 100.f, PD_CAP2_Y, "OUTPUT");

            ag::cell(vg, PD_LCOL[0], PD_JACK_TOP, PD_KCELL_W, PD_JACK_H, "L IN");
            ag::cell(vg, PD_LCOL[1], PD_JACK_TOP, PD_KCELL_W, PD_JACK_H, "R IN");
            const char *cv[7] = {"CLOCK", "TIME CV", "HOWL CV", "RING CV", "GLT CV", "GATE CV", "FRZ GATE"};
            for (int i = 0; i < 7; ++i)
                ag::cell(vg, pdCvX(i), PD_JACK_TOP, PD_CV_W, PD_JACK_H, cv[i]);
            ag::cell(vg, PD_RCOL[0], PD_JACK_TOP, PD_KCELL_W, PD_JACK_H, "OUT L", true);
            ag::cell(vg, PD_RCOL[1], PD_JACK_TOP, PD_KCELL_W, PD_JACK_H, "OUT R", true);

            Widget::draw(args);
        }
    };

    // ------------------------------------------------------------
    // Display: the delay line as a timeline, with the read tap
    // Rows (display-local): header 0-15, timeline 22-102, ruler labels 113,
    // chips 121-134, footer text 146.
    // ------------------------------------------------------------
    // Live display: shows the entire delay-line contents as a mirrored bar
    // timeline, the current read tap, the tap triangle, a "now" marker, L/R
    // meters, state chips and numeric readouts. Uses demo data when there is
    // no module.
    struct PDDisplayWidget : TransparentWidget
    {
        PsyDelay *module = nullptr;

        static constexpr float X0 = 10.f, Y0 = 22.f, TW = 260.f, TH = 80.f;

        PDDisplayWidget(PsyDelay *m) : module(m)
        {
            box.pos = Vec(PD_DISP_X, PD_DISP_Y);
            box.size = Vec(PD_DISP_W, PD_DISP_H);
        }

        // Draws a horizontal divider line inside the display at y, spanning
        // the display width minus an 8 px margin.
        static void hairline(NVGcontext *vg, float y, float W)
        {
            nvgBeginPath(vg);
            nvgMoveTo(vg, 8.f, y);
            nvgLineTo(vg, W - 8.f, y);
            nvgStrokeColor(vg, nvgRGBA(0x3d, 0xe0, 0xff, 40));
            nvgStrokeWidth(vg, 1.f);
            nvgStroke(vg);
        }

        // Static background: screen, timeline field, grid, ruler
        // Draws the display screen, the header/footer dividers, the timeline
        // frame, the 0.5 s grid and centre line, the time ruler with its
        // labels, and the L/R meter channel labels.
        void draw(const DrawArgs &args) override
        {
            NVGcontext *vg = args.vg;
            const float W = PD_DISP_W, H = PD_DISP_H;
            const float mid = Y0 + TH / 2.f;

            ag::screen(vg, 0.f, 0.f, W, H);
            hairline(vg, 15.5f, W);
            hairline(vg, 139.5f, W);

            ag::plotFrame(vg, X0, Y0, TW, TH);

            // Grid every 0.5 s (the buffer holds 2 s, "now" is on the right)
            nvgBeginPath(vg);
            for (int k = 1; k < 4; ++k)
            {
                float x = X0 + TW - k * (TW / 4.f) + 0.5f;
                nvgMoveTo(vg, x, Y0 + 1.f);
                nvgLineTo(vg, x, Y0 + TH - 1.f);
            }
            nvgMoveTo(vg, X0 + 1.f, mid + 0.5f);
            nvgLineTo(vg, X0 + TW - 1.f, mid + 0.5f);
            nvgStrokeColor(vg, nvgRGBA(0x3d, 0xe0, 0xff, 18));
            nvgStrokeWidth(vg, 1.f);
            nvgStroke(vg);

            // Ruler: ticks, then labels in their own row
            nvgBeginPath(vg);
            for (int k = 0; k <= 4; ++k)
            {
                float x = X0 + TW - k * (TW / 4.f) + 0.5f;
                nvgMoveTo(vg, x, Y0 + TH + 1.f);
                nvgLineTo(vg, x, Y0 + TH + 4.f);
            }
            nvgStrokeColor(vg, nvgRGBA(0xc9, 0xd1, 0xdc, 80));
            nvgStroke(vg);
            const char *tl[5] = {"0", "0.5", "1.0", "1.5", "2.0S"};
            for (int k = 0; k <= 4; ++k)
                ag::text(vg, X0 + TW - k * (TW / 4.f), Y0 + TH + 11.f, tl[k], 7.f, ag::dim(), ag::ALIGN_C, 0.f);

            // Meter channel labels
            ag::text(vg, X0 + TW + 8.f, Y0 + TH + 11.f, "L", 7.f, ag::dim(), ag::ALIGN_C, 0.f);
            ag::text(vg, X0 + TW + 14.f, Y0 + TH + 11.f, "R", 7.f, ag::dim(), ag::ALIGN_C, 0.f);

            Widget::draw(args);
        }

        // Layer-1 overlay: draws the delay-line contents as mirrored bars,
        // the tap region, the tap line and triangle, the modulation wobble,
        // the "now" marker, glitch ring, L/R meters, state chips, and the
        // header/footer readouts.
        void drawLayer(const DrawArgs &args, int layer) override
        {
            if (layer != 1)
            {
                Widget::drawLayer(args, layer);
                return;
            }
            NVGcontext *vg = args.vg;
            const float W = PD_DISP_W;
            const float mid = Y0 + TH / 2.f;

            // ---- gather state (live, or a sample scene in the module browser) ----
            float ord[PD_BINS];
            float readAge, mod, glf, mL, mR;
            int divL = -1, divR = -1;
            float readAgeR, timeMsL, timeMsR, fb, mix, drive, glitch, ring, srr;
            bool frz, rev, chs, png, crush, phs, gAct, gOpen;

            if (module)
            {
                int wb = module->peakWriteBin;
                for (int i = 0; i < PD_BINS; ++i)
                    ord[i] = module->peakBins[(wb + 1 + i) % PD_BINS];
                readAge = module->dispReadAge;
                readAgeR = module->dispReadAgeR;
                mod = module->dispMod;
                glf = module->glitchFlash;
                mL = module->meterL;
                mR = module->meterR;
                timeMsL = module->dispTimeSecL * 1000.f;
                timeMsR = module->dispTimeSecR * 1000.f;
                divL = module->dispDivL;
                divR = module->dispDivR;
                fb = module->params[PsyDelay::FEEDBACK_PARAM].getValue();
                mix = module->params[PsyDelay::MIX_PARAM].getValue();
                drive = module->params[PsyDelay::DRIVE_PARAM].getValue() + 1.f;
                glitch = module->params[PsyDelay::GLITCH_PARAM].getValue();
                ring = module->params[PsyDelay::RING_MOD_PARAM].getValue();
                srr = module->params[PsyDelay::SRR_PARAM].getValue();
                frz = module->params[PsyDelay::FREEZE_SWITCH].getValue() > 0.5f;
                rev = module->params[PsyDelay::REVERSE_SWITCH].getValue() > 0.5f;
                chs = module->params[PsyDelay::CHAOS_SWITCH].getValue() > 0.5f;
                png = module->params[PsyDelay::PINGPONG_SWITCH].getValue() > 0.5f;
                crush = module->params[PsyDelay::BITCRUSH_SWITCH].getValue() > 0.5f;
                phs = module->params[PsyDelay::PHASE_FLIP_SWITCH].getValue() > 0.5f;
                gAct = module->dispGateActive;
                gOpen = module->dispGateOpen;
            }
            else
            {
                for (int i = 0; i < PD_BINS; ++i)
                {
                    float age = (float)(PD_BINS - 1 - i);
                    ord[i] = 4.f * std::exp(-age * 0.022f) * (0.35f + 0.65f * std::fabs(std::sin(age * 0.33f)));
                }
                readAge = 0.25f;
                readAgeR = 0.125f;
                mod = 0.3f;
                glf = 0.f;
                mL = 3.f;
                mR = 2.4f;
                timeMsL = 500.f;
                timeMsR = 250.f;
                divL = divR = -1;
                fb = 0.8f;
                mix = 0.5f;
                drive = 2.f;
                glitch = 0.f;
                ring = 0.f;
                srr = 0.f;
                frz = false;
                rev = false;
                chs = false;
                png = true;
                crush = false;
                phs = false;
                gAct = false;
                gOpen = true;
            }

            // ---- delay line contents (mirrored bars, newest on the right) ----
            nvgSave(vg);
            nvgScissor(vg, X0, Y0, TW, TH);
            const float amp = TH / 2.f - 2.f;
            nvgBeginPath(vg);
            for (int i = 0; i < PD_BINS; ++i)
            {
                float h = std::min(ord[i] / 5.f, 1.f) * amp;
                if (h < 0.4f)
                    continue;
                nvgRect(vg, X0 + i * 2.f, mid - h, 1.6f, 2.f * h);
            }
            nvgFillColor(vg, frz ? nvgRGB(0xd8, 0xb0, 0xff) : ag::bright());
            nvgFill(vg);

            // ---- tap region, tap marker, now marker ----
            float tx = X0 + (1.f - std::min(std::max(readAge, 0.f), 1.f)) * TW;
            nvgBeginPath(vg);
            nvgRect(vg, tx, Y0, X0 + TW - tx, TH);
            nvgFillColor(vg, ag::withA(ag::violet(), 0.12f));
            nvgFill(vg);

            nvgBeginPath(vg);
            nvgMoveTo(vg, tx + 0.5f, Y0);
            nvgLineTo(vg, tx + 0.5f, Y0 + TH);
            nvgStrokeColor(vg, nvgRGB(0xd8, 0xb0, 0xff));
            nvgStrokeWidth(vg, 1.3f);
            nvgStroke(vg);

            // Right-channel tap (thin cyan line)
            float txR = X0 + (1.f - std::min(std::max(readAgeR, 0.f), 1.f)) * TW;
            nvgBeginPath(vg);
            nvgMoveTo(vg, txR + 0.5f, Y0);
            nvgLineTo(vg, txR + 0.5f, Y0 + TH);
            nvgStrokeColor(vg, ag::accent());
            nvgStrokeWidth(vg, 1.f);
            nvgStroke(vg);

            if (glf > 0.02f)
            {
                nvgBeginPath(vg);
                nvgCircle(vg, tx + 0.5f, mid, 3.f + (1.f - glf) * 14.f);
                nvgStrokeColor(vg, ag::withA(ag::violet(), 0.9f * glf));
                nvgStrokeWidth(vg, 1.5f);
                nvgStroke(vg);
            }

            // Modulation wobble under the tap
            {
                float mx = tx + 0.5f + std::min(std::max(mod, -1.f), 1.f) * 8.f;
                nvgBeginPath(vg);
                nvgCircle(vg, mx, Y0 + TH - 5.f, 2.f);
                nvgFillColor(vg, ag::violet());
                nvgFill(vg);
            }

            // Now marker
            nvgBeginPath(vg);
            nvgRect(vg, X0 + TW - 1.5f, Y0, 1.5f, TH);
            nvgFillColor(vg, nvgRGBA(255, 255, 255, 200));
            nvgFill(vg);
            nvgRestore(vg);

            // Tap triangle sits just above the plot, between header and timeline
            nvgBeginPath(vg);
            nvgMoveTo(vg, tx - 3.5f, Y0 - 4.f);
            nvgLineTo(vg, tx + 4.5f, Y0 - 4.f);
            nvgLineTo(vg, tx + 0.5f, Y0 + 1.f);
            nvgClosePath(vg);
            nvgFillColor(vg, ag::violet());
            nvgFill(vg);

            // ---- output meters (right of the timeline) ----
            ag::meter(vg, X0 + TW + 6.f, Y0, 4.f, TH, std::min(mL / 5.f, 1.f));
            ag::meter(vg, X0 + TW + 12.f, Y0, 4.f, TH, std::min(mR / 5.f, 1.f));

            // ---- state chips (own row under the ruler) ----
            const float cy = 121.f, ch = 13.f, cw = 34.f, pitch = 39.7f;
            ag::chip(vg, 10.f + pitch * 0, cy, cw, ch, "FRZ", frz, ag::violet());
            ag::chip(vg, 10.f + pitch * 1, cy, cw, ch, "REV", rev, ag::accent());
            ag::chip(vg, 10.f + pitch * 2, cy, cw, ch, "CHS", chs, ag::accent());
            ag::chip(vg, 10.f + pitch * 3, cy, cw, ch, "PNG", png, ag::accent());
            ag::chip(vg, 10.f + pitch * 4, cy, cw, ch, "CRSH", crush, ag::accent());
            ag::chip(vg, 10.f + pitch * 5, cy, cw, ch, "PHS", phs, ag::accent());
            ag::chip(vg, 10.f + pitch * 6, cy, cw, ch, "GATE", gAct && gOpen, ag::violet());

            // ---- header readouts ----
            char buf[64];
            if (divL >= 0)
                snprintf(buf, sizeof(buf), "L %s  R %s", PD_DIV_NAMES[divL], PD_DIV_NAMES[divR]);
            else
                snprintf(buf, sizeof(buf), "L %.0f  R %.0f MS", timeMsL, timeMsR);
            ag::text(vg, 10.f, 8.f, buf, 7.f, ag::accent(), ag::ALIGN_L, 0.5f);
            snprintf(buf, sizeof(buf), "FB %.0f%%", fb * 100.f);
            ag::text(vg, W / 2.f, 8.f, buf, 7.f, ag::accent(), ag::ALIGN_C, 0.5f);
            snprintf(buf, sizeof(buf), "MIX %.0f%%", mix * 100.f);
            ag::text(vg, W - 10.f, 8.f, buf, 7.f, ag::accent(), ag::ALIGN_R, 0.5f);

            // ---- footer readouts ----
            snprintf(buf, sizeof(buf), "DRV %.1fX", drive);
            ag::text(vg, 10.f, 146.f, buf, 7.f, ag::dim(), ag::ALIGN_L, 0.5f);
            snprintf(buf, sizeof(buf), "GLT %.0f%%  RNG %.0f%%", glitch * 100.f, ring * 100.f);
            ag::text(vg, W / 2.f, 146.f, buf, 7.f, ag::dim(), ag::ALIGN_C, 0.5f);
            snprintf(buf, sizeof(buf), "SRR %.0f%%", srr * 100.f);
            ag::text(vg, W - 10.f, 146.f, buf, 7.f, ag::dim(), ag::ALIGN_R, 0.5f);

            Widget::drawLayer(args, layer);
        }
    };

} // namespace

// ------------------------------------------------------------
// Widget: adds the static panel, screws, the live display, the thirteen knobs
// (eight delay + five FX), the six switches with their LEDs, and the
// input/CV/output jacks.
// ------------------------------------------------------------
struct PsyDelayWidget : ModuleWidget
{
    // Builds the widget tree: static background, screws, display, the six
    // eight left delay knobs and five right FX knobs, the six switches each with a
    // status LED (violet for freeze, cyan otherwise), and the L/R inputs,
    // clock + six CV/gate inputs, and L/R outputs.
    PsyDelayWidget(PsyDelay *module)
    {
        setModule(module);
        box.size = Vec(PD_PANEL_W, PD_PANEL_H);

        addChild(new PDPanelBackground());

        addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, box.size.y - RACK_GRID_WIDTH)));
        addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, box.size.y - RACK_GRID_WIDTH)));

        addChild(new PDDisplayWidget(module));

        // ---- left / right knobs ----
        const int leftIds[8] = {PsyDelay::TIME_L_PARAM, PsyDelay::TIME_R_PARAM, PsyDelay::FEEDBACK_PARAM,
                                PsyDelay::CROSS_MOD_PARAM, PsyDelay::MIX_PARAM, PsyDelay::COLOR_PARAM,
                                PsyDelay::DRIVE_PARAM, PsyDelay::MOD_DEPTH_PARAM};
        const int rightIds[5] = {PsyDelay::HOWL_PARAM, PsyDelay::RING_MOD_PARAM, PsyDelay::GLITCH_PARAM,
                                 PsyDelay::GATE_THRESH_PARAM, PsyDelay::SRR_PARAM};
        for (int i = 0; i < 8; ++i)
            addParam(createParamCentered<RoundSmallBlackKnob>(Vec(PD_LCOL[i % 2], pdKnobY(i / 2)), module, leftIds[i]));
        for (int i = 0; i < 5; ++i)
            addParam(createParamCentered<RoundSmallBlackKnob>(Vec(PD_RCOL[i % 2], pdKnobY(i / 2)), module, rightIds[i]));
        agmm::addKnobArcs(this, 6.f);

        // ---- switches with LEDs ----
        const int swIds[6] = {PsyDelay::REVERSE_SWITCH, PsyDelay::CHAOS_SWITCH, PsyDelay::PINGPONG_SWITCH,
                              PsyDelay::BITCRUSH_SWITCH, PsyDelay::PHASE_FLIP_SWITCH, PsyDelay::FREEZE_SWITCH};
        const int ledIds[6] = {PsyDelay::REVERSE_LIGHT, PsyDelay::CHAOS_LIGHT, PsyDelay::PINGPONG_LIGHT,
                               PsyDelay::BITCRUSH_LIGHT, PsyDelay::PHASE_FLIP_LIGHT, PsyDelay::FREEZE_LIGHT};
        for (int i = 0; i < 6; ++i)
        {
            float cx = pdCenterX(i);
            addParam(createParamCentered<CKSS>(Vec(cx - 6.f, pdSwY()), module, swIds[i]));
            if (i == 5)
                addChild(createLightCentered<SmallLight<agmm::VioletLight>>(Vec(cx + 11.f, pdSwY()), module, ledIds[i]));
            else
                addChild(createLightCentered<SmallLight<agmm::CyanLight>>(Vec(cx + 11.f, pdSwY()), module, ledIds[i]));
        }

        // ---- jacks ----
        const float jy = pdJackY();
        addInput(createInputCentered<DarkPJ301MPort>(Vec(PD_LCOL[0], jy), module, PsyDelay::LEFT_INPUT));
        addInput(createInputCentered<DarkPJ301MPort>(Vec(PD_LCOL[1], jy), module, PsyDelay::RIGHT_INPUT));
        const int cvIds[7] = {PsyDelay::CLOCK_INPUT, PsyDelay::TIME_CV_INPUT, PsyDelay::HOWL_CV_INPUT,
                              PsyDelay::RING_CV_INPUT, PsyDelay::GLITCH_CV_INPUT, PsyDelay::GATE_CV_INPUT,
                              PsyDelay::FREEZE_CV_INPUT};
        for (int i = 0; i < 7; ++i)
            addInput(createInputCentered<DarkPJ301MPort>(Vec(pdCvX(i), jy), module, cvIds[i]));
        addOutput(createOutputCentered<DarkPJ301MPort>(Vec(PD_RCOL[0], jy), module, PsyDelay::OUT_L_OUTPUT));
        addOutput(createOutputCentered<DarkPJ301MPort>(Vec(PD_RCOL[1], jy), module, PsyDelay::OUT_R_OUTPUT));
        agmm::addKnobArcs(this, 6.f);
    }

    void appendContextMenu(Menu *menu) override
    {
        agmm::addYouTubeLink(menu); // adds "Visit my youtube channel!"
        agmm::addGitLink(menu); // adds "Visit my git repo!"
        // ... your other menu items ...
    }
};

Model *modelPsyDelay = createModel<PsyDelay, PsyDelayWidget>("PsyDelay");