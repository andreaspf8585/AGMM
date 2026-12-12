#include "YouTubeLoad.hpp"
#include "GitLoad.hpp"
#include "plugin.hpp"
#include "agmm_ui.hpp"
#include "PatchGraph.hpp"
#include <osdialog.h>
#include <cctype>
#include <functional>
#include <map>
#include <memory>
#include <set>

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
// Five diagram styles (right click -> Diagram style):
//  * Freeform sketch (default): a miniature patch canvas. You build the diagram
//    yourself, it is not connected to the real patch. Blocks are rounded
//    rectangles with input sockets on the left and output sockets on the right;
//    cables join sockets and are AUDIO (orange, thick), CV (blue) or GATE (green,
//    dashed). Cables are routed orthogonally around the blocks and avoid crossing
//    each other. Feedback loops and branching are supported.
//  * Layered, star topology, circuit board and tree: live diagrams of the real
//    patch, laid out automatically (every module with a cable, one arrow per
//    pair of modules).
//
// Freeform sketch, mouse: drag a block to move it (snaps to a grid), drag from a
// socket onto a socket of the other kind to make a cable, drag the background to
// pan, wheel to zoom around the pointer. Right click a block, socket or cable for
// its menu (rename, add / delete sockets, colour, cable type, delete); right click
// the background for the module menu, whose Sketch entry adds blocks at that spot,
// imports the real patch, loads an example and so on. Clicking AUDIO / CV / GATE in
// the header chooses the type of the next cable. Every edit can be undone.
//
// The layered diagram is laid out in layers (sources on the left or top, outputs on
// the right or bottom). Feedback cables are drawn but do not create layers.
// It is rebuilt whenever a cable or module is added, removed or renamed.
//
// Cables are orthogonal lines with rounded corners. The order of modules is
// optimised to minimise crossings, every cable gets its own channel in the gap
// between two layers, and cables that share a side of a module are spread
// along it, so lines rarely cross or overlap.
//
// Mouse: drag a module to move it, drag the background to move the whole
// sketch, wheel to zoom (around the pointer). Positions and view are saved
// with the patch.
//
// Right click menu: save PNG, PNG size, colours (background, modules, outline,
// text, arrows), layout (direction, corners, text size, line width) and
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
            {"Transparent (PNG)", nvgRGBA(0, 0, 0, 0)}, {"PCB green", nvgRGB(0x0b, 0x2a, 0x20)}};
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
            {"Gray", agmm::dim()}, {"Copper", nvgRGB(0xe0, 0xa0, 0x58)}};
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
        int shape = 0;     // 0 freeform sketch, 1 layered, 2 star topology, 3 circuit board, 4 tree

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
            cl(shape, 5);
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
            json_object_set_new(j, "shape", json_integer(shape));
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
            get("shape", shape);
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

    // The circuit style defaults to a green board with copper traces, unless
    // the user picked a background / arrow colour of their own.
    NVGcolor bgOf(const Style &st)
    {
        return (st.shape == 3 && st.bg == 0) ? nvgRGB(0x0b, 0x2a, 0x20) : bgPresets()[st.bg].color;
    }

    NVGcolor arrowOf(const Style &st)
    {
        return (st.shape == 3 && st.arrow == 0) ? nvgRGB(0xe0, 0xa0, 0x58) : arrowPresets()[st.arrow].color;
    }

    // ------------------------------------------------------------------
    // Drawing (used by both the screen and the PNG export)
    // ------------------------------------------------------------------
    // Strokes a polyline with rounded corners.
    void roundedPolyline(NVGcontext *vg, const std::vector<pg::P2> &v, float r)
    {
        nvgMoveTo(vg, v[0].x, v[0].y);
        for (size_t i = 1; i + 1 < v.size(); ++i)
        {
            const pg::P2 &p = v[i], &a = v[i - 1], &b = v[i + 1];
            float la = std::hypot(p.x - a.x, p.y - a.y), lb = std::hypot(b.x - p.x, b.y - p.y);
            float rr = std::min(r, 0.5f * std::min(la, lb));
            if (rr > 0.5f)
                nvgArcTo(vg, p.x, p.y, b.x, b.y, rr);
            else
                nvgLineTo(vg, p.x, p.y);
        }
        nvgLineTo(vg, v.back().x, v.back().y);
    }

    // Highlight for the block whose real Rack module is under the mouse: a soft
    // glow and a thick bright outline around the block.
    void drawHotFrame(NVGcontext *vg, float x, float y, float w, float h, float r)
    {
        nvgBeginPath(vg);
        nvgRoundedRect(vg, x - 2.f, y - 2.f, w + 4.f, h + 4.f, r + 2.f);
        nvgStrokeColor(vg, nvgRGBAf(1.f, 0.85f, 0.2f, 0.28f));
        nvgStrokeWidth(vg, 8.f);
        nvgStroke(vg);
        nvgBeginPath(vg);
        nvgRoundedRect(vg, x, y, w, h, r);
        nvgStrokeColor(vg, nvgRGB(0xff, 0xd8, 0x33));
        nvgStrokeWidth(vg, 3.2f);
        nvgStroke(vg);
    }

    // Text drawn twice, half a unit apart, which looks bold.
    void boldText(NVGcontext *vg, float x, float y, const char *s)
    {
        nvgText(vg, x - 0.45f, y, s, nullptr);
        nvgText(vg, x + 0.45f, y, s, nullptr);
    }

    // Strokes a polyline with 45 degree cut corners (PCB traces).
    void chamferPolyline(NVGcontext *vg, const std::vector<pg::P2> &v, float c)
    {
        nvgMoveTo(vg, v[0].x, v[0].y);
        for (size_t i = 1; i + 1 < v.size(); ++i)
        {
            const pg::P2 &p = v[i], &a = v[i - 1], &b = v[i + 1];
            float la = std::hypot(p.x - a.x, p.y - a.y), lb = std::hypot(b.x - p.x, b.y - p.y);
            float cc = std::min(c, 0.5f * std::min(la, lb));
            if (cc > 0.5f)
            {
                nvgLineTo(vg, p.x - (p.x - a.x) / la * cc, p.y - (p.y - a.y) / la * cc);
                nvgLineTo(vg, p.x + (b.x - p.x) / lb * cc, p.y + (b.y - p.y) / lb * cc);
            }
            else
                nvgLineTo(vg, p.x, p.y);
        }
        nvgLineTo(vg, v.back().x, v.back().y);
    }

    // Dashed polyline with sharp corners (cables outside the tree).
    void dashedPolyline(NVGcontext *vg, const std::vector<pg::P2> &v, float on, float off)
    {
        float left = on;
        bool draw = true;
        for (size_t i = 0; i + 1 < v.size(); ++i)
        {
            float len = std::hypot(v[i + 1].x - v[i].x, v[i + 1].y - v[i].y);
            if (len < 1e-4f)
                continue;
            float ux = (v[i + 1].x - v[i].x) / len, uy = (v[i + 1].y - v[i].y) / len, t = 0.f;
            while (t < len)
            {
                float step = std::min(left, len - t);
                if (draw)
                {
                    nvgMoveTo(vg, v[i].x + ux * t, v[i].y + uy * t);
                    nvgLineTo(vg, v[i].x + ux * (t + step), v[i].y + uy * (t + step));
                }
                t += step;
                left -= step;
                if (left <= 1e-4f)
                {
                    draw = !draw;
                    left = draw ? on : off;
                }
            }
        }
    }

    // Point at half the length of a polyline.
    pg::P2 polylineMid(const std::vector<pg::P2> &v)
    {
        float total = 0.f;
        for (size_t i = 0; i + 1 < v.size(); ++i)
            total += std::hypot(v[i + 1].x - v[i].x, v[i + 1].y - v[i].y);
        float want = total * 0.5f;
        for (size_t i = 0; i + 1 < v.size(); ++i)
        {
            float l = std::hypot(v[i + 1].x - v[i].x, v[i + 1].y - v[i].y);
            if (want <= l && l > 0.f)
            {
                float t = want / l;
                return pg::P2(v[i].x + (v[i + 1].x - v[i].x) * t, v[i].y + (v[i + 1].y - v[i].y) * t);
            }
            want -= l;
        }
        return v.back();
    }

    // Draws the whole diagram in layout units with its top-left at the origin.
    // Styles: 0 layered, 1 star and 3 tree (rounded or sharp orthogonal cables;
    // the tree draws its non-tree cables dashed), 2 circuit board (chip-like
    // modules with pins, copper traces with 45 degree corners and solder pads).
    void drawDiagram(NVGcontext *vg, const pg::Graph &g, const Style &st, int64_t hotId = 0)
    {
        const bool circuit = st.shape == 3;
        const float lw = LINE_WIDTHS[st.lineWidth];
        const float fs = TEXT_SIZES[st.textSize];
        const NVGcolor arrowCol = arrowOf(st);
        const float head = 4.5f + 2.f * lw;
        const float radius = st.curved ? 9.f : 0.f;
        const float pin = circuit ? 6.f : 0.f; // pin length
        const NVGcolor bgc = bgOf(st);

        agmm::setFont(vg);
        nvgTextLetterSpacing(vg, 0.5f); // other widgets may have left a different spacing

        // Arrows first, so the modules sit on top of them.
        for (const pg::Edge &e : g.edges)
        {
            if (e.path.size() < 2)
                continue;
            const pg::P2 dir(-e.n1.x, -e.n1.y); // the last segment arrives along this direction
            const pg::P2 p0(e.p0.x + e.n0.x * pin, e.p0.y + e.n0.y * pin);
            const pg::P2 tip(e.p1.x + e.n1.x * pin, e.p1.y + e.n1.y * pin);

            std::vector<pg::P2> path = e.path;
            path.front() = p0;
            path.back() = pg::P2(tip.x - dir.x * head, tip.y - dir.y * head);

            nvgBeginPath(vg);
            if (e.soft)
                dashedPolyline(vg, path, 5.f, 4.f);
            else if (circuit)
                chamferPolyline(vg, path, 8.f);
            else
                roundedPolyline(vg, path, radius);
            nvgStrokeColor(vg, arrowCol);
            nvgStrokeWidth(vg, circuit ? lw * 1.2f : lw);
            nvgLineCap(vg, circuit ? NVG_BUTT : NVG_ROUND);
            nvgLineJoin(vg, circuit ? NVG_MITER : NVG_ROUND);
            nvgStroke(vg);

            if (circuit)
            {
                // Solder pad where the trace starts.
                nvgBeginPath(vg);
                nvgCircle(vg, p0.x, p0.y, lw + 2.2f);
                nvgFillColor(vg, arrowCol);
                nvgFill(vg);
                nvgBeginPath(vg);
                nvgCircle(vg, p0.x, p0.y, lw * 0.8f);
                nvgFillColor(vg, bgc.a > 0.f ? bgc : nvgRGB(0x14, 0x16, 0x1a));
                nvgFill(vg);
            }
            else
            {
                // Dot where the cable leaves the module.
                nvgBeginPath(vg);
                nvgCircle(vg, p0.x, p0.y, lw + 1.3f);
                nvgFillColor(vg, arrowCol);
                nvgFill(vg);
            }

            // Arrow head.
            const pg::P2 end = path.back();
            nvgBeginPath(vg);
            nvgMoveTo(vg, tip.x, tip.y);
            nvgLineTo(vg, end.x - dir.y * head * 0.5f, end.y + dir.x * head * 0.5f);
            nvgLineTo(vg, end.x + dir.y * head * 0.5f, end.y - dir.x * head * 0.5f);
            nvgClosePath(vg);
            nvgFillColor(vg, arrowCol);
            nvgFill(vg);

            // "xN" when several cables run between the same two modules.
            if (e.count > 1)
            {
                pg::P2 mid = polylineMid(e.path);
                char buf[16];
                snprintf(buf, sizeof(buf), "x%d", e.count);
                nvgFontSize(vg, fs * 0.72f);
                nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
                nvgBeginPath(vg);
                nvgRoundedRect(vg, mid.x - 11.f, mid.y - 7.5f, 22.f, 15.f, circuit ? 2.f : 7.5f);
                nvgFillColor(vg, bgc.a > 0.f ? bgc : nvgRGB(0x14, 0x16, 0x1a));
                nvgFill(vg);
                nvgStrokeColor(vg, arrowCol);
                nvgStrokeWidth(vg, 1.f);
                nvgStroke(vg);
                nvgFillColor(vg, arrowCol);
                nvgText(vg, mid.x, mid.y, buf, nullptr);
            }
        }

        // Circuit: metal pins at every cable end, drawn under the chip bodies.
        if (circuit)
        {
            nvgBeginPath(vg);
            for (const pg::Edge &e : g.edges)
            {
                const pg::P2 ps[2] = {e.p0, e.p1}, ns[2] = {e.n0, e.n1};
                for (int k = 0; k < 2; ++k)
                {
                    const float hw = 2.2f; // half width
                    const pg::P2 &p = ps[k], &nn = ns[k];
                    // Rectangle from the module edge out to the pin tip.
                    float ax = p.x - nn.y * hw, ay = p.y + nn.x * hw;
                    float bx = p.x + nn.y * hw, by = p.y - nn.x * hw;
                    nvgMoveTo(vg, ax, ay);
                    nvgLineTo(vg, bx, by);
                    nvgLineTo(vg, bx + nn.x * pin, by + nn.y * pin);
                    nvgLineTo(vg, ax + nn.x * pin, ay + nn.y * pin);
                    nvgClosePath(vg);
                }
            }
            nvgFillColor(vg, nvgRGB(0xc9, 0xcf, 0xd8));
            nvgFill(vg);
        }

        // Modules: soft shadow, light vertical gradient, thin outline, name and brand.
        for (const pg::Node &n : g.nodes)
        {
            NVGcolor fill = fillFor(st, n);
            const bool hot = hotId > 0 && n.id == hotId;
            const float rr = circuit ? 3.f : 7.f;

            if (!circuit)
            {
                NVGpaint sh = nvgBoxGradient(vg, n.x, n.y + 2.f, n.w, n.h, 8.f, 9.f, nvgRGBA(0, 0, 0, 90), nvgRGBA(0, 0, 0, 0));
                nvgBeginPath(vg);
                nvgRect(vg, n.x - 12.f, n.y - 10.f, n.w + 24.f, n.h + 28.f);
                nvgFillPaint(vg, sh);
                nvgFill(vg);
            }

            nvgBeginPath(vg);
            nvgRoundedRect(vg, n.x, n.y, n.w, n.h, rr);
            nvgFillPaint(vg, nvgLinearGradient(vg, n.x, n.y, n.x, n.y + n.h,
                                               nvgLerpRGBA(fill, nvgRGB(255, 255, 255), 0.12f), fill));
            nvgFill(vg);
            NVGcolor oc = outlineFor(st, fill);
            if (oc.a > 0.f)
            {
                nvgStrokeColor(vg, oc);
                nvgStrokeWidth(vg, std::min(lw, 1.5f));
                nvgStroke(vg);
            }
            if (circuit)
            {
                // Pin 1 notch of the chip.
                nvgBeginPath(vg);
                nvgArc(vg, n.x + n.w * 0.5f, n.y, 3.5f, 0.f, 3.1415927f, NVG_CW);
                nvgStrokeColor(vg, oc.a > 0.f ? oc : nvgRGBA(255, 255, 255, 120));
                nvgStrokeWidth(vg, 1.f);
                nvgStroke(vg);
            }

            if (hot)
                drawHotFrame(vg, n.x, n.y, n.w, n.h, rr);

            NVGcolor tc = textFor(st, fill);
            const bool hasBrand = !n.brand.empty();
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgFontSize(vg, fs);
            nvgFillColor(vg, tc);
            if (hot)
                boldText(vg, n.x + n.w * 0.5f, n.y + n.h * (hasBrand ? 0.38f : 0.5f), n.name.c_str());
            else
                nvgText(vg, n.x + n.w * 0.5f, n.y + n.h * (hasBrand ? 0.38f : 0.5f), n.name.c_str(), nullptr);
            if (hasBrand)
            {
                nvgFontSize(vg, fs * 0.66f);
                nvgFillColor(vg, nvgRGBAf(tc.r, tc.g, tc.b, 0.62f));
                nvgText(vg, n.x + n.w * 0.5f, n.y + n.h * 0.75f, n.brand.c_str(), nullptr);
            }
        }
    }
    // ------------------------------------------------------------------
    // Freeform sketch canvas: cable colours and drawing
    // ------------------------------------------------------------------
    NVGcolor cableColor(int type)
    {
        switch (type)
        {
        case 1:
            return nvgRGB(0x4c, 0xc9, 0xf0); // CV
        case 2:
            return nvgRGB(0xa3, 0xe6, 0x35); // gate
        default:
            return nvgRGB(0xff, 0x8a, 0x4c); // audio
        }
    }
    const char *CABLE_NAMES[3] = {"AUDIO", "CV", "GATE"};

    // What the screen adds on top of the saved sketch: grid, the cable being
    // dragged, the socket it would snap to and the block being moved.
    struct SketchOverlay
    {
        bool grid = false;
        float vx0 = 0.f, vy0 = 0.f, vx1 = 0.f, vy1 = 0.f, zoom = 1.f; // visible canvas area
        bool preview = false;
        pg::P2 from, to;
        int type = 0;
        bool fromOut = true;
        int64_t hoverNode = 0;
        bool hoverOut = false;
        int hoverIdx = -1;
        int64_t activeNode = 0;
        int64_t hotModule = 0; // Rack module under the mouse: imported blocks of it are highlighted
    };

    NVGcolor sketchFill(const Style &st, const pg::SkNode &n)
    {
        if (n.color > 0 && n.color < (int)fillPresets().size())
            return fillPresets()[n.color].color;
        if (st.fill > 0)
            return fillPresets()[st.fill].color;
        return nvgHSL(0.58f, 0.30f, 0.30f);
    }

    // Draws blocks, sockets and cables of the sketch in canvas units.
    // Audio cables are thick, CV normal, gate dashed, so the types also differ
    // without colour.
    void drawSketch(NVGcontext *vg, const pg::Sketch &sk, const Style &st, const SketchOverlay &ov)
    {
        const float lw = LINE_WIDTHS[st.lineWidth];
        const float fs = TEXT_SIZES[st.textSize];
        const float ls = std::max(8.5f, fs * 0.78f);
        const NVGcolor bgc = bgOf(st);
        const NVGcolor bgFill = bgc.a > 0.f ? bgc : nvgRGB(0x14, 0x16, 0x1a);
        const float radius = st.curved ? 9.f : 0.f;

        agmm::setFont(vg);
        nvgTextLetterSpacing(vg, 0.5f);

        // Grid dots every 20 units.
        if (ov.grid && ov.zoom * 20.f >= 7.f)
        {
            nvgBeginPath(vg);
            for (float x = std::floor(ov.vx0 / 20.f) * 20.f; x <= ov.vx1; x += 20.f)
                for (float y = std::floor(ov.vy0 / 20.f) * 20.f; y <= ov.vy1; y += 20.f)
                    nvgRect(vg, x - 0.6f, y - 0.6f, 1.2f, 1.2f);
            nvgFillColor(vg, luminance(bgFill) > 0.5f ? nvgRGBA(0, 0, 0, 40) : nvgRGBA(255, 255, 255, 30));
            nvgFill(vg);
        }

        // Cables.
        for (const pg::SkCable &c : sk.cables)
        {
            if (c.path.size() < 2)
                continue;
            const NVGcolor col = cableColor(c.type);
            nvgBeginPath(vg);
            if (c.type == 2)
                dashedPolyline(vg, c.path, 6.f, 4.f);
            else
                roundedPolyline(vg, c.path, radius);
            nvgStrokeColor(vg, col);
            nvgStrokeWidth(vg, c.type == 0 ? lw * 1.5f : lw * 1.1f);
            nvgLineCap(vg, c.type == 2 ? NVG_BUTT : NVG_ROUND);
            nvgLineJoin(vg, NVG_ROUND);
            nvgStroke(vg);

            // Arrow head just before the input socket (cables arrive from the left).
            const pg::P2 e = c.path.back();
            const float tipX = e.x - 5.5f, hb = 6.f, hw = 3.f;
            nvgBeginPath(vg);
            nvgMoveTo(vg, tipX, e.y);
            nvgLineTo(vg, tipX - hb, e.y - hw);
            nvgLineTo(vg, tipX - hb, e.y + hw);
            nvgClosePath(vg);
            nvgFillColor(vg, col);
            nvgFill(vg);
        }
        // Dots where cables from one output split up.
        {
            std::vector<pg::P2> js = sk.junctions();
            nvgBeginPath(vg);
            for (const pg::P2 &p : js)
                nvgCircle(vg, p.x, p.y, 2.8f);
            nvgFillColor(vg, nvgRGB(0xf2, 0xf2, 0xf2));
            nvgFill(vg);
        }

        // Blocks.
        for (const pg::SkNode &n : sk.nodes)
        {
            const NVGcolor fill = sketchFill(st, n);
            const NVGcolor oc = outlineFor(st, fill);
            const NVGcolor tc = textFor(st, fill);
            const bool active = ov.activeNode == n.id;
            const bool hot = ov.hotModule > 0 && n.moduleId == ov.hotModule;

            NVGpaint sh = nvgBoxGradient(vg, n.x, n.y + 2.f, n.w, n.h, 8.f, 9.f, nvgRGBA(0, 0, 0, 90), nvgRGBA(0, 0, 0, 0));
            nvgBeginPath(vg);
            nvgRect(vg, n.x - 12.f, n.y - 10.f, n.w + 24.f, n.h + 28.f);
            nvgFillPaint(vg, sh);
            nvgFill(vg);

            nvgBeginPath(vg);
            nvgRoundedRect(vg, n.x, n.y, n.w, n.h, 7.f);
            nvgFillPaint(vg, nvgLinearGradient(vg, n.x, n.y, n.x, n.y + n.h,
                                               nvgLerpRGBA(fill, nvgRGB(255, 255, 255), 0.12f), fill));
            nvgFill(vg);
            if (active || oc.a > 0.f)
            {
                nvgStrokeColor(vg, active ? agmm::accent() : oc);
                nvgStrokeWidth(vg, active ? 2.f : std::min(lw, 1.5f));
                nvgStroke(vg);
            }

            if (hot)
                drawHotFrame(vg, n.x, n.y, n.w, n.h, 7.f);

            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgFontSize(vg, fs);
            nvgFillColor(vg, tc);
            if (hot)
                boldText(vg, n.x + n.w * 0.5f, n.y + 15.f, n.name.c_str());
            else
                nvgText(vg, n.x + n.w * 0.5f, n.y + 15.f, n.name.c_str(), nullptr);

            if (pg::Sketch::rows(n) > 0)
            {
                nvgBeginPath(vg);
                nvgMoveTo(vg, n.x + 8.f, n.y + 30.f);
                nvgLineTo(vg, n.x + n.w - 8.f, n.y + 30.f);
                nvgStrokeColor(vg, nvgRGBAf(tc.r, tc.g, tc.b, 0.18f));
                nvgStrokeWidth(vg, 1.f);
                nvgStroke(vg);
            }

            for (int pass = 0; pass < 2; ++pass)
            {
                const bool out = pass == 1;
                const std::vector<std::string> &labels = out ? n.outs : n.ins;
                for (int k = 0; k < (int)labels.size(); ++k)
                {
                    const pg::P2 p = sk.socketPos(n, out, k);
                    int type = 0;
                    const bool used = sk.socketUsed(n.id, out, k, &type);
                    const bool hover = ov.hoverIdx == k && ov.hoverOut == out && ov.hoverNode == n.id;

                    nvgFontSize(vg, ls);
                    nvgTextAlign(vg, (out ? NVG_ALIGN_RIGHT : NVG_ALIGN_LEFT) | NVG_ALIGN_MIDDLE);
                    nvgFillColor(vg, nvgRGBAf(tc.r, tc.g, tc.b, 0.85f));
                    nvgText(vg, p.x + (out ? -10.f : 10.f), p.y, labels[k].c_str(), nullptr);

                    nvgBeginPath(vg);
                    nvgCircle(vg, p.x, p.y, 4.6f);
                    if (used)
                        nvgFillColor(vg, cableColor(type));
                    else
                        nvgFillColor(vg, out ? nvgRGBAf(tc.r, tc.g, tc.b, 0.9f) : bgFill); // outputs solid, inputs hollow
                    nvgFill(vg);
                    nvgStrokeColor(vg, nvgRGBAf(tc.r, tc.g, tc.b, 0.9f));
                    nvgStrokeWidth(vg, 1.2f);
                    nvgStroke(vg);

                    if (hover)
                    {
                        nvgBeginPath(vg);
                        nvgCircle(vg, p.x, p.y, 8.f);
                        nvgStrokeColor(vg, agmm::accent());
                        nvgStrokeWidth(vg, 1.6f);
                        nvgStroke(vg);
                    }
                }
            }
        }

        // The cable that is being dragged out of a socket.
        if (ov.preview)
        {
            NVGcolor col = cableColor(ov.type);
            col.a = 0.8f;
            const pg::P2 a = ov.fromOut ? ov.from : ov.to, b = ov.fromOut ? ov.to : ov.from; // always output -> input
            std::vector<pg::P2> p;
            const float mx = (a.x + b.x) * 0.5f;
            p.push_back(a);
            p.push_back(pg::P2(mx, a.y));
            p.push_back(pg::P2(mx, b.y));
            p.push_back(b);
            nvgBeginPath(vg);
            roundedPolyline(vg, p, radius);
            nvgStrokeColor(vg, col);
            nvgStrokeWidth(vg, lw * 1.3f);
            nvgLineCap(vg, NVG_ROUND);
            nvgLineJoin(vg, NVG_ROUND);
            nvgStroke(vg);
        }
    }

    // ------------------------------------------------------------------
    // Sketch helpers: save / load, starter blocks, example, import heuristics
    // ------------------------------------------------------------------
    json_t *sketchToJson(const pg::Sketch &sk)
    {
        json_t *j = json_object();
        json_object_set_new(j, "nextId", json_integer((json_int_t)sk.nextId));
        json_t *na = json_array();
        for (const pg::SkNode &n : sk.nodes)
        {
            json_t *o = json_object();
            json_object_set_new(o, "id", json_integer((json_int_t)n.id));
            json_object_set_new(o, "name", json_string(n.name.c_str()));
            json_object_set_new(o, "x", json_real(n.x));
            json_object_set_new(o, "y", json_real(n.y));
            json_object_set_new(o, "color", json_integer(n.color));
            json_object_set_new(o, "moduleId", json_integer((json_int_t)n.moduleId));
            json_t *ins = json_array(), *outs = json_array();
            for (const std::string &s : n.ins)
                json_array_append_new(ins, json_string(s.c_str()));
            for (const std::string &s : n.outs)
                json_array_append_new(outs, json_string(s.c_str()));
            json_object_set_new(o, "ins", ins);
            json_object_set_new(o, "outs", outs);
            json_array_append_new(na, o);
        }
        json_object_set_new(j, "nodes", na);
        json_t *ca = json_array();
        for (const pg::SkCable &c : sk.cables)
        {
            json_t *o = json_object();
            json_object_set_new(o, "from", json_integer((json_int_t)c.from));
            json_object_set_new(o, "out", json_integer(c.out));
            json_object_set_new(o, "to", json_integer((json_int_t)c.to));
            json_object_set_new(o, "in", json_integer(c.in));
            json_object_set_new(o, "type", json_integer(c.type));
            json_array_append_new(ca, o);
        }
        json_object_set_new(j, "cables", ca);
        return j;
    }

    void sketchFromJson(pg::Sketch &sk, json_t *j)
    {
        sk = pg::Sketch();
        if (!j || !json_is_object(j))
            return;
        auto str = [](json_t *v) -> std::string
        {
            const char *s = v ? json_string_value(v) : nullptr;
            return s ? s : "";
        };
        json_t *nodes = json_object_get(j, "nodes");
        size_t idx;
        json_t *o;
        int64_t maxId = 0;
        if (nodes && json_is_array(nodes))
            json_array_foreach(nodes, idx, o)
            {
                pg::SkNode n;
                n.id = (int64_t)json_integer_value(json_object_get(o, "id"));
                if (n.id <= 0 || sk.indexOf(n.id) >= 0)
                    continue;
                n.name = str(json_object_get(o, "name"));
                n.x = pg::Sketch::snap((float)json_number_value(json_object_get(o, "x")));
                n.y = pg::Sketch::snap((float)json_number_value(json_object_get(o, "y")));
                n.moduleId = (int64_t)json_integer_value(json_object_get(o, "moduleId"));
                n.color = (int)json_integer_value(json_object_get(o, "color"));
                if (n.color < 0 || n.color >= (int)fillPresets().size())
                    n.color = 0;
                json_t *ins = json_object_get(o, "ins"), *outs = json_object_get(o, "outs");
                size_t k;
                json_t *s;
                if (ins && json_is_array(ins))
                    json_array_foreach(ins, k, s) n.ins.push_back(str(s));
                if (outs && json_is_array(outs))
                    json_array_foreach(outs, k, s) n.outs.push_back(str(s));
                pg::Sketch::estimateSize(n);
                maxId = std::max(maxId, n.id);
                sk.nodes.push_back(n);
            }
        json_t *cables = json_object_get(j, "cables");
        if (cables && json_is_array(cables))
            json_array_foreach(cables, idx, o)
            {
                int type = (int)json_integer_value(json_object_get(o, "type"));
                sk.connect((int64_t)json_integer_value(json_object_get(o, "from")), (int)json_integer_value(json_object_get(o, "out")),
                           (int64_t)json_integer_value(json_object_get(o, "to")), (int)json_integer_value(json_object_get(o, "in")),
                           std::max(0, std::min(2, type)));
            }
        sk.nextId = std::max(maxId + 1, (int64_t)json_integer_value(json_object_get(j, "nextId")));
        if (sk.nextId < 1)
            sk.nextId = 1;
    }

    std::vector<std::string> splitList(const char *s)
    {
        std::vector<std::string> v;
        std::string cur;
        for (const char *p = s; p && *p; ++p)
        {
            if (*p == ',')
            {
                v.push_back(cur);
                cur.clear();
            }
            else
                cur += *p;
        }
        if (!cur.empty())
            v.push_back(cur);
        return v;
    }

    struct SketchBlockPreset
    {
        const char *label, *name, *ins, *outs; // sockets: comma separated
    };
    const std::vector<SketchBlockPreset> &sketchBlockPresets()
    {
        static const std::vector<SketchBlockPreset> v = {
            {"Oscillator", "VCO", "V/Oct,FM,PWM", "Saw,Sine,Pulse"},
            {"Filter", "VCF", "In,Cutoff,Res", "LP,BP,HP"},
            {"Amplifier", "VCA", "In,CV", "Out"},
            {"LFO", "LFO", "Rate", "Sine,Square"},
            {"Envelope", "ADSR", "Gate", "Env"},
            {"Sequencer", "Sequencer", "Clock,Reset", "CV,Gate"},
            {"Clock", "Clock", "", "Clock"},
            {"Mixer", "Mixer", "In 1,In 2,In 3,In 4", "Mix"},
            {"Effect", "Effect", "In,Mod", "Out"},
            {"Output", "Output", "L,R", ""},
            {"Empty block", "Block", "", ""}};
        return v;
    }

    // Guesses the type of an imported cable from the names of its two sockets.
    int guessCableType(std::string a, std::string b)
    {
        std::string s = a + " | " + b;
        for (char &c : s)
            c = (char)std::tolower((unsigned char)c);
        auto has = [&](const char *k)
        { return s.find(k) != std::string::npos; };
        if (has("gate") || has("trig") || has("clock") || has("clk") || has("reset") || has("sync"))
            return 2;
        if (has("cv") || has("mod") || has("env") || has("v/oct") || has("voct") || has("pitch") || has("lfo") || has("fm") ||
            has("rate") || has("cutoff") || has("freq") || has("ctrl") || has("time"))
            return 1;
        return 0;
    }

    void buildExample(pg::Sketch &sk)
    {
        sk = pg::Sketch();
        auto block = [&](const char *name, float x, float y, const char *ins, const char *outs) -> int64_t
        {
            int64_t id = sk.addNode(name, x, y);
            for (const std::string &t : splitList(ins))
                sk.addSocket(id, false, t);
            for (const std::string &t : splitList(outs))
                sk.addSocket(id, true, t);
            return id;
        };
        int64_t clk = block("Clock", 30, 50, "", "Clock");
        int64_t seq = block("Sequencer", 170, 50, "Clock", "CV,Gate");
        int64_t lfo = block("LFO", 170, 190, "", "Out");
        int64_t vco = block("VCO", 340, 50, "V/Oct,FM", "Saw");
        int64_t env = block("ADSR", 340, 190, "Gate", "Env");
        int64_t vcf = block("VCF", 500, 50, "In,Cutoff", "LP");
        int64_t vca = block("VCA", 650, 70, "In,CV", "Out");
        int64_t dly = block("Delay", 650, 220, "In", "Wet");
        int64_t out = block("Output", 810, 90, "L,R", "");
        sk.connect(clk, 0, seq, 0, 2);
        sk.connect(seq, 0, vco, 0, 1);
        sk.connect(seq, 1, env, 0, 2);
        sk.connect(lfo, 0, vco, 1, 1);
        sk.connect(lfo, 0, vcf, 1, 1);
        sk.connect(vco, 0, vcf, 0, 0);
        sk.connect(env, 0, vca, 1, 1);
        sk.connect(vcf, 0, vca, 0, 0);
        sk.connect(vca, 0, out, 0, 0);
        sk.connect(vca, 0, dly, 0, 0);
        sk.connect(dly, 0, out, 1, 0);
        sk.connect(dly, 0, dly, 0, 0); // feedback loop on the delay itself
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

    // Freeform sketch (style 0): the diagram itself, its own view, the type of the
    // next cable, and a counter that changes with every edit (also by undo / redo).
    pg::Sketch sketch;
    float skZoom = 1.f, skPanX = 16.f, skPanY = 30.f;
    int activeType = 0;
    unsigned sketchRev = 1;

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
        json_object_set_new(root, "sketch", sketchToJson(sketch));
        json_object_set_new(root, "skZoom", json_real(skZoom));
        json_object_set_new(root, "skPanX", json_real(skPanX));
        json_object_set_new(root, "skPanY", json_real(skPanY));
        json_object_set_new(root, "activeType", json_integer(activeType));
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
        num("skZoom", skZoom);
        num("skPanX", skPanX);
        num("skPanY", skPanY);
        skZoom = clamp(skZoom, 0.2f, 4.f);
        json_t *at = json_object_get(root, "activeType");
        if (at && json_is_integer(at))
            activeType = std::max(0, std::min(2, (int)json_integer_value(at)));
        sketchFromJson(sketch, json_object_get(root, "sketch"));
        sketchRev++;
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

    // Text box used in the block / socket menus. Typing renames live; Enter
    // closes the menu and records one undo step.
    struct PdNameField : ui::TextField
    {
        std::function<void(const std::string &)> apply;
        std::function<void(json_t *)> commit; // takes over `before`
        json_t *before = nullptr;
        bool focused = false, changed = false;

        PdNameField()
        {
            box.size.x = 180.f;
            multiline = false;
        }
        ~PdNameField()
        {
            if (before)
                json_decref(before);
        }
        void step() override
        {
            if (!focused)
            {
                APP->event->setSelectedWidget(this);
                focused = true;
            }
            ui::TextField::step();
        }
        void onChange(const ChangeEvent &e) override
        {
            changed = true;
            if (apply)
                apply(text);
        }
        void onSelectKey(const SelectKeyEvent &e) override
        {
            if (e.action == GLFW_PRESS && (e.key == GLFW_KEY_ENTER || e.key == GLFW_KEY_KP_ENTER))
            {
                if (before && changed && commit)
                {
                    commit(before);
                    before = nullptr;
                }
                ui::MenuOverlay *overlay = getAncestorOfType<ui::MenuOverlay>();
                if (overlay)
                    overlay->requestDelete();
                e.consume(this);
                return;
            }
            if (!e.getTarget())
                ui::TextField::onSelectKey(e);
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

        float &zoom()
        {
            if (isSketch())
                return module ? module->skZoom : demoZoom;
            return module ? module->zoom : demoZoom;
        }
        float &panX()
        {
            if (isSketch())
                return module ? module->skPanX : demoSkPanX;
            return module ? module->panX : demoPanX;
        }
        float &panY()
        {
            if (isSketch())
                return module ? module->skPanY : demoSkPanY;
            return module ? module->panY : demoPanY;
        }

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
            if (isSketch())
            {
                S = zoom();
                T = Vec(panX(), panY());
                return;
            }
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
            if (isSketch() && module && e.action == GLFW_PRESS)
            {
                if (e.button == GLFW_MOUSE_BUTTON_LEFT)
                {
                    sketchPress(e);
                    return;
                }
                if (e.button == GLFW_MOUSE_BUTTON_RIGHT && sketchRightPress(e))
                    return;
            }
            // Only the left button is ours; right click still opens the module menu.
            if (!isSketch() && module && e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT && !graph.nodes.empty())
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
            if (isSketch() && module && skMode != SK_NONE)
            {
                sketchDrag();
                return;
            }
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
            if (isSketch() && module)
                sketchDragEnd();
            dragging = false;
            dragNode = -1;
            Widget::onDragEnd(e);
        }

        // Wheel: zoom around the pointer.
        void onHoverScroll(const HoverScrollEvent &e) override
        {
            if (isSketch() && module && e.scrollDelta.y != 0.f)
            {
                float S0;
                Vec T0;
                transform(S0, T0);
                float gx = (e.pos.x - T0.x) / S0, gy = (e.pos.y - T0.y) / S0;
                float z = clamp(zoom() * (e.scrollDelta.y > 0.f ? 1.15f : 1.f / 1.15f), 0.2f, 4.f);
                zoom() = z;
                panX() = e.pos.x - gx * z;
                panY() = e.pos.y - gy * z;
                e.consume(this);
                return;
            }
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

        // ------------------------------------------------------------------
        // Freeform sketch (style 0): state of the mouse interaction
        // ------------------------------------------------------------------
        pg::Sketch demoSketch; // shown when there is no module (module browser)
        float demoSkPanX = 16.f, demoSkPanY = 30.f;
        std::string skKey;
        enum
        {
            SK_NONE = 0,
            SK_PAN,
            SK_NODE,
            SK_CABLE
        };
        int skMode = SK_NONE;
        int64_t skId = 0; // block being moved, or block a cable is dragged from
        bool skFromOut = true;
        int skFromIdx = 0;
        float skAccX = 0.f, skAccY = 0.f, skStartX = 0.f, skStartY = 0.f;
        bool skMoved = false;
        pg::P2 skCursor;
        json_t *skBefore = nullptr; // patch state before a drag, for undo
        int64_t skHoverNode = 0;
        bool skHoverOut = false;
        int skHoverIdx = -1;
        pg::P2 rightClick = pg::P2(40.f, 50.f); // canvas position of the last right click
        float lgX0[3] = {0.f, 0.f, 0.f}, lgX1[3] = {0.f, 0.f, 0.f}; // clickable legend entries

        bool isSketch() const { return style().shape == 0; }

        // Id of the Rack module the mouse is over (0 = none), to highlight its block.
        int64_t hoveredModuleId() const
        {
            if (!module || !APP->event)
                return 0;
            for (widget::Widget *w = APP->event->hoveredWidget; w; w = w->parent)
            {
                ModuleWidget *mw = dynamic_cast<ModuleWidget *>(w);
                if (mw)
                    return (mw->module && mw->module != module) ? mw->module->id : 0; // not this display's own module
            }
            return 0;
        }
        pg::Sketch &sketch() { return module ? module->sketch : demoSketch; }

        ~PdDisplay()
        {
            if (skBefore)
                json_decref(skBefore);
        }

        // Records one undo step: `before` (owned from here on) -> the current state.
        void pushHistory(const std::string &name, json_t *before)
        {
            if (!module)
            {
                json_decref(before);
                return;
            }
            history::ModuleChange *h = new history::ModuleChange;
            h->name = name;
            h->moduleId = module->id;
            h->oldModuleJ = before;
            h->newModuleJ = module->toJson();
            APP->history->push(h);
        }

        // Runs `fn` on the sketch as one undoable edit.
        void edit(const std::string &name, const std::function<void()> &fn)
        {
            if (!module)
                return;
            json_t *before = module->toJson();
            fn();
            module->sketchRev++;
            pushHistory(name, before);
        }

        // Measures every block's text and routes all cables, whenever the sketch changed.
        void refreshSketch(NVGcontext *vg)
        {
            pg::Sketch &sk = sketch();
            const Style &st = style();
            std::string key = std::to_string(module ? module->sketchRev : 1u) + "," + std::to_string(st.textSize) + (module ? "m" : "d");
            if (key == skKey)
                return;
            skKey = key;
            const float fs = TEXT_SIZES[st.textSize], ls = std::max(8.5f, fs * 0.78f);
            agmm::setFont(vg);
            nvgTextLetterSpacing(vg, 0.5f);
            for (pg::SkNode &n : sk.nodes)
            {
                float b[4] = {0.f, 0.f, 0.f, 0.f};
                nvgFontSize(vg, fs);
                nvgTextBounds(vg, 0.f, 0.f, n.name.c_str(), nullptr, b);
                const float nameW = b[2] - b[0];
                float inW = 0.f, outW = 0.f;
                nvgFontSize(vg, ls);
                for (const std::string &t : n.ins)
                {
                    nvgTextBounds(vg, 0.f, 0.f, t.c_str(), nullptr, b);
                    inW = std::max(inW, b[2] - b[0]);
                }
                for (const std::string &t : n.outs)
                {
                    nvgTextBounds(vg, 0.f, 0.f, t.c_str(), nullptr, b);
                    outW = std::max(outW, b[2] - b[0]);
                }
                pg::Sketch::setBlockSize(n, nameW, inW, outW);
            }
            sk.routeAll();
        }

        // Canvas position of a point of this widget.
        pg::P2 toCanvas(Vec pos)
        {
            float S;
            Vec T;
            transform(S, T);
            return pg::P2((pos.x - T.x) / S, (pos.y - T.y) / S);
        }

        // Fits the whole sketch into the display.
        void fitView()
        {
            float x0, y0, x1, y1;
            if (!module || !module->sketch.bounds(x0, y0, x1, y1))
                return;
            float bw = std::max(1.f, x1 - x0), bh = std::max(1.f, y1 - y0);
            float S = clamp(std::min((box.size.x - 2.f * MARGIN) / bw, (box.size.y - TOP - MARGIN) / bh), 0.2f, 1.5f);
            module->skZoom = S;
            module->skPanX = (box.size.x - bw * S) * 0.5f - x0 * S;
            module->skPanY = TOP + (box.size.y - TOP - MARGIN - bh * S) * 0.5f - y0 * S;
        }

        // Socket under the pointer that a cable dragged from skFromOut can end on.
        bool sketchTarget(float gx, float gy, float S, int64_t &id, bool &isOut, int &idx)
        {
            pg::Sketch &sk = module->sketch;
            int ni, si;
            bool o;
            if (!sk.hitSocket(gx, gy, clamp(9.f / S, 6.f, 14.f), ni, o, si) || o == skFromOut)
                return false;
            id = sk.nodes[ni].id;
            isOut = o;
            idx = si;
            return true;
        }

        void sketchPress(const ButtonEvent &e)
        {
            // Clickable legend: picks the type of the next cable.
            if (e.pos.y < TOP + 2.f)
                for (int i = 0; i < 3; ++i)
                    if (e.pos.x >= lgX0[i] && e.pos.x <= lgX1[i])
                    {
                        module->activeType = i;
                        skMode = SK_NONE;
                        e.consume(this);
                        return;
                    }
            float S;
            Vec T;
            transform(S, T);
            const pg::P2 g((e.pos.x - T.x) / S, (e.pos.y - T.y) / S);
            pg::Sketch &sk = module->sketch;
            lastMouse = localMouse();
            int ni, si;
            bool o;
            if (sk.hitSocket(g.x, g.y, clamp(9.f / S, 6.f, 14.f), ni, o, si))
            {
                skMode = SK_CABLE;
                skId = sk.nodes[ni].id;
                skFromOut = o;
                skFromIdx = si;
                skCursor = g;
                skHoverIdx = -1;
            }
            else if ((ni = sk.hitNode(g.x, g.y)) >= 0)
            {
                pg::SkNode n = sk.nodes[ni]; // bring to front
                sk.nodes.erase(sk.nodes.begin() + ni);
                sk.nodes.push_back(n);
                skMode = SK_NODE;
                skId = n.id;
                skAccX = skAccY = 0.f;
                skStartX = n.x;
                skStartY = n.y;
                skMoved = false;
                if (skBefore)
                    json_decref(skBefore);
                skBefore = module->toJson();
            }
            else
                skMode = SK_PAN;
            e.consume(this);
        }

        // Returns true when the click was on a block, socket or cable (their own menu opens).
        bool sketchRightPress(const ButtonEvent &e)
        {
            float S;
            Vec T;
            transform(S, T);
            const pg::P2 g((e.pos.x - T.x) / S, (e.pos.y - T.y) / S);
            rightClick = g;
            pg::Sketch &sk = module->sketch;
            int ni, si;
            bool o;
            if (sk.hitSocket(g.x, g.y, clamp(9.f / S, 6.f, 14.f), ni, o, si))
                showSocketMenu(sk.nodes[ni].id, o, si);
            else if ((ni = sk.hitNode(g.x, g.y)) >= 0)
                showNodeMenu(sk.nodes[ni].id);
            else if ((ni = sk.hitCable(g.x, g.y, clamp(6.f / S, 3.f, 9.f))) >= 0)
                showCableMenu(ni);
            else
                return false; // empty canvas: the module menu opens, its "Sketch" entry adds blocks here
            e.consume(this);
            return true;
        }

        void sketchDrag()
        {
            Vec cur = localMouse();
            Vec d = cur.minus(lastMouse);
            lastMouse = cur;
            float S;
            Vec T;
            transform(S, T);
            pg::Sketch &sk = module->sketch;
            if (skMode == SK_PAN)
            {
                panX() += d.x;
                panY() += d.y;
            }
            else if (skMode == SK_NODE)
            {
                skAccX += d.x / S;
                skAccY += d.y / S;
                int i = sk.indexOf(skId);
                if (i >= 0)
                {
                    float nx = pg::Sketch::snap(skStartX + skAccX), ny = pg::Sketch::snap(skStartY + skAccY);
                    if (nx != sk.nodes[i].x || ny != sk.nodes[i].y)
                    {
                        sk.nodes[i].x = nx;
                        sk.nodes[i].y = ny;
                        skMoved = true;
                        sk.routeNode(skId); // only its own cables, the rest is rerouted when it is dropped
                    }
                }
            }
            else if (skMode == SK_CABLE)
            {
                skCursor = pg::P2((cur.x - T.x) / S, (cur.y - T.y) / S);
                int64_t id;
                bool out;
                int idx;
                if (sketchTarget(skCursor.x, skCursor.y, S, id, out, idx))
                {
                    skHoverNode = id;
                    skHoverOut = out;
                    skHoverIdx = idx;
                }
                else
                    skHoverIdx = -1;
            }
        }

        void sketchDragEnd()
        {
            if (skMode == SK_NODE && skMoved)
            {
                module->sketchRev++; // full reroute
                pushHistory("move block", skBefore);
                skBefore = nullptr;
            }
            else if (skMode == SK_CABLE)
            {
                float S;
                Vec T;
                transform(S, T);
                int64_t id;
                bool out;
                int idx;
                if (sketchTarget(skCursor.x, skCursor.y, S, id, out, idx))
                {
                    int64_t outNode = skFromOut ? skId : id, inNode = skFromOut ? id : skId;
                    int outIdx = skFromOut ? skFromIdx : idx, inIdx = skFromOut ? idx : skFromIdx;
                    json_t *before = module->toJson();
                    if (module->sketch.connect(outNode, outIdx, inNode, inIdx, module->activeType))
                    {
                        module->sketchRev++;
                        pushHistory("add cable", before);
                    }
                    else
                        json_decref(before);
                }
            }
            if (skBefore)
            {
                json_decref(skBefore);
                skBefore = nullptr;
            }
            skMode = SK_NONE;
            skHoverIdx = -1;
        }

        // ---- menus of blocks, sockets and cables ----
        PdNameField *makeNameField(const std::string &text, const std::function<void(const std::string &)> &apply)
        {
            PdNameField *f = new PdNameField();
            f->setText(text);
            f->apply = apply;
            f->before = module->toJson();
            PdDisplay *self = this;
            f->commit = [self](json_t *before)
            { self->pushHistory("rename", before); };
            return f;
        }

        void showNodeMenu(int64_t id)
        {
            PdDisplay *self = this;
            int ni = module->sketch.indexOf(id);
            if (ni < 0)
                return;
            ui::Menu *menu = createMenu();
            menu->addChild(createMenuLabel("Block"));
            menu->addChild(makeNameField(module->sketch.nodes[ni].name, [self, id](const std::string &t)
                                         {
                pg::Sketch &s = self->module->sketch;
                int i = s.indexOf(id);
                if (i >= 0)
                {
                    s.nodes[i].name = t;
                    self->module->sketchRev++;
                } }));
            menu->addChild(createMenuItem("Add input", "", [self, id]()
                                          { self->edit("add input", [self, id]()
                                                       {
                pg::Sketch &s = self->module->sketch;
                int i = s.indexOf(id);
                if (i >= 0)
                    s.addSocket(id, false, "in " + std::to_string(s.nodes[i].ins.size() + 1)); }); }));
            menu->addChild(createMenuItem("Add output", "", [self, id]()
                                          { self->edit("add output", [self, id]()
                                                       {
                pg::Sketch &s = self->module->sketch;
                int i = s.indexOf(id);
                if (i >= 0)
                    s.addSocket(id, true, "out " + std::to_string(s.nodes[i].outs.size() + 1)); }); }));
            std::vector<std::string> colors = labelsOf(fillPresets());
            colors[0] = "Default";
            menu->addChild(createIndexSubmenuItem(
                "Color", colors,
                [self, id]() -> size_t
                {
                    int i = self->module->sketch.indexOf(id);
                    return i >= 0 ? (size_t)self->module->sketch.nodes[i].color : 0;
                },
                [self, id](size_t k)
                {
                    self->edit("block color", [self, id, k]()
                               {
                        pg::Sketch &s = self->module->sketch;
                        int i = s.indexOf(id);
                        if (i >= 0)
                            s.nodes[i].color = (int)k; });
                }));
            menu->addChild(createMenuItem("Duplicate block", "", [self, id]()
                                          { self->edit("duplicate block", [self, id]()
                                                       {
                pg::Sketch &s = self->module->sketch;
                int i = s.indexOf(id);
                if (i < 0)
                    return;
                pg::SkNode c = s.nodes[i];
                c.id = s.nextId++;
                c.x += 30.f;
                c.y += 30.f;
                s.nodes.push_back(c); }); }));
            menu->addChild(createMenuItem("Delete block", "", [self, id]()
                                          { self->edit("delete block", [self, id]()
                                                       { self->module->sketch.removeNode(id); }); }));
        }

        void showSocketMenu(int64_t id, bool out, int idx)
        {
            PdDisplay *self = this;
            int ni = module->sketch.indexOf(id);
            if (ni < 0)
                return;
            const std::vector<std::string> &v = out ? module->sketch.nodes[ni].outs : module->sketch.nodes[ni].ins;
            if (idx < 0 || idx >= (int)v.size())
                return;
            ui::Menu *menu = createMenu();
            menu->addChild(createMenuLabel(out ? "Output socket" : "Input socket"));
            menu->addChild(makeNameField(v[idx], [self, id, out, idx](const std::string &t)
                                         {
                pg::Sketch &s = self->module->sketch;
                int i = s.indexOf(id);
                if (i < 0)
                    return;
                std::vector<std::string> &l = out ? s.nodes[i].outs : s.nodes[i].ins;
                if (idx < (int)l.size())
                {
                    l[idx] = t;
                    self->module->sketchRev++;
                } }));
            menu->addChild(createMenuItem("Remove cables from this socket", "", [self, id, out, idx]()
                                          { self->edit("remove cables", [self, id, out, idx]()
                                                       {
                pg::Sketch &s = self->module->sketch;
                for (int i = (int)s.cables.size() - 1; i >= 0; --i)
                {
                    const pg::SkCable &c = s.cables[i];
                    if (out ? (c.from == id && c.out == idx) : (c.to == id && c.in == idx))
                        s.cables.erase(s.cables.begin() + i);
                } }); }));
            menu->addChild(createMenuItem("Delete socket", "", [self, id, out, idx]()
                                          { self->edit("delete socket", [self, id, out, idx]()
                                                       { self->module->sketch.removeSocket(id, out, idx); }); }));
        }

        void showCableMenu(int ci)
        {
            PdDisplay *self = this;
            if (ci < 0 || ci >= (int)module->sketch.cables.size())
                return;
            ui::Menu *menu = createMenu();
            menu->addChild(createMenuLabel("Cable"));
            std::vector<std::string> types;
            types.push_back("Audio");
            types.push_back("CV");
            types.push_back("Gate");
            menu->addChild(createIndexSubmenuItem(
                "Type", types,
                [self, ci]() -> size_t
                { return ci < (int)self->module->sketch.cables.size() ? (size_t)self->module->sketch.cables[ci].type : 0; },
                [self, ci](size_t k)
                {
                    self->edit("cable type", [self, ci, k]()
                               {
                        if (ci < (int)self->module->sketch.cables.size())
                            self->module->sketch.cables[ci].type = (int)k; });
                }));
            menu->addChild(createMenuItem("Delete cable", "", [self, ci]()
                                          { self->edit("delete cable", [self, ci]()
                                                       {
                if (ci < (int)self->module->sketch.cables.size())
                    self->module->sketch.cables.erase(self->module->sketch.cables.begin() + ci); }); }));
        }

        // ---- commands of the module menu ----
        void addPresetBlock(int i)
        {
            const SketchBlockPreset &p = sketchBlockPresets()[i];
            edit("add block", [this, &p]()
                 {
                pg::Sketch &s = module->sketch;
                int64_t id = s.addNode(p.name, rightClick.x, rightClick.y);
                for (const std::string &t : splitList(p.ins))
                    s.addSocket(id, false, t);
                for (const std::string &t : splitList(p.outs))
                    s.addSocket(id, true, t); });
        }

        void loadExample()
        {
            edit("load example", [this]()
                 { buildExample(module->sketch); });
            fitView();
        }

        void clearSketch()
        {
            edit("clear sketch", [this]()
                 { module->sketch = pg::Sketch(); });
        }

        // Copies the modules that have cables, with the sockets those cables use, into the sketch.
        void importPatch()
        {
            if (!module)
                return;
            std::map<int64_t, engine::Module *> mods;
            std::map<int64_t, std::set<int>> usedIn, usedOut;
            struct Link
            {
                int64_t outM, inM;
                int outP, inP;
            };
            std::vector<Link> links;
            for (int64_t cid : APP->engine->getCableIds())
            {
                engine::Cable *c = APP->engine->getCable(cid);
                if (!c || !c->outputModule || !c->inputModule)
                    continue;
                mods[c->outputModule->id] = c->outputModule;
                mods[c->inputModule->id] = c->inputModule;
                usedOut[c->outputModule->id].insert(c->outputId);
                usedIn[c->inputModule->id].insert(c->inputId);
                Link l;
                l.outM = c->outputModule->id;
                l.inM = c->inputModule->id;
                l.outP = c->outputId;
                l.inP = c->inputId;
                links.push_back(l);
            }
            if (mods.empty())
            {
                osdialog_message(OSDIALOG_INFO, OSDIALOG_OK, "The patch has no cables to import.");
                return;
            }
            auto portName = [](const std::vector<engine::PortInfo *> &infos, int id, bool out) -> std::string
            {
                if (id >= 0 && id < (int)infos.size() && infos[id] && !infos[id]->name.empty())
                    return infos[id]->name;
                return std::string(out ? "out " : "in ") + std::to_string(id + 1);
            };
            pg::Sketch ns;
            std::map<int64_t, int64_t> nodeOf;
            std::map<std::pair<int64_t, int>, int> sockIn, sockOut;
            std::map<std::pair<int64_t, int>, std::string> nameIn, nameOut;
            for (auto &kv : mods)
            {
                engine::Module *m = kv.second;
                int64_t id = ns.addNode(m->model ? m->model->name : "?", 0.f, 0.f);
                nodeOf[kv.first] = id;
                ns.nodes.back().moduleId = kv.first; // lets the block light up when that module is hovered
                for (int p : usedIn[kv.first])
                {
                    std::string nm = portName(m->inputInfos, p, false);
                    sockIn[std::make_pair(kv.first, p)] = (int)ns.nodes.back().ins.size();
                    nameIn[std::make_pair(kv.first, p)] = nm;
                    ns.addSocket(id, false, nm);
                }
                for (int p : usedOut[kv.first])
                {
                    std::string nm = portName(m->outputInfos, p, true);
                    sockOut[std::make_pair(kv.first, p)] = (int)ns.nodes.back().outs.size();
                    nameOut[std::make_pair(kv.first, p)] = nm;
                    ns.addSocket(id, true, nm);
                }
            }
            for (const Link &l : links)
                ns.connect(nodeOf[l.outM], sockOut[std::make_pair(l.outM, l.outP)], nodeOf[l.inM], sockIn[std::make_pair(l.inM, l.inP)],
                           guessCableType(nameOut[std::make_pair(l.outM, l.outP)], nameIn[std::make_pair(l.inM, l.inP)]));

            // Starting positions from the layered layout; after that everything is manual.
            pg::Graph g;
            for (const pg::SkNode &n : ns.nodes)
                g.addNode(n.id, n.name, "");
            g.sortNodes();
            for (const pg::SkCable &c : ns.cables)
                g.connect(c.from, c.to);
            for (pg::Node &n : g.nodes)
            {
                int i = ns.indexOf(n.id);
                n.w = ns.nodes[i].w + 40.f; // room for the real text width
                n.h = ns.nodes[i].h;
            }
            g.layout(true, 90.f, 30.f);
            for (const pg::Node &n : g.nodes)
            {
                int i = ns.indexOf(n.id);
                ns.nodes[i].x = pg::Sketch::snap(n.baseX + 10.f);
                ns.nodes[i].y = pg::Sketch::snap(n.baseY + 10.f);
            }
            edit("import patch", [this, &ns]()
                 { module->sketch = ns; });
            fitView();
        }

        PdDisplay(PatchDesign *m) : module(m)
        {
            box.pos = Vec(PD_DISP_X, PD_DISP_Y);
            box.size = Vec(PD_DISP_W, PD_DISP_H);
            if (!module)
                buildExample(demoSketch);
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
            std::string key = fresh.signature() + "#" + std::to_string(st.direction) + "," + std::to_string(st.textSize) + "," + std::to_string(st.shape);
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
                float b[4], b2[4] = {0, 0, 0, 0};
                nvgFontSize(vg, TEXT_SIZES[st.textSize]);
                nvgTextBounds(vg, 0.f, 0.f, n.name.c_str(), nullptr, b);
                if (!n.brand.empty())
                {
                    nvgFontSize(vg, TEXT_SIZES[st.textSize] * 0.66f);
                    nvgTextBounds(vg, 0.f, 0.f, n.brand.c_str(), nullptr, b2);
                }
                n.w = std::max(60.f, std::max(b[2] - b[0], b2[2] - b2[0]) + 30.f);
                n.h = TEXT_SIZES[st.textSize] * 2.7f;
            }
            if (st.shape == 2)
                graph.layoutStar(24.f);
            else if (st.shape == 4)
                graph.layoutTree(st.direction == 0, 56.f, 24.f);
            else // layered and circuit board share the layered layout
                graph.layout(st.direction == 0, 56.f, st.shape == 3 ? 28.f : 24.f);
            updateGeometry();
        }

        // Header of the sketch: block / cable counts and the cable type legend.
        void drawSketchHeader(NVGcontext *vg, NVGcolor bg)
        {
            pg::Sketch &sk = sketch();
            const bool light = luminance(bg) > 0.5f;
            const NVGcolor info = light ? nvgRGB(60, 60, 60) : agmm::accent();
            char buf[48];
            snprintf(buf, sizeof(buf), "%d BLOCKS  %d CABLES", (int)sk.nodes.size(), (int)sk.cables.size());
            agmm::text(vg, 8.f, 8.f, buf, 7.f, info, agmm::ALIGN_L, 0.5f);

            float x = box.size.x - 8.f;
            const int active = module ? module->activeType : 0;
            for (int i = 2; i >= 0; --i)
            {
                const float w = 24.f + 5.2f * (float)strlen(CABLE_NAMES[i]) + 8.f;
                const float x0 = x - w;
                lgX0[i] = x0;
                lgX1[i] = x;
                if (i == active)
                {
                    nvgBeginPath(vg);
                    nvgRoundedRect(vg, x0 - 2.f, 1.f, w, 14.f, 4.f);
                    nvgStrokeColor(vg, cableColor(i));
                    nvgStrokeWidth(vg, 1.f);
                    nvgStroke(vg);
                }
                nvgBeginPath(vg);
                if (i == 2)
                {
                    nvgMoveTo(vg, x0 + 2.f, 8.f);
                    nvgLineTo(vg, x0 + 6.f, 8.f);
                    nvgMoveTo(vg, x0 + 9.f, 8.f);
                    nvgLineTo(vg, x0 + 14.f, 8.f);
                }
                else
                {
                    nvgMoveTo(vg, x0 + 2.f, 8.f);
                    nvgLineTo(vg, x0 + 14.f, 8.f);
                }
                nvgStrokeColor(vg, cableColor(i));
                nvgStrokeWidth(vg, i == 0 ? 2.6f : 1.8f);
                nvgLineCap(vg, NVG_BUTT);
                nvgStroke(vg);
                agmm::text(vg, x0 + 18.f, 8.f, CABLE_NAMES[i], 7.f, info, agmm::ALIGN_L, 0.5f);
                x = x0 - 4.f;
            }
        }

        SketchOverlay makeOverlay(bool screen)
        {
            SketchOverlay ov;
            if (!screen)
                return ov;
            float S;
            Vec T;
            transform(S, T);
            ov.grid = true;
            ov.zoom = S;
            ov.vx0 = -T.x / S;
            ov.vy0 = -T.y / S;
            ov.vx1 = (box.size.x - T.x) / S;
            ov.vy1 = (box.size.y - T.y) / S;
            ov.hotModule = hoveredModuleId();
            if (module && skMode == SK_NODE)
                ov.activeNode = skId;
            if (module && skMode == SK_CABLE)
            {
                pg::Sketch &sk = module->sketch;
                int i = sk.indexOf(skId);
                if (i >= 0 && skFromIdx >= 0)
                {
                    ov.preview = true;
                    ov.fromOut = skFromOut;
                    ov.from = sk.socketPos(sk.nodes[i], skFromOut, skFromIdx);
                    ov.to = skCursor;
                    ov.type = module->activeType;
                    if (skHoverIdx >= 0)
                    {
                        int h = sk.indexOf(skHoverNode);
                        if (h >= 0)
                        {
                            ov.to = sk.socketPos(sk.nodes[h], skHoverOut, skHoverIdx);
                            ov.hoverNode = skHoverNode;
                            ov.hoverOut = skHoverOut;
                            ov.hoverIdx = skHoverIdx;
                        }
                    }
                }
            }
            return ov;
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
                NVGcolor bg = bgOf(st);
                nvgFillColor(vg, bg.a > 0.f ? bg : nvgRGB(0x05, 0x08, 0x0c));
                nvgFill(vg);
                nvgScissor(vg, 0.f, 0.f, box.size.x, box.size.y);

                if (isSketch())
                {
                    refreshSketch(vg);
                    drawSketchHeader(vg, bg);
                    if (sketch().nodes.empty())
                        agmm::text(vg, box.size.x * 0.5f, box.size.y * 0.5f, "RIGHT CLICK  >  SKETCH  >  ADD BLOCK HERE", 8.f,
                                   luminance(bg) > 0.5f ? nvgRGB(60, 60, 60) : agmm::dim(), agmm::ALIGN_C, 1.f);
                    float S;
                    Vec T;
                    transform(S, T);
                    nvgScissor(vg, 0.f, TOP - 2.f, box.size.x, box.size.y - TOP + 2.f); // keep the header readable
                    nvgTranslate(vg, T.x, T.y);
                    nvgScale(vg, S, S);
                    drawSketch(vg, sketch(), st, makeOverlay(true));
                    nvgRestore(vg);
                    Widget::drawLayer(args, layer);
                    return;
                }

                // Faint dot grid behind the sketch.
                {
                    const bool light = luminance(bg) > 0.5f;
                    nvgBeginPath(vg);
                    for (float gx = 6.f; gx < box.size.x; gx += 14.f)
                        for (float gy = 6.f; gy < box.size.y; gy += 14.f)
                            nvgRect(vg, gx, gy, 1.f, 1.f);
                    nvgFillColor(vg, light ? nvgRGBA(0, 0, 0, 28) : nvgRGBA(255, 255, 255, 22));
                    nvgFill(vg);
                }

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
                    drawDiagram(vg, graph, st, hoveredModuleId());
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
            const bool sk = isSketch();
            float bx0 = 0.f, by0 = 0.f, bx1 = 1.f, by1 = 1.f;
            if (sk)
            {
                refreshSketch(vg);
                if (!sketch().bounds(bx0, by0, bx1, by1))
                    return false;
            }
            else
            {
                refresh(vg);
                if (graph.nodes.empty())
                    return false;
                bx0 = minX;
                by0 = minY;
                bx1 = maxX;
                by1 = maxY;
            }

            const Style &st = style();
            const float margin = 24.f;
            float baseW = (bx1 - bx0) + 2.f * margin, baseH = (by1 - by0) + 2.f * margin;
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
            NVGcolor bg = bgOf(st);
            if (bg.a > 0.f)
            {
                nvgBeginPath(vg);
                nvgRect(vg, 0.f, 0.f, (float)w, (float)h);
                nvgFillColor(vg, bg);
                nvgFill(vg);
            }
            nvgScale(vg, k, k);
            nvgTranslate(vg, margin - bx0, margin - by0);
            if (sk)
                drawSketch(vg, sketch(), st, makeOverlay(false));
            else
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
                osdialog_message(OSDIALOG_WARNING, OSDIALOG_OK, "Could not save the PNG (nothing to draw, or the file is not writable).");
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

        menu->addChild(listMenu("Diagram style", {"Freeform sketch", "Layered", "Star topology", "Circuit board", "Tree"}, module->style.shape));

        if (module->style.shape == 0)
        {
            menu->addChild(createSubmenuItem("Sketch", "", [module, disp](Menu *sub)
                                             {
                sub->addChild(createSubmenuItem("Add block here", "", [disp](Menu *s)
                                                {
                    const std::vector<SketchBlockPreset> &pr = sketchBlockPresets();
                    for (int i = 0; i < (int)pr.size(); ++i)
                        s->addChild(createMenuItem(pr[i].label, "", [disp, i]()
                                                   { disp->addPresetBlock(i); })); }));
                sub->addChild(listMenu("Next cable type", {"Audio", "CV", "Gate"}, module->activeType));
                sub->addChild(createMenuItem("Import modules and cables from the patch", "", [disp]()
                                             { disp->importPatch(); }));
                sub->addChild(createMenuItem("Load example", "", [disp]()
                                             { disp->loadExample(); }));
                sub->addChild(createMenuItem("Fit view to content", "", [disp]()
                                             { disp->fitView(); }));
                sub->addChild(createMenuItem("Clear sketch", "", [disp]()
                                             { disp->clearSketch(); })); }));
        }

        menu->addChild(createSubmenuItem("Colors", "", [module](Menu *sub)
                                         {
            sub->addChild(presetMenu("Background", bgPresets(), module->style.bg));
            sub->addChild(presetMenu("Modules", fillPresets(), module->style.fill));
            sub->addChild(presetMenu("Module outline", outlinePresets(), module->style.outline));
            sub->addChild(presetMenu("Module text", textPresets(), module->style.text));
            if (module->style.shape != 0) // sketch cables are coloured by type
                sub->addChild(presetMenu("Arrows", arrowPresets(), module->style.arrow)); }));

        menu->addChild(createSubmenuItem("Layout", "", [module](Menu *sub)
                                         {
            sub->addChild(listMenu("Direction (layered, circuit, tree)", {"Left to right", "Top to bottom"}, module->style.direction));
            sub->addChild(listMenu("Corners", {"Sharp", "Rounded"}, module->style.curved));
            sub->addChild(listMenu("Text size", {"Small", "Medium", "Large"}, module->style.textSize));
            sub->addChild(listMenu("Line width", {"Thin", "Normal", "Thick"}, module->style.lineWidth)); }));

        menu->addChild(createMenuItem("Reset view (zoom and pan)", "", [module]()
                                      {
            if (module->style.shape == 0)
            {
                module->skZoom = 1.f;
                module->skPanX = 16.f;
                module->skPanY = 30.f;
            }
            else
            {
                module->zoom = 1.f;
                module->panX = module->panY = 0.f;
            } }));
        if (module->style.shape != 0)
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