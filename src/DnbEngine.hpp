// DnbEngine.hpp - sound engine, clock and breakbeat generator of the AGMM DNB module.
// Pure C++11 with no Rack dependency, so it can be tested on its own.
//
// All sounds are synthesized. The three "break" voices are drum-synth
// interpretations of the classic breaks, not samples of the recordings.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>
#include "DnbStyles.hpp"
#include "DnbPattern.hpp"

namespace dnb
{

    constexpr int WAVE_COLS = 128; // bar waveform display resolution
    constexpr int SPEC_SIZE = 2048;// samples kept for the spectrum display
    constexpr float TWO_PI = 6.28318530718f;

    inline const char *laneShort(int i)
    {
        static const char *n[LANES] = {"AMEN", "THINK", "APACH", "KICK", "SNARE", "GHOST", "HAT", "RIM",
                                       "DUB", "CONGA", "BONGO", "SHAKE", "METAL", "GLTCH", "REV"};
        return n[i];
    }

    inline const char *laneName(int i)
    {
        static const char *n[LANES] = {"Amen break", "Think break", "Apache break", "Jungle kick",
                                       "Jungle snare", "Ghost snare", "Break hi-hat", "Dub rimshot",
                                       "Dub percussion", "Tribal conga", "Bongo", "Shaker",
                                       "Metallic hit", "Glitch percussion", "Reverse cymbal"};
        return n[i];
    }

    inline float clampf(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }

    struct Rng
    {
        uint32_t s;
        explicit Rng(uint32_t seed = 0x1234567u) : s(seed ? seed : 1u) {}
        uint32_t next()
        {
            s ^= s << 13;
            s ^= s >> 17;
            s ^= s << 5;
            return s;
        }
        float uni() { return (next() >> 8) * (1.f / 16777216.f); } // [0, 1)
        float bi() { return 2.f * uni() - 1.f; }                  // [-1, 1)
    };

    // Topology-preserving state variable filter, stable under fast modulation.
    struct Svf
    {
        float ic1 = 0.f, ic2 = 0.f, k = 1.f, a1 = 0.f, a2 = 0.f, a3 = 0.f;
        float lp = 0.f, bp = 0.f, hp = 0.f;
        void set(float fc, float q, float sr)
        {
            fc = clampf(fc, 10.f, sr * 0.45f);
            const float g = std::tan(3.14159265f * fc / sr);
            k = 1.f / q;
            a1 = 1.f / (1.f + g * (g + k));
            a2 = g * a1;
            a3 = g * a2;
        }
        void process(float v0)
        {
            const float v3 = v0 - ic2;
            const float v1 = a1 * ic1 + a2 * v3;
            const float v2 = ic2 + a2 * ic1 + a3 * v3;
            ic1 = 2.f * v1 - ic1;
            ic2 = 2.f * v2 - ic2;
            bp = v1;
            lp = v2;
            hp = v0 - k * v1 - v2;
        }
        void clear() { ic1 = ic2 = lp = bp = hp = 0.f; }
    };

    // Rising-edge detector with Rack's usual 0.1 V / 1 V hysteresis.
    struct Edge
    {
        bool high = false;
        bool process(float v)
        {
            if (high)
            {
                if (v <= 0.1f)
                    high = false;
                return false;
            }
            if (v >= 1.f)
            {
                high = true;
                return true;
            }
            return false;
        }
    };

    // -------------------------------------------------------------------------
    // Voices
    // -------------------------------------------------------------------------

    // 32-slice (two bar) hit maps of the synthesized breaks. Digits are velocity.
    struct BreakMap
    {
        const char *kick, *snare, *cym;
        float kickHz, snareHz, snareDec, cymHz, cymDec, drive, toneHz;
    };

    inline const BreakMap &breakMap(int i)
    {
        static const BreakMap m[3] = {
            {"9.9.......99....9.9.......99....",
             "....9..5.5..9..5....9..5.5..9..5",
             "7.5.7.5.7.5.7.5.7.5.7.5.7.5.7.5.",
             62.f, 220.f, 0.085f, 5200.f, 0.090f, 1.8f, 9000.f},
            {"9.......9.9.....9..9....9.9.....",
             "....9..4.4..9..4....9..4.4..9.4.",
             "64646464646464646464646464646464",
             74.f, 255.f, 0.065f, 7000.f, 0.045f, 1.3f, 12000.f},
            {"9..9..9...9.....9..9..9...9..9..",
             "....9..5....9.......9..5....9.55",
             "7.7.7.7.7.7.7.7.7.7.7.7.7.7.7.7.",
             55.f, 180.f, 0.120f, 3800.f, 0.070f, 2.2f, 7000.f}};
        return m[i];
    }

    inline float digit(char c) { return (c >= '1' && c <= '9') ? (c - '0') / 9.f : 0.f; }

    inline bool breakHasHit(int brk, int slice)
    {
        const BreakMap &m = breakMap(brk);
        return digit(m.kick[slice]) > 0.f || digit(m.snare[slice]) > 0.f || digit(m.cym[slice]) > 0.f;
    }

    struct Voice
    {
        int type = 0;
        float sr = 44100.f;
        bool active = false;
        float t = 0.f;                         // seconds since the last trigger
        float vel = 0.f, hitRatio = 1.f;       // per-hit velocity and pitch drift
        float ph[6] = {0.f, 0.f, 0.f, 0.f, 0.f, 0.f};
        float env[4] = {0.f, 0.f, 0.f, 0.f};
        float dec[4] = {0.f, 0.f, 0.f, 0.f};
        float residual = 0.f, residualDec = 0.f, last = 0.f; // retrigger declick
        float length = 0.5f;                   // reverse cymbal length in seconds
        float held = 0.f, holdPhase = 0.f;     // glitch sample & hold
        int variant = 0, counter = 0;
        int control = 0;
        uint32_t glitchSeed = 1;
        Svf f1, f2;
        Rng rng;

        void init(int type_, float sr_)
        {
            type = type_;
            sr = sr_;
            rng = Rng(0x9E3779B9u * (type_ + 1));
            active = false;
            residual = last = 0.f;
            residualDec = std::exp(-1.f / (0.0008f * sr));
            f1.clear();
            f2.clear();
            control = 0;
            for (int i = 0; i < 4; i++)
                env[i] = 0.f;
        }

        float coef(float tau) const { return std::exp(-1.f / (std::max(tau, 0.0005f) * sr)); }

        float osc(int i, float hz)
        {
            ph[i] += std::min(hz / sr, 0.49f);
            if (ph[i] >= 1.f)
                ph[i] -= 1.f;
            return std::sin(TWO_PI * ph[i]);
        }

        float square(int i, float hz)
        {
            ph[i] += std::min(hz / sr, 0.49f);
            if (ph[i] >= 1.f)
                ph[i] -= 1.f;
            return ph[i] < 0.5f ? 1.f : -1.f;
        }

        void trigger(float v, float ratio, float knobRatio, int slice, bool accent, float stepSec)
        {
            residual = last;
            vel = v;
            hitRatio = ratio;
            t = 0.f;
            active = true;
            control = 0;
            const float r = std::max(ratio * knobRatio, 0.05f);
            const float s = 1.f / std::sqrt(r); // higher pitch, shorter hit

            if (type <= APACHE)
            {
                // A break slice only retriggers the drums it contains, the others ring on.
                const BreakMap &m = breakMap(type);
                const int n = ((slice % 32) + 32) % 32;
                const float k = digit(m.kick[n]), sn = digit(m.snare[n]), c = digit(m.cym[n]);
                residual = 0.f;
                if (k > 0.f)
                {
                    if (env[0] < 0.02f)
                        ph[0] = 0.f; // restart the wave only from silence, to avoid clicks
                    env[0] = k * v;
                    env[3] = 1.f;
                    dec[0] = coef(0.11f / r);
                    dec[3] = coef(0.016f / r);
                }
                if (sn > 0.f)
                {
                    if (env[1] < 0.02f)
                        ph[1] = 0.f;
                    env[1] = sn * v;
                    dec[1] = coef(m.snareDec / r);
                }
                if (c > 0.f)
                {
                    env[2] = c * v;
                    dec[2] = coef(m.cymDec / r);
                }
                vel = 1.f;
                return;
            }

            ph[0] = ph[1] = ph[2] = 0.f;
            switch (type)
            {
            case KICK:
                setEnv(0, 0.17f * s);
                setEnv(1, 0.018f);
                setEnv(2, 0.0025f);
                break;
            case SNARE:
                setEnv(0, 0.065f * s);
                setEnv(1, 0.115f * s);
                break;
            case GHOST:
                setEnv(0, 0.025f * s);
                setEnv(1, 0.038f * s);
                break;
            case HAT:
                setEnv(0, (accent ? 0.14f : 0.028f) * s);
                break;
            case RIM:
                setEnv(0, 0.008f * s);
                setEnv(1, 0.020f * s);
                setEnv(2, 0.0015f);
                break;
            case DUB:
                setEnv(0, 0.045f * s);
                length = clampf(3.f * stepSec, 0.03f, 0.95f);
                break;
            case CONGA:
            case BONGO:
                variant = counter++ % 3 == 2 ? 1 : 0; // every third stroke is muted / high
                setEnv(0, (type == CONGA ? (variant ? 0.050f : 0.140f) : (variant ? 0.045f : 0.070f)) * s);
                setEnv(1, 0.015f);
                setEnv(2, 0.007f);
                break;
            case SHAKER:
                setEnv(0, 0.045f * s);
                break;
            case METAL:
                setEnv(0, 0.13f * s);
                setEnv(1, 0.050f * s);
                break;
            case GLITCH:
                setEnv(0, 0.09f * s);
                glitchSeed = rng.next() | 1u;
                holdPhase = 1.f;
                variant = 2 + (int)(rng.uni() * 4.f); // repeats per hit
                length = (0.010f + 0.022f * rng.uni()) * s;
                counter = -1;
                break;
            case REVCYM:
                length = clampf(8.f * stepSec, 0.15f, 4.f);
                env[0] = 0.f;
                env[1] = 1.f;
                dec[1] = coef(0.008f);
                break;
            }
        }

        void setEnv(int i, float tau)
        {
            env[i] = 1.f;
            dec[i] = coef(tau);
        }

        float metalBank(float r)
        {
            static const float hz[6] = {205.3f, 304.4f, 369.6f, 522.7f, 540.f, 800.f};
            float m = 0.f;
            for (int i = 0; i < 6; i++)
                m += square(i, hz[i] * 1.7f * r);
            return m * (1.f / 6.f);
        }

        // Returns roughly -1..1. knobRatio is the frequency ratio set by the pitch knob.
        float process(float knobRatio)
        {
            if (!active && type != DUB)
            {
                residual *= residualDec;
                last = residual;
                return last;
            }
            const float r = std::max(knobRatio * hitRatio, 0.012f);
            const bool update = (control == 0); // filters are retuned every 16 samples
            control = (control + 1) & 15;
            const float attack = std::min(t * 2000.f, 1.f); // 0.5 ms
            float x = 0.f;
            float level = 1.f; // largest envelope, used to put the voice to sleep

            switch (type)
            {
            case AMEN:
            case THINK:
            case APACHE:
            {
                const BreakMap &m = breakMap(type);
                if (update)
                {
                    f1.set(m.snareHz * 11.f * r, 0.7f, sr);
                    f2.set(m.cymHz * r, 0.8f, sr);
                }
                const float noise = rng.bi();
                f1.process(noise);
                f2.process(0.6f * noise + 0.8f * (square(2, 3110.f * r) * square(3, 4370.f * r)));
                const float kick = osc(0, m.kickHz * r * (1.f + 2.4f * env[3])) * env[0];
                const float snare = (0.45f * osc(1, m.snareHz * r) * env[1] * env[1] + 1.1f * f1.bp * env[1]);
                const float cym = 0.38f * f2.hp * env[2];
                const float mix = 0.95f * kick + 0.8f * snare + cym;
                x = std::tanh(m.drive * mix) / std::tanh(m.drive);
                // one-pole tone control gives each break its own "record" colour
                held += clampf(TWO_PI * m.toneHz * r / sr, 0.f, 1.f) * (x - held);
                x = held;
                level = std::max(env[0], std::max(env[1], env[2]));
                break;
            }
            case KICK:
            {
                const float body = osc(0, 48.f * r * (1.f + 3.2f * env[1])) * env[0] * attack;
                x = std::tanh(1.7f * (body + 0.35f * rng.bi() * env[2])) * 1.05f;
                level = env[0];
                break;
            }
            case SNARE:
            {
                if (update)
                {
                    f1.set(1900.f * r, 0.75f, sr);
                    f2.set(5200.f * r, 1.2f, sr);
                }
                const float noise = rng.bi();
                f1.process(noise);
                f2.process(noise);
                const float tone = (0.55f * osc(0, 185.f * r) + 0.30f * osc(1, 332.f * r)) * env[0] * attack;
                x = std::tanh(1.3f * (tone + (0.95f * f1.bp + 0.40f * f2.bp) * env[1]));
                level = std::max(env[0], env[1]);
                break;
            }
            case GHOST:
            {
                if (update)
                    f1.set(2600.f * r, 1.0f, sr);
                f1.process(rng.bi());
                x = 0.30f * osc(0, 215.f * r) * env[0] * attack + 0.75f * f1.bp * env[1];
                level = std::max(env[0], env[1]);
                break;
            }
            case HAT:
            {
                if (update)
                {
                    f1.set(8600.f * r, 1.1f, sr);
                    f2.set(6800.f * r, 0.7f, sr);
                }
                f1.process(metalBank(r) + 0.45f * rng.bi());
                f2.process(f1.bp);
                x = 1.5f * f2.hp * env[0];
                level = env[0];
                break;
            }
            case RIM:
            {
                const float a = osc(0, 1750.f * r) * env[0];
                const float b = osc(1, 485.f * r) * env[1];
                x = std::tanh(1.5f * attack * (0.75f * a + 0.55f * b) + 0.4f * rng.bi() * env[2]);
                level = std::max(env[0], env[1]);
                break;
            }
            case DUB:
            {
                if (active)
                {
                    x = attack * env[0] * (0.50f * osc(0, 620.f * r) + 0.30f * osc(1, 943.f * r) + 0.20f * osc(2, 1431.f * r));
                    level = env[0];
                }
                break;
            }
            case CONGA:
            case BONGO:
            {
                const bool conga = type == CONGA;
                const float base = conga ? (variant ? 262.f : 188.f) : (variant ? 455.f : 330.f);
                if (update)
                    f1.set((conga ? 1300.f : 2700.f) * r, 1.2f, sr);
                f1.process(rng.bi());
                const float f = base * r * (1.f + 0.14f * env[1]);
                const float body = (osc(0, f) + 0.22f * osc(1, f * 1.59f) * env[2]) * env[0] * attack;
                x = 0.85f * body + 0.45f * f1.bp * env[2];
                level = env[0];
                break;
            }
            case SHAKER:
            {
                if (update)
                    f1.set(6400.f * r, 1.4f, sr);
                f1.process(rng.bi());
                x = 0.9f * f1.bp * env[0] * std::min(t / 0.012f, 1.f);
                level = t < 0.012f ? 1.f : env[0];
                break;
            }
            case METAL:
            {
                const float fc = 540.f * r;
                const float mod = osc(1, fc * 1.4142f);
                ph[0] += std::min(fc / sr, 0.49f);
                if (ph[0] >= 1.f)
                    ph[0] -= 1.f;
                x = 0.8f * attack * env[0] * std::sin(TWO_PI * ph[0] + (0.6f + 6.f * env[1]) * mod);
                level = env[0];
                break;
            }
            case GLITCH:
            {
                // A short random fragment, repeated: sample & hold noise ring-modulated by a square.
                const int rep = (int)(t / length);
                if (rep != counter)
                {
                    counter = rep;
                    rng.s = glitchSeed;
                    ph[0] = 0.f;
                    holdPhase = 1.f;
                }
                Rng seg(glitchSeed);
                const float rate = (1400.f + 7600.f * seg.uni()) * r;
                const float tone = (180.f + 1500.f * seg.uni()) * r;
                holdPhase += rate / sr;
                if (holdPhase >= 1.f)
                {
                    holdPhase -= std::floor(holdPhase);
                    held = std::floor(rng.bi() * 6.f + 0.5f) / 6.f;
                }
                x = 0.65f * (0.6f * held + 0.4f * held * square(0, tone) + 0.25f * square(1, tone * 0.5f)) * env[0];
                level = rep < variant ? env[0] : 0.f;
                if (rep >= variant)
                    x = 0.f;
                break;
            }
            case REVCYM:
            {
                if (update)
                {
                    f1.set(4200.f * r, 0.7f, sr);
                    f2.set(9500.f * r, 1.5f, sr);
                }
                const float src = metalBank(r * 1.35f) + 0.8f * rng.bi();
                f1.process(src);
                f2.process(src);
                const float p = t / length;
                if (p < 1.f)
                    env[0] = p * p * p;
                else
                    env[1] *= dec[1];
                x = 0.75f * (f1.hp * 0.6f + f2.bp * 0.5f) * env[0] * (p < 1.f ? 1.f : env[1]);
                level = p < 1.f ? 1.f : env[1];
                break;
            }
            }

            if (type != REVCYM)
                for (int i = 0; i < 4; i++)
                {
                    env[i] *= dec[i];
                    if (env[i] < 1e-5f)
                        env[i] = 0.f;
                }
            t += 1.f / sr;
            if (level < 2e-4f)
                active = false;

            residual *= residualDec;
            if (std::fabs(residual) < 1e-6f)
                residual = 0.f;
            last = x * vel + residual;
            return last;
        }
    };

    // -------------------------------------------------------------------------
    // Engine
    // -------------------------------------------------------------------------

    struct Cell
    {
        float vel = 0.f;
        float delay = 0.f;  // micro-timing, as a fraction of a step
        float semi = 0.f;   // pitch drift
        int slice = 0;      // break slice
        int hits = 1;       // retrigger count
        bool moved = false; // rearranged or added by the generator
    };

    struct Controls
    {
        float bpm = 170.f;
        int style = 0;
        int clockRes = 2; // 0: 1/4, 1: 1/8, 2: 1/16, 3: 24 PPQN
        bool run = true;
        bool freeze = false;
        bool stutter = false;
        float density = 0.5f, chaos = 0.25f, swing = 0.15f, human = 0.15f, drift = 0.1f;
        float filter = 0.f, crush = 0.f, comp = 0.3f, master = 0.8f;
        float pitch[LANES]; // semitones
        float level[LANES]; // 0..1
        bool on[LANES];
        bool removePatched = false; // patched voice outputs leave the mix
        // The user's version of 'style', or nullptr for the factory pattern. The
        // revision must change whenever the contents behind the pointer change.
        const Pattern *pattern = nullptr;
        uint32_t patternRevision = 0;
        int barLock = -1; // -1: normal cycle, 0: repeat the groove bar, 1: repeat the fill
        Controls()
        {
            for (int i = 0; i < LANES; i++)
            {
                pitch[i] = 0.f;
                level[i] = 0.8f;
                on[i] = true;
            }
        }
    };

    struct Inputs
    {
        float clock = 0.f, reset = 0.f, mutate = 0.f;
        bool clockConnected = false;
        float trig[LANES] = {};
        float voct[LANES] = {}; // 1 V/octave, added to the pitch knob
        bool trigConnected[LANES] = {};
        bool outConnected[LANES] = {};
    };

    struct Outputs
    {
        float voice[LANES] = {};
        float trig[LANES] = {};
        float clock = 0.f, bar = 0.f, left = 0.f, right = 0.f;
    };

    struct Engine
    {
        float sr = 0.f;
        Voice voices[LANES];
        Cell grid[LANES][STEPS];

        // transport
        int step = -1;
        int bar = 0;
        double internalCount = 0.0;
        double stepLen = 4000.0; // samples per 16th
        double sinceStep = 0.0;
        double sinceClock = 1e12, period = 0.0, subTimer = 0.0;
        int subLeft = 0, pulseCount = 0, lastRes = -1;
        bool wasExternal = false;

        // generator
        uint32_t seed = 0xA6A6A6A6u;
        int patternBar = 0; // bar number the grid was generated from (held while frozen)
        bool dirty = true;
        int genStyle = -1;
        float genParams[5] = {-1.f, -1.f, -1.f, -1.f, -1.f};
        const Pattern *genPattern = nullptr;
        uint32_t genRevision = 0;
        int genLock = -1;
        bool fillBar = false; // the grid holds the fill bar
        bool stutterWas = false;
        int stutterStep = 0;

        struct Pending
        {
            bool used;
            int lane, slice;
            double wait;
            float vel, semi;
            bool accent;
        };
        static constexpr int QUEUE = 192;
        Pending queue[QUEUE];

        Edge clockEdge, resetEdge, mutateEdge, trigEdge[LANES];
        float trigTime[LANES], clockPulse = 0.f, barPulse = 0.f;
        int extSlice[3] = {0, 0, 0};
        float ratio[LANES], gain[LANES];
        float octaves[LANES]; // effective pitch (knob + V/OCT), also shown on the panel
        int controlCount = 0;

        // dub delay and master section
        std::vector<float> delayLine;
        int delayPos = 0;
        float delayTime = 4000.f, delayLp = 0.f;
        Svf filterL, filterR;
        int filterMode = 0;
        float compEnv = 0.f, crushL = 0.f, crushR = 0.f, crushPhase = 1.f;
        float dcInL = 0.f, dcInR = 0.f, dcOutL = 0.f, dcOutR = 0.f;
        Rng hitRng;

        // display data, read by the UI thread
        float meter[LANES];
        float wave[WAVE_COLS];
        float spec[SPEC_SIZE];
        int specPos = 0, waveCol = 0;
        float bpmShown = 170.f;
        bool external = false, locked = false;

        Engine()
        {
            setSampleRate(44100.f);
        }

        void setSampleRate(float s)
        {
            if (s == sr || s < 1000.f)
                return;
            const double scale = sr > 0.f ? s / sr : 1.0;
            sr = s;
            for (int i = 0; i < LANES; i++)
            {
                voices[i].init(i, sr);
                ratio[i] = 1.f;
                octaves[i] = 0.f;
                gain[i] = 0.f;
                trigTime[i] = 0.f;
                meter[i] = 0.f;
            }
            delayLine.assign((size_t)sr + 4, 0.f);
            delayPos = 0;
            period *= scale;
            stepLen *= scale;
            internalCount *= scale;
            sinceClock = 1e12;
            subLeft = 0;
            filterL.clear();
            filterR.clear();
            std::memset(queue, 0, sizeof(queue));
            std::memset(wave, 0, sizeof(wave));
            std::memset(spec, 0, sizeof(spec));
            controlCount = 0;
        }

        void resetTransport()
        {
            step = -1;
            bar = 0;
            internalCount = 0.0;
            subLeft = 0;
            pulseCount = 0;
            extSlice[0] = extSlice[1] = extSlice[2] = 0;
            std::memset(queue, 0, sizeof(queue));
            std::memset(wave, 0, sizeof(wave));
            dirty = true;
        }

        void mutate()
        {
            Rng r(seed ^ 0x5bd1e995u);
            r.next();
            seed = r.next();
            dirty = true;
        }

        // Builds one bar. The random sequence depends only on seed and patternBar and
        // is consumed in a fixed order, so turning a knob morphs the same bar.
        void generate(const Controls &c)
        {
            const int si = std::min(std::max(c.style, 0), styleCount() - 1);
            const Pattern factory = c.pattern ? Pattern() : factoryPattern(si);
            const Pattern &pat = c.pattern ? *c.pattern : factory;
            const bool fill = c.barLock >= 0 ? c.barLock == 1 : (patternBar & 3) == 3;
            const int b = fill ? 1 : 0;
            Rng r(seed ^ (0x9E3779B9u * (uint32_t)(patternBar + 1)));
            for (int i = 0; i < 4; i++)
                r.next();
            const float chaos = clampf(c.chaos * pat.chopBias, 0.f, 1.f);

            // rearrange the bar in chunks of two 16ths
            int source[8];
            for (int k = 0; k < 8; k++)
            {
                const float u = r.uni(), pick = r.uni();
                source[k] = (k > 0 && u < chaos * 0.6f) ? (int)(pick * 8.f) : k;
            }

            for (int l = 0; l < LANES; l++)
            {
                const float breakGain = l <= APACHE ? pat.breakGain[b][l] : 0.f;
                // density adds ghost hits only to the one-shot voices of the groove bar
                const bool used = l > APACHE && pat.hitCount(0, l) > 0;
                for (int s = 0; s < STEPS; s++)
                {
                    const float uDrop = r.uni(), uAdd = r.uni(), uAddVel = r.uni(), uRat = r.uni(),
                                uCount = r.uni(), uTime = r.uni(), uVel = r.uni(), uPitch = r.uni();
                    Cell cell;
                    const int from = source[s / 2] * 2 + (s & 1);
                    // the reverse cymbal keeps its place so it still swells into the next bar
                    const int src = l == REVCYM ? s : from;
                    if (l <= APACHE)
                    {
                        cell.slice = (patternBar & 1) * 16 + src;
                        if (breakGain > 0.f && pat.steps[b][l][src] && breakHasHit(l, cell.slice))
                            cell.vel = breakGain;
                    }
                    else
                        cell.vel = pat.steps[b][l][src] / 9.f;
                    cell.moved = cell.vel > 0.f && src != s;

                    const bool anchor = s == 0 && (l == KICK || l <= APACHE);
                    if (c.density < 0.5f)
                    {
                        const float p = (0.5f - c.density) * 2.f * (1.f - 0.45f * cell.vel);
                        if (!anchor && (uDrop < p || c.density <= 0.001f))
                            cell.vel = 0.f;
                    }
                    else if (cell.vel <= 0.f && used)
                    {
                        static const float weight[LANES] = {0, 0, 0, 0.08f, 0.06f, 0.4f, 0.65f, 0.15f,
                                                            0.1f, 0.3f, 0.3f, 0.65f, 0.15f, 0.2f, 0};
                        if (uAdd < (c.density - 0.5f) * 2.f * weight[l])
                        {
                            cell.vel = 0.18f + 0.3f * uAddVel;
                            cell.moved = true;
                        }
                    }

                    if (cell.vel > 0.f)
                    {
                        if (l != REVCYM && l != DUB && uRat < chaos * chaos * 0.35f)
                            cell.hits = 2 + (int)(uCount * 3.f);
                        // swing pushes the off-beat 16ths late, "human" adds random lateness
                        cell.delay = ((s & 1) ? c.swing * 0.34f : 0.f) + (anchor ? 0.f : c.human * 0.16f * uTime);
                        cell.vel = clampf(cell.vel * (1.f + c.human * 0.5f * (uVel - 0.5f)), 0.05f, 1.f);
                        cell.semi = c.drift * 3.f * (2.f * uPitch - 1.f);
                    }
                    grid[l][s] = cell;
                }
            }
            genStyle = si;
            genPattern = c.pattern;
            genRevision = c.patternRevision;
            genLock = c.barLock;
            fillBar = fill;
            genParams[0] = c.density;
            genParams[1] = c.chaos;
            genParams[2] = c.swing;
            genParams[3] = c.human;
            genParams[4] = c.drift;
            dirty = false;
        }

        bool needsGenerate(const Controls &c) const
        {
            return dirty || c.style != genStyle || c.density != genParams[0] || c.chaos != genParams[1] ||
                   c.swing != genParams[2] || c.human != genParams[3] || c.drift != genParams[4] ||
                   c.pattern != genPattern || c.patternRevision != genRevision || c.barLock != genLock;
        }

        void push(int lane, double wait, float vel, float semi, int slice, bool accent)
        {
            for (int i = 0; i < QUEUE; i++)
                if (!queue[i].used)
                {
                    queue[i] = Pending{true, lane, slice, wait, vel, semi, accent};
                    return;
                }
        }

        // Moves the play position. Silent moves keep alignment when a slow clock speeds up.
        void advance(const Controls &c, bool silent = false)
        {
            step = (step + 1) % STEPS;
            const bool first = step == 0;
            if (first)
            {
                if (!c.freeze)
                    patternBar = bar;
                bar++;
                dirty = true;
            }
            if (silent)
                return;
            if (needsGenerate(c))
                generate(c);
            sinceStep = 0.0;
            clockPulse = 0.001f;
            if (first)
                barPulse = 0.001f;

            if (c.stutter && !stutterWas)
                stutterStep = step;
            stutterWas = c.stutter;
            const int s = c.stutter ? stutterStep : step;

            for (int l = 0; l < LANES; l++)
            {
                const Cell &cell = grid[l][s];
                if (cell.vel <= 0.f)
                    continue;
                const bool accent = cell.vel > 0.84f;
                const int hits = c.stutter ? std::max(cell.hits, 2) : cell.hits;
                const double delay = c.stutter ? 0.0 : cell.delay * stepLen;
                const double gap = stepLen / hits;
                float v = cell.vel;
                for (int h = 0; h < hits; h++)
                {
                    push(l, delay + h * gap, v, cell.semi, cell.slice, accent);
                    v *= 0.82f;
                }
            }
        }

        void fire(int lane, float vel, float semi, int slice, bool accent, const Controls &c)
        {
            voices[lane].trigger(vel, std::pow(2.f, semi / 12.f), ratio[lane], slice, accent, (float)(stepLen / sr));
        }

        // The next audible slice of a break, for triggers that do not come from the grid.
        int nextSlice(int lane)
        {
            int slice = 0;
            for (int n = 0; n < 32; n++)
            {
                slice = extSlice[lane];
                extSlice[lane] = (extSlice[lane] + 1) % 32;
                if (breakHasHit(lane, slice))
                    break;
            }
            return slice;
        }

        // Plays one voice once, so it can be heard from the style editor.
        void audition(int lane, const Controls &c)
        {
            if (lane < 0 || lane >= LANES)
                return;
            fire(lane, 0.9f, 0.f, lane <= APACHE ? nextSlice(lane) : 0, false, c);
        }

        void processClock(const Inputs &in, const Controls &c)
        {
            const double internalLen = sr * 60.0 / (clampf(c.bpm, 30.f, 300.f) * 4.0);
            external = in.clockConnected;
            if (external != wasExternal || c.clockRes != lastRes)
            {
                wasExternal = external;
                lastRes = c.clockRes;
                period = 0.0;
                sinceClock = 1e12;
                subLeft = 0;
                pulseCount = 0;
                internalCount = 0.0;
            }

            const bool reset = resetEdge.process(in.reset);
            const bool tick = clockEdge.process(in.clock) && external;
            if (reset)
            {
                // a clock that arrived within 1 ms before the reset belongs to step 1
                const bool justClocked = external && !tick && sinceClock < 0.001 * sr;
                resetTransport();
                if (justClocked && c.run)
                {
                    advance(c);
                    pulseCount = 1;
                    subLeft = c.clockRes < 2 ? (c.clockRes == 0 ? 3 : 1) : 0;
                    subTimer = stepLen;
                }
            }

            sinceClock += 1.0;
            sinceStep += 1.0;

            if (!external)
            {
                stepLen = internalLen;
                locked = true;
                if (c.run)
                {
                    if (internalCount <= 0.0)
                    {
                        advance(c);
                        internalCount += stepLen;
                    }
                    internalCount -= 1.0;
                    internalCount = std::min(internalCount, stepLen);
                }
            }
            else
            {
                static const int ppqn[4] = {1, 2, 4, 24};
                const int p = ppqn[std::min(std::max(c.clockRes, 0), 3)];
                if (tick)
                {
                    if (sinceClock < 4.0 * sr)
                        period = sinceClock;
                    sinceClock = 0.0;
                    if (period > 0.0)
                        stepLen = period * p / 4.0;
                    else
                        stepLen = internalLen;
                    if (c.run)
                    {
                        if (p <= 4)
                        {
                            while (subLeft > 0)
                            {
                                advance(c, true);
                                subLeft--;
                            }
                            advance(c);
                            subLeft = 4 / p - 1;
                            subTimer = stepLen;
                        }
                        else
                        {
                            if (pulseCount % 6 == 0)
                                advance(c);
                            pulseCount = (pulseCount + 1) % 6;
                        }
                    }
                }
                else if (subLeft > 0 && c.run)
                {
                    subTimer -= 1.0;
                    if (subTimer <= 0.0)
                    {
                        advance(c);
                        subLeft--;
                        subTimer += stepLen;
                    }
                }
                locked = period > 0.0 && sinceClock < std::max(2.0 * period, 0.5 * sr);
            }
        }

        void process(const Inputs &in, const Controls &c, Outputs &out)
        {
            const float dt = 1.f / sr;
            if (mutateEdge.process(in.mutate))
                mutate();
            if ((controlCount & 31) == 0)
            {
                if (needsGenerate(c))
                    generate(c);
                bpmShown = (float)(sr * 60.0 / (std::max(stepLen, 1.0) * 4.0));
                const float f = c.filter;
                const int mode = f < -0.02f ? -1 : (f > 0.02f ? 1 : 0);
                if (mode != filterMode)
                {
                    filterMode = mode;
                    filterL.clear();
                    filterR.clear();
                }
                if (mode)
                {
                    const float fc = mode < 0 ? 18000.f * std::pow(180.f / 18000.f, -f)
                                              : 20.f * std::pow(3500.f / 20.f, f);
                    filterL.set(fc, 1.1f, sr);
                    filterR.set(fc, 1.1f, sr);
                }
            }
            controlCount++;

            // pitch = knob + V/OCT, tracked every sample so notes and triggers stay together
            for (int l = 0; l < LANES; l++)
            {
                float cv = in.voct[l];
                if (!(cv > -100.f && cv < 100.f))
                    cv = 0.f; // ignore broken voltages
                const float oct = clampf(clampf(c.pitch[l], -24.f, 24.f) / 12.f + clampf(cv, -10.f, 10.f), -6.f, 6.f);
                if (oct != octaves[l])
                {
                    octaves[l] = oct;
                    ratio[l] = std::pow(2.f, oct);
                }
            }

            processClock(in, c);

            // external triggers replace the generator for their voice
            for (int l = 0; l < LANES; l++)
            {
                if (trigEdge[l].process(in.trigConnected[l] ? in.trig[l] : 0.f))
                {
                    // a break steps through its slices, skipping silent ones
                    const int slice = l <= APACHE ? nextSlice(l) : 0;
                    const float semi = c.drift * 3.f * hitRng.bi();
                    fire(l, 1.f, semi, slice, false, c);
                }
            }

            // generator events that are due
            for (int i = 0; i < QUEUE; i++)
            {
                Pending &e = queue[i];
                if (!e.used)
                    continue;
                if (e.wait < 1.0)
                {
                    e.used = false;
                    trigTime[e.lane] = 0.001f;
                    if (!in.trigConnected[e.lane])
                        fire(e.lane, e.vel, e.semi, e.slice, e.accent, c);
                }
                else
                    e.wait -= 1.0;
            }

            static const float voiceGain[LANES] = {0.95f, 0.95f, 0.95f, 0.95f, 0.85f, 1.05f, 0.85f, 0.65f,
                                                   0.7f, 0.75f, 0.65f, 0.6f, 0.6f, 0.65f, 0.7f};
            static const float pan[LANES] = {0.f, 0.f, 0.f, 0.f, 0.f, -0.15f, 0.35f, -0.4f,
                                             0.45f, -0.55f, 0.55f, 0.6f, -0.35f, 0.25f, -0.2f};
            const float meterFall = std::exp(-dt / 0.12f);
            const float smooth = clampf(dt / 0.004f, 0.f, 1.f);
            float left = 0.f, right = 0.f;
            for (int l = 0; l < LANES; l++)
            {
                float x = voices[l].process(ratio[l]) * voiceGain[l];
                if (l == DUB)
                {
                    delayTime += 0.0005f * (voices[DUB].length * sr - delayTime);
                    const float d = clampf(delayTime, 1.f, (float)delayLine.size() - 2.f);
                    float rp = delayPos - d;
                    if (rp < 0.f)
                        rp += delayLine.size();
                    const int i0 = (int)rp;
                    const int i1 = (i0 + 1) % (int)delayLine.size();
                    const float frac = rp - i0;
                    const float echo = delayLine[i0 % delayLine.size()] * (1.f - frac) + delayLine[i1] * frac;
                    delayLp += clampf(TWO_PI * 2600.f * dt, 0.f, 1.f) * (echo - delayLp);
                    float write = x + 0.52f * delayLp;
                    if (std::fabs(write) < 1e-6f)
                        write = 0.f;
                    delayLine[delayPos] = write;
                    delayPos = (delayPos + 1) % (int)delayLine.size();
                    x += 0.85f * delayLp;
                }
                const float target = c.on[l] ? c.level[l] : 0.f;
                gain[l] += smooth * (target - gain[l]);
                x *= gain[l];
                out.voice[l] = clampf(5.f * x, -10.f, 10.f);
                meter[l] = std::max(std::fabs(x), meter[l] * meterFall);
                if (!(c.removePatched && in.outConnected[l]))
                {
                    left += x * (1.f - std::max(pan[l], 0.f));
                    right += x * (1.f + std::min(pan[l], 0.f));
                }
                out.trig[l] = trigTime[l] > 0.f ? 10.f : 0.f;
                if (trigTime[l] > 0.f)
                    trigTime[l] -= dt;
            }
            out.clock = clockPulse > 0.f ? 10.f : 0.f;
            out.bar = barPulse > 0.f ? 10.f : 0.f;
            if (clockPulse > 0.f)
                clockPulse -= dt;
            if (barPulse > 0.f)
                barPulse -= dt;

            master(c, left, right);
            out.left = left;
            out.right = right;

            // display buffers
            const float mono = 0.5f * (left + right) / 5.f;
            spec[specPos] = mono;
            specPos = (specPos + 1) % SPEC_SIZE;
            if (step >= 0)
            {
                const double frac = std::min(sinceStep / std::max(stepLen, 1.0), 0.999);
                const int col = step * (WAVE_COLS / STEPS) + (int)(frac * (WAVE_COLS / STEPS));
                if (col != waveCol)
                {
                    waveCol = col;
                    wave[col] = 0.f;
                }
                wave[col] = std::max(wave[col], std::fabs(mono));
            }
        }

        // filter -> bit crush -> parallel compression -> level -> soft clip, in volts
        void master(const Controls &c, float &l, float &r)
        {
            // DC blocker
            const float pole = 1.f - TWO_PI * 12.f / sr;
            const float yl = l - dcInL + pole * dcOutL;
            const float yr = r - dcInR + pole * dcOutR;
            dcInL = l;
            dcInR = r;
            dcOutL = std::fabs(yl) < 1e-8f ? 0.f : yl;
            dcOutR = std::fabs(yr) < 1e-8f ? 0.f : yr;
            l = yl * 0.62f;
            r = yr * 0.62f;

            if (filterMode)
            {
                filterL.process(l);
                filterR.process(r);
                l = filterMode < 0 ? filterL.lp : filterL.hp;
                r = filterMode < 0 ? filterR.lp : filterR.hp;
            }

            if (c.crush > 0.005f)
            {
                const float hold = 1.f + c.crush * c.crush * 22.f * (sr / 48000.f);
                crushPhase += 1.f / hold;
                if (crushPhase >= 1.f)
                {
                    crushPhase -= 1.f;
                    const float q = std::pow(2.f, 11.f - 8.f * c.crush);
                    crushL = std::floor(l * q + 0.5f) / q;
                    crushR = std::floor(r * q + 0.5f) / q;
                }
                l = crushL;
                r = crushR;
            }

            const float peak = std::max(std::fabs(l), std::fabs(r));
            const float tau = peak > compEnv ? 0.003f : 0.09f;
            compEnv += clampf(1.f / (tau * sr), 0.f, 1.f) * (peak - compEnv);
            const float threshold = 0.18f;
            const float reduction = compEnv > threshold ? std::pow(threshold / compEnv, 0.75f) : 1.f;
            const float wet = c.comp * 2.4f * reduction;
            l *= 1.f + wet;
            r *= 1.f + wet;

            const float drive = c.master * 6.f;
            l = 9.5f * std::tanh(l * drive / 9.5f);
            r = 9.5f * std::tanh(r * drive / 9.5f);
        }
    };

} // namespace dnb
