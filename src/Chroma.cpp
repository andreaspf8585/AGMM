#include "plugin.hpp"
#include "agmm_ui.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <string>
#include "YouTubeLoad.hpp"
#include "GitLoad.hpp"


// ============================================================================
// Pitch detection (YIN with multi-period refinement). Runs on the UI thread.
// ============================================================================
// DETECTOR-BEGIN
struct PitchDetector {
	static const int MAX_TAU = 1800;
	static const int MAX_SIZE = 2 * MAX_TAU;

	float x[MAX_SIZE];
	float cmnd[MAX_TAU + 1];

	// Squared difference between the window and itself shifted by `tau`
	float difference(int tau, int window) const {
		float sum = 0.f;
		for (int i = 0; i < window; i++) {
			float d = x[i] - x[i + tau];
			sum += d * d;
		}
		return sum;
	}

	static float parabolicOffset(float a, float b, float c) {
		float den = a - 2.f * b + c;
		if (std::fabs(den) < 1e-12f)
			return 0.f;
		float o = 0.5f * (a - c) / den;
		return std::fmax(-1.f, std::fmin(1.f, o));
	}

	// `size` samples must already be in x[]. Returns Hz, or 0 if unpitched.
	float detect(int size, float sampleRate) {
		int tauMax = size / 2;
		int window = size - tauMax;

		float mean = 0.f;
		for (int i = 0; i < size; i++)
			mean += x[i];
		mean /= size;
		float energy = 0.f;
		for (int i = 0; i < size; i++) {
			x[i] -= mean;
			energy += x[i] * x[i];
		}
		// Noise gate: 20 mV RMS
		if (std::sqrt(energy / size) < 0.02f)
			return 0.f;

		// Cumulative mean normalized difference
		cmnd[0] = 1.f;
		float running = 0.f;
		for (int tau = 1; tau <= tauMax; tau++) {
			float d = difference(tau, window);
			running += d;
			cmnd[tau] = (running > 0.f) ? d * tau / running : 1.f;
		}

		// First dip below the threshold, else the global minimum
		int minTau = 4;
		int best = -1;
		for (int tau = minTau; tau < tauMax; tau++) {
			if (cmnd[tau] < 0.12f) {
				while (tau + 1 < tauMax && cmnd[tau + 1] < cmnd[tau])
					tau++;
				best = tau;
				break;
			}
		}
		if (best < 0) {
			best = minTau;
			for (int tau = minTau + 1; tau < tauMax; tau++) {
				if (cmnd[tau] < cmnd[best])
					best = tau;
			}
			if (cmnd[best] > 0.3f)
				return 0.f;
		}

		float period = best + parabolicOffset(cmnd[best - 1], cmnd[best], cmnd[best + 1]);

		// Measure across many periods for sub-cent accuracy on high notes
		for (int m = 2; m * period < tauMax - 4; m *= 2) {
			int centre = (int) std::round(m * period);
			int lag = centre - 2;
			float low = difference(lag, window);
			for (int t = centre - 1; t <= centre + 2; t++) {
				float d = difference(t, window);
				if (d < low) {
					low = d;
					lag = t;
				}
			}
			float o = parabolicOffset(difference(lag - 1, window), low, difference(lag + 1, window));
			period = (lag + o) / m;
		}

		return sampleRate / period;
	}
};
// DETECTOR-END


// ============================================================================
// Module
// ============================================================================
struct Chroma : Module {
	enum ParamId {
		A4_PARAM,
		PARAMS_LEN
	};
	enum InputId {
		VOCT_INPUT,
		AUDIO_INPUT,
		INPUTS_LEN
	};
	enum OutputId {
		OUTPUTS_LEN
	};
	enum LightId {
		LIGHTS_LEN
	};

	// Audio thread state
	float history[PitchDetector::MAX_SIZE] = {};
	int writeIndex = 0;
	int filled = 0;
	int sinceFrame = 0;
	int decimCount = 0;
	int factor = 2;
	float lastSampleRate = 0.f;
	float decimRate = 24000.f;
	int frameSize = 2400;
	dsp::BiquadFilter antiAlias[2];

	// Audio -> UI handoff. `frame` belongs to the UI while frameReady is true.
	float frame[PitchDetector::MAX_SIZE] = {};
	int readySize = 0;
	float readyRate = 0.f;
	std::atomic<bool> frameReady{false};
	std::atomic<float> voct{0.f};

	Chroma() {
		config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN, LIGHTS_LEN);
		configParam(A4_PARAM, 420.f, 460.f, 440.f, "A4 reference", " Hz");
		configInput(VOCT_INPUT, "1V/octave pitch");
		configInput(AUDIO_INPUT, "Audio signal");
	}

	void setupSampleRate(float sampleRate) {
		lastSampleRate = sampleRate;
		factor = std::max(1, (int) std::round(sampleRate / 24000.f));
		decimRate = sampleRate / factor;
		// Two lowest-period lengths, enough to reach 20 Hz
		int tauMax = std::min((int) std::ceil(decimRate / 20.f), PitchDetector::MAX_TAU);
		frameSize = 2 * tauMax;

		// 4th order Butterworth below the decimated Nyquist
		float cutoff = std::fmin(0.25f * decimRate / sampleRate, 0.45f);
		antiAlias[0].setParameters(dsp::BiquadFilter::LOWPASS, cutoff, 0.5412f, 1.f);
		antiAlias[1].setParameters(dsp::BiquadFilter::LOWPASS, cutoff, 1.3066f, 1.f);
		antiAlias[0].reset();
		antiAlias[1].reset();

		writeIndex = filled = sinceFrame = decimCount = 0;
	}

	void process(const ProcessArgs& args) override {
		if (args.sampleRate != lastSampleRate)
			setupSampleRate(args.sampleRate);

		voct.store(inputs[VOCT_INPUT].getVoltage(), std::memory_order_relaxed);

		if (!inputs[AUDIO_INPUT].isConnected()) {
			filled = sinceFrame = 0;
			return;
		}

		float in = inputs[AUDIO_INPUT].getVoltage();
		if (!std::isfinite(in))
			in = 0.f;
		float y = antiAlias[1].process(antiAlias[0].process(in));

		if (++decimCount < factor)
			return;
		decimCount = 0;

		history[writeIndex] = y;
		writeIndex = (writeIndex + 1) % frameSize;
		filled = std::min(filled + 1, frameSize);
		sinceFrame++;

		// Publish a new overlapping frame every 50 ms
		if (filled >= frameSize && sinceFrame >= (int)(decimRate * 0.05f)
		        && !frameReady.load(std::memory_order_acquire)) {
			for (int i = 0; i < frameSize; i++)
				frame[i] = history[(writeIndex + i) % frameSize];
			readySize = frameSize;
			readyRate = decimRate;
			sinceFrame = 0;
			frameReady.store(true, std::memory_order_release);
		}
	}
};


// ============================================================================
// Graphics (built on the shared AGMM panel kit)
// ============================================================================
static const char* const NOTE_NAMES[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
static const float IN_TUNE_CENTS = 3.f;

static NVGcolor tuneColor(float cents) {
	return std::fabs(cents) <= IN_TUNE_CENTS ? agmm::accent() : agmm::warm();
}

static void hairline(NVGcontext* vg, float x1, float y1, float x2, float y2, NVGcolor color, float width = 1.f) {
	nvgBeginPath(vg);
	nvgMoveTo(vg, x1, y1);
	nvgLineTo(vg, x2, y2);
	nvgStrokeColor(vg, color);
	nvgStrokeWidth(vg, width);
	nvgStroke(vg);
}

static void block(NVGcontext* vg, float x, float y, float w, float h, NVGcolor color) {
	nvgBeginPath(vg);
	nvgRect(vg, x, y, w, h);
	nvgFillColor(vg, color);
	nvgFill(vg);
}


struct Reading {
	bool valid = false;
	int midi = 69;
	float cents = 0.f;
	float freq = 440.f;

	static Reading fromFreq(float freq, float a4) {
		Reading r;
		float m = 69.f + 12.f * std::log2(freq / a4);
		r.valid = true;
		r.midi = (int) std::round(m);
		r.cents = 100.f * (m - r.midi);
		r.freq = freq;
		return r;
	}

	const char* name() const {
		return NOTE_NAMES[((midi % 12) + 12) % 12];
	}
	int octave() const {
		return (int) std::floor(midi / 12.f) - 1;
	}
};


struct ChromaDisplay : widget::Widget {
	Chroma* module = NULL;
	PitchDetector detector;

	float recent[3] = {};
	int recentCount = 0;
	double lastPitchTime = -10.0;
	float heldFreq = 0.f;
	float needle = 0.f;
	float strobePhase = 0.f;
	float level = 0.f;
	int lastMidi = -1000;

	void step() override {
		Widget::step();
		float dt = APP->window->getLastFrameDuration();
		if (!std::isfinite(dt) || dt > 0.1f)
			dt = 1.f / 60.f;

		level = std::max(0.f, level - 2.f * dt); // meter fall-off

		if (module && module->frameReady.load(std::memory_order_acquire)) {
			int size = module->readySize;
			float rate = module->readyRate;
			std::copy(module->frame, module->frame + size, detector.x);
			module->frameReady.store(false, std::memory_order_release);

			// Peak level, full scale = 10 V
			for (int i = 0; i < size; i++)
				level = std::max(level, std::fmin(std::fabs(detector.x[i]) / 10.f, 1.f));

			float f = detector.detect(size, rate);
			if (f >= 19.f && f <= 5000.f) {
				// A jump of over half a semitone restarts the median filter
				if (recentCount && std::fabs(std::log2(f / heldFreq)) > 1.f / 24.f)
					recentCount = 0;
				recent[2] = recent[1];
				recent[1] = recent[0];
				recent[0] = f;
				recentCount = std::min(recentCount + 1, 3);
				heldFreq = f;
				if (recentCount == 3)
					heldFreq = std::max(std::min(recent[0], recent[1]),
					                    std::min(std::max(recent[0], recent[1]), recent[2]));
				lastPitchTime = system::getTime();
			}
		}

		Reading r = audioReading();
		if (r.valid) {
			if (r.midi != lastMidi) {
				needle = r.cents;
				lastMidi = r.midi;
			}
			needle += (r.cents - needle) * std::min(1.f, dt * 14.f);
			// Strobe drifts right when sharp, left when flat, stops when in tune
			if (std::fabs(r.cents) > 0.5f)
				strobePhase += r.cents * dt * 2.f;
			strobePhase = std::fmod(strobePhase, 16.f);
		}
	}

	float a4() const {
		return module ? module->params[Chroma::A4_PARAM].getValue() : 440.f;
	}

	bool audioPatched() const {
		return !module || module->inputs[Chroma::AUDIO_INPUT].isConnected();
	}

	bool voctPatched() const {
		return !module || module->inputs[Chroma::VOCT_INPUT].isConnected();
	}

	float voltage() const {
		return module ? module->voct.load(std::memory_order_relaxed) : 0.75f;
	}

	Reading audioReading() const {
		if (!module)
			return Reading::fromFreq(440.4f, 440.f); // module browser preview
		if (!audioPatched() || system::getTime() - lastPitchTime > 0.6)
			return Reading();
		return Reading::fromFreq(heldFreq, a4());
	}

	// 0 V = C4, following the VCV Rack pitch standard
	Reading voctReading() const {
		if (!voctPatched() || !std::isfinite(voltage()))
			return Reading();
		float v = math::clamp(voltage(), -10.f, 10.f);
		return Reading::fromFreq(a4() * std::pow(2.f, v - 0.75f), a4());
	}

	static std::string hz(float f) {
		return string::f(f < 1000.f ? "%.2f Hz" : "%.1f Hz", f);
	}

	static std::string centsText(float c) {
		if (std::fabs(c) < 0.05f)
			c = 0.f;
		return string::f("%+.1f ct", c);
	}

	void drawAudio(NVGcontext* vg) {
		using namespace agmm;
		Reading r = audioReading();
		bool live = r.valid;
		bool stale = module && live && system::getTime() - lastPitchTime > 0.15;
		NVGcolor col = live ? tuneColor(r.cents) : dim();
		if (stale)
			col = withA(col, 0.5f);

		text(vg, 20.f, 53.f, "IN", 7.f, dim(), ALIGN_L);
		text(vg, 160.f, 53.f, string::f("A4=%.1f", a4()).c_str(), 8.f, dim(), ALIGN_R);
		meter(vg, 19.f, 112.f, 4.f, 52.f, level);

		// Cents scale: -50 .. +50
		const float cx = 90.f, cy = 148.f, radius = 82.f, span = 0.28f * M_PI;
		for (int c = -50; c <= 50; c += 5) {
			float a = -M_PI / 2 + c / 50.f * span;
			bool major = (c % 25 == 0);
			float inner = radius - (major ? 8.f : 4.f);
			NVGcolor tick = (c == 0) ? accent() : withA(dim(), major ? 1.f : 0.45f);
			hairline(vg, cx + std::cos(a) * inner, cy + std::sin(a) * inner,
			         cx + std::cos(a) * radius, cy + std::sin(a) * radius, tick);
		}
		text(vg, 29.f, 105.f, "-50", 7.f, dim());
		text(vg, 151.f, 105.f, "+50", 7.f, dim());

		if (live) {
			float a = -M_PI / 2 + math::clamp(needle, -50.f, 50.f) / 50.f * span;
			hairline(vg, cx + std::cos(a) * 62.f, cy + std::sin(a) * 62.f,
			         cx + std::cos(a) * 86.f, cy + std::sin(a) * 86.f, col, 2.f);

			const char* name = r.name();
			char letter[2] = {name[0], '\0'};
			text(vg, 88.f, 112.f, letter, 50.f, col, ALIGN_C, 0.f);
			if (name[1])
				text(vg, 110.f, 101.f, "#", 24.f, col, ALIGN_C, 0.f);
			text(vg, 110.f, 125.f, string::f("%d", r.octave()).c_str(), 15.f, textCol());
			text(vg, 90.f, 143.f, centsText(r.cents).c_str(), 13.f, col);
			text(vg, 90.f, 157.f, hz(r.freq).c_str(), 10.f, textCol());
		}
		else {
			text(vg, 90.f, 112.f, "--", 36.f, dim());
			text(vg, 90.f, 150.f, audioPatched() ? "LISTENING" : "PATCH AUDIO", 9.f, dim());
		}

		bool inTune = live && std::fabs(r.cents) <= IN_TUNE_CENTS;
		chip(vg, 20.f, 170.f, 40.f, 13.f, "FLAT", live && !inTune && r.cents < 0.f, warm());
		chip(vg, 66.f, 170.f, 48.f, 13.f, "IN TUNE", inTune, accent());
		chip(vg, 120.f, 170.f, 40.f, 13.f, "SHARP", live && !inTune && r.cents > 0.f, warm());

		// Strobe band
		const float sx = 20.f, sy = 190.f, sw = 140.f, sh = 14.f;
		plotFrame(vg, sx, sy, sw, sh);
		if (live) {
			nvgSave(vg);
			nvgIntersectScissor(vg, sx, sy, sw, sh);
			for (float px = sx - 16.f + std::fmod(strobePhase + 16.f, 16.f); px < sx + sw; px += 16.f)
				block(vg, px, sy + 3.f, 8.f, sh - 6.f, withA(col, 0.85f));
			nvgRestore(vg);
		}
	}

	void drawVoct(NVGcontext* vg) {
		using namespace agmm;
		Reading r = voctReading();

		const float bx = 20.f, by = 274.f, bw = 140.f;
		hairline(vg, bx, by, bx + bw, by, withA(dim(), 0.45f));
		hairline(vg, 90.f, by - 4.f, 90.f, by + 4.f, dim());

		if (!r.valid) {
			text(vg, 90.f, 255.f, "PATCH V/OCT", 9.f, dim());
			return;
		}
		NVGcolor col = std::fabs(r.cents) <= IN_TUNE_CENTS ? violet() : warm();
		text(vg, 20.f, 253.f, string::f("%s%d", r.name(), r.octave()).c_str(), 26.f, col, ALIGN_L, 0.f);
		text(vg, 160.f, 243.f, string::f("%+.3f V", voltage()).c_str(), 9.f, dim(), ALIGN_R);
		text(vg, 160.f, 253.f, hz(r.freq).c_str(), 9.f, textCol(), ALIGN_R);
		text(vg, 160.f, 263.f, centsText(r.cents).c_str(), 9.f, col, ALIGN_R);
		block(vg, 88.5f + math::clamp(r.cents, -50.f, 50.f) / 50.f * (bw / 2 - 2.f), by - 4.f, 3.f, 8.f, col);

		// With both patched: how far the audio is from the pitch V/Oct asks for
		Reading a = audioReading();
		if (a.valid) {
			float error = 1200.f * std::log2(a.freq / r.freq);
			std::string s = std::fabs(error) < 1200.f ? "TRACKING " + centsText(error) : "TRACKING >1 OCT";
			text(vg, 90.f, 284.f, s.c_str(), 8.f, tuneColor(error));
		}
	}

	// Layer 1 keeps the screens lit when room brightness is turned down
	void drawLayer(const DrawArgs& args, int layer) override {
		if (layer == 1) {
			drawAudio(args.vg);
			drawVoct(args.vg);
		}
		Widget::drawLayer(args, layer);
	}
};


// Static faceplate: background, headers, screen surrounds and control plates
struct ChromaPanel : widget::Widget {
	void draw(const DrawArgs& args) override {
		NVGcontext* vg = args.vg;
		float W = box.size.x;
		agmm::panelBase(vg, W, box.size.y, "CHROMA");

		agmm::sectionHeader(vg, W, 32.f, "AUDIO");
		agmm::bezel(vg, 14.f, 44.f, 152.f, 166.f);
		agmm::screen(vg, 14.f, 44.f, 152.f, 166.f);

		agmm::sectionHeader(vg, W, 224.f, "V/OCT");
		agmm::bezel(vg, 14.f, 236.f, 152.f, 54.f);
		agmm::screen(vg, 14.f, 236.f, 152.f, 54.f);

		agmm::cell(vg, 32.f, 298.f, 48.f, 52.f, "V/OCT");
		agmm::cell(vg, 90.f, 298.f, 48.f, 52.f, "A4 REF");
		agmm::cell(vg, 148.f, 298.f, 48.f, 52.f, "AUDIO");
	}
};


struct ChromaWidget : ModuleWidget {
	ChromaWidget(Chroma* module) {
		setModule(module);
		// Fixed 12 HP. The size is set here so no SVG file can change it.
		box.size = Vec(12 * RACK_GRID_WIDTH, RACK_GRID_HEIGHT);

		ChromaPanel* face = new ChromaPanel;
		face->box.size = box.size;
		addChild(face);

		PanelBorder* border = new PanelBorder;
		border->box.size = box.size;
		addChild(border);

		addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));
		addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));

		ChromaDisplay* display = new ChromaDisplay;
		display->module = module;
		display->box.size = box.size;
		addChild(display);

		addInput(createInputCentered<PJ301MPort>(Vec(32, 332), module, Chroma::VOCT_INPUT));
		addParam(createParamCentered<RoundSmallBlackKnob>(Vec(90, 332), module, Chroma::A4_PARAM));
		addInput(createInputCentered<PJ301MPort>(Vec(148, 332), module, Chroma::AUDIO_INPUT));
	}
	void appendContextMenu(Menu* menu) override
	{
	    agmm::addYouTubeLink(menu); // adds "Visit my youtube channel!"
	    agmm::addGitLink(menu); // adds "Visit my git repo!"
	    
	}
};


Model* modelChroma = createModel<Chroma, ChromaWidget>("Chroma");