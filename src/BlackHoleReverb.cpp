#include "YouTubeLoad.hpp"
#include "GitLoad.hpp"
#include "plugin.hpp"
#include "AgmmViz.hpp"
#include "BlackHoleDisplay.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <memory>
#include "Knob_arcs.hpp"

// ============================================================
// Black Hole Reverb
// ============================================================
//
// -----------------------------------------------------------------------------
// OVERVIEW
// -----------------------------------------------------------------------------
// Black Hole is a 16 HP stereo reverb built from six parallel modulated delay
// lines per channel (an "FDN-lite" structure) with damping, a stereo
// pre-delay, feedback, a wet low-cut and a dry/wet mix. All eight main knobs
// have a CV input. Pre-delay, spread, width and low cut have bipolar
// attenuverters; mix, feedback, darkness and modulation have attenuators.
//
// Stereo widening:
//   - true stereo pre-delay (L and R are no longer summed to mono),
//   - SPREAD offsets the right delay lines from the left ones,
//   - the right LFOs run in quadrature with the left,
//   - WIDTH scales the side (L-R) component of the wet signal.
//
// Visualisation (see BlackHoleDisplay.hpp): one view at a time, click the
// screen to cycle waveform, 5 s decay history with RT60 slope, L/R meters,
// 16-band spectrum, goniometer with correlation, delay-line activity.
//
// File structure:
//   1. Constants.
//   2. BlackHoleReverb module (DSP, params, JSON persistence for CV range and view).
//   3. Layout constants (16 HP = 240 x 380 px).
//   4. Panel background widget.
//   5. BlackHoleReverbWidget (places widgets, builds the CV-range menu).
//   6. Model registration.
// -----------------------------------------------------------------------------
static const int NUM_DELAYS = 6;
static const int MAX_DELAY = 32768;      // per-line length (fits 192 kHz)
static const int PRE_DELAY_MAX = 48000;  // 250 ms at 192 kHz

// ============================================================
// Module
// ============================================================
struct BlackHoleReverb : Module
{
    float delayL[NUM_DELAYS][MAX_DELAY] = {};
    float delayR[NUM_DELAYS][MAX_DELAY] = {};

    int writeIndex = 0;

    float preDelayBufferL[PRE_DELAY_MAX] = {};
    float preDelayBufferR[PRE_DELAY_MAX] = {};
    int preWrite = 0;

    float modPhase[NUM_DELAYS] = {};
    float filterStoreL[NUM_DELAYS] = {};
    float filterStoreR[NUM_DELAYS] = {};

    // Wet low-cut filter state.
    float lcL = 0.f, lcR = 0.f;

    // Selectable CV interpretation: bipolar +/-5 V or unipolar 0..10 V.
    enum CVRange
    {
        BIPOLAR_M5_5,
        UNIPOLAR_0_10
    };
    CVRange cvRangeMode = BIPOLAR_M5_5;

    // Smoothed pre-delay and spread, so stepped CV does not click.
    // Negative means "not yet initialised".
    float preSmooth = -1.f;
    float spreadSmooth = -1.f;

    // ---- display state ----
    bh::HoleData viz;
    int view = bh::VIEW_WAVE;
    float rt60 = 1.f;
    int rtCounter = 0;

    enum ParamId
    {
        MIX_PARAM,
        FEEDBACK_PARAM,
        DAMP_PARAM,
        MOD_PARAM,
        MIX_ATTEN,
        FEEDBACK_ATTEN,
        DAMP_ATTEN,
        MOD_ATTEN,
        WIDTH_PARAM,
        SPREAD_PARAM,
        PREDELAY_PARAM,
        LOWCUT_PARAM,
        PREDELAY_ATTEN,
        SPREAD_ATTEN,
        WIDTH_ATTEN,
        LOWCUT_ATTEN,
        PARAMS_LEN
    };

    enum InputId
    {
        IN_L,
        IN_R,
        MIX_CV,
        FEEDBACK_CV,
        DAMP_CV,
        MOD_CV,
        PREDELAY_CV,
        SPREAD_CV,
        WIDTH_CV,
        LOWCUT_CV,
        INPUTS_LEN
    };

    enum OutputId
    {
        OUT_L,
        OUT_R,
        OUTPUTS_LEN
    };

    BlackHoleReverb()
    {
        config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN);

        configParam(MIX_PARAM, 0.f, 1.f, 0.5f, "Mix", "%", 0.f, 100.f);
        configParam(FEEDBACK_PARAM, 0.f, 0.98f, 0.50f, "Feedback", "%", 0.f, 100.f);
        configParam(DAMP_PARAM, 0.f, 1.f, 0.7f, "Darkness", "%", 0.f, 100.f);
        configParam(MOD_PARAM, 0.f, 1.f, 0.5f, "Modulation", "%", 0.f, 100.f);

        configParam(MIX_ATTEN, 0.f, 1.f, 0.f, "Mix CV amount", "%", 0.f, 100.f);
        configParam(FEEDBACK_ATTEN, 0.f, 1.f, 0.f, "Feedback CV amount", "%", 0.f, 100.f);
        configParam(DAMP_ATTEN, 0.f, 1.f, 0.f, "Darkness CV amount", "%", 0.f, 100.f);
        configParam(MOD_ATTEN, 0.f, 1.f, 0.f, "Modulation CV amount", "%", 0.f, 100.f);

        configParam(WIDTH_PARAM, 0.f, 2.f, 1.4f, "Stereo width", "%", 0.f, 100.f);
        configParam(SPREAD_PARAM, 0.f, 1.f, 0.6f, "L/R delay spread", "%", 0.f, 100.f);
        configParam(PREDELAY_PARAM, 0.f, 0.25f, 0.08f, "Pre-delay", " ms", 0.f, 1000.f);
        configParam(LOWCUT_PARAM, 0.f, 1.f, 0.f, "Wet low cut", " Hz", 25.f, 20.f);

        configParam(PREDELAY_ATTEN, -1.f, 1.f, 0.f, "Pre-delay CV amount", "%", 0.f, 100.f);
        configParam(SPREAD_ATTEN, -1.f, 1.f, 0.f, "Spread CV amount", "%", 0.f, 100.f);
        configParam(WIDTH_ATTEN, -1.f, 1.f, 0.f, "Width CV amount", "%", 0.f, 100.f);
        configParam(LOWCUT_ATTEN, -1.f, 1.f, 0.f, "Low cut CV amount", "%", 0.f, 100.f);

        configInput(IN_L, "Left (mono if R is unpatched)");
        configInput(IN_R, "Right");
        configInput(MIX_CV, "Mix CV");
        configInput(FEEDBACK_CV, "Feedback CV");
        configInput(DAMP_CV, "Darkness CV");
        configInput(MOD_CV, "Modulation CV");
        configInput(PREDELAY_CV, "Pre-delay CV");
        configInput(SPREAD_CV, "Spread CV");
        configInput(WIDTH_CV, "Width CV");
        configInput(LOWCUT_CV, "Low cut CV");

        configOutput(OUT_L, "Left");
        configOutput(OUT_R, "Right");

        configBypass(IN_L, OUT_L);
        configBypass(IN_R, OUT_R);
    }

    json_t *dataToJson() override
    {
        json_t *root = json_object();
        json_object_set_new(root, "cvRangeMode", json_integer(cvRangeMode));
        json_object_set_new(root, "view", json_integer(view));
        return root;
    }

    void dataFromJson(json_t *root) override
    {
        json_t *mode = json_object_get(root, "cvRangeMode");
        if (mode)
        {
            int m = (int)json_integer_value(mode);
            cvRangeMode = (m == UNIPOLAR_0_10) ? UNIPOLAR_0_10 : BIPOLAR_M5_5;
        }
        json_t *v = json_object_get(root, "view");
        if (v)
            view = clamp((int)json_integer_value(v), 0, bh::VIEWS_LEN - 1);
    }

    // Normalises a raw CV voltage to roughly -1..1 (bipolar) or 0..1 (unipolar).
    float scaleCV(float v) const
    {
        if (cvRangeMode == UNIPOLAR_0_10)
            return v / 10.f;
        return clamp(v / 5.f, -1.f, 1.f);
    }

    void process(const ProcessArgs &args) override
    {
        if (args.sampleTime <= 0.0f)
            return;

        const float sr = args.sampleRate;
        const float dt = args.sampleTime;
        const float srScale = sr / 44100.f;

        auto safe = [](float x) -> float
        {
            return std::isnormal(x) ? x : 0.0f;
        };

        // R is normalled to L so a mono source still feeds both tanks.
        float inL = safe(inputs[IN_L].getVoltage());
        float inR = inputs[IN_R].isConnected() ? safe(inputs[IN_R].getVoltage()) : inL;

        float mixKnob = params[MIX_PARAM].getValue();
        float fbKnob = params[FEEDBACK_PARAM].getValue();
        float dampKnob = params[DAMP_PARAM].getValue();
        float modKnob = params[MOD_PARAM].getValue();

        float mixCV = safe(scaleCV(inputs[MIX_CV].getVoltage()));
        float fbCV = safe(scaleCV(inputs[FEEDBACK_CV].getVoltage()));
        float dampCV = safe(scaleCV(inputs[DAMP_CV].getVoltage()));
        float modCV = safe(scaleCV(inputs[MOD_CV].getVoltage()));

        float mixAtten = params[MIX_ATTEN].getValue();
        float fbAtten = params[FEEDBACK_ATTEN].getValue();
        float dampAtten = params[DAMP_ATTEN].getValue();
        float modAtten = params[MOD_ATTEN].getValue();

        float mix = clamp(mixKnob + mixCV * mixAtten, 0.f, 1.f);
        float feedback = clamp(fbKnob + fbCV * fbAtten, 0.f, 0.98f);
        float damp = clamp(dampKnob + dampCV * dampAtten, 0.f, 1.f);
        float modAmount = clamp(modKnob + modCV * modAtten, 0.f, 1.f);

        // Knob + CV * attenuverter. At 100% a full-scale CV sweeps the
        // whole range of the knob.
        auto modulated = [&](int param, int atten, int cv, float range) -> float
        {
            float c = safe(scaleCV(inputs[cv].getVoltage()));
            return clamp(params[param].getValue() + c * params[atten].getValue() * range, 0.f, range);
        };
        float preTarget = modulated(PREDELAY_PARAM, PREDELAY_ATTEN, PREDELAY_CV, 0.25f);
        float spreadTarget = modulated(SPREAD_PARAM, SPREAD_ATTEN, SPREAD_CV, 1.f);
        float widthAmt = modulated(WIDTH_PARAM, WIDTH_ATTEN, WIDTH_CV, 2.f);
        float lowCut = modulated(LOWCUT_PARAM, LOWCUT_ATTEN, LOWCUT_CV, 1.f);

        if (preSmooth < 0.f)
        {
            preSmooth = preTarget;
            spreadSmooth = spreadTarget;
        }
        const float slew = std::min(1.f, dt / 0.05f); // about 50 ms
        preSmooth += (preTarget - preSmooth) * slew;
        spreadSmooth += (spreadTarget - spreadSmooth) * slew;
        float preTime = preSmooth;
        float spread = spreadSmooth;

        // ---- true-stereo pre-delay ----
        float preSamples = clamp(preTime * sr, 0.f, (float)PRE_DELAY_MAX - 2.f);
        preDelayBufferL[preWrite] = inL;
        preDelayBufferR[preWrite] = inR;
        float revInL = agmm::viz::readFrac(preDelayBufferL, preWrite, preSamples, PRE_DELAY_MAX);
        float revInR = agmm::viz::readFrac(preDelayBufferR, preWrite, preSamples, PRE_DELAY_MAX);
        preWrite = (preWrite + 1) % PRE_DELAY_MAX;

        float dampSq = damp * damp;

        static const int baseDelays[NUM_DELAYS] = {
            2741, 3347, 3823, 4421, 5101, 5897};
        // Extra samples (at SPREAD = 100%) on the right-hand lines.
        static const int spreadOff[NUM_DELAYS] = {
            97, 150, 203, 256, 309, 362};

        const float crossAmt = 0.3f; // L/R coupling, gain-normalised
        const float lineDecay = 1.f - 6.f * dt;
        const float maxDly = (float)MAX_DELAY - 4.f;

        float wetL = 0.f, wetR = 0.f;

        // Six modulated delay lines per channel with damping in the feedback
        // path. Cross-coupling uses the damped signals and is gain-normalised
        // (own*(1-x) + other*x), so the loop gain never exceeds `feedback`.
        for (int i = 0; i < NUM_DELAYS; i++)
        {
            modPhase[i] += dt * (0.08f + 0.04f * i);
            if (modPhase[i] > 1.f)
                modPhase[i] -= 1.f;

            float modL = std::sin(2.f * (float)M_PI * modPhase[i]);
            float modR = std::sin(2.f * (float)M_PI * (modPhase[i] + 0.25f + 0.11f * i));

            float baseD = (float)baseDelays[i];
            float dlyL = clamp((baseD + modL * 240.f * modAmount) * srScale, 4.f, maxDly);
            float dlyR = clamp((baseD + spread * (float)spreadOff[i] + modR * 240.f * modAmount) * srScale,
                               4.f, maxDly);

            float dl = agmm::viz::readFrac(delayL[i], writeIndex, dlyL, MAX_DELAY);
            float dr = agmm::viz::readFrac(delayR[i], writeIndex, dlyR, MAX_DELAY);

            filterStoreL[i] = dl * (1.f - dampSq) + filterStoreL[i] * dampSq;
            filterStoreR[i] = dr * (1.f - dampSq) + filterStoreR[i] * dampSq;

            float fbL = filterStoreL[i] * (1.f - crossAmt) + filterStoreR[i] * crossAmt;
            float fbR = filterStoreR[i] * (1.f - crossAmt) + filterStoreL[i] * crossAmt;

            delayL[i][writeIndex] = clamp(revInL + fbL * feedback, -40.f, 40.f);
            delayR[i][writeIndex] = clamp(revInR + fbR * feedback, -40.f, 40.f);

            wetL += dl;
            wetR += dr;

            viz.trackLine(i, 0.5f * (std::fabs(dl) + std::fabs(dr)), lineDecay);
        }

        writeIndex++;
        if (writeIndex >= MAX_DELAY)
            writeIndex = 0;

        wetL /= NUM_DELAYS;
        wetR /= NUM_DELAYS;

        const float wetBoost = 1.4f;
        wetL *= wetBoost;
        wetR *= wetBoost;

        // Wet low-cut (one-pole high-pass: x - lowpass(x)); 20 Hz..500 Hz.
        float fc = 20.f * std::pow(25.f, lowCut);
        float a = 1.f - std::exp(-2.f * (float)M_PI * fc * dt);
        lcL += a * (wetL - lcL);
        lcR += a * (wetR - lcR);
        wetL -= lcL;
        wetR -= lcR;

        // Mid/side width on the wet signal.
        float mid = 0.5f * (wetL + wetR);
        float side = 0.5f * (wetL - wetR) * widthAmt;
        wetL = mid + side;
        wetR = mid - side;

        float outL = (1.f - mix) * inL + mix * wetL;
        float outR = (1.f - mix) * inR + mix * wetR;

        // Soft clip to +/-10 V.
        const float clipLevel = 10.f;
        outL = clipLevel * std::tanh(outL / clipLevel);
        outR = clipLevel * std::tanh(outR / clipLevel);

        outL = safe(outL);
        outR = safe(outR);
        outputs[OUT_L].setVoltage(outL);
        outputs[OUT_R].setVoltage(outR);

        // ---- display data ----
        viz.process(outL, outR, sr, dt);

        if ((++rtCounter & 127) == 0)
        {
            // Mean line time = 4221.7 samples at 44.1 kHz.
            float loopSec = 4221.7f / 44100.f;
            rt60 = agmm::viz::rt60FromLoop(loopSec, feedback);
        }
    }
};

// ============================================================
// Layout (16 HP = 240 x 380 px)
//
//   y   0-15   screws
//   y  15      title
//   y  28-113  display (click to cycle views)
//   y 122      readouts (MIX, FB, WIDTH, RT60)
//   y 137      section: REVERB
//   y 143-219  row 1: MIX FEEDBACK DARKNESS MOD     (label / knob / CV + ATT)
//   y 223-299  row 2: PREDELAY SPREAD WIDTH LOW CUT (label / knob / CV + ATT)
//   y 308      section: I / O
//   y 314-356  4 jack cells (2 inputs left, 2 outputs right)
//   y 372      maker tag
// ============================================================
static const float BH_PANEL_W = RACK_GRID_WIDTH * 16; // 240
static const float BH_PANEL_H = RACK_GRID_HEIGHT;     // 380

static const float BH_DISP_X = 14.f;
static const float BH_DISP_Y = 28.f;

static const float BH_SEC1_Y = 137.f;
static const float BH_CELL_W = 54.f;
static float bhColX(int c) { return 33.f + 58.f * c; }

static const float BH_ROW1_TOP = 143.f, BH_ROW2_TOP = 223.f, BH_CELL_H = 76.f;
static const float BH_CELL_LABEL = 9.f; // offsets from the plate top
static const float BH_CELL_KNOB = 29.f;
static const float BH_CELL_JACK = 54.f;
static const float BH_CELL_SUBLBL = 71.f;
static const float BH_SUB_DX = 14.f; // CV jack left, attenuator right

static const float BH_SEC2_Y = 308.f;
static const float BH_IO_TOP = 314.f, BH_IO_H = 42.f, BH_IO_W = 46.f;
static const float BH_IO_LABEL = 9.f, BH_IO_JACK = 28.f;
// Horizontal centre of I/O jack i (0..3): 2 inputs then 2 outputs.
static float bhIoX(int i) { return 33.f + 58.f * i; }

namespace
{
    using namespace agmm::viz;

    // Control cell: label plus knob, CV attenuator and CV input.
    // The first four are row 1, the last four are row 2.
    struct BhCellDef
    {
        const char *name;
        int param, attn, cv;
    };
    const BhCellDef BH_CELLS[8] = {
        {"MIX", BlackHoleReverb::MIX_PARAM, BlackHoleReverb::MIX_ATTEN, BlackHoleReverb::MIX_CV},
        {"FEEDBACK", BlackHoleReverb::FEEDBACK_PARAM, BlackHoleReverb::FEEDBACK_ATTEN, BlackHoleReverb::FEEDBACK_CV},
        {"DARKNESS", BlackHoleReverb::DAMP_PARAM, BlackHoleReverb::DAMP_ATTEN, BlackHoleReverb::DAMP_CV},
        {"MOD", BlackHoleReverb::MOD_PARAM, BlackHoleReverb::MOD_ATTEN, BlackHoleReverb::MOD_CV},
        {"PREDELAY", BlackHoleReverb::PREDELAY_PARAM, BlackHoleReverb::PREDELAY_ATTEN, BlackHoleReverb::PREDELAY_CV},
        {"SPREAD", BlackHoleReverb::SPREAD_PARAM, BlackHoleReverb::SPREAD_ATTEN, BlackHoleReverb::SPREAD_CV},
        {"WIDTH", BlackHoleReverb::WIDTH_PARAM, BlackHoleReverb::WIDTH_ATTEN, BlackHoleReverb::WIDTH_CV},
        {"LOW CUT", BlackHoleReverb::LOWCUT_PARAM, BlackHoleReverb::LOWCUT_ATTEN, BlackHoleReverb::LOWCUT_CV},
    };
    static float bhRowTop(int i) { return i < 4 ? BH_ROW1_TOP : BH_ROW2_TOP; }
    const char *BH_IO_NAMES[4] = {"L IN", "R IN", "L OUT", "R OUT"};

    // Static artwork: background, section headers, control plates, labels.
    struct BhPanelBackground : TransparentWidget
    {
        BhPanelBackground() { box.size = Vec(BH_PANEL_W, BH_PANEL_H); }

        void draw(const DrawArgs &args) override
        {
            NVGcontext *vg = args.vg;

            panelBase(vg, BH_PANEL_W, BH_PANEL_H, "BLACK HOLE");

            sectionHeader(vg, BH_PANEL_W, BH_SEC1_Y, "REVERB");

            for (int i = 0; i < 8; ++i)
            {
                float cx = bhColX(i % 4);
                float top = bhRowTop(i);
                plate(vg, cx, top, BH_CELL_W, BH_CELL_H);
                drawText(vg, cx, top + BH_CELL_LABEL, BH_CELLS[i].name, 8.f, colDim(), ALIGN_C, 0.5f);
                drawText(vg, cx - BH_SUB_DX, top + BH_CELL_SUBLBL, "CV", 7.f, colDim(), ALIGN_C, 0.5f);
                drawText(vg, cx + BH_SUB_DX, top + BH_CELL_SUBLBL, "ATT", 7.f, colDim(), ALIGN_C, 0.5f);
            }

            sectionHeader(vg, BH_PANEL_W, BH_SEC2_Y, "I / O");
            for (int i = 0; i < 4; ++i)
            {
                float cx = bhIoX(i);
                plate(vg, cx, BH_IO_TOP, BH_IO_W, BH_IO_H, i >= 2);
                drawText(vg, cx, BH_IO_TOP + BH_IO_LABEL, BH_IO_NAMES[i], 7.f, colDim(), ALIGN_C, 0.5f);
            }

            Widget::draw(args);
        }
    };

} // namespace

// ============================================================
// Module widget
// ============================================================
struct BlackHoleReverbWidget : ModuleWidget
{
    BlackHoleReverbWidget(BlackHoleReverb *module)
    {
        setModule(module);
        box.size = Vec(BH_PANEL_W, BH_PANEL_H);

        addChild(new BhPanelBackground());

        addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, box.size.y - RACK_GRID_WIDTH)));
        addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, box.size.y - RACK_GRID_WIDTH)));

        // Click-to-cycle analyser + readouts.
        bh::HoleDisplay *disp = new bh::HoleDisplay();
        disp->box.pos = Vec(BH_DISP_X, BH_DISP_Y);
        if (module)
        {
            disp->data = &module->viz;
            disp->view = &module->view;
            disp->rt60 = &module->rt60;
        }
        disp->readout = [module](int i, char *buf, size_t n)
        {
            float mx = module ? module->params[BlackHoleReverb::MIX_PARAM].getValue() : 0.5f;
            float fb = module ? module->params[BlackHoleReverb::FEEDBACK_PARAM].getValue() : 0.5f;
            float wd = module ? module->params[BlackHoleReverb::WIDTH_PARAM].getValue() : 1.4f;
            float rt = module ? module->rt60 : 1.0f;
            switch (i)
            {
            case 0:
                snprintf(buf, n, "MIX %3.0f%%", mx * 100.f);
                break;
            case 1:
                snprintf(buf, n, "FB %3.0f%%", fb * 100.f);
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

        // Knob, then CV jack (left) + attenuator (right) below it
        for (int i = 0; i < 8; ++i)
        {
            float cx = bhColX(i % 4);
            float top = bhRowTop(i);
            const BhCellDef &c = BH_CELLS[i];
            addParam(createParamCentered<RoundSmallBlackKnob>(
                Vec(cx, top + BH_CELL_KNOB), module, c.param));
            addInput(createInputCentered<DarkPJ301MPort>(
                Vec(cx - BH_SUB_DX, top + BH_CELL_JACK), module, c.cv));
            addParam(createParamCentered<Trimpot>(
                Vec(cx + BH_SUB_DX, top + BH_CELL_JACK), module, c.attn));
        }

        // I/O: L IN, R IN | L OUT, R OUT
        const float jy = BH_IO_TOP + BH_IO_JACK;
        addInput(createInputCentered<DarkPJ301MPort>(Vec(bhIoX(0), jy), module, BlackHoleReverb::IN_L));
        addInput(createInputCentered<DarkPJ301MPort>(Vec(bhIoX(1), jy), module, BlackHoleReverb::IN_R));
        addOutput(createOutputCentered<DarkPJ301MPort>(Vec(bhIoX(2), jy), module, BlackHoleReverb::OUT_L));
        addOutput(createOutputCentered<DarkPJ301MPort>(Vec(bhIoX(3), jy), module, BlackHoleReverb::OUT_R));
        agmm::addKnobArcs(this, 6.f);
    }

    // Adds the right-click "CV Range" submenu with two mutually exclusive,
    // checkmarked options that set the module's CV interpretation.
    void appendContextMenu(Menu *menu) override
    {
        agmm::addYouTubeLink(menu); // adds "Visit my youtube channel!"
        agmm::addGitLink(menu);     // adds "Visit my git repo!"
        BlackHoleReverb *module = dynamic_cast<BlackHoleReverb *>(this->module);
        if (!module)
            return;

        menu->addChild(new MenuSeparator);
        menu->addChild(createMenuLabel("CV Range"));

        struct CVRangeItem : MenuItem
        {
            BlackHoleReverb *module;
            BlackHoleReverb::CVRange range;
            void onAction(const ActionEvent &e) override
            {
                module->cvRangeMode = range;
            }
            void step() override
            {
                rightText = CHECKMARK(module->cvRangeMode == range);
                MenuItem::step();
            }
        };

        CVRangeItem *bipolarItem = createMenuItem<CVRangeItem>("-5V to +5V (bipolar)");
        bipolarItem->module = module;
        bipolarItem->range = BlackHoleReverb::BIPOLAR_M5_5;
        menu->addChild(bipolarItem);

        CVRangeItem *unipolarItem = createMenuItem<CVRangeItem>("0V to +10V (unipolar)");
        unipolarItem->module = module;
        unipolarItem->range = BlackHoleReverb::UNIPOLAR_0_10;
        menu->addChild(unipolarItem);
    }
};

// ============================================================
// Module registration
// ============================================================
Model *modelBlackHoleReverb = createModel<BlackHoleReverb, BlackHoleReverbWidget>("BlackHoleReverb");