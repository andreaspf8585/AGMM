#include "YouTubeLoad.hpp"
#include "GitLoad.hpp"
// Evolved.cpp
// AGMM-styled "evolved" ferrofluid lifeform visualiser - 36 HP.
//
// ============================================================================
// OVERVIEW
// ============================================================================
// Evolved is the big brother of Lifeform. Glossy black 3D ferrofluid creatures
// (lobed blob, Rosensweig spikes, orbiting droplets, perspective, depth
// sorting, normal-based gloss) live in a wide RECTANGULAR glass tank and each
// has a small brain of its own:
//
//   * They react to sound (three bands, onset detector, silence detector,
//     STEREO balance) but do not need sound to live: each has ENERGY, gets
//     hungry, hunts food pellets, wanders, naps on the tank floor and
//     remembers where it ate.
//   * They learn the TEMPO of the music and anticipate the next beat.
//   * They sense the MOUSE: the creature nearest the cursor becomes curious,
//     leans its spikes toward it and follows it - as long as it TRUSTS the
//     cursor. Fast, aggressive movement makes it wary or startled.
//
// LIFE CYCLE (new)
//   * After eating a lot a lifeform BUDS: a baby separates from its parent
//     with an elastic neck that snaps, a ring and a spray of droplets.
//   * At most 3 lifeforms live at once. When a 4th would be born, or when a
//     lifeform gets old, the OLDEST one swells, flares and dies in a huge
//     glowing burst. The last survivor never dies of old age.
//
// Moods: RESTING, WANDERING, HUNTING, CURIOUS (mouse), DANCING (audio),
//        STARTLED.
//
// Inputs : AUDIO L, AUDIO R (R is normalled to L and vice versa, so a single
//          cable gives a mono signal), PULSE, and a CV jack per knob.
// Knobs (all with CV): FIELD, MOTION, VISC, SPIKES, SENS, GLOSS,
//        INTEL (how autonomous it is), CURIO (mouse attraction),
//        FOOD (food supply), SIZE (body size).
// Buttons: PAUSE, RESET, REACT (audio reactive), MOUSE (mouse sense),
//          GLOW (purple bioluminescence on/off).
// Outputs: ENV, FIELD, X, Y, ENERGY (all three POLYPHONIC: one channel per
//          living lifeform, channel 1 = the oldest; X/Y are +-5 V, ENERGY
//          0..10 V), EAT (trigger when any lifeform eats).
// Menu   : right-click -> Background color (16-colour palette),
//          Give birth now.
//
// File structure:
//   1. Helpers + layout constants + palette (36 HP = 540x380 px).
//   2. Evolved: audio analysis + the creatures' brains (control rate) +
//      outputs. The brains run in the module so the outputs work even when
//      the display is not visible.
//   3. Anonymous-namespace UI: tiny 3D maths, EvolvedDisplay (3D renderer,
//      elastic body physics, bridges, bursts, mouse sensing),
//      EvPanelBackground.
//   4. EvolvedWidget (with context menu) and model registration.
// ============================================================================

#include "plugin.hpp"
#include "agmm_ui.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "Knob_arcs.hpp"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

using namespace rack;

namespace
{
    // Clamps x into [lo, hi] for any arithmetic type.
    template <typename T>
    inline T clampT(T x, T lo, T hi) { return x < lo ? lo : (x > hi ? hi : x); }

    // Fast deterministic hash in [0,1) used for per-spike/per-droplet randoms.
    inline float hash1(float x)
    {
        const float s = std::sin(x * 127.1f + 311.7f) * 43758.5453f;
        return s - std::floor(s);
    }

    // Smoothstep between a and b (a may be larger than b for a falling edge).
    inline float smooth01(float a, float b, float x)
    {
        const float t = clampT((x - a) / (b - a), 0.f, 1.f);
        return t * t * (3.f - 2.f * t);
    }

    inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
} // namespace

// =====================================================================
//  Layout (36 HP = 540 x 380)
// =====================================================================
static const float EV_PANEL_W = RACK_GRID_WIDTH * 36; // 540
static const float EV_PANEL_H = RACK_GRID_HEIGHT;     // 380

// Big display (bezel is drawn 4 px around it): tank on top, readout row below
static const float EV_DISP_X = 20.f;
static const float EV_DISP_Y = 28.f;
static const float EV_DISP_W = 500.f;
static const float EV_AREA_H = 178.f; // tank area
static const float EV_DISP_H = 190.f; // + 12 px readout row

// Rectangular glass tank inside the white perforated bezel
static const float EV_TANK_PAD = 6.f;
static const float EV_TANK_W = EV_DISP_W - 2.f * EV_TANK_PAD; // 488
static const float EV_TANK_H = EV_AREA_H - 2.f * EV_TANK_PAD; // 166

static const float EV_REF_R = 62.f; // creature scale unit (px)
static const float EV_CAM = 320.f;  // camera distance for perspective

// Region a creature's centre may roam in (px from tank centre)
static const float EV_BX = EV_TANK_W * 0.5f - 40.f;
static const float EV_BY = EV_TANK_H * 0.5f - 38.f;

static const int EV_FOODS = 5;      // max food pellets
static const int EV_TICK = 64;      // brain runs every N samples
static const int EV_SLOTS = 5;      // body slots: up to 3 living + dying ones
static const int EV_MAXLIFE = 3;    // max living lifeforms
static const float EV_DIE_T = 1.0f; // seconds of the dying animation

// Controls band: 10 plates (knob + CV jack stacked)
static const float EV_SEC1_Y = 229.f;
static const float EV_CTRL_TOP = 236.f;
static const float EV_CTRL_H = 70.f;
static const float EV_CTRL_W = 46.f;
static const float EV_CTRL_STEP = 50.f;
// I/O + buttons band: 14 plates
static const int EV_IO_N = 14;
static const float EV_SEC2_Y = 315.f;
static const float EV_IO_TOP = 322.f, EV_IO_H = 36.f, EV_IO_W = 33.f;
static const float EV_IO_STEP = EV_DISP_W / (float)EV_IO_N;

inline float evCtrlX(int i) { return EV_DISP_X + EV_CTRL_STEP * ((float)i + 0.5f); }
inline float evIoX(int i) { return EV_DISP_X + EV_IO_STEP * ((float)i + 0.5f); }

// =====================================================================
//  Background palette (16 colours, chosen from the right-click menu)
// =====================================================================
struct EvSwatch
{
    const char *name;
    unsigned char r, g, b;
};
static const EvSwatch EV_PALETTE[16] = {
    {"Frost", 234, 238, 244},
    {"White", 250, 250, 250},
    {"Sand", 238, 228, 206},
    {"Peach", 248, 214, 196},
    {"Rose", 244, 198, 208},
    {"Lilac", 214, 204, 240},
    {"Sky", 192, 220, 244},
    {"Mint", 196, 236, 220},
    {"Lime", 216, 236, 170},
    {"Lemon", 246, 236, 170},
    {"Amber", 240, 184, 96},
    {"Coral", 236, 120, 104},
    {"Teal", 60, 150, 160},
    {"Indigo", 52, 60, 130},
    {"Slate", 70, 78, 92},
    {"Midnight", 14, 18, 32},
};

// =====================================================================
//  Module
// =====================================================================
struct Evolved : Module
{
    enum ParamId
    {
        FIELD_PARAM,
        MOTION_PARAM,
        VISC_PARAM,
        SPIKES_PARAM,
        SENS_PARAM,
        GLOSS_PARAM,
        INTEL_PARAM,
        CURIO_PARAM,
        FOOD_PARAM,
        SIZE_PARAM,
        PAUSE_PARAM,
        RESET_PARAM,
        AUDIO_PARAM,
        MOUSE_PARAM,
        GLOW_PARAM, // appended last: keeps old patches compatible
        PARAMS_LEN
    };
    enum InputId
    {
        AUDIO_INPUT, // audio LEFT
        PULSE_INPUT,
        FIELD_CV,
        MOTION_CV,
        VISC_CV,
        SPIKES_CV,
        SENS_CV,
        GLOSS_CV,
        INTEL_CV,
        CURIO_CV,
        FOOD_CV,
        SIZE_CV,
        AUDIO_R_INPUT, // audio RIGHT (appended last: keeps old patches compatible)
        INPUTS_LEN
    };
    enum OutputId
    {
        ENV_OUTPUT,
        FIELD_OUTPUT,
        X_OUTPUT,
        Y_OUTPUT,
        ENERGY_OUTPUT,
        EAT_OUTPUT,
        OUTPUTS_LEN
    };
    enum LightId
    {
        PAUSE_LIGHT,
        AUDIO_LIGHT,
        MOUSE_LIGHT,
        GLOW_LIGHT,
        LIGHTS_LEN
    };
    enum Mood
    {
        MOOD_REST,
        MOOD_WANDER,
        MOOD_SEEK,
        MOOD_CURIOUS,
        MOOD_DANCE,
        MOOD_STARTLE,
        MOOD_COUNT
    };

    // One lifeform's brain state.
    struct Creature
    {
        bool active = false; // slot in use (living or dying)
        bool dying = false;
        int gen = 0;        // unique id, tells the UI a new creature took the slot
        int parent = -1;    // slot of the parent while it is a baby
        float age = 0.f, lifespan = 140.f, dieT = 0.f;
        float posX = 0.f, posY = 0.f, velX = 0.f, velY = 0.f; // px from tank centre
        float energy = 0.7f; // 0 starving .. 1 full
        float lifeAct = 0.f; // own activity level (independent of sound)
        float eatFlash = 0.f;
        float eaten = 0.f; // recent meals; enough of them -> birth
        Mood mood = MOOD_WANDER;
        float moodTimer = 0.f, startleTimer = 0.f, startleCool = 0.f;
        float threatX = 0.f, threatY = 0.f;
        float tgtX = 0.f, tgtY = 0.f, retarget = 0.f;
        float phase = 0.f, seed = 0.f;
        float attrX = 0.f, attrY = 0.f, attrK = 0.f;
    };

    // Everything the UI thread needs from one slot.
    struct Pub
    {
        std::atomic<float> x{0.f}, y{0.f}, vx{0.f}, vy{0.f}, life{0.f};
        std::atomic<float> ax{0.f}, ay{0.f}, ak{0.f};
        std::atomic<float> energy{0.7f}, eat{0.f}, age{0.f}, dying{0.f};
        std::atomic<int> mood{MOOD_WANDER}, active{0}, gen{0}, parent{-1}, eatSeq{0};
    };

    // ---- audio analysis ----
    float env = 0.f, envL = 0.f, envR = 0.f;
    float pulseFlash = 0.f;
    float field = 0.f;
    float peakHold = 0.f;
    bool prevPulse = false;
    float lp1 = 0.f, lp2 = 0.f;
    float eLow = 0.f, eMid = 0.f, eHigh = 0.f;
    float panS = 0.f; // smoothed stereo balance -1 (L) .. +1 (R)

    // cached filter coefficients (recomputed when the sample rate changes)
    float cachedSr = 0.f;
    float cAtk = 0.f, cRel = 0.f, cPeak = 0.f, cLP1 = 0.f, cLP2 = 0.f, cField = 0.f;
    float aLow = 0.f, rLow = 0.f, aMid = 0.f, rMid = 0.f, aHigh = 0.f, rHigh = 0.f;

    // ---- buttons / modes ----
    bool paused = false;
    bool audioReactive = true;
    bool mouseEnabled = true;
    bool glowEnabled = true;
    int bgIndex = 0; // tank background colour (palette index)
    bool prevPauseButton = false;
    bool prevAudioButton = false;
    bool prevMouseButton = false;
    bool prevResetButton = false;
    bool prevGlowButton = false;
    bool pendingKick = false;
    bool pendingBirth = false;

    // ---- knobs (knob + CV), refreshed at brain rate ----
    float kField = 0.55f, kMotion = 0.45f, kVisc = 0.5f, kSpikes = 0.65f, kSens = 0.65f;
    float kGloss = 0.75f, kIntel = 0.7f, kCurio = 0.7f, kFood = 0.4f, kSize = 0.5f;

    // ---- the brains ----
    float t = 0.f;
    Creature cr[EV_SLOTS];
    int genCounter = 0;
    int ord[EV_SLOTS]; // living creatures, oldest first (used for the poly outputs)
    int ordN = 1;
    float trust = 0.6f; // 0 wary .. 1 trusting (of the mouse), shared
    float audioAct = 0.f;
    float punch = 0.f;
    float onsetRef = 0.f, onsetCool = 0.f;
    float eatFlashAny = 0.f;
    float birthCool = 5.f;

    // mouse as seen by the brain this tick
    bool mOn = false;
    float mXs = 0.f, mYs = 0.f, mSpd = 0.f, effC = 0.f;

    // tempo tracking
    float beatPeriod = 0.5f, beatPhase = 0.f, beatConf = 0.f, beatSince = 1.f, beatFlash = 0.f;

    // memory of where it found food (shared by the whole tribe)
    float spotX[3] = {0.f, 0.f, 0.f}, spotY[3] = {0.f, 0.f, 0.f};
    int spotN = 0, spotHead = 0;

    // food pellets
    bool falive[EV_FOODS];
    float fx[EV_FOODS], fy[EV_FOODS], fty[EV_FOODS], fage[EV_FOODS];
    float foodTimer = 3.f, foodCool = 0.f;
    dsp::PulseGenerator eatPulse;

    int tick = 0;

    // ---- state published to the UI thread ----
    Pub pub[EV_SLOTS];
    std::atomic<float> envSmoothed{0.f}, fieldSmoothed{0.f}, pulseSmoothed{0.f};
    std::atomic<float> lowSmoothed{0.f}, midSmoothed{0.f}, highSmoothed{0.f};
    std::atomic<float> trustA{0.6f}, audioActA{0.f};
    std::atomic<float> beatFlashA{0.f}, beatConfA{0.f};
    std::atomic<float> viscA{0.5f}, spikesA{0.65f}, glossA{0.75f}, sensA{0.65f};
    std::atomic<float> motionA{0.45f}, sizeA{0.5f}, curioA{0.7f}, intelA{0.7f};
    std::atomic<int> hitSeq{0}, kickSeq{0}, resetSeq{0};
    std::atomic<float> hitStr{0.f};
    std::atomic<float> foodXA[EV_FOODS], foodYA[EV_FOODS], foodShowA[EV_FOODS];

    // ---- mouse, written by the UI thread ----
    std::atomic<bool> mouseHover{false};
    std::atomic<float> mouseX{0.f}, mouseY{0.f}, mouseSpeed{0.f};

    // Constructor: configures all parameters, ports, lights and bypass.
    Evolved()
    {
        config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN, LIGHTS_LEN);

        configParam(FIELD_PARAM, 0.f, 1.f, 0.55f, "Magnetic field");
        configParam(MOTION_PARAM, 0.f, 1.f, 0.45f, "Swim speed / motion");
        configParam(VISC_PARAM, 0.f, 1.f, 0.50f, "Fluid viscosity");
        configParam(SPIKES_PARAM, 0.f, 1.f, 0.65f, "Spike amplitude");
        configParam(SENS_PARAM, 0.f, 1.f, 0.65f, "Audio sensitivity");
        configParam(GLOSS_PARAM, 0.f, 1.f, 0.75f, "Gloss");
        configParam(INTEL_PARAM, 0.f, 1.f, 0.70f, "Intelligence (autonomy)");
        configParam(CURIO_PARAM, 0.f, 1.f, 0.70f, "Curiosity (mouse attraction)");
        configParam(FOOD_PARAM, 0.f, 1.f, 0.40f, "Food supply");
        configParam(SIZE_PARAM, 0.f, 1.f, 0.50f, "Body size");

        configButton(PAUSE_PARAM, "Pause");
        configButton(RESET_PARAM, "Reset");
        configButton(AUDIO_PARAM, "Audio reactive");
        configButton(MOUSE_PARAM, "Mouse sense");
        configButton(GLOW_PARAM, "Glow");
        configLight(PAUSE_LIGHT, "Pause active");
        configLight(AUDIO_LIGHT, "Audio active");
        configLight(MOUSE_LIGHT, "Mouse sense active");
        configLight(GLOW_LIGHT, "Glow active");

        configInput(AUDIO_INPUT, "Audio L (mono if R is empty)");
        configInput(AUDIO_R_INPUT, "Audio R (mono if L is empty)");
        configInput(PULSE_INPUT, "Pulse / clock trigger");
        configInput(FIELD_CV, "Field CV");
        configInput(MOTION_CV, "Motion CV");
        configInput(VISC_CV, "Viscosity CV");
        configInput(SPIKES_CV, "Spikes CV");
        configInput(SENS_CV, "Sensitivity CV");
        configInput(GLOSS_CV, "Gloss CV");
        configInput(INTEL_CV, "Intelligence CV");
        configInput(CURIO_CV, "Curiosity CV");
        configInput(FOOD_CV, "Food CV");
        configInput(SIZE_CV, "Size CV");

        configOutput(ENV_OUTPUT, "Envelope");
        configOutput(FIELD_OUTPUT, "Field level");
        configOutput(X_OUTPUT, "Creature X position (+-5 V, poly: one per lifeform)");
        configOutput(Y_OUTPUT, "Creature Y position (+-5 V, poly: one per lifeform)");
        configOutput(ENERGY_OUTPUT, "Creature energy (poly: one per lifeform)");
        configOutput(EAT_OUTPUT, "Eat trigger");

        configBypass(AUDIO_INPUT, ENV_OUTPUT);

        for (int i = 0; i < EV_FOODS; ++i)
        {
            foodXA[i].store(0.f);
            foodYA[i].store(0.f);
            foodShowA[i].store(0.f);
        }
        resetBrain();
    }

    // Recomputes every per-sample filter coefficient for a new sample rate.
    void updateCoefs(float sr)
    {
        cachedSr = sr;
        cAtk = 1.f - std::exp(-1.f / (0.004f * sr));
        cRel = 1.f - std::exp(-1.f / (0.180f * sr));
        cPeak = std::exp(-1.f / (0.010f * sr));
        cLP1 = std::min(1.f, 2.f * (float)M_PI * 180.f / sr);
        cLP2 = std::min(1.f, 2.f * (float)M_PI * 2200.f / sr);
        aLow = std::min(1.f, 1.f / (0.003f * sr));
        rLow = std::min(1.f, 1.f / (0.14f * sr));
        aMid = std::min(1.f, 1.f / (0.002f * sr));
        rMid = std::min(1.f, 1.f / (0.09f * sr));
        aHigh = std::min(1.f, 1.f / (0.001f * sr));
        rHigh = std::min(1.f, 1.f / (0.06f * sr));
        cField = 1.f - std::exp(-1.f / (0.025f * sr));
    }

    // Puts a single, well-fed lifeform in the tank centre and clears food and
    // memory. Also tells the UI to forget its bodies.
    void resetBrain()
    {
        t = 0.f;
        trust = 0.6f;
        audioAct = punch = 0.f;
        onsetRef = onsetCool = 0.f;
        eatFlashAny = 0.f;
        birthCool = 5.f;
        panS = 0.f;
        beatPeriod = 0.5f;
        beatPhase = beatConf = beatFlash = 0.f;
        beatSince = 1.f;
        spotN = spotHead = 0;
        foodTimer = 3.f;
        foodCool = 0.f;
        mOn = false;
        for (int i = 0; i < EV_FOODS; ++i)
        {
            falive[i] = false;
            fx[i] = fy[i] = fty[i] = fage[i] = 0.f;
            foodXA[i].store(0.f);
            foodYA[i].store(0.f);
            foodShowA[i].store(0.f);
        }
        for (int i = 0; i < EV_SLOTS; ++i)
            cr[i] = Creature();
        Creature &c = cr[0];
        c.active = true;
        c.gen = ++genCounter;
        c.seed = random::uniform();
        c.lifespan = 120.f + 80.f * random::uniform();
        ordN = 1;
        ord[0] = 0;
        publish();
        resetSeq.fetch_add(1);
    }

    // Rack reset hook.
    void onReset(const ResetEvent &e) override
    {
        Module::onReset(e);
        env = envL = envR = pulseFlash = field = peakHold = 0.f;
        lp1 = lp2 = eLow = eMid = eHigh = 0.f;
        prevPulse = false;
        paused = false;
        audioReactive = true;
        mouseEnabled = true;
        glowEnabled = true;
        bgIndex = 0;
        pendingKick = false;
        pendingBirth = false;
        resetBrain();
    }

    // Index of the first living creature (the "elder" saved in the patch).
    int primary() const
    {
        for (int i = 0; i < EV_SLOTS; ++i)
            if (cr[i].active && !cr[i].dying)
                return i;
        return 0;
    }

    // Saves toggles, background colour plus the elder's energy and the trust.
    json_t *dataToJson() override
    {
        json_t *r = json_object();
        json_object_set_new(r, "audioReactive", json_boolean(audioReactive));
        json_object_set_new(r, "mouseEnabled", json_boolean(mouseEnabled));
        json_object_set_new(r, "glowEnabled", json_boolean(glowEnabled));
        json_object_set_new(r, "paused", json_boolean(paused));
        json_object_set_new(r, "bgIndex", json_integer(bgIndex));
        json_object_set_new(r, "energy", json_real(cr[primary()].energy));
        json_object_set_new(r, "trust", json_real(trust));
        return r;
    }

    void dataFromJson(json_t *r) override
    {
        if (json_t *j = json_object_get(r, "audioReactive"))
            audioReactive = json_boolean_value(j);
        if (json_t *j = json_object_get(r, "mouseEnabled"))
            mouseEnabled = json_boolean_value(j);
        if (json_t *j = json_object_get(r, "glowEnabled"))
            glowEnabled = json_boolean_value(j);
        if (json_t *j = json_object_get(r, "paused"))
            paused = json_boolean_value(j);
        if (json_t *j = json_object_get(r, "bgIndex"))
            bgIndex = clampT((int)json_integer_value(j), 0, 15);
        if (json_t *j = json_object_get(r, "energy"))
            cr[primary()].energy = clampT((float)json_real_value(j), 0.f, 1.f);
        if (json_t *j = json_object_get(r, "trust"))
            trust = clampT((float)json_real_value(j), 0.f, 1.f);
    }

    // Knob + CV (0..10 V) clamped to 0..1.
    float cv(int p, int c)
    {
        return clampT(params[p].getValue() + inputs[c].getVoltage() / 10.f, 0.f, 1.f);
    }

    // Reads every knob + CV pair.
    void readKnobs()
    {
        kField = cv(FIELD_PARAM, FIELD_CV);
        kMotion = cv(MOTION_PARAM, MOTION_CV);
        kVisc = cv(VISC_PARAM, VISC_CV);
        kSpikes = cv(SPIKES_PARAM, SPIKES_CV);
        kSens = cv(SENS_PARAM, SENS_CV);
        kGloss = cv(GLOSS_PARAM, GLOSS_CV);
        kIntel = cv(INTEL_PARAM, INTEL_CV);
        kCurio = cv(CURIO_PARAM, CURIO_CV);
        kFood = cv(FOOD_PARAM, FOOD_CV);
        kSize = cv(SIZE_PARAM, SIZE_CV);
    }

    // ------------------------------------------------------------------
    //  Population helpers
    // ------------------------------------------------------------------
    int aliveCount() const
    {
        int n = 0;
        for (int i = 0; i < EV_SLOTS; ++i)
            if (cr[i].active && !cr[i].dying)
                ++n;
        return n;
    }

    int freeSlot() const
    {
        for (int i = 0; i < EV_SLOTS; ++i)
            if (!cr[i].active)
                return i;
        return -1;
    }

    // Lets lifeform `pi` bud a baby. If three already live, the oldest of the
    // others dies (huge glowing burst in the UI) to make room.
    bool tryBirth(int pi)
    {
        const int slot = freeSlot();
        if (slot < 0)
            return false;
        if (aliveCount() >= EV_MAXLIFE)
        {
            int old = -1;
            float oa = -1.f;
            for (int i = 0; i < EV_SLOTS; ++i)
                if (i != pi && cr[i].active && !cr[i].dying && cr[i].age > oa)
                {
                    old = i;
                    oa = cr[i].age;
                }
            if (old < 0)
                return false;
            cr[old].dying = true;
            cr[old].dieT = 0.f;
        }

        Creature &p = cr[pi];
        Creature n;
        n.active = true;
        n.gen = ++genCounter;
        n.parent = pi;
        n.seed = random::uniform();
        n.lifespan = 100.f + 80.f * random::uniform();
        n.energy = 0.55f;
        n.mood = MOOD_WANDER;

        // the baby buds off toward the side with more room
        const float ang = (p.posX > 0.f ? (float)M_PI : 0.f) + (random::uniform() - 0.5f) * 1.6f;
        const float dx = std::cos(ang), dy = std::sin(ang);
        n.posX = p.posX + dx * 6.f;
        n.posY = p.posY + dy * 6.f;
        n.velX = p.velX + dx * 170.f;
        n.velY = p.velY + dy * 170.f;

        // elastic recoil of the parent
        p.velX -= dx * 70.f;
        p.velY -= dy * 70.f;
        p.energy = std::max(0.35f, p.energy - 0.30f);
        p.eaten = 0.f;
        p.eatFlash = 1.f;

        cr[slot] = n;
        birthCool = 14.f;
        return true;
    }

    // ------------------------------------------------------------------
    //  Brain helpers
    // ------------------------------------------------------------------

    // Remembers a place where food was found (ring buffer of three spots).
    void rememberSpot(float x, float y)
    {
        spotX[spotHead] = x;
        spotY[spotHead] = y;
        spotHead = (spotHead + 1) % 3;
        spotN = std::min(spotN + 1, 3);
    }

    // Picks a new wandering target: sometimes a remembered feeding spot,
    // otherwise a random point at a decent distance from where it is now.
    void pickWanderTarget(Creature &c)
    {
        if (spotN > 0 && random::uniform() < 0.35f * kIntel)
        {
            const int k = (int)(random::uniform() * (float)spotN) % spotN;
            c.tgtX = spotX[k];
            c.tgtY = spotY[k];
            return;
        }
        for (int tries = 0; tries < 6; ++tries)
        {
            c.tgtX = (random::uniform() * 2.f - 1.f) * EV_BX;
            c.tgtY = (random::uniform() * 2.f - 1.f) * EV_BY * 0.9f;
            const float dx = c.tgtX - c.posX, dy = c.tgtY - c.posY;
            if (dx * dx + dy * dy > 70.f * 70.f)
                break;
        }
    }

    // Drops a food pellet from the top of the tank.
    void spawnFood()
    {
        int alive = 0, slot = -1;
        for (int i = 0; i < EV_FOODS; ++i)
        {
            if (falive[i])
                ++alive;
            else if (slot < 0)
                slot = i;
        }
        if (slot < 0 || alive >= 1 + (int)(kFood * 4.f + 0.5f))
            return;
        falive[slot] = true;
        fage[slot] = 0.f;
        fx[slot] = (random::uniform() * 2.f - 1.f) * EV_BX * 0.95f;
        fy[slot] = -EV_TANK_H * 0.5f + 6.f;
        fty[slot] = lerpf(-EV_BY * 0.5f, EV_BY, random::uniform());
    }

    // Creature ci eats pellet i: energy boost, trigger output, memory.
    void eatFood(int i, int ci)
    {
        Creature &c = cr[ci];
        falive[i] = false;
        c.energy = std::min(1.f, c.energy + 0.30f);
        c.eatFlash = 1.f;
        c.eaten += 1.f;
        pub[ci].eatSeq.fetch_add(1);
        eatPulse.trigger(0.015f);
        rememberSpot(fx[i], fy[i]);
        trust = std::min(1.f, trust + 0.03f);
    }

    // Startles creature c away from (fromX, fromY).
    void startle(Creature &c, float fromX, float fromY, float power)
    {
        c.startleTimer = 0.65f;
        c.startleCool = 2.5f;
        float dx = c.posX - fromX, dy = c.posY - fromY;
        float l = std::sqrt(dx * dx + dy * dy);
        if (l < 1.f)
        {
            const float a = random::uniform() * 2.f * (float)M_PI;
            dx = std::cos(a);
            dy = std::sin(a);
            l = 1.f;
        }
        dx /= l;
        dy /= l;
        c.threatX = c.posX - dx * 40.f;
        c.threatY = c.posY - dy * 40.f;
        c.velX += dx * 220.f * power * (0.4f + 0.6f * kIntel);
        c.velY += dy * 220.f * power * (0.4f + 0.6f * kIntel);
    }

    // A drum hit / pulse arrives: punch, hop, tempo tracking, startle, food.
    void registerHit(float str, bool fromPulse)
    {
        hitStr.store(str);
        hitSeq.fetch_add(1);
        if (fromPulse)
            kickSeq.fetch_add(1);
        punch = std::min(punch + str * 0.9f, 1.2f);

        // everybody hops in time with the music
        for (int i = 0; i < EV_SLOTS; ++i)
        {
            Creature &c = cr[i];
            if (!c.active || c.dying)
                continue;
            c.velY -= 55.f * str * (0.4f + 0.6f * kIntel);
            c.velX += (random::uniform() - 0.5f) * 40.f * str;

            // a very loud hit wakes a sleeping creature with a fright
            if (str > 0.75f && c.mood == MOOD_REST && c.startleCool <= 0.f && random::uniform() < 0.6f)
                startle(c, c.posX + (random::uniform() - 0.5f) * 30.f, c.posY + (random::uniform() - 0.5f) * 30.f, 0.8f);
        }

        // ---- tempo tracking: onset interval -> beat period + phase lock ----
        if (str > 0.25f)
        {
            const float interval = beatSince;
            bool onGrid = false;
            if (interval > 0.2f && interval < 1.6f)
            {
                const float ratio = interval / beatPeriod;
                if (std::fabs(ratio - 1.f) < 0.2f)
                {
                    onGrid = true;
                    beatPeriod += (interval - beatPeriod) * 0.25f;
                    beatConf = std::min(1.f, beatConf + 0.18f);
                }
                else if (std::fabs(ratio - 0.5f) < 0.1f || std::fabs(ratio - 2.f) < 0.2f)
                {
                    // subdivision / half-time: keep the grid
                }
                else
                {
                    beatConf -= 0.25f;
                    if (beatConf < 0.1f)
                    {
                        beatPeriod = interval;
                        beatConf = 0.1f;
                    }
                }
            }
            beatPeriod = clampT(beatPeriod, 0.2f, 1.6f);
            if (beatConf < 0.3f)
            {
                beatPhase = 0.f;
                beatSince = 0.f;
            }
            else if (onGrid)
            {
                float err = beatPhase;
                if (err > 0.5f)
                    err -= 1.f;
                beatPhase -= 0.5f * err;
                if (beatPhase < 0.f)
                    beatPhase += 1.f;
                beatSince = 0.f;
            }
        }

        // the music feeds them: strong hits sometimes drop a pellet
        if (str > 0.6f && kFood > 0.05f && foodCool <= 0.f && random::uniform() < 0.5f * kFood)
        {
            spawnFood();
            foodCool = 1.5f;
        }
    }

    // ------------------------------------------------------------------
    //  One lifeform's brain step
    // ------------------------------------------------------------------
    void stepCreature(int idx, float dt, int curiousIdx)
    {
        Creature &c = cr[idx];
        c.age += dt;

        // ---- dying: slows down while the UI plays the swell-and-burst ----
        if (c.dying)
        {
            c.dieT += dt;
            const float damp = std::exp(-dt * 2.5f);
            c.velX *= damp;
            c.velY *= damp;
            c.posX += c.velX * dt;
            c.posY += c.velY * dt;
            if (c.dieT >= EV_DIE_T)
                c.active = false;
            return;
        }

        c.eatFlash *= std::exp(-dt * 4.f);
        c.startleTimer -= dt;
        c.startleCool -= dt;
        c.moodTimer += dt;
        c.eaten = std::max(0.f, c.eaten - 0.008f * dt);

        // ---- old age (the last survivor never dies) ----
        if (c.age > c.lifespan && aliveCount() > 1)
        {
            c.dying = true;
            c.dieT = 0.f;
            return;
        }

        // ---- nearest food ----
        int nearest = -1;
        float nearestD = 1e9f;
        for (int i = 0; i < EV_FOODS; ++i)
        {
            if (!falive[i])
                continue;
            const float dx = fx[i] - c.posX, dy = fy[i] - c.posY;
            const float d = dx * dx + dy * dy;
            if (d < nearestD)
            {
                nearestD = d;
                nearest = i;
            }
        }
        const bool hasFood = nearest >= 0;

        const bool isCur = (idx == curiousIdx);
        const float mdx = mXs - c.posX, mdy = mYs - c.posY;
        const float mDist = std::sqrt(mdx * mdx + mdy * mdy);

        // ---- metabolism: moving costs, sound feeds, resting recovers ----
        const float speedN = std::min(1.f, std::sqrt(c.velX * c.velX + c.velY * c.velY) / 120.f);
        float dE = -0.012f * (0.4f + speedN) * (0.4f + kIntel);
        dE += audioAct * 0.030f * (0.3f + kSens);
        if (c.mood == MOOD_REST)
            dE += 0.030f;
        c.energy = clampT(c.energy + dE * dt, 0.f, 1.f);
        const float hunger = 1.f - c.energy;

        // ---- decide mood ----
        Mood want;
        if (c.startleTimer > 0.f)
            want = MOOD_STARTLE;
        else if (isCur)
            want = MOOD_CURIOUS;
        else if (audioAct > (c.mood == MOOD_DANCE ? 0.2f : 0.35f))
            want = MOOD_DANCE;
        else if (hasFood && hunger > 0.04f)
            want = MOOD_SEEK;
        else if (c.energy < 0.12f || (c.mood == MOOD_REST && c.energy < 0.55f))
            want = MOOD_REST;
        else
            want = MOOD_WANDER;

        if (want != c.mood && (c.moodTimer > 0.8f || want == MOOD_STARTLE || c.mood == MOOD_STARTLE))
        {
            c.mood = want;
            c.moodTimer = 0.f;
            c.retarget = 0.f;
        }

        // ---- choose target & style of movement for the current mood ----
        const float selfScale = 0.35f + 0.65f * kIntel;
        float tx = c.posX, ty = c.posY, w = 0.f;
        float maxSp = 30.f, arrive = 2.f;
        float attrX = c.posX, attrY = c.posY, attrK = 0.f;
        float moodAct = 0.f;

        switch (c.mood)
        {
        case MOOD_REST:
            tx = c.posX;
            ty = EV_BY * 0.85f; // sinks to the tank floor
            w = kIntel;
            maxSp = 25.f;
            arrive = 1.5f;
            moodAct = 0.f;
            break;

        case MOOD_WANDER:
        {
            c.retarget -= dt;
            const float rx = c.tgtX - c.posX, ry = c.tgtY - c.posY;
            if (c.retarget <= 0.f || rx * rx + ry * ry < 100.f)
            {
                pickWanderTarget(c);
                c.retarget = 3.f + 5.f * random::uniform() * (1.3f - kMotion);
            }
            tx = c.tgtX;
            ty = c.tgtY;
            w = kIntel;
            maxSp = (20.f + 80.f * kMotion) * (0.5f + 0.5f * c.energy);
            attrX = tx;
            attrY = ty;
            attrK = 0.3f;
            moodAct = (0.30f + 0.30f * c.energy) * selfScale;
            break;
        }

        case MOOD_SEEK:
            if (hasFood)
            {
                tx = fx[nearest];
                ty = fy[nearest];
            }
            w = kIntel;
            maxSp = (45.f + 110.f * kMotion) * (0.8f + 0.5f * hunger);
            arrive = 2.5f;
            attrX = tx;
            attrY = ty;
            attrK = 0.7f;
            moodAct = 0.62f * selfScale;
            break;

        case MOOD_CURIOUS:
        {
            const bool wary = trust < 0.35f;
            if (wary)
            {
                // keeps its distance and circles the cursor
                float ux = c.posX - mXs, uy = c.posY - mYs;
                float ul = std::sqrt(ux * ux + uy * uy);
                if (ul < 1.f)
                {
                    ux = 1.f;
                    uy = 0.f;
                    ul = 1.f;
                }
                ux /= ul;
                uy /= ul;
                tx = mXs + ux * 85.f - uy * 20.f * std::sin(t * 1.1f);
                ty = mYs + uy * 85.f + ux * 20.f * std::sin(t * 1.1f);
                attrK = 0.35f;
            }
            else
            {
                // follows the cursor and "sniffs" around it once it arrives
                const float nearK = smooth01(40.f, 8.f, mDist);
                tx = mXs + std::cos(t * 2.2f) * 10.f * nearK;
                ty = mYs + std::sin(t * 2.2f) * 10.f * nearK;
                attrK = 0.5f + 0.5f * effC;
            }
            w = std::min(1.f, effC * 1.6f);
            maxSp = (60.f + 140.f * kMotion) * (0.6f + 0.4f * c.energy);
            arrive = 3.f;
            attrX = mXs;
            attrY = mYs;
            moodAct = wary ? 0.45f : (0.55f + 0.35f * effC);
            break;
        }

        case MOOD_DANCE:
            c.phase += kMotion * dt * 1.35f * (0.4f + audioAct);
            if (c.phase > 2.f * (float)M_PI)
                c.phase -= 2.f * (float)M_PI;
            // every lifeform dances its own path; the stereo balance pushes
            // the whole dance toward the louder channel
            tx = std::cos(c.phase + c.seed * 6.283f) * EV_BX * 0.55f + panS * EV_BX * 0.35f;
            ty = std::sin((c.phase + c.seed * 6.283f) * 1.31f) * EV_BY * 0.75f;
            w = 0.5f + 0.5f * audioAct;
            maxSp = (40.f + 120.f * kMotion) * (0.5f + audioAct);
            arrive = 2.5f;
            attrX = tx;
            attrY = ty;
            attrK = 0.6f * audioAct;
            moodAct = 1.f;
            break;

        case MOOD_STARTLE:
        default:
        {
            float ux = c.posX - c.threatX, uy = c.posY - c.threatY;
            const float ul = std::sqrt(ux * ux + uy * uy) + 1e-3f;
            tx = c.posX + ux / ul * 100.f;
            ty = c.posY + uy / ul * 100.f;
            w = 1.f;
            maxSp = 240.f;
            arrive = 4.f;
            moodAct = 1.f;
            break;
        }
        }

        c.lifeAct += (moodAct - c.lifeAct) * (1.f - std::exp(-dt * (moodAct > c.lifeAct ? 5.f : 0.6f)));

        // ---- steering (target blends with the tank centre by the weight w) ----
        const float gx = clampT(tx * w, -EV_BX, EV_BX);
        const float gy = clampT(ty * w, -EV_BY, EV_BY);
        const float dx = gx - c.posX, dy = gy - c.posY;
        const float dist = std::sqrt(dx * dx + dy * dy);
        const float sp = std::min(maxSp, dist * arrive);
        float dvx = 0.f, dvy = 0.f;
        if (dist > 0.5f)
        {
            dvx = dx / dist * sp;
            dvy = dy / dist * sp;
        }
        const float drift = 3.f * (0.3f + c.lifeAct); // never perfectly still
        dvx += std::sin(t * 0.61f + 1.3f + c.seed * 9.f) * drift;
        dvy += std::sin(t * 0.83f + c.seed * 5.f) * drift * 0.6f;

        // soft personal space: lifeforms gently push each other apart
        for (int j = 0; j < EV_SLOTS; ++j)
        {
            if (j == idx || !cr[j].active)
                continue;
            float sx = c.posX - cr[j].posX, sy = c.posY - cr[j].posY;
            const float sd = std::sqrt(sx * sx + sy * sy);
            if (sd < 95.f)
            {
                if (sd < 0.5f)
                {
                    sx = std::cos(c.seed * 6.283f);
                    sy = std::sin(c.seed * 6.283f);
                }
                else
                {
                    sx /= sd;
                    sy /= sd;
                }
                const float push = (95.f - sd) / 95.f;
                dvx += sx * push * 70.f;
                dvy += sy * push * 70.f;
            }
        }

        const float accK = 1.f - std::exp(-dt * (5.f - 3.f * kVisc));
        c.velX += (dvx - c.velX) * accK;
        c.velY += (dvy - c.velY) * accK;
        c.posX += c.velX * dt;
        c.posY += c.velY * dt;
        if (c.posX > EV_BX)
        {
            c.posX = EV_BX;
            if (c.velX > 0.f)
                c.velX *= -0.3f;
        }
        if (c.posX < -EV_BX)
        {
            c.posX = -EV_BX;
            if (c.velX < 0.f)
                c.velX *= -0.3f;
        }
        if (c.posY > EV_BY)
        {
            c.posY = EV_BY;
            if (c.velY > 0.f)
                c.velY *= -0.3f;
        }
        if (c.posY < -EV_BY)
        {
            c.posY = -EV_BY;
            if (c.velY < 0.f)
                c.velY *= -0.3f;
        }

        // ---- eating ----
        for (int i = 0; i < EV_FOODS; ++i)
        {
            if (!falive[i])
                continue;
            const float ex = fx[i] - c.posX, ey = fy[i] - c.posY;
            if (ex * ex + ey * ey < 20.f * 20.f)
                eatFood(i, idx);
        }

        c.attrX = attrX;
        c.attrY = attrY;
        c.attrK = attrK;

        // ---- after eating a lot: bud a baby ----
        if (c.eaten >= 3.f && c.energy > 0.6f && c.age > 8.f && birthCool <= 0.f && c.mood != MOOD_STARTLE)
            tryBirth(idx);
    }

    // ------------------------------------------------------------------
    //  The brain: runs at control rate (every EV_TICK samples)
    // ------------------------------------------------------------------
    void brainStep(float dt)
    {
        t += dt;

        // ---- sound activity ----
        const float level = env * (0.4f + kSens) + punch * 0.2f;
        const float actT = audioReactive ? std::max(smooth01(0.008f, 0.09f, level), pulseFlash) : 0.f;
        audioAct += (actT - audioAct) * (1.f - std::exp(-(actT > audioAct ? 30.f : 1.0f) * dt));

        // ---- stereo balance ----
        const float tot = envL + envR;
        const float panT = (audioReactive && tot > 0.02f) ? (envR - envL) / tot : 0.f;
        panS += (panT - panS) * (1.f - std::exp(-dt / 0.25f));

        // ---- onset detector ----
        onsetCool -= dt;
        onsetRef += (env - onsetRef) * (1.f - std::exp(-dt / 0.12f));
        if (audioReactive && onsetCool <= 0.f && env > 0.03f && (env - onsetRef) > 0.05f + 0.25f * onsetRef)
        {
            onsetCool = 0.07f;
            onsetRef = env;
            registerHit(clampT(peakHold * (0.6f + kSens), 0.f, 1.f), false);
        }
        if (pendingKick)
        {
            pendingKick = false;
            registerHit(1.f, true);
        }

        // ---- decays & timers ----
        punch *= std::exp(-dt * 6.f);
        beatFlash *= std::exp(-dt * 5.f);
        foodCool -= dt;
        birthCool -= dt;

        // ---- tempo clock: predicts the next beat even when a hit is missing ----
        beatSince += dt;
        beatConf -= dt * (audioAct > 0.1f ? 0.05f : 0.4f);
        beatConf = clampT(beatConf, 0.f, 1.f);
        beatPhase += dt / beatPeriod;
        if (beatPhase >= 1.f)
        {
            beatPhase -= 1.f;
            if (audioReactive && beatConf > 0.5f && beatSince > 0.6f * beatPeriod)
            {
                beatFlash = std::max(beatFlash, 0.7f * beatConf);
                for (int i = 0; i < EV_SLOTS; ++i)
                    if (cr[i].active && !cr[i].dying)
                        cr[i].velY -= 25.f * beatConf * (0.3f + 0.7f * kIntel); // anticipation hop
            }
        }

        // ---- food pellets ----
        foodTimer -= dt;
        if (kFood > 0.02f && foodTimer <= 0.f)
        {
            spawnFood();
            const float pop = (float)std::max(1, aliveCount());
            foodTimer = (4.f + 22.f * (1.f - kFood)) * (0.6f + 0.8f * random::uniform()) / (0.6f + 0.4f * pop);
        }
        for (int i = 0; i < EV_FOODS; ++i)
        {
            if (!falive[i])
                continue;
            fage[i] += dt;
            if (fy[i] < fty[i])
                fy[i] = std::min(fty[i], fy[i] + 28.f * dt);
            if (fage[i] > 30.f)
                falive[i] = false;
        }

        // ---- sensing the mouse: the nearest living creature notices it ----
        mOn = mouseEnabled && mouseHover.load() && kCurio > 0.03f;
        mXs = mouseX.load();
        mYs = mouseY.load();
        mSpd = mouseSpeed.load();
        int curiousIdx = -1;
        float mDist = 1e9f;
        if (mOn)
        {
            for (int i = 0; i < EV_SLOTS; ++i)
            {
                if (!cr[i].active || cr[i].dying)
                    continue;
                const float dx = mXs - cr[i].posX, dy = mYs - cr[i].posY;
                const float d = std::sqrt(dx * dx + dy * dy);
                if (d < mDist)
                {
                    mDist = d;
                    curiousIdx = i;
                }
            }
        }

        // trust: gentle cursor earns it, aggressive cursor near the creature loses it
        if (mOn && curiousIdx >= 0)
        {
            if (mSpd < 220.f)
                trust += 0.05f * dt;
            else if (mSpd > 520.f && mDist < 140.f)
                trust -= 0.30f * dt;
            Creature &cc = cr[curiousIdx];
            if (mSpd > 800.f && mDist < 80.f && trust < 0.55f && cc.startleTimer <= 0.f && cc.startleCool <= 0.f)
                startle(cc, mXs, mYs, 1.f);
        }
        else
        {
            trust += (0.6f - trust) * dt * 0.01f;
        }
        trust = clampT(trust, 0.f, 1.f);
        effC = kCurio * (0.25f + 0.75f * trust);

        // ---- manual birth request (context menu) ----
        if (pendingBirth)
        {
            pendingBirth = false;
            int best = -1;
            float ba = -1.f;
            for (int i = 0; i < EV_SLOTS; ++i)
                if (cr[i].active && !cr[i].dying && cr[i].age > ba)
                {
                    best = i;
                    ba = cr[i].age;
                }
            if (best >= 0)
                tryBirth(best);
        }

        // ---- every lifeform thinks ----
        eatFlashAny = 0.f;
        for (int i = 0; i < EV_SLOTS; ++i)
        {
            if (!cr[i].active)
                continue;
            stepCreature(i, dt, curiousIdx);
            if (cr[i].active)
                eatFlashAny = std::max(eatFlashAny, cr[i].eatFlash);
        }

        // ---- oldest first, for the poly outputs ----
        ordN = 0;
        for (int i = 0; i < EV_SLOTS; ++i)
        {
            if (!cr[i].active || cr[i].dying)
                continue;
            int k = ordN++;
            while (k > 0 && cr[ord[k - 1]].age < cr[i].age)
            {
                ord[k] = ord[k - 1];
                --k;
            }
            ord[k] = i;
        }
    }

    // Publishes the brains and the analysis to the UI thread.
    void publish()
    {
        envSmoothed.store(env);
        fieldSmoothed.store(field);
        pulseSmoothed.store(pulseFlash);
        lowSmoothed.store(clampT(eLow, 0.f, 1.5f));
        midSmoothed.store(clampT(eMid, 0.f, 1.5f));
        highSmoothed.store(clampT(eHigh, 0.f, 1.5f));
        trustA.store(trust);
        audioActA.store(audioAct);
        beatFlashA.store(beatFlash);
        beatConfA.store(beatConf);
        viscA.store(kVisc);
        spikesA.store(kSpikes);
        glossA.store(kGloss);
        sensA.store(kSens);
        motionA.store(kMotion);
        sizeA.store(kSize);
        curioA.store(kCurio);
        intelA.store(kIntel);

        for (int i = 0; i < EV_SLOTS; ++i)
        {
            const Creature &c = cr[i];
            Pub &P = pub[i];
            P.active.store(c.active ? 1 : 0);
            P.gen.store(c.gen);
            P.parent.store(c.parent);
            P.x.store(c.posX);
            P.y.store(c.posY);
            P.vx.store(c.velX);
            P.vy.store(c.velY);
            P.life.store(c.lifeAct);
            P.ax.store(c.attrX);
            P.ay.store(c.attrY);
            P.ak.store(c.attrK);
            P.energy.store(c.energy);
            P.eat.store(c.eatFlash);
            P.age.store(c.age);
            P.dying.store(c.dying ? clampT(c.dieT / EV_DIE_T, 0.f, 1.f) : 0.f);
            P.mood.store((int)c.mood);
        }

        for (int i = 0; i < EV_FOODS; ++i)
        {
            float show = 0.f;
            if (falive[i])
                show = std::min(1.f, fage[i] / 0.5f) * clampT((30.f - fage[i]) / 3.f, 0.f, 1.f);
            foodXA[i].store(fx[i]);
            foodYA[i].store(fy[i]);
            foodShowA[i].store(show);
        }
    }

    // Main audio callback: buttons, envelope / three bands / pulse, field,
    // brain tick, outputs.
    void process(const ProcessArgs &args) override
    {
        const float sr = args.sampleRate;
        if (sr != cachedSr)
            updateCoefs(sr);

        // ---- buttons ----
        const bool pausePressed = params[PAUSE_PARAM].getValue() > 0.5f;
        if (pausePressed && !prevPauseButton)
            paused = !paused;
        prevPauseButton = pausePressed;
        lights[PAUSE_LIGHT].setBrightness(paused ? 1.f : 0.f);

        const bool audioPressed = params[AUDIO_PARAM].getValue() > 0.5f;
        if (audioPressed && !prevAudioButton)
            audioReactive = !audioReactive;
        prevAudioButton = audioPressed;
        lights[AUDIO_LIGHT].setBrightness(audioReactive ? 1.f : 0.f);

        const bool mousePressed = params[MOUSE_PARAM].getValue() > 0.5f;
        if (mousePressed && !prevMouseButton)
            mouseEnabled = !mouseEnabled;
        prevMouseButton = mousePressed;
        lights[MOUSE_LIGHT].setBrightness(mouseEnabled ? 1.f : 0.f);

        const bool glowPressed = params[GLOW_PARAM].getValue() > 0.5f;
        if (glowPressed && !prevGlowButton)
            glowEnabled = !glowEnabled;
        prevGlowButton = glowPressed;
        lights[GLOW_LIGHT].setBrightness(glowEnabled ? 1.f : 0.f);

        const bool resetPressed = params[RESET_PARAM].getValue() > 0.5f;
        if (resetPressed && !prevResetButton)
            resetBrain();
        prevResetButton = resetPressed;

        // ---- audio analysis (stereo in, mono analysis, L/R balance) ----
        const bool hasL = inputs[AUDIO_INPUT].isConnected();
        const bool hasR = inputs[AUDIO_R_INPUT].isConnected();
        float inL = inputs[AUDIO_INPUT].getVoltage() / 5.f;
        float inR = inputs[AUDIO_R_INPUT].getVoltage() / 5.f;
        if (hasL && !hasR)
            inR = inL;
        else if (hasR && !hasL)
            inL = inR;
        const float in = 0.5f * (inL + inR);
        const float rectL = std::fabs(inL), rectR = std::fabs(inR);
        const float rect = 0.5f * (rectL + rectR);
        env += (rect - env) * (rect > env ? cAtk : cRel);
        envL += (rectL - envL) * (rectL > envL ? cAtk : cRel);
        envR += (rectR - envR) * (rectR > envR ? cAtk : cRel);
        peakHold = std::max(rect, peakHold * cPeak);

        // three bands: low < 180 Hz < mid < 2.2 kHz < high
        lp1 += (in - lp1) * cLP1;
        lp2 += (in - lp2) * cLP2;
        const float bandLow = std::fabs(lp1) * 1.5f;
        const float bandMid = std::fabs(lp2 - lp1) * 1.6f;
        const float bandHigh = std::fabs(in - lp2) * 2.0f;
        eLow += (bandLow - eLow) * (bandLow > eLow ? aLow : rLow);
        eMid += (bandMid - eMid) * (bandMid > eMid ? aMid : rMid);
        eHigh += (bandHigh - eHigh) * (bandHigh > eHigh ? aHigh : rHigh);

        // pulse input
        const bool pulse = inputs[PULSE_INPUT].getVoltage() >= 1.f;
        if (pulse && !prevPulse)
        {
            pulseFlash = 1.f;
            pendingKick = true;
        }
        prevPulse = pulse;
        pulseFlash -= args.sampleTime * 3.5f;
        if (pulseFlash < 0.f)
            pulseFlash = 0.f;

        // ---- field (knob + audio + pulse + predicted beat + eating) ----
        if (!paused)
        {
            const float audioBoost = audioReactive ? env * kSens * 1.1f : 0.f;
            const float fieldTarget = clampT(kField + audioBoost + pulseFlash * 0.75f + beatFlash * 0.35f * kIntel + eatFlashAny * 0.25f, 0.f, 1.f);
            field += (fieldTarget - field) * cField;
        }

        // ---- brain tick ----
        if (++tick >= EV_TICK)
        {
            tick = 0;
            readKnobs();
            if (!paused)
                brainStep(EV_TICK * args.sampleTime);
            publish();
        }

        // ---- outputs (X / Y / ENERGY are polyphonic: one channel per lifeform) ----
        const int nch = std::max(1, ordN);
        outputs[X_OUTPUT].setChannels(nch);
        outputs[Y_OUTPUT].setChannels(nch);
        outputs[ENERGY_OUTPUT].setChannels(nch);
        for (int ch = 0; ch < nch; ++ch)
        {
            if (ch < ordN)
            {
                const Creature &c = cr[ord[ch]];
                outputs[X_OUTPUT].setVoltage(clampT(c.posX / EV_BX, -1.f, 1.f) * 5.f, ch);
                outputs[Y_OUTPUT].setVoltage(clampT(c.posY / EV_BY, -1.f, 1.f) * 5.f, ch);
                outputs[ENERGY_OUTPUT].setVoltage(c.energy * 10.f, ch);
            }
            else
            {
                outputs[X_OUTPUT].setVoltage(0.f, ch);
                outputs[Y_OUTPUT].setVoltage(0.f, ch);
                outputs[ENERGY_OUTPUT].setVoltage(0.f, ch);
            }
        }
        outputs[ENV_OUTPUT].setVoltage(clampT(env * 10.f, 0.f, 10.f));
        outputs[FIELD_OUTPUT].setVoltage(field * 10.f);
        outputs[EAT_OUTPUT].setVoltage(eatPulse.process(args.sampleTime) ? 10.f : 0.f);
    }
};

namespace
{

    // ---- tiny 3D maths ----
    struct V3
    {
        float x, y, z;
    };
    inline V3 v3(float x, float y, float z)
    {
        V3 r;
        r.x = x;
        r.y = y;
        r.z = z;
        return r;
    }
    inline V3 operator+(V3 a, V3 b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
    inline V3 operator-(V3 a, V3 b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
    inline V3 operator*(V3 a, float s) { return v3(a.x * s, a.y * s, a.z * s); }
    inline float dot3(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    inline V3 cross3(V3 a, V3 b)
    {
        return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
    }
    inline float len3(V3 a) { return std::sqrt(dot3(a, a)); }
    inline V3 norm3(V3 a) { return a * (1.f / (len3(a) + 1e-6f)); }

    struct M3
    {
        float m[9];
    }; // row-major
    inline V3 m3mul(const M3 &M, V3 v)
    {
        return v3(M.m[0] * v.x + M.m[1] * v.y + M.m[2] * v.z,
                  M.m[3] * v.x + M.m[4] * v.y + M.m[5] * v.z,
                  M.m[6] * v.x + M.m[7] * v.y + M.m[8] * v.z);
    }

    // Glow colour of each lifeform (violet, magenta, blue) and helpers.
    struct Rgb
    {
        int r, g, b;
    };
    const Rgb EV_HUES[3] = {{150, 60, 255}, {255, 70, 190}, {60, 170, 255}};
    inline Rgb mixW(Rgb c, float k)
    {
        Rgb o;
        o.r = (int)(c.r + (255 - c.r) * k);
        o.g = (int)(c.g + (255 - c.g) * k);
        o.b = (int)(c.b + (255 - c.b) * k);
        return o;
    }

    // Knob table entry: display name, parameter ID and CV input ID.
    struct EvKnobDef
    {
        const char *name;
        int param;
        int cv;
    };
    const EvKnobDef EV_KNOBS[10] = {
        {"FIELD", Evolved::FIELD_PARAM, Evolved::FIELD_CV},
        {"MOTION", Evolved::MOTION_PARAM, Evolved::MOTION_CV},
        {"VISC", Evolved::VISC_PARAM, Evolved::VISC_CV},
        {"SPIKES", Evolved::SPIKES_PARAM, Evolved::SPIKES_CV},
        {"SENS", Evolved::SENS_PARAM, Evolved::SENS_CV},
        {"GLOSS", Evolved::GLOSS_PARAM, Evolved::GLOSS_CV},
        {"INTEL", Evolved::INTEL_PARAM, Evolved::INTEL_CV},
        {"CURIO", Evolved::CURIO_PARAM, Evolved::CURIO_CV},
        {"FOOD", Evolved::FOOD_PARAM, Evolved::FOOD_CV},
        {"SIZE", Evolved::SIZE_PARAM, Evolved::SIZE_CV},
    };

    const char *EV_IO_LABELS[EV_IO_N] = {"IN L", "IN R", "PULSE", "ENV", "FIELD", "X", "Y", "ENERGY", "EAT", "PAUSE", "RESET", "REACT", "MOUSE", "GLOW"};
    const char *EV_MOOD_NAMES[6] = {"RESTING", "WANDERING", "HUNTING", "CURIOUS", "DANCING", "STARTLED"};

    // =====================================================================
    //  Ferrofluid display - 3D elastic creatures in a rectangular tank
    // =====================================================================
    struct EvolvedDisplay : TransparentWidget
    {
        enum
        {
            N_SPIKES = 160,
            N_DROPS = 16,
            LAT = 40, // surface resolution
            LON = 80,
            GN = LAT * LON,
            NB = 256 // silhouette bins
        };

        struct Spike
        {
            V3 d;             // local unit direction on the body
            float rnd, phase; // per-spike randoms
            float h, v;       // height and velocity
            float bx, by, tx, ty, hw, spec, lit;
            bool front, vis;
        };

        struct Drop
        {
            V3 e1, e2;
            float ang, dist, rest, r;
            float dv, w, phase;
            float x, y, sc, z, vis;
        };

        // Values shared by all bodies, read once per frame.
        struct Shared
        {
            float field = 0.58f, env = 0.1f, pulse = 0.f, low = 0.2f, mid = 0.1f, high = 0.05f;
            float visc = 0.5f, spikeAmt = 0.65f, sens = 0.65f, motion = 0.45f, sizeK = 0.5f;
            float beatF = 0.f, beatC = 0.f, onset = 0.f;
            bool audio = true, hit = false, kick = false;
        } S;

        // Everything needed to draw and animate one lifeform.
        struct Body
        {
            Spike spikes[N_SPIKES];
            Drop drops[N_DROPS];
            V3 wpos[GN];
            V3 wnorm[GN];
            float psx[GN], psy[GN], psc[GN];
            float sil[NB];

            M3 Rm;
            V3 om, magD, velD, ja;

            bool shown = false;
            int gen = -1, hue = 0, parent = -1, lastEatSeq = 0, mood = Evolved::MOOD_WANDER;
            float seed = 0.f, indiv = 1.f, age = 10.f;

            float wt = 0.f, bodyBase = 16.f, fullR = 16.f, wobAmt = 0.1f, stretch = 0.f, tail = 0.f;
            float magA = 0.f, magLen = 0.f;
            float offX = 0.f, offY = 0.f; // body centre relative to tank centre
            float bx = 0.f, by = 0.f, bvx = 0.f, bvy = 0.f;
            float slX = 0.f, slY = 0.f, slVX = 0.f, slVY = 0.f; // slosh (soft-body lag)
            float act = 0.f, calmK = 1.f, spinVel = 0.f, ripAmt = 0.f, ell = 0.12f;
            float punch = 0.f, eatF = 0.f, energy = 0.7f;
            float grow = 1.f, dieK = 0.f, scale = 1.f;

            // elastic springs (underdamped, so they overshoot and wobble)
            float vsS = 0.f, vsV = 0.f; // stretch along the swimming direction
            float brS = 0.f, brV = 0.f; // breathing / volume pulse
            float jelS = 0.f, jelV = 0.f; // jelly quadrupole wobble
        };

        // A death (kind 0) or birth (kind 1) effect.
        struct Burst
        {
            bool on = false;
            int kind = 0, hue = 0;
            float x = 0.f, y = 0.f, r = 20.f, age = 0.f, life = 2.2f, seed = 0.f;
        };

        Body bodies[EV_SLOTS];
        Burst bursts[8];
        int burstHead = 0;

        V3 ldir[GN];
        float lw[GN]; // sin(latitude): evens out highlight density near the poles
        V3 Lv, Hv, H2v;

        Evolved *module = nullptr;
        float t = 0.f;
        double lastTime = 0.0;

        int lastHitSeq = 0, lastKickSeq = 0, lastResetSeq = 0;

        float glowK = 0.f; // 0 = no glow, 1 = full purple bioluminescence

        // mouse sensing
        float mouseSense = 0.f;
        float mxL = 0.f, myL = 0.f; // mouse relative to tank centre
        float pmx = 0.f, pmy = 0.f;
        float mouseSpd = 0.f;
        bool mouseHad = false;
        bool mouseInTank = false;

        explicit EvolvedDisplay(Evolved *m) : module(m)
        {
            box.pos = Vec(EV_DISP_X, EV_DISP_Y);
            box.size = Vec(EV_DISP_W, EV_DISP_H);

            Lv = norm3(v3(-0.5f, -0.6f, 0.62f));
            Hv = norm3(Lv + v3(0.f, 0.f, 1.f));
            const V3 L2 = norm3(v3(0.6f, 0.5f, 0.55f));
            H2v = norm3(L2 + v3(0.f, 0.f, 1.f));

            for (int i = 0; i < LAT; ++i)
            {
                const float th = (float)M_PI * ((float)i + 0.5f) / (float)LAT;
                for (int j = 0; j < LON; ++j)
                {
                    const float ph = 2.f * (float)M_PI * (float)j / (float)LON;
                    ldir[i * LON + j] = v3(std::sin(th) * std::cos(ph), std::cos(th), std::sin(th) * std::sin(ph));
                    lw[i * LON + j] = std::sin(th);
                }
            }
        }

        // ---- 3D helpers ----
        static void project(const V3 &P, float &x, float &y, float &s)
        {
            s = EV_CAM / (EV_CAM - P.z);
            x = P.x * s;
            y = P.y * s;
        }

        static void rotateBody(Body &b, V3 w, float dt)
        {
            const float wl = len3(w);
            const float ang = wl * dt;
            if (ang < 1e-6f)
                return;
            const V3 k = w * (1.f / wl);
            const float c = std::cos(ang), s = std::sin(ang), C = 1.f - c;
            const float Q[9] = {
                c + k.x * k.x * C, k.x * k.y * C - k.z * s, k.x * k.z * C + k.y * s,
                k.y * k.x * C + k.z * s, c + k.y * k.y * C, k.y * k.z * C - k.x * s,
                k.z * k.x * C - k.y * s, k.z * k.y * C + k.x * s, c + k.z * k.z * C};
            float N[9];
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                {
                    float sum = 0.f;
                    for (int l = 0; l < 3; ++l)
                        sum += Q[i * 3 + l] * b.Rm.m[l * 3 + j];
                    N[i * 3 + j] = sum;
                }
            V3 r0 = norm3(v3(N[0], N[1], N[2]));
            V3 r1 = v3(N[3], N[4], N[5]);
            r1 = norm3(r1 - r0 * dot3(r1, r0));
            const V3 r2 = cross3(r0, r1);
            b.Rm.m[0] = r0.x;
            b.Rm.m[1] = r0.y;
            b.Rm.m[2] = r0.z;
            b.Rm.m[3] = r1.x;
            b.Rm.m[4] = r1.y;
            b.Rm.m[5] = r1.z;
            b.Rm.m[6] = r2.x;
            b.Rm.m[7] = r2.y;
            b.Rm.m[8] = r2.z;
        }

        // Starts a death / birth effect at (x, y) relative to the tank centre.
        void spawnBurst(int kind, float x, float y, float r, int hue, float seed)
        {
            Burst &u = bursts[burstHead];
            burstHead = (burstHead + 1) % 8;
            u.on = true;
            u.kind = kind;
            u.x = x;
            u.y = y;
            u.r = r;
            u.hue = hue;
            u.age = 0.f;
            u.life = (kind == 0) ? 2.4f : 1.1f;
            u.seed = seed;
        }

        // (Re)creates the body in a slot: fresh rotation, spikes, droplets,
        // springs. Called when a new lifeform takes the slot.
        void initBody(Body &b, int slot, int gen)
        {
            b.gen = gen;
            b.shown = true;
            b.seed = hash1((float)gen * 1.37f + (float)slot * 0.71f + 0.3f);
            b.indiv = 0.88f + 0.24f * hash1(b.seed * 91.f + 2.f);
            b.hue = ((gen % 3) + 3) % 3;
            b.parent = -1;
            b.lastEatSeq = module ? module->pub[slot].eatSeq.load() : 0;
            b.age = 10.f;

            const float I[9] = {1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f};
            std::memcpy(b.Rm.m, I, sizeof(I));
            b.om = v3(0.3f, 0.7f, 0.1f);
            rotateBody(b, v3(0.5f + b.seed, 0.8f, 0.2f + 0.5f * b.seed), 1.f);
            b.magD = norm3(v3(0.8f, 0.f, 0.6f));
            b.velD = v3(1.f, 0.f, 0.f);
            b.ja = v3(1.f, 0.f, 0.f);

            b.wt = b.seed * 20.f;
            b.bodyBase = b.fullR = 16.f;
            b.wobAmt = 0.1f;
            b.stretch = b.tail = 0.f;
            b.magA = b.magLen = 0.f;
            b.slX = b.slY = b.slVX = b.slVY = 0.f;
            b.act = 0.f;
            b.calmK = 1.f;
            b.spinVel = b.ripAmt = 0.f;
            b.ell = 0.12f;
            b.punch = b.eatF = 0.f;
            b.grow = 1.f;
            b.dieK = 0.f;
            b.scale = 1.f;
            b.vsS = b.vsV = b.brS = b.brV = b.jelS = b.jelV = 0.f;

            const float sd = b.seed * 31.f;
            for (int i = 0; i < N_SPIKES; ++i)
            {
                Spike &s = b.spikes[i];
                const float y = 1.f - 2.f * ((float)i + 0.5f) / (float)N_SPIKES;
                const float rr = std::sqrt(std::max(0.f, 1.f - y * y));
                const float ph = (float)i * 2.399963f;
                s.d = v3(std::cos(ph) * rr, y, std::sin(ph) * rr);
                s.rnd = hash1(i * 3.3f + 1.f + sd);
                s.phase = hash1(i * 5.1f + sd) * 2.f * (float)M_PI;
                s.h = s.v = 0.f;
                s.bx = s.by = s.tx = s.ty = s.hw = s.spec = s.lit = 0.f;
                s.front = true;
                s.vis = false;
            }

            for (int i = 0; i < N_DROPS; ++i)
            {
                Drop &d = b.drops[i];
                const V3 n = norm3(v3(hash1(i * 1.9f + sd) - 0.5f, hash1(i * 2.9f + 1.f + sd) - 0.5f, hash1(i * 3.9f + 2.f + sd) - 0.5f));
                const V3 helper = (std::fabs(n.y) < 0.9f) ? v3(0.f, 1.f, 0.f) : v3(1.f, 0.f, 0.f);
                d.e1 = norm3(cross3(n, helper));
                d.e2 = cross3(n, d.e1);
                d.ang = hash1(i * 9.1f + sd) * 2.f * (float)M_PI;
                d.rest = EV_REF_R * (0.62f + 0.26f * hash1(i * 2.2f + sd));
                d.dist = d.rest;
                d.r = (i < 3) ? (2.6f + 2.0f * hash1(i * 4.4f + sd))
                              : (0.8f + 1.5f * hash1(i * 6.6f + sd));
                d.dv = 0.f;
                d.w = (hash1(i * 7.7f + sd) - 0.5f) * 0.9f;
                d.phase = hash1(i * 8.8f + sd) * 6.2832f;
                d.x = d.y = d.z = 0.f;
                d.sc = 1.f;
                d.vis = 1.f;
            }
        }

        // Radius of the body surface at local direction d (world direction wd):
        // wobble, ripple, ellipse, stretch toward the attractor, elastic
        // squash-and-stretch with a teardrop tail along the swimming
        // direction, a jelly wobble and a breathing pulse.
        float surfaceR(const Body &b, const V3 &d, const V3 &wd) const
        {
            const float wt = b.wt;
            const float n = std::sin(2.1f * d.x + 1.7f * d.y + wt * 0.90f + b.seed * 6.f) * 0.50f + std::sin(3.2f * d.y - 2.4f * d.z - wt * 1.30f + 1.7f) * 0.30f + std::sin(1.6f * d.z + 2.2f * d.x + wt * 0.55f) * 0.40f + std::sin(1.2f * d.x - 1.1f * d.z + wt * 0.40f + 2.f) * 0.30f + std::sin(5.0f * d.x + 4.1f * d.y + 3.7f * d.z + wt * 2.10f) * 0.12f;
            const float al = std::max(0.f, dot3(wd, b.magD));
            const float av = dot3(wd, b.velD);
            const float jd = dot3(wd, b.ja);
            const float behind = std::max(0.f, -av);
            const float r = b.bodyBase * (1.f + b.wobAmt * n + b.ripAmt * std::sin(7.f * d.y - wt * 7.f + 2.f * d.x) + b.ell * (1.5f * d.x * d.x - 0.5f) + b.stretch * al * al * al + b.vsS * (av * av - 0.3f) + b.tail * behind * behind * behind + b.jelS * (1.5f * jd * jd - 0.5f) + b.brS);
            return std::min(r, EV_TANK_H * 0.30f);
        }

        // Reads the shared module state once per frame.
        void readShared()
        {
            S.hit = S.kick = false;
            S.onset = 0.f;
            Evolved *m = module;
            if (!m)
            {
                S.audio = true;
                return;
            }
            S.field = m->fieldSmoothed.load();
            S.env = m->envSmoothed.load();
            S.pulse = m->pulseSmoothed.load();
            S.low = m->lowSmoothed.load();
            S.mid = m->midSmoothed.load();
            S.high = m->highSmoothed.load();
            S.visc = m->viscA.load();
            S.spikeAmt = m->spikesA.load();
            S.sens = m->sensA.load();
            S.motion = m->motionA.load();
            S.sizeK = m->sizeA.load();
            S.audio = m->audioReactive;
            S.beatF = m->beatFlashA.load();
            S.beatC = m->beatConfA.load();

            const int hs = m->hitSeq.load();
            if (hs != lastHitSeq)
            {
                S.hit = true;
                S.onset = m->hitStr.load();
                lastHitSeq = hs;
            }
            const int ks = m->kickSeq.load();
            if (ks != lastKickSeq)
            {
                S.kick = true;
                lastKickSeq = ks;
            }
        }

        // Advances one body: elastic springs, tumble, spikes, droplets.
        void stepBody(Body &b, int slot, float dt)
        {
            const float R = EV_REF_R;
            Evolved *m = module;

            float life = 0.6f, audioAct = 0.f;
            float attrX = 0.f, attrY = 0.f, attrK = 0.3f;
            float dyingK = 0.f;
            bool ate = false;
            b.eatF = 0.f;
            b.mood = Evolved::MOOD_WANDER;
            b.energy = 0.7f;

            if (m)
            {
                Evolved::Pub &P = m->pub[slot];
                b.bx = P.x.load();
                b.by = P.y.load();
                b.bvx = P.vx.load();
                b.bvy = P.vy.load();
                life = P.life.load();
                attrX = P.ax.load();
                attrY = P.ay.load();
                attrK = P.ak.load();
                b.eatF = P.eat.load();
                b.mood = P.mood.load();
                b.energy = P.energy.load();
                b.age = P.age.load();
                dyingK = P.dying.load();
                audioAct = m->audioActA.load();
                const int es = P.eatSeq.load();
                if (es != b.lastEatSeq)
                {
                    ate = true;
                    b.lastEatSeq = es;
                }
            }
            else
            {
                // library preview: a self-driven demo creature
                b.bx = std::cos(t * 0.30f) * 150.f;
                b.by = std::sin(t * 0.45f) * 25.f;
                b.bvx = -std::sin(t * 0.30f) * 45.f;
                b.bvy = std::cos(t * 0.45f) * 11.f;
                attrX = b.bx + b.bvx;
                attrY = b.by + b.bvy;
                b.age = 10.f;
            }

            bool hit = S.hit;
            bool kick = S.kick;
            float onset = S.onset;
            if (ate)
            {
                hit = true;
                onset = std::max(onset, 0.55f);
            }

            // ---- birth growth (elastic overshoot) and death swell / fade ----
            {
                const float g = clampT(b.age / 3.2f, 0.f, 1.f);
                const float gs = (g >= 1.f) ? 1.f : 1.f - std::exp(-6.f * g) * std::cos(12.f * g);
                b.grow = 0.16f + 0.84f * gs;
                float dy = 1.f;
                if (dyingK > 0.f)
                    dy = (1.f + 0.35f * smooth01(0.f, 0.35f, dyingK)) * (1.f - smooth01(0.45f, 1.f, dyingK));
                b.scale = b.grow * dy;
                b.dieK = dyingK;
            }

            const float sizeScale = (0.72f + 0.55f * S.sizeK) * b.indiv;
            const float audioEnv = S.audio ? S.env * S.sens : 0.f;
            const float lowA = S.audio ? S.low * S.sens : 0.f;
            const float midA = S.audio ? S.mid * S.sens : 0.f;
            const float highA = S.audio ? S.high * S.sens : 0.f;
            const float criticalField = 0.28f;

            float field = S.field;
            if (dyingK > 0.f)
                field = std::max(field, 0.55f + 0.7f * dyingK); // overload: spikes flare up before the end
            field = std::min(field, 1.3f);

            // ---- punch (transient energy) ----
            b.punch *= std::exp(-dt * 6.f);
            if (hit)
                b.punch = std::min(b.punch + onset * 1.3f, 1.2f);
            const float punch = b.punch;

            // ---- activity: sound OR the creature's own life keeps it blooming ----
            float actT = std::max(audioAct, life);
            if (dyingK > 0.f)
                actT = std::max(actT, std::min(1.f, 0.4f + dyingK));
            b.act += (actT - b.act) * (1.f - std::exp(-(actT > b.act ? 14.f : 2.f) * dt));
            const float act = b.act;
            b.calmK = smooth01(0.15f, 0.85f, 1.f - act);

            b.wt += dt * (0.7f + 0.8f * act + 1.5f * audioEnv + 1.0f * midA);

            // ---- 3D tumble (rolls along with the swimming direction) ----
            const float tt = t + b.seed * 10.f;
            const float spinMag = (0.18f + 0.8f * S.motion) * (0.35f + 0.65f * act) + 1.2f * lowA + 2.f * dyingK;
            const V3 axis = norm3(v3(0.7f * std::sin(tt * 0.29f + 0.5f),
                                     0.8f + 0.5f * std::sin(tt * 0.41f + 2.f),
                                     0.6f * std::cos(tt * 0.23f)));
            const V3 omT = axis * spinMag + v3(-b.bvy * 0.012f, b.bvx * 0.012f, 0.f);
            b.om = b.om + (omT - b.om) * (1.f - std::exp(-1.5f * dt));
            if (kick || hit)
            {
                const V3 rv = norm3(v3(hash1(tt * 13.1f + 1.f) - 0.5f,
                                       hash1(tt * 7.7f + 3.f) - 0.5f,
                                       hash1(tt * 3.3f + 5.f) - 0.5f));
                b.om = b.om + rv * (kick ? 3.f : (1.2f + 2.f * onset));
            }
            b.spinVel = len3(b.om);
            if (b.spinVel > 5.f)
            {
                b.om = b.om * (5.f / b.spinVel);
                b.spinVel = 5.f;
            }
            rotateBody(b, b.om, dt);

            // ---- elastic springs: they overshoot, so the body jiggles ----
            {
                const float speed = std::sqrt(b.bvx * b.bvx + b.bvy * b.bvy);
                const float vsT = clampT(speed / 150.f, 0.f, 1.f) * 0.30f;
                b.vsV += (150.f * (vsT - b.vsS) - 7.5f * b.vsV) * dt; // omega ~12 rad/s, damping ~0.3
                b.vsS += b.vsV * dt;
                b.brV += (110.f * (0.f - b.brS) - 5.0f * b.brV) * dt;
                b.brS += b.brV * dt;
                b.jelV += (130.f * (0.f - b.jelS) - 3.2f * b.jelV) * dt;
                b.jelS += b.jelV * dt;

                if (hit)
                {
                    b.brV += onset * 1.8f * (0.5f + 0.5f * hash1(tt * 4.1f));
                    b.jelV += onset * 3.2f * (hash1(tt * 8.3f) > 0.5f ? 1.f : -1.f);
                    const float a = hash1(tt * 9.7f + 1.f) * 2.f * (float)M_PI;
                    b.ja = norm3(v3(std::cos(a), std::sin(a), 0.5f * (hash1(tt * 2.9f) - 0.5f)));
                }
                if (ate)
                    b.brV += 3.2f;
                if (S.beatC > 0.5f && S.beatF > 0.4f)
                    b.brV += 0.5f * S.beatF * S.beatC;

                b.vsS = clampT(b.vsS, -0.2f, 0.5f);
                b.brS = clampT(b.brS, -0.35f, 0.45f);
                b.jelS = clampT(b.jelS, -0.35f, 0.35f);
                b.tail = clampT(b.vsS * 1.1f, 0.f, 0.4f);
                b.velD = norm3(v3(b.bvx, b.bvy, 0.f));
            }

            // ---- attractor (mouse / food / dance point): spikes lean toward it ----
            {
                const float adx = attrX - b.bx, ady = attrY - b.by;
                const float adist = std::sqrt(adx * adx + ady * ady);
                const float ak = attrK * smooth01(6.f, 45.f, adist);
                b.magLen = clampT(ak * 1.2f, 0.f, 1.2f);
                if (adist > 1.f)
                    b.magA = std::atan2(ady, adx);
                b.magD = norm3(v3(std::cos(b.magA) * 0.8f, std::sin(b.magA) * 0.8f, 0.6f));
            }

            // ---- body geometry ----
            b.bodyBase = R * sizeScale * (0.26f + 0.09f * field * (0.4f + 0.6f * act) + 0.10f * lowA + 0.04f * audioEnv + 0.02f * S.pulse + 0.05f * punch + 0.025f * S.beatF * S.beatC + 0.04f * b.eatF) * (1.f + 0.20f * b.calmK + 0.03f * std::sin(b.wt * 1.7f)) * b.scale;
            if (dyingK < 0.01f)
                b.fullR = clampT(b.bodyBase / std::max(b.scale, 0.3f), 8.f, 40.f);
            b.wobAmt = 0.10f + 0.07f * field * act + 0.05f * audioEnv + 0.08f * midA;
            b.ripAmt = 0.12f * midA + 0.10f * S.pulse + 0.06f * punch;
            b.ell = 0.12f + 0.08f * act;
            b.stretch = clampT(0.20f * b.magLen * (0.4f + field) * (0.35f + 0.65f * act), 0.f, 0.30f);

            // ---- soft-body slosh: the body trails behind its motion and wobbles ----
            const float cAmt = 0.45f + 0.55f * act;
            const float stx = -b.bvx * 0.050f * cAmt + std::cos(b.wt * 0.7f) * R * 0.035f * cAmt;
            const float sty = -b.bvy * 0.050f * cAmt + std::sin(b.wt * 0.9f) * R * 0.035f * cAmt;
            if (hit)
            {
                b.slVX += (hash1(tt * 5.1f) - 0.5f) * 36.f * (0.5f + onset);
                b.slVY += (hash1(tt * 6.3f) - 0.5f) * 36.f * (0.5f + onset);
            }
            const float ck = 11.f, cd = 2.0f + S.visc * 3.5f; // softer and less damped = more elastic
            b.slVX += (ck * (stx - b.slX) - cd * b.slVX) * dt;
            b.slVY += (ck * (sty - b.slY) - cd * b.slVY) * dt;
            b.slX += b.slVX * dt;
            b.slY += b.slVY * dt;
            const float sMax = R * 0.28f;
            b.slX = clampT(b.slX, -sMax, sMax);
            b.slY = clampT(b.slY, -sMax, sMax);
            b.offX = b.bx + b.slX;
            b.offY = b.by + b.slY;

            // ---- spikes ----
            for (int i = 0; i < N_SPIKES; ++i)
            {
                Spike &s = b.spikes[i];

                const V3 wd = m3mul(b.Rm, s.d);
                const float align = 0.5f + 0.5f * dot3(wd, b.magD);
                const float gate = 0.25f + 0.75f * act;
                const float localField = (field * (0.80f + 0.35f * align * b.magLen) + audioEnv * (0.45f + 0.70f * align) + highA * (0.15f + 0.55f * s.rnd) + S.pulse * 0.20f + punch * 0.30f + 0.15f * life) * gate;

                const float threshold = (s.h > 0.05f) ? criticalField * 0.85f : criticalField;

                float target = 0.f;
                if (localField > threshold)
                {
                    const float drive = localField - threshold;
                    const float clump = 0.65f + 0.35f * std::sin(s.d.x * 5.f + s.d.z * 3.f + b.wt * 0.8f);
                    const float wave = 1.f + 0.28f * act * std::sin(wd.x * 3.f - wd.y * 2.f - b.wt * 2.4f);
                    const float fizz = 1.f + 0.5f * highA * std::sin(b.wt * 14.f + s.phase * 7.f);
                    target = std::sqrt(drive) * 2.0f * S.spikeAmt * (0.45f + 0.55f * s.rnd) * clump * wave * fizz * (1.f + 0.5f * punch) * (0.90f + 0.10f * std::sin(b.wt * 3.f + s.phase));
                    target = std::min(target, 1.2f);
                }

                // bouncier spikes: less damping than before
                const float k = 60.f * (1.1f - S.visc * 0.4f) * (1.f + 1.2f * audioEnv);
                const float damp = (6.f + S.visc * 7.f) * (1.f + 0.6f * audioEnv);
                s.v += (k * (target - s.h) - damp * s.v) * dt;
                s.h += s.v * dt;
                if (s.h < 0.f)
                {
                    s.h = 0.f;
                    s.v = 0.f;
                }
                if (s.h > 1.3f)
                {
                    s.h = 1.3f;
                    s.v = 0.f;
                }
            }

            // ---- satellite droplets: wide 3D orbits, reach toward the mouse ----
            const float pull = std::max(smooth01(0.30f, 0.85f, field * (0.5f + 0.5f * act)), b.calmK);
            const V3 off3 = v3(b.offX, b.offY, 0.f);
            const float limDist = R * 0.9f * sizeScale * b.scale;
            const V3 toMouse = v3(mxL - b.offX, myL - b.offY, 0.f);
            const float tmLen = len3(toMouse);
            const V3 toMouseN = (tmLen > 1.f) ? norm3(toMouse) : v3(0.f, 0.f, 0.f);
            const float reach = std::min(tmLen, 70.f);
            const float mSense = (b.mood == Evolved::MOOD_CURIOUS) ? mouseSense : mouseSense * 0.15f;
            const float dropShow = smooth01(0.10f, 0.70f, b.scale);

            for (int i = 0; i < N_DROPS; ++i)
            {
                Drop &d = b.drops[i];

                if (kick || hit)
                    d.dv += (kick ? 38.f : 22.f * (0.5f + onset)) * (0.4f + hash1(i * 1.3f + tt));

                float tgt = d.rest * sizeScale * b.scale * (1.f - pull) + b.bodyBase * 0.45f * pull;
                tgt += audioEnv * 3.f * std::sin(b.wt * 8.f + d.phase);
                tgt += highA * 4.f * std::sin(b.wt * 17.f + d.phase * 2.f) * (1.f - pull);
                tgt += 2.5f * (1.f - pull) * std::sin(b.wt * 1.3f + d.phase);

                const float k = 26.f;
                const float damp = 4.f + S.visc * 7.f;
                d.dv += (k * (tgt - d.dist) - damp * d.dv) * dt;
                d.dist += d.dv * dt;
                d.dist = clampT(d.dist, 0.f, limDist);

                d.ang += ((d.w * 2.f + b.spinVel * (0.3f + 0.4f * d.phase / 6.2832f)) * (1.f - pull)) * dt;

                const float ca = std::cos(d.ang), sa = std::sin(d.ang);
                const V3 local = d.e1 * (ca * d.dist) + d.e2 * (sa * d.dist);
                V3 P = m3mul(b.Rm, local);
                P.x *= 1.45f; // the tank is wide: orbits stretch horizontally
                P = P + off3 + b.magD * (field * b.magLen * act * R * 0.10f * (1.f - pull));

                // the cursor makes droplets reach out toward it
                if (mSense > 0.02f)
                    P = P + toMouseN * (reach * mSense * 0.45f * (0.3f + 0.7f * d.phase / 6.2832f) * (1.f - 0.5f * pull));

                project(P, d.x, d.y, d.sc);
                d.z = P.z;

                const float limX = EV_TANK_W * 0.5f - 4.f - d.r * d.sc;
                const float limY = EV_TANK_H * 0.5f - 4.f - d.r * d.sc;
                d.x = clampT(d.x, -limX, limX);
                d.y = clampT(d.y, -limY, limY);

                d.vis = smooth01(0.85f * b.bodyBase, 1.15f * b.bodyBase, d.dist) * dropShow;
            }

            buildGeometry(b);
        }

        // Builds the projected 3D scene of one body for this frame.
        void buildGeometry(Body &b)
        {
            const float R = EV_REF_R;
            const V3 off3 = v3(b.offX, b.offY, 0.f);

            for (int i = 0; i < GN; ++i)
            {
                const V3 d = ldir[i];
                const V3 wd = m3mul(b.Rm, d);
                b.wpos[i] = wd * surfaceR(b, d, wd) + off3;
            }

            for (int i = 0; i < LAT; ++i)
            {
                for (int j = 0; j < LON; ++j)
                {
                    const int id = i * LON + j;
                    const int jp = i * LON + ((j + 1) % LON);
                    const int jm = i * LON + ((j + LON - 1) % LON);
                    const int ip = std::min(i + 1, (int)LAT - 1) * LON + j;
                    const int im = std::max(i - 1, 0) * LON + j;
                    b.wnorm[id] = norm3(cross3(b.wpos[jp] - b.wpos[jm], b.wpos[ip] - b.wpos[im]));
                }
            }

            for (int k = 0; k < NB; ++k)
                b.sil[k] = 0.f;
            for (int i = 0; i < GN; ++i)
            {
                project(b.wpos[i], b.psx[i], b.psy[i], b.psc[i]);
                const float dx = b.psx[i] - b.offX, dy = b.psy[i] - b.offY;
                const float rad = std::sqrt(dx * dx + dy * dy);
                float a = std::atan2(dy, dx);
                if (a < 0.f)
                    a += 2.f * (float)M_PI;
                int bin = (int)(a / (2.f * (float)M_PI) * NB);
                if (bin >= NB)
                    bin = NB - 1;
                if (rad > b.sil[bin])
                    b.sil[bin] = rad;
            }
            for (int k = 0; k < NB; ++k)
                if (b.sil[k] <= 0.f)
                    b.sil[k] = b.bodyBase;
            // three smoothing passes give a clean, round outline
            float tmp[NB];
            for (int pass = 0; pass < 3; ++pass)
            {
                for (int k = 0; k < NB; ++k)
                    tmp[k] = 0.25f * b.sil[(k + NB - 1) % NB] + 0.5f * b.sil[k] + 0.25f * b.sil[(k + 1) % NB];
                for (int k = 0; k < NB; ++k)
                    b.sil[k] = tmp[k];
            }
            const float silMax = EV_TANK_H * 0.46f;
            for (int k = 0; k < NB; ++k)
                b.sil[k] = std::min(b.sil[k], silMax);

            // ---- spikes ----
            const float lean = b.magLen * 0.25f * b.act;
            const float limX = EV_TANK_W * 0.5f - 3.f;
            const float limY = EV_TANK_H * 0.5f - 3.f;
            for (int i = 0; i < N_SPIKES; ++i)
            {
                Spike &s = b.spikes[i];
                const V3 wd = m3mul(b.Rm, s.d);
                const float rb = surfaceR(b, s.d, wd) - 1.2f;
                const V3 base = wd * rb + off3;
                const V3 nrm = norm3(wd + b.magD * lean + cross3(b.om, wd) * 0.10f);
                const float hpx = s.h * R * 0.20f * b.scale;

                s.vis = hpx > 0.6f;
                if (!s.vis)
                    continue;

                const V3 tip = base + nrm * hpx;
                float sb, st;
                project(base, s.bx, s.by, sb);
                project(tip, s.tx, s.ty, st);

                // keep tips inside the glass rectangle
                s.tx = clampT(s.tx, -limX, limX);
                s.ty = clampT(s.ty, -limY, limY);

                s.front = nrm.z >= 0.f;
                s.hw = (0.9f + 1.5f * std::min(1.f, hpx / 8.f)) * sb;
                s.spec = std::pow(std::max(0.f, dot3(nrm, Hv)), 16.f);
                s.lit = 0.35f + 0.65f * std::max(0.f, dot3(nrm, Lv));
            }
        }

        // Finds the mouse over the module (rack coordinates), tells the module
        // about it, and smooths the "sense" amount used for visual reactions.
        void senseMouse(float dt)
        {
            mouseInTank = false;
            bool hov = false;
            float lx = 0.f, ly = 0.f;

            if (module)
            {
                ModuleWidget *mw = getAncestorOfType<ModuleWidget>();
                if (mw && APP && APP->scene && APP->scene->rack)
                {
                    const Vec loc = APP->scene->rack->getMousePos().minus(mw->box.pos);
                    hov = loc.x >= 0.f && loc.y >= 0.f && loc.x <= mw->box.size.x && loc.y <= mw->box.size.y;
                    lx = loc.x - (EV_DISP_X + EV_DISP_W * 0.5f);
                    ly = loc.y - (EV_DISP_Y + EV_AREA_H * 0.5f);
                }
            }

            if (hov)
            {
                if (mouseHad)
                {
                    const float inst = std::sqrt((lx - pmx) * (lx - pmx) + (ly - pmy) * (ly - pmy)) / std::max(dt, 0.001f);
                    mouseSpd += (inst - mouseSpd) * std::min(1.f, dt * 10.f);
                }
                pmx = lx;
                pmy = ly;
                mxL = lx;
                myL = ly;
                mouseInTank = std::fabs(lx) < EV_TANK_W * 0.5f && std::fabs(ly) < EV_TANK_H * 0.5f;
            }
            else
            {
                mouseSpd = 0.f;
            }
            mouseHad = hov;

            if (module)
            {
                module->mouseHover.store(hov);
                module->mouseX.store(lx);
                module->mouseY.store(ly);
                module->mouseSpeed.store(mouseSpd);
            }

            const float tgt = (module && hov && module->mouseEnabled) ? module->curioA.load() : 0.f;
            mouseSense += (tgt - mouseSense) * (1.f - std::exp(-6.f * dt));
        }

        // Creates bodies for new lifeforms, starts death bursts for the ones
        // that left, and advances all bodies.
        void syncAndStep(float dt, bool paused)
        {
            readShared();

            if (!module)
            {
                // library preview: one demo creature
                Body &b0 = bodies[0];
                if (!b0.shown)
                {
                    initBody(b0, 0, 1);
                    stepBody(b0, 0, 1.f / 60.f);
                }
            }
            else
            {
                for (int s = 0; s < EV_SLOTS; ++s)
                {
                    Body &b = bodies[s];
                    Evolved::Pub &P = module->pub[s];
                    const int act = P.active.load();
                    const int gen = P.gen.load();
                    if (act)
                    {
                        if (!b.shown || b.gen != gen)
                        {
                            initBody(b, s, gen);
                            const int par = P.parent.load();
                            if (par >= 0 && par < EV_SLOTS && par != s && P.age.load() < 1.f)
                            {
                                b.parent = par;
                                b.bx = P.x.load();
                                b.by = P.y.load();
                                spawnBurst(1, b.bx, b.by, 12.f, b.hue, b.seed);
                                // the parent recoils elastically
                                Body &pb = bodies[par];
                                if (pb.shown)
                                {
                                    const float dx = b.bx - pb.offX, dy = b.by - pb.offY;
                                    pb.brV -= 3.5f;
                                    pb.jelV += 4.5f;
                                    pb.ja = norm3(v3(dx, dy, 0.f));
                                }
                            }
                            stepBody(b, s, 1.f / 60.f); // build geometry right away
                        }
                    }
                    else if (b.shown)
                    {
                        // the lifeform is gone: huge burst where it was
                        spawnBurst(0, b.offX, b.offY, b.fullR, b.hue, b.seed);
                        b.shown = false;
                    }
                }
            }

            if (!paused)
                for (int s = 0; s < EV_SLOTS; ++s)
                    if (bodies[s].shown)
                        stepBody(bodies[s], s, dt);
        }

        // ----- Drawing (flat fills only) -----

        // White perforated bezel, groove and glass of the rectangular tank.
        void drawTank(NVGcontext *vg)
        {
            const float W = EV_DISP_W, H = EV_AREA_H, pad = EV_TANK_PAD;
            const int bi = module ? clampT(module->bgIndex, 0, 15) : 0;
            const EvSwatch &bg = EV_PALETTE[bi];

            nvgBeginPath(vg);
            nvgRoundedRect(vg, 0.f, 0.f, W, H, 8.f);
            nvgFillColor(vg, nvgRGB(0xc4, 0xcb, 0xd6));
            nvgFill(vg);
            nvgStrokeColor(vg, nvgRGBA(255, 255, 255, 90));
            nvgStrokeWidth(vg, 1.f);
            nvgStroke(vg);

            // perforation along the bezel
            nvgBeginPath(vg);
            for (float x = 10.f; x <= W - 10.f; x += 8.f)
            {
                nvgCircle(vg, x, pad * 0.5f, 0.85f);
                nvgCircle(vg, x, H - pad * 0.5f, 0.85f);
            }
            for (float y = 10.f; y <= H - 10.f; y += 8.f)
            {
                nvgCircle(vg, pad * 0.5f, y, 0.85f);
                nvgCircle(vg, W - pad * 0.5f, y, 0.85f);
            }
            nvgFillColor(vg, nvgRGBA(52, 60, 74, 215));
            nvgFill(vg);

            // groove
            nvgBeginPath(vg);
            nvgRoundedRect(vg, pad - 1.6f, pad - 1.6f, EV_TANK_W + 3.2f, EV_TANK_H + 3.2f, 5.f);
            nvgStrokeWidth(vg, 2.f);
            nvgStrokeColor(vg, nvgRGBA(0, 0, 0, 70));
            nvgStroke(vg);

            // glass (background colour from the palette)
            nvgBeginPath(vg);
            nvgRoundedRect(vg, pad, pad, EV_TANK_W, EV_TANK_H, 4.f);
            nvgFillColor(vg, nvgRGB(bg.r, bg.g, bg.b));
            nvgFill(vg);

            // tank floor band and a soft vertical reflection
            nvgBeginPath(vg);
            nvgRect(vg, pad, pad + EV_TANK_H * 0.88f, EV_TANK_W, EV_TANK_H * 0.12f);
            nvgFillColor(vg, nvgRGBA(40, 52, 76, 16));
            nvgFill(vg);
            //nvgBeginPath(vg);
            //nvgRect(vg, pad + EV_TANK_W * 0.07f, pad + 4.f, 5.f, EV_TANK_H - 8.f);
            //nvgFillColor(vg, nvgRGBA(255, 255, 255, 60));
            //nvgFill(vg);
        }

        // True when the chosen background is dark (cursor ripples turn white).
        bool darkBackground() const
        {
            const int bi = module ? clampT(module->bgIndex, 0, 15) : 0;
            const EvSwatch &bg = EV_PALETTE[bi];
            return (0.299f * bg.r + 0.587f * bg.g + 0.114f * bg.b) < 110.f;
        }

        // Contact shadow on the tank floor; it shrinks and fades when the
        // creature swims higher.
        void drawShadow(NVGcontext *vg, float cx, float cy, const Body &b)
        {
            const float floorY = cy + EV_TANK_H * 0.5f - 10.f;
            const float h = floorY - (cy + b.offY);
            const float k = clampT(1.f - h / 150.f, 0.3f, 1.f) * clampT(b.scale, 0.f, 1.f);
            nvgBeginPath(vg);
            nvgEllipse(vg, cx + b.offX, floorY, b.bodyBase * 1.3f * k + 3.f, b.bodyBase * 0.30f * k + 1.5f);
            nvgFillColor(vg, nvgRGBA(40, 52, 76, (int)(46.f * k)));
            nvgFill(vg);
        }

        // Glowing food pellets.
        void drawFood(NVGcontext *vg, float cx, float cy)
        {
            if (!module)
                return;
            for (int i = 0; i < EV_FOODS; ++i)
            {
                const float show = module->foodShowA[i].load();
                if (show < 0.02f)
                    continue;
                const float x = cx + module->foodXA[i].load();
                const float y = cy + module->foodYA[i].load();
                const float pul = 0.5f + 0.5f * std::sin(t * 4.f + (float)i * 1.7f);
                const float r = 2.8f * show;

                nvgBeginPath(vg);
                nvgCircle(vg, x, y, r * 3.4f);
                nvgFillColor(vg, nvgRGBA(60, 190, 205, (int)(46.f * pul * show)));
                nvgFill(vg);
                nvgBeginPath(vg);
                nvgCircle(vg, x, y, r);
                nvgFillColor(vg, nvgRGBA(30, 150, 170, (int)(255.f * show)));
                nvgFill(vg);
                nvgBeginPath(vg);
                nvgCircle(vg, x - r * 0.3f, y - r * 0.3f, r * 0.35f);
                nvgFillColor(vg, nvgRGBA(255, 255, 255, (int)(230.f * show)));
                nvgFill(vg);
            }
        }

        // Soft ripples on the glass where the cursor is.
        void drawMouse(NVGcontext *vg, float cx, float cy)
        {
            if (mouseSense < 0.03f || !mouseInTank)
                return;
            const float x = cx + mxL, y = cy + myL;
            const bool dk = darkBackground();
            const int cr = dk ? 220 : 60, cg = dk ? 230 : 110, cb = dk ? 255 : 180;
            for (int k = 0; k < 3; ++k)
            {
                float ph = t * 0.9f + (float)k / 3.f;
                ph -= std::floor(ph);
                nvgBeginPath(vg);
                nvgCircle(vg, x, y, 3.f + 16.f * ph);
                nvgStrokeWidth(vg, 1.f);
                nvgStrokeColor(vg, nvgRGBA(cr, cg, cb, (int)((1.f - ph) * 70.f * mouseSense)));
                nvgStroke(vg);
            }
            nvgBeginPath(vg);
            nvgCircle(vg, x, y, 1.6f);
            nvgFillColor(vg, nvgRGBA(cr, cg, cb, (int)(120.f * mouseSense)));
            nvgFill(vg);
        }

        void silhouettePath(NVGcontext *vg, const Body &b, float bcx, float bcy)
        {
            nvgBeginPath(vg);
            for (int k = 0; k < NB; ++k)
            {
                const float a = 2.f * (float)M_PI * (float)k / (float)NB;
                const float x = bcx + std::cos(a) * b.sil[k];
                const float y = bcy + std::sin(a) * b.sil[k];
                if (k == 0)
                    nvgMoveTo(vg, x, y);
                else
                    nvgLineTo(vg, x, y);
            }
            nvgClosePath(vg);
        }

        // The elastic neck joining a newborn to its parent. It thins out and
        // snaps as the two drift apart.
        void drawBridge(NVGcontext *vg, float cx, float cy, const Body &c, const Body &p)
        {
            const float pr = p.bodyBase, br = c.bodyBase;
            const float x1 = cx + p.offX, y1 = cy + p.offY;
            const float x2 = cx + c.offX, y2 = cy + c.offY;
            float dx = x2 - x1, dy = y2 - y1;
            const float d = std::sqrt(dx * dx + dy * dy);
            if (d < 1.f)
                return;
            const float tAge = clampT(c.age / 1.5f, 0.f, 1.f);
            const float tDist = clampT((d - (pr + br) * 0.4f) / ((pr + br) * 1.0f), 0.f, 1.f);
            const float k = (1.f - tAge) * (1.f - tDist);
            if (k < 0.02f)
                return;
            const float neck = std::min(pr, br) * 0.9f * std::pow(k, 0.8f);
            const float ux = dx / d, uy = dy / d;
            const float qx = -uy, qy = ux;
            const float mx = 0.5f * (x1 + x2), my = 0.5f * (y1 + y2);
            const float cp = 2.f * neck - 0.415f * (pr + br);

            nvgBeginPath(vg);
            nvgMoveTo(vg, x1 + ux * pr * 0.55f + qx * pr * 0.83f, y1 + uy * pr * 0.55f + qy * pr * 0.83f);
            nvgQuadTo(vg, mx + qx * cp, my + qy * cp, x2 - ux * br * 0.55f + qx * br * 0.83f, y2 - uy * br * 0.55f + qy * br * 0.83f);
            nvgLineTo(vg, x2 - ux * br * 0.55f - qx * br * 0.83f, y2 - uy * br * 0.55f - qy * br * 0.83f);
            nvgQuadTo(vg, mx - qx * cp, my - qy * cp, x1 + ux * pr * 0.55f - qx * pr * 0.83f, y1 + uy * pr * 0.55f - qy * pr * 0.83f);
            nvgClosePath(vg);
            nvgFillColor(vg, nvgRGB(0x0a, 0x0d, 0x13));
            nvgFill(vg);
        }

        // Black silhouette with a cool rim plus normal-based specular highlights.
        void drawBody(NVGcontext *vg, float cx, float cy, float glossIn, const Body &b)
        {
            const float gloss0 = glossIn;
            const float bcx = cx + b.offX, bcy = cy + b.offY;
            const bool dk = darkBackground();

            silhouettePath(vg, b, bcx, bcy);
            nvgFillColor(vg, nvgRGB(0x0a, 0x0d, 0x13));
            nvgFill(vg);
            silhouettePath(vg, b, bcx, bcy);
            nvgStrokeWidth(vg, 1.f);
            nvgStrokeColor(vg, nvgRGBA(130, 180, 255, (int)((dk ? 170.f : 90.f) * gloss0)));
            nvgStroke(vg);

            for (int i = 0; i < GN; ++i)
            {
                const V3 &N = b.wnorm[i];
                if (N.z < 0.25f)
                    continue;
                // alpha is weighted by latitude so the poles don't glow
                // brighter than the equator
                const float sc = b.psc[i] * 0.42f;
                const float gloss = glossIn * lw[i];
                const float px = cx + b.psx[i], py = cy + b.psy[i];

                const float dL = dot3(N, Lv);
                if (dL > 0.55f)
                {
                    const float sh = std::pow(dL, 8.f);
                    nvgBeginPath(vg);
                    nvgCircle(vg, px, py, 4.2f * sc);
                    nvgFillColor(vg, nvgRGBA(215, 232, 255, (int)(34.f * sh * gloss)));
                    nvgFill(vg);
                }

                const float dH = dot3(N, Hv);
                if (dH > 0.80f)
                {
                    const float sp = std::pow(dH, 30.f);
                    nvgBeginPath(vg);
                    nvgCircle(vg, px, py, 3.4f * sc);
                    nvgFillColor(vg, nvgRGBA(235, 245, 255, (int)(70.f * sp * gloss)));
                    nvgFill(vg);
                    nvgBeginPath(vg);
                    nvgCircle(vg, px, py, 1.6f * sc);
                    nvgFillColor(vg, nvgRGBA(255, 255, 255, (int)(235.f * sp * gloss)));
                    nvgFill(vg);
                }

                const float dH2 = dot3(N, H2v);
                if (dH2 > 0.78f)
                {
                    const float sp = std::pow(dH2, 18.f);
                    nvgBeginPath(vg);
                    nvgCircle(vg, px, py, 2.4f * sc);
                    nvgFillColor(vg, nvgRGBA(120, 175, 255, (int)(95.f * sp * gloss)));
                    nvgFill(vg);
                }
            }
        }

        // Spikes for the back (front=false) or front (front=true) of the body.
        void drawSpikes(NVGcontext *vg, float cx, float cy, float gloss, bool front, const Body &b)
        {
            // Pass 1: dark silhouettes
            nvgBeginPath(vg);
            for (int i = 0; i < N_SPIKES; ++i)
            {
                const Spike &s = b.spikes[i];
                if (!s.vis || s.front != front)
                    continue;

                const float bx0 = cx + s.bx, by0 = cy + s.by;
                const float tx = cx + s.tx, ty = cy + s.ty;
                const float dx = tx - bx0, dy = ty - by0;
                const float L = std::sqrt(dx * dx + dy * dy);

                if (L < 1.0f)
                {
                    nvgCircle(vg, bx0 + dx * 0.5f, by0 + dy * 0.5f, s.hw * 0.8f);
                    continue;
                }
                const float ux = dx / L, uy = dy / L;
                const float px = -uy, py = ux;
                const float hw = s.hw;
                const float mxp = bx0 + ux * L * 0.5f, myp = by0 + uy * L * 0.5f;

                nvgMoveTo(vg, bx0 - px * hw, by0 - py * hw);
                nvgQuadTo(vg, mxp - px * hw * 0.35f, myp - py * hw * 0.35f, tx, ty);
                nvgQuadTo(vg, mxp + px * hw * 0.35f, myp + py * hw * 0.35f, bx0 + px * hw, by0 + py * hw);
                nvgClosePath(vg);
            }
            nvgFillColor(vg, nvgRGB(0x05, 0x06, 0x09));
            nvgFill(vg);

            // Pass 2: edge glints
            nvgBeginPath(vg);
            for (int i = 0; i < N_SPIKES; ++i)
            {
                const Spike &s = b.spikes[i];
                if (!s.vis || s.front != front)
                    continue;

                const float bx0 = cx + s.bx, by0 = cy + s.by;
                const float tx = cx + s.tx, ty = cy + s.ty;
                const float dx = tx - bx0, dy = ty - by0;
                const float L = std::sqrt(dx * dx + dy * dy);
                if (L < 3.f)
                    continue;
                const float ux = dx / L;
                nvgMoveTo(vg, bx0 - (-dy / L) * s.hw * 0.45f, by0 - ux * s.hw * 0.45f);
                nvgLineTo(vg, bx0 + dx * 0.96f, by0 + dy * 0.96f);
            }
            nvgStrokeWidth(vg, 0.6f);
            nvgLineCap(vg, NVG_ROUND);
            nvgStrokeColor(vg, nvgRGBA(190, 208, 235, (int)((front ? 110.f : 70.f) * gloss)));
            nvgStroke(vg);

            // Pass 3: sparkling tips
            for (int i = 0; i < N_SPIKES; ++i)
            {
                const Spike &s = b.spikes[i];
                if (!s.vis || s.front != front || s.spec < 0.12f)
                    continue;
                nvgBeginPath(vg);
                nvgCircle(vg, cx + s.tx, cy + s.ty, 0.7f + 0.5f * s.spec);
                nvgFillColor(vg, nvgRGBA(255, 255, 255, (int)(255.f * std::min(1.f, s.spec * 1.4f) * gloss * s.lit)));
                nvgFill(vg);
            }
        }

        // Orbiting droplets for the back or front of the body.
        void drawDrops(NVGcontext *vg, float cx, float cy, float gloss, bool front, const Body &b)
        {
            for (int i = 0; i < N_DROPS; ++i)
            {
                const Drop &d = b.drops[i];
                if ((d.z >= 0.f) != front)
                    continue;
                if (d.vis < 0.02f)
                    continue;

                const float rr = d.r * d.sc * std::sqrt(d.vis);
                const float px = cx + d.x, py = cy + d.y;

                nvgBeginPath(vg);
                nvgCircle(vg, px, py, rr);
                nvgFillColor(vg, nvgRGB(0x0a, 0x0d, 0x13));
                nvgFill(vg);

                if (rr > 1.3f)
                {
                    nvgBeginPath(vg);
                    nvgCircle(vg, px - rr * 0.32f, py - rr * 0.38f, rr * 0.24f);
                    nvgFillColor(vg, nvgRGBA(255, 255, 255, (int)(210.f * gloss)));
                    nvgFill(vg);
                }
            }
        }

        // Death and birth effects, normal composite so they are visible on
        // any background even with the glow off.
        void drawBurstsFlat(NVGcontext *vg, float cx, float cy)
        {
            for (int bi = 0; bi < 8; ++bi)
            {
                const Burst &u = bursts[bi];
                if (!u.on)
                    continue;
                const Rgb hc = EV_HUES[u.hue];
                const Rgb lc = mixW(hc, 0.5f);
                const float ph = clampT(u.age / u.life, 0.f, 1.f);
                const float x = cx + u.x, y = cy + u.y;

                if (u.kind == 0)
                {
                    // central flash
                    const float flash = std::exp(-u.age * 7.f);
                    if (flash > 0.02f)
                    {
                        const float rad = u.r * 3.5f + 40.f;
                        const NVGpaint fp = nvgRadialGradient(vg, x, y, 0.f, rad,
                                                              nvgRGBA(hc.r, hc.g, hc.b, (int)(190.f * flash)), nvgRGBA(hc.r, hc.g, hc.b, 0));
                        nvgBeginPath(vg);
                        nvgCircle(vg, x, y, rad);
                        nvgFillPaint(vg, fp);
                        nvgFill(vg);
                    }
                    // shock rings
                    for (int k = 0; k < 3; ++k)
                    {
                        const float p2 = clampT(ph * 1.25f - 0.12f * (float)k, 0.f, 1.f);
                        if (p2 <= 0.f || p2 >= 1.f)
                            continue;
                        const float rad = u.r * 0.8f + (40.f + 45.f * (float)k) * (1.f - std::exp(-3.5f * p2));
                        nvgBeginPath(vg);
                        nvgCircle(vg, x, y, rad);
                        nvgStrokeWidth(vg, 2.6f - 1.4f * p2);
                        nvgStrokeColor(vg, nvgRGBA(hc.r, hc.g, hc.b, (int)((1.f - p2) * (1.f - p2) * 170.f)));
                        nvgStroke(vg);
                    }
                    // sparks
                    for (int k = 0; k < 26; ++k)
                    {
                        const float a = hash1((float)k * 3.1f + u.seed * 7.f) * 2.f * (float)M_PI;
                        const float sp = 50.f + 130.f * hash1((float)k * 5.3f + u.seed * 3.f);
                        const float dist = sp * (1.f - std::exp(-2.6f * u.age)) / 2.6f;
                        const float px = x + std::cos(a) * dist;
                        const float py = y + std::sin(a) * dist + 38.f * u.age * u.age;
                        const float rr = (2.0f + 1.6f * hash1((float)k * 1.7f)) * (1.f - ph);
                        if (rr < 0.2f)
                            continue;
                        nvgBeginPath(vg);
                        nvgCircle(vg, px, py, rr);
                        nvgFillColor(vg, nvgRGBA(lc.r, lc.g, lc.b, (int)((1.f - ph) * 230.f)));
                        nvgFill(vg);
                    }
                }
                else
                {
                    // birth: a ring and a spray of dark ferrofluid droplets
                    const float e = 1.f - std::exp(-4.f * u.age);
                    nvgBeginPath(vg);
                    nvgCircle(vg, x, y, 6.f + 34.f * e);
                    nvgStrokeWidth(vg, 2.f * (1.f - ph) + 0.5f);
                    nvgStrokeColor(vg, nvgRGBA(hc.r, hc.g, hc.b, (int)((1.f - ph) * 140.f)));
                    nvgStroke(vg);
                    for (int k = 0; k < 10; ++k)
                    {
                        const float a = hash1((float)k * 2.3f + u.seed * 5.f) * 2.f * (float)M_PI;
                        const float sp = 30.f + 50.f * hash1((float)k * 4.1f + u.seed);
                        const float dist = sp * e / 4.f * 2.f;
                        const float px = x + std::cos(a) * dist;
                        const float py = y + std::sin(a) * dist + 14.f * u.age * u.age;
                        const float rr = (1.2f + 1.8f * hash1((float)k * 6.1f)) * (1.f - ph * 0.8f);
                        nvgBeginPath(vg);
                        nvgCircle(vg, px, py, rr);
                        nvgFillColor(vg, nvgRGBA(10, 13, 19, (int)((1.f - ph * 0.6f) * 255.f)));
                        nvgFill(vg);
                        if (rr > 1.3f)
                        {
                            nvgBeginPath(vg);
                            nvgCircle(vg, px - rr * 0.32f, py - rr * 0.38f, rr * 0.24f);
                            nvgFillColor(vg, nvgRGBA(255, 255, 255, 200));
                            nvgFill(vg);
                        }
                    }
                }
            }
        }

        // Purple (or magenta / blue) bioluminescence, drawn on Rack's light
        // layer so it stays bright when the room is dimmed: halo, glowing
        // rim, spike lines and tips, droplets, food pellets, and the huge
        // death / birth bursts.
        void drawGlow(NVGcontext *vg)
        {
            const bool glowOn = module ? module->glowEnabled : true;
            if (!glowOn)
                return;
            auto A = [](float v)
            { return (int)clampT(v, 0.f, 255.f); };

            const float cx = EV_DISP_W * 0.5f, cy = EV_AREA_H * 0.5f;

            nvgSave(vg);
            nvgScissor(vg, EV_TANK_PAD, EV_TANK_PAD, EV_TANK_W, EV_TANK_H);
            nvgGlobalCompositeOperation(vg, NVG_LIGHTER);

            for (int s = 0; s < EV_SLOTS; ++s)
            {
                const Body &b = bodies[s];
                if (!b.shown || glowK < 0.01f)
                    continue;
                const Rgb hc = EV_HUES[b.hue];
                const Rgb c1 = mixW(hc, 0.35f), c2 = mixW(hc, 0.2f), c3 = mixW(hc, 0.65f), c4 = mixW(hc, 0.45f);
                const float k = clampT(glowK * (0.75f + 0.25f * b.act + 0.3f * b.punch) * (1.f + 1.5f * b.dieK), 0.f, 2.2f);
                const float bcx = cx + b.offX, bcy = cy + b.offY;

                // soft halo around the body
                const float reach = b.bodyBase * (1.8f + 1.8f * k) + 14.f * b.act;
                const NVGpaint halo = nvgRadialGradient(vg, bcx, bcy, b.bodyBase * 0.6f, reach,
                                                        nvgRGBA(hc.r, hc.g, hc.b, A(150.f * k)), nvgRGBA(hc.r, hc.g, hc.b, 0));
                nvgBeginPath(vg);
                nvgCircle(vg, bcx, bcy, reach);
                nvgFillPaint(vg, halo);
                nvgFill(vg);

                // glowing rim (wide soft stroke + thin bright stroke)
                silhouettePath(vg, b, bcx, bcy);
                nvgStrokeWidth(vg, 5.f);
                nvgStrokeColor(vg, nvgRGBA(hc.r, hc.g, hc.b, A(60.f * k)));
                nvgStroke(vg);
                silhouettePath(vg, b, bcx, bcy);
                nvgStrokeWidth(vg, 1.4f);
                nvgStrokeColor(vg, nvgRGBA(c1.r, c1.g, c1.b, A(210.f * k)));
                nvgStroke(vg);

                // spikes glow along their length and sparkle at the tips
                nvgBeginPath(vg);
                for (int i = 0; i < N_SPIKES; ++i)
                {
                    const Spike &sp = b.spikes[i];
                    if (!sp.vis)
                        continue;
                    nvgMoveTo(vg, cx + sp.bx, cy + sp.by);
                    nvgLineTo(vg, cx + sp.tx, cy + sp.ty);
                }
                nvgStrokeWidth(vg, 1.f);
                nvgLineCap(vg, NVG_ROUND);
                nvgStrokeColor(vg, nvgRGBA(c2.r, c2.g, c2.b, A(150.f * k)));
                nvgStroke(vg);

                nvgBeginPath(vg);
                for (int i = 0; i < N_SPIKES; ++i)
                {
                    const Spike &sp = b.spikes[i];
                    if (!sp.vis)
                        continue;
                    nvgCircle(vg, cx + sp.tx, cy + sp.ty, 1.3f);
                }
                nvgFillColor(vg, nvgRGBA(c3.r, c3.g, c3.b, A(190.f * k)));
                nvgFill(vg);

                // droplets
                for (int i = 0; i < N_DROPS; ++i)
                {
                    const Drop &d = b.drops[i];
                    if (d.vis < 0.02f)
                        continue;
                    const float rr = d.r * d.sc * std::sqrt(d.vis);
                    nvgBeginPath(vg);
                    nvgCircle(vg, cx + d.x, cy + d.y, rr * 2.4f + 1.f);
                    nvgFillColor(vg, nvgRGBA(hc.r, hc.g, hc.b, A(55.f * k * d.vis)));
                    nvgFill(vg);
                    nvgBeginPath(vg);
                    nvgCircle(vg, cx + d.x, cy + d.y, rr + 0.4f);
                    nvgStrokeWidth(vg, 1.f);
                    nvgStrokeColor(vg, nvgRGBA(c4.r, c4.g, c4.b, A(180.f * k * d.vis)));
                    nvgStroke(vg);
                }
            }

            // food pellets glow cyan in the dark
            if (module && glowK >= 0.01f)
            {
                for (int i = 0; i < EV_FOODS; ++i)
                {
                    const float show = module->foodShowA[i].load();
                    if (show < 0.02f)
                        continue;
                    const float x = cx + module->foodXA[i].load();
                    const float y = cy + module->foodYA[i].load();
                    nvgBeginPath(vg);
                    nvgCircle(vg, x, y, 9.f * show);
                    nvgFillColor(vg, nvgRGBA(60, 200, 220, A(70.f * glowK * show)));
                    nvgFill(vg);
                    nvgBeginPath(vg);
                    nvgCircle(vg, x, y, 2.4f * show);
                    nvgFillColor(vg, nvgRGBA(170, 245, 255, A(220.f * glowK * show)));
                    nvgFill(vg);
                }
            }

            // death and birth bursts: always bright, regardless of room light
            for (int bi = 0; bi < 8; ++bi)
            {
                const Burst &u = bursts[bi];
                if (!u.on)
                    continue;
                const Rgb hc = EV_HUES[u.hue];
                const Rgb lc = mixW(hc, 0.55f);
                const float ph = clampT(u.age / u.life, 0.f, 1.f);
                const float x = cx + u.x, y = cy + u.y;

                if (u.kind == 0)
                {
                    const float inten = std::pow(1.f - ph, 1.4f);
                    const float ease = 1.f - std::exp(-4.f * u.age);
                    const float rad = u.r * 2.5f + 170.f * ease;
                    const NVGpaint g = nvgRadialGradient(vg, x, y, 0.f, rad,
                                                         nvgRGBA(lc.r, lc.g, lc.b, A(235.f * inten)), nvgRGBA(hc.r, hc.g, hc.b, 0));
                    nvgBeginPath(vg);
                    nvgCircle(vg, x, y, rad);
                    nvgFillPaint(vg, g);
                    nvgFill(vg);

                    // white-hot core at the very beginning
                    const float core = std::exp(-u.age * 6.f);
                    if (core > 0.02f)
                    {
                        nvgBeginPath(vg);
                        nvgCircle(vg, x, y, u.r * 1.6f + 10.f);
                        nvgFillColor(vg, nvgRGBA(255, 255, 255, A(230.f * core)));
                        nvgFill(vg);
                    }
                    for (int k = 0; k < 3; ++k)
                    {
                        const float p2 = clampT(ph * 1.25f - 0.12f * (float)k, 0.f, 1.f);
                        if (p2 <= 0.f || p2 >= 1.f)
                            continue;
                        const float rr = u.r * 0.8f + (40.f + 45.f * (float)k) * (1.f - std::exp(-3.5f * p2));
                        nvgBeginPath(vg);
                        nvgCircle(vg, x, y, rr);
                        nvgStrokeWidth(vg, 4.f * (1.f - p2) + 1.f);
                        nvgStrokeColor(vg, nvgRGBA(lc.r, lc.g, lc.b, A((1.f - p2) * 210.f)));
                        nvgStroke(vg);
                    }
                    for (int k = 0; k < 26; ++k)
                    {
                        const float a = hash1((float)k * 3.1f + u.seed * 7.f) * 2.f * (float)M_PI;
                        const float sp = 50.f + 130.f * hash1((float)k * 5.3f + u.seed * 3.f);
                        const float dist = sp * (1.f - std::exp(-2.6f * u.age)) / 2.6f;
                        const float px = x + std::cos(a) * dist;
                        const float py = y + std::sin(a) * dist + 38.f * u.age * u.age;
                        nvgBeginPath(vg);
                        nvgCircle(vg, px, py, 3.2f * (1.f - ph) + 0.5f);
                        nvgFillColor(vg, nvgRGBA(lc.r, lc.g, lc.b, A((1.f - ph) * 200.f)));
                        nvgFill(vg);
                    }
                }
                else
                {
                    const float inten = 1.f - ph;
                    const float e = 1.f - std::exp(-4.f * u.age);
                    const float rad = 26.f + 50.f * e;
                    const NVGpaint g = nvgRadialGradient(vg, x, y, 0.f, rad,
                                                         nvgRGBA(hc.r, hc.g, hc.b, A(150.f * inten * inten)), nvgRGBA(hc.r, hc.g, hc.b, 0));
                    nvgBeginPath(vg);
                    nvgCircle(vg, x, y, rad);
                    nvgFillPaint(vg, g);
                    nvgFill(vg);
                    nvgBeginPath(vg);
                    nvgCircle(vg, x, y, 6.f + 34.f * e);
                    nvgStrokeWidth(vg, 2.f * inten + 0.5f);
                    nvgStrokeColor(vg, nvgRGBA(lc.r, lc.g, lc.b, A(190.f * inten)));
                    nvgStroke(vg);
                }
            }

            nvgRestore(vg);
        }

        // Layer 1 is drawn after Rack's room dimming, so the glow shines.
        void drawLayer(const DrawArgs &args, int layer) override
        {
            if (layer == 1)
                drawGlow(args.vg);
            Widget::drawLayer(args, layer);
        }

        void draw(const DrawArgs &args) override
        {
            NVGcontext *vg = args.vg;

            const double now = system::getTime();
            float dt = 1.f / 60.f;
            if (lastTime > 0.0)
                dt = clampT((float)(now - lastTime), 0.001f, 0.05f);
            lastTime = now;

            const bool paused = module && module->paused;
            const bool glowOn = module ? module->glowEnabled : true;

            // room brightness below 60% -> glow, stronger the darker it gets;
            // with the GLOW button on there is always at least a little glow
            const float glowTarget = glowOn ? std::max(smooth01(0.6f, 0.f, settings::rackBrightness), 0.35f) : 0.f;
            glowK += (glowTarget - glowK) * (1.f - std::exp(-4.f * dt));

            if (module)
            {
                const int rs = module->resetSeq.load();
                if (rs != lastResetSeq)
                {
                    lastResetSeq = rs;
                    // RESET: forget all bodies silently, the module restarts with one lifeform
                    for (int s = 0; s < EV_SLOTS; ++s)
                        bodies[s].shown = false;
                    for (int k = 0; k < 8; ++k)
                        bursts[k].on = false;
                }
            }

            senseMouse(dt);

            if (!paused)
                t += dt;
            syncAndStep(dt, paused);

            // bursts age
            if (!paused)
                for (int k = 0; k < 8; ++k)
                    if (bursts[k].on)
                    {
                        bursts[k].age += dt;
                        if (bursts[k].age >= bursts[k].life)
                            bursts[k].on = false;
                    }

            agmm::screen(vg, 0.f, 0.f, EV_DISP_W, EV_DISP_H);

            const float cx = EV_DISP_W * 0.5f;
            const float cy = EV_AREA_H * 0.5f;
            const float gloss = module ? module->glossA.load() : 0.75f;

            drawTank(vg);

            nvgSave(vg);
            nvgScissor(vg, EV_TANK_PAD, EV_TANK_PAD, EV_TANK_W, EV_TANK_H);

            for (int s = 0; s < EV_SLOTS; ++s)
                if (bodies[s].shown)
                    drawShadow(vg, cx, cy, bodies[s]);
            drawFood(vg, cx, cy);
            drawMouse(vg, cx, cy);

            // necks between newborns and their parents (under the bodies)
            for (int s = 0; s < EV_SLOTS; ++s)
            {
                const Body &c = bodies[s];
                if (!c.shown || c.parent < 0 || c.parent >= EV_SLOTS)
                    continue;
                const Body &p = bodies[c.parent];
                if (!p.shown || p.dieK > 0.f)
                    continue;
                drawBridge(vg, cx, cy, c, p);
            }

            // depth order: lower on screen = nearer; newborns on top
            int order[EV_SLOTS];
            int n = 0;
            for (int s = 0; s < EV_SLOTS; ++s)
            {
                if (!bodies[s].shown)
                    continue;
                const float key = bodies[s].offY + ((bodies[s].age < 0.8f && bodies[s].parent >= 0) ? 1000.f : 0.f);
                int k = n++;
                while (k > 0)
                {
                    const Body &o = bodies[order[k - 1]];
                    const float ok = o.offY + ((o.age < 0.8f && o.parent >= 0) ? 1000.f : 0.f);
                    if (ok <= key)
                        break;
                    order[k] = order[k - 1];
                    --k;
                }
                order[k] = s;
            }

            // back-to-front per body: far spikes and droplets, the body, then near spikes and droplets
            for (int i = 0; i < n; ++i)
            {
                const Body &b = bodies[order[i]];
                drawSpikes(vg, cx, cy, gloss, false, b);
                drawDrops(vg, cx, cy, gloss, false, b);
                drawBody(vg, cx, cy, gloss, b);
                drawSpikes(vg, cx, cy, gloss, true, b);
                drawDrops(vg, cx, cy, gloss, true, b);
            }

            drawBurstsFlat(vg, cx, cy);
            nvgRestore(vg);

            // glass lip
            nvgBeginPath(vg);
            nvgRoundedRect(vg, EV_TANK_PAD + 0.5f, EV_TANK_PAD + 0.5f, EV_TANK_W - 1.f, EV_TANK_H - 1.f, 4.f);
            nvgStrokeWidth(vg, 1.f);
            nvgStrokeColor(vg, nvgRGBA(255, 255, 255, 120));
            nvgStroke(vg);

            // divider + readout row
            nvgBeginPath(vg);
            nvgMoveTo(vg, 0.f, EV_AREA_H + 0.5f);
            nvgLineTo(vg, EV_DISP_W, EV_AREA_H + 0.5f);
            nvgStrokeColor(vg, nvgRGBA(255, 255, 255, 24));
            nvgStrokeWidth(vg, 1.f);
            nvgStroke(vg);

            // the readout shows the elder (oldest living) lifeform
            const Body *elder = nullptr;
            int pop = 0;
            for (int s = 0; s < EV_SLOTS; ++s)
            {
                const Body &b = bodies[s];
                if (!b.shown || b.dieK > 0.f)
                    continue;
                ++pop;
                if (!elder || b.age > elder->age)
                    elder = &b;
            }
            const int mood = elder ? elder->mood : (int)Evolved::MOOD_WANDER;
            const float energy = elder ? elder->energy : 0.7f;
            const float trust = module ? module->trustA.load() : 0.6f;

            const float ry = EV_AREA_H + 7.f;
            char buf[64];
            const float fld = module ? module->fieldSmoothed.load() : 0.58f;
            const float env = module ? module->envSmoothed.load() : 0.1f;
            snprintf(buf, sizeof(buf), "FIELD %3.0f%%  NRG %3.0f%%  LIFE x%d", clampT(fld, 0.f, 1.f) * 100.f, clampT(energy, 0.f, 1.f) * 100.f, std::max(1, pop));
            agmm::text(vg, 6.f, ry, buf, 7.f, agmm::accent(), agmm::ALIGN_L, 0.5f);
            snprintf(buf, sizeof(buf), "ENV %4.1fV", clampT(env * 10.f, 0.f, 10.f));
            agmm::text(vg, EV_DISP_W - 6.f, ry, buf, 7.f, agmm::accent(), agmm::ALIGN_R, 0.5f);
            const char *st = paused ? "PAUSED" : ((mood == Evolved::MOOD_CURIOUS && trust < 0.35f) ? "WARY" : EV_MOOD_NAMES[clampT(mood, 0, 5)]);
            agmm::text(vg, EV_DISP_W * 0.5f, ry, st, 7.f, paused ? agmm::warm() : agmm::dim(), agmm::ALIGN_C, 1.f);

            Widget::draw(args);
        }
    };

    // =====================================================================
    //  Panel background
    // =====================================================================
    struct EvPanelBackground : TransparentWidget
    {
        EvPanelBackground() { box.size = Vec(EV_PANEL_W, EV_PANEL_H); }

        void draw(const DrawArgs &args) override
        {
            NVGcontext *vg = args.vg;
            agmm::panelBase(vg, EV_PANEL_W, EV_PANEL_H, "EVOLVED");
            agmm::bezel(vg, EV_DISP_X, EV_DISP_Y, EV_DISP_W, EV_DISP_H);

            // Controls: knob + CV jack stacked in each plate
            agmm::sectionHeader(vg, EV_PANEL_W, EV_SEC1_Y, "CONTROLS", 10.f);
            for (int i = 0; i < 10; ++i)
            {
                const float cx = evCtrlX(i);
                agmm::plate(vg, cx, EV_CTRL_TOP, EV_CTRL_W, EV_CTRL_H, false);
                agmm::text(vg, cx, EV_CTRL_TOP + 9.f, EV_KNOBS[i].name, 7.f, agmm::dim(), agmm::ALIGN_C, 0.5f);
            }

            // I/O + buttons: inputs and buttons plain, outputs tinted
            agmm::sectionHeader(vg, EV_PANEL_W, EV_SEC2_Y, "I / O", 10.f);
            for (int i = 0; i < EV_IO_N; ++i)
            {
                const float cx = evIoX(i);
                agmm::plate(vg, cx, EV_IO_TOP, EV_IO_W, EV_IO_H, i >= 3 && i < 9);
                agmm::text(vg, cx, EV_IO_TOP + 8.f, EV_IO_LABELS[i], 7.f, agmm::dim(), agmm::ALIGN_C, 0.5f);
            }

            Widget::draw(args);
        }
    };

    // Menu entry for one background colour: name, colour swatch, check mark.
    struct EvSwatchItem : MenuItem
    {
        Evolved *mod = nullptr;
        int idx = 0;

        EvSwatchItem(Evolved *m, int i)
        {
            mod = m;
            idx = i;
            text = EV_PALETTE[i].name;
            rightText = CHECKMARK(m->bgIndex == i);
        }

        void step() override
        {
            MenuItem::step();
            box.size.x = std::max(box.size.x, 150.f);
        }

        void onAction(const ActionEvent &e) override
        {
            mod->bgIndex = idx;
        }

        void draw(const DrawArgs &args) override
        {
            MenuItem::draw(args);
            const EvSwatch &c = EV_PALETTE[idx];
            nvgBeginPath(args.vg);
            nvgRoundedRect(args.vg, box.size.x - 56.f, 3.f, 24.f, box.size.y - 6.f, 3.f);
            nvgFillColor(args.vg, nvgRGB(c.r, c.g, c.b));
            nvgFill(args.vg);
            nvgStrokeWidth(args.vg, 1.f);
            nvgStrokeColor(args.vg, nvgRGBA(0, 0, 0, 110));
            nvgStroke(args.vg);
        }
    };

} // namespace

// =====================================================================
//  Module widget
// =====================================================================
struct EvolvedWidget : ModuleWidget
{
    explicit EvolvedWidget(Evolved *module)
    {
        setModule(module);
        box.size = Vec(EV_PANEL_W, EV_PANEL_H);

        addChild(new EvPanelBackground());
        addChild(new EvolvedDisplay(module));

        addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, box.size.y - RACK_GRID_WIDTH)));
        addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, box.size.y - RACK_GRID_WIDTH)));

        // ten knobs, each with its CV jack underneath
        for (int i = 0; i < 10; ++i)
        {
            const float cx = evCtrlX(i);
            addParam(createParamCentered<RoundSmallBlackKnob>(Vec(cx, EV_CTRL_TOP + 30.f), module, EV_KNOBS[i].param));
            addInput(createInputCentered<DarkPJ301MPort>(Vec(cx, EV_CTRL_TOP + 55.f), module, EV_KNOBS[i].cv));
        }
        agmm::addKnobArcs(this, 2.f);

        // I/O band: 3 inputs (L, R, pulse), 6 outputs, 5 buttons
        const float jy = EV_IO_TOP + 24.f;
        addInput(createInputCentered<DarkPJ301MPort>(Vec(evIoX(0), jy), module, Evolved::AUDIO_INPUT));
        addInput(createInputCentered<DarkPJ301MPort>(Vec(evIoX(1), jy), module, Evolved::AUDIO_R_INPUT));
        addInput(createInputCentered<DarkPJ301MPort>(Vec(evIoX(2), jy), module, Evolved::PULSE_INPUT));
        addOutput(createOutputCentered<DarkPJ301MPort>(Vec(evIoX(3), jy), module, Evolved::ENV_OUTPUT));
        addOutput(createOutputCentered<DarkPJ301MPort>(Vec(evIoX(4), jy), module, Evolved::FIELD_OUTPUT));
        addOutput(createOutputCentered<DarkPJ301MPort>(Vec(evIoX(5), jy), module, Evolved::X_OUTPUT));
        addOutput(createOutputCentered<DarkPJ301MPort>(Vec(evIoX(6), jy), module, Evolved::Y_OUTPUT));
        addOutput(createOutputCentered<DarkPJ301MPort>(Vec(evIoX(7), jy), module, Evolved::ENERGY_OUTPUT));
        addOutput(createOutputCentered<DarkPJ301MPort>(Vec(evIoX(8), jy), module, Evolved::EAT_OUTPUT));

        addParam(createParamCentered<TL1105>(Vec(evIoX(9), jy), module, Evolved::PAUSE_PARAM));
        addParam(createParamCentered<TL1105>(Vec(evIoX(10), jy), module, Evolved::RESET_PARAM));
        addParam(createParamCentered<TL1105>(Vec(evIoX(11), jy), module, Evolved::AUDIO_PARAM));
        addParam(createParamCentered<TL1105>(Vec(evIoX(12), jy), module, Evolved::MOUSE_PARAM));
        addParam(createParamCentered<TL1105>(Vec(evIoX(13), jy), module, Evolved::GLOW_PARAM));
        addChild(createLightCentered<SmallLight<agmm::VioletLight>>(Vec(evIoX(9) + 11.5f, jy), module, Evolved::PAUSE_LIGHT));
        addChild(createLightCentered<SmallLight<agmm::CyanLight>>(Vec(evIoX(11) + 11.5f, jy), module, Evolved::AUDIO_LIGHT));
        addChild(createLightCentered<SmallLight<agmm::CyanLight>>(Vec(evIoX(12) + 11.5f, jy), module, Evolved::MOUSE_LIGHT));
        addChild(createLightCentered<SmallLight<agmm::VioletLight>>(Vec(evIoX(13) + 11.5f, jy), module, Evolved::GLOW_LIGHT));
    }

    void appendContextMenu(Menu *menu) override
    {
        agmm::addYouTubeLink(menu); // adds "Visit my youtube channel!"
        agmm::addGitLink(menu);     // adds "Visit my git repo!"

        Evolved *m = dynamic_cast<Evolved *>(module);
        if (!m)
            return;

        menu->addChild(new MenuSeparator);

        // 16-colour palette for the tank background
        menu->addChild(createSubmenuItem("Background color", EV_PALETTE[clampT(m->bgIndex, 0, 15)].name, [=](Menu *sub)
                                         {
            for (int i = 0; i < 16; ++i)
                sub->addChild(new EvSwatchItem(m, i)); }));

        menu->addChild(createMenuItem("Give birth now", "", [=]()
                                      { m->pendingBirth = true; }));
    }
};

// =====================================================================
//  Model
// =====================================================================
Model *modelEvolved = createModel<Evolved, EvolvedWidget>("Evolved");