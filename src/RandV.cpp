#include "plugin.hpp"
#include "agmm_ui.hpp"
#include "YouTubeLoad.hpp"
#include "GitLoad.hpp"
#include "Knob_arcs.hpp"

static const int ROWS = 8;
static const int COLS = 8;
static const int CELLS = ROWS * COLS;

struct VoltageRange {
	float min;
	float max;
	const char* name;
};

static const VoltageRange RANGES[ROWS] = {
	{  0.f,  1.f, "0 to 1 V"},
	{ -1.f,  1.f, "-1 to 1 V"},
	{  0.f,  2.f, "0 to 2 V"},
	{ -2.f,  2.f, "-2 to 2 V"},
	{  0.f,  5.f, "0 to 5 V"},
	{ -5.f,  5.f, "-5 to 5 V"},
	{  0.f, 10.f, "0 to 10 V"},
	{-10.f, 10.f, "-10 to 10 V"},
};

static const float SLEW_MAX_MS = 10000.f;

/** Cubic taper, so that short slew times are easy to dial in. */
static float slewFromKnob(float knob) {
	return SLEW_MAX_MS * knob * knob * knob;
}

/** Shows the knob in ms/V, both in the tooltip and when typing a value. */
struct SlewQuantity : ParamQuantity {
	float getDisplayValue() override {
		return slewFromKnob(getValue());
	}
	void setDisplayValue(float ms) override {
		setValue(std::cbrt(clamp(ms, 0.f, SLEW_MAX_MS) / SLEW_MAX_MS));
	}
};


struct RandV : Module {
	enum ParamId {
		SLEW_PARAM,
		PARAMS_LEN
	};
	enum InputId {
		CLOCK_INPUT,
		INPUTS_LEN
	};
	enum OutputId {
		ENUMS(VOLT_OUTPUTS, CELLS),
		OUTPUTS_LEN
	};
	enum LightId {
		CLOCK_LIGHT,
		ENUMS(VOLT_LIGHTS, CELLS * 2),  // cyan (positive), violet (negative)
		LIGHTS_LEN
	};

	dsp::SchmittTrigger clockTrigger;
	dsp::PulseGenerator clockPulse;
	dsp::ClockDivider lightDivider;

	float target[CELLS] = {};
	// double: at 10000 ms/V the per-sample step is too small for float precision
	double current[CELLS] = {};

	RandV() {
		config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN, LIGHTS_LEN);
		configParam<SlewQuantity>(SLEW_PARAM, 0.f, 1.f, 0.f, "Slew", " ms/V");
		configInput(CLOCK_INPUT, "Clock");
		for (int r = 0; r < ROWS; r++) {
			for (int c = 0; c < COLS; c++) {
				configOutput(VOLT_OUTPUTS + r * COLS + c,
					string::f("Row %d (%s), column %d", r + 1, RANGES[r].name, c + 1));
			}
		}
		lightDivider.setDivision(64);
	}

	void onReset() override {
		for (int i = 0; i < CELLS; i++) {
			target[i] = 0.f;
			current[i] = 0.0;
		}
	}

	void randomizeVoltages() {
		for (int i = 0; i < CELLS; i++) {
			const VoltageRange& range = RANGES[i / COLS];
			target[i] = range.min + random::uniform() * (range.max - range.min);
		}
	}

	void process(const ProcessArgs& args) override {
		if (clockTrigger.process(inputs[CLOCK_INPUT].getVoltage(), 0.1f, 1.f)) {
			randomizeVoltages();
			clockPulse.trigger(0.05f);
		}

		float slewMs = slewFromKnob(params[SLEW_PARAM].getValue());
		// Largest change allowed in one sample, in volts
		double maxStep = slewMs > 0.f ? args.sampleTime * 1000.0 / slewMs : INFINITY;

		for (int i = 0; i < CELLS; i++) {
			double delta = target[i] - current[i];
			if (std::fabs(delta) <= maxStep)
				current[i] = target[i];
			else
				current[i] += delta > 0.0 ? maxStep : -maxStep;
			outputs[VOLT_OUTPUTS + i].setVoltage(current[i]);
		}

		bool clockLit = clockPulse.process(args.sampleTime);

		if (lightDivider.process()) {
			float lightTime = args.sampleTime * lightDivider.getDivision();
			lights[CLOCK_LIGHT].setBrightnessSmooth(clockLit ? 1.f : 0.f, lightTime);
			for (int i = 0; i < CELLS; i++) {
				// Brightness is relative to the row's full scale
				float level = current[i] / RANGES[i / COLS].max;
				lights[VOLT_LIGHTS + 2 * i + 0].setBrightnessSmooth(std::fmax(level, 0.f), lightTime);
				lights[VOLT_LIGHTS + 2 * i + 1].setBrightnessSmooth(std::fmax(-level, 0.f), lightTime);
			}
		}
	}

	// Save the held voltages with the patch
	json_t* dataToJson() override {
		json_t* rootJ = json_object();
		json_t* valuesJ = json_array();
		for (int i = 0; i < CELLS; i++)
			json_array_append_new(valuesJ, json_real(target[i]));
		json_object_set_new(rootJ, "values", valuesJ);
		return rootJ;
	}

	void dataFromJson(json_t* rootJ) override {
		json_t* valuesJ = json_object_get(rootJ, "values");
		if (!valuesJ)
			return;
		for (int i = 0; i < CELLS; i++) {
			json_t* valueJ = json_array_get(valuesJ, i);
			if (valueJ) {
				target[i] = json_number_value(valueJ);
				current[i] = target[i];
			}
		}
	}
};


// Panel layout in pixels (40 HP)
static const float PANEL_HP = 40.f;
static const float ROW_Y = 70.f;
static const float ROW_STEP = 37.f;
static const float COL_X = 132.f;
static const float COL_STEP = 33.f;
static const float PLATE_X = 74.f;
static const float PLATE_W = 306.f;
static const float SCREEN_X = 386.f;
static const float SCREEN_Y = ROW_Y - ROW_STEP / 2.f;
static const float SCREEN_W = 204.f;
static const float SCREEN_H = ROWS * ROW_STEP;


/** Cyan for positive voltages, violet for negative. */
struct CyanVioletLight : GrayModuleLightWidget {
	CyanVioletLight() {
		addBaseColor(agmm::accent());
		addBaseColor(agmm::violet());
	}
};


/** Static panel artwork, built from the AGMM kit. */
struct RandVPanel : TransparentWidget {
	void draw(const DrawArgs& args) override {
		NVGcontext* vg = args.vg;
		agmm::panelBase(vg, box.size.x, box.size.y, "RANDV");

		// Controls
		agmm::cell(vg, 36.f, 66.f, 60.f, 82.f, "CLOCK");
		agmm::cell(vg, 36.f, 164.f, 60.f, 104.f, "SLEW");
		agmm::screen(vg, 9.f, 244.f, 54.f, 18.f);

		// Section headers, each centred over its own region
		nvgSave(vg);
		nvgTranslate(vg, PLATE_X, 0.f);
		agmm::sectionHeader(vg, PLATE_W, 30.f, "OUTPUTS", 2.f);
		nvgRestore(vg);

		nvgSave(vg);
		nvgTranslate(vg, SCREEN_X, 0.f);
		agmm::sectionHeader(vg, SCREEN_W, 30.f, "MONITOR", 2.f);
		nvgRestore(vg);

		for (int c = 0; c < COLS; c++) {
			std::string number = string::f("%d", c + 1);
			agmm::text(vg, COL_X + c * COL_STEP, 42.f, number.c_str(), 8.f, agmm::dim());
			agmm::text(vg, SCREEN_X + (c + 0.5f) * SCREEN_W / COLS, 42.f, number.c_str(), 8.f, agmm::dim());
		}

		// One tinted (output) plate per row, with its range
		static const char* labels[ROWS] = {"0..1V", "±1V", "0..2V", "±2V", "0..5V", "±5V", "0..10V", "±10V"};
		for (int r = 0; r < ROWS; r++) {
			float y = ROW_Y + r * ROW_STEP;
			agmm::plate(vg, PLATE_X + PLATE_W / 2.f, y - 17.f, PLATE_W, 34.f, true);
			agmm::text(vg, 95.f, y, labels[r], 9.f, agmm::textCol());
		}

		agmm::bezel(vg, SCREEN_X, SCREEN_Y, SCREEN_W, SCREEN_H);
		agmm::screen(vg, SCREEN_X, SCREEN_Y, SCREEN_W, SCREEN_H);
	}
};


/** 8x8 bar-graph and numeric readout of the output voltages. */
struct VoltageMonitor : TransparentWidget {
	RandV* module = NULL;

	void drawLayer(const DrawArgs& args, int layer) override {
		if (layer == 1) {
			NVGcontext* vg = args.vg;
			float cellW = box.size.x / COLS;
			float cellH = box.size.y / ROWS;

			for (int r = 0; r < ROWS; r++) {
				const VoltageRange& range = RANGES[r];
				bool bipolar = range.min < 0.f;

				for (int c = 0; c < COLS; c++) {
					int i = r * COLS + c;
					float x = c * cellW;
					float y = r * cellH;
					// The module browser has no module, so show a demo pattern
					float v = module ? (float) module->current[i]
						: range.min + ((i * 37) % 64) / 63.f * (range.max - range.min);

					float top = y + 4.f;
					float height = cellH - 16.f;
					float zeroY = bipolar ? top + height / 2.f : top + height;
					float length = clamp(v / range.max, -1.f, 1.f) * (bipolar ? height / 2.f : height);

					// Bar track
					nvgBeginPath(vg);
					nvgRect(vg, x + 5.f, top, cellW - 10.f, height);
					nvgFillColor(vg, nvgRGBA(255, 255, 255, 14));
					nvgFill(vg);

					// Value bar
					nvgBeginPath(vg);
					nvgRect(vg, x + 5.f, std::fmin(zeroY, zeroY - length), cellW - 10.f, std::fabs(length));
					nvgFillColor(vg, v >= 0.f ? agmm::accent() : agmm::violet());
					nvgFill(vg);

					// Zero line
					nvgBeginPath(vg);
					nvgRect(vg, x + 3.f, zeroY - 0.5f, cellW - 6.f, 1.f);
					nvgFillColor(vg, agmm::withA(agmm::dim(), 0.7f));
					nvgFill(vg);

					// One decimal near +-10 V so the number stays inside its cell
					std::string value = string::f(std::fabs(v) < 9.995f ? "%.2f" : "%.1f", v);
					agmm::text(vg, x + cellW / 2.f, y + cellH - 6.f, value.c_str(), 8.f,
						agmm::textCol(), agmm::ALIGN_C, 0.f);
				}
			}
		}
		TransparentWidget::drawLayer(args, layer);
	}
};


/** Small readout of the slew setting under the knob. */
struct SlewReadout : TransparentWidget {
	RandV* module = NULL;

	void drawLayer(const DrawArgs& args, int layer) override {
		if (layer == 1) {
			float ms = module ? slewFromKnob(module->params[RandV::SLEW_PARAM].getValue()) : 0.f;
			std::string value = string::f(ms < 10.f ? "%.1fms/V" : "%.0fms/V", ms);
			agmm::text(args.vg, box.size.x / 2.f, box.size.y / 2.f, value.c_str(), 9.f,
				agmm::accent(), agmm::ALIGN_C, 0.f);
		}
		TransparentWidget::drawLayer(args, layer);
	}
};


struct RandVWidget : ModuleWidget {
	RandVWidget(RandV* module) {
		setModule(module);
		box.size = Vec(PANEL_HP * RACK_GRID_WIDTH, RACK_GRID_HEIGHT);

		RandVPanel* panel = createWidget<RandVPanel>(Vec(0, 0));
		panel->box.size = box.size;
		addChild(panel);

		addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));
		addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));

		addInput(createInputCentered<PJ301MPort>(Vec(36, 107), module, RandV::CLOCK_INPUT));
		addChild(createLightCentered<MediumLight<agmm::CyanLight>>(Vec(36, 134), module, RandV::CLOCK_LIGHT));
		addParam(createParamCentered<RoundLargeBlackKnob>(Vec(36, 212), module, RandV::SLEW_PARAM));
		agmm::addKnobArcs(this, 2.f);
		SlewReadout* readout = createWidget<SlewReadout>(Vec(9, 244));
		readout->box.size = Vec(54, 18);
		readout->module = module;
		addChild(readout);

		for (int r = 0; r < ROWS; r++) {
			for (int c = 0; c < COLS; c++) {
				int i = r * COLS + c;
				Vec pos = Vec(COL_X + c * COL_STEP, ROW_Y + r * ROW_STEP);
				addOutput(createOutputCentered<PJ301MPort>(pos, module, RandV::VOLT_OUTPUTS + i));
				addChild(createLightCentered<SmallLight<CyanVioletLight>>(
					pos.plus(Vec(13, -13)), module, RandV::VOLT_LIGHTS + 2 * i));
			}
		}

		VoltageMonitor* monitor = createWidget<VoltageMonitor>(Vec(SCREEN_X, SCREEN_Y));
		monitor->box.size = Vec(SCREEN_W, SCREEN_H);
		monitor->module = module;
		addChild(monitor);
	}
	void appendContextMenu(Menu *menu) override
    {
        agmm::addYouTubeLink(menu); // adds "Visit my youtube channel!"
        agmm::addGitLink(menu); // adds "Visit my git repo!"
        // ... your other menu items ...
    }
};


Model* modelRandV = createModel<RandV, RandVWidget>("RandV");