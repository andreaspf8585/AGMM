// DnbView.hpp - panel layout, artwork and live visualizations of the DNB module.
#pragma once
#include "agmm_ui.hpp"
#include "DnbEngine.hpp"

namespace dnbview
{

    constexpr int HP = 80;
    constexpr float W = HP * 15.f;
    constexpr float H = 380.f;

    // left control section: five columns, one y per row of controls
    inline float colX(int c) { return 30.f + 42.f * c; }
    inline float masterX(int c) { return 30.f + 56.f * c; } // four knobs spread over the section
    constexpr float LEFT_W = 228.f;
    constexpr float Y_ROW1 = 56.f, Y_ROW2 = 92.f, Y_ROW3 = 139.f, Y_ROW4 = 176.f,
                    Y_ROW5 = 213.f, Y_ROW6 = 260.f, Y_MIX = 342.f;

    // one strip per instrument, two jacks wide
    constexpr float STRIP_X = 230.f, STRIP_W = 64.f, PAIR = 15.f;
    inline float stripX(int i) { return STRIP_X + STRIP_W * (i + 0.5f); }
    constexpr float Y_PITCH = 207.f, Y_CV = 243.f, Y_TIN = 277.f, Y_OUT = 313.f, Y_ON = 343.f;

    // displays
    constexpr float GRID_X = 236.f, GRID_Y = 30.f, GRID_W = 642.f, GRID_H = 138.f;
    constexpr float CELL_X = 282.f, CELL_W = 37.f, ROW_H = 9.f;
    constexpr float SIDE_X = 890.f, SIDE_W = 296.f;
    constexpr float STYLE_Y = 30.f, STYLE_H = 30.f;
    constexpr float WAVE_Y = 68.f, WAVE_H = 46.f;
    constexpr float SPEC_Y = 122.f, SPEC_H = 46.f;
    constexpr float STAT_X = 14.f, STAT_Y = 282.f, STAT_W = 200.f, STAT_H = 36.f;

    // Everything the live layer needs besides the engine itself.
    struct Frame
    {
        const dnb::Engine *engine = nullptr;
        bool on[dnb::LANES];
        bool patched[dnb::LANES]; // TRIG IN connected
        bool voct[dnb::LANES];    // V/OCT connected
        bool live[dnb::LANES];    // LIVE connected
        bool styleCv = false;
        bool run = true, freeze = false, stutter = false;
        int style = 0, clockRes = 2;
        Frame()
        {
            for (int i = 0; i < dnb::LANES; i++)
            {
                on[i] = true;
                patched[i] = false;
                voct[i] = false;
                live[i] = false;
            }
        }
    };

    inline void fillRect(NVGcontext *vg, float x, float y, float w, float h, NVGcolor c)
    {
        nvgBeginPath(vg);
        nvgRect(vg, x, y, w, h);
        nvgFillColor(vg, c);
        nvgFill(vg);
    }

    // ---- static artwork ----

    inline void drawPanel(NVGcontext *vg)
    {
        using namespace agmm;
        panelBase(vg, W, H, "DNB");

        // grid legend and subtitle in the title bar
        const char *names[3] = {"HIT", "MOVED", "RETRIG"};
        const NVGcolor cols[3] = {accent(), violet(), warm()};
        for (int i = 0; i < 3; i++)
        {
            const float x = GRID_X + 4.f + 52.f * i;
            fillRect(vg, x, 12.f, 6.f, 6.f, cols[i]);
            text(vg, x + 10.f, 15.f, names[i], 7.f, dim(), ALIGN_L);
        }
        text(vg, W - 36.f, 15.f, "JUNGLE / D&B PERCUSSION", 8.f, dim(), ALIGN_R, 1.f);

        // ---- left section ----
        sectionHeader(vg, LEFT_W, 29.f, "CLOCK", 10.f);
        const char *r1[5] = {"CLK", "RESET", "RES", "TEMPO", "RUN"};
        const char *r2[5] = {"STUTTER", "FREEZE", "MUTATE", "CLK OUT", "BAR OUT"};
        plate(vg, (colX(3) + colX(4)) / 2.f, 69.f, 84.f, 38.f, true);
        for (int i = 0; i < 5; i++)
        {
            text(vg, colX(i), Y_ROW1 - 16.f, r1[i], 7.f, dim());
            text(vg, colX(i), Y_ROW2 - 16.f, r2[i], 7.f, dim());
        }

        sectionHeader(vg, LEFT_W, 112.f, "GENERATOR", 10.f);
        const char *r3[5] = {"STYLE", "DENSITY", "CHAOS", "SWING", "HUMAN"};
        const char *r4[5] = {"PREV", "NEXT", "RANDOM", "", "DRIFT"};
        const char *r5[5] = {"STYLE CV", "CHAOS CV", "STUT IN", "MUT IN", "FRZ IN"};
        for (int i = 0; i < 5; i++)
        {
            text(vg, colX(i), Y_ROW3 - 16.f, r3[i], 7.f, dim());
            text(vg, colX(i), Y_ROW4 - 16.f, r4[i], 7.f, dim());
            text(vg, colX(i), Y_ROW5 - 16.f, r5[i], 7.f, dim(), ALIGN_C, 0.f);
        }

        sectionHeader(vg, LEFT_W, 233.f, "MASTER", 10.f);
        const char *r6[4] = {"FILTER", "CRUSH", "COMP", "LEVEL"};
        for (int i = 0; i < 4; i++)
            text(vg, masterX(i), Y_ROW6 - 16.f, r6[i], 7.f, dim());

        bezel(vg, STAT_X, STAT_Y, STAT_W, STAT_H);
        screen(vg, STAT_X, STAT_Y, STAT_W, STAT_H);

        plate(vg, (colX(3) + colX(4)) / 2.f, 327.f, 100.f, 30.f, true);
        text(vg, 56.f, Y_MIX, "MIX OUT", 8.f, accent(), ALIGN_C, 1.f);
        text(vg, colX(3) - 21.f, Y_MIX, "L", 8.f, dim());
        text(vg, colX(4) - 21.f, Y_MIX, "R", 8.f, dim());

        // ---- instrument strips ----
        for (int i = 0; i < dnb::LANES; i++)
        {
            const float x = stripX(i);
            plate(vg, x, 178.f, STRIP_W - 3.f, 180.f);
            plate(vg, x, 291.f, STRIP_W - 7.f, 37.f, true);
            text(vg, x - PAIR, Y_CV - 16.f, "V/OCT", 7.f, dim(), ALIGN_C, 0.f);
            text(vg, x + PAIR, Y_CV - 16.f, "LIVE", 7.f, warm(), ALIGN_C, 0.5f);
            text(vg, x - PAIR, Y_TIN - 16.f, "T.IN", 7.f, dim());
            text(vg, x + PAIR, Y_TIN - 16.f, "LEVEL", 7.f, dim(), ALIGN_C, 0.f);
            text(vg, x - PAIR, Y_OUT - 16.f, "T.OUT", 7.f, dim(), ALIGN_C, 0.f);
            text(vg, x + PAIR, Y_OUT - 16.f, "OUT", 7.f, dim());
        }

        // ---- display housings ----
        bezel(vg, GRID_X, GRID_Y, GRID_W, GRID_H);
        screen(vg, GRID_X, GRID_Y, GRID_W, GRID_H);
        bezel(vg, SIDE_X, STYLE_Y, SIDE_W, STYLE_H);
        screen(vg, SIDE_X, STYLE_Y, SIDE_W, STYLE_H);
        bezel(vg, SIDE_X, WAVE_Y, SIDE_W, WAVE_H);
        screen(vg, SIDE_X, WAVE_Y, SIDE_W, WAVE_H);
        bezel(vg, SIDE_X, SPEC_Y, SIDE_W, SPEC_H);
        screen(vg, SIDE_X, SPEC_Y, SIDE_W, SPEC_H);
    }

    // ---- live layer ----

    inline void drawGrid(NVGcontext *vg, const Frame &f)
    {
        using namespace agmm;
        const dnb::Engine &e = *f.engine;
        const float y0 = GRID_Y + 1.5f;
        const int playing = f.stutter ? e.stutterStep : e.step;

        for (int s = 0; s < dnb::STEPS; s++)
            if (((s / 4) & 1) == 0)
                fillRect(vg, CELL_X + s * CELL_W, GRID_Y, CELL_W, GRID_H, nvgRGBA(255, 255, 255, 10));
        for (int s = 4; s < dnb::STEPS; s += 4)
            fillRect(vg, CELL_X + s * CELL_W - 0.5f, GRID_Y, 1.f, GRID_H, nvgRGBA(255, 255, 255, 30));
        if (e.step >= 0)
            fillRect(vg, CELL_X + e.step * CELL_W, GRID_Y, CELL_W, GRID_H, nvgRGBA(0x3d, 0xe0, 0xff, 34));

        for (int l = 0; l < dnb::LANES; l++)
        {
            const float y = y0 + l * ROW_H;
            const bool sounding = e.meter[l] > 0.08f;
            NVGcolor name = f.patched[l] ? warm() : (sounding ? bright() : dim());
            if (!f.on[l])
                name = withA(name, 0.4f);
            text(vg, GRID_X + 4.f, y + ROW_H / 2.f, dnb::laneShort(l), 7.f, name, ALIGN_L, 0.5f);

            for (int s = 0; s < dnb::STEPS; s++)
            {
                const dnb::Cell &c = e.grid[l][s];
                const float x = CELL_X + s * CELL_W + 1.5f;
                if (c.vel <= 0.f)
                {
                    fillRect(vg, x + CELL_W / 2.f - 2.5f, y + ROW_H / 2.f - 0.5f, 2.f, 1.f, nvgRGBA(255, 255, 255, 26));
                    continue;
                }
                NVGcolor col = c.hits > 1 ? warm() : (c.moved ? violet() : accent());
                float alpha = 0.3f + 0.7f * c.vel;
                if (!f.on[l])
                    alpha *= 0.3f;
                if (s == playing)
                    col = nvgRGB(0xff, 0xff, 0xff);
                // the block shifts right with swing and micro-timing
                const float shift = c.delay * 8.f;
                const float w = (CELL_W - 3.f - shift) / c.hits;
                for (int h = 0; h < c.hits; h++)
                    fillRect(vg, x + shift + h * w, y + 1.25f, w - (c.hits > 1 ? 1.f : 0.f), ROW_H - 2.5f,
                             withA(col, alpha * (1.f - 0.15f * h)));
            }
        }
        if (e.step >= 0)
        {
            const float frac = (float)std::min(e.sinceStep / std::max(e.stepLen, 1.0), 1.0);
            fillRect(vg, CELL_X + (e.step + frac) * CELL_W, GRID_Y, 1.f, GRID_H, bright());
        }
    }

    inline void drawWave(NVGcontext *vg, const Frame &f)
    {
        using namespace agmm;
        const dnb::Engine &e = *f.engine;
        const float mid = WAVE_Y + WAVE_H / 2.f + 4.f;
        const float colW = (SIDE_W - 6.f) / dnb::WAVE_COLS;
        for (int s = 0; s <= dnb::STEPS; s += 4)
            fillRect(vg, SIDE_X + 3.f + s * (SIDE_W - 6.f) / dnb::STEPS - 0.5f, WAVE_Y + 11.f, 1.f, WAVE_H - 13.f,
                     nvgRGBA(255, 255, 255, 24));
        fillRect(vg, SIDE_X + 3.f, mid - 0.5f, SIDE_W - 6.f, 1.f, withA(accent(), 0.25f));
        for (int i = 0; i < dnb::WAVE_COLS; i++)
        {
            const float a = dnb::clampf(e.wave[i] / 1.6f, 0.f, 1.f) * (WAVE_H / 2.f - 7.f);
            if (a < 0.3f)
                continue;
            const bool fresh = e.step >= 0 && i <= e.waveCol;
            fillRect(vg, SIDE_X + 3.f + i * colW, mid - a, colW * 0.75f, 2.f * a,
                     withA(accent(), fresh ? 0.95f : 0.35f));
        }
        if (e.step >= 0)
            fillRect(vg, SIDE_X + 3.f + (e.waveCol + 1) * colW, WAVE_Y + 11.f, 1.f, WAVE_H - 13.f, bright());
        text(vg, SIDE_X + 5.f, WAVE_Y + 7.f, "BAR WAVEFORM", 7.f, dim(), ALIGN_L, 1.f);
    }

    // Radix-2 FFT, computed on the UI thread.
    inline void fft(float *re, float *im, int n)
    {
        for (int i = 1, j = 0; i < n; i++)
        {
            int bit = n >> 1;
            for (; j & bit; bit >>= 1)
                j ^= bit;
            j ^= bit;
            if (i < j)
            {
                std::swap(re[i], re[j]);
                std::swap(im[i], im[j]);
            }
        }
        for (int len = 2; len <= n; len <<= 1)
        {
            const float ang = -6.28318530718f / len;
            for (int i = 0; i < n; i += len)
                for (int k = 0; k < len / 2; k++)
                {
                    const float c = std::cos(ang * k), s = std::sin(ang * k);
                    const int a = i + k, b = a + len / 2;
                    const float tr = re[b] * c - im[b] * s, ti = re[b] * s + im[b] * c;
                    re[b] = re[a] - tr;
                    im[b] = im[a] - ti;
                    re[a] += tr;
                    im[a] += ti;
                }
        }
    }

    constexpr int BANDS = 32;

    // Fills `bands` with 0..1 levels on a log frequency axis (60 dB range).
    inline void spectrum(const dnb::Engine &e, float *bands)
    {
        const int N = dnb::SPEC_SIZE;
        float re[dnb::SPEC_SIZE], im[dnb::SPEC_SIZE];
        const int start = e.specPos;
        for (int i = 0; i < N; i++)
        {
            const float win = 0.5f - 0.5f * std::cos(6.28318530718f * i / (N - 1));
            re[i] = e.spec[(start + i) % N] * win;
            im[i] = 0.f;
        }
        fft(re, im, N);
        const float binHz = e.sr / N;
        const float lo = 50.f, hi = std::min(18000.f, e.sr * 0.45f);
        for (int b = 0; b < BANDS; b++)
        {
            const float f0 = lo * std::pow(hi / lo, (float)b / BANDS);
            const float f1 = lo * std::pow(hi / lo, (float)(b + 1) / BANDS);
            auto mag = [&](int i) { return std::sqrt(re[i] * re[i] + im[i] * im[i]) * 4.f / N; };
            // interpolate at the band centre, then take any stronger bin inside the band
            const float pos = dnb::clampf(std::sqrt(f0 * f1) / binHz, 1.f, N / 2 - 2.f);
            const int p = (int)pos;
            float m = mag(p) + (pos - p) * (mag(p + 1) - mag(p));
            const int i1 = std::min(N / 2 - 1, (int)(f1 / binHz));
            for (int i = std::max(1, (int)std::ceil(f0 / binHz)); i <= i1; i++)
                m = std::max(m, mag(i));
            const float db = 20.f * std::log10(m + 1e-6f);
            bands[b] = dnb::clampf((db + 60.f) / 60.f, 0.f, 1.f);
        }
    }

    // `bands` holds the smoothed display values owned by the caller.
    inline void drawSpectrum(NVGcontext *vg, const float *bands)
    {
        using namespace agmm;
        const float w = (SIDE_W - 6.f) / BANDS;
        const float base = SPEC_Y + SPEC_H - 9.f;
        const float hmax = SPEC_H - 19.f;
        for (int g = 1; g <= 2; g++)
            fillRect(vg, SIDE_X + 3.f, base - hmax * g / 2.f, SIDE_W - 6.f, 0.5f, nvgRGBA(255, 255, 255, 24));
        for (int b = 0; b < BANDS; b++)
        {
            const float h = std::max(bands[b] * hmax, 0.7f);
            const float x = SIDE_X + 3.f + b * w;
            fillRect(vg, x, base - h, w - 1.5f, h, withA(accent(), 0.75f));
            fillRect(vg, x, base - h - 1.5f, w - 1.5f, 1.2f, bright());
        }
        text(vg, SIDE_X + 5.f, SPEC_Y + 7.f, "SPECTRUM", 7.f, dim(), ALIGN_L, 1.f);
        text(vg, SIDE_X + 4.f, base + 5.f, "50", 7.f, dim(), ALIGN_L);
        text(vg, SIDE_X + SIDE_W * 0.51f, base + 5.f, "1k", 7.f, dim(), ALIGN_C);
        text(vg, SIDE_X + SIDE_W - 4.f, base + 5.f, "18k", 7.f, dim(), ALIGN_R);
    }

    inline void drawStatus(NVGcontext *vg, const Frame &f)
    {
        using namespace agmm;
        const dnb::Engine &e = *f.engine;
        char buf[32];
        const bool waiting = e.external && !e.locked;
        if (waiting)
            std::snprintf(buf, sizeof(buf), "---");
        else
            std::snprintf(buf, sizeof(buf), "%.1f", e.bpmShown);
        text(vg, STAT_X + 6.f, STAT_Y + 11.f, buf, 15.f, f.run ? bright() : dim(), ALIGN_L, 0.f);
        text(vg, STAT_X + 51.f, STAT_Y + 12.f, "BPM", 7.f, dim(), ALIGN_L);

        static const char *res[4] = {"1/4", "1/8", "1/16", "24PQ"};
        if (e.external)
            std::snprintf(buf, sizeof(buf), "EXT %s", res[std::min(std::max(f.clockRes, 0), 3)]);
        else
            std::snprintf(buf, sizeof(buf), "INT");
        chip(vg, STAT_X + STAT_W - 55.f, STAT_Y + 5.f, 50.f, 12.f, buf, true, waiting ? warm() : accent());

        text(vg, STAT_X + 6.f, STAT_Y + 27.f, dnb::styleName(f.style), 8.f, textCol(), ALIGN_L, 0.5f);

        // bar position inside the four-bar phrase, then the four beats
        const char *state = !f.run ? "STOP" : (f.stutter ? "STUT" : (f.freeze ? "HOLD" : nullptr));
        if (state)
            text(vg, STAT_X + 136.f, STAT_Y + 27.f, state, 8.f, warm(), ALIGN_C);
        else
        {
            std::snprintf(buf, sizeof(buf), "%d/4", (e.patternBar & 3) + 1);
            text(vg, STAT_X + 136.f, STAT_Y + 27.f, buf, 8.f, (e.patternBar & 3) == 3 ? violet() : dim(), ALIGN_C);
        }
        for (int b = 0; b < 4; b++)
            fillRect(vg, STAT_X + STAT_W - 49.f + 11.f * b, STAT_Y + 23.f, 8.f, 8.f,
                     (e.step >= 0 && e.step / 4 == b) ? (b == 0 ? warm() : accent()) : nvgRGBA(255, 255, 255, 30));
    }

    // Pitch readout beside the knob. With V/OCT or LIVE patched, a ring around the knob
    // follows the effective pitch (violet: V/OCT, orange: LIVE).
    inline void drawPitch(NVGcontext *vg, const Frame &f, int i)
    {
        using namespace agmm;
        const float x = stripX(i);
        const float semi = f.engine->octaves[i] * 12.f;
        const bool modulated = f.voct[i] || f.live[i];
        const NVGcolor col = f.live[i] ? warm() : (f.voct[i] ? violet() : (std::fabs(semi) > 0.05f ? accent() : dim()));
        char buf[8];
        const int shown = (int)std::floor(semi + 0.5f);
        std::snprintf(buf, sizeof(buf), shown == 0 ? "0" : "%+d", shown);
        text(vg, x + 22.f, Y_PITCH, buf, 7.f, col, ALIGN_C, 0.f);
        if (!modulated)
            return;
        // same sweep as the knob: +/-0.83 pi around 12 o'clock for +/-24 semitones
        const float top = -1.5707963f;
        const float end = top + dnb::clampf(semi / 24.f, -1.f, 1.f) * 0.83f * 3.14159265f;
        nvgBeginPath(vg);
        nvgArc(vg, x, Y_PITCH, 14.2f, top - 0.83f * 3.14159265f, top + 0.83f * 3.14159265f, NVG_CW);
        nvgStrokeColor(vg, withA(col, 0.22f));
        nvgStrokeWidth(vg, 2.f);
        nvgStroke(vg);
        nvgBeginPath(vg);
        nvgArc(vg, x, Y_PITCH, 14.2f, std::min(top, end), std::max(top, end) + 0.04f, NVG_CW);
        nvgStrokeColor(vg, col);
        nvgStroke(vg);
    }

    // Current style: number, name, family and typical tempo. The arrows are clickable.
    inline void drawStyle(NVGcontext *vg, const Frame &f)
    {
        using namespace agmm;
        const dnb::Style &st = dnb::style(f.style);
        const float cx = SIDE_X + SIDE_W / 2.f;
        char buf[64];
        text(vg, SIDE_X + 12.f, STYLE_Y + STYLE_H / 2.f, "<", 14.f, accent(), ALIGN_C);
        text(vg, SIDE_X + SIDE_W - 12.f, STYLE_Y + STYLE_H / 2.f, ">", 14.f, accent(), ALIGN_C);
        text(vg, cx, STYLE_Y + 10.f, st.name, 12.f, f.styleCv ? violet() : bright(), ALIGN_C, 1.f);
        std::snprintf(buf, sizeof(buf), "%s  /  %d BPM", dnb::familyName(st.family), st.bpm);
        text(vg, cx - 18.f, STYLE_Y + 23.f, buf, 7.f, dim(), ALIGN_C);
        const int number = std::min(std::max(f.style, 0), dnb::styleCount() - 1) + 1;
        std::snprintf(buf, sizeof(buf), "%02d/%d", number, dnb::styleCount());
        text(vg, SIDE_X + SIDE_W - 26.f, STYLE_Y + 23.f, buf, 7.f, textCol(), ALIGN_R);
        // position in the list
        const float track = SIDE_W - 48.f;
        fillRect(vg, SIDE_X + 24.f, STYLE_Y + STYLE_H - 1.5f, track, 1.f, nvgRGBA(255, 255, 255, 30));
        fillRect(vg, SIDE_X + 24.f + (track - 8.f) * (number - 1) / std::max(dnb::styleCount() - 1, 1),
                 STYLE_Y + STYLE_H - 2.f, 8.f, 2.f, accent());
    }

    inline void drawStrips(NVGcontext *vg, const Frame &f)
    {
        using namespace agmm;
        const dnb::Engine &e = *f.engine;
        for (int i = 0; i < dnb::LANES; i++)
        {
            const float x = stripX(i);
            const float lv = dnb::clampf(e.meter[i], 0.f, 1.f);
            NVGcolor name = !f.on[i] ? withA(dim(), 0.5f) : (lv > 0.08f ? bright() : textCol());
            text(vg, x, 186.f, dnb::laneShort(i), 8.f, name, ALIGN_C, 0.5f);
            meter(vg, x - 26.f, 195.f, 3.f, 25.f, std::sqrt(lv));
            drawPitch(vg, f, i);
        }
    }

    inline void drawLive(NVGcontext *vg, const Frame &f, const float *bands)
    {
        if (!f.engine)
            return;
        drawGrid(vg, f);
        drawStyle(vg, f);
        drawWave(vg, f);
        drawSpectrum(vg, bands);
        drawStatus(vg, f);
        drawStrips(vg, f);
    }

} // namespace dnbview