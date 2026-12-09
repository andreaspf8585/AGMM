#include "YouTubeLoad.hpp"
#include "GitLoad.hpp"
#include "plugin.hpp"
#include "agmm_ui.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include "Knob_arcs.hpp"

// ============================================================================
// Reverb
// ============================================================================
//
// OVERVIEW
// --------
// Reverb is a 12 HP mono reverb with damping, diffusion, drive and dry/wet
// mix. The SPACE knob selects one of three engines:
//
//   CLASSIC    the single feedback delay line (up to 1 s). DIFFUSE smears
//              the repeats; at 0% it is bypassed.
//   THEATRE    pre-delay, strong early reflections, input diffusion and an
//              8-line feedback delay network. RT60 0.6 .. 4 s.
//   CATHEDRAL  the same structure with longer lines, later reflections and
//              a slow bloom. RT60 2 .. 20 s.
//
// In THEATRE and CATHEDRAL, DECAY sets the RT60 and DELAY sets the pre-delay
// (a quarter of the knob value, 0 .. 250 ms).
//
// Signal flow (CLASSIC):
//   in + filtered*decay -> diffusion -> tanh -> delay line -> damping -> wet
// Signal flow (halls):
//   in -> DC block -> pre-delay -> early reflections
//                              \-> diffusion -> 8-line FDN -> wet
// Then: optional drive -> dry/wet mix -> output gain * tanh -> out
//
// The display shows a min/max scope of the output and a single mono level
// meter, plus header readouts for the delay time and mix.
//
// File structure:
//   1. Constants and DSP helpers (ring buffer, diffuser, hall engine).
//   2. Reverb module: parameters, engine selection, scope tracking.
//   3. Layout constants (12 HP = 180x380 px).
//   4. Anonymous-namespace UI: RvPanelBackground (static art) and
//      RvDisplayWidget (scope + meter + readouts).
//   5. ReverbWidget: places screws, display, eight knobs and the I/O jacks.
//   6. Model registration.
// ============================================================================

static constexpr int MAX_DELAY = 192000;
static const int RV_SCOPE_N = 96;

// ============================================================
// DSP helpers
// ============================================================
// Power-of-two ring buffer with a fractional read.
template <int N>
struct RvRing
{
    float buf[N] = {};
    int pos = 0;

    void write(float x)
    {
        buf[pos] = x;
        pos = (pos + 1) & (N - 1);
    }
    // d = 1 returns the most recently written sample.
    float read(float d) const
    {
        d = rack::math::clamp(d, 1.f, (float)(N - 2));
        int i = (int)d;
        float f = d - i;
        float a = buf[(pos - i) & (N - 1)];
        float b = buf[(pos - i - 1) & (N - 1)];
        return a + f * (b - a);
    }
    void clear()
    {
        std::fill(buf, buf + N, 0.f);
        pos = 0;
    }
};

// Four series Schroeder all-passes: flat frequency response, smeared in time.
struct RvDiffuser
{
    RvRing<8192> line[4];

    float process(float x, float g, float lengthScale, float sr)
    {
        static const float ms[4] = {4.77f, 3.59f, 12.73f, 9.31f};
        for (int i = 0; i < 4; ++i)
        {
            float delayed = line[i].read(ms[i] * 0.001f * sr * lengthScale);
            float v = x + g * delayed;
            line[i].write(v);
            x = delayed - g * v;
        }
        return x;
    }
    void clear()
    {
        for (int i = 0; i < 4; ++i)
            line[i].clear();
    }
};

// Per-space tuning.
struct RvSpace
{
    float lineMs[8];             // feedback network delay times
    float erMs[8], erGain[8];    // early reflection taps
    float rtMin, rtMax;          // RT60 range in seconds
    float diffScale;             // input diffuser length
    float erLevel, tailLevel;
};

static const RvSpace RV_THEATRE = {
    {29.7f, 37.1f, 41.1f, 43.7f, 53.0f, 59.9f, 66.7f, 73.1f},
    {7.3f, 11.9f, 17.1f, 23.3f, 29.9f, 37.7f, 47.3f, 58.1f},
    {0.80f, -0.68f, 0.60f, 0.52f, -0.44f, 0.36f, -0.28f, 0.22f},
    0.6f, 4.f, 0.8f, 0.45f, 0.55f};

static const RvSpace RV_CATHEDRAL = {
    {71.3f, 83.9f, 97.1f, 108.7f, 124.3f, 139.9f, 153.1f, 171.7f},
    {19.7f, 31.3f, 43.9f, 57.1f, 71.9f, 86.3f, 101.9f, 118.7f},
    {0.50f, -0.44f, 0.40f, 0.36f, -0.32f, 0.28f, -0.24f, 0.20f},
    2.f, 20.f, 1.6f, 0.25f, 0.65f};

// Early reflections + diffusion + 8-line feedback delay network.
struct RvHall
{
    RvRing<131072> pre;
    RvDiffuser diffuser;
    RvRing<65536> line[8];
    float lp[8] = {};
    float phase[8] = {};
    float dcState = 0.f;
    float preSmooth = -1.f; // negative = not yet initialised

    void clear()
    {
        pre.clear();
        diffuser.clear();
        for (int i = 0; i < 8; ++i)
        {
            line[i].clear();
            lp[i] = 0.f;
        }
        dcState = 0.f;
        preSmooth = -1.f;
    }

    float process(const RvSpace &sp, float x, float decay, float dampCoeff,
                  float diffusion, float preSec, float sr)
    {
        // Remove DC so it cannot build up in the long tail (20 Hz).
        dcState += (2.f * (float)M_PI * 20.f / sr) * (x - dcState);
        x -= dcState;

        float preTarget = preSec * sr;
        if (preSmooth < 0.f)
            preSmooth = preTarget;
        preSmooth += (preTarget - preSmooth) * std::min(1.f, 20.f / sr);

        pre.write(x);
        float early = 0.f;
        for (int i = 0; i < 8; ++i)
            early += sp.erGain[i] * pre.read(1.f + preSmooth + sp.erMs[i] * 0.001f * sr);

        float tailIn = diffuser.process(pre.read(1.f + preSmooth), 0.75f * diffusion, sp.diffScale, sr);

        float rt60 = sp.rtMin * std::pow(sp.rtMax / sp.rtMin, decay);

        float v[8];
        float tail = 0.f;
        for (int i = 0; i < 8; ++i)
        {
            // Slow, shallow modulation breaks up metallic ringing.
            phase[i] += (0.11f + 0.037f * i) / sr;
            if (phase[i] >= 1.f)
                phase[i] -= 1.f;
            float mod = 0.00025f * sr * std::sin(2.f * (float)M_PI * phase[i]);

            float len = sp.lineMs[i] * 0.001f * sr;
            float d = line[i].read(len + mod);
            lp[i] += dampCoeff * (d - lp[i]);
            // -60 dB after rt60 seconds.
            v[i] = lp[i] * std::pow(10.f, -3.f * sp.lineMs[i] * 0.001f / rt60);
            tail += (i & 1) ? -d : d;
        }

        // Hadamard mix (orthogonal, so the loop stays stable).
        for (int h = 1; h < 8; h *= 2)
            for (int i = 0; i < 8; i += 2 * h)
                for (int j = i; j < i + h; ++j)
                {
                    float a = v[j], b = v[j + h];
                    v[j] = a + b;
                    v[j + h] = a - b;
                }

        const float norm = 0.35355339f; // 1 / sqrt(8)
        for (int i = 0; i < 8; ++i)
            line[i].write(tailIn * norm + v[i] * norm);

        return sp.erLevel * early + sp.tailLevel * tail;
    }
};

// ============================================================
// Module
// ============================================================
// Mono reverb: classic feedback delay, theatre and cathedral.
struct Reverb : Module
{
    float delayBuffer[MAX_DELAY] = {};
    int writePos = 0;
    float lowpass = 0.f;

    RvDiffuser classicDiffuser;
    RvHall hall;
    int lastSpace = 0;

    enum Space
    {
        CLASSIC,
        THEATRE,
        CATHEDRAL
    };

    // ---- display state ----
    float scopeMin[RV_SCOPE_N] = {};
    float scopeMax[RV_SCOPE_N] = {};
    int scopeHead = 0;
    int scopeCount = 0;
    float scopeBMin = 0.f, scopeBMax = 0.f;
    float peakOut = 0.f;

    enum ParamId
    {
        TIME_PARAM,
        DAMP_PARAM,
        DELAY_MS_PARAM,
        DRIVE_PARAM,
        MIX_PARAM,
        OUTPUT_GAIN_PARAM,
        DIFFUSE_PARAM,
        SPACE_PARAM,
        PARAMS_LEN
    };

    enum InputId
    {
        AUDIO_INPUT,
        INPUTS_LEN
    };
    enum OutputId
    {
        AUDIO_OUTPUT,
        OUTPUTS_LEN
    };

    // Constructor: configures the eight parameters (decay feedback, damping,
    // delay time, drive, dry/wet, output gain,
    // diffusion and space), the single audio input,
    // the single audio output and the input->output bypass.
    Reverb()
    {
        config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN);
        configParam(TIME_PARAM, 0.f, 0.995f, 0.5f, "Decay (Feedback)", "%", 0.f, 100.f);
        configParam(DAMP_PARAM, 0.f, 1.f, 0.5f, "Damping", " Hz", 40.f, 200.f); // cutoff = 200 * 40^damp
        configParam(DELAY_MS_PARAM, 0.f, 1000.f, 200.f, "Delay (halls: pre-delay x4)", " ms");
        configParam(DRIVE_PARAM, 0.f, 1.f, 0.f, "Drive", "%", 0.f, 100.f);
        configParam(MIX_PARAM, 0.f, 1.f, 0.5f, "Dry/Wet", "%", 0.f, 100.f);
        configParam(OUTPUT_GAIN_PARAM, 0.f, 3.f, 1.f, "Output Gain", "%", 0.f, 100.f);
        configParam(DIFFUSE_PARAM, 0.f, 1.f, 0.f, "Diffusion", "%", 0.f, 100.f);
        configSwitch(SPACE_PARAM, 0.f, 2.f, 0.f, "Space", {"Classic", "Theatre", "Cathedral"});
        configInput(AUDIO_INPUT, "Audio In");
        configOutput(AUDIO_OUTPUT, "Audio Out");
        configBypass(AUDIO_INPUT, AUDIO_OUTPUT);
    }

    int space()
    {
        return rack::math::clamp((int)std::round(params[SPACE_PARAM].getValue()), 0, 2);
    }

    void clearAudio()
    {
        std::fill(delayBuffer, delayBuffer + MAX_DELAY, 0.f);
        lowpass = 0.f;
        classicDiffuser.clear();
        hall.clear();
    }

    void onReset() override
    {
        clearAudio();
    }

    // Main audio callback: runs the selected engine, then drive, dry/wet,
    // output gain, tanh limiting and the scope/meter data.
    void process(const ProcessArgs &args) override
    {
        float in = inputs[AUDIO_INPUT].getVoltage();
        if (!std::isfinite(in))
            in = 0.f;
        float time = params[TIME_PARAM].getValue();
        float damp = params[DAMP_PARAM].getValue();
        float drive = params[DRIVE_PARAM].getValue();
        float mix = params[MIX_PARAM].getValue();
        float outGain = params[OUTPUT_GAIN_PARAM].getValue();
        float diffusion = params[DIFFUSE_PARAM].getValue();

        // Do not carry one space's tail into another.
        int mode = space();
        if (mode != lastSpace)
        {
            clearAudio();
            lastSpace = mode;
        }

        // Damping low‑pass coefficient
        float minFreq = 200.f;
        float maxFreq = 8000.f;
        float cutoff = minFreq * std::pow(maxFreq / minFreq, damp);
        float dampingCoeff = 1.f - std::exp(-2.f * M_PI * cutoff / args.sampleRate);
        dampingCoeff = rack::math::clamp(dampingCoeff, 0.f, 1.f);

        float wet;
        float dry = in;

        if (mode == CLASSIC)
        {
            // Delay line with linear interpolation
            float delayMs = params[DELAY_MS_PARAM].getValue();
            float delaySamplesFloat = delayMs * 0.001f * args.sampleRate;
            delaySamplesFloat = rack::math::clamp(delaySamplesFloat, 1.f, MAX_DELAY - 1.f);
            int delayInt = static_cast<int>(delaySamplesFloat);
            float frac = delaySamplesFloat - delayInt;

            int readPos0 = writePos - delayInt;
            if (readPos0 < 0)
                readPos0 += MAX_DELAY;
            int readPos1 = readPos0 - 1;
            if (readPos1 < 0)
                readPos1 += MAX_DELAY;

            float delayed0 = delayBuffer[readPos0];
            float delayed1 = delayBuffer[readPos1];
            float delayed = delayed0 + frac * (delayed1 - delayed0);

            lowpass += dampingCoeff * (delayed - lowpass);
            float filtered = lowpass;

            float feedbackIn = in + filtered * time;
            if (diffusion > 0.f)
                feedbackIn = classicDiffuser.process(feedbackIn, 0.7f * std::min(1.f, 2.f * diffusion),
                                                     0.25f + 0.75f * diffusion, args.sampleRate);
            delayBuffer[writePos] = std::tanh(feedbackIn);
            writePos = (writePos + 1) % MAX_DELAY;

            wet = filtered;
        }
        else
        {
            // Halls work on +/-1 (= +/-5 V), so dry and wet stay balanced.
            dry = in / 5.f;
            float preSec = params[DELAY_MS_PARAM].getValue() * 0.00025f;
            wet = hall.process(mode == THEATRE ? RV_THEATRE : RV_CATHEDRAL, dry,
                               time / 0.995f, dampingCoeff, diffusion, preSec, args.sampleRate);
        }

        if (drive > 0.f)
        {
            float driveAmount = drive * 4.f;
            float norm = 1.f / std::tanh(driveAmount);
            wet = std::tanh(driveAmount * wet) * norm;
        }

        float mixed = (1.f - mix) * dry + mix * wet;
        float out = 5.f * std::tanh(mixed * outGain);

        outputs[AUDIO_OUTPUT].setVoltage(out);

        // ---- display data ----
        float decayRate = 1.f - 4.f * args.sampleTime;
        peakOut = std::max(std::fabs(out), peakOut * decayRate);

        if (scopeCount == 0)
            scopeBMin = scopeBMax = out;
        else
        {
            scopeBMin = std::min(scopeBMin, out);
            scopeBMax = std::max(scopeBMax, out);
        }
        int bucket = std::max(1, (int)(args.sampleRate * 0.0025f));
        if (++scopeCount >= bucket)
        {
            scopeCount = 0;
            scopeMin[scopeHead] = scopeBMin;
            scopeMax[scopeHead] = scopeBMax;
            scopeHead = (scopeHead + 1) % RV_SCOPE_N;
        }
    }
};

// ============================================================
// Layout constants (12 HP = 180 px wide)
//   display 150 x 56: header row, scope + meter; four rows of labelled knob cells;
//   an I/O row at the bottom
// ============================================================
static const float RV_PANEL_W = RACK_GRID_WIDTH * 12; // 180
static const float RV_PANEL_H = RACK_GRID_HEIGHT;     // 380

static const float RV_DISP_W = 150.f;
static const float RV_DISP_H = 56.f;
static const float RV_DISP_X = (RV_PANEL_W - RV_DISP_W) / 2.f;
static const float RV_DISP_Y = 34.f;
// scope plot (display-local) and meter column
static const float RV_PLOT_X = 8.f, RV_PLOT_Y = 17.f, RV_PLOT_W = 122.f, RV_PLOT_H = 34.f;
static const float RV_METER_X = 136.f, RV_METER_W = 6.f;

static const float RV_CELL_W = 76.f;
static const float RV_CELL_H = 49.f;
static const float RV_ROW_TOP[4] = {96.f, 147.f, 198.f, 249.f};
static const float RV_COL[2] = {45.f, 135.f};
// Returns the knob centre y for control row `row` (0..3), 31 px below the
// cell's top edge.
static float rvKnobY(int row) { return RV_ROW_TOP[row] + 31.f; }

static const float RV_IO_SEC_Y = 306.f;
static const float RV_IO_TOP = 314.f;
static const float RV_IO_H = 42.f;
// Returns the jack centre y for the I/O row, 28 px below the cell's top edge.
static float rvPortY() { return RV_IO_TOP + 28.f; }

// ============================================================
// Panel + display (anonymous namespace)
// ============================================================
namespace
{
    namespace ag = agmm;

    // Cell table: 8 controls, 2 columns x 4 rows
    // Metadata for one knob cell: display name plus the module parameter ID.
    struct RvCellDef
    {
        const char *name;
        int param;
    };
    const RvCellDef RV_CELLS[8] = {
        {"DECAY", Reverb::TIME_PARAM},
        {"DAMP", Reverb::DAMP_PARAM},
        {"DELAY", Reverb::DELAY_MS_PARAM},
        {"DRIVE", Reverb::DRIVE_PARAM},
        {"MIX", Reverb::MIX_PARAM},
        {"GAIN", Reverb::OUTPUT_GAIN_PARAM},
        {"DIFFUSE", Reverb::DIFFUSE_PARAM},
        {"SPACE", Reverb::SPACE_PARAM},
    };

    // ------------------------------------------------------------
    // Panel background
    // ------------------------------------------------------------
    // Static artwork: base panel, display bezel, the eight knob cells (2x4)
    // and the I/O row with its INPUT/OUTPUT cells (output tinted).
    struct RvPanelBackground : TransparentWidget
    {
        RvPanelBackground() { box.size = Vec(RV_PANEL_W, RV_PANEL_H); }

        // Draws all static panel art: base panel, bezel, the eight knob cells,
        // the I/O section header and its two jack cells.
        void draw(const DrawArgs &args) override
        {
            NVGcontext *vg = args.vg;

            ag::panelBase(vg, RV_PANEL_W, RV_PANEL_H, "REVERB");
            ag::bezel(vg, RV_DISP_X, RV_DISP_Y, RV_DISP_W, RV_DISP_H);

            // Control cells: name on top, knob below
            for (int i = 0; i < 8; ++i)
                ag::cell(vg, RV_COL[i % 2], RV_ROW_TOP[i / 2], RV_CELL_W, RV_CELL_H, RV_CELLS[i].name);

            // I/O row (output tinted)
            ag::sectionHeader(vg, RV_PANEL_W, RV_IO_SEC_Y, "I / O", 14.f);
            ag::cell(vg, RV_COL[0], RV_IO_TOP, RV_CELL_W, RV_IO_H, "INPUT");
            ag::cell(vg, RV_COL[1], RV_IO_TOP, RV_CELL_W, RV_IO_H, "OUTPUT", true);

            Widget::draw(args);
        }
    };

    // ------------------------------------------------------------
    // Scope display + single mono level meter
    // ------------------------------------------------------------
    // Live display: draws the output min/max scope, a single mono level
    // meter and the DLY / MIX header readouts. Uses demo data when there is
    // no module (module browser).
    struct RvDisplayWidget : TransparentWidget
    {
        Reverb *module = nullptr;

        // Constructor: positions the widget under the display bezel.
        RvDisplayWidget(Reverb *m) : module(m)
        {
            box.pos = Vec(RV_DISP_X, RV_DISP_Y);
            box.size = Vec(RV_DISP_W, RV_DISP_H);
        }

        // Static layer: fills the screen, draws the header divider hairline,
        // the scope plot frame and its grid (quarter divisions plus a zero
        // line).
        void draw(const DrawArgs &args) override
        {
            NVGcontext *vg = args.vg;

            ag::screen(vg, 0.f, 0.f, RV_DISP_W, RV_DISP_H);

            // header hairline: the DLY / MIX readouts live above it
            nvgBeginPath(vg);
            nvgMoveTo(vg, 6.f, 14.5f);
            nvgLineTo(vg, RV_DISP_W - 6.f, 14.5f);
            nvgStrokeColor(vg, nvgRGBA(0x3d, 0xe0, 0xff, 40));
            nvgStrokeWidth(vg, 1.f);
            nvgStroke(vg);

            ag::plotFrame(vg, RV_PLOT_X, RV_PLOT_Y, RV_PLOT_W, RV_PLOT_H);

            // Grid: quarters across, zero line
            nvgBeginPath(vg);
            for (int k = 1; k < 4; ++k)
            {
                float x = RV_PLOT_X + std::floor(RV_PLOT_W * k / 4.f) + 0.5f;
                nvgMoveTo(vg, x, RV_PLOT_Y);
                nvgLineTo(vg, x, RV_PLOT_Y + RV_PLOT_H);
            }
            nvgMoveTo(vg, RV_PLOT_X, RV_PLOT_Y + RV_PLOT_H / 2.f + 0.5f);
            nvgLineTo(vg, RV_PLOT_X + RV_PLOT_W, RV_PLOT_Y + RV_PLOT_H / 2.f + 0.5f);
            nvgStrokeColor(vg, nvgRGBA(0x3d, 0xe0, 0xff, 16));
            nvgStrokeWidth(vg, 1.f);
            nvgStroke(vg);

            Widget::draw(args);
        }

        // Layer-1 overlay: draws the output min/max scope from the module's
        // ring buffer (or a demo shape), the mono level meter and the DLY /
        // MIX header readouts.
        void drawLayer(const DrawArgs &args, int layer) override
        {
            if (layer != 1)
            {
                Widget::drawLayer(args, layer);
                return;
            }
            NVGcontext *vg = args.vg;

            const float mid = RV_PLOT_H / 2.f;
            const float amp = mid - 2.f;
            const float sw = RV_PLOT_W;
            const float colW = sw / (float)RV_SCOPE_N;

            nvgSave(vg);
            nvgTranslate(vg, RV_PLOT_X, RV_PLOT_Y);
            nvgScissor(vg, 0, 0, sw, RV_PLOT_H);
            nvgBeginPath(vg);
            for (int i = 0; i < RV_SCOPE_N; ++i)
            {
                float vmin, vmax;
                if (module)
                {
                    int idx = (module->scopeHead + i) % RV_SCOPE_N;
                    vmin = module->scopeMin[idx];
                    vmax = module->scopeMax[idx];
                }
                else
                {
                    float t = (float)i / RV_SCOPE_N;
                    float e = 3.5f * std::exp(-3.f * t) * (0.6f + 0.4f * std::sin(t * 90.f));
                    vmax = e;
                    vmin = -e;
                }
                float y0 = mid - std::min(std::max(vmax / 5.f, -1.f), 1.f) * amp;
                float y1 = mid - std::min(std::max(vmin / 5.f, -1.f), 1.f) * amp;
                float h = std::max(y1 - y0, 1.f);
                nvgRect(vg, i * colW, y0, std::max(colW - 0.4f, 1.f), h);
            }
            nvgFillColor(vg, ag::bright());
            nvgFill(vg);
            nvgRestore(vg);

            // Mono level meter (right of the scope)
            float peak = module ? module->peakOut : 2.4f;
            ag::meter(vg, RV_METER_X, RV_PLOT_Y, RV_METER_W, RV_PLOT_H, std::min(peak / 5.f, 1.f));

            // Header readouts
            char buf[32];
            float dly = module ? module->params[Reverb::DELAY_MS_PARAM].getValue() : 200.f;
            float mx = module ? module->params[Reverb::MIX_PARAM].getValue() : 0.5f;
            int mode = module ? module->space() : Reverb::CLASSIC;
            if (mode == Reverb::CLASSIC)
                snprintf(buf, sizeof(buf), "DLY %3.0fMS", dly);
            else
                snprintf(buf, sizeof(buf), "PRE %3.0fMS", dly * 0.25f);
            ag::text(vg, 8.f, 7.f, buf, 7.f, ag::accent(), ag::ALIGN_L, 0.5f);
            snprintf(buf, sizeof(buf), "MIX %3.0f%%", mx * 100.f);
            ag::text(vg, RV_DISP_W - 8.f, 7.f, buf, 7.f, ag::accent(), ag::ALIGN_R, 0.5f);

            static const char *SPACE_NAMES[3] = {"CLASSIC", "THEATRE", "CATHEDRAL"};
            ag::text(vg, 58.f, 7.f, SPACE_NAMES[mode], 7.f, ag::bright(), ag::ALIGN_L, 0.5f);

            Widget::drawLayer(args, layer);
        }
    };

} // namespace

// ============================================================
// Widget: adds the static panel, screws, the live display, the eight knobs
// (2x4 grid) and the input/output jacks.
// ============================================================
struct ReverbWidget : ModuleWidget
{
    // Builds the widget tree: static background, screws, display, the eight
    // knobs positioned from the RV_CELLS table, and the input/output jacks.
    ReverbWidget(Reverb *module)
    {
        setModule(module);
        
        box.size = Vec(RV_PANEL_W, RV_PANEL_H);

        addChild(new RvPanelBackground());

        addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, box.size.y - RACK_GRID_WIDTH)));
        addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, box.size.y - RACK_GRID_WIDTH)));

        addChild(new RvDisplayWidget(module));

        // 8 knobs: 2 columns x 4 rows, knob 31 px below each cell's top edge
        for (int i = 0; i < 8; ++i)
        {
            int row = i / 2, col = i % 2;
            addParam(createParamCentered<RoundBlackKnob>(Vec(RV_COL[col], rvKnobY(row)), module, RV_CELLS[i].param));
        }

        // I/O jacks: input left, output right
        addInput(createInputCentered<DarkPJ301MPort>(Vec(RV_COL[0], rvPortY()), module, Reverb::AUDIO_INPUT));
        addOutput(createOutputCentered<DarkPJ301MPort>(Vec(RV_COL[1], rvPortY()), module, Reverb::AUDIO_OUTPUT));
        agmm::addKnobArcs(this, 1.f);
    }

    void appendContextMenu(Menu *menu) override
    {
        agmm::addYouTubeLink(menu); // adds "Visit my youtube channel!"
        agmm::addGitLink(menu); // adds "Visit my git repo!"
        // ... your other menu items ...
    }
};

Model *modelReverb = createModel<Reverb, ReverbWidget>("Reverb");