#pragma once
#include "plugin.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>

// =============================================================================
// AgmmViz.hpp - shared visualization + drawing toolkit for the AGMM reverbs
// =============================================================================
//
// Contents
//   1. Theme colours and NanoVG text/shape helpers.
//   2. VizData      - audio-thread analysis (scope, decay history, meters with
//                     peak hold, goniometer, correlation, 16-band spectrum,
//                     per-delay-line activity, RT60 estimate).
//   3. ReverbDisplay - the 212 x 104 px multi-panel display widget (plus a
//                      readout row underneath) used by both modules.
//   4. readFrac()   - linear-interpolated circular-buffer read.
//
// Written for C++11 (Rack plugin default): no inline variables, no constexpr
// statics, no structured bindings.
// =============================================================================

namespace agmm
{
namespace viz
{

    // -------------------------------------------------------------------------
    // Sizes
    // -------------------------------------------------------------------------
    static const int VIZ_SCOPE_N = 100;  // scope columns (2.5 ms each = 250 ms)
    static const int VIZ_ENV_N = 84;     // decay-history columns (60 ms each = 5 s)
    static const int VIZ_BANDS = 16;     // spectrum bands
    static const int VIZ_GONIO_N = 128;  // goniometer points
    static const int VIZ_MAX_LINES = 8;  // per-delay-line activity bars

    // -------------------------------------------------------------------------
    // Theme
    // -------------------------------------------------------------------------
    inline NVGcolor colBgTop() { return nvgRGB(0x23, 0x26, 0x2d); }
    inline NVGcolor colBgBottom() { return nvgRGB(0x14, 0x16, 0x1a); }
    inline NVGcolor colText() { return nvgRGB(0xc9, 0xd1, 0xdc); }
    inline NVGcolor colDim() { return nvgRGB(0x8a, 0x95, 0xa4); }
    inline NVGcolor colCaption() { return nvgRGBA(0x8a, 0x95, 0xa4, 150); }
    inline NVGcolor colAccent() { return nvgRGB(0x3d, 0xe0, 0xff); }
    inline NVGcolor colAccent2() { return nvgRGB(0xb0, 0x5a, 0xff); }
    inline NVGcolor colScope() { return nvgRGB(0x8a, 0xee, 0xff); }
    inline NVGcolor colWarn() { return nvgRGB(0xff, 0x5a, 0x6a); }
    inline NVGcolor colDisplayBg() { return nvgRGB(0x05, 0x08, 0x0c); }

    static const int ALIGN_L = NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE;
    static const int ALIGN_C = NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE;
    static const int ALIGN_R = NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE;

    // -------------------------------------------------------------------------
    // Drawing helpers
    // -------------------------------------------------------------------------

    // Loads the AGMM monospace font and selects it. False if unavailable.
    inline bool setFont(NVGcontext *vg)
    {
        if (!APP || !APP->window)
            return false;
        std::shared_ptr<window::Font> font =
            APP->window->loadFont(asset::system("res/fonts/ShareTechMono-Regular.ttf"));
        if (!font)
            return false;
        nvgFontFaceId(vg, font->handle);
        return true;
    }

    // Draws a string at (x, y).
    inline void drawText(NVGcontext *vg, float x, float y, const char *s, float size, NVGcolor col,
                         int align = ALIGN_C, float spacing = 0.5f)
    {
        if (!setFont(vg))
            return;
        nvgFontSize(vg, size);
        nvgTextLetterSpacing(vg, spacing);
        nvgTextAlign(vg, align);
        nvgFillColor(vg, col);
        nvgText(vg, x, y, s, NULL);
    }

    // Control plate (tint = output jacks).
    inline void plate(NVGcontext *vg, float cx, float top, float w, float h, bool tint = false)
    {
        nvgBeginPath(vg);
        nvgRoundedRect(vg, cx - w / 2.f, top, w, h, 5.f);
        if (tint)
            nvgFillColor(vg, nvgRGBA(0x3d, 0xe0, 0xff, 22));
        else
            nvgFillPaint(vg, nvgLinearGradient(vg, 0, top, 0, top + h,
                                               nvgRGBA(0, 0, 0, 72), nvgRGBA(0, 0, 0, 40)));
        nvgFill(vg);
        nvgStrokeColor(vg, tint ? nvgRGBA(0x3d, 0xe0, 0xff, 60) : nvgRGBA(255, 255, 255, 22));
        nvgStrokeWidth(vg, 1.f);
        nvgStroke(vg);
    }

    // Section title with hairlines that stop a measured distance from the text.
    inline void sectionHeader(NVGcontext *vg, float W, float y, const char *txt)
    {
        const float x1 = 12.f, x2 = W - 12.f, cx = W / 2.f;
        if (!setFont(vg))
            return;
        nvgFontSize(vg, 8.f);
        nvgTextLetterSpacing(vg, 2.f);
        float b[4];
        nvgTextBounds(vg, 0.f, 0.f, txt, NULL, b);
        float gap = (b[2] - b[0]) / 2.f + 6.f;

        drawText(vg, cx, y, txt, 8.f, colAccent(), ALIGN_C, 2.f);
        nvgBeginPath(vg);
        nvgMoveTo(vg, x1, y);
        nvgLineTo(vg, cx - gap, y);
        nvgMoveTo(vg, cx + gap, y);
        nvgLineTo(vg, x2, y);
        nvgStrokeColor(vg, nvgRGBA(0x3d, 0xe0, 0xff, 70));
        nvgStrokeWidth(vg, 1.f);
        nvgStroke(vg);
    }

    // Opaque panel background: gradient, top sheen, inner frame, title, maker tag.
    inline void panelBase(NVGcontext *vg, float W, float H, const char *title)
    {
        nvgBeginPath(vg);
        nvgRect(vg, 0, 0, W, H);
        nvgFillPaint(vg, nvgLinearGradient(vg, 0, 0, 0, H, colBgTop(), colBgBottom()));
        nvgFill(vg);

        nvgBeginPath(vg);
        nvgRect(vg, 0, 0, W, 70.f);
        nvgFillPaint(vg, nvgLinearGradient(vg, 0, 0, 0, 70.f, nvgRGBA(255, 255, 255, 12),
                                           nvgRGBA(255, 255, 255, 0)));
        nvgFill(vg);

        nvgBeginPath(vg);
        nvgRoundedRect(vg, 2.5f, 2.5f, W - 5.f, H - 5.f, 3.f);
        nvgStrokeColor(vg, nvgRGBA(255, 255, 255, 18));
        nvgStrokeWidth(vg, 1.f);
        nvgStroke(vg);

        drawText(vg, W / 2.f, 15.f, title, 12.f, colText(), ALIGN_C, 3.f);
        drawText(vg, W / 2.f, 371.f, "AGMM", 9.f, colDim(), ALIGN_C, 3.f);
    }

    // Dark sub-panel with an optional tiny caption in its top-left corner.
    inline void subPanel(NVGcontext *vg, float x, float y, float w, float h, const char *caption)
    {
        nvgBeginPath(vg);
        nvgRoundedRect(vg, x, y, w, h, 2.f);
        nvgFillColor(vg, colDisplayBg());
        nvgFill(vg);
        nvgStrokeColor(vg, nvgRGBA(255, 255, 255, 18));
        nvgStrokeWidth(vg, 0.8f);
        nvgStroke(vg);
        if (caption)
            drawText(vg, x + 3.f, y + 4.5f, caption, 5.f, colCaption(), ALIGN_L, 0.6f);
    }

    // Dashed line (use between nvgBeginPath and nvgStroke).
    inline void dashedLine(NVGcontext *vg, float x0, float y0, float x1, float y1,
                           float dash, float gap)
    {
        float dx = x1 - x0, dy = y1 - y0;
        float len = std::sqrt(dx * dx + dy * dy);
        if (len < 0.5f)
            return;
        float ux = dx / len, uy = dy / len;
        for (float t = 0.f; t < len; t += dash + gap)
        {
            float t2 = std::min(t + dash, len);
            nvgMoveTo(vg, x0 + ux * t, y0 + uy * t);
            nvgLineTo(vg, x0 + ux * t2, y0 + uy * t2);
        }
    }

    // Linear amplitude -> 0..1 over a dB window of `range` dB below full scale.
    inline float dbNorm(float lin, float range)
    {
        if (lin <= 1e-6f)
            return 0.f;
        float db = 20.f * std::log10(lin);
        return clamp((db + range) / range, 0.f, 1.f);
    }

    // -------------------------------------------------------------------------
    // DSP helpers
    // -------------------------------------------------------------------------

    // Linear-interpolated read `delay` samples behind `writeIdx` in a circular
    // buffer of `size` samples. `delay` must be in [0, size).
    inline float readFrac(const float *buf, int writeIdx, float delay, int size)
    {
        float pos = (float)writeIdx - delay;
        while (pos < 0.f)
            pos += (float)size;
        int i0 = (int)pos;
        float f = pos - (float)i0;
        if (i0 >= size)
            i0 -= size;
        int i1 = i0 + 1;
        if (i1 >= size)
            i1 -= size;
        return buf[i0] + (buf[i1] - buf[i0]) * f;
    }

    // Low-frequency RT60 estimate (seconds) of a recirculating loop with
    // loop time `loopSec` and per-pass gain `gain`.
    inline float rt60FromLoop(float loopSec, float gain)
    {
        gain = clamp(gain, 1e-4f, 0.99999f);
        float rt = -3.f * loopSec / std::log10(gain);
        return clamp(rt, 0.f, 120.f);
    }

    // RBJ band-pass biquad (constant 0 dB peak gain), direct form II transposed.
    struct VizBiquad
    {
        float b0 = 0.f, b1 = 0.f, b2 = 0.f, a1 = 0.f, a2 = 0.f;
        float z1 = 0.f, z2 = 0.f;

        void setBandpass(float f, float q, float sr)
        {
            float w0 = 2.f * (float)M_PI * f / sr;
            float alpha = std::sin(w0) / (2.f * q);
            float a0 = 1.f + alpha;
            b0 = alpha / a0;
            b1 = 0.f;
            b2 = -alpha / a0;
            a1 = -2.f * std::cos(w0) / a0;
            a2 = (1.f - alpha) / a0;
        }
        void reset() { z1 = z2 = 0.f; }
        float process(float x)
        {
            float y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };

    // -------------------------------------------------------------------------
    // VizData: everything the display needs, filled from the audio thread.
    // -------------------------------------------------------------------------
    struct VizData
    {
        // Full-scale voltage of the module output (used for all dB maths).
        float refV = 10.f;

        // Fast scope (min/max columns).
        float scopeMin[VIZ_SCOPE_N] = {};
        float scopeMax[VIZ_SCOPE_N] = {};
        int scopeHead = 0;
        int scopeCount = 0;
        float scopeBMin = 0.f, scopeBMax = 0.f;

        // Slow decay history (peak per 60 ms).
        float envHist[VIZ_ENV_N] = {};
        int envHead = 0;
        float envAcc = 0.f, envTime = 0.f;

        // Meters.
        float peakL = 0.f, peakR = 0.f;
        float holdL = 0.f, holdR = 0.f, holdTL = 0.f, holdTR = 0.f;

        // Stereo field.
        float gonioL[VIZ_GONIO_N] = {};
        float gonioR[VIZ_GONIO_N] = {};
        int gonioHead = 0;
        int gonioCount = 0;
        float sLL = 0.f, sRR = 0.f, sLR = 0.f;
        float corr = 0.f;

        // Spectrum.
        VizBiquad bands[VIZ_BANDS];
        float bandEnv[VIZ_BANDS] = {};
        float bandSr = 0.f;
        float fLo = 40.f, fHi = 12000.f;

        // Per-delay-line activity (linear, 1.0 = 5 V).
        float lineLvl[VIZ_MAX_LINES] = {};

        // Estimated low-frequency RT60 in seconds (set by the module).
        float rt60 = 0.f;

        void initBands(float sr)
        {
            bandSr = sr;
            fHi = std::min(12000.f, sr * 0.42f);
            for (int b = 0; b < VIZ_BANDS; ++b)
            {
                float f = fLo * std::pow(fHi / fLo, (float)b / (float)(VIZ_BANDS - 1));
                bands[b].setBandpass(f, 2.6f, sr);
                bands[b].reset();
                bandEnv[b] = 0.f;
            }
        }

        // Peak-follows one delay line's activity.
        void trackLine(int i, float v, float decay)
        {
            if (i < 0 || i >= VIZ_MAX_LINES)
                return;
            lineLvl[i] = std::max(v, lineLvl[i] * decay);
        }

        // Feeds one stereo output sample (in volts) into every analyser.
        void process(float vL, float vR, float sr, float dt)
        {
            if (sr != bandSr)
                initBands(sr);

            const float aL = std::fabs(vL);
            const float aR = std::fabs(vR);

            // Peak meters with peak hold.
            const float decay = 1.f - 4.f * dt;
            peakL = std::max(aL, peakL * decay);
            peakR = std::max(aR, peakR * decay);
            if (aL >= holdL)
            {
                holdL = aL;
                holdTL = 1.2f;
            }
            else if ((holdTL -= dt) < 0.f)
                holdL *= (1.f - 6.f * dt);
            if (aR >= holdR)
            {
                holdR = aR;
                holdTR = 1.2f;
            }
            else if ((holdTR -= dt) < 0.f)
                holdR *= (1.f - 6.f * dt);

            // Scope (mono min/max, ~2.5 ms per column).
            const float mono = 0.5f * (vL + vR);
            if (scopeCount == 0)
                scopeBMin = scopeBMax = mono;
            else
            {
                scopeBMin = std::min(scopeBMin, mono);
                scopeBMax = std::max(scopeBMax, mono);
            }
            int bucket = std::max(1, (int)(sr * 0.0025f));
            if (++scopeCount >= bucket)
            {
                scopeCount = 0;
                scopeMin[scopeHead] = scopeBMin;
                scopeMax[scopeHead] = scopeBMax;
                scopeHead = (scopeHead + 1) % VIZ_SCOPE_N;
            }

            // Decay history (peak per 60 ms).
            envAcc = std::max(envAcc, std::max(aL, aR));
            envTime += dt;
            if (envTime >= 0.06f)
            {
                envTime -= 0.06f;
                envHist[envHead] = envAcc;
                envAcc = 0.f;
                envHead = (envHead + 1) % VIZ_ENV_N;
            }

            // Goniometer points (~0.7 ms apart).
            int gdec = std::max(1, (int)(sr * 0.0007f));
            if (++gonioCount >= gdec)
            {
                gonioCount = 0;
                gonioL[gonioHead] = vL;
                gonioR[gonioHead] = vR;
                gonioHead = (gonioHead + 1) % VIZ_GONIO_N;
            }

            // Correlation (~0.3 s window).
            const float k = std::min(1.f, dt * 3.f);
            sLL += k * (vL * vL - sLL);
            sRR += k * (vR * vR - sRR);
            sLR += k * (vL * vR - sLR);
            float den = sLL * sRR;
            float target = (den > 1e-10f) ? clamp(sLR / std::sqrt(den), -1.f, 1.f) : 0.f;
            corr += (target - corr) * std::min(1.f, dt * 8.f);

            // Spectrum band envelopes.
            const float bd = std::max(0.f, 1.f - 12.f * dt);
            for (int b = 0; b < VIZ_BANDS; ++b)
            {
                float y = bands[b].process(mono);
                bandEnv[b] = std::max(std::fabs(y), bandEnv[b] * bd);
            }
        }
    };

    // -------------------------------------------------------------------------
    // Display layout (widget-local coordinates)
    //
    //   Row A  y   0..30  : SCOPE | DECAY history | L/R meters
    //   Row B  y  34..104 : SPECTRUM | STEREO (goniometer + correlation) | lines
    //   Readouts below at VZ_READ_DY.
    // -------------------------------------------------------------------------
    static const float VZ_W = 212.f;
    static const float VZ_H = 104.f;
    static const float VZ_READ_DY = 114.f;

    static const float VZ_A_Y = 0.f, VZ_A_H = 30.f;
    static const float VZ_SCOPE_X = 0.f, VZ_SCOPE_W = 100.f;
    static const float VZ_ENV_X = 104.f, VZ_ENV_W = 84.f;
    static const float VZ_MET_X = 192.f, VZ_MET_W = 20.f;

    static const float VZ_B_Y = 34.f, VZ_B_H = 70.f;
    static const float VZ_SPEC_X = 0.f, VZ_SPEC_W = 112.f;
    static const float VZ_GON_X = 116.f, VZ_GON_W = 56.f, VZ_GON_H = 56.f;
    static const float VZ_CORR_Y = 94.f, VZ_CORR_H = 10.f;
    static const float VZ_LINE_X = 178.f, VZ_LINE_W = 34.f;

    // -------------------------------------------------------------------------
    // ReverbDisplay: the multi-panel analyser.
    // -------------------------------------------------------------------------
    struct ReverbDisplay : TransparentWidget
    {
        VizData *viz = nullptr;
        int numLines = 6;
        const char *lineCaption = "LINES";
        // Fills `buf` with readout text number i (0..3).
        std::function<void(int, char *, size_t)> readout;

        float specShown[VIZ_BANDS] = {};
        float specPeak[VIZ_BANDS] = {};

        ReverbDisplay(VizData *v, int nLines, const char *caption, Vec pos)
            : viz(v), numLines(std::max(1, std::min(nLines, (int)VIZ_MAX_LINES))),
              lineCaption(caption)
        {
            box.pos = pos;
            box.size = Vec(VZ_W, VZ_H + 20.f);
        }

        // ---- static layer (layer 0): bezel, panels, grids, labels -----------
        void draw(const DrawArgs &args) override
        {
            NVGcontext *vg = args.vg;

            // Bezel
            nvgBeginPath(vg);
            nvgRoundedRect(vg, -4.f, -4.f, VZ_W + 8.f, VZ_H + 8.f, 5.f);
            nvgFillColor(vg, nvgRGB(0x0b, 0x0c, 0x0e));
            nvgFill(vg);
            nvgStrokeColor(vg, nvgRGBA(255, 255, 255, 30));
            nvgStrokeWidth(vg, 1.f);
            nvgStroke(vg);

            subPanel(vg, VZ_SCOPE_X, VZ_A_Y, VZ_SCOPE_W, VZ_A_H, "SCOPE");
            subPanel(vg, VZ_ENV_X, VZ_A_Y, VZ_ENV_W, VZ_A_H, "DECAY 5s");
            subPanel(vg, VZ_MET_X, VZ_A_Y, VZ_MET_W, VZ_A_H, nullptr);
            subPanel(vg, VZ_SPEC_X, VZ_B_Y, VZ_SPEC_W, VZ_B_H, "SPECTRUM");
            subPanel(vg, VZ_GON_X, VZ_B_Y, VZ_GON_W, VZ_GON_H, "STEREO");
            subPanel(vg, VZ_GON_X, VZ_CORR_Y, VZ_GON_W, VZ_CORR_H, nullptr);
            subPanel(vg, VZ_LINE_X, VZ_B_Y, VZ_LINE_W, VZ_B_H, lineCaption);

            drawGrids(vg);
            Widget::draw(args);
        }

        void drawGrids(NVGcontext *vg)
        {
            const NVGcolor grid = nvgRGBA(0x3d, 0xe0, 0xff, 16);

            // Scope: centre line + time ticks.
            nvgBeginPath(vg);
            for (float x = VZ_SCOPE_X + 20.f; x < VZ_SCOPE_X + VZ_SCOPE_W; x += 20.f)
            {
                nvgMoveTo(vg, x + 0.5f, VZ_A_Y + 1.f);
                nvgLineTo(vg, x + 0.5f, VZ_A_Y + VZ_A_H - 1.f);
            }
            nvgMoveTo(vg, VZ_SCOPE_X + 1.f, VZ_A_Y + VZ_A_H / 2.f + 0.5f);
            nvgLineTo(vg, VZ_SCOPE_X + VZ_SCOPE_W - 1.f, VZ_A_Y + VZ_A_H / 2.f + 0.5f);
            nvgStrokeColor(vg, grid);
            nvgStrokeWidth(vg, 1.f);
            nvgStroke(vg);

            // Decay: dB lines + 1 s ticks (right edge = now).
            nvgBeginPath(vg);
            for (int i = 1; i <= 3; ++i)
            {
                float y = VZ_A_Y + 1.f + (VZ_A_H - 2.f) * i / 4.f;
                nvgMoveTo(vg, VZ_ENV_X + 1.f, y);
                nvgLineTo(vg, VZ_ENV_X + VZ_ENV_W - 1.f, y);
            }
            for (int n = 1; n <= 4; ++n)
            {
                float x = VZ_ENV_X + VZ_ENV_W - n / 0.06f;
                nvgMoveTo(vg, x, VZ_A_Y + 1.f);
                nvgLineTo(vg, x, VZ_A_Y + VZ_A_H - 1.f);
            }
            nvgStrokeColor(vg, nvgRGBA(0x3d, 0xe0, 0xff, 12));
            nvgStroke(vg);

            // Spectrum: dB lines + frequency ticks/labels.
            const float sTop = VZ_B_Y + 2.f, sBot = VZ_B_Y + VZ_B_H - 9.f, sH = sBot - sTop;
            nvgBeginPath(vg);
            for (int i = 1; i <= 4; ++i)
            {
                float y = sBot - sH * i / 5.f;
                nvgMoveTo(vg, VZ_SPEC_X + 1.f, y);
                nvgLineTo(vg, VZ_SPEC_X + VZ_SPEC_W - 1.f, y);
            }
            nvgStrokeColor(vg, nvgRGBA(0x3d, 0xe0, 0xff, 12));
            nvgStroke(vg);

            const float fHiNow = viz ? viz->fHi : 12000.f;
            const float pitch = VZ_SPEC_W / (float)VIZ_BANDS;
            static const float fl[3] = {100.f, 1000.f, 10000.f};
            static const char *nm[3] = {"100", "1k", "10k"};
            for (int k = 0; k < 3; ++k)
            {
                if (fl[k] > fHiNow)
                    continue;
                float t = std::log(fl[k] / 40.f) / std::log(fHiNow / 40.f);
                float x = VZ_SPEC_X + (t * (float)(VIZ_BANDS - 1) + 0.5f) * pitch;
                nvgBeginPath(vg);
                nvgMoveTo(vg, x, sTop);
                nvgLineTo(vg, x, sBot);
                nvgStrokeColor(vg, nvgRGBA(0x3d, 0xe0, 0xff, 10));
                nvgStroke(vg);
                drawText(vg, x, VZ_B_Y + VZ_B_H - 4.5f, nm[k], 5.f, colCaption(), ALIGN_C, 0.3f);
            }

            // Goniometer: circle, axes, diagonals, L/R tags.
            const float gcx = VZ_GON_X + VZ_GON_W * 0.5f;
            const float gcy = VZ_B_Y + VZ_GON_H * 0.5f + 1.f;
            const float gr = VZ_GON_W * 0.5f - 4.f;
            nvgBeginPath(vg);
            nvgCircle(vg, gcx, gcy, gr);
            nvgMoveTo(vg, gcx, gcy - gr);
            nvgLineTo(vg, gcx, gcy + gr);
            nvgMoveTo(vg, gcx - gr, gcy);
            nvgLineTo(vg, gcx + gr, gcy);
            nvgStrokeColor(vg, grid);
            nvgStroke(vg);
            nvgBeginPath(vg);
            nvgMoveTo(vg, gcx - gr * 0.7f, gcy - gr * 0.7f);
            nvgLineTo(vg, gcx + gr * 0.7f, gcy + gr * 0.7f);
            nvgMoveTo(vg, gcx + gr * 0.7f, gcy - gr * 0.7f);
            nvgLineTo(vg, gcx - gr * 0.7f, gcy + gr * 0.7f);
            nvgStrokeColor(vg, nvgRGBA(0x3d, 0xe0, 0xff, 9));
            nvgStroke(vg);
            drawText(vg, VZ_GON_X + 6.f, VZ_B_Y + 5.f, "L", 5.f, colCaption(), ALIGN_C, 0.f);
            drawText(vg, VZ_GON_X + VZ_GON_W - 6.f, VZ_B_Y + 5.f, "R", 5.f, colCaption(), ALIGN_C, 0.f);

            // Correlation scale.
            drawText(vg, VZ_GON_X + 5.f, VZ_CORR_Y + VZ_CORR_H / 2.f, "-1", 5.f, colCaption(), ALIGN_C, 0.f);
            drawText(vg, VZ_GON_X + VZ_GON_W - 5.f, VZ_CORR_Y + VZ_CORR_H / 2.f, "+1", 5.f, colCaption(), ALIGN_C, 0.f);

            // Line bars: index numbers.
            const float lp = VZ_LINE_W / (float)numLines;
            for (int i = 0; i < numLines; ++i)
            {
                char b[4];
                snprintf(b, sizeof(b), "%d", i + 1);
                drawText(vg, VZ_LINE_X + (i + 0.5f) * lp, VZ_B_Y + VZ_B_H - 4.5f, b, 5.f,
                         colCaption(), ALIGN_C, 0.f);
            }

            // Readout separators.
            nvgBeginPath(vg);
            for (int i = 1; i < 4; ++i)
            {
                float x = VZ_W * i / 4.f;
                nvgMoveTo(vg, x, VZ_READ_DY - 4.f);
                nvgLineTo(vg, x, VZ_READ_DY + 4.f);
            }
            nvgStrokeColor(vg, nvgRGBA(255, 255, 255, 20));
            nvgStrokeWidth(vg, 1.f);
            nvgStroke(vg);
        }

        // ---- live layer (layer 1) ------------------------------------------
        void drawLayer(const DrawArgs &args, int layer) override
        {
            if (layer == 1)
            {
                NVGcontext *vg = args.vg;
                drawScope(vg);
                drawEnvelope(vg);
                drawMeters(vg);
                drawSpectrum(vg);
                drawGonio(vg);
                drawLines(vg);
                drawReadouts(vg);
            }
            Widget::drawLayer(args, layer);
        }

        void drawScope(NVGcontext *vg)
        {
            const float ref = viz ? viz->refV : 5.f;
            const float x0 = VZ_SCOPE_X, y0 = VZ_A_Y, w = VZ_SCOPE_W, h = VZ_A_H;
            const float mid = y0 + h * 0.5f, amp = h * 0.5f - 2.f;
            const float colW = w / (float)VIZ_SCOPE_N;

            nvgSave(vg);
            nvgScissor(vg, x0, y0, w, h);
            nvgBeginPath(vg);
            for (int i = 0; i < VIZ_SCOPE_N; ++i)
            {
                float vmin, vmax;
                if (viz)
                {
                    int idx = (viz->scopeHead + i) % VIZ_SCOPE_N;
                    vmin = viz->scopeMin[idx];
                    vmax = viz->scopeMax[idx];
                }
                else
                {
                    float t = (float)i / VIZ_SCOPE_N;
                    float e = 0.7f * ref * std::exp(-3.f * t) * (0.6f + 0.4f * std::sin(t * 90.f));
                    vmax = e;
                    vmin = -e;
                }
                float ya = mid - clamp(vmax / ref, -1.f, 1.f) * amp;
                float yb = mid - clamp(vmin / ref, -1.f, 1.f) * amp;
                nvgRect(vg, x0 + i * colW, ya, std::max(colW - 0.2f, 0.8f), std::max(yb - ya, 1.f));
            }
            nvgFillColor(vg, colScope());
            nvgFill(vg);
            nvgResetScissor(vg);
            nvgRestore(vg);
        }

        void drawEnvelope(NVGcontext *vg)
        {
            const float ref = viz ? viz->refV : 5.f;
            const float x0 = VZ_ENV_X, y0 = VZ_A_Y, w = VZ_ENV_W, h = VZ_A_H;
            const float bot = y0 + h - 1.f, ht = h - 2.f;
            const float colW = w / (float)VIZ_ENV_N;

            nvgSave(vg);
            nvgScissor(vg, x0, y0, w, h);

            nvgBeginPath(vg);
            for (int i = 0; i < VIZ_ENV_N; ++i)
            {
                float v;
                if (viz)
                    v = viz->envHist[(viz->envHead + i) % VIZ_ENV_N];
                else
                {
                    float t = (float)i / VIZ_ENV_N;
                    v = (t < 0.15f) ? 0.8f * ref * t / 0.15f : 0.8f * ref * std::exp(-5.f * (t - 0.15f));
                }
                float lvl = dbNorm(v / ref, 60.f);
                if (lvl > 0.f)
                    nvgRect(vg, x0 + i * colW, bot - lvl * ht, std::max(colW, 1.f), lvl * ht);
            }
            nvgFillPaint(vg, nvgLinearGradient(vg, 0, bot, 0, y0,
                                               nvgRGBA(0x3d, 0xe0, 0xff, 190),
                                               nvgRGBA(0xb0, 0x5a, 0xff, 190)));
            nvgFill(vg);

            // Predicted decay slope from the RT60 estimate (60 dB over RT60 s).
            float rt = viz ? viz->rt60 : 2.2f;
            if (rt > 0.05f)
            {
                const float span = VIZ_ENV_N * 0.06f; // seconds shown
                float xs = x0, ys = y0 + 1.f + ht * (4.f / 60.f);
                float xe = x0 + w, ye = ys + ht * span / rt;
                if (ye > bot)
                {
                    xe = xs + (bot - ys) / (ye - ys) * w;
                    ye = bot;
                }
                nvgBeginPath(vg);
                dashedLine(vg, xs, ys, xe, ye, 2.f, 2.f);
                nvgStrokeColor(vg, nvgRGBA(255, 255, 255, 130));
                nvgStrokeWidth(vg, 0.8f);
                nvgStroke(vg);
            }
            nvgResetScissor(vg);
            nvgRestore(vg);
        }

        void drawMeters(NVGcontext *vg)
        {
            const float ref = viz ? viz->refV : 5.f;
            const float top = VZ_A_Y + 2.f, bot = VZ_A_Y + VZ_A_H - 2.f, ht = bot - top;
            for (int ch = 0; ch < 2; ++ch)
            {
                float pk = viz ? (ch == 0 ? viz->peakL : viz->peakR) : (ch == 0 ? 0.6f : 0.5f) * ref;
                float hd = viz ? (ch == 0 ? viz->holdL : viz->holdR) : pk * 1.3f;
                float x = VZ_MET_X + 3.f + ch * 9.f;

                nvgBeginPath(vg);
                nvgRect(vg, x, top, 7.f, ht);
                nvgFillColor(vg, nvgRGBA(255, 255, 255, 14));
                nvgFill(vg);

                float lvl = dbNorm(pk / ref, 48.f);
                if (lvl > 0.005f)
                {
                    nvgBeginPath(vg);
                    nvgRect(vg, x, bot - lvl * ht, 7.f, lvl * ht);
                    nvgFillPaint(vg, nvgLinearGradient(vg, 0, bot, 0, top, colAccent(), colAccent2()));
                    nvgFill(vg);
                }
                float hl = dbNorm(hd / ref, 48.f);
                if (hl > 0.005f)
                {
                    nvgBeginPath(vg);
                    nvgRect(vg, x, bot - hl * ht - 0.5f, 7.f, 1.2f);
                    nvgFillColor(vg, nvgRGBA(255, 255, 255, 210));
                    nvgFill(vg);
                }
                if (pk / ref > 0.98f)
                {
                    nvgBeginPath(vg);
                    nvgRect(vg, x, top, 7.f, 2.f);
                    nvgFillColor(vg, colWarn());
                    nvgFill(vg);
                }
            }
            // -6 / -12 / -24 dB ticks
            nvgBeginPath(vg);
            static const float tk[3] = {0.875f, 0.75f, 0.5f};
            for (int i = 0; i < 3; ++i)
            {
                float y = bot - tk[i] * ht;
                nvgMoveTo(vg, VZ_MET_X + 2.f, y);
                nvgLineTo(vg, VZ_MET_X + VZ_MET_W - 2.f, y);
            }
            nvgStrokeColor(vg, nvgRGBA(255, 255, 255, 40));
            nvgStrokeWidth(vg, 0.5f);
            nvgStroke(vg);
        }

        void drawSpectrum(NVGcontext *vg)
        {
            const float ref = viz ? viz->refV : 5.f;
            const float x0 = VZ_SPEC_X;
            const float top = VZ_B_Y + 2.f, bot = VZ_B_Y + VZ_B_H - 9.f, ht = bot - top;
            const float pitch = VZ_SPEC_W / (float)VIZ_BANDS;
            const float bw = pitch - 1.4f;

            for (int b = 0; b < VIZ_BANDS; ++b)
            {
                float n;
                if (viz)
                    n = dbNorm(viz->bandEnv[b] / (ref * 0.5f), 66.f);
                else
                    n = clamp(0.8f - 0.045f * b + 0.1f * std::sin(b * 1.7f), 0.f, 1.f);
                specShown[b] += (n - specShown[b]) * (n > specShown[b] ? 0.6f : 0.12f);
                if (specShown[b] > specPeak[b])
                    specPeak[b] = specShown[b];
                else
                    specPeak[b] = std::max(specShown[b], specPeak[b] - 0.004f);
            }

            nvgBeginPath(vg);
            for (int b = 0; b < VIZ_BANDS; ++b)
            {
                float hh = specShown[b] * ht;
                if (hh > 0.3f)
                    nvgRect(vg, x0 + b * pitch + 0.7f, bot - hh, bw, hh);
            }
            nvgFillPaint(vg, nvgLinearGradient(vg, 0, bot, 0, top, colAccent(), colAccent2()));
            nvgFill(vg);

            nvgBeginPath(vg);
            for (int b = 0; b < VIZ_BANDS; ++b)
                if (specPeak[b] > 0.02f)
                    nvgRect(vg, x0 + b * pitch + 0.7f, bot - specPeak[b] * ht - 1.f, bw, 1.f);
            nvgFillColor(vg, nvgRGBA(255, 255, 255, 170));
            nvgFill(vg);
        }

        void drawGonio(NVGcontext *vg)
        {
            const float ref = viz ? viz->refV : 5.f;
            const float cx = VZ_GON_X + VZ_GON_W * 0.5f;
            const float cy = VZ_B_Y + VZ_GON_H * 0.5f + 1.f;
            const float r = VZ_GON_W * 0.5f - 4.f;
            const float sc = r / (ref * 1.15f);
            const int groups = 4, per = VIZ_GONIO_N / groups;

            nvgSave(vg);
            nvgScissor(vg, VZ_GON_X + 1.f, VZ_B_Y + 1.f, VZ_GON_W - 2.f, VZ_GON_H - 2.f);
            for (int g = 0; g < groups; ++g)
            {
                nvgBeginPath(vg);
                for (int k = g * per; k < (g + 1) * per; ++k)
                {
                    float L, R;
                    if (viz)
                    {
                        int idx = (viz->gonioHead + k) % VIZ_GONIO_N;
                        L = viz->gonioL[idx];
                        R = viz->gonioR[idx];
                    }
                    else
                    {
                        float t = (float)k / VIZ_GONIO_N * 6.2832f;
                        L = 0.6f * ref * std::sin(t * 2.f);
                        R = 0.6f * ref * std::sin(t * 2.f + 0.9f);
                    }
                    float M = (L + R) * 0.70711f;
                    float S = (L - R) * 0.70711f;
                    float px = cx - S * sc;
                    float py = cy - M * sc;
                    nvgRect(vg, px - 0.7f, py - 0.7f, 1.4f, 1.4f);
                }
                nvgFillColor(vg, nvgRGBA(0x8a, 0xee, 0xff, 40 + g * 60));
                nvgFill(vg);
            }
            nvgResetScissor(vg);
            nvgRestore(vg);

            // Correlation bar.
            const float bx = VZ_GON_X + 10.f, bw = VZ_GON_W - 20.f;
            const float by = VZ_CORR_Y + 3.f, bh = 4.f;
            const float mid = bx + bw * 0.5f;
            float c = viz ? viz->corr : 0.35f;
            nvgBeginPath(vg);
            nvgRect(vg, bx, by, bw, bh);
            nvgFillColor(vg, nvgRGBA(255, 255, 255, 14));
            nvgFill(vg);
            nvgBeginPath(vg);
            if (c >= 0.f)
                nvgRect(vg, mid, by, c * bw * 0.5f, bh);
            else
                nvgRect(vg, mid + c * bw * 0.5f, by, -c * bw * 0.5f, bh);
            nvgFillColor(vg, c >= 0.f ? colAccent() : colWarn());
            nvgFill(vg);
            nvgBeginPath(vg);
            nvgMoveTo(vg, mid, by - 1.f);
            nvgLineTo(vg, mid, by + bh + 1.f);
            nvgStrokeColor(vg, nvgRGBA(255, 255, 255, 120));
            nvgStrokeWidth(vg, 0.8f);
            nvgStroke(vg);
        }

        void drawLines(NVGcontext *vg)
        {
            const float top = VZ_B_Y + 2.f, bot = VZ_B_Y + VZ_B_H - 9.f, ht = bot - top;
            const float pitch = VZ_LINE_W / (float)numLines;
            const float bw = pitch - 1.6f;

            nvgBeginPath(vg);
            for (int i = 0; i < numLines; ++i)
            {
                float lvl;
                if (viz)
                    lvl = dbNorm(viz->lineLvl[i], 54.f);
                else
                {
                    float s = std::sin(i * 1.3f);
                    lvl = 0.3f + 0.5f * s * s;
                }
                float hh = lvl * ht;
                if (hh > 0.3f)
                    nvgRect(vg, VZ_LINE_X + i * pitch + 0.8f, bot - hh, bw, hh);
            }
            nvgFillPaint(vg, nvgLinearGradient(vg, 0, bot, 0, top, colAccent(), colAccent2()));
            nvgFill(vg);
        }

        void drawReadouts(NVGcontext *vg)
        {
            if (!readout)
                return;
            for (int i = 0; i < 4; ++i)
            {
                char buf[32];
                buf[0] = 0;
                readout(i, buf, sizeof(buf));
                drawText(vg, VZ_W * (i + 0.5f) / 4.f, VZ_READ_DY, buf, 6.5f, colAccent(), ALIGN_C, 0.4f);
            }
        }
    };

} // namespace viz
} // namespace agmm
