#pragma once
#include "plugin.hpp"
#include "AgmmViz.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>

// ============================================================
// Click-to-cycle display for Black Hole
// ============================================================
// One view at a time: WAVE -> DECAY -> METERS -> SPECTRUM -> STEREO ->
// LINES -> WAVE ... (left click on the screen).
//
// HoleData is filled by the audio thread and only read by the UI thread.
// An occasional torn value is harmless because it only affects one frame.
namespace bh
{
    enum View
    {
        VIEW_WAVE,
        VIEW_DECAY,
        VIEW_METERS,
        VIEW_SPECTRUM,
        VIEW_STEREO,
        VIEW_LINES,
        VIEWS_LEN
    };

    static const int RING = 4096; // power of two
    static const int HIST = 200;  // 200 x 25 ms = 5 s
    static const int LINES = 6;

    struct HoleData
    {
        // Raw output, decimated to roughly 44.1..48 kHz.
        float ringL[RING] = {};
        float ringR[RING] = {};
        int ringPos = 0;
        int skip = 0;

        // Peak level history for the decay view.
        float hist[HIST] = {};
        int histPos = 0;
        float histPeak = 0.f;
        float histTime = 0.f;

        // Meters (volts).
        float level[2] = {};
        float hold[2] = {};
        float holdTime[2] = {};

        // Per delay line activity (volts).
        float line[LINES] = {};

        void trackLine(int i, float v, float decay)
        {
            line[i] = std::max(v, line[i] * decay);
        }

        void process(float l, float r, float sr, float dt)
        {
            int decim = std::max(1, (int)(sr / 44100.f + 0.25f));
            if (++skip >= decim)
            {
                skip = 0;
                ringL[ringPos] = l;
                ringR[ringPos] = r;
                ringPos = (ringPos + 1) & (RING - 1);
            }

            histPeak = std::max(histPeak, std::max(std::fabs(l), std::fabs(r)));
            histTime += dt;
            if (histTime >= 0.025f)
            {
                hist[histPos] = histPeak;
                histPos = (histPos + 1) % HIST;
                histPeak = 0.f;
                histTime -= 0.025f;
            }

            const float in[2] = {std::fabs(l), std::fabs(r)};
            for (int c = 0; c < 2; ++c)
            {
                level[c] = std::max(in[c], level[c] * (1.f - 8.f * dt));
                if (in[c] >= hold[c])
                {
                    hold[c] = in[c];
                    holdTime[c] = 0.f;
                }
                else
                {
                    holdTime[c] += dt;
                    if (holdTime[c] > 1.2f)
                        hold[c] *= 1.f - 4.f * dt;
                }
            }
        }
    };

    // Maps volts to 0..1 over a 60 dB range (10 V = full scale).
    inline float dbNorm(float volts)
    {
        float db = 20.f * std::log10(std::max(volts, 1e-5f) / 10.f);
        return clamp((db + 60.f) / 60.f, 0.f, 1.f);
    }

    // In-place radix-2 FFT, n must be a power of two.
    inline void fft(float *re, float *im, int n)
    {
        for (int i = 1, j = 0; i < n; ++i)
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
            float ang = -2.f * (float)M_PI / len;
            float wr = std::cos(ang), wi = std::sin(ang);
            for (int i = 0; i < n; i += len)
            {
                float cr = 1.f, ci = 0.f;
                for (int k = 0; k < len / 2; ++k)
                {
                    int a = i + k, b = a + len / 2;
                    float tr = re[b] * cr - im[b] * ci;
                    float ti = re[b] * ci + im[b] * cr;
                    re[b] = re[a] - tr;
                    im[b] = im[a] - ti;
                    re[a] += tr;
                    im[a] += ti;
                    float next = cr * wr - ci * wi;
                    ci = cr * wi + ci * wr;
                    cr = next;
                }
            }
        }
    }

    // Screen (clickable) plus a row of four readouts underneath.
    struct HoleDisplay : Widget
    {
        static constexpr float W = 212.f;
        static constexpr float SCREEN_H = 85.f;

        HoleData *data = nullptr;    // null in the module browser
        int *view = nullptr;         // owned by the module
        float *rt60 = nullptr;       // owned by the module
        std::function<void(int, char *, size_t)> readout;
        float bandPeak[16] = {};

        HoleDisplay()
        {
            box.size = Vec(W, 101.f);
        }

        int currentView() const
        {
            return view ? clamp(*view, 0, VIEWS_LEN - 1) : VIEW_WAVE;
        }

        void onButton(const ButtonEvent &e) override
        {
            if (view && e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT && e.pos.y < SCREEN_H)
            {
                *view = (currentView() + 1) % VIEWS_LEN;
                e.consume(this);
                return;
            }
            Widget::onButton(e); // right click still opens the module menu
        }

        static NVGcolor cyan(int a = 255) { return nvgRGBA(80, 210, 255, a); }
        static NVGcolor amber(int a = 255) { return nvgRGBA(255, 170, 70, a); }
        static NVGcolor grid() { return nvgRGBA(255, 255, 255, 28); }

        static void line(NVGcontext *vg, float x1, float y1, float x2, float y2, NVGcolor c, float w = 1.f)
        {
            nvgBeginPath(vg);
            nvgMoveTo(vg, x1, y1);
            nvgLineTo(vg, x2, y2);
            nvgStrokeColor(vg, c);
            nvgStrokeWidth(vg, w);
            nvgStroke(vg);
        }

        static void rect(NVGcontext *vg, float x, float y, float w, float h, NVGcolor c)
        {
            nvgBeginPath(vg);
            nvgRect(vg, x, y, w, h);
            nvgFillColor(vg, c);
            nvgFill(vg);
        }

        // Sample from the ring, `age` samples behind the write position.
        static float at(const float *ring, int pos, int age)
        {
            return ring[(pos - 1 - age) & (RING - 1)];
        }

        void draw(const DrawArgs &args) override
        {
            NVGcontext *vg = args.vg;
            nvgBeginPath(vg);
            nvgRoundedRect(vg, 0.f, 0.f, W, SCREEN_H, 3.f);
            nvgFillColor(vg, nvgRGB(6, 8, 14));
            nvgFill(vg);
            nvgStrokeColor(vg, grid());
            nvgStrokeWidth(vg, 1.f);
            nvgStroke(vg);
        }

        // Layer 1 stays lit when the room lights are dimmed.
        void drawLayer(const DrawArgs &args, int layer) override
        {
            if (layer == 1)
            {
                using namespace agmm::viz;
                NVGcontext *vg = args.vg;
                static const char *NAMES[VIEWS_LEN] = {"WAVE", "DECAY", "METERS", "SPECTRUM", "STEREO", "LINES"};
                int v = currentView();

                nvgSave(vg);
                nvgScissor(vg, 1.f, 1.f, W - 2.f, SCREEN_H - 2.f);
                switch (v)
                {
                case VIEW_WAVE: drawWave(vg); break;
                case VIEW_DECAY: drawDecay(vg); break;
                case VIEW_METERS: drawMeters(vg); break;
                case VIEW_SPECTRUM: drawSpectrum(vg); break;
                case VIEW_STEREO: drawStereo(vg); break;
                default: drawLines(vg); break;
                }
                nvgRestore(vg);

                drawText(vg, 27.f, 8.f, NAMES[v], 7.f, colDim(), ALIGN_C, 0.5f);
                for (int i = 0; i < VIEWS_LEN; ++i)
                    rect(vg, W - 42.f + 6.f * i, 6.f, 3.f, 3.f, i == v ? cyan() : grid());

                for (int i = 0; i < 4 && readout; ++i)
                {
                    char buf[32];
                    readout(i, buf, sizeof(buf));
                    drawText(vg, W * (i + 0.5f) / 4.f, 94.f, buf, 7.5f, colDim(), ALIGN_C, 0.f);
                }
            }
            Widget::drawLayer(args, layer);
        }

        void drawWave(NVGcontext *vg)
        {
            const float mid = 48.f, amp = 32.f;
            const int span = 1024; // about 23 ms
            line(vg, 4.f, mid, W - 4.f, mid, grid());

            // Trigger on the newest rising zero crossing of L.
            int start = span;
            if (data)
            {
                int pos = data->ringPos;
                for (int age = span; age < 3 * span; ++age)
                {
                    if (at(data->ringL, pos, age) >= 0.f && at(data->ringL, pos, age + 1) < 0.f)
                    {
                        start = age;
                        break;
                    }
                }
            }

            // Auto-scale so quiet tails stay visible (minimum 1 V full scale).
            float peak = 1.f;
            if (data)
            {
                for (int i = 0; i < span; ++i)
                {
                    peak = std::max(peak, std::fabs(at(data->ringL, data->ringPos, start - i)));
                    peak = std::max(peak, std::fabs(at(data->ringR, data->ringPos, start - i)));
                }
            }

            for (int c = 1; c >= 0; --c) // R first, L on top
            {
                nvgBeginPath(vg);
                const int N = 208;
                for (int x = 0; x < N; ++x)
                {
                    int i = x * span / N;
                    float s = data ? at(c ? data->ringR : data->ringL, data->ringPos, start - i)
                                   : 0.6f * std::sin(x * 0.12f + c) * std::exp(-x / 160.f);
                    float y = mid - amp * clamp(s / peak, -1.f, 1.f);
                    if (x == 0)
                        nvgMoveTo(vg, 2.f + x, y);
                    else
                        nvgLineTo(vg, 2.f + x, y);
                }
                nvgStrokeColor(vg, c ? amber(150) : cyan());
                nvgStrokeWidth(vg, 1.f);
                nvgStroke(vg);
            }
        }

        void drawDecay(NVGcontext *vg)
        {
            const float top = 16.f, h = 65.f, x0 = 6.f, w = 200.f;
            for (int db = 0; db <= 60; db += 20)
                line(vg, x0, top + h * db / 60.f, x0 + w, top + h * db / 60.f, grid());
            if (!data)
                return;

            int loudest = 0;
            float loudestV = 0.f;
            for (int i = 0; i < HIST; ++i) // i = 0 is the oldest
            {
                float v = data->hist[(data->histPos + i) % HIST];
                float n = dbNorm(v);
                rect(vg, x0 + i, top + h * (1.f - n), 1.f, h * n, cyan(150));
                if (v >= loudestV)
                {
                    loudestV = v;
                    loudest = i;
                }
            }

            // RT60 slope starting at the loudest point: 60 dB per rt60 seconds.
            if (rt60 && loudestV > 0.01f)
            {
                float y = top + h * (1.f - dbNorm(loudestV));
                float x = x0 + loudest;
                line(vg, x, y, x + *rt60 / 0.025f, y + h, amber(), 1.2f);
            }
        }

        void drawMeters(NVGcontext *vg)
        {
            using namespace agmm::viz;
            const float x0 = 20.f, w = 184.f;
            for (int db = 0; db <= 60; db += 12)
            {
                float x = x0 + w * (1.f - db / 60.f);
                line(vg, x, 18.f, x, 70.f, grid());
                char buf[8];
                snprintf(buf, sizeof(buf), "%d", -db);
                drawText(vg, std::min(x, x0 + w - 4.f), 77.f, buf, 6.f, colDim(), ALIGN_C, 0.f);
            }
            for (int c = 0; c < 2; ++c)
            {
                float y = 23.f + 26.f * c;
                drawText(vg, 10.f, y + 8.f, c ? "R" : "L", 8.f, colDim(), ALIGN_C, 0.f);
                if (!data)
                    continue;
                rect(vg, x0, y, w * dbNorm(data->level[c]), 16.f, c ? amber(210) : cyan(210));
                rect(vg, x0 + w * dbNorm(data->hold[c]) - 2.f, y, 2.f, 16.f, nvgRGB(255, 255, 255));
            }
        }

        void drawSpectrum(NVGcontext *vg)
        {
            const int N = 2048, BANDS = 16;
            float re[N], im[N];
            for (int i = 0; i < N; ++i)
            {
                float s = data ? 0.5f * (at(data->ringL, data->ringPos, N - 1 - i) +
                                         at(data->ringR, data->ringPos, N - 1 - i))
                               : 0.f;
                re[i] = s * (0.5f - 0.5f * std::cos(2.f * (float)M_PI * i / (N - 1)));
                im[i] = 0.f;
            }
            fft(re, im, N);

            const float top = 16.f, h = 65.f;
            const float ratio = (float)(N / 2 - 1) / 2.f; // bins 2..1023, log spaced
            int lo = 2;
            for (int b = 0; b < BANDS; ++b)
            {
                int hi = std::max(lo + 1, (int)(2.f * std::pow(ratio, (b + 1) / (float)BANDS)));
                float mag = 0.f;
                for (int k = lo; k < hi && k < N / 2; ++k)
                    mag = std::max(mag, std::sqrt(re[k] * re[k] + im[k] * im[k]));
                lo = hi;

                // A full-scale sine through a Hann window peaks at N / 4.
                float n = dbNorm(mag * 4.f / N);
                bandPeak[b] = std::max(n, bandPeak[b] - 0.006f);

                float x = 6.f + 12.5f * b;
                rect(vg, x, top + h * (1.f - n), 10.f, h * n, cyan(200));
                rect(vg, x, top + h * (1.f - bandPeak[b]), 10.f, 1.5f, amber());
            }
        }

        void drawStereo(NVGcontext *vg)
        {
            using namespace agmm::viz;
            // Goniometer on the left, correlation meter on the right.
            const float cx = 80.f, cy = 43.f, r = 38.f;
            line(vg, cx, cy - r, cx, cy + r, grid());
            line(vg, cx - r, cy, cx + r, cy, grid());

            float sumLR = 0.f, sumLL = 0.f, sumRR = 0.f, peak = 1.f;
            const int N = 1024;
            if (data)
            {
                for (int i = 0; i < N; ++i)
                {
                    float l = at(data->ringL, data->ringPos, i);
                    float rr = at(data->ringR, data->ringPos, i);
                    sumLR += l * rr;
                    sumLL += l * l;
                    sumRR += rr * rr;
                    peak = std::max(peak, std::max(std::fabs(l), std::fabs(rr)));
                }
                nvgBeginPath(vg);
                for (int i = 0; i < N; i += 2)
                {
                    float l = at(data->ringL, data->ringPos, i) / peak;
                    float rr = at(data->ringR, data->ringPos, i) / peak;
                    // Mono is vertical, anti-phase is horizontal.
                    float x = cx + 0.5f * r * (rr - l);
                    float y = cy - 0.5f * r * (l + rr);
                    nvgRect(vg, x, y, 1.f, 1.f);
                }
                nvgFillColor(vg, cyan(200));
                nvgFill(vg);
            }

            float den = std::sqrt(sumLL * sumRR);
            float corr = den > 1e-6f ? clamp(sumLR / den, -1.f, 1.f) : 0.f;
            const float x0 = 136.f, w = 66.f, y = 46.f;
            drawText(vg, x0 + w / 2.f, 32.f, "CORRELATION", 6.5f, colDim(), ALIGN_C, 0.5f);
            rect(vg, x0, y, w, 6.f, grid());
            rect(vg, x0 + (corr + 1.f) * 0.5f * w - 1.5f, y - 2.f, 3.f, 10.f, corr < 0.f ? amber() : cyan());
            drawText(vg, x0, 61.f, "-1", 6.f, colDim(), ALIGN_C, 0.f);
            drawText(vg, x0 + w / 2.f, 61.f, "0", 6.f, colDim(), ALIGN_C, 0.f);
            drawText(vg, x0 + w, 61.f, "+1", 6.f, colDim(), ALIGN_C, 0.f);
        }

        void drawLines(NVGcontext *vg)
        {
            using namespace agmm::viz;
            const float top = 16.f, h = 56.f;
            for (int i = 0; i < LINES; ++i)
            {
                float x = 14.f + 32.f * i;
                float n = data ? dbNorm(data->line[i]) : 0.f;
                rect(vg, x, top, 24.f, h, nvgRGBA(255, 255, 255, 12));
                rect(vg, x, top + h * (1.f - n), 24.f, h * n, cyan(200));
                char buf[4];
                snprintf(buf, sizeof(buf), "%d", i + 1);
                drawText(vg, x + 12.f, 78.f, buf, 6.5f, colDim(), ALIGN_C, 0.f);
            }
        }
    };

} // namespace bh