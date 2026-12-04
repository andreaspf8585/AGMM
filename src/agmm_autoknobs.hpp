#pragma once
// ============================================================================
// agmm_autoknobs.hpp - finds every knob on a module and turns it with its value
// ============================================================================
//
// Header only. Needs agmm_modknob.hpp in the same folder.
//
// USE: one line at the END of your ModuleWidget constructor:
//
//          agmm::autoKnobs(this);
//
// No special knob types and no changes to process() are needed. All knobs based
// on SvgKnob (RoundBlackKnob, Trimpot, your own SVG knobs...) are found
// automatically. The CV never overwrites a parameter: only the drawing turns.
//
// WHERE A KNOB GETS ITS POSITION (first match wins)
// -------------------------------------------------
//   1. A link you declare:
//
//        agmm::autoKnobs(this)
//            .link(MyModule::CUTOFF_PARAM, MyModule::CUTOFF_INPUT)
//            .link(MyModule::RES_PARAM, MyModule::RES_INPUT, MyModule::RES_ATT_PARAM)
//            .link(MyModule::ATTACK_PARAM, MyModule::ATTACK_INPUT, -1, 5.f, 1.f);
//
//        link(param, input, attenuverter = -1, fullVolts = 5, amount = 0)
//          amount = 0 : fullVolts moves the whole knob range; CV is clipped
//                       at +/- fullVolts
//          amount > 0 : fullVolts adds `amount` (in parameter units), linearly.
//                       The example above is "5 V adds 1 second".
//
//   2. A module based on agmm::ModModule: whatever it reports with
//      modParam() / setMod().
//
//   3. Otherwise, matching by NAME (not used for ModModule):
//        parameter     "Cutoff"
//        input         "Cutoff CV"   (extra text may follow: "Cutoff CV (poly)")
//        attenuverter  "Cutoff attenuverter", "Cutoff attenuator",
//                      "Cutoff CV", "Cutoff CV amount" or "Cutoff CV depth"
//      Upper/lower case is ignored. The movement ASSUMES 5 V = whole range,
//      times the attenuverter. If your DSP scales differently, use link().
//      Switch name matching off with  agmm::autoKnobs(this).noGuess();
//
//   4. Otherwise the knob shows its parameter value (normal Rack behaviour).
//
// NOTES
//   - Call it after all knobs have been added.
//   - To make your own arcs or readouts follow, keep the returned reference
//     and ask it: driver.shownValue(paramId).
//   - Links and name matching read channel 1 of a polyphonic cable.
//   - Sliders and switches are left alone.
// ============================================================================

#include <rack.hpp>
#include <cctype>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include "agmm_modknob.hpp"

namespace agmm
{

    struct AutoKnobs : rack::widget::Widget
    {
        struct Link
        {
            int inputId;
            int attenId;
            float fullVolts;
            float amount;
        };

        rack::app::ModuleWidget *owner = nullptr;
        std::map<int, Link> links;   // declared with link()
        std::map<int, Link> guesses; // found by name
        std::set<rack::app::SvgKnob *> turned;
        bool guessByName = true;
        bool guessDone = false;

        AutoKnobs &link(int paramId, int inputId, int attenId = -1, float fullVolts = 5.f, float amount = 0.f)
        {
            Link l = {inputId, attenId, fullVolts, amount};
            links[paramId] = l;
            return *this;
        }

        AutoKnobs &noGuess()
        {
            guessByName = false;
            return *this;
        }

        // The position a knob is drawn at. For custom arcs and readouts.
        float shownValue(int paramId)
        {
            rack::engine::Module *module = owner ? owner->module : nullptr;
            if (!module)
                return 0.f;
            rack::engine::ParamQuantity *pq = module->paramQuantities[paramId];
            const float minV = pq->getMinValue();
            const float maxV = pq->getMaxValue();
            return rack::math::clamp(drivenValue(module, paramId, minV, maxV), minV, maxV);
        }

        void step() override
        {
            rack::widget::Widget::step();

            // No module in the browser preview
            rack::engine::Module *module = owner ? owner->module : nullptr;
            if (!module)
                return;

            if (!guessDone)
            {
                guessDone = true;
                if (guessByName && !dynamic_cast<ModModule *>(module))
                    findByName(module);
            }
            visit(owner, module);
        }

    private:
        static std::string lower(std::string s)
        {
            for (char &c : s)
                c = (char)std::tolower((unsigned char)c);
            return s;
        }

        // Pairs parameters with CV inputs (and attenuverters) by their names.
        void findByName(rack::engine::Module *module)
        {
            const int numParams = (int)module->paramQuantities.size();
            const int numInputs = (int)module->inputInfos.size();

            for (int p = 0; p < numParams; ++p)
            {
                if (!module->paramQuantities[p] || module->paramQuantities[p]->name.empty())
                    continue;
                const std::string base = lower(module->paramQuantities[p]->name);
                const std::string wanted = base + " cv";

                int input = -1;
                for (int i = 0; i < numInputs && input < 0; ++i)
                {
                    if (!module->inputInfos[i])
                        continue;
                    const std::string n = lower(module->inputInfos[i]->name);
                    if (n.compare(0, wanted.size(), wanted) == 0 &&
                        (n.size() == wanted.size() || !std::isalnum((unsigned char)n[wanted.size()])))
                        input = i;
                }
                if (input < 0)
                    continue;

                int atten = -1;
                for (int a = 0; a < numParams && atten < 0; ++a)
                {
                    if (a == p || !module->paramQuantities[a])
                        continue;
                    const std::string n = lower(module->paramQuantities[a]->name);
                    if (n == base + " attenuverter" || n == base + " attenuator" || n == wanted ||
                        n == wanted + " amount" || n == wanted + " depth")
                        atten = a;
                }
                Link l = {input, atten, 5.f, 0.f};
                guesses[p] = l;
            }
        }

        // Parameter value including CV (not yet clamped).
        float drivenValue(rack::engine::Module *module, int paramId, float minV, float maxV)
        {
            const float setting = module->params[paramId].getValue();

            const Link *l = nullptr;
            std::map<int, Link>::const_iterator it = links.find(paramId);
            if (it != links.end())
                l = &it->second;
            else if (ModModule *m = dynamic_cast<ModModule *>(module))
                return m->shownValue(paramId);
            else if ((it = guesses.find(paramId)) != guesses.end())
                l = &it->second;

            if (!l || module->isBypassed() || !module->inputs[l->inputId].isConnected())
                return setting;

            float cv = module->inputs[l->inputId].getVoltage() / l->fullVolts;
            float amount = l->amount;
            if (!(amount > 0.f))
            {
                cv = rack::math::clamp(cv, -1.f, 1.f);
                amount = maxV - minV;
            }
            const float depth = (l->attenId >= 0) ? module->params[l->attenId].getValue() : 1.f;
            return setting + cv * depth * amount;
        }

        // Looks through the widget tree for knobs of this module.
        void visit(rack::widget::Widget *w, rack::engine::Module *module)
        {
            for (rack::widget::Widget *child : w->children)
            {
                rack::app::SvgKnob *knob = dynamic_cast<rack::app::SvgKnob *>(child);
                if (!knob)
                {
                    visit(child, module);
                    continue;
                }
                if (knob->module != module || knob->paramId < 0)
                    continue;
                rack::engine::ParamQuantity *pq = module->paramQuantities[knob->paramId];
                if (!pq)
                    continue;
                const float minV = pq->getMinValue();
                const float maxV = pq->getMaxValue();
                if (!(maxV > minV) || !std::isfinite(maxV - minV))
                    continue;

                const float setting = module->params[knob->paramId].getValue();
                const float value = drivenValue(module, knob->paramId, minV, maxV);

                // Leave unmodulated knobs entirely to Rack
                const bool modulated = value != setting;
                if (!modulated && !turned.count(knob))
                    continue;

                turn(knob, rack::math::clamp(value, minV, maxV), minV, maxV);

                if (modulated)
                    turned.insert(knob);
                else
                    turned.erase(knob); // restored to its setting
            }
        }

        static void turn(rack::app::SvgKnob *knob, float value, float minV, float maxV)
        {
            const float angle = rack::math::rescale(value, minV, maxV, knob->minAngle, knob->maxAngle);
            const rack::math::Vec center = knob->sw->box.getCenter();

            float before[6];
            for (int i = 0; i < 6; ++i)
                before[i] = knob->tw->transform[i];

            knob->tw->identity();
            knob->tw->translate(center);
            knob->tw->rotate(angle);
            knob->tw->translate(center.neg());

            // Redraw only if the rotation really changed
            for (int i = 0; i < 6; ++i)
            {
                if (std::fabs(before[i] - knob->tw->transform[i]) > 0.001f)
                {
                    knob->fb->setDirty();
                    break;
                }
            }
        }
    };

    // Adds the knob driver to a module widget. Call at the end of its constructor.
    inline AutoKnobs &autoKnobs(rack::app::ModuleWidget *moduleWidget)
    {
        AutoKnobs *driver = new AutoKnobs;
        driver->owner = moduleWidget;
        moduleWidget->addChild(driver);
        return *driver;
    }

} // namespace agmm