// DNB.cpp - AGMM DNB: Jungle / Drum & Bass percussion generator for VCV Rack 2.
#include "plugin.hpp"
#include "DnbEngine.hpp"
#include "DnbView.hpp"
#include "DnbEditor.hpp"
#include <atomic>
#include "YouTubeLoad.hpp"
#include "GitLoad.hpp"
#include "Knob_arcs.hpp"

struct DNB : Module, dnbedit::Host
{
    enum ParamId
    {
        ENUMS(PITCH_PARAM, dnb::LANES),
        ENUMS(LEVEL_PARAM, dnb::LANES),
        ENUMS(ON_PARAM, dnb::LANES),
        RUN_PARAM, RES_PARAM, TEMPO_PARAM, STUTTER_PARAM,
        STYLE_PARAM, DENSITY_PARAM, CHAOS_PARAM, SWING_PARAM,
        HUMAN_PARAM, DRIFT_PARAM, FREEZE_PARAM, MUTATE_PARAM,
        FILTER_PARAM, CRUSH_PARAM, COMP_PARAM, MASTER_PARAM,
        // new entries go below, so that saved patches keep their settings
        PREV_PARAM, NEXT_PARAM, RANDOM_PARAM,
        PARAMS_LEN
    };
    enum InputId
    {
        CLOCK_INPUT, RESET_INPUT, CHAOS_INPUT, STUTTER_INPUT, MUTATE_INPUT, FREEZE_INPUT,
        ENUMS(TRIG_INPUT, dnb::LANES),
        STYLE_INPUT,
        ENUMS(VOCT_INPUT, dnb::LANES),
        ENUMS(LIVE_INPUT, dnb::LANES),
        INPUTS_LEN
    };
    enum OutputId
    {
        CLOCK_OUTPUT, BAR_OUTPUT, LEFT_OUTPUT, RIGHT_OUTPUT,
        ENUMS(TRIG_OUTPUT, dnb::LANES),
        ENUMS(VOICE_OUTPUT, dnb::LANES),
        OUTPUTS_LEN
    };
    enum LightId
    {
        ENUMS(ON_LIGHT, dnb::LANES),
        RUN_LIGHT, STUTTER_LIGHT, FREEZE_LIGHT, MUTATE_LIGHT,
        PREV_LIGHT, NEXT_LIGHT, RANDOM_LIGHT,
        LIGHTS_LEN
    };

    dnb::Engine engine;
    dnb::Controls controls;
    dsp::BooleanTrigger mutateButton, prevButton, nextButton, randomButton;
    float buttonFlash[3] = {0.f, 0.f, 0.f};
    dsp::ClockDivider controlDivider;
    std::atomic<bool> resetRequest{false};
    std::atomic<bool> mutateRequest{false};
    bool removePatched = false;
    float mutateFlash = 0.f;

    // user-edited styles, and the audio thread's copy of the one that is playing
    dnb::StyleBank bank;
    dnb::Pattern livePattern;
    int liveStyle = -1;
    uint32_t liveRevision = 0;
    std::atomic<uint32_t> auditionRequest{0}; // one bit per voice
    std::atomic<int> heldBar{-1};             // style * 2 + bar, -1: not held

    DNB()
    {
        config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN, LIGHTS_LEN);
        for (int i = 0; i < dnb::LANES; i++)
        {
            const std::string name = dnb::laneName(i);
            configParam(PITCH_PARAM + i, -24.f, 24.f, 0.f, name + " pitch", " semitones");
            configParam(LEVEL_PARAM + i, 0.f, 1.f, 0.8f, name + " level", "%", 0.f, 100.f);
            configSwitch(ON_PARAM + i, 0.f, 1.f, 1.f, name + " sound", {"Muted", "On"});
            configInput(TRIG_INPUT + i, name + " trigger (replaces the pattern)");
            configOutput(TRIG_OUTPUT + i, name + " pattern trigger");
            configOutput(VOICE_OUTPUT + i, name + " audio");
            getParamQuantity(ON_PARAM + i)->randomizeEnabled = false;
            getParamQuantity(LEVEL_PARAM + i)->randomizeEnabled = false;
            configInput(VOCT_INPUT + i, name + " V/octave pitch");
            configInput(LIVE_INPUT + i, name + " LIVE pitch control (-5 to +5 V moves the knob)");
        }
        configSwitch(RUN_PARAM, 0.f, 1.f, 1.f, "Run", {"Stopped", "Running"});
        configSwitch(RES_PARAM, 0.f, 3.f, 2.f, "Clock input resolution",
                     {"1/4 note", "1/8 note", "1/16 note", "24 PPQN"});
        configParam(TEMPO_PARAM, 60.f, 220.f, 170.f, "Internal tempo", " BPM");
        getParamQuantity(TEMPO_PARAM)->snapEnabled = true;
        configButton(STUTTER_PARAM, "Stutter (hold)");
        std::vector<std::string> styleLabels;
        for (int i = 0; i < dnb::styleCount(); i++)
            styleLabels.push_back(string::f("%02d ", i + 1) + dnb::styleName(i));
        configSwitch(STYLE_PARAM, 0.f, dnb::styleCount() - 1.f, 0.f, "Style", styleLabels);
        configButton(PREV_PARAM, "Previous style");
        configButton(NEXT_PARAM, "Next style");
        configButton(RANDOM_PARAM, "Random style");
        configInput(STYLE_INPUT, "Style CV (0-10 V spans all styles, added to the knob)");
        configParam(DENSITY_PARAM, 0.f, 1.f, 0.5f, "Density (50% = pattern as written)", "%", 0.f, 100.f);
        configParam(CHAOS_PARAM, 0.f, 1.f, 0.25f, "Chaos (rearrange and retrigger)", "%", 0.f, 100.f);
        configParam(SWING_PARAM, 0.f, 1.f, 0.15f, "Swing", "%", 0.f, 100.f);
        configParam(HUMAN_PARAM, 0.f, 1.f, 0.15f, "Micro-timing and velocity variation", "%", 0.f, 100.f);
        configParam(DRIFT_PARAM, 0.f, 1.f, 0.1f, "Pitch variation per hit", "%", 0.f, 100.f);
        configSwitch(FREEZE_PARAM, 0.f, 1.f, 0.f, "Freeze bar", {"Evolving", "Frozen"});
        configButton(MUTATE_PARAM, "Mutate (new variation)");
        configParam(FILTER_PARAM, -1.f, 1.f, 0.f, "Filter (left: low-pass, right: high-pass)", "%", 0.f, 100.f);
        configParam(CRUSH_PARAM, 0.f, 1.f, 0.f, "Bit crush", "%", 0.f, 100.f);
        configParam(COMP_PARAM, 0.f, 1.f, 0.3f, "Parallel compression", "%", 0.f, 100.f);
        configParam(MASTER_PARAM, 0.f, 1.f, 0.8f, "Mix level", "%", 0.f, 100.f);
        getParamQuantity(RUN_PARAM)->randomizeEnabled = false;
        getParamQuantity(RES_PARAM)->randomizeEnabled = false;
        getParamQuantity(TEMPO_PARAM)->randomizeEnabled = false;
        getParamQuantity(MASTER_PARAM)->randomizeEnabled = false;
        getParamQuantity(FREEZE_PARAM)->randomizeEnabled = false;

        configInput(CLOCK_INPUT, "Clock");
        configInput(RESET_INPUT, "Reset");
        configInput(CHAOS_INPUT, "Chaos CV (0-10 V)");
        configInput(STUTTER_INPUT, "Stutter gate");
        configInput(MUTATE_INPUT, "Mutate trigger");
        configInput(FREEZE_INPUT, "Freeze gate");
        configOutput(CLOCK_OUTPUT, "1/16 clock");
        configOutput(BAR_OUTPUT, "Bar start");
        configOutput(LEFT_OUTPUT, "Mix left");
        configOutput(RIGHT_OUTPUT, "Mix right");

        controlDivider.setDivision(16);
        engine.seed = random::u32() | 1u;
    }

    void onSampleRateChange(const SampleRateChangeEvent &e) override
    {
        engine.setSampleRate(e.sampleRate);
    }

    void onReset(const ResetEvent &e) override
    {
        Module::onReset(e);
        removePatched = false;
        engine.seed = random::u32() | 1u;
        bank.clear(); // Initialize also restores the factory styles (undoable)
        resetRequest = true;
    }

    int styleKnob()
    {
        return (int)std::round(params[STYLE_PARAM].getValue());
    }

    // Wraps around at both ends of the style list.
    void selectStyle(int index)
    {
        const int n = dnb::styleCount();
        params[STYLE_PARAM].setValue((float)(((index % n) + n) % n));
    }

    // any style except the current one
    int randomIndex()
    {
        const int n = dnb::styleCount();
        return styleKnob() + 1 + (int)(random::u32() % (uint32_t)(n - 1));
    }

    // The style knob plus the style CV.
    int effectiveStyle()
    {
        const float cv = clamp(inputs[STYLE_INPUT].getVoltage() / 10.f, -1.f, 1.f);
        return clamp(styleKnob() + (int)std::round(cv * (dnb::styleCount() - 1)), 0, dnb::styleCount() - 1);
    }

    // UI thread: changes a knob or switch and records it for undo.
    void setParamUndoable(int paramId, float value, const std::string &name)
    {
        const float old = params[paramId].getValue();
        params[paramId].setValue(value);
        if (params[paramId].getValue() == old)
            return;
        history::ParamChange *h = new history::ParamChange;
        h->name = name;
        h->moduleId = id;
        h->paramId = paramId;
        h->oldValue = old;
        h->newValue = params[paramId].getValue();
        APP->history->push(h);
    }

    // dnbedit::Host
    dnb::StyleBank &styleBank() override { return bank; }
    const dnb::Engine &engineState() const override { return engine; }
    int playingStyle() override { return effectiveStyle(); }
    bool running() override { return params[RUN_PARAM].getValue() > 0.5f; }
    void chooseStyle(int index) override
    {
        const int n = dnb::styleCount();
        setParamUndoable(STYLE_PARAM, (float)(((index % n) + n) % n), "change DNB style");
    }
    void useTempo(int bpm) override { setParamUndoable(TEMPO_PARAM, (float)bpm, "change DNB tempo"); }
    bool voiceOn(int lane) override { return params[ON_PARAM + lane].getValue() > 0.5f; }
    void toggleVoice(int lane) override
    {
        setParamUndoable(ON_PARAM + lane, voiceOn(lane) ? 0.f : 1.f, "toggle DNB voice");
    }
    void audition(int lane) override { auditionRequest.fetch_or(1u << lane); }
    void holdBar(int style, int bar) override { heldBar = bar < 0 ? -1 : style * dnb::BARS + bar; }

    // Audio thread: hands the engine the user's version of the current style.
    void syncPattern()
    {
        const uint32_t revision = bank.revision();
        if (controls.style != liveStyle || revision != liveRevision)
        {
            bool isUserStyle = false;
            if (bank.tryFetch(controls.style, livePattern, isUserStyle))
            {
                liveStyle = controls.style;
                liveRevision = revision;
                controls.pattern = isUserStyle ? &livePattern : nullptr;
                controls.patternRevision = revision;
            }
            else if (controls.style != liveStyle)
            {
                controls.pattern = nullptr; // the editor is writing: try again next time
                liveStyle = -1;
            }
        }
        const int held = heldBar.load();
        controls.barLock = (held >= 0 && held / dnb::BARS == controls.style) ? held % dnb::BARS : -1;
    }

    // LIVE: -5..+5 V sets the pitch knob over its full range. Writing the parameter
    // is what makes the knob turn on the panel.
    void readLive()
    {
        for (int i = 0; i < dnb::LANES; i++)
        {
            if (!inputs[LIVE_INPUT + i].isConnected())
                continue;
            const float v = inputs[LIVE_INPUT + i].getVoltage();
            if (!(v > -1000.f && v < 1000.f))
                continue;
            const float semitones = clamp(v, -5.f, 5.f) * (24.f / 5.f);
            params[PITCH_PARAM + i].setValue(semitones);
            controls.pitch[i] = semitones;
        }
    }

    void readControls()
    {
        for (int i = 0; i < dnb::LANES; i++)
        {
            controls.pitch[i] = params[PITCH_PARAM + i].getValue();
            controls.level[i] = params[LEVEL_PARAM + i].getValue();
            controls.on[i] = params[ON_PARAM + i].getValue() > 0.5f;
        }
        controls.run = params[RUN_PARAM].getValue() > 0.5f;
        controls.clockRes = (int)std::round(params[RES_PARAM].getValue());
        controls.bpm = params[TEMPO_PARAM].getValue();
        controls.style = effectiveStyle();
        controls.density = params[DENSITY_PARAM].getValue();
        // chaos CV is rounded so a noisy cable does not rebuild the bar constantly
        const float chaos = params[CHAOS_PARAM].getValue() + inputs[CHAOS_INPUT].getVoltage() / 10.f;
        controls.chaos = std::round(clamp(chaos, 0.f, 1.f) * 100.f) / 100.f;
        controls.swing = params[SWING_PARAM].getValue();
        controls.human = params[HUMAN_PARAM].getValue();
        controls.drift = params[DRIFT_PARAM].getValue();
        controls.filter = params[FILTER_PARAM].getValue();
        controls.crush = params[CRUSH_PARAM].getValue();
        controls.comp = params[COMP_PARAM].getValue();
        controls.master = params[MASTER_PARAM].getValue();
        controls.removePatched = removePatched;
    }

    void process(const ProcessArgs &args) override
    {
        engine.setSampleRate(args.sampleRate); // returns at once when unchanged

        if (resetRequest.exchange(false))
            engine.resetTransport();
        if (mutateButton.process(params[MUTATE_PARAM].getValue() > 0.5f) || mutateRequest.exchange(false))
        {
            engine.mutate();
            mutateFlash = 1.f;
        }

        if (prevButton.process(params[PREV_PARAM].getValue() > 0.5f))
        {
            selectStyle(styleKnob() - 1);
            buttonFlash[0] = 1.f;
        }
        if (nextButton.process(params[NEXT_PARAM].getValue() > 0.5f))
        {
            selectStyle(styleKnob() + 1);
            buttonFlash[1] = 1.f;
        }
        if (randomButton.process(params[RANDOM_PARAM].getValue() > 0.5f))
        {
            selectStyle(randomIndex());
            buttonFlash[2] = 1.f;
        }

        const bool controlTick = controlDivider.process();
        if (controlTick || engine.step < 0)
        {
            readControls();
            syncPattern();
        }
        readLive(); // every sample
        // gates act on the exact sample
        controls.stutter = params[STUTTER_PARAM].getValue() > 0.5f || inputs[STUTTER_INPUT].getVoltage() >= 1.f;
        controls.freeze = params[FREEZE_PARAM].getValue() > 0.5f || inputs[FREEZE_INPUT].getVoltage() >= 1.f;

        dnb::Inputs in;
        in.clock = inputs[CLOCK_INPUT].getVoltage();
        in.clockConnected = inputs[CLOCK_INPUT].isConnected();
        in.reset = inputs[RESET_INPUT].getVoltage();
        in.mutate = inputs[MUTATE_INPUT].getVoltage();
        for (int i = 0; i < dnb::LANES; i++)
        {
            in.trig[i] = inputs[TRIG_INPUT + i].getVoltage();
            in.trigConnected[i] = inputs[TRIG_INPUT + i].isConnected();
            in.outConnected[i] = outputs[VOICE_OUTPUT + i].isConnected();
            in.voct[i] = inputs[VOCT_INPUT + i].getVoltage();
        }

        if (controlTick)
        {
            // voices clicked in the style editor
            const uint32_t voices = auditionRequest.exchange(0);
            for (int i = 0; voices && i < dnb::LANES; i++)
                if (voices & (1u << i))
                    engine.audition(i, controls);
        }

        dnb::Outputs out;
        engine.process(in, controls, out);

        for (int i = 0; i < dnb::LANES; i++)
        {
            outputs[VOICE_OUTPUT + i].setVoltage(out.voice[i]);
            outputs[TRIG_OUTPUT + i].setVoltage(out.trig[i]);
        }
        outputs[CLOCK_OUTPUT].setVoltage(out.clock);
        outputs[BAR_OUTPUT].setVoltage(out.bar);
        outputs[LEFT_OUTPUT].setVoltage(out.left);
        outputs[RIGHT_OUTPUT].setVoltage(out.right);

        if (controlTick)
        {
            const float dt = args.sampleTime * controlDivider.getDivision();
            for (int i = 0; i < dnb::LANES; i++)
                lights[ON_LIGHT + i].setBrightness(controls.on[i] ? 0.35f + 0.65f * std::min(engine.meter[i] * 2.f, 1.f) : 0.f);
            lights[RUN_LIGHT].setBrightness(controls.run ? 1.f : 0.f);
            lights[STUTTER_LIGHT].setBrightness(controls.stutter ? 1.f : 0.f);
            lights[FREEZE_LIGHT].setBrightness(controls.freeze ? 1.f : 0.f);
            lights[MUTATE_LIGHT].setBrightness(mutateFlash);
            mutateFlash = std::max(mutateFlash - dt * 5.f, 0.f);
            for (int i = 0; i < 3; i++)
            {
                lights[PREV_LIGHT + i].setBrightness(buttonFlash[i]);
                buttonFlash[i] = std::max(buttonFlash[i] - dt * 5.f, 0.f);
            }
        }
    }

    json_t *dataToJson() override
    {
        json_t *root = json_object();
        json_object_set_new(root, "seed", json_integer(engine.seed));
        json_object_set_new(root, "patternBar", json_integer(engine.patternBar));
        json_object_set_new(root, "removePatched", json_boolean(removePatched));
        json_object_set_new(root, "customStyles", dnb::bankToJson(bank));
        return root;
    }

    void dataFromJson(json_t *root) override
    {
        if (json_t *j = json_object_get(root, "seed"))
            engine.seed = (uint32_t)json_integer_value(j);
        if (json_t *j = json_object_get(root, "patternBar"))
            engine.patternBar = (int)json_integer_value(j);
        if (json_t *j = json_object_get(root, "removePatched"))
            removePatched = json_boolean_value(j);
        dnb::bankFromJson(json_object_get(root, "customStyles"), bank); // none: factory styles
        engine.dirty = true;
    }
};

// Static artwork.
struct DnbPanel : widget::TransparentWidget
{
    void draw(const DrawArgs &args) override
    {
        dnbview::drawPanel(args.vg);
    }
};

// Style menu, grouped by family; choosing a style can be undone.
static void appendStyleMenu(ui::Menu *menu, DNB *module)
{
    dnbedit::appendStyleMenu(menu, module->bank, module->styleKnob(),
                             [=](int i) { module->chooseStyle(i); });
}

// Click zones on the style screen: arrows step through the list, the name opens the menu.
struct DnbStyleSelector : widget::OpaqueWidget
{
    DNB *module = NULL;

    void onButton(const ButtonEvent &e) override
    {
        if (!module || e.action != GLFW_PRESS || e.button != GLFW_MOUSE_BUTTON_LEFT)
        {
            Widget::onButton(e); // leave other clicks (module menu) alone
            return;
        }
        if (e.pos.x < 30.f)
            module->chooseStyle(module->styleKnob() - 1);
        else if (e.pos.x > box.size.x - 30.f)
            module->chooseStyle(module->styleKnob() + 1);
        else
        {
            ui::Menu *menu = createMenu();
            menu->addChild(createMenuLabel("Style"));
            appendStyleMenu(menu, module);
        }
        e.consume(this);
    }
};

// Live visualizations, drawn on the light layer so they stay lit in a dark room.
struct DnbDisplay : widget::TransparentWidget
{
    DNB *module = NULL;
    std::unique_ptr<dnb::Engine> demo; // shown in the module browser
    float bands[dnbview::BANDS] = {};

    void makeDemo()
    {
        demo.reset(new dnb::Engine);
        dnb::Controls c;
        dnb::Inputs in;
        dnb::Outputs out;
        const int samples = (int)(demo->sr * 60.f / c.bpm * 4.f * 1.4f); // 1.4 bars
        for (int i = 0; i < samples; i++)
            demo->process(in, c, out);
    }

    void drawLayer(const DrawArgs &args, int layer) override
    {
        if (layer == 1)
        {
            dnbview::Frame f;
            if (module)
            {
                f.engine = &module->engine;
                for (int i = 0; i < dnb::LANES; i++)
                {
                    f.on[i] = module->params[DNB::ON_PARAM + i].getValue() > 0.5f;
                    f.patched[i] = module->inputs[DNB::TRIG_INPUT + i].isConnected();
                    f.voct[i] = module->inputs[DNB::VOCT_INPUT + i].isConnected();
                    f.live[i] = module->inputs[DNB::LIVE_INPUT + i].isConnected();
                }
                f.run = module->controls.run;
                f.freeze = module->controls.freeze;
                f.stutter = module->controls.stutter;
                f.style = module->controls.style;
                f.styleCv = module->inputs[DNB::STYLE_INPUT].isConnected();
                f.clockRes = module->controls.clockRes;
            }
            else
            {
                if (!demo)
                    makeDemo();
                f.engine = demo.get();
            }
            float now[dnbview::BANDS];
            dnbview::spectrum(*f.engine, now);
            for (int b = 0; b < dnbview::BANDS; b++)
                bands[b] = std::max(now[b], bands[b] * 0.85f); // fast rise, slow fall
            dnbview::drawLive(args.vg, f, bands);
        }
        TransparentWidget::drawLayer(args, layer);
    }
};

struct DNBWidget : ModuleWidget
{
    DNBWidget(DNB *module)
    {
        using namespace dnbview;
        setModule(module);
        box.size = Vec(HP * RACK_GRID_WIDTH, RACK_GRID_HEIGHT);

        DnbPanel *panel = new DnbPanel;
        panel->box.size = box.size;
        addChild(panel);
        DnbDisplay *display = new DnbDisplay;
        display->box.size = box.size;
        display->module = module;
        addChild(display);
        DnbStyleSelector *selector = new DnbStyleSelector;
        selector->box.pos = Vec(SIDE_X, STYLE_Y);
        selector->box.size = Vec(SIDE_W, STYLE_H);
        selector->module = module;
        addChild(selector);

        // style editor: its button sits in the free place of the browse row
        dnbedit::EditButton *edit = new dnbedit::EditButton;
        edit->box.size = Vec(32.f, 18.f);
        edit->box.pos = Vec(colX(3), Y_ROW4).minus(edit->box.size.mult(0.5f));
        edit->owner = this;
        addChild(edit);
        dnbedit::EditedBadge *badge = new dnbedit::EditedBadge;
        badge->box.size = Vec(8.f, 8.f);
        badge->box.pos = Vec(SIDE_X + SIDE_W - 10.f, STYLE_Y + 2.f);
        badge->module = module;
        addChild(badge);

        addChild(createWidget<ScrewSilver>(Vec(RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewSilver>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewSilver>(Vec(RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));
        addChild(createWidget<ScrewSilver>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));

        // transport
        addInput(createInputCentered<PJ301MPort>(Vec(colX(0), Y_ROW1), module, DNB::CLOCK_INPUT));
        addInput(createInputCentered<PJ301MPort>(Vec(colX(1), Y_ROW1), module, DNB::RESET_INPUT));
        addParam(createParamCentered<RoundSmallBlackKnob>(Vec(colX(2), Y_ROW1), module, DNB::RES_PARAM));
        addParam(createParamCentered<RoundSmallBlackKnob>(Vec(colX(3), Y_ROW1), module, DNB::TEMPO_PARAM));
        addParam(createLightParamCentered<VCVLightLatch<MediumSimpleLight<agmm::CyanLight>>>(
            Vec(colX(4), Y_ROW1), module, DNB::RUN_PARAM, DNB::RUN_LIGHT));
        addParam(createLightParamCentered<VCVLightButton<MediumSimpleLight<agmm::VioletLight>>>(
            Vec(colX(0), Y_ROW2), module, DNB::STUTTER_PARAM, DNB::STUTTER_LIGHT));
        addParam(createLightParamCentered<VCVLightLatch<MediumSimpleLight<agmm::VioletLight>>>(
            Vec(colX(1), Y_ROW2), module, DNB::FREEZE_PARAM, DNB::FREEZE_LIGHT));
        addParam(createLightParamCentered<VCVLightButton<MediumSimpleLight<agmm::CyanLight>>>(
            Vec(colX(2), Y_ROW2), module, DNB::MUTATE_PARAM, DNB::MUTATE_LIGHT));
        addOutput(createOutputCentered<PJ301MPort>(Vec(colX(3), Y_ROW2), module, DNB::CLOCK_OUTPUT));
        addOutput(createOutputCentered<PJ301MPort>(Vec(colX(4), Y_ROW2), module, DNB::BAR_OUTPUT));

        // generator
        const int row3[5] = {DNB::STYLE_PARAM, DNB::DENSITY_PARAM, DNB::CHAOS_PARAM, DNB::SWING_PARAM,
                             DNB::HUMAN_PARAM};
        const int row5[5] = {DNB::STYLE_INPUT, DNB::CHAOS_INPUT, DNB::STUTTER_INPUT, DNB::MUTATE_INPUT,
                             DNB::FREEZE_INPUT};
        for (int i = 0; i < 5; i++)
        {
            addParam(createParamCentered<RoundSmallBlackKnob>(Vec(colX(i), Y_ROW3), module, row3[i]));
            addInput(createInputCentered<PJ301MPort>(Vec(colX(i), Y_ROW5), module, row5[i]));
        }
        const int browse[3] = {DNB::PREV_PARAM, DNB::NEXT_PARAM, DNB::RANDOM_PARAM};
        for (int i = 0; i < 3; i++)
            addParam(createLightParamCentered<VCVLightButton<MediumSimpleLight<agmm::CyanLight>>>(
                Vec(colX(i), Y_ROW4), module, browse[i], DNB::PREV_LIGHT + i));
        addParam(createParamCentered<RoundSmallBlackKnob>(Vec(colX(4), Y_ROW4), module, DNB::DRIFT_PARAM));

        // master
        const int row6[4] = {DNB::FILTER_PARAM, DNB::CRUSH_PARAM, DNB::COMP_PARAM, DNB::MASTER_PARAM};
        for (int i = 0; i < 4; i++)
            addParam(createParamCentered<RoundSmallBlackKnob>(Vec(masterX(i), Y_ROW6), module, row6[i]));

        addOutput(createOutputCentered<PJ301MPort>(Vec(colX(3), Y_MIX), module, DNB::LEFT_OUTPUT));
        addOutput(createOutputCentered<PJ301MPort>(Vec(colX(4), Y_MIX), module, DNB::RIGHT_OUTPUT));

        // instrument strips
        for (int i = 0; i < dnb::LANES; i++)
        {
            const float x = stripX(i);
            const float xl = x - PAIR, xr = x + PAIR;
            addParam(createParamCentered<RoundSmallBlackKnob>(Vec(x, Y_PITCH), module, DNB::PITCH_PARAM + i));
            addInput(createInputCentered<PJ301MPort>(Vec(xl, Y_CV), module, DNB::VOCT_INPUT + i));
            addInput(createInputCentered<PJ301MPort>(Vec(xr, Y_CV), module, DNB::LIVE_INPUT + i));
            addInput(createInputCentered<PJ301MPort>(Vec(xl, Y_TIN), module, DNB::TRIG_INPUT + i));
            addParam(createParamCentered<Trimpot>(Vec(xr, Y_TIN), module, DNB::LEVEL_PARAM + i));
            addOutput(createOutputCentered<PJ301MPort>(Vec(xl, Y_OUT), module, DNB::TRIG_OUTPUT + i));
            addOutput(createOutputCentered<PJ301MPort>(Vec(xr, Y_OUT), module, DNB::VOICE_OUTPUT + i));
            addParam(createLightParamCentered<VCVLightLatch<MediumSimpleLight<agmm::CyanLight>>>(
                Vec(x, Y_ON), module, DNB::ON_PARAM + i, DNB::ON_LIGHT + i));
        }
		agmm::addKnobArcs(this, 2.f);
    }

    void appendContextMenu(Menu *menu) override
    {
		agmm::addYouTubeLink(menu); // adds "Visit my youtube channel!"
        agmm::addGitLink(menu); // adds "Visit my git repo!"
        DNB *module = dynamic_cast<DNB *>(this->module);
        if (!module)
            return;
        menu->addChild(new MenuSeparator);
        const int playing = module->playingStyle();
        menu->addChild(createMenuItem("Edit current style...", "", [=]() { dnbedit::open(this); }));
        menu->addChild(createMenuItem(
            "Revert current style to factory", "",
            [=]() { dnbedit::applyEdit(module, playing, dnb::factoryPattern(playing), "revert DNB style"); },
            !module->bank.isEdited(playing)));
        menu->addChild(createMenuItem("Revert all edited styles", "", [=]() { dnbedit::revertAll(module); },
                                      module->bank.edits().empty()));
        menu->addChild(new MenuSeparator);
        menu->addChild(createSubmenuItem("Style", dnb::styleName(module->styleKnob()),
                                         [=](ui::Menu *sub) { appendStyleMenu(sub, module); }));
        menu->addChild(createMenuItem("Random style", "", [=]() { module->chooseStyle(module->randomIndex()); }));
        menu->addChild(createMenuItem("Set tempo to the style's typical BPM", "", [=]() {
            module->useTempo(module->bank.get(module->playingStyle()).bpm);
        }));
        menu->addChild(new MenuSeparator);
        menu->addChild(createBoolPtrMenuItem("Patched voice outputs leave the mix", "", &module->removePatched));
        menu->addChild(createMenuItem("Reset to step 1", "", [=]() { module->resetRequest = true; }));
        menu->addChild(createMenuItem("New variation (mutate)", "", [=]() { module->mutateRequest = true; }));
    }
};

Model *modelDNB = createModel<DNB, DNBWidget>("DNB");