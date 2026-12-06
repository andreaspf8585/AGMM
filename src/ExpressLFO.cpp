#include "YouTubeLoad.hpp"
#include "GitLoad.hpp"
#include "plugin.hpp"
#include "agmm_ui.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <algorithm>
#include "Knob_arcs.hpp"

// ============================================================
// ExpressLFO - multi LFO (24 HP)
// ============================================================
//
// -----------------------------------------------------------------------------
// OVERVIEW
// -----------------------------------------------------------------------------
// ExpressLFO is a 20-output multi LFO. A single master frequency (0.001 ..
// 1024 Hz, default 1 Hz) drives four waveforms (sine, triangle, saw, pulse),
// each available at five ratios of the master frequency: /4, /2, x1, x2, x4.
//
// All outputs are derived from ONE master phase "psi" that runs from 0 to 4
// (four base cycles). The phase of an output with ratio m is frac(psi * m),
// so every output stays perfectly phase-locked to the others, including the
// divided ones (4 is a multiple of every ratio's period).
//
// Controls:
//   FREQ   master frequency (exponential, 0.001 .. 1024 Hz, default 1 Hz)
//   FM IN  1 V/oct frequency modulation input, with an attenuverter (-100%
//          .. +100%, default 0%)
//   CLK    clock input: when patched, one LFO cycle = one clock period. The
//          FREQ knob and FM are ignored while a clock is being received, and
//          each clock edge re-aligns the master phase to the nearest whole
//          base cycle (the /2 and /4 counting is preserved).
//   RESET  rising edge restarts all phases from zero.
//   PW     pulse width of the pulse outputs (default 50%).
//   CHAOS  0..100% (default 0%): adds a smooth random wobble to the shared
//          frequency plus smooth random noise on every output.
//   BIPOLAR button: lit = -5..+5 V (default), unlit = 0..+10 V.
//
// File structure:
//   1. Layout constants.
//   2. Waveform function and ChaosGen (smooth random generator).
//   3. ExpressLFO module: parameters, clock measurement and process().
//   4. Anonymous-namespace UI: ELPanel (static art) and ELDisplay (live
//      readout and waveform preview).
//   5. ExpressLFOWidget: places knobs, jacks and the polarity button.
//   6. Model registration.
// -----------------------------------------------------------------------------

// ------------------------------------------------------------
// Layout (24 HP = 360 x 380)
// ------------------------------------------------------------
static const float EL_W = RACK_GRID_WIDTH * 24; // 360
static const float EL_H = RACK_GRID_HEIGHT;     // 380

// Control rows: label above each control inside a plate
static const float EL_R1_TOP = 44.f, EL_R1_H = 60.f;
static const float EL_R2_TOP = 108.f, EL_R2_H = 56.f;
static const float EL_C_FREQ = 54.f, EL_C_FREQ_W = 80.f;
static const float EL_C_COL[3] = {123.f, 175.f, 227.f};
static const float EL_C_W = 46.f;

// Display (bezel is drawn 4 px around it)
static const float EL_DX = 264.f, EL_DY = 48.f, EL_DW = 80.f, EL_DH = 112.f;

// Output grid: 4 rows (waveforms) x 5 columns (ratios)
static const float EL_OUT_HDR_Y = 176.f;
static const float EL_COLHDR_Y = 190.f;
static const float EL_ROW_TOP0 = 198.f, EL_ROW_PITCH = 38.f, EL_ROW_H = 34.f;
static const float EL_ROW_X = 12.f, EL_ROW_W = 336.f;
static const float EL_JACK_X0 = 87.f, EL_JACK_DX = 58.f;
// Returns the top edge of output row r (0..3).
static float elRowTop(int r) { return EL_ROW_TOP0 + (float)r * EL_ROW_PITCH; }
// Returns the horizontal centre of output column c (0..4).
static float elJackX(int c) { return EL_JACK_X0 + (float)c * EL_JACK_DX; }
// Returns the vertical centre of the jacks in output row r (0..3).
static float elJackY(int r) { return elRowTop(r) + EL_ROW_H / 2.f; }

static const float EL_FREQ_MIN = 0.001f;
static const float EL_FREQ_MAX = 1024.f;

// Frequency ratios of the five columns, and names used for labels/tooltips.
static const float EL_MULT[5] = {0.25f, 0.5f, 1.f, 2.f, 4.f};
static const char *const EL_RATIO_NAMES[5] = {"/4", "/2", "x1", "x2", "x4"};
static const char *const EL_WAVE_NAMES[4] = {"Sine", "Triangle", "Saw", "Pulse"};

// ------------------------------------------------------------
// Waveforms
// ------------------------------------------------------------
// Returns one sample (-1..+1) of waveform `type` (0 sine, 1 triangle, 2 saw,
// 3 pulse) at phase `p` (0..1). All waves start at their natural zero or
// minimum point: sine and triangle start at 0 and rise, the saw ramps up from
// -1, and the pulse is high for the first `pw` of the cycle.
static float elWave(int type, float p, float pw)
{
    switch (type)
    {
    case 0:
        return std::sin(2.f * (float)M_PI * p);
    case 1:
        if (p < 0.25f)
            return 4.f * p;
        if (p < 0.75f)
            return 2.f - 4.f * p;
        return 4.f * p - 4.f;
    case 2:
        return 2.f * p - 1.f;
    default:
        return (p < pw) ? 1.f : -1.f;
    }
}

// Smooth random generator: picks a new random target (-1..1) every cycle of
// its internal phase and glides to it with a smoothstep curve. Used for the
// chaos noise; the glide rate scales with the output frequency so the noise
// character follows the LFO speed.
struct ChaosGen
{
    float a = 0.f, b = 0.f, t = 1.f;

    // Advances the generator by `inc` (fraction of one random segment per
    // sample) and returns the current smoothed value in -1..1.
    float process(float inc)
    {
        t += std::min(std::max(inc, 0.f), 1.f);
        if (t >= 1.f)
        {
            t -= 1.f;
            a = b;
            b = rack::random::uniform() * 2.f - 1.f;
        }
        float s = t * t * (3.f - 2.f * t);
        return a + (b - a) * s;
    }
};

// ----------------------------------------------------------------------------
// Module
// ----------------------------------------------------------------------------
struct ExpressLFO : Module
{
    enum ParamId
    {
        FREQ_PARAM,
        FM_AMT_PARAM,
        PW_PARAM,
        CHAOS_PARAM,
        BIPOLAR_PARAM,
        PARAMS_LEN
    };
    enum InputId
    {
        FM_INPUT,
        CLK_INPUT,
        RESET_INPUT,
        INPUTS_LEN
    };
    enum OutputId
    {
        OUT_OFFSET, // 20 outputs: row * 5 + column
        OUT_MAX = OUT_OFFSET + 20,
        OUTPUTS_LEN = OUT_MAX
    };
    enum LightId
    {
        BIPOLAR_LIGHT,
        LIGHTS_LEN
    };

    // ---- phase / clock state ----
    float psi = 0.f; // master phase, 0..4 base cycles
    dsp::SchmittTrigger clockTrig, resetTrig;
    float sinceClock = 0.f;
    float clockFreq = 1.f;
    bool clockSeen = false;  // at least one edge received
    bool clockValid = false; // a full period has been measured

    // ---- chaos ----
    ChaosGen wobble;
    ChaosGen noise[20];

    // ---- display data (torn reads are only cosmetic) ----
    float dispFreq = 1.f;
    float dispPsi = 0.f;
    bool dispExt = false;

    // Constructor: configures parameters (exponential frequency knob), the
    // three inputs and the 20 outputs.
    ExpressLFO()
    {
        config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN, LIGHTS_LEN);

        // The knob stores log2(freq); the tooltip shows 2^value Hz.
        configParam(FREQ_PARAM, std::log2(EL_FREQ_MIN), std::log2(EL_FREQ_MAX), 0.f,
                    "Frequency", " Hz", 2.f, 1.f);
        configParam(FM_AMT_PARAM, -1.f, 1.f, 0.f, "FM amount (1 V/oct)", "%", 0.f, 100.f);
        configParam(PW_PARAM, 0.01f, 0.99f, 0.5f, "Pulse width", "%", 0.f, 100.f);
        configParam(CHAOS_PARAM, 0.f, 1.f, 0.f, "Chaos", "%", 0.f, 100.f);
        configSwitch(BIPOLAR_PARAM, 0.f, 1.f, 1.f, "Output range",
                     {"Unipolar (0 to 10 V)", "Bipolar (-5 to 5 V)"});

        configInput(FM_INPUT, "Frequency modulation (1 V/oct)");
        configInput(CLK_INPUT, "Clock (one LFO cycle per clock)");
        configInput(RESET_INPUT, "Reset");

        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 5; ++c)
                configOutput(OUT_OFFSET + r * 5 + c, string::f("%s %s", EL_WAVE_NAMES[r], EL_RATIO_NAMES[c]));
    }

    // Main callback: measures the clock, applies reset, computes the master
    // frequency (knob + FM, or clock), advances the master phase (with chaos
    // wobble), then writes the 20 outputs (with chaos noise) in the selected
    // output range.
    void process(const ProcessArgs &args) override
    {
        const float dt = args.sampleTime;
        const bool bipolar = params[BIPOLAR_PARAM].getValue() > 0.5f;
        const float pw = rack::math::clamp(params[PW_PARAM].getValue(), 0.01f, 0.99f);
        const float chaos = rack::math::clamp(params[CHAOS_PARAM].getValue(), 0.f, 1.f);

        // ---- clock: measure the period between rising edges ----
        const bool clkConnected = inputs[CLK_INPUT].isConnected();
        sinceClock = std::min(sinceClock + dt, 2000.f);
        if (clkConnected)
        {
            if (clockTrig.process(inputs[CLK_INPUT].getVoltage(), 0.1f, 1.f))
            {
                if (clockSeen && sinceClock > 1e-4f && sinceClock < 1000.f)
                {
                    clockFreq = rack::math::clamp(1.f / sinceClock, EL_FREQ_MIN, EL_FREQ_MAX);
                    clockValid = true;
                    // align to the nearest whole base cycle, keeping the /2 and /4 counting
                    psi = std::round(psi);
                    if (psi >= 4.f)
                        psi = 0.f;
                }
                clockSeen = true;
                sinceClock = 0.f;
            }
        }
        else
        {
            clockSeen = false;
            clockValid = false;
            clockTrig.reset();
        }

        // ---- reset ----
        if (resetTrig.process(inputs[RESET_INPUT].getVoltage(), 0.1f, 1.f))
            psi = 0.f;

        // ---- master frequency ----
        const bool ext = clkConnected && clockValid;
        float baseF;
        if (ext)
        {
            baseF = clockFreq;
        }
        else
        {
            baseF = std::exp2(params[FREQ_PARAM].getValue());
            baseF *= std::exp2(inputs[FM_INPUT].getVoltage() * params[FM_AMT_PARAM].getValue());
        }
        baseF = rack::math::clamp(baseF, EL_FREQ_MIN, EL_FREQ_MAX);

        // ---- chaos: shared frequency wobble (up to +-0.5 octave) ----
        float f = baseF;
        if (chaos > 0.f)
            f *= std::exp2(chaos * 0.5f * wobble.process(baseF * 2.f * dt));

        // ---- advance the master phase (0..4) ----
        psi += f * dt;
        if (psi >= 4.f)
            psi -= 4.f * std::floor(psi / 4.f);

        // ---- outputs ----
        for (int c = 0; c < 5; ++c)
        {
            float ph = psi * EL_MULT[c];
            ph -= std::floor(ph);

            for (int r = 0; r < 4; ++r)
            {
                const int idx = OUT_OFFSET + r * 5 + c;
                if (!outputs[idx].isConnected())
                    continue;

                float v = elWave(r, ph, pw);
                if (chaos > 0.f)
                {
                    v += chaos * 0.6f * noise[r * 5 + c].process(baseF * EL_MULT[c] * 8.f * dt);
                    v = rack::math::clamp(v, -1.f, 1.f);
                }
                outputs[idx].setVoltage(bipolar ? v * 5.f : (v + 1.f) * 5.f);
            }
        }

        lights[BIPOLAR_LIGHT].setBrightness(bipolar ? 1.f : 0.f);
        dispFreq = baseF;
        dispPsi = psi;
        dispExt = ext;
    }
};

// ----------------------------------------------------------------------------
// UI (anonymous namespace: names cannot clash with other module files)
// ----------------------------------------------------------------------------
namespace
{
    namespace ag = agmm;

    // Returns the accent colour of waveform row r (sine cyan, triangle light
    // cyan, saw orange, pulse violet).
    NVGcolor elWaveColor(int r)
    {
        switch (r)
        {
        case 0:
            return ag::accent();
        case 1:
            return ag::bright();
        case 2:
            return ag::warm();
        default:
            return ag::violet();
        }
    }

    // Draws a small icon of waveform `type` centred on (cx, cy), 24 px wide.
    void elDrawWaveIcon(NVGcontext *vg, float cx, float cy, int type, NVGcolor col)
    {
        const float x0 = cx - 12.f, a = 4.f;
        nvgBeginPath(vg);
        switch (type)
        {
        case 0:
            for (int i = 0; i <= 24; ++i)
            {
                float x = x0 + (float)i;
                float y = cy - a * std::sin(2.f * (float)M_PI * (float)i / 24.f);
                if (i == 0)
                    nvgMoveTo(vg, x, y);
                else
                    nvgLineTo(vg, x, y);
            }
            break;
        case 1:
            nvgMoveTo(vg, x0, cy);
            nvgLineTo(vg, x0 + 6.f, cy - a);
            nvgLineTo(vg, x0 + 18.f, cy + a);
            nvgLineTo(vg, x0 + 24.f, cy);
            break;
        case 2:
            nvgMoveTo(vg, x0, cy + a);
            nvgLineTo(vg, x0 + 12.f, cy - a);
            nvgLineTo(vg, x0 + 12.f, cy + a);
            nvgLineTo(vg, x0 + 24.f, cy - a);
            break;
        default:
            nvgMoveTo(vg, x0, cy + a);
            nvgLineTo(vg, x0, cy - a);
            nvgLineTo(vg, x0 + 12.f, cy - a);
            nvgLineTo(vg, x0 + 12.f, cy + a);
            nvgLineTo(vg, x0 + 24.f, cy + a);
            break;
        }
        nvgStrokeColor(vg, ag::withA(col, 0.9f));
        nvgStrokeWidth(vg, 1.2f);
        nvgLineJoin(vg, NVG_ROUND);
        nvgStroke(vg);
    }

    // ------------------------------------------------------------
    // Panel background
    // ------------------------------------------------------------
    struct ELPanel : TransparentWidget
    {
        ELPanel() { box.size = Vec(EL_W, EL_H); }

        // Draws all static art: base panel, display bezel, the CONTROL cells,
        // and the OUTPUT block (column ratio labels, one tinted plate per
        // waveform row with its icon and name).
        void draw(const DrawArgs &args) override
        {
            NVGcontext *vg = args.vg;
            ag::panelBase(vg, EL_W, EL_H, "EXPRESSLFO");
            ag::bezel(vg, EL_DX, EL_DY, EL_DW, EL_DH);

            // ---- control block ----
            ag::sectionHeader(vg, EL_W, 36.f, "CONTROL", 12.f);
            ag::cell(vg, EL_C_FREQ, EL_R1_TOP, EL_C_FREQ_W, EL_R1_H, "FREQ");
            ag::cell(vg, EL_C_COL[0], EL_R1_TOP, EL_C_W, EL_R1_H, "FM IN");
            ag::cell(vg, EL_C_COL[1], EL_R1_TOP, EL_C_W, EL_R1_H, "FM AMT");
            ag::cell(vg, EL_C_COL[2], EL_R1_TOP, EL_C_W, EL_R1_H, "CLK");

            ag::cell(vg, EL_C_FREQ, EL_R2_TOP, EL_C_FREQ_W, EL_R2_H, "PW");
            ag::cell(vg, EL_C_COL[0], EL_R2_TOP, EL_C_W, EL_R2_H, "CHAOS");
            ag::cell(vg, EL_C_COL[1], EL_R2_TOP, EL_C_W, EL_R2_H, "BIPOLAR");
            ag::cell(vg, EL_C_COL[2], EL_R2_TOP, EL_C_W, EL_R2_H, "RESET");

            // ---- output block ----
            ag::sectionHeader(vg, EL_W, EL_OUT_HDR_Y, "OUTPUT", 12.f);
            for (int c = 0; c < 5; ++c)
                ag::text(vg, elJackX(c), EL_COLHDR_Y, EL_RATIO_NAMES[c], 8.f, ag::accent(), ag::ALIGN_C, 1.f);

            static const char *rowLab[4] = {"SINE", "TRI", "SAW", "PULSE"};
            for (int r = 0; r < 4; ++r)
            {
                float top = elRowTop(r);
                ag::plate(vg, EL_ROW_X + EL_ROW_W / 2.f, top, EL_ROW_W, EL_ROW_H, true);
                ag::text(vg, 35.f, top + 9.f, rowLab[r], 7.f, ag::dim(), ag::ALIGN_C, 0.5f);
                elDrawWaveIcon(vg, 35.f, top + 23.f, r, elWaveColor(r));
            }

            Widget::draw(args);
        }
    };

    // ------------------------------------------------------------
    // Display: frequency readout, mode chips, live waveform preview
    // ------------------------------------------------------------
    struct ELDisplay : TransparentWidget
    {
        ExpressLFO *module = nullptr;

        ELDisplay(ExpressLFO *m) : module(m)
        {
            box.pos = Vec(EL_DX, EL_DY);
            box.size = Vec(EL_DW, EL_DH);
        }

        // Static layer: flat screen background.
        void draw(const DrawArgs &args) override
        {
            ag::screen(args.vg, 0.f, 0.f, EL_DW, EL_DH);
            Widget::draw(args);
        }

        // Layer-1 overlay: frequency, chips, the four-wave preview with
        // playhead and dots, and the PW / CHAOS readout. Uses demo values in
        // the module browser.
        void drawLayer(const DrawArgs &args, int layer) override
        {
            if (layer != 1)
            {
                Widget::drawLayer(args, layer);
                return;
            }
            NVGcontext *vg = args.vg;
            const float W = EL_DW;

            float freq = 1.f, psi = 1.3f, pw = 0.5f, chaos = 0.f;
            bool ext = false, bipolar = true;
            if (module)
            {
                freq = module->dispFreq;
                psi = module->dispPsi;
                ext = module->dispExt;
                pw = module->params[ExpressLFO::PW_PARAM].getValue();
                chaos = module->params[ExpressLFO::CHAOS_PARAM].getValue();
                bipolar = module->params[ExpressLFO::BIPOLAR_PARAM].getValue() > 0.5f;
            }
            float phase = psi - std::floor(psi);
            char buf[48];

            // Row 1: label + unit
            ag::text(vg, 6.f, 9.f, "FREQ", 7.f, ag::dim(), ag::ALIGN_L, 0.5f);
            ag::text(vg, W - 6.f, 9.f, "HZ", 7.f, ag::dim(), ag::ALIGN_R, 0.5f);

            // Row 2: frequency value
            if (freq >= 100.f)
                snprintf(buf, sizeof(buf), "%.1f", freq);
            else if (freq >= 10.f)
                snprintf(buf, sizeof(buf), "%.2f", freq);
            else if (freq >= 1.f)
                snprintf(buf, sizeof(buf), "%.3f", freq);
            else
                snprintf(buf, sizeof(buf), "%.4f", freq);
            ag::text(vg, W / 2.f, 27.f, buf, 13.f, nvgRGB(0xff, 0xe6, 0x80), ag::ALIGN_C, 0.5f);

            // Row 3: chips (clock/free, polarity)
            {
                const char *t0 = ext ? "CLK" : "INT";
                const char *t1 = bipolar ? "BIP" : "UNI";
                float w0 = ag::textWidth(vg, t0, 7.f, 0.5f) + 8.f;
                float w1 = ag::textWidth(vg, t1, 7.f, 0.5f) + 8.f;
                ag::chip(vg, 6.f, 42.f, w0, 12.f, t0, ext, ag::warm());
                ag::chip(vg, 6.f + w0 + 4.f, 42.f, w1, 12.f, t1, true, ag::accent());
            }

            // Rows 4-7: preview of the four x1 waves with playhead and dots
            const float px0 = 8.f, pw_px = 64.f, amp = 3.5f;
            const float yc[4] = {64.f, 74.f, 84.f, 94.f};
            for (int r = 0; r < 4; ++r)
            {
                nvgBeginPath(vg);
                nvgMoveTo(vg, px0, yc[r]);
                nvgLineTo(vg, px0 + pw_px, yc[r]);
                nvgStrokeColor(vg, nvgRGBA(255, 255, 255, 18));
                nvgStrokeWidth(vg, 1.f);
                nvgStroke(vg);

                nvgBeginPath(vg);
                for (int i = 0; i <= 128; ++i)
                {
                    float p = (float)i / 128.f;
                    float x = px0 + pw_px * p;
                    float y = yc[r] - amp * elWave(r, std::min(p, 0.9999f), pw);
                    if (i == 0)
                        nvgMoveTo(vg, x, y);
                    else
                        nvgLineTo(vg, x, y);
                }
                nvgStrokeColor(vg, ag::withA(elWaveColor(r), 0.85f));
                nvgStrokeWidth(vg, 1.f);
                nvgStroke(vg);
            }

            float hx = px0 + pw_px * phase;
            nvgBeginPath(vg);
            nvgMoveTo(vg, hx, 59.f);
            nvgLineTo(vg, hx, 99.f);
            nvgStrokeColor(vg, ag::withA(ag::bright(), 0.35f));
            nvgStrokeWidth(vg, 1.f);
            nvgStroke(vg);

            for (int r = 0; r < 4; ++r)
            {
                float y = yc[r] - amp * elWave(r, phase, pw);
                nvgBeginPath(vg);
                nvgCircle(vg, hx, y, 1.9f);
                nvgFillColor(vg, nvgRGBAf(1.f, 1.f, 1.f, 0.95f));
                nvgFill(vg);
            }

            // Last row: PW and chaos readouts
            snprintf(buf, sizeof(buf), "PW %.0f%%  CH %.0f%%", pw * 100.f, chaos * 100.f);
            ag::text(vg, W / 2.f, 106.f, buf, 7.f, ag::dim(), ag::ALIGN_C, 0.f);

            Widget::drawLayer(args, layer);
        }
    };

} // namespace

// ----------------------------------------------------------------------------
// Module widget
// ----------------------------------------------------------------------------
struct ExpressLFOWidget : ModuleWidget
{
    // Builds the widget tree: static panel, screws, display, the control
    // knobs, jacks and polarity button, and the 4 x 5 output jacks.
    ExpressLFOWidget(ExpressLFO *module)
    {
        setModule(module);
        box.size = Vec(EL_W, EL_H);

        addChild(new ELPanel());

        addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, box.size.y - RACK_GRID_WIDTH)));
        addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, box.size.y - RACK_GRID_WIDTH)));

        addChild(new ELDisplay(module));

        // ---- knobs ----
        addParam(createParamCentered<RoundBigBlackKnob>(Vec(EL_C_FREQ, EL_R1_TOP + 36.f), module, ExpressLFO::FREQ_PARAM));
        addParam(createParamCentered<RoundSmallBlackKnob>(Vec(EL_C_COL[1], EL_R1_TOP + 35.f), module, ExpressLFO::FM_AMT_PARAM));
        addParam(createParamCentered<RoundSmallBlackKnob>(Vec(EL_C_FREQ, EL_R2_TOP + 35.f), module, ExpressLFO::PW_PARAM));
        addParam(createParamCentered<RoundSmallBlackKnob>(Vec(EL_C_COL[0], EL_R2_TOP + 35.f), module, ExpressLFO::CHAOS_PARAM));
        agmm::addKnobArcs(this, 2.f);

        // ---- jacks and polarity button ----
        addInput(createInputCentered<DarkPJ301MPort>(Vec(EL_C_COL[0], EL_R1_TOP + 34.f), module, ExpressLFO::FM_INPUT));
        addInput(createInputCentered<DarkPJ301MPort>(Vec(EL_C_COL[2], EL_R1_TOP + 34.f), module, ExpressLFO::CLK_INPUT));
        addParam(createLightParamCentered<VCVLightLatch<MediumSimpleLight<agmm::CyanLight>>>(
            Vec(EL_C_COL[1], EL_R2_TOP + 34.f), module, ExpressLFO::BIPOLAR_PARAM, ExpressLFO::BIPOLAR_LIGHT));
        addInput(createInputCentered<DarkPJ301MPort>(Vec(EL_C_COL[2], EL_R2_TOP + 34.f), module, ExpressLFO::RESET_INPUT));

        // ---- 4 x 5 output grid: row = waveform, column = ratio ----
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 5; ++c)
                addOutput(createOutputCentered<DarkPJ301MPort>(
                    Vec(elJackX(c), elJackY(r)), module, ExpressLFO::OUT_OFFSET + r * 5 + c));
    }

    // Adds the right-click menu (git link only).
    void appendContextMenu(ui::Menu *menu) override
    {
        agmm::addGitLink(menu); // adds "Visit my git repo!"
		agmm::addYouTubeLink(menu); // adds "Visit my youtube channel!"
    }
};

Model *modelExpressLFO = createModel<ExpressLFO, ExpressLFOWidget>("ExpressLFO");