#include "YouTubeLoad.hpp"
#include "GitLoad.hpp"
#include "plugin.hpp"
#include "agmm_ui.hpp"
#include "PatchGraph.hpp"
#include <osdialog.h>
#include <map>
#include <memory>

// PNG export renders into an off-screen NanoVG framebuffer. If the GL headers
// are not reachable in your build the menu item is greyed out instead.
#if defined(__has_include)
#if __has_include(<GL/glew.h>) && __has_include(<nanovg_gl_utils.h>)
#include <GL/glew.h>
#ifndef NANOVG_GL2
#define NANOVG_GL2
#endif
#include <nanovg_gl.h>
#include <nanovg_gl_utils.h>
#define PD_HAVE_PNG_EXPORT 1

// Windows: these four GL 1.1 calls live in opengl32.dll, which the plugin is
// not linked against, so look them up at run time. Elsewhere use them directly.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX // keep std::min / std::max working
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
namespace
{
    template <typename F>
    F pdGlProc(const char *name)
    {
        HMODULE m = GetModuleHandleA("opengl32.dll");
        return m ? (F)(void *)GetProcAddress(m, name) : nullptr;
    }
    void pdGlViewport(int x, int y, int w, int h)
    {
        static auto f = pdGlProc<void(APIENTRY *)(GLint, GLint, GLsizei, GLsizei)>("glViewport");
        if (f) f(x, y, w, h);
    }
    void pdGlClearColor(float r, float g, float b, float a)
    {
        static auto f = pdGlProc<void(APIENTRY *)(GLfloat, GLfloat, GLfloat, GLfloat)>("glClearColor");
        if (f) f(r, g, b, a);
    }
    void pdGlClear(unsigned mask)
    {
        static auto f = pdGlProc<void(APIENTRY *)(GLbitfield)>("glClear");
        if (f) f(mask);
    }
    void pdGlReadPixels(int x, int y, int w, int h, unsigned fmt, unsigned type, void *data)
    {
        static auto f = pdGlProc<void(APIENTRY *)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, GLvoid *)>("glReadPixels");
        if (f) f(x, y, w, h, fmt, type, data);
    }
}
#else
#define pdGlViewport glViewport
#define pdGlClearColor glClearColor
#define pdGlClear glClear
#define pdGlReadPixels glReadPixels
#endif
#endif
#endif

// ============================================================================
// PatchDesign
// ============================================================================
//
// Draws a live block diagram of the patch: every module that has at least one
// cable is a rounded rectangle with its name in the middle, and an arrow goes
// from the module that sends a signal to the module that receives it.
// Several cables between the same two modules become one arrow marked "xN".
//
// The diagram is laid out in layers (sources on the left or top, outputs on
// the right or bottom). Feedback cables are drawn but do not create layers.
// It is rebuilt whenever a cable or module is added, removed or renamed.
//
// Arrows that skip layers run through the gaps between modules, and arrows
// that share a side of a module are spread along it, so lines rarely overlap.
//
// Mouse: drag a module to move it, drag the background to move the whole
// sketch, wheel to zoom (around the pointer). Positions and view are saved
// with the patch.
//
// Right click menu: save PNG, PNG size, colours (background, modules, outline,
// text, arrows), layout (direction, arrow shape, text size, line width) and
// reset view / module positions.
// Settings are saved with the patch. Panel, bezel, text and the default
// colours come from the shared AGMM kit (agmm_ui.hpp).
// ============================================================================

namespace
{
    struct Preset
    {
        const char *name;
        NVGcolor color;
    };

    // Index 0 of FILL is "By brand", of OUTLINE and TEXT is "Auto".
    const std::vector<Preset> &bgPresets()
    {
        static const std::vector<Preset> v = {
            {"Screen", nvgRGB(0x05, 0x08, 0x0c)}, {"Charcoal", nvgRGB(0x22, 0x25, 0x2b)},
            {"Navy", nvgRGB(0x0f, 0x1b, 0x33)}, {"Forest", nvgRGB(0x10, 0x24, 0x1b)},
            {"White", nvgRGB(0xff, 0xff, 0xff)}, {"Cream", nvgRGB(0xf4, 0xef, 0xe3)},
            {"Transparent (PNG)", nvgRGBA(0, 0, 0, 0)}};
        return v;
    }
    const std::vector<Preset> &fillPresets()
    {
        static const std::vector<Preset> v = {
            {"By brand", nvgRGB(0, 0, 0)}, {"Slate", nvgRGB(0x2f, 0x3a, 0x4d)},
            {"Teal", nvgRGB(0x1f, 0x6f, 0x78)}, {"Purple", nvgRGB(0x5b, 0x3f, 0x8c)},
            {"Orange", nvgRGB(0xb5, 0x65, 0x1d)}, {"Red", nvgRGB(0xa3, 0x3a, 0x3a)},
            {"Green", nvgRGB(0x2f, 0x7d, 0x4f)}, {"White", nvgRGB(0xf2, 0xf2, 0xf2)},
            {"Black", nvgRGB(0x11, 0x11, 0x11)}};
        return v;
    }
    const std::vector<Preset> &outlinePresets()
    {
        static const std::vector<Preset> v = {
            {"Auto", nvgRGB(0, 0, 0)}, {"Cyan", agmm::accent()},
            {"Warm", agmm::warm()}, {"White", nvgRGB(0xff, 0xff, 0xff)},
            {"Black", nvgRGB(0x00, 0x00, 0x00)}, {"None", nvgRGBA(0, 0, 0, 0)}};
        return v;
    }
    const std::vector<Preset> &textPresets()
    {
        static const std::vector<Preset> v = {
            {"Auto", nvgRGB(0, 0, 0)}, {"White", nvgRGB(0xff, 0xff, 0xff)},
            {"Black", nvgRGB(0x00, 0x00, 0x00)}, {"Panel text", agmm::textCol()},
            {"Cyan", agmm::accent()}, {"Warm", agmm::warm()}};
        return v;
    }
    const std::vector<Preset> &arrowPresets()
    {
        static const std::vector<Preset> v = {
            {"Cyan", agmm::accent()}, {"Warm", agmm::warm()},
            {"White", nvgRGB(0xff, 0xff, 0xff)}, {"Black", nvgRGB(0x00, 0x00, 0x00)},
            {"Green", nvgRGB(0x5f, 0xd3, 0x7a)}, {"Violet", agmm::violet()},
            {"Gray", agmm::dim()}};
        return v;
    }

    std::vector<std::string> labelsOf(const std::vector<Preset> &p)
    {
        std::vector<std::string> v;
        for (const Preset &x : p)
            v.push_back(x.name);
        return v;
    }

    const float TEXT_SIZES[3] = {11.f, 14.f, 18.f};
    const float LINE_WIDTHS[3] = {1.f, 1.6f, 2.5f};
    const int PNG_SCALES[3] = {1, 2, 4};

    struct Style
    {
        int bg = 0, fill = 0, outline = 0, text = 0, arrow = 0;
        int direction = 1; // 0 left->right, 1 top->bottom (default)
        int curved = 1;    // 1 curved, 0 straight
        int textSize = 1, lineWidth = 1, pngScale = 1;

        // Clamp after loading so a bad patch file cannot index out of range.
        void sanitize()
        {
            auto cl = [](int &x, int n)
            { x = std::max(0, std::min(x, n - 1)); };
            cl(bg, (int)bgPresets().size());
            cl(fill, (int)fillPresets().size());
            cl(outline, (int)outlinePresets().size());
            cl(text, (int)textPresets().size());
            cl(arrow, (int)arrowPresets().size());
            cl(direction, 2);
            cl(curved, 2);
            cl(textSize, 3);
            cl(lineWidth, 3);
            cl(pngScale, 3);
        }

        json_t *toJson() const
        {
            json_t *j = json_object();
            json_object_set_new(j, "bg", json_integer(bg));
            json_object_set_new(j, "fill", json_integer(fill));
            json_object_set_new(j, "outline", json_integer(outline));
            json_object_set_new(j, "text", json_integer(text));
            json_object_set_new(j, "arrow", json_integer(arrow));
            json_object_set_new(j, "direction", json_integer(direction));
            json_object_set_new(j, "curved", json_integer(curved));
            json_object_set_new(j, "textSize", json_integer(textSize));
            json_object_set_new(j, "lineWidth", json_integer(lineWidth));
            json_object_set_new(j, "pngScale", json_integer(pngScale));
            return j;
        }

        void fromJson(json_t *j)
        {
            if (!j)
                return;
            auto get = [&](const char *k, int &x)
            {
                json_t *v = json_object_get(j, k);
                if (v)
                    x = (int)json_integer_value(v);
            };
            get("bg", bg);
            get("fill", fill);
            get("outline", outline);
            get("text", text);
            get("arrow", arrow);
            get("direction", direction);
            get("curved", curved);
            get("textSize", textSize);
            get("lineWidth", lineWidth);
            get("pngScale", pngScale);
            sanitize();
        }
    };

    // ------------------------------------------------------------------
    // Colour helpers
    // ------------------------------------------------------------------
    float luminance(NVGcolor c)
    {
        return 0.299f * c.r + 0.587f * c.g + 0.114f * c.b;
    }

    NVGcolor fillFor(const Style &st, const pg::Node &n)
    {
        if (st.fill > 0)
            return fillPresets()[st.fill].color;
        // Same brand, same colour.
        uint32_t h = 2166136261u;
        for (char c : n.brand)
            h = (h ^ (uint8_t)c) * 16777619u;
        return nvgHSL((float)(h % 360) / 360.f, 0.45f, 0.32f);
    }

    NVGcolor outlineFor(const Style &st, NVGcolor fill)
    {
        if (st.outline > 0)
            return outlinePresets()[st.outline].color;
        return nvgLerpRGBA(fill, nvgRGB(255, 255, 255), 0.45f);
    }

    NVGcolor textFor(const Style &st, NVGcolor fill)
    {
        if (st.text > 0)
            return textPresets()[st.text].color;
        return luminance(fill) > 0.6f ? nvgRGB(0x10, 0x10, 0x10) : nvgRGB(0xf5, 0xf5, 0xf5);
    }

    // ------------------------------------------------------------------
    // Drawing (used by both the screen and the PNG export)
    // ------------------------------------------------------------------
    pg::P2 bezierAt(pg::P2 a, pg::P2 c0, pg::P2 c1, pg::P2 b, float t)
    {
        float u = 1.f - t;
        return pg::P2(u * u * u * a.x + 3.f * u * u * t * c0.x + 3.f * u * t * t * c1.x + t * t * t * b.x,
                      u * u * u * a.y + 3.f * u * u * t * c0.y + 3.f * u * t * t * c1.y + t * t * t * b.y);
    }

    // Draws the whole diagram in layout units with its top-left at the origin.
    void drawDiagram(NVGcontext *vg, const pg::Graph &g, const Style &st)
    {
        const bool lr = st.direction == 0;
        const float lw = LINE_WIDTHS[st.lineWidth];
        const float fs = TEXT_SIZES[st.textSize];
        const NVGcolor arrowCol = arrowPresets()[st.arrow].color;
        const float head = 5.f + 2.f * lw;

        agmm::setFont(vg);
        nvgTextLetterSpacing(vg, 0.5f); // other widgets may have left a different spacing

        // Arrows first, so the modules sit on top of them.
        const pg::P2 mainDir = lr ? pg::P2(1.f, 0.f) : pg::P2(0.f, 1.f);
        for (const pg::Edge &e : g.edges)
        {
            const pg::Node &a = g.nodes[e.from], &b = g.nodes[e.to];
            const pg::P2 p0 = e.p0, p1 = e.p1;

            // Direction the arrow head points in when it arrives.
            pg::P2 dir(-e.n1.x, -e.n1.y);
            if (!st.curved)
            {
                pg::P2 last = e.pts.empty() ? p0 : e.pts.back();
                float dx = p1.x - last.x, dy = p1.y - last.y;
                float len = std::max(1e-3f, std::sqrt(dx * dx + dy * dy));
                dir = pg::P2(dx / len, dy / len);
            }
            const pg::P2 end(p1.x - dir.x * head, p1.y - dir.y * head);

            // Path: anchor, waypoints, end. Waypoints run along the layers.
            std::vector<pg::P2> path;
            path.push_back(p0);
            for (const pg::P2 &w : e.pts)
                path.push_back(w);
            path.push_back(end);
            const float sgn = b.layer >= a.layer ? 1.f : -1.f;

            nvgBeginPath(vg);
            nvgMoveTo(vg, p0.x, p0.y);
            pg::P2 mid((p0.x + end.x) * 0.5f, (p0.y + end.y) * 0.5f);
            const size_t segs = path.size() - 1;
            for (size_t k = 0; k < segs; ++k)
            {
                const pg::P2 A = path[k], B = path[k + 1];
                if (!st.curved)
                {
                    nvgLineTo(vg, B.x, B.y);
                    if (k == segs / 2)
                        mid = pg::P2((A.x + B.x) * 0.5f, (A.y + B.y) * 0.5f);
                    continue;
                }
                pg::P2 tOut = k == 0 ? e.n0 : pg::P2(mainDir.x * sgn, mainDir.y * sgn);
                pg::P2 tIn = (k + 1 == segs) ? dir : pg::P2(mainDir.x * sgn, mainDir.y * sgn);
                float d = std::max(12.f, 0.45f * std::hypot(B.x - A.x, B.y - A.y));
                pg::P2 c0(A.x + tOut.x * d, A.y + tOut.y * d);
                pg::P2 c1(B.x - tIn.x * d, B.y - tIn.y * d);
                nvgBezierTo(vg, c0.x, c0.y, c1.x, c1.y, B.x, B.y);
                if (k == segs / 2)
                    mid = bezierAt(A, c0, c1, B, 0.5f);
            }
            nvgStrokeColor(vg, arrowCol);
            nvgStrokeWidth(vg, lw);
            nvgLineCap(vg, NVG_ROUND);
            nvgLineJoin(vg, NVG_ROUND);
            nvgStroke(vg);

            // Arrow head.
            nvgBeginPath(vg);
            nvgMoveTo(vg, p1.x, p1.y);
            nvgLineTo(vg, end.x - dir.y * head * 0.55f, end.y + dir.x * head * 0.55f);
            nvgLineTo(vg, end.x + dir.y * head * 0.55f, end.y - dir.x * head * 0.55f);
            nvgClosePath(vg);
            nvgFillColor(vg, arrowCol);
            nvgFill(vg);

            // "xN" when several cables run between the same two modules.
            if (e.count > 1)
            {
                char buf[16];
                snprintf(buf, sizeof(buf), "x%d", e.count);
                nvgFontSize(vg, fs * 0.75f);
                nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
                nvgBeginPath(vg);
                nvgRoundedRect(vg, mid.x - 10.f, mid.y - 7.f, 20.f, 14.f, 7.f);
                nvgFillColor(vg, bgPresets()[st.bg].color.a > 0.f ? bgPresets()[st.bg].color : nvgRGB(0x14, 0x16, 0x1a));
                nvgFill(vg);
                nvgFillColor(vg, arrowCol);
                nvgText(vg, mid.x, mid.y, buf, nullptr);
            }
        }

        // Modules.
        for (const pg::Node &n : g.nodes)
        {
            NVGcolor fill = fillFor(st, n);
            nvgBeginPath(vg);
            nvgRoundedRect(vg, n.x, n.y, n.w, n.h, 8.f);
            nvgFillColor(vg, fill);
            nvgFill(vg);
            NVGcolor oc = outlineFor(st, fill);
            if (oc.a > 0.f)
            {
                nvgStrokeColor(vg, oc);
                nvgStrokeWidth(vg, lw);
                nvgStroke(vg);
            }
            nvgFontSize(vg, fs);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, textFor(st, fill));
            nvgText(vg, n.x + n.w * 0.5f, n.y + n.h * 0.5f, n.name.c_str(), nullptr);
        }
    }
} // namespace

// ============================================================================
// Module
// ============================================================================
struct PatchDesign : Module
{
    Style style;

    // User view of the sketch: zoom, pan, and per-module drag offsets (by module id).
    float zoom = 1.f, panX = 0.f, panY = 0.f;
    std::map<int64_t, std::pair<float, float>> offsets;

    PatchDesign()
    {
        config(0, 0, 0, 0);
    }

    json_t *dataToJson() override
    {
        json_t *root = json_object();
        json_object_set_new(root, "style", style.toJson());
        json_object_set_new(root, "zoom", json_real(zoom));
        json_object_set_new(root, "panX", json_real(panX));
        json_object_set_new(root, "panY", json_real(panY));
        json_t *arr = json_array();
        for (auto &kv : offsets)
        {
            json_t *o = json_object();
            json_object_set_new(o, "id", json_integer(kv.first));
            json_object_set_new(o, "dx", json_real(kv.second.first));
            json_object_set_new(o, "dy", json_real(kv.second.second));
            json_array_append_new(arr, o);
        }
        json_object_set_new(root, "offsets", arr);
        return root;
    }

    void dataFromJson(json_t *root) override
    {
        style.fromJson(json_object_get(root, "style"));
        auto num = [&](const char *k, float &x)
        {
            json_t *v = json_object_get(root, k);
            if (v && json_is_number(v))
                x = (float)json_number_value(v);
        };
        num("zoom", zoom);
        num("panX", panX);
        num("panY", panY);
        zoom = clamp(zoom, 0.1f, 8.f);
        offsets.clear();
        json_t *arr = json_object_get(root, "offsets");
        size_t idx;
        json_t *o;
        if (arr)
            json_array_foreach(arr, idx, o)
            {
                json_t *id = json_object_get(o, "id"), *dx = json_object_get(o, "dx"), *dy = json_object_get(o, "dy");
                if (id && dx && dy)
                    offsets[(int64_t)json_integer_value(id)] = {(float)json_number_value(dx), (float)json_number_value(dy)};
            }
    }
};

// ============================================================================
// Display
// ============================================================================
static const float PD_PANEL_W = RACK_GRID_WIDTH * 48; // 720 (48 HP)
static const float PD_PANEL_H = RACK_GRID_HEIGHT;     // 380
static const float PD_DISP_X = 10.f, PD_DISP_Y = 32.f;
static const float PD_DISP_W = PD_PANEL_W - 20.f, PD_DISP_H = PD_PANEL_H - 62.f; // leaves room for the AGMM tag

namespace
{
    struct PdPanelBackground : TransparentWidget
    {
        PdPanelBackground() { box.size = Vec(PD_PANEL_W, PD_PANEL_H); }

        void draw(const DrawArgs &args) override
        {
            NVGcontext *vg = args.vg;
            agmm::panelBase(vg, PD_PANEL_W, PD_PANEL_H, "PATCH DESIGN");
            agmm::bezel(vg, PD_DISP_X, PD_DISP_Y, PD_DISP_W, PD_DISP_H);
            Widget::draw(args);
        }
    };

    struct PdDisplay : TransparentWidget
    {
        PatchDesign *module = nullptr;
        pg::Graph graph;
        std::string cacheKey;
        Style demoStyle;

        // View (used when there is no module, e.g. the module browser) and drag state.
        float demoZoom = 1.f, demoPanX = 0.f, demoPanY = 0.f;
        bool geomDirty = true;
        float minX = 0.f, minY = 0.f, maxX = 1.f, maxY = 1.f; // content bounds
        bool dragging = false;
        int dragNode = -1;
        Vec lastMouse;

        float &zoom() { return module ? module->zoom : demoZoom; }
        float &panX() { return module ? module->panX : demoPanX; }
        float &panY() { return module ? module->panY : demoPanY; }

        static constexpr float MARGIN = 12.f, TOP = 16.f;

        // Scale that makes the whole sketch fit, before the user's zoom.
        float fit() const
        {
            float bw = std::max(1.f, maxX - minX), bh = std::max(1.f, maxY - minY);
            return std::min(1.5f, std::min((box.size.x - 2.f * MARGIN) / bw, (box.size.y - TOP - MARGIN) / bh));
        }
        // Where the sketch is centred for scale S (before the user's pan).
        Vec centreOffset(float S) const
        {
            return Vec((box.size.x - (maxX - minX) * S) * 0.5f - minX * S,
                       TOP + (box.size.y - TOP - MARGIN - (maxY - minY) * S) * 0.5f - minY * S);
        }
        // Sketch -> display: p * S + T.
        void transform(float &S, Vec &T)
        {
            S = fit() * zoom();
            Vec c = centreOffset(S);
            T = Vec(c.x + panX(), c.y + panY());
        }

        // Pointer position in this widget's own coordinates, independent of
        // how far the rack is zoomed.
        Vec localMouse()
        {
            ModuleWidget *mw = getAncestorOfType<ModuleWidget>();
            Vec m = APP->scene->rack->getMousePos();
            return mw ? m.minus(mw->box.pos).minus(box.pos) : m;
        }

        int hitNode(Vec pos)
        {
            float S;
            Vec T;
            transform(S, T);
            float gx = (pos.x - T.x) / S, gy = (pos.y - T.y) / S;
            for (int i = (int)graph.nodes.size() - 1; i >= 0; --i)
            {
                const pg::Node &n = graph.nodes[i];
                if (gx >= n.x && gx <= n.x + n.w && gy >= n.y && gy <= n.y + n.h)
                    return i;
            }
            return -1;
        }

        void onButton(const ButtonEvent &e) override
        {
            // Only the left button is ours; right click still opens the module menu.
            if (module && e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT && !graph.nodes.empty())
            {
                dragNode = hitNode(e.pos);
                dragging = true;
                lastMouse = localMouse();
                e.consume(this);
                return;
            }
            Widget::onButton(e);
        }

        void onDragMove(const DragMoveEvent &e) override
        {
            if (!module || !dragging)
            {
                Widget::onDragMove(e);
                return;
            }
            Vec cur = localMouse();
            Vec d = cur.minus(lastMouse);
            lastMouse = cur;
            if (dragNode >= 0 && dragNode < (int)graph.nodes.size())
            {
                float S;
                Vec T;
                transform(S, T);
                auto &o = module->offsets[graph.nodes[dragNode].id];
                o.first += d.x / S;
                o.second += d.y / S;
                geomDirty = true;
            }
            else
            {
                panX() += d.x;
                panY() += d.y;
            }
        }

        void onDragEnd(const DragEndEvent &e) override
        {
            dragging = false;
            dragNode = -1;
            Widget::onDragEnd(e);
        }

        // Wheel: zoom around the pointer.
        void onHoverScroll(const HoverScrollEvent &e) override
        {
            if (!module || graph.nodes.empty() || e.scrollDelta.y == 0.f)
            {
                Widget::onHoverScroll(e);
                return;
            }
            float S0;
            Vec T0;
            transform(S0, T0);
            float gx = (e.pos.x - T0.x) / S0, gy = (e.pos.y - T0.y) / S0; // sketch point under the pointer

            float z = clamp(zoom() * (e.scrollDelta.y > 0.f ? 1.15f : 1.f / 1.15f), 0.2f, 8.f);
            float S1 = fit() * z;
            Vec c = centreOffset(S1);
            zoom() = z;
            panX() = e.pos.x - gx * S1 - c.x;
            panY() = e.pos.y - gy * S1 - c.y;
            e.consume(this);
        }

        // Applies the user's drag offsets, routes the arrows and measures the sketch.
        void updateGeometry()
        {
            if (!geomDirty)
                return;
            geomDirty = false;
            for (pg::Node &n : graph.nodes)
            {
                float dx = 0.f, dy = 0.f;
                if (module)
                {
                    auto it = module->offsets.find(n.id);
                    if (it != module->offsets.end())
                    {
                        dx = it->second.first;
                        dy = it->second.second;
                    }
                }
                n.x = n.baseX + dx;
                n.y = n.baseY + dy;
                n.moved = dx != 0.f || dy != 0.f;
            }
            graph.route(style().direction == 0);
            graph.bounds(minX, minY, maxX, maxY);
        }

        PdDisplay(PatchDesign *m) : module(m)
        {
            box.pos = Vec(PD_DISP_X, PD_DISP_Y);
            box.size = Vec(PD_DISP_W, PD_DISP_H);
        }

        const Style &style() const { return module ? module->style : demoStyle; }

        // Reads the patch from the engine: modules joined by cables.
        void collect(pg::Graph &g) const
        {
            struct Link
            {
                int64_t out, in;
            };
            std::vector<Link> links;
            std::map<int64_t, engine::Module *> mods;
            for (int64_t id : APP->engine->getCableIds())
            {
                engine::Cable *c = APP->engine->getCable(id);
                if (!c || !c->outputModule || !c->inputModule || c->outputModule == c->inputModule)
                    continue;
                mods[c->outputModule->id] = c->outputModule;
                mods[c->inputModule->id] = c->inputModule;
                links.push_back({c->outputModule->id, c->inputModule->id});
            }
            for (auto &kv : mods)
            {
                engine::Module *m = kv.second;
                std::string name = m->model ? m->model->name : "?";
                std::string brand = (m->model && m->model->plugin) ? m->model->plugin->slug : "";
                g.addNode(kv.first, name, brand);
            }
            g.sortNodes();
            for (const Link &l : links)
                g.connect(l.out, l.in);
        }

        static void demo(pg::Graph &g)
        {
            g.addNode(1, "LFO", "demo");
            g.addNode(2, "VCO", "demo");
            g.addNode(3, "VCF", "demo");
            g.addNode(4, "VCA", "demo");
            g.addNode(5, "Reverb", "demo");
            g.connect(1, 3);
            g.connect(2, 3);
            g.connect(3, 4);
            g.connect(4, 5);
        }

        // Rebuilds the diagram only when the patch structure or style changed.
        void refresh(NVGcontext *vg)
        {
            pg::Graph fresh;
            if (module)
                collect(fresh);
            else
                demo(fresh);

            const Style &st = style();
            std::string key = fresh.signature() + "#" + std::to_string(st.direction) + "," + std::to_string(st.textSize);
            if (key == cacheKey)
            {
                updateGeometry();
                return;
            }
            cacheKey = key;
            graph = fresh;
            geomDirty = true;

            agmm::setFont(vg);
            nvgTextLetterSpacing(vg, 0.5f);
            nvgFontSize(vg, TEXT_SIZES[st.textSize]);
            for (pg::Node &n : graph.nodes)
            {
                float b[4];
                nvgTextBounds(vg, 0.f, 0.f, n.name.c_str(), nullptr, b);
                n.w = std::max(48.f, b[2] - b[0] + 28.f);
                n.h = TEXT_SIZES[st.textSize] * 2.1f;
            }
            graph.layout(st.direction == 0, 64.f, 20.f);
            updateGeometry();
        }

        void drawLayer(const DrawArgs &args, int layer) override
        {
            if (layer == 1)
            {
                NVGcontext *vg = args.vg;
                const Style &st = style();

                nvgSave(vg);
                nvgBeginPath(vg);
                nvgRoundedRect(vg, 0.f, 0.f, box.size.x, box.size.y, 3.f);
                NVGcolor bg = bgPresets()[st.bg].color;
                nvgFillColor(vg, bg.a > 0.f ? bg : nvgRGB(0x05, 0x08, 0x0c));
                nvgFill(vg);
                nvgScissor(vg, 0.f, 0.f, box.size.x, box.size.y);

                refresh(vg);
                if (graph.nodes.empty())
                {
                    agmm::text(vg, box.size.x * 0.5f, box.size.y * 0.5f, "CONNECT SOME MODULES WITH CABLES", 8.f,
                               luminance(bg) > 0.5f ? nvgRGB(60, 60, 60) : agmm::dim(), agmm::ALIGN_C, 1.f);
                }
                else
                {
                    // Header readouts, like the other AGMM displays.
                    int cables = 0;
                    for (const pg::Edge &e : graph.edges)
                        cables += e.count;
                    char buf[32];
                    NVGcolor info = luminance(bg) > 0.5f ? nvgRGB(60, 60, 60) : agmm::accent();
                    snprintf(buf, sizeof(buf), "%d MODULES", (int)graph.nodes.size());
                    agmm::text(vg, 8.f, 8.f, buf, 7.f, info, agmm::ALIGN_L, 0.5f);
                    snprintf(buf, sizeof(buf), "%d CABLES", cables);
                    agmm::text(vg, box.size.x - 8.f, 8.f, buf, 7.f, info, agmm::ALIGN_R, 0.5f);

                    float S;
                    Vec T;
                    transform(S, T);
                    nvgScissor(vg, 0.f, TOP - 2.f, box.size.x, box.size.y - TOP + 2.f); // keep the header readable
                    nvgTranslate(vg, T.x, T.y);
                    nvgScale(vg, S, S);
                    drawDiagram(vg, graph, st);
                }
                nvgRestore(vg);
            }
            Widget::drawLayer(args, layer);
        }

#ifdef PD_HAVE_PNG_EXPORT
        // Renders the current diagram into an off-screen framebuffer and
        // writes it to `path`.
        bool renderPng(const std::string &path)
        {
            NVGcontext *vg = APP->window->vg;
            if (!vg)
                return false;
            refresh(vg);
            if (graph.nodes.empty())
                return false;

            const Style &st = style();
            const float margin = 24.f;
            float baseW = (maxX - minX) + 2.f * margin, baseH = (maxY - minY) + 2.f * margin;
            float k = (float)PNG_SCALES[st.pngScale];
            k = std::min(k, 4096.f / std::max(baseW, baseH)); // stay within texture limits
            int w = std::max(1, (int)std::ceil(baseW * k)), h = std::max(1, (int)std::ceil(baseH * k));

            NVGLUframebuffer *fb = nvgluCreateFramebuffer(vg, w, h, 0);
            if (!fb)
                return false;
            nvgluBindFramebuffer(fb);
            pdGlViewport(0, 0, w, h);
            pdGlClearColor(0.f, 0.f, 0.f, 0.f);
            pdGlClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);

            nvgBeginFrame(vg, (float)w, (float)h, 1.f);
            NVGcolor bg = bgPresets()[st.bg].color;
            if (bg.a > 0.f)
            {
                nvgBeginPath(vg);
                nvgRect(vg, 0.f, 0.f, (float)w, (float)h);
                nvgFillColor(vg, bg);
                nvgFill(vg);
            }
            nvgScale(vg, k, k);
            nvgTranslate(vg, margin - minX, margin - minY);
            drawDiagram(vg, graph, st);
            nvgEndFrame(vg);

            std::vector<uint8_t> raw((size_t)w * h * 4), img((size_t)w * h * 4);
            pdGlReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, raw.data());
            nvgluBindFramebuffer(nullptr);
            nvgluDeleteFramebuffer(fb);

            // OpenGL rows run bottom to top, and the colours are premultiplied.
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                {
                    const uint8_t *s = &raw[((size_t)(h - 1 - y) * w + x) * 4];
                    uint8_t *d = &img[((size_t)y * w + x) * 4];
                    int a = s[3];
                    for (int c = 0; c < 3; ++c)
                        d[c] = a ? (uint8_t)std::min(255, s[c] * 255 / a) : 0;
                    d[3] = (uint8_t)a;
                }
            return pg::writePng(path, w, h, img.data());
        }
#endif

        void savePng()
        {
#ifdef PD_HAVE_PNG_EXPORT
            std::string dir = asset::user("");
            osdialog_filters *filters = osdialog_filters_parse("PNG:png");
            char *p = osdialog_file(OSDIALOG_SAVE, dir.c_str(), "PatchDesign.png", filters);
            osdialog_filters_free(filters);
            if (!p)
                return;
            std::string path = p;
            std::free(p);
            if (path.size() < 4 || path.substr(path.size() - 4) != ".png")
                path += ".png";
            if (!renderPng(path))
                osdialog_message(OSDIALOG_WARNING, OSDIALOG_OK, "Could not save the PNG (no cables, or the file is not writable).");
#endif
        }
    };
} // namespace

// ============================================================================
// Widget
// ============================================================================
struct PatchDesignWidget : ModuleWidget
{
    PdDisplay *display = nullptr;

    PatchDesignWidget(PatchDesign *module)
    {
        setModule(module);
        box.size = Vec(PD_PANEL_W, PD_PANEL_H);

        addChild(new PdPanelBackground());

        addChild(createWidget<ScrewSilver>(Vec(RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewSilver>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewSilver>(Vec(RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));
        addChild(createWidget<ScrewSilver>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));

        display = new PdDisplay(module);
        addChild(display);
    }

    // Menu item that picks one entry of a preset list.
    static MenuItem *presetMenu(const char *title, const std::vector<Preset> &presets, int &field)
    {
        return createIndexSubmenuItem(
            title, labelsOf(presets),
            [&field]() -> size_t
            { return (size_t)field; },
            [&field](size_t i)
            { field = (int)i; });
    }

    static MenuItem *listMenu(const char *title, std::vector<std::string> labels, int &field)
    {
        return createIndexSubmenuItem(
            title, labels,
            [&field]() -> size_t
            { return (size_t)field; },
            [&field](size_t i)
            { field = (int)i; });
    }

    void appendContextMenu(Menu *menu) override
    {

        PatchDesign *module = dynamic_cast<PatchDesign *>(this->module);
        if (!module)
            return;
        PdDisplay *disp = display;

        menu->addChild(new MenuSeparator);
        menu->addChild(createMenuLabel("Patch design"));

#ifdef PD_HAVE_PNG_EXPORT
        menu->addChild(createMenuItem("Save diagram as PNG...", "", [disp]()
                                      { disp->savePng(); }));
        menu->addChild(listMenu("PNG size", {"1x", "2x", "4x"}, module->style.pngScale));
#else
        menu->addChild(createMenuLabel("PNG export unavailable in this build"));
#endif

        menu->addChild(createSubmenuItem("Colors", "", [module](Menu *sub)
                                         {
            sub->addChild(presetMenu("Background", bgPresets(), module->style.bg));
            sub->addChild(presetMenu("Modules", fillPresets(), module->style.fill));
            sub->addChild(presetMenu("Module outline", outlinePresets(), module->style.outline));
            sub->addChild(presetMenu("Module text", textPresets(), module->style.text));
            sub->addChild(presetMenu("Arrows", arrowPresets(), module->style.arrow)); }));

        menu->addChild(createSubmenuItem("Layout", "", [module](Menu *sub)
                                         {
            sub->addChild(listMenu("Direction", {"Left to right", "Top to bottom"}, module->style.direction));
            sub->addChild(listMenu("Arrow shape", {"Straight", "Curved"}, module->style.curved));
            sub->addChild(listMenu("Text size", {"Small", "Medium", "Large"}, module->style.textSize));
            sub->addChild(listMenu("Line width", {"Thin", "Normal", "Thick"}, module->style.lineWidth)); }));

        menu->addChild(createMenuItem("Reset view (zoom and pan)", "", [module]()
                                      { module->zoom = 1.f; module->panX = module->panY = 0.f; }));
        menu->addChild(createMenuItem("Reset module positions", "", [module, disp]()
                                      { module->offsets.clear(); disp->geomDirty = true; }));
        menu->addChild(createMenuItem("Reset style", "", [module]()
                                      { module->style = Style(); }));

        menu->addChild(new MenuSeparator);
        agmm::addYouTubeLink(menu); // adds "Visit my youtube channel!"
        agmm::addGitLink(menu); // adds "Visit my git repo!"
    }
};

Model *modelPatchDesign = createModel<PatchDesign, PatchDesignWidget>("PatchDesign");