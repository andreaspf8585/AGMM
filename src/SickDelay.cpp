#include "YouTubeLoad.hpp"
#include "GitLoad.hpp"
#include "plugin.hpp"
#include "agmm_ui.hpp"
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <vector>
#include <algorithm>
#include "Knob_arcs.hpp"

// ============================================================================
// SickDelay  (Plateau-style plate reverb)
// ============================================================================
//
// OVERVIEW
// --------
// SickDelay is now a 20 HP stereo plate reverb built on the same algorithm as
// the Plateau module: Jon Dattorro's 1997 "figure-eight" plate reverb. The
// signal path is:
//
//   L + R -> DC block -> input low/high damp (HP + LP) -> pre-delay
//         -> 4 input all-pass diffusers (optional, "DIFF IN")
//         -> two cross-coupled tank halves, each:
//              all-pass (modulated) -> delay -> high/low damp -> all-pass
//              (modulated) -> delay, with the decay gain in the loop
//         -> 7 output taps per side -> DC block -> wet L / R
//   out = dry * input + wet * reverb
//
// Controls (all of Plateau's):
//   DRY, WET, PRE-DLY, SIZE, DECAY, DIFFUSE, IN LOW / IN HIGH damp,
//   RV LOW / RV HIGH damp (tank), MOD SPD / DEPTH / SHAPE, TUNED mode,
//   DIFF IN (input diffusion on/off), FREEZE (infinite hold, switch or gate)
//   and CLEAR (4 ms fade-out, wipe, fade-in; button or gate).
// Extra CV inputs (10 V = full range, added to the knob): pre-delay, size,
// diffusion, decay, mod speed, mod depth and wet.
//
// A 270x84 display shows the input level (dim) and the reverb output (bright)
// as a scrolling history, L/R output meters, the pre-delay, size, an
// estimated RT60 and the active state chips.
//
// The DSP is a port of the attached Plateau clone, with the sample-rate
// handling fixed (filters and LFOs follow the engine sample rate, buffers
// are sized for the full SIZE range and all parameters are re-applied after a
// sample-rate change). It lives in namespace sickplate so its class names
// cannot clash with other module files.
//
// File structure:
//   1. sickplate:: DSP (delay, all-pass, one-pole filters, LFO, tank, reverb).
//   2. Layout constants (20 HP = 300x380 px).
//   3. SickDelay module: controls -> reverb, freeze/clear, display data.
//   4. Anonymous-namespace UI: SDPanel (static art) and SDDisplay.
//   5. SickDelayWidget and model registration.
// ============================================================================

// ============================================================================
// DSP (ported from the Plateau / Dattorro reverb)
// ============================================================================
namespace sickplate
{
    static const double kDattorroRate = 29761.0;
    static const double kTau = 6.283185307179586;

    static inline double pitchToHz(double pitch) { return 440.0 * std::pow(2.0, pitch - 5.0); }
    static inline double scaleRange(double a, double inMin, double inMax, double outMin, double outMax)
    {
        return (a - inMin) / (inMax - inMin) * (outMax - outMin) + outMin;
    }

    // ------------------------------------------------------------------
    // Linear-interpolating delay line with sample taps
    // ------------------------------------------------------------------
    class InterpDelay
    {
    public:
        double input = 0.0;
        double output = 0.0;

        InterpDelay() { resize(2); }

        // Re-allocates the buffer (zeroed) and resets the delay time.
        void resize(int64_t len)
        {
            if (len < 2)
                len = 2;
            buf.assign((size_t)len, 0.0);
            length = len;
            wp = 0;
            cur = 0;
            err = 0.0;
            input = output = 0.0;
        }

        // Writes `input`, reads `output` at the current delay.
        void process()
        {
            buf[(size_t)wp] = input;
            int64_t rp = wp - cur;
            if (rp < 0)
                rp += length;
            if (++wp == length)
                wp = 0;
            int64_t up = rp - 1;
            if (up < 0)
                up += length;
            output = buf[(size_t)rp] + err * (buf[(size_t)up] - buf[(size_t)rp]);
        }

        // Sample written i samples ago.
        double tap(int64_t i) const
        {
            if (i >= length)
                i = length - 1;
            if (i < 0)
                i = 0;
            int64_t j = wp - i;
            if (j < 0)
                j += length;
            return buf[(size_t)j];
        }

        void setDelayTime(double t)
        {
            if (t >= (double)length)
                t = (double)(length - 1);
            if (t < 0.0)
                t = 0.0;
            cur = (int64_t)t;
            err = t - (double)cur;
        }

        void clear()
        {
            std::fill(buf.begin(), buf.end(), 0.0);
            input = output = 0.0;
        }

    private:
        std::vector<double> buf;
        int64_t length = 2, wp = 0, cur = 0;
        double err = 0.0;
    };

    // ------------------------------------------------------------------
    // Schroeder all-pass built on InterpDelay
    // ------------------------------------------------------------------
    class Allpass
    {
    public:
        double input = 0.0, output = 0.0, gain = 0.0;
        InterpDelay delay;

        void resize(int64_t len)
        {
            delay.resize(len);
            input = output = 0.0;
        }

        double process()
        {
            double sum = input + delay.output * gain;
            output = delay.output - sum * gain;
            delay.input = sum;
            delay.process();
            return output;
        }

        void clear()
        {
            input = output = 0.0;
            delay.clear();
        }
    };

    // ------------------------------------------------------------------
    // One-pole low-pass / high-pass
    // ------------------------------------------------------------------
    class OnePoleLP
    {
    public:
        double input = 0.0, output = 0.0;

        void setSampleRate(double sr)
        {
            sampleRate = sr;
            double f = cutoff;
            cutoff = -1.0;
            setCutoff(f > 0.0 ? f : 22000.0);
        }
        void setCutoff(double f)
        {
            double mx = sampleRate * 0.5 - 1.0;
            if (f > mx)
                f = mx;
            if (f < 1.0)
                f = 1.0;
            if (f == cutoff)
                return;
            cutoff = f;
            b = std::exp(-kTau * f / sampleRate);
            a = 1.0 - b;
        }
        double process()
        {
            z = a * input + z * b;
            output = z;
            return output;
        }
        void clear() { input = output = z = 0.0; }

    private:
        double sampleRate = 44100.0, cutoff = -1.0, a = 1.0, b = 0.0, z = 0.0;
    };

    class OnePoleHP
    {
    public:
        double input = 0.0, output = 0.0;

        void setSampleRate(double sr)
        {
            sampleRate = sr;
            double f = cutoff;
            cutoff = -1.0;
            setCutoff(f > 0.0 ? f : 10.0);
            clear();
        }
        void setCutoff(double f)
        {
            double mx = sampleRate * 0.5 - 1.0;
            if (f > mx)
                f = mx;
            if (f < 1.0)
                f = 1.0;
            if (f == cutoff)
                return;
            cutoff = f;
            b1 = std::exp(-kTau * f / sampleRate);
            a0 = (1.0 + b1) * 0.5;
            a1 = -a0;
        }
        double process()
        {
            x0 = input;
            y0 = a0 * x0 + a1 * x1 + b1 * y1;
            y1 = y0;
            x1 = x0;
            output = y0;
            return y0;
        }
        void clear() { input = output = x0 = x1 = y0 = y1 = 0.0; }

    private:
        double sampleRate = 44100.0, cutoff = -1.0;
        double x0 = 0, x1 = 0, y0 = 0, y1 = 0, a0 = 0, a1 = 0, b1 = 0;
    };

    // ------------------------------------------------------------------
    // Tri/saw LFO with adjustable reversal point (modulation shape)
    // ------------------------------------------------------------------
    class TriSawLFO
    {
    public:
        void setSampleRate(double sr)
        {
            sampleRate = sr;
            stepSize = frequency / sampleRate;
        }
        void setFrequency(double f)
        {
            frequency = f;
            stepSize = frequency / sampleRate;
        }
        void setRevPoint(double r)
        {
            revPoint = r < 0.0001 ? 0.0001 : (r > 0.999 ? 0.999 : r);
            riseRate = 1.0 / revPoint;
            fallRate = -1.0 / (1.0 - revPoint);
        }
        double process()
        {
            if (step > 1.0)
            {
                step -= 1.0;
                rising = true;
            }
            if (step >= revPoint)
                rising = false;
            double out = rising ? step * riseRate : step * fallRate - fallRate;
            step += stepSize;
            return out * 2.0 - 1.0;
        }

    private:
        double sampleRate = 44100.0, frequency = 1.0, stepSize = 1.0 / 44100.0;
        double revPoint = 0.5, riseRate = 2.0, fallRate = -2.0, step = 0.0;
        bool rising = true;
    };

    // ------------------------------------------------------------------
    // Dattorro tank (the two cross-coupled halves)
    // ------------------------------------------------------------------
    static const double kLApf1 = 672.0, kLDelay1 = 4453.0, kLApf2 = 1800.0, kLDelay2 = 3720.0;
    static const double kRApf1 = 908.0, kRDelay1 = 4217.0, kRApf2 = 2656.0, kRDelay2 = 3163.0;
    static const long kTapBase[7] = {266, 2974, 1913, 1996, 1990, 187, 1066};
    static const double kLfoBaseHz[4] = {0.10, 0.15, 0.12, 0.18};
    static const double kLfoMaxExcursion = 16.0;
    static const double kMaxDiffusion = 0.7;

    class Tank
    {
    public:
        // (Re)allocates everything for the given sample rate and re-applies the stored parameters.
        void init(double sr, double maxTimeScale, double lfoPadding)
        {
            sampleRate = sr;
            srScale = sr / kDattorroRate;
            long maxTap = 0;
            for (int i = 0; i < 7; ++i)
            {
                tap[i] = (long)((double)kTapBase[i] * srScale);
                maxTap = std::max(maxTap, tap[i]);
            }
            auto maxTime = [&](double t) -> int64_t {
                return (int64_t)(srScale * (t * maxTimeScale + (double)maxTap + lfoPadding)) + 4;
            };
            lApf1.resize(maxTime(kLApf1));
            lDelay1.resize(maxTime(kLDelay1));
            lApf2.resize(maxTime(kLApf2));
            lDelay2.resize(maxTime(kLDelay2));
            rApf1.resize(maxTime(kRApf1));
            rDelay1.resize(maxTime(kRDelay1));
            rApf2.resize(maxTime(kRApf2));
            rDelay2.resize(maxTime(kRDelay2));

            fadeStep = 1.0 / sr;
            lOutDC.setSampleRate(sr);
            rOutDC.setSampleRate(sr);
            lOutDC.setCutoff(20.0);
            rOutDC.setCutoff(20.0);
            lHigh.setSampleRate(sr);
            rHigh.setSampleRate(sr);
            lLow.setSampleRate(sr);
            rLow.setSampleRate(sr);
            for (int i = 0; i < 4; ++i)
            {
                lfo[i].setSampleRate(sr);
                lfo[i].setRevPoint(modShape);
                lfo[i].setFrequency(kLfoBaseHz[i] * modSpeed);
            }
            setTimeScale(timeScale);
            setDiffusion(diffusion);
            setModDepth(modDepth);
            setHighCut(highCut);
            setLowCut(lowCut);
            clear();
        }

        void process(double leftIn, double rightIn, double *leftOut, double *rightOut)
        {
            lApf1.delay.setDelayTime(lfo[0].process() * lfoExcursion + sLApf1);
            lApf2.delay.setDelayTime(lfo[1].process() * lfoExcursion + sLApf2);
            rApf1.delay.setDelayTime(lfo[2].process() * lfoExcursion + sRApf1);
            rApf2.delay.setDelayTime(lfo[3].process() * lfoExcursion + sRApf2);

            double decay = frozen ? 1.0 : decayParam;

            leftSum += leftIn;
            rightSum += rightIn;

            lApf1.input = leftSum;
            lDelay1.input = lApf1.process();
            lDelay1.process();
            lHigh.input = lDelay1.output;
            lLow.input = lHigh.process();
            lApf2.input = (lDelay1.output * (1.0 - fade) + lLow.process() * fade) * decay;
            lDelay2.input = lApf2.process();
            lDelay2.process();

            rApf1.input = rightSum;
            rDelay1.input = rApf1.process();
            rDelay1.process();
            rHigh.input = rDelay1.output;
            rLow.input = rHigh.process();
            rApf2.input = (rDelay1.output * (1.0 - fade) + rLow.process() * fade) * decay;
            rDelay2.input = rApf2.process();
            rDelay2.process();

            rightSum = lDelay2.output * decay;
            leftSum = rDelay2.output * decay;

            lOutDC.input = lApf1.output;
            lOutDC.input += lDelay1.tap(tap[0]);
            lOutDC.input += lDelay1.tap(tap[1]);
            lOutDC.input -= lApf2.delay.tap(tap[2]);
            lOutDC.input += lDelay2.tap(tap[3]);
            lOutDC.input -= rDelay1.tap(tap[4]);
            lOutDC.input -= rApf2.delay.tap(tap[5]);
            lOutDC.input -= rDelay2.tap(tap[6]);

            rOutDC.input = rApf1.output;
            rOutDC.input += rDelay1.tap(tap[0]);
            rOutDC.input += rDelay1.tap(tap[1]);
            rOutDC.input -= rApf2.delay.tap(tap[2]);
            rOutDC.input += rDelay2.tap(tap[3]);
            rOutDC.input -= lDelay1.tap(tap[4]);
            rOutDC.input -= lApf2.delay.tap(tap[5]);
            rOutDC.input -= lDelay2.tap(tap[6]);

            *leftOut = lOutDC.process() * 0.5;
            *rightOut = rOutDC.process() * 0.5;

            fade += fadeStep * fadeDir;
            fade = fade < 0.0 ? 0.0 : (fade > 1.0 ? 1.0 : fade);
        }

        // Freeze holds the tank at unity gain and bypasses the damping filters over ~1 s.
        void freeze(bool f)
        {
            frozen = f;
            fadeDir = f ? -1.0 : 1.0;
        }

        void setTimeScale(double ts)
        {
            timeScale = ts < 0.0001 ? 0.0001 : ts;
            double s = timeScale * srScale;
            sLApf1 = kLApf1 * s;
            sLApf2 = kLApf2 * s;
            sRApf1 = kRApf1 * s;
            sRApf2 = kRApf2 * s;
            lDelay1.setDelayTime(kLDelay1 * s);
            lDelay2.setDelayTime(kLDelay2 * s);
            rDelay1.setDelayTime(kRDelay1 * s);
            rDelay2.setDelayTime(kRDelay2 * s);
        }
        void setDecay(double d) { decayParam = d > 1.0 ? 1.0 : (d < 0.0 ? 0.0 : d); }
        void setModSpeed(double m)
        {
            modSpeed = m;
            for (int i = 0; i < 4; ++i)
                lfo[i].setFrequency(kLfoBaseHz[i] * m);
        }
        void setModDepth(double d)
        {
            modDepth = d;
            lfoExcursion = d * kLfoMaxExcursion * srScale;
        }
        void setModShape(double s)
        {
            modShape = s;
            for (int i = 0; i < 4; ++i)
                lfo[i].setRevPoint(s);
        }
        void setHighCut(double f)
        {
            highCut = f;
            lHigh.setCutoff(f);
            rHigh.setCutoff(f);
        }
        void setLowCut(double f)
        {
            lowCut = f;
            lLow.setCutoff(f);
            rLow.setCutoff(f);
        }
        void setDiffusion(double d)
        {
            diffusion = d;
            double g = scaleRange(d, 0.0, 10.0, 0.0, kMaxDiffusion);
            lApf1.gain = -g;
            lApf2.gain = g;
            rApf1.gain = -g;
            rApf2.gain = g;
        }
        double getTimeScale() const { return timeScale; }

        void clear()
        {
            lApf1.clear();
            lDelay1.clear();
            lHigh.clear();
            lLow.clear();
            lApf2.clear();
            lDelay2.clear();
            rApf1.clear();
            rDelay1.clear();
            rHigh.clear();
            rLow.clear();
            rApf2.clear();
            rDelay2.clear();
            lOutDC.clear();
            rOutDC.clear();
            leftSum = rightSum = 0.0;
        }

    private:
        double sampleRate = 44100.0, srScale = 44100.0 / kDattorroRate;
        long tap[7] = {};
        double sLApf1 = kLApf1, sLApf2 = kLApf2, sRApf1 = kRApf1, sRApf2 = kRApf2;
        double timeScale = 1.0, modDepth = 0.0, modSpeed = 1.0, modShape = 0.5, lfoExcursion = 0.0;
        double decayParam = 0.0, diffusion = 10.0, highCut = 14000.0, lowCut = 14.0;
        bool frozen = false;
        double fade = 1.0, fadeStep = 1.0 / 44100.0, fadeDir = 1.0;
        double leftSum = 0.0, rightSum = 0.0;

        TriSawLFO lfo[4];
        Allpass lApf1, lApf2, rApf1, rApf2;
        InterpDelay lDelay1, lDelay2, rDelay1, rDelay2;
        OnePoleLP lHigh, rHigh;
        OnePoleHP lLow, rLow, lOutDC, rOutDC;
    };

    // ------------------------------------------------------------------
    // Full reverb: input conditioning + pre-delay + input diffusion + tank
    // ------------------------------------------------------------------
    class Dattorro
    {
    public:
        // (Re)allocates for the given sample rate. Parameters stored here are re-applied.
        void init(double sr)
        {
            sampleRate = sr;
            scaleF = sr / kDattorroRate;
            preDelay.resize((int64_t)(0.5 * sr) + 8);
            setPreDelay(preDelayTime);

            const long t[4] = {141, 107, 379, 277};
            Allpass *apf[4] = {&inApf1, &inApf2, &inApf3, &inApf4};
            const double g[4] = {0.75, 0.75, 0.625, 0.625};
            for (int i = 0; i < 4; ++i)
            {
                apf[i]->resize((int64_t)(8.0 * (double)t[i] * scaleF) + 4);
                apf[i]->delay.setDelayTime((double)t[i] * scaleF);
                apf[i]->gain = g[i];
            }

            lDC.setSampleRate(sr);
            rDC.setSampleRate(sr);
            lDC.setCutoff(20.0);
            rDC.setCutoff(20.0);
            inputLpf.setSampleRate(sr);
            inputHpf.setSampleRate(sr);
            tank.init(sr, 4.0, kLfoMaxExcursion);
            clear();
        }

        void process(double l, double r)
        {
            lDC.input = l;
            rDC.input = r;
            inputLpf.setCutoff(inputHighCut);
            inputHpf.setCutoff(inputLowCut);
            inputLpf.input = lDC.process() + rDC.process();
            inputHpf.input = inputLpf.process();
            inputHpf.process();
            preDelay.input = inputHpf.output;
            preDelay.process();
            inApf1.input = preDelay.output;
            inApf2.input = inApf1.process();
            inApf3.input = inApf2.process();
            inApf4.input = inApf3.process();
            double feed = preDelay.output * (1.0 - diffuseInput) + inApf4.process() * diffuseInput;
            tank.process(feed, feed, &leftOut, &rightOut);
        }

        void clear()
        {
            lDC.clear();
            rDC.clear();
            inputLpf.clear();
            inputHpf.clear();
            preDelay.clear();
            inApf1.clear();
            inApf2.clear();
            inApf3.clear();
            inApf4.clear();
            tank.clear();
            leftOut = rightOut = 0.0;
        }

        void setPreDelay(double seconds)
        {
            preDelayTime = seconds;
            preDelay.setDelayTime(seconds * sampleRate);
        }
        void setTimeScale(double ts) { tank.setTimeScale(ts < 0.0001 ? 0.0001 : ts); }
        void freeze(bool f) { tank.freeze(f); }
        void setInputLowCutPitch(double pitch) { inputLowCut = pitchToHz(pitch); }
        void setInputHighCutPitch(double pitch) { inputHighCut = pitchToHz(pitch); }
        void enableInputDiffusion(bool e) { diffuseInput = e ? 1.0 : 0.0; }
        void setDecay(double d) { tank.setDecay(d); }
        void setTankDiffusion(double d) { tank.setDiffusion(d); }
        void setTankHighCutPitch(double pitch) { tank.setHighCut(pitchToHz(pitch)); }
        void setTankLowCutPitch(double pitch) { tank.setLowCut(pitchToHz(pitch)); }
        void setTankModSpeed(double s) { tank.setModSpeed(s); }
        void setTankModDepth(double d) { tank.setModDepth(d); }
        void setTankModShape(double s) { tank.setModShape(s); }

        double getLeftOutput() const { return leftOut; }
        double getRightOutput() const { return rightOut; }

    private:
        double sampleRate = 44100.0, scaleF = 44100.0 / kDattorroRate;
        double preDelayTime = 0.0, inputLowCut = 14.0, inputHighCut = 14000.0, diffuseInput = 1.0;
        double leftOut = 0.0, rightOut = 0.0;
        OnePoleHP lDC, rDC, inputHpf;
        OnePoleLP inputLpf;
        InterpDelay preDelay;
        Allpass inApf1, inApf2, inApf3, inApf4;
        Tank tank;
    };
} // namespace sickplate

// ------------------------------------------------------------
// Layout constants
// ------------------------------------------------------------
static const int SD_BINS = 118;                 // display history bins, 2 px each
static const float SD_W = RACK_GRID_WIDTH * 20; // 300
static const float SD_H = RACK_GRID_HEIGHT;     // 380

// Display (270 x 84): header row, 236 x 36 history plot, axis row, chip row
static const float SD_DX = 15.f, SD_DY = 30.f, SD_DW = 270.f, SD_DH = 84.f;
static const float SD_TX0 = 12.f, SD_TY0 = 18.f, SD_TW = 236.f, SD_TH = 36.f;
static const float SD_BIN_SEC = 0.03f; // 30 ms per history bin (about 3.5 s shown)

// Control grid: 6 columns x 5 rows of 45 x 46 px cells (label at the top, knob/jack at +30)
static const float SD_COL[6] = {37.5f, 82.5f, 127.5f, 172.5f, 217.5f, 262.5f};
static const float SD_CELL_W = 45.f;
static const float SD_CELL_H = 46.f;
static const float SD_ROW[5] = {118.f, 166.f, 214.f, 262.f, 310.f};
// Returns the knob / jack centre y for grid row `row` (0..4).
static float sdCy(int row) { return SD_ROW[row] + 30.f; }

// ============================================================================
// Module
// ============================================================================
// Dattorro plate reverb with Plateau's full control set, CV inputs, freeze
// and clear.
struct SickDelay : Module
{
    enum ParamId
    {
        DRY_PARAM,
        WET_PARAM,
        PREDELAY_PARAM,
        IN_LOW_PARAM,  // input low damp   (10 = off)
        IN_HIGH_PARAM, // input high damp  (10 = off)
        SIZE_PARAM,
        DIFFUSION_PARAM,
        DECAY_PARAM,
        REV_LOW_PARAM,  // reverb low damp  (10 = off)
        REV_HIGH_PARAM, // reverb high damp (10 = off)
        MOD_SPEED_PARAM,
        MOD_DEPTH_PARAM,
        MOD_SHAPE_PARAM,
        FREEZE_SWITCH,
        CLEAR_BUTTON,
        TUNED_SWITCH,
        DIFFUSE_INPUT_SWITCH,
        PARAMS_LEN
    };
    enum InputId
    {
        LEFT_INPUT,
        RIGHT_INPUT,
        FREEZE_GATE_INPUT,
        CLEAR_GATE_INPUT,
        PREDELAY_CV_INPUT,
        SIZE_CV_INPUT,
        DIFFUSION_CV_INPUT,
        DECAY_CV_INPUT,
        MOD_SPEED_CV_INPUT,
        MOD_DEPTH_CV_INPUT,
        WET_CV_INPUT,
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
        TUNED_LIGHT,
        DIFFUSE_LIGHT,
        CLEAR_LIGHT,
        LIGHTS_LEN
    };

    sickplate::Dattorro reverb;
    double rvRate = 0.0;

    // Control refresh (every 8 samples) and change detection
    int ctrlCounter = 0;
    struct Cache
    {
        float v = -1e9f;
        bool changed(float n)
        {
            if (n == v)
                return false;
            v = n;
            return true;
        }
        void reset() { v = -1e9f; }
    };
    Cache cPre, cInLow, cInHigh, cTime, cDecay, cDiff, cRvLow, cRvHigh, cSpeed, cDepth, cShape, cDiffIn;
    float wetAmount = 0.5f;

    // Freeze / clear
    bool frozenState = false;
    dsp::SchmittTrigger clearTrigger;
    int clearState = 0; // 0 idle, 1 fading out, 2 fading in
    float clearGain = 1.f;

    // Display data (written by the audio thread, read by the UI thread;
    // a torn read is only cosmetic)
    float inBins[SD_BINS] = {};
    float outBins[SD_BINS] = {};
    int binWrite = 0, binCount = 0, binLen = 1440;
    float binIn = 0.f, binOut = 0.f;
    float meterL = 0.f, meterR = 0.f;
    float dispPreMs = 0.f, dispSizePct = 50.f, dispRt = 1.f; // dispRt < 0 = infinite
    float dispDepth = 0.f;
    bool dispFrozen = false, dispTuned = false, dispDiffuse = true, dispClearing = false;

    // Constructor: configures every parameter, input, output and light.
    SickDelay()
    {
        config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN, LIGHTS_LEN);
        configParam(DRY_PARAM, 0.f, 1.f, 1.f, "Dry", "%", 0.f, 100.f);
        configParam(WET_PARAM, 0.f, 1.f, 0.5f, "Wet", "%", 0.f, 100.f);
        configParam(PREDELAY_PARAM, 0.f, 0.5f, 0.f, "Pre-delay", " ms", 0.f, 1000.f);
        // damp knobs: 10 = no damping; the displayed value is the filter frequency
        configParam(IN_LOW_PARAM, 0.f, 10.f, 10.f, "Input low damp (low-cut)", " Hz", 0.5f, 14080.f);
        configParam(IN_HIGH_PARAM, 0.f, 10.f, 10.f, "Input high damp (high-cut)", " Hz", 2.f, 13.75f);
        configParam(SIZE_PARAM, 0.f, 1.f, 0.5f, "Size", "%", 0.f, 100.f);
        configParam(DIFFUSION_PARAM, 0.f, 10.f, 10.f, "Diffusion", "", 0.f, 1.f);
        configParam(DECAY_PARAM, 0.1f, 0.9999f, 0.7f, "Decay", "%", 0.f, 100.f);
        configParam(REV_LOW_PARAM, 0.f, 10.f, 10.f, "Reverb low damp (low-cut)", " Hz", 0.5f, 14080.f);
        configParam(REV_HIGH_PARAM, 0.f, 10.f, 10.f, "Reverb high damp (high-cut)", " Hz", 2.f, 13.75f);
        configParam(MOD_SPEED_PARAM, 0.f, 1.f, 0.f, "Modulation speed", "%", 0.f, 100.f);
        configParam(MOD_DEPTH_PARAM, 0.f, 16.f, 0.5f, "Modulation depth", "", 0.f, 1.f);
        configParam(MOD_SHAPE_PARAM, 0.f, 1.f, 0.5f, "Modulation shape", "%", 0.f, 100.f);
        configSwitch(FREEZE_SWITCH, 0.f, 1.f, 0.f, "Freeze", {"Off", "On"});
        configButton(CLEAR_BUTTON, "Clear");
        configSwitch(TUNED_SWITCH, 0.f, 1.f, 0.f, "Tuned mode (tiny, pitched sizes)", {"Off", "On"});
        configSwitch(DIFFUSE_INPUT_SWITCH, 0.f, 1.f, 1.f, "Diffuse input", {"Off", "On"});

        configInput(LEFT_INPUT, "Left (mono if the right input is empty)");
        configInput(RIGHT_INPUT, "Right");
        configInput(FREEZE_GATE_INPUT, "Freeze gate");
        configInput(CLEAR_GATE_INPUT, "Clear gate");
        configInput(PREDELAY_CV_INPUT, "Pre-delay CV (10 V = full range)");
        configInput(SIZE_CV_INPUT, "Size CV (10 V = full range)");
        configInput(DIFFUSION_CV_INPUT, "Diffusion CV (10 V = full range)");
        configInput(DECAY_CV_INPUT, "Decay CV (10 V = full range)");
        configInput(MOD_SPEED_CV_INPUT, "Modulation speed CV (10 V = full range)");
        configInput(MOD_DEPTH_CV_INPUT, "Modulation depth CV (10 V = full range)");
        configInput(WET_CV_INPUT, "Wet CV (10 V = full range)");
        configOutput(OUT_L_OUTPUT, "Left");
        configOutput(OUT_R_OUTPUT, "Right");
        configBypass(LEFT_INPUT, OUT_L_OUTPUT);
        configBypass(RIGHT_INPUT, OUT_R_OUTPUT);

        configLight(FREEZE_LIGHT, "Freeze");
        configLight(TUNED_LIGHT, "Tuned mode");
        configLight(DIFFUSE_LIGHT, "Diffuse input");
        configLight(CLEAR_LIGHT, "Clear");

        initReverb(44100.0);
    }

    // Allocates the reverb for a sample rate and forces all controls to be re-applied.
    void initReverb(double sr)
    {
        reverb.init(sr);
        rvRate = sr;
        binLen = std::max(1, (int)(SD_BIN_SEC * sr));
        binCount = 0;
        clearState = 0;
        clearGain = 1.f;
        frozenState = false;
        Cache *all[] = {&cPre, &cInLow, &cInHigh, &cTime, &cDecay, &cDiff, &cRvLow, &cRvHigh, &cSpeed, &cDepth, &cShape, &cDiffIn};
        for (Cache *c : all)
            c->reset();
        ctrlCounter = 0;
    }

    void onSampleRateChange() override { initReverb(APP->engine->getSampleRate()); }

    // Rack reset hook: wipes the tails.
    void onReset(const ResetEvent &e) override
    {
        Module::onReset(e);
        reverb.clear();
    }

    // Reads the knobs and CVs and pushes changed values into the reverb.
    // 10 V on a CV input sweeps the full range of its knob.
    void updateControls()
    {
        auto cv = [&](int id) -> float { return inputs[id].isConnected() ? inputs[id].getVoltage() * 0.1f : 0.f; };

        float pre = clamp(params[PREDELAY_PARAM].getValue() + cv(PREDELAY_CV_INPUT) * 0.5f, 0.f, 0.5f);
        if (cPre.changed(pre))
            reverb.setPreDelay(pre);
        dispPreMs = pre * 1000.f;

        float inLow = params[IN_LOW_PARAM].getValue();
        if (cInLow.changed(inLow))
            reverb.setInputLowCutPitch(10.f - inLow);
        float inHigh = params[IN_HIGH_PARAM].getValue();
        if (cInHigh.changed(inHigh))
            reverb.setInputHighCutPitch(inHigh);

        // Size -> tank time scale (normal: squared 0.01..4, tuned: 0.0025 * 2^(size*5))
        float size = clamp(params[SIZE_PARAM].getValue() + cv(SIZE_CV_INPUT), 0.f, 1.f);
        bool tuned = params[TUNED_SWITCH].getValue() > 0.5f;
        float timeScale = tuned ? 0.0025f * powf(2.f, size * 5.f)
                                : (float)sickplate::scaleRange(size * size, 0.0, 1.0, 0.01, 4.0);
        bool timeChanged = cTime.changed(timeScale);
        if (timeChanged)
            reverb.setTimeScale(timeScale);
        dispSizePct = size * 100.f;
        dispTuned = tuned;

        float diff = clamp(params[DIFFUSION_PARAM].getValue() + cv(DIFFUSION_CV_INPUT) * 10.f, 0.f, 10.f);
        if (cDiff.changed(diff))
            reverb.setTankDiffusion(diff);

        float decay = clamp(params[DECAY_PARAM].getValue() + cv(DECAY_CV_INPUT) * 0.8999f, 0.1f, 0.9999f);
        bool decayChanged = cDecay.changed(decay);
        float decayShaped = 2.f * decay - decay * decay;
        if (decayChanged)
            reverb.setDecay(decayShaped);

        float rvLow = params[REV_LOW_PARAM].getValue();
        if (cRvLow.changed(rvLow))
            reverb.setTankLowCutPitch(10.f - rvLow);
        float rvHigh = params[REV_HIGH_PARAM].getValue();
        if (cRvHigh.changed(rvHigh))
            reverb.setTankHighCutPitch(rvHigh);

        float speed = clamp(params[MOD_SPEED_PARAM].getValue() + cv(MOD_SPEED_CV_INPUT), 0.f, 1.f);
        if (cSpeed.changed(speed))
            reverb.setTankModSpeed(speed * speed * 99.f + 1.f);
        float depth = clamp(params[MOD_DEPTH_PARAM].getValue() + cv(MOD_DEPTH_CV_INPUT) * 16.f, 0.f, 16.f);
        if (cDepth.changed(depth))
            reverb.setTankModDepth(depth);
        dispDepth = depth;
        float shape = params[MOD_SHAPE_PARAM].getValue();
        if (cShape.changed(shape))
            reverb.setTankModShape(shape);

        bool diffIn = params[DIFFUSE_INPUT_SWITCH].getValue() > 0.5f;
        if (cDiffIn.changed(diffIn ? 1.f : 0.f))
            reverb.enableInputDiffusion(diffIn);
        dispDiffuse = diffIn;
        lights[DIFFUSE_LIGHT].setBrightness(diffIn ? 1.f : 0.f);
        lights[TUNED_LIGHT].setBrightness(tuned ? 1.f : 0.f);

        wetAmount = clamp(params[WET_PARAM].getValue() + cv(WET_CV_INPUT), 0.f, 1.f);

        // Rough RT60 estimate for the display: a full trip around the figure-eight takes
        // 0.7254 s * timeScale and applies the decay gain four times.
        if (timeChanged || decayChanged)
        {
            if (decayShaped >= 0.99995f)
                dispRt = -1.f;
            else
                dispRt = 0.7254f * timeScale * 3.f / (-4.f * log10f(decayShaped));
        }
    }

    // Main audio callback: refreshes the controls, handles freeze and clear,
    // runs the reverb, mixes dry/wet and updates meters and display history.
    void process(const ProcessArgs &args) override
    {
        if ((double)args.sampleRate != rvRate)
            initReverb((double)args.sampleRate);

        if (--ctrlCounter <= 0)
        {
            ctrlCounter = 8;
            updateControls();
        }

        bool rightConnected = inputs[RIGHT_INPUT].isConnected();
        float inL = inputs[LEFT_INPUT].getVoltage();
        float inR = rightConnected ? inputs[RIGHT_INPUT].getVoltage() : 0.f;
        float dryR = rightConnected ? inR : inL; // mono: dry goes to both sides

        // FREEZE (switch OR gate)
        bool freezeOn = (params[FREEZE_SWITCH].getValue() > 0.5f) || (inputs[FREEZE_GATE_INPUT].getVoltage() > 2.f);
        if (freezeOn != frozenState)
        {
            frozenState = freezeOn;
            reverb.freeze(freezeOn);
        }
        lights[FREEZE_LIGHT].setBrightness(freezeOn ? 1.f : 0.f);
        dispFrozen = freezeOn;

        // CLEAR (button OR gate): 4 ms fade-out of the input, wipe, 4 ms fade-in
        float clearIn = std::max(params[CLEAR_BUTTON].getValue() * 10.f, inputs[CLEAR_GATE_INPUT].getVoltage());
        if (clearTrigger.process(clearIn, 0.1f, 2.f) && clearState == 0)
            clearState = 1;
        float clearStep = args.sampleTime / 0.004f;
        if (clearState == 1)
        {
            clearGain -= clearStep;
            if (clearGain <= 0.f)
            {
                clearGain = 0.f;
                reverb.clear();
                clearState = 2;
            }
        }
        else if (clearState == 2)
        {
            clearGain += clearStep;
            if (clearGain >= 1.f)
            {
                clearGain = 1.f;
                clearState = 0;
            }
        }
        lights[CLEAR_LIGHT].setBrightness(clearState != 0 ? 1.f : 0.f);
        dispClearing = clearState != 0;

        // REVERB
        reverb.process((double)(inL * clearGain), (double)(inR * clearGain));
        float wetL = (float)reverb.getLeftOutput();
        float wetR = (float)reverb.getRightOutput();
        if (!std::isfinite(wetL) || !std::isfinite(wetR))
        {
            reverb.clear();
            wetL = wetR = 0.f;
        }

        float dry = params[DRY_PARAM].getValue();
        float outL = inL * dry + wetL * wetAmount;
        float outR = dryR * dry + wetR * wetAmount;
        outputs[OUT_L_OUTPUT].setVoltage(outL);
        outputs[OUT_R_OUTPUT].setVoltage(outR);

        float md = 1.f - 5.f * args.sampleTime;
        meterL = std::max(std::fabs(outL), meterL * md);
        meterR = std::max(std::fabs(outR), meterR * md);

        // Display history: peak of the input and of the wet output per bin
        binIn = std::max(binIn, std::max(std::fabs(inL), std::fabs(inR)));
        binOut = std::max(binOut, std::max(std::fabs(wetL), std::fabs(wetR)));
        if (++binCount >= binLen)
        {
            binCount = 0;
            binWrite = (binWrite + 1) % SD_BINS;
            inBins[binWrite] = binIn;
            outBins[binWrite] = binOut;
            binIn = binOut = 0.f;
        }
    }
};

// Anonymous namespace: UI helpers and the two widgets.
namespace
{
    namespace ag = agmm;

    // ------------------------------------------------------------
    // Panel background: title, display frame, one labelled plate per control
    // ------------------------------------------------------------
    // Static artwork: base panel, display bezel and the 5 x 6 grid of labelled
    // cells (outputs tinted).
    struct SDPanel : TransparentWidget
    {
        SDPanel() { box.size = Vec(SD_W, SD_H); }

        // Draws all static panel art including the cell plates and labels.
        void draw(const DrawArgs &args) override
        {
            NVGcontext *vg = args.vg;
            ag::panelBase(vg, SD_W, SD_H, "SICKDELAY");
            ag::bezel(vg, SD_DX, SD_DY, SD_DW, SD_DH);

            const char *names[5][6] = {
                {"DRY", "WET", "PRE-DLY", "SIZE", "DECAY", "DIFFUSE"},
                {"IN LOW", "IN HIGH", "RV LOW", "RV HIGH", "MOD SPD", "MOD DPTH"},
                {"MOD SHAPE", "TUNED", "DIFF IN", "FREEZE", "CLEAR", "WET CV"},
                {"PRE CV", "SIZE CV", "DIFF CV", "DECAY CV", "SPD CV", "DPTH CV"},
                {"L IN", "R IN", "FRZ GATE", "CLR GATE", "OUT L", "OUT R"}};
            for (int r = 0; r < 5; ++r)
                for (int c = 0; c < 6; ++c)
                    ag::cell(vg, SD_COL[c], SD_ROW[r], SD_CELL_W, SD_CELL_H, names[r][c], r == 4 && c >= 4, 7.f);

            Widget::draw(args);
        }
    };

    // ------------------------------------------------------------
    // Display: scrolling input / reverb-output history with readouts
    // ------------------------------------------------------------
    // Live display: the input level (dim bars) and the wet reverb output
    // (bright bars, violet when frozen) as a ~3.5 s scrolling history, L/R
    // output meters, header readouts (pre-delay, size, RT60 estimate, wet)
    // and state chips. Uses demo data in the module browser.
    struct SDDisplay : TransparentWidget
    {
        SickDelay *module = nullptr;
        SDDisplay(SickDelay *m) : module(m)
        {
            box.pos = Vec(SD_DX, SD_DY);
            box.size = Vec(SD_DW, SD_DH);
        }

        // Static layer: screen, hairlines, plot frame, 1 s grid, time axis and meter captions.
        void draw(const DrawArgs &args) override
        {
            NVGcontext *vg = args.vg;
            const float X0 = SD_TX0, Y0 = SD_TY0, TW = SD_TW, TH = SD_TH;
            ag::screen(vg, 0.f, 0.f, SD_DW, SD_DH);
            const float mid = Y0 + TH / 2.f;

            nvgBeginPath(vg);
            nvgMoveTo(vg, 6.f, 13.5f);
            nvgLineTo(vg, SD_DW - 6.f, 13.5f);
            nvgMoveTo(vg, 6.f, 68.5f);
            nvgLineTo(vg, SD_DW - 6.f, 68.5f);
            nvgStrokeColor(vg, nvgRGBA(255, 255, 255, 22));
            nvgStrokeWidth(vg, 1.f);
            nvgStroke(vg);

            ag::plotFrame(vg, X0 - 1.f, Y0 - 1.f, TW + 2.f, TH + 2.f);

            // grid every second ("now" is on the right)
            const float pxPerSec = (float)SD_BINS * 2.f / ((float)SD_BINS * SD_BIN_SEC);
            nvgBeginPath(vg);
            for (int k = 1; k <= 3; ++k)
            {
                float x = X0 + TW - k * pxPerSec + 0.5f;
                if (x > X0)
                {
                    nvgMoveTo(vg, x, Y0);
                    nvgLineTo(vg, x, Y0 + TH);
                }
            }
            nvgMoveTo(vg, X0, mid + 0.5f);
            nvgLineTo(vg, X0 + TW, mid + 0.5f);
            nvgStrokeColor(vg, nvgRGBA(0x3d, 0xe0, 0xff, 16));
            nvgStrokeWidth(vg, 1.f);
            nvgStroke(vg);

            const char *tl[4] = {"NOW", "-1S", "-2S", "-3S"};
            for (int k = 0; k <= 3; ++k)
            {
                float x = X0 + TW - k * pxPerSec;
                if (k == 0)
                    x -= 8.f;
                ag::text(vg, x, Y0 + TH + 9.f, tl[k], 7.f, ag::dim(), ag::ALIGN_C, 0.f);
            }
            ag::text(vg, X0 + TW + 8.f, Y0 + TH + 9.f, "L", 7.f, ag::dim(), ag::ALIGN_C, 0.f);
            ag::text(vg, X0 + TW + 14.f, Y0 + TH + 9.f, "R", 7.f, ag::dim(), ag::ALIGN_C, 0.f);
            Widget::draw(args);
        }

        // Layer-1 overlay: history bars, "now" line, meters, readouts and chips.
        void drawLayer(const DrawArgs &args, int layer) override
        {
            if (layer != 1)
            {
                Widget::drawLayer(args, layer);
                return;
            }
            NVGcontext *vg = args.vg;
            const float X0 = SD_TX0, Y0 = SD_TY0, TW = SD_TW, TH = SD_TH;
            const float W = SD_DW;
            const float mid = Y0 + TH / 2.f;

            float inH[SD_BINS], outH[SD_BINS];
            float mL = 2.f, mR = 1.6f, preMs = 0.f, sizePct = 50.f, rt = 1.5f, depth = 0.5f, wet = 0.5f;
            bool frz = false, tun = false, dif = true, clr = false;

            if (module)
            {
                int wb = rack::math::clamp(module->binWrite, 0, SD_BINS - 1);
                for (int i = 0; i < SD_BINS; ++i)
                {
                    int src = (wb + 1 + i) % SD_BINS;
                    inH[i] = module->inBins[src];
                    outH[i] = module->outBins[src];
                }
                mL = module->meterL;
                mR = module->meterR;
                preMs = module->dispPreMs;
                sizePct = module->dispSizePct;
                rt = module->dispRt;
                depth = module->dispDepth;
                wet = module->wetAmount;
                frz = module->dispFrozen;
                tun = module->dispTuned;
                dif = module->dispDiffuse;
                clr = module->dispClearing;
            }
            else
            {
                for (int i = 0; i < SD_BINS; ++i)
                {
                    float a = (float)(SD_BINS - 1 - i);
                    inH[i] = (i % 40 < 6) ? 4.f : 0.f;
                    outH[i] = 3.f * std::exp(-a * 0.03f) * (0.5f + 0.5f * std::fabs(std::sin(a * 0.4f)));
                }
            }

            // history bars: input (dim) under the reverb output (bright), compressed with sqrt for visibility
            nvgSave(vg);
            nvgScissor(vg, X0, Y0, TW, TH);
            const float amp = TH / 2.f - 1.f;
            nvgBeginPath(vg);
            for (int i = 0; i < SD_BINS; ++i)
            {
                float h = std::min(std::sqrt(std::max(inH[i], 0.f) / 5.f), 1.f) * amp;
                if (h < 0.4f)
                    continue;
                nvgRect(vg, X0 + i * 2.f, mid - h, 1.6f, 2.f * h);
            }
            nvgFillColor(vg, ag::withA(ag::accent(), 0.28f));
            nvgFill(vg);

            nvgBeginPath(vg);
            for (int i = 0; i < SD_BINS; ++i)
            {
                float h = std::min(std::sqrt(std::max(outH[i], 0.f) / 5.f), 1.f) * amp;
                if (h < 0.4f)
                    continue;
                nvgRect(vg, X0 + i * 2.f, mid - h, 1.6f, 2.f * h);
            }
            nvgFillColor(vg, frz ? nvgRGB(0xd8, 0xb0, 0xff) : ag::bright());
            nvgFill(vg);

            nvgBeginPath(vg);
            nvgRect(vg, X0 + TW - 1.5f, Y0, 1.5f, TH);
            nvgFillColor(vg, nvgRGBA(255, 255, 255, 200));
            nvgFill(vg);
            nvgRestore(vg);

            if (frz)
                ag::text(vg, X0 + TW / 2.f, Y0 + 8.f, "FROZEN", 7.f, ag::withA(ag::violet(), 0.9f), ag::ALIGN_C, 3.f);

            ag::meter(vg, X0 + TW + 6.f, Y0, 4.f, TH, std::min(mL / 5.f, 1.f));
            ag::meter(vg, X0 + TW + 12.f, Y0, 4.f, TH, std::min(mR / 5.f, 1.f));

            char buf[64];
            NVGcolor c1 = ag::withA(ag::accent(), 0.85f);

            // header: pre-delay, size, RT60 estimate, wet
            snprintf(buf, sizeof(buf), "PRE %3.0fMS", preMs);
            ag::text(vg, 6.f, 7.f, buf, 7.f, c1, ag::ALIGN_L, 0.5f);
            snprintf(buf, sizeof(buf), "SIZE %3.0f%%", sizePct);
            ag::text(vg, 72.f, 7.f, buf, 7.f, c1, ag::ALIGN_L, 0.5f);
            if (frz || rt < 0.f || rt > 99.f)
                snprintf(buf, sizeof(buf), "RT INF");
            else
                snprintf(buf, sizeof(buf), "RT ~%.1fS", rt);
            ag::text(vg, 142.f, 7.f, buf, 7.f, c1, ag::ALIGN_L, 0.5f);
            snprintf(buf, sizeof(buf), "WET %3.0f%%", wet * 100.f);
            ag::text(vg, W - 6.f, 7.f, buf, 7.f, c1, ag::ALIGN_R, 0.5f);

            // chips
            const float cy = 71.f, ch = 11.f, cw = 40.f, pitch = 44.f;
            ag::chip(vg, 6.f + pitch * 0, cy, cw, ch, "FRZ", frz, ag::violet());
            ag::chip(vg, 6.f + pitch * 1, cy, cw, ch, "TUNED", tun, ag::accent());
            ag::chip(vg, 6.f + pitch * 2, cy, cw, ch, "DIFF IN", dif, ag::accent());
            ag::chip(vg, 6.f + pitch * 3, cy, cw, ch, "CLR", clr, ag::violet());
            ag::chip(vg, 6.f + pitch * 4, cy, cw, ch, "MOD", depth > 0.05f, ag::accent());
            Widget::drawLayer(args, layer);
        }
    };

} // namespace

// ============================================================================
// Module widget
// ============================================================================
// Places the static panel, screws, live display, the 13 knobs, the 4
// switches/buttons (with LEDs) and all jacks.
struct SickDelayWidget : ModuleWidget
{
    // Builds the widget tree: static panel, screws, display, knob rows,
    // switch row, CV row and the I/O row.
    SickDelayWidget(SickDelay *module)
    {
        setModule(module);
        box.size = Vec(SD_W, SD_H);

        addChild(new SDPanel());
        addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, box.size.y - RACK_GRID_WIDTH)));
        addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, box.size.y - RACK_GRID_WIDTH)));

        addChild(new SDDisplay(module));

        // ---- row 0 and 1: twelve knobs, row 2 col 0: MOD SHAPE ----
        const int knobs[13] = {SickDelay::DRY_PARAM, SickDelay::WET_PARAM, SickDelay::PREDELAY_PARAM,
                               SickDelay::SIZE_PARAM, SickDelay::DECAY_PARAM, SickDelay::DIFFUSION_PARAM,
                               SickDelay::IN_LOW_PARAM, SickDelay::IN_HIGH_PARAM, SickDelay::REV_LOW_PARAM,
                               SickDelay::REV_HIGH_PARAM, SickDelay::MOD_SPEED_PARAM, SickDelay::MOD_DEPTH_PARAM,
                               SickDelay::MOD_SHAPE_PARAM};
        for (int i = 0; i < 13; ++i)
            addParam(createParamCentered<RoundSmallBlackKnob>(Vec(SD_COL[i % 6], sdCy(i / 6)), module, knobs[i]));

        // ---- row 2: TUNED, DIFF IN, FREEZE switches (+ LEDs), CLEAR button, WET CV ----
        const float sy = sdCy(2) + 1.f;
        addParam(createParamCentered<CKSS>(Vec(SD_COL[1] - 6.f, sy), module, SickDelay::TUNED_SWITCH));
        addChild(createLightCentered<SmallLight<ag::CyanLight>>(Vec(SD_COL[1] + 11.f, sy), module, SickDelay::TUNED_LIGHT));
        addParam(createParamCentered<CKSS>(Vec(SD_COL[2] - 6.f, sy), module, SickDelay::DIFFUSE_INPUT_SWITCH));
        addChild(createLightCentered<SmallLight<ag::CyanLight>>(Vec(SD_COL[2] + 11.f, sy), module, SickDelay::DIFFUSE_LIGHT));
        addParam(createParamCentered<CKSS>(Vec(SD_COL[3] - 6.f, sy), module, SickDelay::FREEZE_SWITCH));
        addChild(createLightCentered<SmallLight<ag::VioletLight>>(Vec(SD_COL[3] + 11.f, sy), module, SickDelay::FREEZE_LIGHT));
        addParam(createParamCentered<VCVButton>(Vec(SD_COL[4] - 6.f, sy), module, SickDelay::CLEAR_BUTTON));
        addChild(createLightCentered<SmallLight<ag::VioletLight>>(Vec(SD_COL[4] + 11.f, sy), module, SickDelay::CLEAR_LIGHT));
        addInput(createInputCentered<DarkPJ301MPort>(Vec(SD_COL[5], sdCy(2)), module, SickDelay::WET_CV_INPUT));

        // ---- row 3: CV inputs ----
        const int cvs[6] = {SickDelay::PREDELAY_CV_INPUT, SickDelay::SIZE_CV_INPUT, SickDelay::DIFFUSION_CV_INPUT,
                            SickDelay::DECAY_CV_INPUT, SickDelay::MOD_SPEED_CV_INPUT, SickDelay::MOD_DEPTH_CV_INPUT};
        for (int i = 0; i < 6; ++i)
            addInput(createInputCentered<DarkPJ301MPort>(Vec(SD_COL[i], sdCy(3)), module, cvs[i]));

        // ---- row 4: audio in, gates, audio out ----
        const float jy = sdCy(4);
        addInput(createInputCentered<DarkPJ301MPort>(Vec(SD_COL[0], jy), module, SickDelay::LEFT_INPUT));
        addInput(createInputCentered<DarkPJ301MPort>(Vec(SD_COL[1], jy), module, SickDelay::RIGHT_INPUT));
        addInput(createInputCentered<DarkPJ301MPort>(Vec(SD_COL[2], jy), module, SickDelay::FREEZE_GATE_INPUT));
        addInput(createInputCentered<DarkPJ301MPort>(Vec(SD_COL[3], jy), module, SickDelay::CLEAR_GATE_INPUT));
        addOutput(createOutputCentered<DarkPJ301MPort>(Vec(SD_COL[4], jy), module, SickDelay::OUT_L_OUTPUT));
        addOutput(createOutputCentered<DarkPJ301MPort>(Vec(SD_COL[5], jy), module, SickDelay::OUT_R_OUTPUT));
        agmm::addKnobArcs(this, 6.f);
    }

    void appendContextMenu(Menu *menu) override
    {
        agmm::addYouTubeLink(menu); // adds "Visit my youtube channel!"
        agmm::addGitLink(menu); // adds "Visit my git repo!"
        // ... your other menu items ...
    }
};

Model *modelSickDelay = createModel<SickDelay, SickDelayWidget>("SickDelay");