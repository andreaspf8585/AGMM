#include "YouTubeLoad.hpp"
#include "GitLoad.hpp"
#include "plugin.hpp"
#include "AgmmViz.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <memory>
#include "Knob_arcs.hpp"

// ============================================================
// Dark Hall
// ============================================================
//
// -----------------------------------------------------------------------------
// OVERVIEW
// -----------------------------------------------------------------------------
// DarkHall is a 16 HP stereo reverb: eight damped comb filters per channel
// feeding four series Schroeder all-passes per channel. The left and right
// tanks use different delay lengths and quadrature-phased modulation, so even
// a mono input produces a decorrelated, wide wet signal. A mid/side WIDTH
// control scales the side component, and a stereo pre-delay precedes the tank.
//
// Visualisation (see AgmmViz.hpp): scope, 5 s decay history with RT60 slope,
// L/R meters with peak hold, 16-band spectrum with peak hold, goniometer,
// correlation meter and per-comb activity bars.
//
// File structure:
//   1. Constants.
//   2. DarkHall module (DSP, params, ports).
//   3. Layout constants (16 HP = 240 x 380 px).
//   4. Panel background widget.
//   5. DarkHallWidget.
//   6. Model registration.
// -----------------------------------------------------------------------------
static const int NUM_COMBS = 8;
static const int NUM_ALLPASS = 4;
static const int MAX_DELAY = 16384; // comb line length (fits 192 kHz at max size)
static const int AP_MAX = 4096;     // all-pass line length
static const int PRE_MAX = 48000;   // pre-delay line (250 ms at 192 kHz)

// Overall wet level after the all-pass chain. Raise for a louder tail.
static const float WET_GAIN = 0.6f;

// ============================================================
// Module
// ============================================================
struct DarkHall : Module
{
    float combL[NUM_COMBS][MAX_DELAY] = {};
    float combR[NUM_COMBS][MAX_DELAY] = {};
    float combStoreL[NUM_COMBS] = {};
    float combStoreR[NUM_COMBS] = {};

    float allpassL[NUM_ALLPASS][AP_MAX] = {};
    float allpassR[NUM_ALLPASS][AP_MAX] = {};
    int apIdxL[NUM_ALLPASS] = {};
    int apIdxR[NUM_ALLPASS] = {};

    float preBufL[PRE_MAX] = {};
    float preBufR[PRE_MAX] = {};
    int preIdx = 0;

    float modPhase[NUM_COMBS] = {};
    int writeIndex = 0;

    // ---- display state ----
    agmm::viz::VizData viz;
    int rtCounter = 0;

    enum ParamId
    {
        MIX_PARAM,
        SIZE_PARAM,
        DAMP_PARAM,
        MOD_PARAM,
        WIDTH_PARAM,
        PREDELAY_PARAM,
        PARAMS_LEN
    };

    enum InputId
    {
        IN_L,
        IN_R,
        INPUTS_LEN
    };

    enum OutputId
    {
        OUT_L,
        OUT_R,
        OUTPUTS_LEN
    };

    DarkHall()
    {
        config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN);

        configParam(MIX_PARAM, 0.f, 1.f, 0.4f, "Mix", "%", 0.f, 100.f);
        configParam(SIZE_PARAM, 0.f, 1.f, 0.7f, "Room size", "%", 0.f, 100.f);
        configParam(DAMP_PARAM, 0.f, 1.f, 0.6f, "Damping", "%", 0.f, 100.f);
        configParam(MOD_PARAM, 0.f, 1.f, 0.3f, "Modulation", "%", 0.f, 100.f);
        configParam(WIDTH_PARAM, 0.f, 2.f, 1.4f, "Stereo width", "%", 0.f, 100.f);
        configParam(PREDELAY_PARAM, 0.f, 0.2f, 0.03f, "Pre-delay", " ms", 0.f, 1000.f);

        configInput(IN_L, "Left (mono if R is unpatched)");
        configInput(IN_R, "Right");

        configOutput(OUT_L, "Left");
        configOutput(OUT_R, "Right");

        configBypass(IN_L, OUT_L);
        configBypass(IN_R, OUT_R);

        viz.refV = 5.f; // outputs swing +/-5 V
    }

    // Schroeder all-pass: w = x + g*d; y = d - g*w; buffer <- w.
    // Unity gain at every frequency.
    float allpass(float x, float *buf, int &idx, int len, float g)
    {
        if (idx >= len)
            idx = 0;
        float d = buf[idx];
        float w = x + g * d;
        buf[idx] = w;
        float y = d - g * w;
        if (++idx >= len)
            idx = 0;
        return y;
    }

    void process(const ProcessArgs &args) override
    {
        const float sr = args.sampleRate;
        const float dt = args.sampleTime;
        const float srScale = sr / 44100.f;

        // =====================
        // INPUT (attenuated). R is normalled to L so a mono source still
        // feeds both tanks.
        // =====================
        float inL = inputs[IN_L].getVoltage() * 0.2f;
        float inR = inputs[IN_R].isConnected() ? inputs[IN_R].getVoltage() * 0.2f : inL;

        float mix = params[MIX_PARAM].getValue();
        float size = params[SIZE_PARAM].getValue();
        float damp = std::pow(params[DAMP_PARAM].getValue(), 2.f);
        float modAmt = params[MOD_PARAM].getValue();
        float width = params[WIDTH_PARAM].getValue();
        float preTime = params[PREDELAY_PARAM].getValue();

        // ---- stereo pre-delay ----
        float preSamples = clamp(preTime * sr, 0.f, (float)PRE_MAX - 2.f);
        preBufL[preIdx] = inL;
        preBufR[preIdx] = inR;
        float tankInL = agmm::viz::readFrac(preBufL, preIdx, preSamples, PRE_MAX);
        float tankInR = agmm::viz::readFrac(preBufR, preIdx, preSamples, PRE_MAX);
        if (++preIdx >= PRE_MAX)
            preIdx = 0;

        static const int baseDelays[NUM_COMBS] = {
            1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
        // Extra samples on the right tank: decorrelates L/R.
        static const int stereoSpread[NUM_COMBS] = {
            31, 48, 65, 82, 99, 116, 133, 150};

        float sumL = 0.f;
        float sumR = 0.f;

        const float feedback = 0.75f + size * 0.2f;
        const float sizeScale = (0.5f + size) * srScale;
        const float crossAmt = 0.05f;
        const float lineDecay = 1.f - 6.f * dt;
        const float maxDly = (float)MAX_DELAY - 4.f;

        // Eight comb filters per channel: fractional modulated read, one-pole
        // damping in the loop, a touch of cross-feed (gain-normalised so the
        // loop can never exceed unity), and clamping.
        for (int i = 0; i < NUM_COMBS; i++)
        {
            modPhase[i] += dt * (0.05f + i * 0.01f);
            if (modPhase[i] > 1.f)
                modPhase[i] -= 1.f;

            float modL = std::sin(2.f * (float)M_PI * modPhase[i]);
            float modR = std::sin(2.f * (float)M_PI * (modPhase[i] + 0.25f + 0.05f * i));

            float delayL = (baseDelays[i] + modL * 25.f * modAmt) * sizeScale;
            float delayR = (baseDelays[i] + stereoSpread[i] + modR * 25.f * modAmt) * sizeScale;
            delayL = clamp(delayL, 4.f, maxDly);
            delayR = clamp(delayR, 4.f, maxDly);

            float dl = agmm::viz::readFrac(combL[i], writeIndex, delayL, MAX_DELAY);
            float dr = agmm::viz::readFrac(combR[i], writeIndex, delayR, MAX_DELAY);

            combStoreL[i] = dl * (1.f - damp) + combStoreL[i] * damp;
            combStoreR[i] = dr * (1.f - damp) + combStoreR[i] * damp;

            combStoreL[i] = clamp(combStoreL[i], -10.f, 10.f);
            combStoreR[i] = clamp(combStoreR[i], -10.f, 10.f);

            float fbL = (combStoreL[i] * (1.f - crossAmt) + dr * crossAmt) * feedback;
            float fbR = (combStoreR[i] * (1.f - crossAmt) + dl * crossAmt) * feedback;

            fbL = clamp(fbL, -5.f, 5.f);
            fbR = clamp(fbR, -5.f, 5.f);

            combL[i][writeIndex] = tankInL + fbL;
            combR[i][writeIndex] = tankInR + fbR;

            sumL += dl;
            sumR += dr;

            viz.trackLine(i, 0.5f * (std::fabs(dl) + std::fabs(dr)), lineDecay);
        }

        writeIndex++;
        if (writeIndex >= MAX_DELAY)
            writeIndex = 0;

        sumL /= NUM_COMBS;
        sumR /= NUM_COMBS;

        float apL = sumL;
        float apR = sumR;

        // Four series all-passes per channel; the right set is slightly
        // longer for extra decorrelation.
        static const int apBase[NUM_ALLPASS] = {556, 441, 341, 225};
        for (int i = 0; i < NUM_ALLPASS; i++)
        {
            int lenL = clamp((int)(apBase[i] * srScale), 8, AP_MAX);
            int lenR = clamp((int)((apBase[i] + 23) * srScale), 8, AP_MAX);
            apL = allpass(apL, allpassL[i], apIdxL[i], lenL, 0.6f);
            apR = allpass(apR, allpassR[i], apIdxR[i], lenR, 0.6f);
        }

        apL *= WET_GAIN;
        apR *= WET_GAIN;

        // Mid/side width on the wet signal.
        float mid = 0.5f * (apL + apR);
        float side = 0.5f * (apL - apR) * width;
        float wetL = mid + side;
        float wetR = mid - side;

        // Equal-power dry/wet mix.
        float dry = cosf(mix * M_PI_2);
        float wet = sinf(mix * M_PI_2);

        float outL = dry * inL + wet * wetL;
        float outR = dry * inR + wet * wetR;

        outL = tanh(outL * 1.2f);
        outR = tanh(outR * 1.2f);

        if (!std::isfinite(outL))
            outL = 0.f;
        if (!std::isfinite(outR))
            outR = 0.f;

        outputs[OUT_L].setVoltage(outL * 5.f);
        outputs[OUT_R].setVoltage(outR * 5.f);

        // ---- display data ----
        viz.process(outL * 5.f, outR * 5.f, sr, dt);

        if ((++rtCounter & 127) == 0)
        {
            // Mean comb loop time = 1378 samples at 44.1 kHz, scaled by size.
            float loopSec = 1378.f * (0.5f + size) / 44100.f;
            viz.rt60 = agmm::viz::rt60FromLoop(loopSec, feedback);
        }
    }
};

// ============================================================
// Layout (16 HP = 240 x 380 px)
//
//   y   0-15   screws
//   y  15      title
//   y  28-132  display (scope / decay / meters / spectrum / stereo / combs)
//   y 142      readouts (MIX, SIZE, WIDTH, RT60)
//   y 153      section: REVERB
//   y 159-225  row 1: MIX  SIZE  DAMP
//   y 229-295  row 2: MOD  WIDTH PRE-DLY
//   y 306      section: I / O
//   y 312-356  4 jack cells (2 inputs left, 2 outputs right)
//   y 371      maker tag
// ============================================================
static const float DH_PANEL_W = RACK_GRID_WIDTH * 16; // 240
static const float DH_PANEL_H = RACK_GRID_HEIGHT;     // 380

static const float DH_DISP_X = 14.f;
static const float DH_DISP_Y = 28.f;

static const float DH_SEC1_Y = 153.f;
static const float DH_CELL_W = 70.f, DH_CELL_H = 66.f;
static const float DH_ROW_TOP[2] = {159.f, 229.f};
static const float DH_CELL_LABEL = 10.f; // offsets from the plate top
static const float DH_CELL_KNOB = 38.f;
static float dhColX(int c) { return 44.f + 76.f * c; }

static const float DH_SEC2_Y = 306.f;
static const float DH_IO_TOP = 312.f, DH_IO_H = 44.f, DH_IO_W = 46.f;
static const float DH_IO_LABEL = 9.f, DH_IO_JACK = 30.f;
// Horizontal centre of I/O jack i (0..3): 2 inputs then 2 outputs.
static float dhIoX(int i) { return 33.f + 58.f * i; }

namespace
{
    using namespace agmm::viz;

    struct DhCellDef
    {
        const char *name;
        int param;
    };
    const DhCellDef DH_CELLS[6] = {
        {"MIX", DarkHall::MIX_PARAM},
        {"SIZE", DarkHall::SIZE_PARAM},
        {"DAMP", DarkHall::DAMP_PARAM},
        {"MOD", DarkHall::MOD_PARAM},
        {"WIDTH", DarkHall::WIDTH_PARAM},
        {"PRE-DLY", DarkHall::PREDELAY_PARAM},
    };
    const char *DH_IO_NAMES[4] = {"L IN", "R IN", "L OUT", "R OUT"};

    // Static artwork: background, section headers, control plates, labels.
    struct DhPanelBackground : TransparentWidget
    {
        DhPanelBackground() { box.size = Vec(DH_PANEL_W, DH_PANEL_H); }

        void draw(const DrawArgs &args) override
        {
            NVGcontext *vg = args.vg;

            panelBase(vg, DH_PANEL_W, DH_PANEL_H, "DARK HALL");

            sectionHeader(vg, DH_PANEL_W, DH_SEC1_Y, "REVERB");
            for (int i = 0; i < 6; ++i)
            {
                float cx = dhColX(i % 3);
                float top = DH_ROW_TOP[i / 3];
                plate(vg, cx, top, DH_CELL_W, DH_CELL_H);
                drawText(vg, cx, top + DH_CELL_LABEL, DH_CELLS[i].name, 8.f, colDim(), ALIGN_C, 0.5f);
            }

            sectionHeader(vg, DH_PANEL_W, DH_SEC2_Y, "I / O");
            for (int i = 0; i < 4; ++i)
            {
                float cx = dhIoX(i);
                plate(vg, cx, DH_IO_TOP, DH_IO_W, DH_IO_H, i >= 2);
                drawText(vg, cx, DH_IO_TOP + DH_IO_LABEL, DH_IO_NAMES[i], 7.f, colDim(), ALIGN_C, 0.5f);
            }

            Widget::draw(args);
        }
    };

} // namespace

// ============================================================
// Module widget
// ============================================================
struct DarkHallWidget : ModuleWidget
{
    DarkHallWidget(DarkHall *module)
    {
        setModule(module);
        box.size = Vec(DH_PANEL_W, DH_PANEL_H);

        addChild(new DhPanelBackground());

        addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, box.size.y - RACK_GRID_WIDTH)));
        addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, box.size.y - RACK_GRID_WIDTH)));

        // Multi-panel analyser + readouts.
        agmm::viz::ReverbDisplay *disp = new agmm::viz::ReverbDisplay(
            module ? &module->viz : nullptr, NUM_COMBS, "COMBS", Vec(DH_DISP_X, DH_DISP_Y));
        disp->readout = [module](int i, char *buf, size_t n)
        {
            float mx = module ? module->params[DarkHall::MIX_PARAM].getValue() : 0.4f;
            float sz = module ? module->params[DarkHall::SIZE_PARAM].getValue() : 0.7f;
            float wd = module ? module->params[DarkHall::WIDTH_PARAM].getValue() : 1.4f;
            float rt = module ? module->viz.rt60 : 2.2f;
            switch (i)
            {
            case 0:
                snprintf(buf, n, "MIX %3.0f%%", mx * 100.f);
                break;
            case 1:
                snprintf(buf, n, "SIZE %3.0f%%", sz * 100.f);
                break;
            case 2:
                snprintf(buf, n, "WID %3.0f%%", wd * 100.f);
                break;
            default:
                if (rt >= 60.f)
                    snprintf(buf, n, "RT60 >60s");
                else
                    snprintf(buf, n, "RT60 %.1fs", rt);
                break;
            }
        };
        addChild(disp);

        // 6 knobs (3 x 2), centred under their labels
        for (int i = 0; i < 6; ++i)
        {
            float cx = dhColX(i % 3);
            float top = DH_ROW_TOP[i / 3];
            addParam(createParamCentered<RoundBlackKnob>(
                Vec(cx, top + DH_CELL_KNOB), module, DH_CELLS[i].param));
        }

        // I/O: L IN, R IN | L OUT, R OUT
        const float jy = DH_IO_TOP + DH_IO_JACK;
        addInput(createInputCentered<DarkPJ301MPort>(Vec(dhIoX(0), jy), module, DarkHall::IN_L));
        addInput(createInputCentered<DarkPJ301MPort>(Vec(dhIoX(1), jy), module, DarkHall::IN_R));
        addOutput(createOutputCentered<DarkPJ301MPort>(Vec(dhIoX(2), jy), module, DarkHall::OUT_L));
        addOutput(createOutputCentered<DarkPJ301MPort>(Vec(dhIoX(3), jy), module, DarkHall::OUT_R));
        agmm::addKnobArcs(this, 6.f);
    }

    void appendContextMenu(Menu *menu) override
    {
        agmm::addYouTubeLink(menu); // adds "Visit my youtube channel!"
        agmm::addGitLink(menu);     // adds "Visit my git repo!"
    }
};

Model *modelDarkHall = createModel<DarkHall, DarkHallWidget>("DarkHall");