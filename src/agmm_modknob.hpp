#pragma once
// ============================================================================
// agmm_modknob.hpp - knobs that turn when CV changes their parameter value
// ============================================================================
//
// Header only. Include it from as many module files as you like.
//
// The CV never overwrites the parameter. The knob is only DRAWN at the
// modulated position, so the user's setting, undo and patch saving are safe.
//
// HOW TO USE (4 steps)
// --------------------
//   1. #include "agmm_modknob.hpp"
//
//   2. Derive your module from agmm::ModModule instead of Module:
//
//          struct MyModule : agmm::ModModule
//          {
//              MyModule()
//              {
//                  config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN, LIGHTS_LEN);
//                  configParam(CUTOFF_PARAM, 0.f, 1.f, 0.5f, "Cutoff");
//                  configParam(CUTOFF_ATT_PARAM, -1.f, 1.f, 0.f, "Cutoff CV");
//                  configInput(CUTOFF_INPUT, "Cutoff CV");
//              }
//
//   3. In process(), read each modulated parameter with modParam():
//
//              void process(const ProcessArgs &args) override
//              {
//                  float cutoff = modParam(CUTOFF_PARAM, CUTOFF_INPUT, CUTOFF_ATT_PARAM);
//                  // ... use cutoff in your DSP
//              }
//          };
//
//   4. In the ModuleWidget, wrap the knob type in agmm::ModKnob<>:
//
//          addParam(createParamCentered<agmm::ModKnob<RoundBlackKnob>>(
//              pos, module, MyModule::CUTOFF_PARAM));
//
// CV SCALING (modParam)
// ---------------------
//   value = knob + clamp(volts / fullVolts, -1, 1) * attenuverter * (max - min)
//
//   fullVolts defaults to 5. Use 10.f for 0..10 V signals. Without an
//   attenuverter pass -1: the CV then has a depth of 100 %.
//
//          modParam(MIX_PARAM, MIX_INPUT);                    // no attenuverter
//          modParam(MIX_PARAM, MIX_INPUT, MIX_ATT_PARAM, 10.f); // 10 V = full
//
// CUSTOM MODULATION
// -----------------
//   If you calculate the value yourself (exponential CV, summed inputs,
//   sequencer, internal LFO...), report it and the knob follows:
//
//          setMod(PITCH_PARAM, myValue); // show this value
//          clearMod(PITCH_PARAM);        // back to the knob setting
//
// NOTES
// -----
//   - ModKnob works with every knob based on SvgKnob (RoundBlackKnob,
//     RoundSmallBlackKnob, Trimpot, your own SVG knobs). Not with sliders.
//   - modParam reads channel 1 of a polyphonic cable.
//   - If your module overrides processBypass(), call
//     agmm::ModModule::processBypass(args) inside it.
//   - To draw your own arcs or readouts, use shownValue(paramId).
// ============================================================================

#include <rack.hpp>
#include <atomic>
#include <cmath>
#include <memory>

namespace agmm
{

    // ------------------------------------------------------------------------
    // Module base class: remembers the modulated value of every parameter
    // ------------------------------------------------------------------------
    struct ModModule : rack::engine::Module
    {
        // Same as Module::config(), and also allocates the modulation slots.
        void config(int numParams, int numInputs, int numOutputs, int numLights = 0)
        {
            rack::engine::Module::config(numParams, numInputs, numOutputs, numLights);
            modCount = numParams;
            modSlots.reset(new ModSlot[numParams]);
        }

        // Returns knob + CV (clamped to the parameter range) and makes the knob
        // show it. With no cable patched it returns the knob setting.
        // Call from process().
        float modParam(int paramId, int inputId, int attenId = -1, float fullVolts = 5.f)
        {
            float value = params[paramId].getValue();

            if (!inputs[inputId].isConnected())
            {
                clearMod(paramId);
                return value;
            }

            rack::engine::ParamQuantity *pq = paramQuantities[paramId];
            const float minV = pq->getMinValue();
            const float maxV = pq->getMaxValue();
            const float cv = rack::math::clamp(inputs[inputId].getVoltage() / fullVolts, -1.f, 1.f);
            const float depth = (attenId >= 0) ? params[attenId].getValue() : 1.f;

            value = rack::math::clamp(value + cv * depth * (maxV - minV), minV, maxV);
            setMod(paramId, value);
            return value;
        }

        // Makes the knob of `paramId` show `value`.
        void setMod(int paramId, float value)
        {
            if (paramId < 0 || paramId >= modCount)
                return;
            modSlots[paramId].value.store(value, std::memory_order_relaxed);
            modSlots[paramId].active.store(true, std::memory_order_release);
        }

        // Makes the knob of `paramId` show its own setting again.
        void clearMod(int paramId)
        {
            if (paramId < 0 || paramId >= modCount)
                return;
            modSlots[paramId].active.store(false, std::memory_order_release);
        }

        void clearAllMod()
        {
            for (int i = 0; i < modCount; ++i)
                clearMod(i);
        }

        // The value the UI should draw: modulated if active, else the setting.
        float shownValue(int paramId)
        {
            if (paramId >= 0 && paramId < modCount && modSlots[paramId].active.load(std::memory_order_acquire))
                return modSlots[paramId].value.load(std::memory_order_relaxed);
            return params[paramId].getValue();
        }

        // While bypassed no CV is applied, so all knobs return to their settings.
        void processBypass(const ProcessArgs &args) override
        {
            rack::engine::Module::processBypass(args);
            clearAllMod();
        }

    private:
        // Written by the audio thread, read by the UI thread
        struct ModSlot
        {
            std::atomic<float> value{0.f};
            std::atomic<bool> active{false};
        };
        std::unique_ptr<ModSlot[]> modSlots;
        int modCount = 0;
    };

    // ------------------------------------------------------------------------
    // Knob wrapper: rotates TKnob to the module's shown value
    // ------------------------------------------------------------------------
    template <typename TKnob>
    struct ModKnob : TKnob
    {
        float drawnAngle = 0.f;
        bool angleValid = false;

        // TKnob rotates to the knob setting here; apply ours again in step().
        void onChange(const typename TKnob::ChangeEvent &e) override
        {
            TKnob::onChange(e);
            angleValid = false;
        }

        void step() override
        {
            TKnob::step();

            // No module in the browser preview; other module types are ignored
            ModModule *m = dynamic_cast<ModModule *>(this->module);
            if (!m)
                return;
            rack::engine::ParamQuantity *pq = this->getParamQuantity();
            if (!pq)
                return;
            const float minV = pq->getMinValue();
            const float maxV = pq->getMaxValue();
            if (!(maxV > minV))
                return;

            const float value = rack::math::clamp(m->shownValue(this->paramId), minV, maxV);
            const float angle = rack::math::rescale(value, minV, maxV, this->minAngle, this->maxAngle);

            // Redraw only on a visible change
            if (angleValid && std::fabs(angle - drawnAngle) < 0.002f)
                return;
            drawnAngle = angle;
            angleValid = true;

            const rack::math::Vec center = this->sw->box.getCenter();
            this->tw->identity();
            this->tw->translate(center);
            this->tw->rotate(angle);
            this->tw->translate(center.neg());
            this->fb->setDirty();
        }
    };

} // namespace agmm