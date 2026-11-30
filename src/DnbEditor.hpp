// DnbEditor.hpp - the style editor window of the AGMM DNB module.
//
// The window is an overlay on the Rack scene. It edits the groove bar and the
// fill bar of a style on a grid of every voice. Changes play at once, are saved
// with the patch and go through Rack's undo history.
//
// The module talks to the editor through dnbedit::Host. The rest of the plugin
// uses only Host, open(), EditButton, EditedBadge, appendStyleMenu(),
// applyEdit() and revertAll().
#pragma once
#include <osdialog.h>
#include <cstdlib>
#include <functional>
#include <memory>
#include "plugin.hpp"
#include "DnbEngine.hpp"
#include "DnbPatternJson.hpp"

namespace dnbedit
{

    // What the editor needs from the module. All methods are for the UI thread.
    struct Host
    {
        virtual ~Host() {}
        virtual dnb::StyleBank &styleBank() = 0;
        virtual const dnb::Engine &engineState() const = 0;
        virtual int playingStyle() = 0;
        virtual bool running() = 0;
        virtual void chooseStyle(int index) = 0; // selects it on the module
        virtual void useTempo(int bpm) = 0;
        virtual bool voiceOn(int lane) = 0;
        virtual void toggleVoice(int lane) = 0;
        virtual void audition(int lane) = 0;
        virtual void holdBar(int style, int bar) = 0; // bar -1 releases
    };

    inline Host *hostOf(engine::Module *module) { return dynamic_cast<Host *>(module); }

    // -------------------------------------------------------------------------
    // Undo history
    // -------------------------------------------------------------------------

    struct StyleEditAction : history::ModuleAction
    {
        int style = 0;
        dnb::Pattern before, after;
        uint64_t mergeKey = 0; // edits sharing a key form one undo step

        void apply(const dnb::Pattern &p)
        {
            if (Host *host = hostOf(APP->engine->getModule(moduleId)))
                host->styleBank().set(style, p);
        }
        void undo() override { apply(before); }
        void redo() override { apply(after); }
    };

    inline uint64_t newMergeKey()
    {
        static uint64_t key = 0;
        return ++key;
    }

    // Returns the action for a change, or NULL when nothing changes. Applies it.
    inline StyleEditAction *makeEdit(engine::Module *module, int style, const dnb::Pattern &after,
                                     const std::string &name)
    {
        Host *host = hostOf(module);
        if (!host)
            return NULL;
        const dnb::Pattern before = host->styleBank().get(style);
        if (after == before)
            return NULL;
        host->styleBank().set(style, after);
        StyleEditAction *action = new StyleEditAction;
        action->name = name;
        action->moduleId = module->id;
        action->style = style;
        action->before = before;
        action->after = after;
        return action;
    }

    // Changes a style and records it for undo.
    inline void applyEdit(engine::Module *module, int style, const dnb::Pattern &after,
                          const std::string &name, uint64_t mergeKey = 0)
    {
        StyleEditAction *action = makeEdit(module, style, after, name);
        if (!action)
            return;
        action->mergeKey = mergeKey;
        history::State *h = APP->history;
        const bool atTop = h->actionIndex > 0 && h->actionIndex == (int)h->actions.size() &&
                           h->actionIndex != h->savedIndex;
        if (mergeKey && atTop)
        {
            StyleEditAction *top = dynamic_cast<StyleEditAction *>(h->actions[h->actionIndex - 1]);
            if (top && top->mergeKey == mergeKey && top->moduleId == action->moduleId && top->style == style)
            {
                top->after = after;
                delete action;
                return;
            }
        }
        h->push(action);
    }

    // Returns every edited style to the factory version, as one undo step.
    inline void revertAll(engine::Module *module)
    {
        Host *host = hostOf(module);
        if (!host)
            return;
        const dnb::StyleBank::Map edits = host->styleBank().edits();
        if (edits.empty())
            return;
        history::ComplexAction *all = new history::ComplexAction;
        all->name = "revert all DNB styles";
        for (dnb::StyleBank::Map::const_iterator it = edits.begin(); it != edits.end(); ++it)
            if (StyleEditAction *a = makeEdit(module, it->first, dnb::factoryPattern(it->first), all->name))
                all->push(a);
        APP->history->push(all);
    }

    // -------------------------------------------------------------------------
    // Menus
    // -------------------------------------------------------------------------

    // Style list grouped by family. Edited styles are marked. Everything the menu
    // needs is copied, so it stays valid however long it is open.
    inline void appendStyleMenu(ui::Menu *menu, const dnb::StyleBank &bank, int selected,
                                std::function<void(int)> choose)
    {
        const dnb::StyleBank::Map edits = bank.edits();
        for (int family = 0; family < dnb::FAMILIES; family++)
        {
            const bool here = dnb::style(selected).family == family;
            menu->addChild(createSubmenuItem(dnb::familyName(family), here ? CHECKMARK_STRING : "", [=](ui::Menu *sub) {
                for (int i = 0; i < dnb::styleCount(); i++)
                {
                    if (dnb::style(i).family != family)
                        continue;
                    const dnb::StyleBank::Map::const_iterator it = edits.find(i);
                    const bool edited = it != edits.end();
                    const int bpm = edited ? it->second.bpm : dnb::style(i).bpm;
                    sub->addChild(createCheckMenuItem(
                        string::f("%02d  ", i + 1) + dnb::styleName(i),
                        string::f(edited ? "edited, %d BPM" : "%d BPM", bpm),
                        [=]() { return selected == i; },
                        [=]() { choose(i); }));
                }
            }));
        }
    }

    // -------------------------------------------------------------------------
    // Drawing helpers
    // -------------------------------------------------------------------------

    namespace ink
    {
        inline NVGcolor back() { return nvgRGB(0x12, 0x14, 0x1a); }
        inline NVGcolor frame() { return nvgRGB(0x2c, 0x31, 0x3d); }
        inline NVGcolor cell() { return nvgRGB(0x1c, 0x20, 0x29); }
        inline NVGcolor cellBeat() { return nvgRGB(0x24, 0x29, 0x35); }
        inline NVGcolor text() { return nvgRGB(0xe6, 0xea, 0xf2); }
        inline NVGcolor dim() { return nvgRGB(0x74, 0x7d, 0x91); }
        inline NVGcolor faint() { return nvgRGB(0x4a, 0x51, 0x62); }
        inline NVGcolor cyan() { return nvgRGB(0x2f, 0xd8, 0xe0); }
        inline NVGcolor violet() { return nvgRGB(0xa5, 0x82, 0xff); }
        inline NVGcolor amber() { return nvgRGB(0xff, 0xb3, 0x47); }

        // breaks, drum kit, percussion
        inline NVGcolor lane(int l) { return l < 3 ? violet() : (l < 8 ? cyan() : amber()); }

        inline NVGcolor fade(NVGcolor c, float alpha)
        {
            c.a = alpha;
            return c;
        }

        inline void box(NVGcontext *vg, float x, float y, float w, float h, NVGcolor fill, float radius = 3.f)
        {
            nvgBeginPath(vg);
            nvgRoundedRect(vg, x, y, w, h, radius);
            nvgFillColor(vg, fill);
            nvgFill(vg);
        }

        inline void outline(NVGcontext *vg, float x, float y, float w, float h, NVGcolor stroke, float radius = 3.f)
        {
            nvgBeginPath(vg);
            nvgRoundedRect(vg, x + 0.5f, y + 0.5f, w - 1.f, h - 1.f, radius);
            nvgStrokeColor(vg, stroke);
            nvgStrokeWidth(vg, 1.f);
            nvgStroke(vg);
        }

        inline void label(NVGcontext *vg, float x, float y, const std::string &s, float size, NVGcolor color,
                          int align = NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE)
        {
            std::shared_ptr<window::Font> font = APP->window->loadFont(asset::system("res/fonts/DejaVuSans.ttf"));
            if (!font || font->handle < 0)
                return;
            nvgFontFaceId(vg, font->handle);
            nvgFontSize(vg, size);
            nvgTextLetterSpacing(vg, 0.f);
            nvgFillColor(vg, color);
            nvgTextAlign(vg, align);
            nvgText(vg, x, y, s.c_str(), NULL);
        }

        inline void centered(NVGcontext *vg, float x, float y, const std::string &s, float size, NVGcolor color)
        {
            label(vg, x, y, s, size, color, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        }
    } // namespace ink

    // -------------------------------------------------------------------------
    // Layout, in window coordinates
    // -------------------------------------------------------------------------

    constexpr float WIN_W = 960.f, WIN_H = 560.f;
    constexpr float MARGIN = 16.f;
    constexpr float HEADER_Y = 12.f, BAR_Y = 52.f, CONTROL_H = 26.f;
    constexpr float STEPNO_Y = 94.f;
    constexpr float GRID_Y = 106.f, ROW_H = 25.f;
    constexpr float VOICE_W = 150.f;
    constexpr float GRID_X = MARGIN + VOICE_W + 6.f;
    constexpr float CELL_W = 38.f, BEAT_GAP = 4.f;
    constexpr float GRID_W = dnb::STEPS * CELL_W + 3.f * BEAT_GAP;
    constexpr float TOOLS_X = GRID_X + GRID_W + 10.f;
    constexpr float TOOLS_W = WIN_W - MARGIN - TOOLS_X;
    constexpr float LEVEL_W = 64.f;
    constexpr float FOOT_Y = GRID_Y + dnb::LANES * ROW_H + 11.f;
    constexpr float HINT_Y = WIN_H - 13.f;

    inline float stepX(int s) { return s * CELL_W + (s / 4) * BEAT_GAP; } // inside the grid

    inline int stepAt(float x)
    {
        for (int s = 0; s < dnb::STEPS; s++)
            if (x >= stepX(s) && x < stepX(s) + CELL_W)
                return s;
        return -1;
    }

    inline int rowAt(float y)
    {
        const int l = (int)std::floor(y / ROW_H);
        return (y >= 0.f && l < dnb::LANES) ? l : -1;
    }

    // -------------------------------------------------------------------------
    // State shared by the widgets of one editor window
    // -------------------------------------------------------------------------

    struct Session
    {
        WeakPtr<app::ModuleWidget> owner; // empties itself when the module is removed
        widget::Widget *overlay = NULL;
        int style = 0;
        int bar = 0; // bar shown: 0 groove, 1 fill
        int brush = 7;
        bool hold = false;
        std::string hint, status;
        double statusUntil = 0.0;

        engine::Module *module() const
        {
            app::ModuleWidget *mw = owner.get();
            return mw ? mw->module : NULL;
        }
        Host *host() const { return hostOf(module()); }

        dnb::Pattern pattern() const
        {
            Host *h = host();
            return h ? h->styleBank().get(style) : dnb::factoryPattern(style);
        }

        void edit(const dnb::Pattern &p, const std::string &name, uint64_t mergeKey = 0)
        {
            applyEdit(module(), style, p, name, mergeKey);
        }

        // Applies a change to a copy of the pattern and records it.
        void change(const std::string &name, std::function<void(dnb::Pattern &)> f, uint64_t mergeKey = 0)
        {
            dnb::Pattern p = pattern();
            f(p);
            edit(p, name, mergeKey);
        }

        void say(const std::string &message)
        {
            status = message;
            statusUntil = system::getTime() + 5.0;
        }

        void updateHold()
        {
            if (Host *h = host())
                h->holdBar(style, hold ? bar : -1);
        }

        void showBar(int b)
        {
            bar = b;
            updateHold();
        }

        // Selects the style on the module and edits it.
        void showStyle(int index)
        {
            const int n = dnb::styleCount();
            style = ((index % n) + n) % n;
            if (Host *h = host())
                h->chooseStyle(style);
            updateHold();
        }

        void close()
        {
            if (overlay)
                overlay->requestDelete();
        }

        void importFile(const std::string &path)
        {
            if (!module())
                return;
            json_error_t error;
            json_t *root = json_load_file(path.c_str(), 0, &error);
            dnb::Pattern p;
            const bool ok = root && dnb::patternFromJson(root, p);
            json_decref(root);
            if (!ok)
            {
                say("Import failed: " + system::getFilename(path) + " is not a DNB style file");
                return;
            }
            edit(p, "import DNB style");
            say("Imported " + system::getFilename(path) + " into style " + string::f("%02d", style + 1));
        }

        void importDialog()
        {
            osdialog_filters *filters = osdialog_filters_parse("DNB style (.dnbstyle):dnbstyle,json");
            const std::string dir = asset::user("");
            char *chosen = osdialog_file(OSDIALOG_OPEN, dir.c_str(), NULL, filters);
            osdialog_filters_free(filters);
            if (!chosen)
                return;
            const std::string path = chosen;
            std::free(chosen);
            importFile(path);
        }

        void exportDialog()
        {
            std::string name = dnb::styleName(style);
            for (char &ch : name)
                if (std::strchr("\\/:*?\"<>|'", ch))
                    ch = '-';
            name += ".dnbstyle";
            osdialog_filters *filters = osdialog_filters_parse("DNB style (.dnbstyle):dnbstyle");
            const std::string dir = asset::user("");
            char *chosen = osdialog_file(OSDIALOG_SAVE, dir.c_str(), name.c_str(), filters);
            osdialog_filters_free(filters);
            if (!chosen)
                return;
            std::string path = chosen;
            std::free(chosen);
            if (system::getExtension(path).empty())
                path += ".dnbstyle";
            json_t *root = dnb::patternToJson(pattern(), style);
            const bool ok = json_dump_file(root, path.c_str(), JSON_INDENT(2) | JSON_REAL_PRECISION(9)) == 0;
            json_decref(root);
            say((ok ? "Exported " : "Export failed: could not write ") + system::getFilename(path));
        }
    };

    // -------------------------------------------------------------------------
    // Widgets
    // -------------------------------------------------------------------------

    struct Button : widget::OpaqueWidget
    {
        Session *session = NULL;
        std::function<std::string()> text;
        std::function<void()> action;
        std::function<bool()> lit, enabled, visible;
        std::string hint;
        bool hovered = false;

        void step() override
        {
            // keeps its place, but is neither drawn nor clickable while not wanted
            if (visible)
                setVisible(visible());
            OpaqueWidget::step();
        }

        void draw(const DrawArgs &args) override
        {
            const bool on = !enabled || enabled();
            const bool active = lit && lit();
            ink::box(args.vg, 0.f, 0.f, box.size.x, box.size.y,
                     active ? ink::fade(ink::cyan(), 0.25f) : (hovered && on ? ink::cellBeat() : ink::cell()));
            ink::outline(args.vg, 0.f, 0.f, box.size.x, box.size.y,
                         active || (hovered && on) ? ink::cyan() : ink::frame());
            ink::centered(args.vg, box.size.x * 0.5f, box.size.y * 0.5f + 0.5f, text(), 11.f,
                          on ? ink::text() : ink::faint());
        }

        void onButton(const ButtonEvent &e) override
        {
            if (e.button != GLFW_MOUSE_BUTTON_LEFT || e.action != GLFW_PRESS)
                return;
            e.consume(this);
            if ((!enabled || enabled()) && action)
                action();
        }

        void onHover(const HoverEvent &e) override { e.consume(this); }
        void onEnter(const EnterEvent &e) override
        {
            hovered = true;
            session->hint = hint;
        }
        void onLeave(const LeaveEvent &e) override
        {
            hovered = false;
            session->hint.clear();
        }
    };

    // Nine boxes that set the velocity of new hits.
    struct BrushPicker : widget::OpaqueWidget
    {
        Session *session = NULL;

        void draw(const DrawArgs &args) override
        {
            const float w = box.size.x / dnb::VEL_MAX;
            for (int v = 1; v <= dnb::VEL_MAX; v++)
            {
                const float x = (v - 1) * w;
                const bool selected = v == session->brush;
                ink::box(args.vg, x + 1.f, 0.f, w - 2.f, box.size.y,
                         selected ? ink::cyan() : ink::fade(ink::cyan(), 0.04f + 0.03f * v));
                ink::centered(args.vg, x + w * 0.5f, box.size.y * 0.5f + 0.5f, string::f("%d", v), 11.f,
                              selected ? ink::back() : ink::text());
            }
        }

        void onButton(const ButtonEvent &e) override
        {
            if (e.button != GLFW_MOUSE_BUTTON_LEFT || e.action != GLFW_PRESS)
                return;
            const int v = 1 + (int)(e.pos.x / (box.size.x / dnb::VEL_MAX));
            session->brush = clamp(v, 1, dnb::VEL_MAX);
            e.consume(this);
        }

        void onHover(const HoverEvent &e) override { e.consume(this); }
        void onEnter(const EnterEvent &e) override { session->hint = "Velocity of new hits (keys 1-9)"; }
        void onLeave(const LeaveEvent &e) override { session->hint.clear(); }
    };

    // Tempo or chop amount: shows the value and follows the scroll wheel.
    struct ValueBox : widget::OpaqueWidget
    {
        Session *session = NULL;
        std::function<std::string()> text;
        std::function<void(int)> nudge;
        std::string hint;
        float travel = 0.f;

        void draw(const DrawArgs &args) override
        {
            ink::box(args.vg, 0.f, 0.f, box.size.x, box.size.y, ink::back());
            ink::outline(args.vg, 0.f, 0.f, box.size.x, box.size.y, ink::frame());
            ink::centered(args.vg, box.size.x * 0.5f, box.size.y * 0.5f + 0.5f, text(), 12.f, ink::text());
        }

        void onHoverScroll(const HoverScrollEvent &e) override
        {
            travel += e.scrollDelta.y;
            if (std::fabs(travel) >= 40.f)
            {
                nudge(travel > 0.f ? 1 : -1);
                travel = 0.f;
            }
            e.consume(this);
        }

        void onHover(const HoverEvent &e) override { e.consume(this); }
        void onEnter(const EnterEvent &e) override { session->hint = hint; }
        void onLeave(const LeaveEvent &e) override { session->hint.clear(); }
    };

    // Menu of one voice: rhythms, moving and clearing.
    inline void openVoiceMenu(const std::shared_ptr<Session> &s, int lane)
    {
        ui::Menu *menu = createMenu();
        menu->addChild(createMenuLabel(dnb::laneName(lane)));
        const int style = s->style, bar = s->bar;
        // The session outlives the window while the menu holds it; edits stop
        // by themselves once the module is gone.
        const std::function<void(const std::string &, std::function<void(dnb::Pattern &)>)> change =
            [s, style](const std::string &name, std::function<void(dnb::Pattern &)> f) {
                if (s->style == style)
                    s->change(name, f);
            };
        menu->addChild(createMenuItem("Play voice", "", [s, lane]() {
            if (Host *h = s->host())
                h->audition(lane);
        }));
        menu->addChild(new ui::MenuSeparator);
        menu->addChild(createSubmenuItem("Fill this bar with", "", [s, change, bar, lane](ui::Menu *sub) {
            const int brush = s->brush;
            for (int r = 0; r < dnb::RHYTHMS; r++)
                sub->addChild(createMenuItem(dnb::rhythm(r).name, "", [change, bar, lane, r, brush]() {
                    change("fill DNB voice", [=](dnb::Pattern &p) { p.applyRhythm(bar, lane, r, brush); });
                }));
        }));
        menu->addChild(createMenuItem("Shift one step earlier", "", [change, bar, lane]() {
            change("shift DNB voice", [=](dnb::Pattern &p) { p.shiftLane(bar, lane, -1); });
        }));
        menu->addChild(createMenuItem("Shift one step later", "", [change, bar, lane]() {
            change("shift DNB voice", [=](dnb::Pattern &p) { p.shiftLane(bar, lane, 1); });
        }));
        menu->addChild(createMenuItem(bar ? "Copy to the groove bar" : "Copy to the fill bar", "",
                                      [change, bar, lane]() {
                                          change("copy DNB voice",
                                                 [=](dnb::Pattern &p) { p.copyLane(bar, 1 - bar, lane); });
                                      }));
        menu->addChild(createMenuItem("Restore factory version of this voice", "", [change, style, lane]() {
            change("restore DNB voice", [=](dnb::Pattern &p) {
                const dnb::Pattern f = dnb::factoryPattern(style);
                for (int b = 0; b < dnb::BARS; b++)
                {
                    std::memcpy(p.steps[b][lane], f.steps[b][lane], dnb::STEPS);
                    if (dnb::Pattern::isBreak(lane))
                        p.breakGain[b][lane] = f.breakGain[b][lane];
                }
            });
        }));
        menu->addChild(new ui::MenuSeparator);
        menu->addChild(createMenuItem("Clear this bar", "", [change, bar, lane]() {
            change("clear DNB voice", [=](dnb::Pattern &p) { p.clearLane(bar, lane); });
        }));
        menu->addChild(createMenuItem("Remove voice from the style", "", [change, lane]() {
            change("remove DNB voice", [=](dnb::Pattern &p) {
                p.clearLane(0, lane);
                p.clearLane(1, lane);
            });
        }));
    }

    // Menu of the voices the style does not use yet.
    inline void openAddVoiceMenu(const std::shared_ptr<Session> &s)
    {
        ui::Menu *menu = createMenu();
        menu->addChild(createMenuLabel("Add voice (both bars)"));
        const int style = s->style;
        const dnb::Pattern p = s->pattern();
        bool any = false;
        for (int l = 0; l < dnb::LANES; l++)
        {
            if (p.laneUsed(l))
                continue;
            any = true;
            menu->addChild(createSubmenuItem(dnb::laneName(l), "", [s, style, l](ui::Menu *sub) {
                for (int r = 0; r < dnb::RHYTHMS; r++)
                    sub->addChild(createMenuItem(dnb::rhythm(r).name, "", [s, style, l, r]() {
                        if (s->style != style)
                            return;
                        const int brush = s->brush;
                        s->change("add DNB voice", [=](dnb::Pattern &q) {
                            q.applyRhythm(0, l, r, brush);
                            q.applyRhythm(1, l, r, brush);
                        });
                        // a voice switched off on the panel would stay silent
                        if (Host *h = s->host())
                            if (!h->voiceOn(l))
                                s->say(std::string(dnb::laneName(l)) + " is switched off: click M to hear it");
                    }));
            }));
        }
        if (!any)
            menu->addChild(createMenuLabel("Every voice is already in use"));
    }

    // Left column: mute switch, name and activity of every voice.
    struct VoiceColumn : widget::OpaqueWidget
    {
        std::shared_ptr<Session> session;

        void draw(const DrawArgs &args) override
        {
            Host *host = session->host();
            if (!host)
                return;
            const dnb::Pattern p = session->pattern();
            for (int l = 0; l < dnb::LANES; l++)
            {
                const float y = l * ROW_H, mid = y + ROW_H * 0.5f;
                const bool on = host->voiceOn(l);
                ink::box(args.vg, 0.f, y + 3.f, 18.f, ROW_H - 6.f,
                         on ? ink::cell() : ink::fade(ink::amber(), 0.85f));
                ink::centered(args.vg, 9.f, mid + 0.5f, "M", 10.f, on ? ink::faint() : ink::back());
                const float level = clamp(host->engineState().meter[l] * 2.f, 0.f, 1.f);
                nvgBeginPath(args.vg);
                nvgCircle(args.vg, 28.f, mid, 3.f);
                nvgFillColor(args.vg, ink::fade(ink::lane(l), 0.2f + 0.8f * level));
                nvgFill(args.vg);
                ink::label(args.vg, 37.f, mid + 0.5f, dnb::laneName(l), 12.f,
                           p.laneUsed(l) ? ink::text() : ink::dim());
            }
        }

        void onButton(const ButtonEvent &e) override
        {
            const int l = rowAt(e.pos.y);
            Host *host = session->host();
            if (e.action != GLFW_PRESS || l < 0 || !host)
                return;
            if (e.button == GLFW_MOUSE_BUTTON_LEFT)
            {
                e.consume(this);
                if (e.pos.x < 20.f)
                    host->toggleVoice(l);
                else
                    host->audition(l);
            }
            else if (e.button == GLFW_MOUSE_BUTTON_RIGHT)
            {
                e.consume(this);
                openVoiceMenu(session, l);
            }
        }

        void onHover(const HoverEvent &e) override
        {
            e.consume(this);
            session->hint = e.pos.x < 20.f ? "Mute or unmute the voice (same switch as on the panel)"
                                           : "Click: play the voice.  Right-click: rhythms, shift, copy, clear";
        }
        void onLeave(const LeaveEvent &e) override { session->hint.clear(); }
    };

    // The 16 x 15 step grid of the bar being edited.
    struct StepGrid : widget::OpaqueWidget
    {
        std::shared_ptr<Session> session;
        // the stroke in progress
        bool painting = false;
        int paintLane = 0, paintStep = 0, paintVel = 0;
        uint64_t paintKey = 0;
        // consecutive scrolling over one step is one undo step
        int scrollCell = -1;
        float travel = 0.f;
        uint64_t scrollKey = 0;
        double scrollTime = 0.0;

        void paint(int step)
        {
            const int bar = session->bar, lane = paintLane, vel = paintVel;
            session->change(vel ? "paint DNB steps" : "erase DNB steps",
                            [=](dnb::Pattern &p) { p.setStep(bar, lane, step, vel); }, paintKey);
        }

        std::string describe(int l, int s) const
        {
            const dnb::Pattern p = session->pattern();
            std::string text = string::f("%s, step %d: ", dnb::laneName(l), s + 1);
            const int v = p.velocity(session->bar, l, s);
            if (dnb::Pattern::isBreak(l))
            {
                if (!dnb::breakHasHit(l, s) && !dnb::breakHasHit(l, s + 16))
                    return text + "the break has no hit here";
                const dnb::BreakMap &m = dnb::breakMap(l);
                const bool kick = dnb::digit(m.kick[s]) > 0.f || dnb::digit(m.kick[s + 16]) > 0.f;
                const bool snare = dnb::digit(m.snare[s]) > 0.f || dnb::digit(m.snare[s + 16]) > 0.f;
                text += kick ? "kick slice (K)" : (snare ? "snare slice (S)" : "hi-hat slice (h)");
                if (!v)
                    return text + ", off";
                return text + string::f(", on, bar level %d%%",
                                        (int)std::round(p.breakGain[session->bar][l] * 100.f));
            }
            if (!v)
                return text + "rest";
            text += string::f("velocity %d", v);
            if (l == dnb::HAT && v >= 8)
                text += " (open hi-hat)";
            return text + "  -  scroll to change";
        }

        void draw(const DrawArgs &args) override
        {
            Host *host = session->host();
            if (!host)
                return;
            NVGcontext *vg = args.vg;
            const dnb::Pattern p = session->pattern();
            const int bar = session->bar;
            for (int l = 0; l < dnb::LANES; l++)
                for (int s = 0; s < dnb::STEPS; s++)
                {
                    const float x = stepX(s) + 1.f, y = l * ROW_H + 1.f;
                    const float w = CELL_W - 2.f, h = ROW_H - 2.f;
                    ink::box(vg, x, y, w, h, (s / 4) % 2 ? ink::cell() : ink::cellBeat());
                    const int v = p.velocity(bar, l, s);
                    if (!dnb::Pattern::isBreak(l))
                    {
                        if (!v)
                            continue;
                        const float strength = v / (float)dnb::VEL_MAX;
                        const float fh = 6.f + (h - 6.f) * strength;
                        ink::box(vg, x, y + h - fh, w, fh, ink::fade(ink::lane(l), 0.35f + 0.65f * strength));
                        // at the foot of the bar, so it stays readable at low velocities
                        ink::centered(vg, x + w * 0.5f, y + h - 5.f, string::f("%d", v), 10.f,
                                      v >= 5 ? ink::back() : ink::text());
                        continue;
                    }
                    // which drum the two bar break plays on this step
                    const dnb::BreakMap &m = dnb::breakMap(l);
                    const bool kick = dnb::digit(m.kick[s]) > 0.f || dnb::digit(m.kick[s + 16]) > 0.f;
                    const bool snare = dnb::digit(m.snare[s]) > 0.f || dnb::digit(m.snare[s + 16]) > 0.f;
                    const bool any = dnb::breakHasHit(l, s) || dnb::breakHasHit(l, s + 16);
                    const bool playing = v > 0 && any;
                    if (playing)
                        ink::box(vg, x, y, w, h, ink::fade(ink::lane(l), 0.25f + 0.65f * p.breakGain[bar][l]));
                    if (any)
                        ink::centered(vg, x + w * 0.5f, y + h * 0.5f + 0.5f, kick ? "K" : (snare ? "S" : "h"),
                                      11.f, playing ? ink::back() : ink::faint());
                }

            // play position, while the module is playing the bar on screen
            const dnb::Engine &engine = host->engineState();
            const int step = engine.step;
            if (step >= 0 && step < dnb::STEPS && engine.genStyle == session->style &&
                engine.fillBar == (bar == 1))
            {
                ink::box(vg, stepX(step), 0.f, CELL_W, box.size.y, ink::fade(ink::text(), 0.10f));
                ink::outline(vg, stepX(step), 0.f, CELL_W, box.size.y, ink::fade(ink::text(), 0.55f));
            }
        }

        void onButton(const ButtonEvent &e) override
        {
            const bool left = e.button == GLFW_MOUSE_BUTTON_LEFT;
            const bool right = e.button == GLFW_MOUSE_BUTTON_RIGHT;
            const int l = rowAt(e.pos.y), s = stepAt(e.pos.x);
            if (e.action != GLFW_PRESS || (!left && !right) || l < 0 || s < 0 || !session->host())
                return;
            e.consume(this);
            const bool on = session->pattern().velocity(session->bar, l, s) > 0;
            const bool shift = (e.mods & RACK_MOD_MASK) == GLFW_MOD_SHIFT;
            // left: toggle (shift: set the brush velocity); right: erase
            paintVel = right || (on && !shift) ? 0 : session->brush;
            paintLane = l;
            paintStep = s;
            paintKey = newMergeKey();
            painting = true;
            paint(s);
            session->hint = describe(l, s);
        }

        // A stroke stays on the voice it started on.
        void onDragHover(const DragHoverEvent &e) override
        {
            e.consume(this);
            if (!painting || e.origin != this)
                return;
            const int s = stepAt(e.pos.x);
            if (s < 0 || s == paintStep)
                return;
            const int dir = s > paintStep ? 1 : -1;
            while (paintStep != s) // fill the steps a fast mouse jumped over
            {
                paintStep += dir;
                paint(paintStep);
            }
            session->hint = describe(paintLane, s);
        }

        void onDragEnd(const DragEndEvent &e) override { painting = false; }

        void onHoverScroll(const HoverScrollEvent &e) override
        {
            e.consume(this);
            const int l = rowAt(e.pos.y), s = stepAt(e.pos.x);
            if (l < 0 || s < 0 || session->pattern().velocity(session->bar, l, s) <= 0)
                return;
            const int cell = (session->style * dnb::BARS + session->bar) * dnb::LANES * dnb::STEPS +
                             l * dnb::STEPS + s;
            const double now = system::getTime();
            if (cell != scrollCell || now - scrollTime > 0.8)
            {
                scrollCell = cell;
                scrollKey = newMergeKey();
                travel = 0.f;
            }
            scrollTime = now;
            travel += e.scrollDelta.y;
            if (std::fabs(travel) < 40.f)
                return;
            const int dir = travel > 0.f ? 1 : -1;
            travel = 0.f;
            const int bar = session->bar;
            session->change("change DNB velocity", [=](dnb::Pattern &p) {
                if (dnb::Pattern::isBreak(l))
                    p.setBreakGain(bar, l, clamp(p.breakGain[bar][l] + 0.05f * dir, 0.05f, 1.f));
                else
                    p.setStep(bar, l, s, clamp(p.velocity(bar, l, s) + dir, 1, dnb::VEL_MAX));
            }, scrollKey);
            session->hint = describe(l, s);
        }

        void onHover(const HoverEvent &e) override
        {
            e.consume(this);
            const int l = rowAt(e.pos.y), s = stepAt(e.pos.x);
            session->hint = (l >= 0 && s >= 0) ? describe(l, s) : "";
        }
        void onLeave(const LeaveEvent &e) override { session->hint.clear(); }
    };

    // Right column: break level (or hit count), shift and clear for every voice.
    struct LaneTools : widget::OpaqueWidget
    {
        std::shared_ptr<Session> session;
        int dragLane = -1;
        uint64_t dragKey = 0;

        static float buttonX(int i) { return LEVEL_W + 6.f + i * (buttonW() + 2.f); }
        static float buttonW() { return (TOOLS_W - LEVEL_W - 6.f - 4.f) / 3.f; }

        void draw(const DrawArgs &args) override
        {
            const dnb::Pattern p = session->pattern();
            const int bar = session->bar;
            static const char *const symbol[3] = {"<", ">", "\xc3\x97"};
            for (int l = 0; l < dnb::LANES; l++)
            {
                const float y = l * ROW_H, mid = y + ROW_H * 0.5f;
                const int hits = p.hitCount(bar, l);
                if (dnb::Pattern::isBreak(l))
                {
                    const float g = hits ? p.breakGain[bar][l] : 0.f;
                    ink::box(args.vg, 0.f, y + 3.f, LEVEL_W, ROW_H - 6.f, ink::cell());
                    if (g > 0.f)
                        ink::box(args.vg, 0.f, y + 3.f, LEVEL_W * g, ROW_H - 6.f, ink::fade(ink::violet(), 0.55f));
                    ink::centered(args.vg, LEVEL_W * 0.5f, mid + 0.5f,
                                  g > 0.f ? string::f("%d%%", (int)std::round(g * 100.f)) : "off", 10.f,
                                  g > 0.f ? ink::text() : ink::dim());
                }
                else
                    ink::centered(args.vg, LEVEL_W * 0.5f, mid + 0.5f,
                                  hits ? string::f(hits == 1 ? "%d hit" : "%d hits", hits) : "-", 10.f, ink::dim());
                for (int i = 0; i < 3; i++)
                {
                    ink::box(args.vg, buttonX(i), y + 3.f, buttonW(), ROW_H - 6.f, ink::cell());
                    ink::centered(args.vg, buttonX(i) + buttonW() * 0.5f, mid + 0.5f, symbol[i], 11.f,
                                  hits ? ink::text() : ink::faint());
                }
            }
        }

        void setLevel(float x)
        {
            const int bar = session->bar, l = dragLane;
            // snaps to 5 % steps
            const float g = std::round(clamp(x / LEVEL_W, 0.f, 1.f) * 20.f) / 20.f;
            session->change("change DNB break level",
                            [=](dnb::Pattern &p) { p.setBreakGain(bar, l, g); }, dragKey);
        }

        void onButton(const ButtonEvent &e) override
        {
            const int l = rowAt(e.pos.y);
            if (e.button != GLFW_MOUSE_BUTTON_LEFT || e.action != GLFW_PRESS || l < 0 || !session->host())
                return;
            e.consume(this);
            dragLane = -1;
            if (e.pos.x <= LEVEL_W)
            {
                if (dnb::Pattern::isBreak(l))
                {
                    dragLane = l;
                    dragKey = newMergeKey();
                    setLevel(e.pos.x);
                }
                return;
            }
            const int bar = session->bar;
            for (int i = 0; i < 3; i++)
                if (e.pos.x >= buttonX(i) && e.pos.x < buttonX(i) + buttonW())
                {
                    if (i < 2)
                    {
                        const int dir = i ? 1 : -1;
                        session->change("shift DNB voice", [=](dnb::Pattern &p) { p.shiftLane(bar, l, dir); });
                    }
                    else
                        session->change("clear DNB voice", [=](dnb::Pattern &p) { p.clearLane(bar, l); });
                }
        }

        void onDragHover(const DragHoverEvent &e) override
        {
            e.consume(this);
            if (dragLane >= 0 && e.origin == this)
                setLevel(e.pos.x);
        }

        void onDragEnd(const DragEndEvent &e) override { dragLane = -1; }

        void onHover(const HoverEvent &e) override
        {
            e.consume(this);
            const int l = rowAt(e.pos.y);
            if (l < 0)
                session->hint.clear();
            else if (e.pos.x <= LEVEL_W)
                session->hint = dnb::Pattern::isBreak(l) ? "Drag to set the level of this break in this bar" : "";
            else if (e.pos.x >= buttonX(2))
                session->hint = "Clear the voice in this bar";
            else
                session->hint = "Shift the voice one step in this bar";
        }
        void onLeave(const LeaveEvent &e) override { session->hint.clear(); }
    };

    // The window: title, toolbar, columns and hint line.
    struct Window : widget::OpaqueWidget
    {
        std::shared_ptr<Session> session;

        Button *button(float x, float y, float w, std::function<std::string()> text,
                       std::function<void()> action, const std::string &hint)
        {
            Button *b = new Button;
            b->session = session.get();
            b->box = Rect(Vec(x, y), Vec(w, CONTROL_H));
            b->text = text;
            b->action = action;
            b->hint = hint;
            addChild(b);
            return b;
        }

        Button *button(float x, float y, float w, const std::string &text, std::function<void()> action,
                       const std::string &hint)
        {
            return button(x, y, w, [text]() { return text; }, action, hint);
        }

        // "label  [-] value [+]"
        void stepper(float x, float w, std::function<std::string()> text, std::function<void(int)> nudge,
                     const std::string &hint)
        {
            button(x, BAR_Y, 20.f, "-", [nudge]() { nudge(-1); }, hint);
            ValueBox *v = new ValueBox;
            v->session = session.get();
            v->box = Rect(Vec(x + 22.f, BAR_Y), Vec(w, CONTROL_H));
            v->text = text;
            v->nudge = nudge;
            v->hint = hint + " (scroll or - / +)";
            addChild(v);
            button(x + 24.f + w, BAR_Y, 20.f, "+", [nudge]() { nudge(1); }, hint);
        }

        explicit Window(std::shared_ptr<Session> s_) : session(s_)
        {
            box.size = Vec(WIN_W, WIN_H);
            // the buttons are owned by the window, which keeps the session alive
            Session *s = session.get();
            const std::shared_ptr<Session> shared = session;

            // header: style selection
            button(150.f, HEADER_Y, 26.f, "<", [s]() { s->showStyle(s->style - 1); }, "Previous style");
            button(180.f, HEADER_Y, 270.f,
                   [s]() { return string::f("%02d  ", s->style + 1) + dnb::styleName(s->style); },
                   [shared]() {
                       ui::Menu *menu = createMenu();
                       menu->addChild(createMenuLabel("Edit style"));
                       if (Host *h = shared->host())
                           appendStyleMenu(menu, h->styleBank(), shared->style,
                                           [shared](int i) { shared->showStyle(i); });
                   },
                   "Choose the style to edit");
            button(454.f, HEADER_Y, 26.f, ">", [s]() { s->showStyle(s->style + 1); }, "Next style");
            Button *follow = button(770.f, HEADER_Y, 130.f, "EDIT PLAYING", [s]() {
                if (Host *h = s->host())
                {
                    s->style = h->playingStyle();
                    s->updateHold();
                }
            }, "Switch the editor to the style the module is playing");
            follow->visible = [s]() {
                Host *h = s->host();
                return h && h->playingStyle() != s->style;
            };
            button(WIN_W - MARGIN - 26.f, HEADER_Y, 26.f, "\xc3\x97", [s]() { s->close(); }, "Close (Esc)");

            // toolbar: bar, brush, tempo and chop amount
            Button *groove = button(MARGIN, BAR_Y, 126.f, "GROOVE  bars 1-3", [s]() { s->showBar(0); },
                                    "The bar that plays three times (Tab switches bars)");
            groove->lit = [s]() { return s->bar == 0; };
            Button *fill = button(MARGIN + 130.f, BAR_Y, 90.f, "FILL  bar 4", [s]() { s->showBar(1); },
                                  "The fourth bar (Tab switches bars)");
            fill->lit = [s]() { return s->bar == 1; };
            Button *hold = button(MARGIN + 228.f, BAR_Y, 84.f, "HOLD BAR", [s]() {
                s->hold = !s->hold;
                s->updateHold();
            }, "Repeat the bar on screen while you work on it (released when the editor closes)");
            hold->lit = [s]() { return s->hold; };

            BrushPicker *brush = new BrushPicker;
            brush->session = s;
            brush->box = Rect(Vec(402.f, BAR_Y), Vec(198.f, CONTROL_H));
            addChild(brush);

            stepper(662.f, 48.f, [s]() { return string::f("%d", s->pattern().bpm); }, [s](int d) {
                s->change("change DNB style tempo", [d](dnb::Pattern &p) {
                    p.bpm = clamp(p.bpm + d, dnb::BPM_MIN, dnb::BPM_MAX);
                });
            }, "Typical tempo of the style, in BPM");
            button(758.f, BAR_Y, 36.f, "SET", [s]() {
                if (Host *h = s->host())
                    h->useTempo(s->pattern().bpm);
            }, "Set the module's TEMPO knob to the style's tempo");

            stepper(838.f, 62.f, [s]() { return string::f("x%.2f", s->pattern().chopBias); }, [s](int d) {
                s->change("change DNB chop amount", [d](dnb::Pattern &p) {
                    const float v = std::round((p.chopBias + 0.05f * d) * 100.f) / 100.f;
                    p.chopBias = clamp(v, dnb::CHOP_MIN, dnb::CHOP_MAX);
                });
            }, "Chop: how strongly the panel's CHAOS knob affects this style");

            // columns
            VoiceColumn *voices = new VoiceColumn;
            voices->session = session;
            voices->box = Rect(Vec(MARGIN, GRID_Y), Vec(VOICE_W, dnb::LANES * ROW_H));
            addChild(voices);
            StepGrid *grid = new StepGrid;
            grid->session = session;
            grid->box = Rect(Vec(GRID_X, GRID_Y), Vec(GRID_W, dnb::LANES * ROW_H));
            addChild(grid);
            LaneTools *tools = new LaneTools;
            tools->session = session;
            tools->box = Rect(Vec(TOOLS_X, GRID_Y), Vec(TOOLS_W, dnb::LANES * ROW_H));
            addChild(tools);

            // footer
            button(MARGIN, FOOT_Y, 112.f, "+ ADD VOICE", [shared]() { openAddVoiceMenu(shared); },
                   "Add a voice the style does not use yet, starting from a rhythm");
            button(MARGIN + 118.f, FOOT_Y, 168.f,
                   [s]() { return std::string(s->bar ? "COPY FILL TO GROOVE" : "COPY GROOVE TO FILL"); },
                   [s]() {
                       const int bar = s->bar;
                       s->change("copy DNB bar", [bar](dnb::Pattern &p) { p.copyBar(bar, 1 - bar); });
                   },
                   "Replace the other bar with the one on screen");
            button(MARGIN + 292.f, FOOT_Y, 96.f, "CLEAR BAR", [s]() {
                const int bar = s->bar;
                s->change("clear DNB bar", [bar](dnb::Pattern &p) { p.clearBar(bar); });
            }, "Silence every voice in this bar");
            Button *revert = button(MARGIN + 394.f, FOOT_Y, 126.f, "REVERT STYLE", [s]() {
                s->edit(dnb::factoryPattern(s->style), "revert DNB style");
            }, "Return both bars, tempo and chop to the factory version");
            revert->enabled = [s]() {
                Host *h = s->host();
                return h && h->styleBank().isEdited(s->style);
            };
            button(630.f, FOOT_Y, 96.f, "IMPORT...", [s]() { s->importDialog(); },
                   "Load a .dnbstyle file into this style (or drop the file on this window)");
            button(732.f, FOOT_Y, 96.f, "EXPORT...", [s]() { s->exportDialog(); },
                   "Save this style as a .dnbstyle file");
            button(WIN_W - MARGIN - 96.f, FOOT_Y, 96.f, "DONE", [s]() { s->close(); },
                   "Close the editor. Edits are saved with the patch");
        }

        void draw(const DrawArgs &args) override
        {
            NVGcontext *vg = args.vg;
            Host *host = session->host();
            ink::box(vg, 0.f, 0.f, box.size.x, box.size.y, ink::back(), 8.f);
            ink::outline(vg, 0.f, 0.f, box.size.x, box.size.y, ink::fade(ink::cyan(), 0.7f), 8.f);
            const float headerMid = HEADER_Y + CONTROL_H * 0.5f, barMid = BAR_Y + CONTROL_H * 0.5f;
            ink::label(vg, MARGIN, headerMid, "STYLE EDITOR", 16.f, ink::cyan());
            ink::label(vg, 346.f, barMid, "VELOCITY", 10.f, ink::dim());
            ink::label(vg, 624.f, barMid, "TEMPO", 10.f, ink::dim());
            ink::label(vg, 804.f, barMid, "CHOP", 10.f, ink::dim());

            if (host)
            {
                if (host->styleBank().isEdited(session->style))
                {
                    ink::box(vg, 490.f, HEADER_Y + 4.f, 58.f, CONTROL_H - 8.f, ink::fade(ink::amber(), 0.9f));
                    ink::centered(vg, 519.f, headerMid + 0.5f, "EDITED", 10.f, ink::back());
                }
                const dnb::Engine &engine = host->engineState();
                const int playing = host->playingStyle();
                std::string state;
                if (playing != session->style)
                    state = string::f("Module is playing %02d ", playing + 1) + dnb::styleName(playing);
                else if (!host->running() || engine.step < 0)
                    state = "Module is stopped";
                else if (session->hold)
                    state = session->bar ? "Holding the fill bar" : "Holding the groove bar";
                else
                    state = string::f("Playing bar %d of 4", (engine.patternBar & 3) + 1);
                const float right = playing != session->style ? 762.f : 900.f;
                nvgSave(vg);
                nvgIntersectScissor(vg, 556.f, HEADER_Y, right - 556.f, CONTROL_H);
                ink::label(vg, right, headerMid, state, 11.f, ink::dim(), NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
                nvgRestore(vg);
            }

            for (int s = 0; s < dnb::STEPS; s++)
                ink::centered(vg, GRID_X + stepX(s) + CELL_W * 0.5f, STEPNO_Y, string::f("%d", s + 1), 10.f,
                              s % 4 ? ink::faint() : ink::text());
            ink::label(vg, MARGIN + 37.f, STEPNO_Y, "VOICE", 10.f, ink::dim());
            ink::centered(vg, TOOLS_X + LEVEL_W * 0.5f, STEPNO_Y, "LEVEL / HITS", 10.f, ink::dim());

            std::string line = session->hint;
            if (!session->status.empty() && system::getTime() < session->statusUntil)
                line = session->status;
            if (line.empty())
                line = "Click: add or remove a hit.  Drag: paint.  Right-drag: erase.  Scroll: velocity.  "
                       "Ctrl/Cmd+Z: undo.  CHAOS and DENSITY on the panel still apply.";
            ink::label(vg, MARGIN, HINT_Y, line, 11.f, ink::dim());

            OpaqueWidget::draw(args);
        }
    };

    // Dims the rack, keeps the window centred and takes all input.
    struct Overlay : widget::OpaqueWidget
    {
        std::shared_ptr<Session> session;
        widget::ZoomWidget *zoom = NULL;

        explicit Overlay(app::ModuleWidget *owner)
        {
            session = std::make_shared<Session>();
            session->owner = owner;
            session->overlay = this;
            if (Host *h = session->host())
                session->style = h->playingStyle();
            zoom = new widget::ZoomWidget;
            zoom->addChild(new Window(session));
            addChild(zoom);
        }

        ~Overlay()
        {
            if (Host *h = session->host())
                h->holdBar(session->style, -1);
            session->overlay = NULL;
            // open menus may still hold the session: cut its link to the module
            session->owner = WeakPtr<app::ModuleWidget>();
        }

        void step() override
        {
            if (!session->module())
                requestDelete(); // the module was removed
            box = parent->box.zeroPos();
            // shrink to fit small screens
            const float z = clamp(std::min((box.size.x - 16.f) / WIN_W, (box.size.y - 16.f) / WIN_H), 0.3f, 1.f);
            zoom->setZoom(z);
            zoom->box.size = Vec(WIN_W * z, WIN_H * z);
            zoom->box.pos = box.size.minus(zoom->box.size).mult(0.5f).round();
            OpaqueWidget::step();
        }

        void draw(const DrawArgs &args) override
        {
            nvgBeginPath(args.vg);
            nvgRect(args.vg, 0.f, 0.f, box.size.x, box.size.y);
            nvgFillColor(args.vg, nvgRGBA(0, 0, 0, 150));
            nvgFill(args.vg);
            OpaqueWidget::draw(args);
        }

        void onButton(const ButtonEvent &e) override
        {
            OpaqueWidget::onButton(e);
            if (!e.isConsumed())
                e.consume(this); // nothing reaches the rack
        }

        void onHoverScroll(const HoverScrollEvent &e) override
        {
            OpaqueWidget::onHoverScroll(e);
            if (!e.isConsumed())
                e.consume(this);
        }

        // Rack handles its own shortcuts, including undo and redo, before this.
        void onHoverKey(const HoverKeyEvent &e) override
        {
            OpaqueWidget::onHoverKey(e);
            if (e.isConsumed())
                return;
            if (e.action == GLFW_PRESS && (e.mods & RACK_MOD_MASK) == 0)
            {
                if (e.key == GLFW_KEY_ESCAPE)
                    session->close();
                else if (e.key == GLFW_KEY_TAB)
                    session->showBar(1 - session->bar);
                else if (e.key >= GLFW_KEY_1 && e.key <= GLFW_KEY_9)
                    session->brush = e.key - GLFW_KEY_0;
                else if (e.key >= GLFW_KEY_KP_1 && e.key <= GLFW_KEY_KP_9)
                    session->brush = e.key - GLFW_KEY_KP_0;
            }
            e.consume(this);
        }

        void onHoverText(const HoverTextEvent &e) override { e.consume(this); }

        void onPathDrop(const PathDropEvent &e) override
        {
            if (!e.paths.empty())
                session->importFile(e.paths[0]);
            e.consume(this);
        }
    };

    // Opens the editor for a module; an editor that is already open is replaced.
    inline void open(app::ModuleWidget *owner)
    {
        if (!owner || !hostOf(owner->module))
            return;
        for (widget::Widget *child : APP->scene->children)
            if (dynamic_cast<Overlay *>(child))
                child->requestDelete();
        APP->scene->addChild(new Overlay(owner));
    }

    // -------------------------------------------------------------------------
    // Panel widgets
    // -------------------------------------------------------------------------

    // The EDIT button on the module panel.
    struct EditButton : widget::OpaqueWidget
    {
        app::ModuleWidget *owner = NULL;
        ui::Tooltip *tooltip = NULL;

        void draw(const DrawArgs &args) override
        {
            ink::box(args.vg, 0.f, 0.f, box.size.x, box.size.y, ink::back());
            ink::outline(args.vg, 0.f, 0.f, box.size.x, box.size.y, ink::cyan());
        }

        // drawn on the light layer, so it can be read in a dark room
        void drawLayer(const DrawArgs &args, int layer) override
        {
            if (layer == 1)
                ink::centered(args.vg, box.size.x * 0.5f, box.size.y * 0.5f + 0.5f, "EDIT", 10.f, ink::cyan());
            OpaqueWidget::drawLayer(args, layer);
        }

        void removeTooltip()
        {
            if (!tooltip)
                return;
            APP->scene->removeChild(tooltip);
            delete tooltip;
            tooltip = NULL;
        }

        void onEnter(const EnterEvent &e) override
        {
            if (!settings::tooltips || tooltip)
                return;
            tooltip = new ui::Tooltip;
            tooltip->text = "Edit the current style";
            APP->scene->addChild(tooltip);
        }

        void onLeave(const LeaveEvent &e) override { removeTooltip(); }

        void onButton(const ButtonEvent &e) override
        {
            // other buttons go on to the module menu
            if (e.button != GLFW_MOUSE_BUTTON_LEFT || !owner || !owner->module)
                return;
            e.consume(this);
            if (e.action == GLFW_PRESS)
            {
                removeTooltip();
                open(owner);
            }
        }
    };

    // A dot on the style screen while the playing style differs from the factory one.
    struct EditedBadge : widget::TransparentWidget
    {
        engine::Module *module = NULL;

        void drawLayer(const DrawArgs &args, int layer) override
        {
            Host *host = hostOf(module);
            if (layer == 1 && host && host->styleBank().isEdited(host->playingStyle()))
            {
                nvgBeginPath(args.vg);
                nvgCircle(args.vg, box.size.x * 0.5f, box.size.y * 0.5f, 2.5f);
                nvgFillColor(args.vg, ink::amber());
                nvgFill(args.vg);
            }
            TransparentWidget::drawLayer(args, layer);
        }
    };

} // namespace dnbedit
