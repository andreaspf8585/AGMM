// DnbPattern.hpp - editable form of a style, and the store of user-edited styles.
// Pure C++11 with no Rack dependency, so it can be tested on its own.
//
// The factory table (DnbStyles.hpp) stays read-only. The style editor works on a
// Pattern, which covers every voice of the module, and the StyleBank keeps the
// Patterns that differ from the factory versions.
#pragma once
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include "DnbStyles.hpp"

namespace dnb
{

    constexpr int BARS = 2;   // 0: groove (bars 1-3), 1: fill (bar 4)
    constexpr int BREAKS = 3; // the first three lanes are the break voices
    constexpr int VEL_MAX = 9;
    constexpr int BPM_MIN = 60, BPM_MAX = 220; // range of the TEMPO knob
    constexpr float CHOP_MIN = 0.f, CHOP_MAX = 2.f;

    // Starting rhythms offered by the editor.
    struct Rhythm
    {
        const char *name;
        const char *steps; // '1' marks a hit
    };

    constexpr int RHYTHMS = 8;

    inline const Rhythm &rhythm(int i)
    {
        static const Rhythm r[RHYTHMS] = {
            {"Four on the floor", "1...1...1...1..."},
            {"Backbeat (2 and 4)", "....1.......1..."},
            {"Off-beats", "..1...1...1...1."},
            {"8th notes", "1.1.1.1.1.1.1.1."},
            {"16th notes", "1111111111111111"},
            {"Tresillo", "1..1..1.1..1..1."},
            {"Syncopated", ".......1.1.....1"},
            {"Pickup (end of bar)", "............1111"}};
        return r[i < 0 ? 0 : (i >= RHYTHMS ? RHYTHMS - 1 : i)];
    }

    // One style as the generator reads it.
    // One-shot lanes: each step holds a velocity 1-9, 0 is a rest.
    // Break lanes: each step is on (non-zero) or off, and each bar has one level.
    struct Pattern
    {
        uint8_t steps[BARS][LANES][STEPS];
        float breakGain[BARS][BREAKS];
        int bpm;        // typical tempo
        float chopBias; // multiplies the effect of CHAOS

        Pattern() { clear(); }

        static bool isBreak(int lane) { return lane >= 0 && lane < BREAKS; }

        static bool valid(int bar, int lane, int step)
        {
            return bar >= 0 && bar < BARS && lane >= 0 && lane < LANES && step >= 0 && step < STEPS;
        }

        // Every voice silent. Break steps stay enabled, so raising a break level plays it whole.
        void clear()
        {
            std::memset(steps, 0, sizeof(steps));
            for (int b = 0; b < BARS; b++)
                for (int l = 0; l < BREAKS; l++)
                {
                    std::memset(steps[b][l], VEL_MAX, STEPS);
                    breakGain[b][l] = 0.f;
                }
            bpm = 170;
            chopBias = 1.f;
        }

        static Pattern fromStyle(const Style &st)
        {
            Pattern p;
            p.bpm = st.bpm;
            p.chopBias = st.chopBias;
            for (int l = 0; l < BREAKS; l++)
            {
                p.breakGain[0][l] = st.breakGain[l];
                p.breakGain[1][l] = st.fillGain[l];
            }
            for (const Part &part : st.parts)
            {
                if (!part.a)
                    break;
                if (part.lane < BREAKS || part.lane >= LANES)
                    continue;
                p.readLine(0, part.lane, part.a);
                p.readLine(1, part.lane, part.b ? part.b : part.a);
            }
            return p;
        }

        // Reads up to 16 characters: '1'-'9' is a velocity, anything else a rest.
        void readLine(int bar, int lane, const char *text)
        {
            if (!valid(bar, lane, 0))
                return;
            bool ended = false;
            for (int s = 0; s < STEPS; s++)
            {
                ended = ended || !text || text[s] == '\0';
                const char c = ended ? '.' : text[s];
                const int v = (c >= '1' && c <= '9') ? c - '0' : 0;
                steps[bar][lane][s] = (uint8_t)(isBreak(lane) && v ? VEL_MAX : v);
            }
        }

        // Writes the line as 16 characters plus the terminator.
        void writeLine(int bar, int lane, char (&text)[STEPS + 1]) const
        {
            for (int s = 0; s < STEPS; s++)
            {
                const int v = valid(bar, lane, s) ? steps[bar][lane][s] : 0;
                text[s] = (v >= 1 && v <= VEL_MAX) ? (char)('0' + v) : '.';
            }
            text[STEPS] = '\0';
        }

        // The written velocity of a step, 0 when it makes no sound.
        int velocity(int bar, int lane, int step) const
        {
            if (!valid(bar, lane, step))
                return 0;
            if (isBreak(lane) && breakGain[bar][lane] <= 0.f)
                return 0;
            return steps[bar][lane][step];
        }

        int hitCount(int bar, int lane) const
        {
            int n = 0;
            for (int s = 0; s < STEPS; s++)
                if (velocity(bar, lane, s) > 0)
                    n++;
            return n;
        }

        bool laneUsed(int lane) const { return hitCount(0, lane) > 0 || hitCount(1, lane) > 0; }

        // vel 0 erases the step. For a break lane any other value switches the slice on.
        void setStep(int bar, int lane, int step, int vel)
        {
            if (!valid(bar, lane, step))
                return;
            vel = vel < 0 ? 0 : (vel > VEL_MAX ? VEL_MAX : vel);
            if (!isBreak(lane))
            {
                steps[bar][lane][step] = (uint8_t)vel;
                return;
            }
            if (vel > 0)
            {
                if (breakGain[bar][lane] <= 0.f)
                {
                    // adding the first slice to a silent break: only that slice plays
                    std::memset(steps[bar][lane], 0, STEPS);
                    breakGain[bar][lane] = 1.f;
                }
                steps[bar][lane][step] = VEL_MAX;
            }
            else if (breakGain[bar][lane] > 0.f)
                steps[bar][lane][step] = 0;
        }

        // Level of a break lane in one bar. A break with no slices left plays whole again.
        void setBreakGain(int bar, int lane, float gain)
        {
            if (!valid(bar, lane, 0) || !isBreak(lane))
                return;
            gain = gain > 0.f ? (gain < 1.f ? gain : 1.f) : 0.f;
            if (gain > 0.f)
            {
                bool any = false;
                for (int s = 0; s < STEPS; s++)
                    any = any || steps[bar][lane][s] > 0;
                if (!any)
                    std::memset(steps[bar][lane], VEL_MAX, STEPS);
            }
            breakGain[bar][lane] = gain;
        }

        void clearLane(int bar, int lane)
        {
            if (!valid(bar, lane, 0))
                return;
            if (isBreak(lane))
            {
                breakGain[bar][lane] = 0.f;
                std::memset(steps[bar][lane], VEL_MAX, STEPS);
            }
            else
                std::memset(steps[bar][lane], 0, STEPS);
        }

        void clearBar(int bar)
        {
            for (int l = 0; l < LANES; l++)
                clearLane(bar, l);
        }

        void copyLane(int from, int to, int lane)
        {
            if (!valid(from, lane, 0) || !valid(to, lane, 0) || from == to)
                return;
            std::memcpy(steps[to][lane], steps[from][lane], STEPS);
            if (isBreak(lane))
                breakGain[to][lane] = breakGain[from][lane];
        }

        void copyBar(int from, int to)
        {
            for (int l = 0; l < LANES; l++)
                copyLane(from, to, l);
        }

        // Rotates one lane by dir steps (negative: earlier).
        void shiftLane(int bar, int lane, int dir)
        {
            if (!valid(bar, lane, 0))
                return;
            uint8_t old[STEPS];
            std::memcpy(old, steps[bar][lane], STEPS);
            for (int s = 0; s < STEPS; s++)
                steps[bar][lane][((s + dir) % STEPS + STEPS) % STEPS] = old[s];
        }

        // Replaces one lane with a starting rhythm.
        void applyRhythm(int bar, int lane, int index, int vel)
        {
            if (!valid(bar, lane, 0))
                return;
            const float gain = isBreak(lane) && breakGain[bar][lane] > 0.f ? breakGain[bar][lane] : 1.f;
            clearLane(bar, lane);
            const char *r = rhythm(index).steps;
            for (int s = 0; s < STEPS; s++)
                if (r[s] == '1')
                    setStep(bar, lane, s, vel);
            if (isBreak(lane))
                setBreakGain(bar, lane, gain);
        }

        // Compares what can be heard: the slices of a silent break do not matter.
        bool operator==(const Pattern &o) const
        {
            if (bpm != o.bpm || std::fabs(chopBias - o.chopBias) > 1e-4f)
                return false;
            for (int b = 0; b < BARS; b++)
                for (int l = 0; l < LANES; l++)
                {
                    if (!isBreak(l))
                    {
                        if (std::memcmp(steps[b][l], o.steps[b][l], STEPS) != 0)
                            return false;
                        continue;
                    }
                    const bool silent = hitCount(b, l) == 0, otherSilent = o.hitCount(b, l) == 0;
                    if (silent != otherSilent)
                        return false;
                    if (!silent && (std::fabs(breakGain[b][l] - o.breakGain[b][l]) > 1e-4f ||
                                    std::memcmp(steps[b][l], o.steps[b][l], STEPS) != 0))
                        return false;
                }
            return true;
        }
        bool operator!=(const Pattern &o) const { return !(*this == o); }
    };

    inline Pattern factoryPattern(int index) { return Pattern::fromStyle(style(index)); }

    // The user's edited styles, keyed by style number. The UI thread reads and
    // writes it; the audio thread only calls revision() and tryFetch(), neither of
    // which blocks or allocates.
    class StyleBank
    {
    public:
        typedef std::map<int, Pattern> Map;

        // The pattern that plays for a style: the user's version or the factory one.
        Pattern get(int index) const
        {
            std::lock_guard<std::mutex> lock(mutex);
            const Map::const_iterator it = edited.find(index);
            return it != edited.end() ? it->second : factoryPattern(index);
        }

        bool isEdited(int index) const
        {
            std::lock_guard<std::mutex> lock(mutex);
            return edited.count(index) > 0;
        }

        // Storing the factory pattern removes the edit.
        void set(int index, const Pattern &p)
        {
            if (index < 0 || index >= styleCount())
                return;
            const bool factory = p == factoryPattern(index);
            std::lock_guard<std::mutex> lock(mutex);
            if (factory)
                edited.erase(index);
            else
                edited[index] = p;
            rev++;
        }

        Map edits() const
        {
            std::lock_guard<std::mutex> lock(mutex);
            return edited;
        }

        void replaceAll(const Map &m)
        {
            std::lock_guard<std::mutex> lock(mutex);
            edited = m;
            rev++;
        }

        void clear() { replaceAll(Map()); }

        // Changes whenever the contents change.
        uint32_t revision() const { return rev.load(); }

        // Audio thread. Returns false when the UI holds the lock: try again later.
        // 'out' is written only when isUserStyle comes back true.
        bool tryFetch(int index, Pattern &out, bool &isUserStyle) const
        {
            std::unique_lock<std::mutex> lock(mutex, std::try_to_lock);
            if (!lock.owns_lock())
                return false;
            const Map::const_iterator it = edited.find(index);
            isUserStyle = it != edited.end();
            if (isUserStyle)
                out = it->second;
            return true;
        }

    private:
        mutable std::mutex mutex;
        Map edited;
        std::atomic<uint32_t> rev{1};
    };

} // namespace dnb
