#pragma once
// Rack-independent helpers for PatchDesign: a small layered graph layout and
// a dependency-free PNG writer.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace pg
{
    struct P2
    {
        float x, y;
        P2(float px = 0.f, float py = 0.f) : x(px), y(py) {}
    };

    struct Node
    {
        int64_t id = 0;
        std::string name, brand;
        float w = 0.f, h = 0.f; // set by the caller before layout()
        int layer = 0;
        float x = 0.f, y = 0.f; // current top-left (base position + user offset)
        float baseX = 0.f, baseY = 0.f; // top-left chosen by layout()
        bool moved = false;     // set by the caller when the user dragged it
    };

    // Sides of a node: where an arrow leaves or arrives.
    enum Side
    {
        RIGHT,
        LEFT,
        BOTTOM,
        TOP
    };

    struct Edge
    {
        int from = 0, to = 0; // node indices
        int count = 1;        // number of cables between the pair
        std::vector<P2> via;  // waypoints through the layers in between (from layout())
        std::vector<P2> pts;  // waypoints actually used (via, or none once a node was moved)
        P2 p0, p1;            // anchor points on the two nodes (from route())
        P2 n0, n1;            // outward normals at the anchors
    };

    struct Graph
    {
        std::vector<Node> nodes; // kept sorted by id
        std::vector<Edge> edges;
        float width = 0.f, height = 0.f; // extent of the base layout

        int indexOf(int64_t id) const
        {
            for (size_t i = 0; i < nodes.size(); ++i)
                if (nodes[i].id == id)
                    return (int)i;
            return -1;
        }

        // Call for every module first, then connect().
        void addNode(int64_t id, const std::string &name, const std::string &brand)
        {
            if (indexOf(id) >= 0)
                return;
            Node n;
            n.id = id;
            n.name = name;
            n.brand = brand;
            nodes.push_back(n);
        }

        void sortNodes()
        {
            std::sort(nodes.begin(), nodes.end(), [](const Node &a, const Node &b)
                      { return a.id < b.id; });
        }

        // Adds (or counts up) a directed connection. Self connections are ignored.
        void connect(int64_t outId, int64_t inId)
        {
            int a = indexOf(outId), b = indexOf(inId);
            if (a < 0 || b < 0 || a == b)
                return;
            for (Edge &e : edges)
                if (e.from == a && e.to == b)
                {
                    e.count++;
                    return;
                }
            Edge e;
            e.from = a;
            e.to = b;
            edges.push_back(e);
        }

        // Identifies the structure so the layout is only redone on change.
        std::string signature() const
        {
            std::string s;
            for (const Node &n : nodes)
                s += std::to_string(n.id) + ":" + n.name + ";";
            s += "|";
            for (const Edge &e : edges)
                s += std::to_string(e.from) + ">" + std::to_string(e.to) + "x" + std::to_string(e.count) + ";";
            return s;
        }

        // Layered layout (Sugiyama style). Layers run left to right, or top to
        // bottom. Cables that skip layers get invisible waypoints in the layers
        // they cross, so they run in the gaps between modules instead of behind
        // them. Cycles (feedback) are broken at the cable that closes them.
        // Node sizes must be set. Ends by calling route().
        void layout(bool leftToRight, float layerGap, float nodeGap)
        {
            const int n = (int)nodes.size();
            width = height = 0.f;
            if (n == 0)
                return;

            std::vector<std::vector<int>> out(n), in(n); // edge indices
            for (int i = 0; i < (int)edges.size(); ++i)
            {
                out[edges[i].from].push_back(i);
                in[edges[i].to].push_back(i);
            }

            // 1. Find back edges with a DFS, starting from the roots.
            std::vector<char> back(edges.size(), 0);
            std::vector<int> color(n, 0); // 0 new, 1 open, 2 done
            std::vector<int> starts;
            for (int i = 0; i < n; ++i)
                if (in[i].empty())
                    starts.push_back(i);
            for (int i = 0; i < n; ++i)
                starts.push_back(i);
            for (int s : starts)
            {
                if (color[s])
                    continue;
                std::vector<std::pair<int, size_t>> stack; // node, next edge position
                stack.push_back({s, 0});
                color[s] = 1;
                while (!stack.empty())
                {
                    int v = stack.back().first;
                    size_t &k = stack.back().second;
                    if (k < out[v].size())
                    {
                        int ei = out[v][k++];
                        int w = edges[ei].to;
                        if (color[w] == 1)
                            back[ei] = 1;
                        else if (color[w] == 0)
                        {
                            color[w] = 1;
                            stack.push_back({w, 0});
                        }
                    }
                    else
                    {
                        color[v] = 2;
                        stack.pop_back();
                    }
                }
            }

            // 2. Longest-path layering over the remaining acyclic edges.
            std::vector<int> indeg(n, 0), layer(n, 0);
            for (size_t i = 0; i < edges.size(); ++i)
                if (!back[i])
                    indeg[edges[i].to]++;
            std::vector<int> queue;
            for (int i = 0; i < n; ++i)
                if (indeg[i] == 0)
                    queue.push_back(i);
            for (size_t q = 0; q < queue.size(); ++q)
            {
                int v = queue[q];
                for (int ei : out[v])
                {
                    if (back[ei])
                        continue;
                    int w = edges[ei].to;
                    layer[w] = std::max(layer[w], layer[v] + 1);
                    if (--indeg[w] == 0)
                        queue.push_back(w);
                }
            }
            // Pure sources sit right next to their nearest consumer.
            for (int v = 0; v < n; ++v)
            {
                bool hasIn = false;
                int minSucc = 1 << 30;
                for (int ei : in[v])
                    if (!back[ei])
                        hasIn = true;
                if (hasIn)
                    continue;
                for (int ei : out[v])
                    if (!back[ei])
                        minSucc = std::min(minSucc, layer[edges[ei].to]);
                if (minSucc != (1 << 30))
                    layer[v] = std::max(0, minSucc - 1);
            }
            int numLayers = 0;
            for (int v = 0; v < n; ++v)
            {
                nodes[v].layer = layer[v];
                numLayers = std::max(numLayers, layer[v] + 1);
            }

            // 3. Dummy nodes: one per skipped layer of every long cable.
            std::vector<int> xl(layer); // layer of every (real or dummy) item
            std::vector<char> isD(n, 0);
            std::vector<std::vector<int>> nb(n);
            std::vector<std::vector<int>> chain(edges.size()); // dummies, lowest layer first
            auto link = [&](int a, int b)
            {
                nb[a].push_back(b);
                nb[b].push_back(a);
            };
            for (size_t ei = 0; ei < edges.size(); ++ei)
            {
                int lo = edges[ei].from, hi = edges[ei].to;
                if (layer[lo] > layer[hi])
                    std::swap(lo, hi);
                int prev = lo;
                for (int l = layer[lo] + 1; l < layer[hi]; ++l)
                {
                    xl.push_back(l);
                    isD.push_back(1);
                    nb.emplace_back();
                    int d = (int)xl.size() - 1;
                    chain[ei].push_back(d);
                    link(prev, d);
                    prev = d;
                }
                link(prev, hi);
            }
            const int total = (int)xl.size();

            // 4. Order inside each layer (barycentre sweeps reduce crossings).
            std::vector<std::vector<int>> L(numLayers);
            for (int v = 0; v < total; ++v)
                L[xl[v]].push_back(v);
            std::vector<float> rank(total, 0.5f);
            auto updateRanks = [&](int l)
            {
                for (size_t i = 0; i < L[l].size(); ++i)
                    rank[L[l][i]] = L[l].size() > 1 ? (float)i / (float)(L[l].size() - 1) : 0.5f;
            };
            for (int l = 0; l < numLayers; ++l)
                updateRanks(l);
            for (int iter = 0; iter < 12; ++iter)
            {
                for (int step = 0; step < numLayers; ++step)
                {
                    int l = (iter & 1) ? numLayers - 1 - step : step;
                    std::vector<std::pair<float, int>> keyed;
                    for (int v : L[l])
                    {
                        float sum = 0.f;
                        int cnt = 0;
                        for (int w : nb[v])
                            if (xl[w] != l)
                                sum += rank[w], cnt++;
                        keyed.push_back({cnt ? sum / cnt : rank[v], v});
                    }
                    std::stable_sort(keyed.begin(), keyed.end(),
                                     [](const std::pair<float, int> &a, const std::pair<float, int> &b)
                                     { return a.first < b.first; });
                    for (size_t i = 0; i < keyed.size(); ++i)
                        L[l][i] = keyed[i].second;
                    updateRanks(l);
                }
            }

            // 5. Coordinates. "main" runs along the layers, "cross" across them.
            const float DUMMY = 10.f;
            auto mainSize = [&](int v)
            { return isD[v] ? 0.f : (leftToRight ? nodes[v].w : nodes[v].h); };
            auto crossSize = [&](int v)
            { return isD[v] ? DUMMY : (leftToRight ? nodes[v].h : nodes[v].w); };
            auto gapBetween = [&](int a, int b)
            { return (isD[a] || isD[b]) ? nodeGap * 0.45f : nodeGap; };

            std::vector<float> c(total, 0.f); // cross centre of every item
            std::vector<float> layerExtent(numLayers, 0.f);
            float maxExtent = 0.f;
            for (int l = 0; l < numLayers; ++l)
            {
                float cur = 0.f;
                for (size_t i = 0; i < L[l].size(); ++i)
                {
                    int v = L[l][i];
                    c[v] = cur + crossSize(v) * 0.5f;
                    cur += crossSize(v) + (i + 1 < L[l].size() ? gapBetween(v, L[l][i + 1]) : 0.f);
                }
                layerExtent[l] = cur;
                maxExtent = std::max(maxExtent, cur);
            }
            for (int l = 0; l < numLayers; ++l)
                for (int v : L[l])
                    c[v] += (maxExtent - layerExtent[l]) * 0.5f;

            // Pull every item towards the average of its neighbours in the
            // previous layer (then the next), without letting items overlap.
            // Pushing from the left and from the right and averaging both
            // results keeps the minimum spacing.
            for (int iter = 0; iter < 14; ++iter)
            {
                const bool down = (iter & 1) == 0;
                for (int step = 1; step < numLayers; ++step)
                {
                    int l = down ? step : numLayers - 1 - step;
                    int ref = down ? l - 1 : l + 1;
                    const std::vector<int> &row = L[l];
                    const int m = (int)row.size();
                    std::vector<float> want(m), pl(m), pr(m);
                    for (int i = 0; i < m; ++i)
                    {
                        float sum = 0.f;
                        int cnt = 0;
                        for (int w : nb[row[i]])
                            if (xl[w] == ref)
                                sum += c[w], cnt++;
                        want[i] = cnt ? sum / cnt : c[row[i]];
                    }
                    auto sep = [&](int i)
                    { return (crossSize(row[i]) + crossSize(row[i + 1])) * 0.5f + gapBetween(row[i], row[i + 1]); };
                    pl[0] = want[0];
                    for (int i = 1; i < m; ++i)
                        pl[i] = std::max(want[i], pl[i - 1] + sep(i - 1));
                    pr[m - 1] = want[m - 1];
                    for (int i = m - 2; i >= 0; --i)
                        pr[i] = std::min(want[i], pr[i + 1] - sep(i));
                    for (int i = 0; i < m; ++i)
                        c[row[i]] = 0.5f * (pl[i] + pr[i]);
                }
            }

            float minC = 1e30f, maxC = -1e30f;
            for (int v = 0; v < total; ++v)
            {
                minC = std::min(minC, c[v] - crossSize(v) * 0.5f);
                maxC = std::max(maxC, c[v] + crossSize(v) * 0.5f);
            }
            for (int v = 0; v < total; ++v)
                c[v] -= minC;
            maxC -= minC;

            std::vector<float> layerMain(numLayers, 0.f), mainStart(numLayers, 0.f);
            for (int v = 0; v < total; ++v)
                layerMain[xl[v]] = std::max(layerMain[xl[v]], mainSize(v));
            float mainPos = 0.f;
            for (int l = 0; l < numLayers; ++l)
            {
                mainStart[l] = mainPos;
                mainPos += layerMain[l] + layerGap;
            }
            mainPos -= layerGap;

            auto toXY = [&](float mainC, float crossC)
            {
                P2 p;
                p.x = leftToRight ? mainC : crossC;
                p.y = leftToRight ? crossC : mainC;
                return p;
            };
            for (int v = 0; v < n; ++v)
            {
                int l = xl[v];
                float m = mainStart[l] + (layerMain[l] - mainSize(v)) * 0.5f;
                P2 p = leftToRight ? toXY(m, c[v] - crossSize(v) * 0.5f) : toXY(m, c[v] - crossSize(v) * 0.5f);
                nodes[v].baseX = nodes[v].x = p.x;
                nodes[v].baseY = nodes[v].y = p.y;
                nodes[v].moved = false;
            }
            width = leftToRight ? mainPos : maxC;
            height = leftToRight ? maxC : mainPos;

            // Waypoints, listed from the sending to the receiving module.
            for (size_t ei = 0; ei < edges.size(); ++ei)
            {
                edges[ei].via.clear();
                for (int d : chain[ei])
                    edges[ei].via.push_back(toXY(mainStart[xl[d]] + layerMain[xl[d]] * 0.5f, c[d]));
                if (layer[edges[ei].from] > layer[edges[ei].to])
                    std::reverse(edges[ei].via.begin(), edges[ei].via.end());
            }
            route(leftToRight);
        }

        // Works out where every arrow starts and ends from the current node
        // positions. Arrows that share a side of a module are spread along it,
        // in the order of where they are heading, so they do not pile up.
        void route(bool leftToRight)
        {
            struct End
            {
                int edge, which; // which: 0 = leaves `from`, 1 = arrives at `to`
                float key;       // cross position of where the arrow goes next
            };
            const int n = (int)nodes.size();
            std::vector<std::vector<End>> slots((size_t)n * 4);
            std::vector<int> sideOf(edges.size() * 2, 0);

            auto center = [&](int v)
            {
                P2 p;
                p.x = nodes[v].x + nodes[v].w * 0.5f;
                p.y = nodes[v].y + nodes[v].h * 0.5f;
                return p;
            };

            for (size_t ei = 0; ei < edges.size(); ++ei)
            {
                Edge &e = edges[ei];
                const Node &a = nodes[e.from], &b = nodes[e.to];
                const bool moved = a.moved || b.moved;
                e.pts = moved ? std::vector<P2>() : e.via;

                Side sa, sb;
                int dl = b.layer - a.layer;
                if (!moved && dl != 0)
                {
                    Side fwdOut = leftToRight ? RIGHT : BOTTOM, fwdIn = leftToRight ? LEFT : TOP;
                    Side bckOut = leftToRight ? LEFT : TOP, bckIn = leftToRight ? RIGHT : BOTTOM;
                    if (dl > 0) { sa = fwdOut; sb = fwdIn; }
                    else { sa = bckOut; sb = bckIn; }
                }
                else
                {
                    bool bRight = b.x >= a.x + a.w, bLeft = b.x + b.w <= a.x;
                    bool bBelow = b.y >= a.y + a.h, bAbove = b.y + b.h <= a.y;
                    if (leftToRight)
                    {
                        if (bRight) { sa = RIGHT; sb = LEFT; }
                        else if (bLeft) { sa = LEFT; sb = RIGHT; }
                        else if (b.y + b.h * 0.5f >= a.y + a.h * 0.5f) { sa = BOTTOM; sb = TOP; }
                        else { sa = TOP; sb = BOTTOM; }
                    }
                    else
                    {
                        if (bBelow) { sa = BOTTOM; sb = TOP; }
                        else if (bAbove) { sa = TOP; sb = BOTTOM; }
                        else if (b.x + b.w * 0.5f >= a.x + a.w * 0.5f) { sa = RIGHT; sb = LEFT; }
                        else { sa = LEFT; sb = RIGHT; }
                    }
                }
                sideOf[ei * 2] = sa;
                sideOf[ei * 2 + 1] = sb;

                // Cross coordinate of the next point on the path, per end.
                P2 nextFrom = e.pts.empty() ? center(e.to) : e.pts.front();
                P2 nextTo = e.pts.empty() ? center(e.from) : e.pts.back();
                bool aHoriz = (sa == RIGHT || sa == LEFT), bHoriz = (sb == RIGHT || sb == LEFT);
                slots[(size_t)e.from * 4 + sa].push_back({(int)ei, 0, aHoriz ? nextFrom.y : nextFrom.x});
                slots[(size_t)e.to * 4 + sb].push_back({(int)ei, 1, bHoriz ? nextTo.y : nextTo.x});
            }

            for (int v = 0; v < n; ++v)
                for (int s = 0; s < 4; ++s)
                {
                    std::vector<End> &list = slots[(size_t)v * 4 + s];
                    std::stable_sort(list.begin(), list.end(), [](const End &a, const End &b)
                                     { return a.key < b.key; });
                    const Node &nd = nodes[v];
                    const int m = (int)list.size();
                    for (int k = 0; k < m; ++k)
                    {
                        float t = m == 1 ? 0.5f : 0.14f + 0.72f * (float)k / (float)(m - 1);
                        P2 p, nrm;
                        switch (s)
                        {
                        case RIGHT: p = {nd.x + nd.w, nd.y + nd.h * t}; nrm = {1.f, 0.f}; break;
                        case LEFT: p = {nd.x, nd.y + nd.h * t}; nrm = {-1.f, 0.f}; break;
                        case BOTTOM: p = {nd.x + nd.w * t, nd.y + nd.h}; nrm = {0.f, 1.f}; break;
                        default: p = {nd.x + nd.w * t, nd.y}; nrm = {0.f, -1.f}; break;
                        }
                        Edge &e = edges[list[k].edge];
                        if (list[k].which == 0)
                        {
                            e.p0 = p;
                            e.n0 = nrm;
                        }
                        else
                        {
                            e.p1 = p;
                            e.n1 = nrm;
                        }
                    }
                }
        }

        // Bounding box of modules and waypoints at their current positions.
        void bounds(float &x0, float &y0, float &x1, float &y1) const
        {
            x0 = y0 = 1e30f;
            x1 = y1 = -1e30f;
            for (const Node &n : nodes)
            {
                x0 = std::min(x0, n.x);
                y0 = std::min(y0, n.y);
                x1 = std::max(x1, n.x + n.w);
                y1 = std::max(y1, n.y + n.h);
            }
            for (const Edge &e : edges)
                for (const P2 &p : e.pts)
                {
                    x0 = std::min(x0, p.x);
                    y0 = std::min(y0, p.y);
                    x1 = std::max(x1, p.x);
                    y1 = std::max(y1, p.y);
                }
            if (nodes.empty())
                x0 = y0 = x1 = y1 = 0.f;
        }
    };

    // ------------------------------------------------------------------
    // Minimal PNG writer (stored deflate blocks, no compression).
    // ------------------------------------------------------------------
    inline uint32_t crc32(uint32_t crc, const uint8_t *p, size_t n)
    {
        static uint32_t table[256];
        static bool init = false;
        if (!init)
        {
            for (uint32_t i = 0; i < 256; ++i)
            {
                uint32_t c = i;
                for (int k = 0; k < 8; ++k)
                    c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
                table[i] = c;
            }
            init = true;
        }
        crc = ~crc;
        for (size_t i = 0; i < n; ++i)
            crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
        return ~crc;
    }

    inline void put32(std::vector<uint8_t> &v, uint32_t x)
    {
        v.push_back(x >> 24);
        v.push_back(x >> 16);
        v.push_back(x >> 8);
        v.push_back(x);
    }

    inline void chunk(std::vector<uint8_t> &out, const char *type, const std::vector<uint8_t> &data)
    {
        put32(out, (uint32_t)data.size());
        size_t start = out.size();
        out.insert(out.end(), type, type + 4);
        out.insert(out.end(), data.begin(), data.end());
        put32(out, crc32(0, &out[start], out.size() - start));
    }

    // rgba: straight (non-premultiplied) 8-bit RGBA, top row first.
    inline bool writePng(const std::string &path, int w, int h, const uint8_t *rgba)
    {
        if (w <= 0 || h <= 0)
            return false;
        std::vector<uint8_t> raw;
        raw.reserve((size_t)h * ((size_t)w * 4 + 1));
        for (int y = 0; y < h; ++y)
        {
            raw.push_back(0); // filter: none
            raw.insert(raw.end(), rgba + (size_t)y * w * 4, rgba + (size_t)(y + 1) * w * 4);
        }
        std::vector<uint8_t> z = {0x78, 0x01};
        size_t pos = 0;
        do
        {
            size_t len = std::min<size_t>(65535, raw.size() - pos);
            bool last = pos + len >= raw.size();
            z.push_back(last ? 1 : 0);
            z.push_back(len & 0xFF);
            z.push_back(len >> 8);
            z.push_back(~len & 0xFF);
            z.push_back((~len >> 8) & 0xFF);
            z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + len);
            pos += len;
        } while (pos < raw.size());
        uint32_t a = 1, b = 0;
        for (uint8_t c : raw)
        {
            a = (a + c) % 65521;
            b = (b + a) % 65521;
        }
        put32(z, (b << 16) | a);

        std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
        std::vector<uint8_t> ihdr;
        put32(ihdr, (uint32_t)w);
        put32(ihdr, (uint32_t)h);
        ihdr.push_back(8); // bit depth
        ihdr.push_back(6); // RGBA
        ihdr.push_back(0);
        ihdr.push_back(0);
        ihdr.push_back(0);
        chunk(png, "IHDR", ihdr);
        chunk(png, "IDAT", z);
        chunk(png, "IEND", {});

        FILE *f = std::fopen(path.c_str(), "wb");
        if (!f)
            return false;
        bool ok = std::fwrite(png.data(), 1, png.size(), f) == png.size();
        std::fclose(f);
        return ok;
    }

} // namespace pg