#include "plugin.hpp"
#include "agmm_ui.hpp"
#include "agmm_modknob.hpp"
#include "Knob_arcs.hpp"
#include "YouTubeLoad.hpp"
#include "GitLoad.hpp"


// Polyphonic VCO voice: sine / triangle / saw / pulse, self feedback,
// through-zero phase modulation, chaos distortion and detune, and a built-in
// ADSR driven by gate or trigger.
// Architecture inspired by Bogaudio FM-OP.

// ------------------------------------------------------------
// Frequency knob: 11 Hz .. 6000 Hz, default C4, note-name display
// ------------------------------------------------------------
struct FrequencyQuantity : ParamQuantity {
	static constexpr float FMIN = 11.f;
	static constexpr float FMAX = 6000.f;
	// C4 = 261.6255653 Hz
	static constexpr float C4 = 261.6255653f;

	// Knob 0..1 -> frequency, log/exponential mapping
	static float toFreq(float v) {
		return FMIN * std::pow(FMAX / FMIN, clamp(v, 0.f, 1.f));
	}
	static float fromFreq(float f) {
		f = clamp(f, FMIN, FMAX);
		return std::log(f / FMIN) / std::log(FMAX / FMIN);
	}

	// Convert frequency to the nearest MIDI note number (fractional)
	static float freqToMidi(float f) {
		return 69.f + 12.f * std::log2(std::max(f, 1e-6f) / 440.f);
	}
	static float midiToFreq(float m) {
		return 440.f * std::pow(2.f, (m - 69.f) / 12.f);
	}

	// Nearest note name like "C#5" or "Bb3"
	static std::string noteName(float f) {
		static const char* names[12] = {
			"C", "C#", "D", "D#", "E", "F",
			"F#", "G", "G#", "A", "A#", "B"
		};
		float m = freqToMidi(f);
		int n = (int) std::round(m);
		int pc = ((n % 12) + 12) % 12;
		int oct = n / 12 - 1;
		return std::string(names[pc]) + std::to_string(oct);
	}

	// Parse a note name like "C#5", "Bb3", "A4", "c4"
	static bool parseNote(const std::string& s, float& outFreq) {
		if (s.empty())
			return false;
		size_t i = 0;
		char letter = std::toupper((unsigned char) s[i++]);
		int base = -1;
		switch (letter) {
			case 'C': base = 0; break;
			case 'D': base = 2; break;
			case 'E': base = 4; break;
			case 'F': base = 5; break;
			case 'G': base = 7; break;
			case 'A': base = 9; break;
			case 'B': base = 11; break;
			default: return false;
		}
		int semis = base;
		if (i < s.size() && (s[i] == '#' || s[i] == 'b' || s[i] == 'B')) {
			if (s[i] == '#') semis += 1;
			else semis -= 1;
			i++;
		}
		// Optional octave
		if (i >= s.size())
			return false;
		int oct = 0;
		bool neg = false;
		if (s[i] == '-') { neg = true; i++; }
		if (i >= s.size() || !std::isdigit((unsigned char) s[i]))
			return false;
		while (i < s.size() && std::isdigit((unsigned char) s[i])) {
			oct = oct * 10 + (s[i] - '0');
			i++;
		}
		if (neg) oct = -oct;
		int midi = (oct + 1) * 12 + semis;
		outFreq = midiToFreq((float) midi);
		return true;
	}

	float getDisplayValue() override {
		return toFreq(getValue());
	}

	void setDisplayValue(float f) override {
		setValue(fromFreq(f));
	}

	std::string getDisplayValueString() override {
		float f = getDisplayValue();
		return noteName(f);
	}

	std::string getLabel() override {
		return "Frequency";
	}

	std::string getUnit() override {
		return " Hz";
	}

	void setDisplayValueString(std::string s) override {
		// Trim whitespace
		size_t a = s.find_first_not_of(" \t");
		size_t b = s.find_last_not_of(" \t");
		if (a == std::string::npos) return;
		s = s.substr(a, b - a + 1);

		float f = 0.f;
		// Try "note name" first (e.g. C#5, Bb3, A4)
		if (parseNote(s, f)) {
			setDisplayValue(f);
			return;
		}
		// Try plain number (Hz)
		try {
			size_t idx = 0;
			float v = std::stof(s, &idx);
			// Ignore trailing "Hz"/"hz"
			if (idx < s.size()) {
				std::string rest = s.substr(idx);
				rest.erase(std::remove_if(rest.begin(), rest.end(), ::isspace), rest.end());
				std::transform(rest.begin(), rest.end(), rest.begin(), ::tolower);
				if (!rest.empty() && rest != "hz")
					return;
			}
			setDisplayValue(v);
		}
		catch (...) {
			// leave value unchanged
		}
	}
};


struct SegmentQuantity : ParamQuantity {
	// Knob 0..1 maps to 0..10 seconds with a square law
	float getDisplayValue() override {
		return 10.f * getValue() * getValue();
	}
	void setDisplayValue(float s) override {
		setValue(std::sqrt(std::max(s, 0.f) / 10.f));
	}
};


// ------------------------------------------------------------
// Lorenz attractor: smooth, never-repeating modulation
// ------------------------------------------------------------
struct Chaos {
	float x = 1.f;
	float y = 1.f;
	float z = 25.f;

	// dt is in attractor time units, keep it at or below 0.01
	void step(float dt) {
		float dx = 10.f * (y - x);
		float dy = x * (28.f - z) - y;
		float dz = x * y - (8.f / 3.f) * z;
		x += dx * dt;
		y += dy * dt;
		z += dz * dt;
	}

	// Roughly -1..1
	float value() const {
		return clamp(x / 18.f, -1.f, 1.f);
	}
};


struct Voice : agmm::ModModule {
	enum ParamId {
		WAVE_PARAM,
		FREQ_PARAM,
		FINE_PARAM,
		PW_PARAM,
		FEEDBACK_PARAM,
		DEPTH_PARAM,
		LEVEL_PARAM,
		ENV_FEEDBACK_PARAM,
		ENV_DEPTH_PARAM,
		ENV_LEVEL_PARAM,
		ATTACK_PARAM,
		DECAY_PARAM,
		SUSTAIN_PARAM,
		RELEASE_PARAM,
		// New params go last so saved patches keep their settings
		CHAOS_DIST_PARAM,
		CHAOS_DETUNE_PARAM,
		CHAOS_DIST_CV_PARAM,
		CHAOS_DETUNE_CV_PARAM,
		PARAMS_LEN
	};
	enum InputId {
		PITCH_INPUT,
		GATE_INPUT,
		TRIG_INPUT,
		FM_INPUT,
		PW_INPUT,
		FEEDBACK_INPUT,
		DEPTH_INPUT,
		LEVEL_INPUT,
		SUSTAIN_INPUT,
		CHAOS_DIST_INPUT,
		CHAOS_DETUNE_INPUT,
		INPUTS_LEN
	};
	enum OutputId {
		AUDIO_OUTPUT,
		OUTPUTS_LEN
	};
	enum LightId {
		ENV_FEEDBACK_LIGHT,
		ENV_DEPTH_LIGHT,
		ENV_LEVEL_LIGHT,
		ATTACK_LIGHT,
		DECAY_LIGHT,
		SUSTAIN_LIGHT,
		RELEASE_LIGHT,
		LIGHTS_LEN
	};

	enum Wave { SINE, TRIANGLE, SAW, PULSE };
	enum Stage { IDLE, ATTACK, DECAY, SUSTAIN, RELEASE };

	static const int OVERSAMPLE = 8;
	// Attractor speeds, in time units per second
	static const int DRIFT_SPEED = 1;
	static const int GRIT_SPEED = 30;

	struct Channel {
		float phase = 0.f;
		float lastModPhase = 0.f;
		float y1 = 0.f;
		float y2 = 0.f;
		float lastFm = 0.f;
		float dcIn = 0.f;
		float dcOut = 0.f;
		float env = 0.f;
		Stage stage = IDLE;
		bool gateHigh = false;
		bool oneShot = false;
		dsp::SchmittTrigger gate;
		dsp::SchmittTrigger trig;
		dsp::Decimator<OVERSAMPLE, 8> decimator;
		// Not cleared by reset(), so each voice keeps its own path
		Chaos drift;
		Chaos grit;

		void reset() {
			phase = lastModPhase = y1 = y2 = lastFm = dcIn = dcOut = env = 0.f;
			stage = IDLE;
			gateHigh = oneShot = false;
			gate.reset();
			trig.reset();
			decimator.reset();
		}
	};

	Channel voices[PORT_MAX_CHANNELS];
	int activeChannels = 1;
	dsp::ClockDivider lightDivider;

	Voice() {
		config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN, LIGHTS_LEN);

		configSwitch(WAVE_PARAM, 0.f, 3.f, 0.f, "Waveform", {"Sine", "Triangle", "Saw", "Pulse"});
		// Frequency knob: 11 Hz .. 6000 Hz, default C4
		configParam<FrequencyQuantity>(
			FREQ_PARAM, 0.f, 1.f,
			FrequencyQuantity::fromFreq(FrequencyQuantity::C4),
			"Frequency", " Hz");
		configParam(FINE_PARAM, -1.f, 1.f, 0.f, "Fine tune", " cents", 0.f, 100.f);
		configParam(PW_PARAM, 0.05f, 0.95f, 0.5f, "Pulse width", "%", 0.f, 100.f);

		configParam(FEEDBACK_PARAM, 0.f, 1.f, 0.f, "Feedback", "%", 0.f, 100.f);
		configParam(DEPTH_PARAM, 0.f, 1.f, 0.f, "FM depth", "%", 0.f, 100.f);
		configParam(LEVEL_PARAM, 0.f, 1.f, 1.f, "Level", "%", 0.f, 100.f);

		configSwitch(ENV_FEEDBACK_PARAM, 0.f, 1.f, 0.f, "Envelope to feedback", {"Off", "On"});
		configSwitch(ENV_DEPTH_PARAM, 0.f, 1.f, 0.f, "Envelope to FM depth", {"Off", "On"});
		configSwitch(ENV_LEVEL_PARAM, 0.f, 1.f, 1.f, "Envelope to level", {"Off", "On"});

		configParam<SegmentQuantity>(ATTACK_PARAM, 0.f, 1.f, 0.03f, "Attack", " s");
		configParam<SegmentQuantity>(DECAY_PARAM, 0.f, 1.f, 0.2f, "Decay", " s");
		configParam(SUSTAIN_PARAM, 0.f, 1.f, 0.7f, "Sustain", "%", 0.f, 100.f);
		configParam<SegmentQuantity>(RELEASE_PARAM, 0.f, 1.f, 0.25f, "Release", " s");

		configInput(PITCH_INPUT, "Pitch (1V/octave)");
		configInput(GATE_INPUT, "Gate");
		configInput(TRIG_INPUT, "Trigger");
		configInput(FM_INPUT, "Frequency modulation");
		configInput(PW_INPUT, "Pulse width CV");
		configInput(FEEDBACK_INPUT, "Feedback CV");
		configInput(DEPTH_INPUT, "FM depth CV");
		configInput(LEVEL_INPUT, "Level CV");
		configInput(SUSTAIN_INPUT, "Sustain CV");
		configOutput(AUDIO_OUTPUT, "Audio");

		configParam(CHAOS_DIST_PARAM, 0.f, 1.f, 0.f, "Chaos distortion", "%", 0.f, 100.f);
		configParam(CHAOS_DETUNE_PARAM, 0.f, 1.f, 0.f, "Chaos detune", "%", 0.f, 100.f);

		configParam(CHAOS_DIST_CV_PARAM, -1.f, 1.f, 0.f, "Chaos distortion CV", "%", 0.f, 100.f);
		configParam(CHAOS_DETUNE_CV_PARAM, -1.f, 1.f, 0.f, "Chaos detune CV", "%", 0.f, 100.f);
		configInput(CHAOS_DIST_INPUT, "Chaos distortion CV");
		configInput(CHAOS_DETUNE_INPUT, "Chaos detune CV");

		// Start every voice at a different point on the attractor
		for (int c = 0; c < PORT_MAX_CHANNELS; c++) {
			for (int i = 0; i < 1000 + 173 * c; i++)
				voices[c].drift.step(0.005f);
			for (int i = 0; i < 1500 + 211 * c; i++)
				voices[c].grit.step(0.005f);
		}

		lightDivider.setDivision(32);
	}

	void onReset(const ResetEvent& e) override {
		Module::onReset(e);
		for (Channel& v : voices)
			v.reset();
	}

	// Smooths the step discontinuities of saw and pulse waves
	static float polyBlep(float t, float dt) {
		if (t < dt) {
			t /= dt;
			return t + t - t * t - 1.f;
		}
		if (t > 1.f - dt) {
			t = (t - 1.f) / dt;
			return t * t + t + t + 1.f;
		}
		return 0.f;
	}

	static float wrap(float p) {
		return p - std::floor(p);
	}

	static float oscillate(int wave, float p, float dt, float pw) {
		switch (wave) {
			case TRIANGLE:
				if (p < 0.25f)
					return 4.f * p;
				if (p < 0.75f)
					return 2.f - 4.f * p;
				return 4.f * p - 4.f;
			case SAW:
				return 2.f * p - 1.f - polyBlep(p, dt);
			case PULSE:
				return (p < pw ? 1.f : -1.f) + polyBlep(p, dt) - polyBlep(wrap(p - pw), dt);
			default:
				return std::sin(2.f * float(M_PI) * p);
		}
	}

	// Adds a folding ripple whose position moves with the chaos source.
	// amount 0 returns the input unchanged. The ripple is smaller than the
	// signal, so it cannot cancel it out.
	static float distort(float in, float amount, float chaos) {
		float drive = 1.f + 3.f * amount;
		float ripple = std::sin(float(M_PI) * (drive * in + chaos));
		return (in + 0.6f * amount * ripple) / (1.f + 0.4f * amount);
	}

	// A knob scaled by an optional 0..10V CV
	float scaled(int paramId, int inputId, int c) {
		float v = params[paramId].getValue();
		if (inputs[inputId].isConnected())
			v *= clamp(inputs[inputId].getPolyVoltage(c) / 10.f, 0.f, 1.f);
		return v;
	}

	// Knob plus attenuverted CV: at 100%, +/-5V covers the knob's full range
	float modulated(int paramId, int inputId, int attenId, int c) {
		float cv = clamp(inputs[inputId].getPolyVoltage(c) / 5.f, -1.f, 1.f);
		return clamp(params[paramId].getValue() + cv * params[attenId].getValue(), 0.f, 1.f);
	}

	// Turns a knob to show the effect of its CV
	void showCv(int paramId, int inputId) {
		if (inputs[inputId].isConnected())
			setMod(paramId, scaled(paramId, inputId, 0));
		else
			clearMod(paramId);
	}

	// One-pole coefficient that covers a segment in the knob's time
	float segmentCoefficient(int paramId, float timeConstants, float sampleTime) {
		float k = params[paramId].getValue();
		float seconds = std::max(10.f * k * k, 0.001f);
		return 1.f - std::exp(-sampleTime * timeConstants / seconds);
	}

	void processEnvelope(Channel& v, int c, float attack, float decay, float release, float sustain) {
		v.gate.process(inputs[GATE_INPUT].getPolyVoltage(c), 0.1f, 1.f);
		bool gate = v.gate.isHigh();
		bool gateRise = gate && !v.gateHigh;
		bool gateFall = !gate && v.gateHigh;
		v.gateHigh = gate;
		bool triggered = v.trig.process(inputs[TRIG_INPUT].getPolyVoltage(c), 0.1f, 1.f);

		if (gateRise) {
			v.stage = ATTACK;
			v.oneShot = false;
		}
		if (triggered) {
			// Without a held gate, a trigger plays attack, decay, release
			v.stage = ATTACK;
			v.oneShot = !gate;
		}
		if (gateFall && !v.oneShot && v.stage != IDLE)
			v.stage = RELEASE;

		switch (v.stage) {
			case ATTACK:
				// Aim above 1 so the attack finishes in finite time
				v.env += (1.2f - v.env) * attack;
				if (v.env >= 1.f) {
					v.env = 1.f;
					v.stage = DECAY;
				}
				break;
			case DECAY:
				v.env += (sustain - v.env) * decay;
				if (std::fabs(v.env - sustain) < 0.001f)
					v.stage = v.oneShot ? RELEASE : SUSTAIN;
				break;
			case SUSTAIN:
				v.env += (sustain - v.env) * decay;
				if (!gate)
					v.stage = RELEASE;
				break;
			case RELEASE:
				v.env -= v.env * release;
				if (v.env < 0.0001f) {
					v.env = 0.f;
					v.stage = IDLE;
					v.oneShot = false;
				}
				break;
			default:
				v.env = 0.f;
				break;
		}
	}

	void process(const ProcessArgs& args) override {
		int channels = std::max({1,
			inputs[PITCH_INPUT].getChannels(),
			inputs[GATE_INPUT].getChannels(),
			inputs[TRIG_INPUT].getChannels()});
		for (int c = channels; c < activeChannels; c++)
			voices[c].reset();
		activeChannels = channels;

		int wave = (int) std::round(params[WAVE_PARAM].getValue());
		// Base frequency directly from the knob (already in Hz)
		float baseFreq = FrequencyQuantity::toFreq(params[FREQ_PARAM].getValue());
		float fine = params[FINE_PARAM].getValue() / 12.f;
		bool envFeedback = params[ENV_FEEDBACK_PARAM].getValue() > 0.5f;
		bool envDepth = params[ENV_DEPTH_PARAM].getValue() > 0.5f;
		bool envLevel = params[ENV_LEVEL_PARAM].getValue() > 0.5f;

		// With neither gate nor trigger patched, the module is a free-running VCO
		bool enveloped = inputs[GATE_INPUT].isConnected() || inputs[TRIG_INPUT].isConnected();

		float attack = segmentCoefficient(ATTACK_PARAM, 1.792f, args.sampleTime);
		float decay = segmentCoefficient(DECAY_PARAM, 6.908f, args.sampleTime);
		float release = segmentCoefficient(RELEASE_PARAM, 6.908f, args.sampleTime);
		float dcPole = 1.f - 2.f * float(M_PI) * 5.f * args.sampleTime;

		float driftStep = DRIFT_SPEED * args.sampleTime;
		float gritStep = GRIT_SPEED * args.sampleTime;

		int stageCount[5] = {};

		for (int c = 0; c < channels; c++) {
			Channel& v = voices[c];

			float env = 1.f;
			if (enveloped) {
				processEnvelope(v, c, attack, decay, release, scaled(SUSTAIN_PARAM, SUSTAIN_INPUT, c));
				env = v.env;
				stageCount[v.stage]++;
			}
			else {
				v.stage = IDLE;
				v.env = 0.f;
				v.gateHigh = false;
			}

			// V/OCT still tracks 1V/oct relative to the base frequency.
			// Fine tune is in octaves (±1/12).
			float pitch = clamp(inputs[PITCH_INPUT].getPolyVoltage(c) + fine, -10.f, 10.f);
			float dist = modulated(CHAOS_DIST_PARAM, CHAOS_DIST_INPUT, CHAOS_DIST_CV_PARAM, c);
			float detune = modulated(CHAOS_DETUNE_PARAM, CHAOS_DETUNE_INPUT, CHAOS_DETUNE_CV_PARAM, c);

			// Chaos detune wanders up to +/-1 semitone, separately per voice
			v.drift.step(driftStep);
			pitch += detune * v.drift.value() / 12.f;

			float freq = baseFreq * std::pow(2.f, pitch);
			freq = std::min(freq, 0.45f * args.sampleRate);
			float delta = freq * args.sampleTime / OVERSAMPLE;

			float pw = params[PW_PARAM].getValue() + inputs[PW_INPUT].getPolyVoltage(c) / 10.f;
			pw = clamp(pw, 0.05f, 0.95f);

			float feedback = scaled(FEEDBACK_PARAM, FEEDBACK_INPUT, c) * (envFeedback ? env : 1.f);
			float depth = scaled(DEPTH_PARAM, DEPTH_INPUT, c) * (envDepth ? env : 1.f);
			float level = scaled(LEVEL_PARAM, LEVEL_INPUT, c) * (envLevel ? env : 1.f);

			// Phase offset in cycles; 5V at full depth is 10 radians
			float fm = clamp(inputs[FM_INPUT].getPolyVoltage(c), -12.f, 12.f) * depth / float(M_PI);

			v.grit.step(gritStep);
			float grit = v.grit.value();

			float buffer[OVERSAMPLE];
			for (int i = 0; i < OVERSAMPLE; i++) {
				v.phase = wrap(v.phase + delta);
				float mix = float(i + 1) / OVERSAMPLE;
				float offset = v.lastFm + (fm - v.lastFm) * mix;
				// Averaging the last two samples keeps high feedback stable
				offset += feedback * 0.25f * 0.5f * (v.y1 + v.y2);
				float p = wrap(v.phase + offset);

				// The BLEP width follows the modulated phase speed
				float step = p - v.lastModPhase;
				step -= std::round(step);
				float dt = clamp(std::fabs(step), 1e-6f, 0.5f);
				v.lastModPhase = p;

				float raw = oscillate(wave, p, dt, pw);
				v.y2 = v.y1;
				v.y1 = raw;
				// Distortion sits after the feedback tap and before decimation
				buffer[i] = distort(raw, dist, grit);
			}
			v.lastFm = fm;

			float sample = v.decimator.process(buffer);

			// Remove the DC offset from narrow pulses and feedback
			v.dcOut = sample - v.dcIn + dcPole * v.dcOut;
			v.dcIn = sample;

			outputs[AUDIO_OUTPUT].setVoltage(5.f * level * v.dcOut, c);
		}
		outputs[AUDIO_OUTPUT].setChannels(channels);

		showCv(FEEDBACK_PARAM, FEEDBACK_INPUT);
		showCv(DEPTH_PARAM, DEPTH_INPUT);
		showCv(LEVEL_PARAM, LEVEL_INPUT);
		showCv(SUSTAIN_PARAM, SUSTAIN_INPUT);
		if (inputs[CHAOS_DIST_INPUT].isConnected())
			setMod(CHAOS_DIST_PARAM, modulated(CHAOS_DIST_PARAM, CHAOS_DIST_INPUT, CHAOS_DIST_CV_PARAM, 0));
		else
			clearMod(CHAOS_DIST_PARAM);
		if (inputs[CHAOS_DETUNE_INPUT].isConnected())
			setMod(CHAOS_DETUNE_PARAM, modulated(CHAOS_DETUNE_PARAM, CHAOS_DETUNE_INPUT, CHAOS_DETUNE_CV_PARAM, 0));
		else
			clearMod(CHAOS_DETUNE_PARAM);
		if (inputs[PW_INPUT].isConnected())
			setMod(PW_PARAM, clamp(params[PW_PARAM].getValue() + inputs[PW_INPUT].getVoltage(0) / 10.f, 0.05f, 0.95f));
		else
			clearMod(PW_PARAM);

		if (lightDivider.process()) {
			lights[ENV_FEEDBACK_LIGHT].setBrightness(envFeedback);
			lights[ENV_DEPTH_LIGHT].setBrightness(envDepth);
			lights[ENV_LEVEL_LIGHT].setBrightness(envLevel);
			for (int s = ATTACK; s <= RELEASE; s++)
				lights[ATTACK_LIGHT + s - ATTACK].setBrightness(float(stageCount[s]) / channels);
		}
	}
};


// ------------------------------------------------------------
// UI, built on the AGMM panel kit (20 HP)
// ------------------------------------------------------------
namespace {

namespace ag = agmm;

const float VO_W = 20 * RACK_GRID_WIDTH;
// Width of the original columns; the chaos column sits to their right
const float VO_MAIN_W = 16 * RACK_GRID_WIDTH;
const float VO_CX = 267.f;
const float VO_H = RACK_GRID_HEIGHT;
const float VO_DX = 14.f, VO_DY = 30.f, VO_DW = VO_W - 28.f, VO_DH = 40.f;

// Column centres
const float VO_X4[4] = {33.f, 91.f, 149.f, 207.f};
const float VO_X3[3] = {43.f, 120.f, 197.f};
const float VO_X5[5] = {28.f, 74.f, 120.f, 166.f, 212.f};

struct VoicePanel : TransparentWidget {
	VoicePanel() {
		box.size = Vec(VO_W, VO_H);
	}

	void draw(const DrawArgs& args) override {
		NVGcontext* vg = args.vg;
		ag::panelBase(vg, VO_W, VO_H, "VOICE");
		ag::bezel(vg, VO_DX, VO_DY, VO_DW, VO_DH);

		const char* osc[4] = {"WAVE", "FREQ", "FINE", "WIDTH"};
		for (int i = 0; i < 4; i++)
			ag::cell(vg, VO_X4[i], 78.f, 54.f, 52.f, osc[i]);

		ag::sectionHeader(vg, VO_MAIN_W, 137.f, "MODULATION");
		const char* mod[3] = {"FEEDBACK", "FM DEPTH", "LEVEL"};
		for (int i = 0; i < 3; i++) {
			ag::cell(vg, VO_X3[i], 143.f, 74.f, 50.f, mod[i]);
			ag::text(vg, VO_X3[i] + 22.f, 164.f, "ENV", 7.f, ag::dim());
		}

		ag::sectionHeader(vg, VO_MAIN_W, 200.f, "ENVELOPE");
		const char* adsr[4] = {"A", "D", "S", "R"};
		for (int i = 0; i < 4; i++)
			ag::cell(vg, VO_X4[i], 206.f, 54.f, 46.f, adsr[i]);

		const char* top[5] = {"V/OCT", "GATE", "TRIG", "FM", "PWM"};
		const char* bottom[5] = {"FDBK", "DEPTH", "LEVEL", "SUS", "OUT"};
		for (int i = 0; i < 5; i++) {
			ag::cell(vg, VO_X5[i], 256.f, 44.f, 48.f, top[i], false, 7.f);
			ag::cell(vg, VO_X5[i], 307.f, 44.f, 48.f, bottom[i], i == 4, 7.f);
		}
		// Chaos column
		ag::cell(vg, VO_CX, 78.f, 54.f, 134.f, "CHAOS");
		ag::text(vg, VO_CX, 100.f, "DIST", 8.f, ag::warm());
		ag::cell(vg, VO_CX, 221.f, 54.f, 134.f, "CHAOS");
		ag::text(vg, VO_CX, 243.f, "DETUNE", 8.f, ag::warm());
		Widget::draw(args);
	}
};

// One cycle of the current waveform (left) and the envelope shape (right)
struct VoiceDisplay : TransparentWidget {
	Voice* module;

	VoiceDisplay(Voice* m) : module(m) {
		box.pos = Vec(VO_DX, VO_DY);
		box.size = Vec(VO_DW, VO_DH);
	}

	void draw(const DrawArgs& args) override {
		NVGcontext* vg = args.vg;
		ag::screen(vg, 0.f, 0.f, VO_DW, VO_DH);
		ag::plotFrame(vg, 4.f, 4.f, 188.f, 32.f);
		ag::plotFrame(vg, 198.f, 4.f, 70.f, 32.f);
		Widget::draw(args);
	}

	void drawLayer(const DrawArgs& args, int layer) override {
		if (layer == 1)
			drawCurves(args.vg);
		Widget::drawLayer(args, layer);
	}

	float param(int id, float fallback) {
		return module ? module->shownValue(id) : fallback;
	}

	void drawCurves(NVGcontext* vg) {
		int wave = (int) std::round(param(Voice::WAVE_PARAM, 0.f));
		float pw = param(Voice::PW_PARAM, 0.5f);
		float feedback = param(Voice::FEEDBACK_PARAM, 0.f);
		float dist = param(Voice::CHAOS_DIST_PARAM, 0.f);
		float grit = module ? module->voices[0].grit.value() : 0.f;

		// Waveform with feedback and distortion (FM and detune not shown)
		const int N = 128;
		float y1 = 0.f, y2 = 0.f;
		nvgBeginPath(vg);
		// The first cycle only settles the feedback loop
		for (int i = 0; i < 2 * N; i++) {
			float p = Voice::wrap(float(i % N) / N + feedback * 0.125f * (y1 + y2));
			float y = Voice::oscillate(wave, p, 1.f / N, pw);
			y2 = y1;
			y1 = y;
			if (i < N)
				continue;
			y = Voice::distort(y, dist, grit);
			float px = 6.f + 184.f * (i - N) / (N - 1);
			float py = 23.f - 8.f * clamp(y, -1.3f, 1.3f);
			if (i == N)
				nvgMoveTo(vg, px, py);
			else
				nvgLineTo(vg, px, py);
		}
		nvgStrokeColor(vg, ag::accent());
		nvgStrokeWidth(vg, 1.25f);
		nvgStroke(vg);

		// Envelope: segment widths follow the knob positions
		float a = param(Voice::ATTACK_PARAM, 0.2f);
		float d = param(Voice::DECAY_PARAM, 0.3f);
		float s = param(Voice::SUSTAIN_PARAM, 0.6f);
		float r = param(Voice::RELEASE_PARAM, 0.4f);
		const float x0 = 200.f, base = 33.f, height = 25.f, seg = 19.f;
		float xa = x0 + 2.f + seg * a;
		float xd = xa + 2.f + seg * d;
		float xs = xd + 8.f;
		float xr = xs + 2.f + seg * r;
		nvgBeginPath(vg);
		nvgMoveTo(vg, x0, base);
		nvgLineTo(vg, xa, base - height);
		nvgLineTo(vg, xd, base - height * s);
		nvgLineTo(vg, xs, base - height * s);
		nvgLineTo(vg, xr, base);
		nvgStrokeColor(vg, ag::violet());
		nvgStrokeWidth(vg, 1.25f);
		nvgStroke(vg);

		const char* names[4] = {"SINE", "TRI", "SAW", "PULSE"};
		ag::text(vg, 7.f, 9.f, names[clamp(wave, 0, 3)], 7.f, ag::dim(), ag::ALIGN_L);
		char buf[16];
		snprintf(buf, sizeof(buf), "CH %d", module ? module->activeChannels : 1);
		ag::text(vg, 265.f, 9.f, buf, 7.f, ag::dim(), ag::ALIGN_R);
	}
};

} // namespace


struct VoiceWidget : ModuleWidget {
	VoiceWidget(Voice* module) {
		setModule(module);
		box.size = Vec(VO_W, VO_H);

		addChild(new VoicePanel());
		addChild(new VoiceDisplay(module));
		addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, box.size.y - RACK_GRID_WIDTH)));
		addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, box.size.y - RACK_GRID_WIDTH)));

		// Oscillator
		addParam(createParamCentered<ag::ModKnob<RoundBlackSnapKnob>>(Vec(VO_X4[0], 112.f), module, Voice::WAVE_PARAM));
		addParam(createParamCentered<ag::ModKnob<RoundBlackKnob>>(Vec(VO_X4[1], 112.f), module, Voice::FREQ_PARAM));
		addParam(createParamCentered<ag::ModKnob<RoundBlackKnob>>(Vec(VO_X4[2], 112.f), module, Voice::FINE_PARAM));
		addParam(createParamCentered<ag::ModKnob<RoundBlackKnob>>(Vec(VO_X4[3], 112.f), module, Voice::PW_PARAM));

		// Chaos: knob, CV attenuverter and CV jack
		addParam(createParamCentered<ag::ModKnob<RoundLargeBlackKnob>>(Vec(VO_CX, 130.f), module, Voice::CHAOS_DIST_PARAM));
		addParam(createParamCentered<Trimpot>(Vec(VO_CX, 162.f), module, Voice::CHAOS_DIST_CV_PARAM));
		addInput(createInputCentered<DarkPJ301MPort>(Vec(VO_CX, 193.f), module, Voice::CHAOS_DIST_INPUT));
		addParam(createParamCentered<ag::ModKnob<RoundLargeBlackKnob>>(Vec(VO_CX, 273.f), module, Voice::CHAOS_DETUNE_PARAM));
		addParam(createParamCentered<Trimpot>(Vec(VO_CX, 305.f), module, Voice::CHAOS_DETUNE_CV_PARAM));
		addInput(createInputCentered<DarkPJ301MPort>(Vec(VO_CX, 338.f), module, Voice::CHAOS_DETUNE_INPUT));

		// Modulation and level, each with an envelope switch
		for (int i = 0; i < 3; i++) {
			addParam(createParamCentered<ag::ModKnob<RoundBlackKnob>>(
				Vec(VO_X3[i] - 12.f, 176.f), module, Voice::FEEDBACK_PARAM + i));
			addParam(createLightParamCentered<VCVLightLatch<MediumSimpleLight<ag::CyanLight>>>(
				Vec(VO_X3[i] + 22.f, 178.f), module, Voice::ENV_FEEDBACK_PARAM + i, Voice::ENV_FEEDBACK_LIGHT + i));
		}

		// Envelope
		for (int i = 0; i < 4; i++) {
			addParam(createParamCentered<ag::ModKnob<RoundSmallBlackKnob>>(Vec(VO_X4[i], 236.f), module, Voice::ATTACK_PARAM + i));
			addChild(createLightCentered<SmallLight<ag::CyanLight>>(Vec(VO_X4[i] + 19.f, 215.f), module, Voice::ATTACK_LIGHT + i));
		}

		// Jacks
		for (int i = 0; i < 5; i++)
			addInput(createInputCentered<DarkPJ301MPort>(Vec(VO_X5[i], 287.f), module, Voice::PITCH_INPUT + i));
		for (int i = 0; i < 4; i++)
			addInput(createInputCentered<DarkPJ301MPort>(Vec(VO_X5[i], 338.f), module, Voice::FEEDBACK_INPUT + i));
		addOutput(createOutputCentered<DarkPJ301MPort>(Vec(VO_X5[4], 338.f), module, Voice::AUDIO_OUTPUT));

		// Must come after all knobs
		ag::addKnobArcs(this);
	}

	void appendContextMenu(Menu* menu) override {
		ag::addYouTubeLink(menu);
		ag::addGitLink(menu);
	}
};


Model* modelVoice = createModel<Voice, VoiceWidget>("Voice");