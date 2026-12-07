#include "YouTubeLoad.hpp"
#include "GitLoad.hpp"
#include "plugin.hpp"
#include "agmm_ui.hpp"
#include <cmath>
#include <cstdio>
#include <algorithm>

// ============================================================
// Octava - polyphonic octave shifter (8 HP)
// ============================================================
//
// -----------------------------------------------------------------------------
// OVERVIEW
// -----------------------------------------------------------------------------
// Octava adds or subtracts whole octaves (or any fraction of one, when
// quantize is off) to a polyphonic 1 V/oct pitch signal.
//
// Inputs:
//   V/OCT  polyphonic 1 V/oct pitch input
//   CV     polyphonic octave-shift CV: 1 V = 1 octave
// Knob:
//   OCTAVE -4 .. +4 octaves. The knob and the CV add together and the sum is
//   clamped to +-4 octaves. The knob is DRAWN at (knob + CV of channel 1), so
//   it rotates by itself when a CV shifts the pitch. The stored parameter is
//   never changed by the CV, so patches keep the user's own knob setting.
// Output:
//   OUT    polyphonic 1 V/oct pitch: input + shift, per channel.
//
// Channel count = max(V/OCT channels, CV channels, 1). A mono input is
// broadcast to every channel.
//
// Context menu: "Quantize shift to whole octaves" (default on) rounds the
// knob and the CV to whole octaves; when off the shift is continuous.
//
// File structure:
//   1. Layout constants.
//   2. Octava module: parameters, shift maths, process(), JSON.
//   3. Anonymous-namespace UI: OCPanel (static art), OCDisplay (readout and
//      octave ladder) and OctKnob (knob that shows knob + CV).
//   4. OctavaWidget and model registration.
// -----------------------------------------------------------------------------

// ------------------------------------------------------------
// Layout (8 HP = 120 x 380)
// ------------------------------------------------------------
static const float OC_W = RACK_GRID_WIDTH * 8; // 120
static const float OC_H = RACK_GRID_HEIGHT;    // 380

// Display (bezel is drawn 4 px around it)
static const float OC_DX = 12.f, OC_DY = 36.f, OC_DW = 96.f, OC_DH = 128.f;

// Knob plate
static const float OC_KNOB_CX = 60.f;
static const float OC_KNOB_TOP = 176.f, OC_KNOB_W = 96.f, OC_KNOB_H = 74.f;
static const float OC_KNOB_CY = OC_KNOB_TOP + 46.f;
static const float OC_TICK_R0 = 23.f, OC_TICK_R1 = 27.f;
static const float OC_ANGLE = 0.75f * (float)M_PI; // knob sweep: +-135 degrees

// I/O row
static const float OC_IO_HDR_Y = 258.f;
static const float OC_IO_TOP = 266.f, OC_IO_W = 34.f, OC_IO_H = 52.f;
static const float OC_IO_X[3] = {24.f, 60.f, 96.f};
static const float OC_IO_Y = OC_IO_TOP + 31.f; // jack centre (label above)

static const float OC_RANGE = 4.f; // +-4 octaves

// Angle (radians, 0 = straight up, clockwise) of tick i (0..8).
static float ocTickAngle(int i)
{
    return -OC_ANGLE + (2.f * OC_ANGLE) * (float)i / 8.f;
}

// ----------------------------------------------------------------------------
// Module
// ----------------------------------------------------------------------------
struct Octava : Module
{
    enum ParamId
    {
        OCT_PARAM,
        PARAMS_LEN
    };
    enum InputId
    {
        PITCH_INPUT,
        CV_INPUT,
        INPUTS_LEN
    };
    enum OutputId
    {
        PITCH_OUTPUT,
        OUTPUTS_LEN
    };
    enum LightId
    {
        LIGHTS_LEN
    };

    bool quantize = true;

    // ---- display data (torn reads are only cosmetic) ----
    float dispCv = 0.f;    // raw CV of channel 1
    float dispShift = 0.f; // total shift of channel 1
    float dispIn = 0.f, dispOut = 0.f;
    int dispCh = 1;
    bool dispCvConnected = false;

    // Constructor: configures the snapped octave knob, the two inputs, the
    // output and the bypass route.
    Octava()
    {
        config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN, LIGHTS_LEN);

        configParam(OCT_PARAM, -OC_RANGE, OC_RANGE, 0.f, "Octave shift", " oct");
        paramQuantities[OCT_PARAM]->snapEnabled = true;

        configInput(PITCH_INPUT, "Pitch (1 V/oct, polyphonic)");
        configInput(CV_INPUT, "Octave shift CV (1 V = 1 octave, polyphonic)");
        configOutput(PITCH_OUTPUT, "Pitch (1 V/oct, polyphonic)");

        configBypass(PITCH_INPUT, PITCH_OUTPUT);
    }

    // Turns whole-octave quantizing on or off; the knob only snaps while on.
    void setQuantize(bool q)
    {
        quantize = q;
        paramQuantities[OCT_PARAM]->snapEnabled = q;
    }

    // Total shift in octaves for a knob value and a CV value: rounded to whole
    // octaves when quantizing, then clamped to +-4.
    float shiftFor(float knob, float cv) const
    {
        float s = quantize ? (std::round(knob) + std::round(cv)) : (knob + cv);
        return rack::math::clamp(s, -OC_RANGE, OC_RANGE);
    }

    // Main callback: for every channel adds the clamped shift to the pitch.
    void process(const ProcessArgs &args) override
    {
        const float knob = params[OCT_PARAM].getValue();
        const int chP = inputs[PITCH_INPUT].getChannels();
        const int chC = inputs[CV_INPUT].getChannels();
        const int ch = std::max(1, std::max(chP, chC));

        outputs[PITCH_OUTPUT].setChannels(ch);

        for (int c = 0; c < ch; ++c)
        {
            float in = inputs[PITCH_INPUT].getPolyVoltage(c);
            float cv = inputs[CV_INPUT].getPolyVoltage(c);
            float out = in + shiftFor(knob, cv);
            outputs[PITCH_OUTPUT].setVoltage(out, c);

            if (c == 0)
            {
                dispCv = cv;
                dispIn = in;
                dispOut = out;
                dispShift = shiftFor(knob, cv);
            }
        }
        dispCh = ch;
        dispCvConnected = inputs[CV_INPUT].isConnected();
    }

    // Saves the quantize option.
    json_t *dataToJson() override
    {
        json_t *root = json_object();
        json_object_set_new(root, "quantize", json_boolean(quantize));
        return root;
    }

    // Restores the quantize option (defaults to on).
    void dataFromJson(json_t *root) override
    {
        json_t *q = json_object_get(root, "quantize");
        setQuantize(q ? json_is_true(q) : true);
    }
};

// ----------------------------------------------------------------------------
// UI (anonymous namespace: names cannot clash with other module files)
// ----------------------------------------------------------------------------
namespace
{
    namespace ag = agmm;

    // Colour of a shift value: cyan up, violet down, warm at zero.
    NVGcolor ocShiftColor(float s)
    {
        if (s > 0.001f)
            return ag::accent();
        if (s < -0.001f)
            return ag::violet();
        return ag::warm();
    }

    // ------------------------------------------------------------
    // Panel background
    // ------------------------------------------------------------
    struct OCPanel : TransparentWidget
    {
        OCPanel() { box.size = Vec(OC_W, OC_H); }

        // Draws all static art: base panel, display bezel, the knob plate with
        // its dim tick marks, and the I/O row (inputs plain, output tinted).
        void draw(const DrawArgs &args) override
        {
            NVGcontext *vg = args.vg;
            ag::panelBase(vg, OC_W, OC_H, "OCTAVA");
            ag::bezel(vg, OC_DX, OC_DY, OC_DW, OC_DH);

            // ---- knob plate with 9 tick marks ----
            ag::cell(vg, OC_KNOB_CX, OC_KNOB_TOP, OC_KNOB_W, OC_KNOB_H, "OCTAVE");
            for (int i = 0; i < 9; ++i)
            {
                float a = ocTickAngle(i);
                float s = std::sin(a), c = std::cos(a);
                float r1 = (i == 4) ? OC_TICK_R1 + 2.f : OC_TICK_R1;
                nvgBeginPath(vg);
                nvgMoveTo(vg, OC_KNOB_CX + OC_TICK_R0 * s, OC_KNOB_CY - OC_TICK_R0 * c);
                nvgLineTo(vg, OC_KNOB_CX + r1 * s, OC_KNOB_CY - r1 * c);
                nvgStrokeColor(vg, i == 4 ? ag::withA(ag::warm(), 0.6f) : nvgRGBA(255, 255, 255, 50));
                nvgStrokeWidth(vg, 1.f);
                nvgStroke(vg);
            }

            // ---- I/O row ----
            ag::sectionHeader(vg, OC_W, OC_IO_HDR_Y, "I / O", 12.f);
            ag::cell(vg, OC_IO_X[0], OC_IO_TOP, OC_IO_W, OC_IO_H, "V/OCT", false, 7.f);
            ag::cell(vg, OC_IO_X[1], OC_IO_TOP, OC_IO_W, OC_IO_H, "CV", false, 7.f);
            ag::cell(vg, OC_IO_X[2], OC_IO_TOP, OC_IO_W, OC_IO_H, "OUT", true, 7.f);

            Widget::draw(args);
        }
    };

    // ------------------------------------------------------------
    // Display: shift readout, chips, octave ladder, in/out voltages
    // ------------------------------------------------------------
    struct OCDisplay : TransparentWidget
    {
        Octava *module = nullptr;

        OCDisplay(Octava *m) : module(m)
        {
            box.pos = Vec(OC_DX, OC_DY);
            box.size = Vec(OC_DW, OC_DH);
        }

        // Static layer: flat screen background.
        void draw(const DrawArgs &args) override
        {
            ag::screen(args.vg, 0.f, 0.f, OC_DW, OC_DH);
            Widget::draw(args);
        }

        // Layer-1 overlay: header, big shift value, chips, the 9-step ladder
        // with a fine position marker, and the IN / OUT voltage readouts.
        // Uses demo values in the module browser.
        void drawLayer(const DrawArgs &args, int layer) override
        {
            if (layer != 1)
            {
                Widget::drawLayer(args, layer);
                return;
            }
            NVGcontext *vg = args.vg;
            const float W = OC_DW;

            float shift = 2.f, vin = 0.25f, vout = 2.25f;
            int ch = 4;
            bool quant = true, cvOn = true;
            if (module)
            {
                shift = module->dispShift;
                vin = module->dispIn;
                vout = module->dispOut;
                ch = module->dispCh;
                quant = module->quantize;
                cvOn = module->dispCvConnected;
            }
            char buf[48];

            // Row 1: labels
            ag::text(vg, 6.f, 9.f, "SHIFT", 7.f, ag::dim(), ag::ALIGN_L, 0.5f);
            ag::text(vg, W - 6.f, 9.f, "OCT", 7.f, ag::dim(), ag::ALIGN_R, 0.5f);

            // Row 2: big value
            if (quant)
                snprintf(buf, sizeof(buf), "%+d", (int)std::lround(shift));
            else
                snprintf(buf, sizeof(buf), "%+.2f", shift);
            if (std::fabs(shift) < 0.005f)
                snprintf(buf, sizeof(buf), "0");
            ag::text(vg, W / 2.f, 33.f, buf, 24.f,
                     ag::withA(ocShiftColor(shift), 0.95f), ag::ALIGN_C, 1.f);

            // Row 3: chips
            {
                char chTxt[8];
                snprintf(chTxt, sizeof(chTxt), "CH %d", ch);
                const char *t[3] = {chTxt, quant ? "QNT" : "CNT", "CV"};
                const bool on[3] = {ch > 1, quant, cvOn};
                const NVGcolor col[3] = {ag::violet(), ag::accent(), ag::warm()};
                float x = 6.f;
                for (int k = 0; k < 3; ++k)
                {
                    float w = ag::textWidth(vg, t[k], 7.f, 0.5f) + 8.f;
                    ag::chip(vg, x, 50.f, w, 12.f, t[k], on[k], col[k]);
                    x += w + 4.f;
                }
            }

            // Row 4: octave ladder (-4 .. +4), filled from the centre outwards
            {
                const float x0 = 7.5f, pitch = 9.f, cw = 8.f, ly = 72.f, lh = 16.f;
                int idx = (int)std::lround(shift) + 4;
                idx = std::min(std::max(idx, 0), 8);

                for (int i = 0; i < 9; ++i)
                {
                    float x = x0 + (float)i * pitch;
                    nvgBeginPath(vg);
                    nvgRect(vg, x, ly, cw, lh);
                    nvgFillColor(vg, nvgRGBA(255, 255, 255, i == 4 ? 26 : 14));
                    nvgFill(vg);

                    bool lit = (idx >= 4) ? (i >= 4 && i <= idx) : (i <= 4 && i >= idx);
                    if (lit && i != 4)
                    {
                        nvgBeginPath(vg);
                        nvgRect(vg, x, ly, cw, lh);
                        nvgFillColor(vg, ag::withA(i > 4 ? ag::accent() : ag::violet(), 0.75f));
                        nvgFill(vg);
                    }
                    if (i == 4)
                    {
                        nvgBeginPath(vg);
                        nvgRect(vg, x, ly + lh - 2.f, cw, 2.f);
                        nvgFillColor(vg, ag::withA(ag::warm(), 0.9f));
                        nvgFill(vg);
                    }
                }

                // fine position marker
                float mx = x0 + cw / 2.f + (shift + 4.f) * pitch;
                nvgBeginPath(vg);
                nvgMoveTo(vg, mx, ly - 4.f);
                nvgLineTo(vg, mx, ly + lh + 4.f);
                nvgStrokeColor(vg, ag::withA(ag::bright(), 0.95f));
                nvgStrokeWidth(vg, 1.5f);
                nvgStroke(vg);

                // scale labels
                ag::text(vg, x0 + cw / 2.f, 98.f, "-4", 7.f, ag::dim(), ag::ALIGN_C, 0.f);
                ag::text(vg, x0 + cw / 2.f + 4.f * pitch, 98.f, "0", 7.f, ag::dim(), ag::ALIGN_C, 0.f);
                ag::text(vg, x0 + cw / 2.f + 8.f * pitch, 98.f, "+4", 7.f, ag::dim(), ag::ALIGN_C, 0.f);
            }

            // Rows 5-6: channel 1 pitch in / out
            snprintf(buf, sizeof(buf), "IN  %+.2fV", vin);
            ag::text(vg, W / 2.f, 110.f, buf, 7.f, ag::dim(), ag::ALIGN_C, 0.f);
            snprintf(buf, sizeof(buf), "OUT %+.2fV", vout);
            ag::text(vg, W / 2.f, 121.f, buf, 7.f, nvgRGBA(0xff, 0xe6, 0x80, 230), ag::ALIGN_C, 0.f);

            Widget::drawLayer(args, layer);
        }
    };

    // ------------------------------------------------------------
    // Knob that displays knob + CV (rotates by itself when CV shifts pitch)
    // ------------------------------------------------------------
    struct OctKnob : RoundBigBlackKnob
    {
        Octava *oct = nullptr;
        float lastAngle = 1e9f;

        OctKnob()
        {
            minAngle = -OC_ANGLE;
            maxAngle = OC_ANGLE;
        }

        // Value shown by the knob: the stored parameter plus the CV shift.
        float shownValue()
        {
            ParamQuantity *pq = getParamQuantity();
            if (!pq || !oct)
                return 0.f;
            return oct->shiftFor(pq->getValue(), oct->dispCv);
        }

        // Re-applies the rotation every frame so it follows knob + CV.
        void step() override
        {
            RoundBigBlackKnob::step();
            if (!oct || !getParamQuantity() || !tw || !sw || !fb)
                return;

            float angle = rack::math::rescale(shownValue(), -OC_RANGE, OC_RANGE, minAngle, maxAngle);
            angle = std::fmod(angle, 2.f * (float)M_PI);

            tw->identity();
            math::Vec center = sw->box.size.div(2.f);
            tw->translate(center);
            tw->rotate(angle);
            tw->translate(center.neg());

            if (angle != lastAngle)
            {
                lastAngle = angle;
                fb->dirty = true;
            }
        }

        // Layer-1 overlay: lights the ticks from the centre to the shown value.
        void drawLayer(const DrawArgs &args, int layer) override
        {
            if (layer == 1 && oct)
            {
                NVGcontext *vg = args.vg;
                const float cx = box.size.x / 2.f, cy = box.size.y / 2.f;
                float v = shownValue();
                int idx = std::min(std::max((int)std::lround(v) + 4, 0), 8);

                for (int i = 0; i < 9; ++i)
                {
                    bool lit = (idx >= 4) ? (i >= 4 && i <= idx) : (i <= 4 && i >= idx);
                    if (!lit)
                        continue;
                    float a = ocTickAngle(i);
                    float s = std::sin(a), c = std::cos(a);
                    float r1 = (i == 4) ? OC_TICK_R1 + 2.f : OC_TICK_R1;
                    nvgBeginPath(vg);
                    nvgMoveTo(vg, cx + OC_TICK_R0 * s, cy - OC_TICK_R0 * c);
                    nvgLineTo(vg, cx + r1 * s, cy - r1 * c);
                    nvgStrokeColor(vg, ag::withA(i == 4 ? ag::warm() : (i > 4 ? ag::accent() : ag::violet()), 0.95f));
                    nvgStrokeWidth(vg, 1.6f);
                    nvgStroke(vg);
                }
            }
            RoundBigBlackKnob::drawLayer(args, layer);
        }
    };

} // namespace

// ----------------------------------------------------------------------------
// Module widget
// ----------------------------------------------------------------------------
struct OctavaWidget : ModuleWidget
{
    // Builds the widget tree: static panel, screws, display, the octave knob,
    // the two input jacks and the output jack.
    OctavaWidget(Octava *module)
    {
        setModule(module);
        box.size = Vec(OC_W, OC_H);

        addChild(new OCPanel());

        addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, box.size.y - RACK_GRID_WIDTH)));
        addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, box.size.y - RACK_GRID_WIDTH)));

        addChild(new OCDisplay(module));

        OctKnob *knob = createParamCentered<OctKnob>(Vec(OC_KNOB_CX, OC_KNOB_CY), module, Octava::OCT_PARAM);
        knob->oct = module;
        addParam(knob);

        addInput(createInputCentered<DarkPJ301MPort>(Vec(OC_IO_X[0], OC_IO_Y), module, Octava::PITCH_INPUT));
        addInput(createInputCentered<DarkPJ301MPort>(Vec(OC_IO_X[1], OC_IO_Y), module, Octava::CV_INPUT));
        addOutput(createOutputCentered<DarkPJ301MPort>(Vec(OC_IO_X[2], OC_IO_Y), module, Octava::PITCH_OUTPUT));
    }

    // Adds the right-click menu: git link and the quantize option.
    void appendContextMenu(ui::Menu *menu) override
    {
        agmm::addYouTubeLink(menu); // adds "Visit my youtube channel!"
        agmm::addGitLink(menu); // adds "Visit my git repo!"
        Octava *module = dynamic_cast<Octava *>(this->module);
        if (!module)
            return;

        menu->addChild(new ui::MenuSeparator);
        menu->addChild(createMenuItem("Quantize shift to whole octaves", CHECKMARK(module->quantize),
                                      [=]()
                                      { module->setQuantize(!module->quantize); }));
    }
};

Model *modelOctava = createModel<Octava, OctavaWidget>("Octava");