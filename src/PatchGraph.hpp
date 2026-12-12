#pragma once
// Rack-independent helpers for PatchDesign: a layered graph layout with
// crossing minimisation, orthogonal cable routing, and a dependency-free
// PNG writer.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <queue>
#include <string>
#include <utility>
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
        float x = 0.f, y = 0.f;         // current top-left (base position + user offset)
        float baseX = 0.f, baseY = 0.f; // top-left chosen by layout()
        bool moved = false;             // set by the caller when the user dragged it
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
        std::vector<P2> path; // final orthogonal polyline, p0 ... p1 (from route())
        bool soft = false;    // tree style: a cable that is not part of the tree (drawn dashed)
        bool hasBase = false; // tree style: path as laid out, restored when no module of it was dragged
        std::vector<P2> base;
        P2 b0, b1, bn0, bn1;
        P2 p0, p1;            // anchor points on the two nodes (from route())
        P2 n0, n1;            // outward normals at the anchors
    };

    struct Graph
    {
        std::vector<Node> nodes; // kept sorted by id
        std::vector<Edge> edges;
        float width = 0.f, height = 0.f; // extent of the base layout
        std::vector<float> layerStart, layerSize; // main-axis start / thickness of every layer
        bool tree = false;                        // set by layoutTree(): route() then restores / elbows the stored paths
        bool star = false;                        // set by layoutStar(): route() then uses the star routing
        int hub = -1;                             // node index of the star's centre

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
        // The order of modules inside the layers is optimised to minimise cable
        // crossings. Node sizes must be set. Ends by calling route().
        void layout(bool leftToRight, float layerGap, float nodeGap)
        {
            const int n = (int)nodes.size();
            width = height = 0.f;
            layerStart.clear();
            layerSize.clear();
            star = false;
            tree = false;
            hub = -1;
            for (Edge &e : edges)
                e.soft = e.hasBase = false;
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

            // 4. Order inside each layer: barycentre sweeps plus a transpose
            // pass, keeping the ordering with the fewest crossings.
            std::vector<std::vector<int>> L(numLayers);
            for (int v = 0; v < total; ++v)
                L[xl[v]].push_back(v);
            std::vector<int> pos(total, 0);
            std::vector<float> rank(total, 0.5f);
            auto updateRanks = [&](int l)
            {
                for (size_t i = 0; i < L[l].size(); ++i)
                {
                    pos[L[l][i]] = (int)i;
                    rank[L[l][i]] = L[l].size() > 1 ? (float)i / (float)(L[l].size() - 1) : 0.5f;
                }
            };
            for (int l = 0; l < numLayers; ++l)
                updateRanks(l);

            // Crossings between layer l and l + 1.
            auto crossBetween = [&](int l) -> int
            {
                std::vector<std::pair<int, int>> ls;
                for (int v : L[l])
                    for (int w : nb[v])
                        if (xl[w] == l + 1)
                            ls.push_back({pos[v], pos[w]});
                int c = 0;
                for (size_t i = 0; i < ls.size(); ++i)
                    for (size_t j = i + 1; j < ls.size(); ++j)
                        if ((ls[i].first - ls[j].first) * (ls[i].second - ls[j].second) < 0)
                            c++;
                return c;
            };
            auto totalCross = [&]() -> int
            {
                int c = 0;
                for (int l = 0; l + 1 < numLayers; ++l)
                    c += crossBetween(l);
                return c;
            };
            auto localCross = [&](int l) -> int
            {
                return (l > 0 ? crossBetween(l - 1) : 0) + (l + 1 < numLayers ? crossBetween(l) : 0);
            };
            auto transpose = [&]()
            {
                bool improved = true;
                for (int guard = 0; improved && guard < 20; ++guard)
                {
                    improved = false;
                    for (int l = 0; l < numLayers; ++l)
                        for (size_t i = 0; i + 1 < L[l].size(); ++i)
                        {
                            int before = localCross(l);
                            std::swap(L[l][i], L[l][i + 1]);
                            updateRanks(l);
                            if (localCross(l) < before)
                                improved = true;
                            else
                            {
                                std::swap(L[l][i], L[l][i + 1]);
                                updateRanks(l);
                            }
                        }
                }
            };

            int bestCross = totalCross();
            std::vector<std::vector<int>> bestL = L;
            for (int iter = 0; iter < 24 && bestCross > 0; ++iter)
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
                transpose();
                int cr = totalCross();
                if (cr < bestCross)
                {
                    bestCross = cr;
                    bestL = L;
                }
            }
            L = bestL;
            for (int l = 0; l < numLayers; ++l)
                updateRanks(l);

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

            // Every gap between two layers needs room for one channel per cable
            // that changes its cross position there.
            std::vector<int> segCnt(std::max(1, numLayers), 0);
            for (size_t ei = 0; ei < edges.size(); ++ei)
            {
                int lo = edges[ei].from, hi = edges[ei].to;
                if (layer[lo] > layer[hi])
                    std::swap(lo, hi);
                std::vector<int> st;
                st.push_back(lo);
                for (int d : chain[ei])
                    st.push_back(d);
                st.push_back(hi);
                for (size_t k = 0; k + 1 < st.size(); ++k)
                {
                    int a = st[k], b = st[k + 1];
                    if (xl[a] == xl[b])
                        continue;
                    segCnt[std::min(xl[a], xl[b])]++;
                }
            }
            float mainPos = 0.f;
            for (int l = 0; l < numLayers; ++l)
            {
                mainStart[l] = mainPos;
                float gap = layerGap + 11.f * (float)std::max(0, segCnt[l] - 3);
                mainPos += layerMain[l] + gap;
            }
            mainPos = mainStart[numLayers - 1] + layerMain[numLayers - 1]; // drop the trailing gap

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
                P2 p = toXY(m, c[v] - crossSize(v) * 0.5f);
                nodes[v].baseX = nodes[v].x = p.x;
                nodes[v].baseY = nodes[v].y = p.y;
                nodes[v].moved = false;
            }
            width = leftToRight ? mainPos : maxC;
            height = leftToRight ? maxC : mainPos;
            layerStart = mainStart;
            layerSize = layerMain;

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

        // Works out where every arrow starts and ends, and the orthogonal path
        // between them, from the current node positions. Arrows that share a
        // side of a module are spread along it in the order of where they are
        // heading. Inside every gap between two layers each cable gets its own
        // vertical channel, ordered so that channels cross as little as possible.
        void route(bool leftToRight)
        {
            if (star)
            {
                routeStar();
                return;
            }
            if (tree)
            {
                routeTree();
                return;
            }
            struct End
            {
                int edge, which; // which: 0 = leaves `from`, 1 = arrives at `to`
                float key;       // cross position of where the arrow goes next
            };
            const int n = (int)nodes.size();
            std::vector<std::vector<End>> slots((size_t)n * 4);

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

            // ---------------- orthogonal paths ----------------
            auto M = [&](const P2 &p) { return leftToRight ? p.x : p.y; };
            auto C = [&](const P2 &p) { return leftToRight ? p.y : p.x; };
            auto mk = [&](float m, float c) { return leftToRight ? P2(m, c) : P2(c, m); };

            struct Seg
            {
                int edge;
                float yl, yr; // cross position at the low-main and high-main end of the gap
                float xc;     // main position of the vertical channel
                bool needs;   // false when the segment is a straight line
            };
            std::vector<Seg> segs;
            std::vector<std::vector<int>> edgeSegs(edges.size());
            std::vector<std::vector<P2>> stations(edges.size());
            std::vector<char> layered(edges.size(), 0);
            const int G = (int)layerStart.size() - 1;
            std::vector<std::vector<int>> byGap(std::max(0, G));

            for (size_t ei = 0; ei < edges.size(); ++ei)
            {
                Edge &e = edges[ei];
                const Node &a = nodes[e.from], &b = nodes[e.to];
                const int dl = b.layer - a.layer;
                const int steps = (int)e.pts.size() + 1;
                bool ok = !(a.moved || b.moved) && dl != 0 && std::abs(dl) == steps &&
                          std::max(a.layer, b.layer) < (int)layerStart.size();
                if (!ok)
                    continue;
                layered[ei] = 1;
                std::vector<P2> &st = stations[ei];
                st.push_back(e.p0);
                for (const P2 &w : e.pts)
                    st.push_back(w);
                st.push_back(e.p1);
                const int sgn = dl > 0 ? 1 : -1;
                for (size_t k = 0; k + 1 < st.size(); ++k)
                {
                    int la = a.layer + sgn * (int)k, lb = la + sgn;
                    int g = std::min(la, lb);
                    Seg s;
                    s.edge = (int)ei;
                    float ca = C(st[k]), cb = C(st[k + 1]);
                    s.yl = sgn > 0 ? ca : cb;
                    s.yr = sgn > 0 ? cb : ca;
                    s.xc = 0.5f * (M(st[k]) + M(st[k + 1]));
                    s.needs = std::fabs(ca - cb) > 0.5f;
                    segs.push_back(s);
                    edgeSegs[ei].push_back((int)segs.size() - 1);
                    if (s.needs && g >= 0 && g < G)
                        byGap[g].push_back((int)segs.size() - 1);
                }
            }

            auto inside = [](float y, float p, float q)
            { return y > std::min(p, q) + 0.5f && y < std::max(p, q) - 0.5f; };
            for (int g = 0; g < G; ++g)
            {
                std::vector<int> &ids = byGap[g];
                const int m = (int)ids.size();
                if (!m)
                    continue;
                auto cost = [&](const std::vector<int> &o)
                {
                    int cc = 0;
                    for (int i = 0; i < m; ++i)
                        for (int j = i + 1; j < m; ++j)
                        {
                            const Seg &a = segs[o[i]], &b = segs[o[j]];
                            cc += inside(a.yr, b.yl, b.yr) + inside(b.yl, a.yl, a.yr);
                        }
                    return cc;
                };
                std::vector<int> downs, ups;
                for (int id : ids)
                    (segs[id].yr > segs[id].yl ? downs : ups).push_back(id);
                std::sort(downs.begin(), downs.end(), [&](int a, int b)
                          { return segs[a].yl > segs[b].yl; });
                std::sort(ups.begin(), ups.end(), [&](int a, int b)
                          { return segs[a].yl < segs[b].yl; });
                std::vector<int> o1 = downs, o2 = ups;
                o1.insert(o1.end(), ups.begin(), ups.end());
                o2.insert(o2.end(), downs.begin(), downs.end());
                std::vector<int> best = cost(o1) <= cost(o2) ? o1 : o2;
                int bc = cost(best);
                for (int pass = 0; pass < 40; ++pass)
                {
                    bool improved = false;
                    for (int i = 0; i + 1 < m; ++i)
                    {
                        std::swap(best[i], best[i + 1]);
                        int cc = cost(best);
                        if (cc < bc)
                        {
                            bc = cc;
                            improved = true;
                        }
                        else
                            std::swap(best[i], best[i + 1]);
                    }
                    if (!improved)
                        break;
                }
                float gL = layerStart[g] + layerSize[g], gR = layerStart[g + 1];
                for (int k = 0; k < m; ++k)
                    segs[best[k]].xc = gL + (gR - gL) * (float)(k + 1) / (float)(m + 1);
            }

            auto elbow = [&](const Edge &e)
            {
                const float S = 14.f;
                P2 a(e.p0.x + e.n0.x * S, e.p0.y + e.n0.y * S), b(e.p1.x + e.n1.x * S, e.p1.y + e.n1.y * S);
                std::vector<P2> v;
                v.push_back(e.p0);
                v.push_back(a);
                bool h0 = e.n0.y == 0.f, h1 = e.n1.y == 0.f;
                if (h0 && h1)
                {
                    float mx = (a.x + b.x) * 0.5f;
                    v.push_back(P2(mx, a.y));
                    v.push_back(P2(mx, b.y));
                }
                else if (!h0 && !h1)
                {
                    float my = (a.y + b.y) * 0.5f;
                    v.push_back(P2(a.x, my));
                    v.push_back(P2(b.x, my));
                }
                else if (h0)
                    v.push_back(P2(b.x, a.y));
                else
                    v.push_back(P2(a.x, b.y));
                v.push_back(b);
                v.push_back(e.p1);
                return v;
            };

            for (size_t ei = 0; ei < edges.size(); ++ei)
            {
                Edge &e = edges[ei];
                std::vector<P2> raw;
                if (!layered[ei])
                    raw = elbow(e);
                else
                {
                    const std::vector<P2> &st = stations[ei];
                    raw.push_back(st[0]);
                    for (size_t k = 0; k + 1 < st.size(); ++k)
                    {
                        const Seg &s = segs[edgeSegs[ei][k]];
                        if (s.needs)
                        {
                            raw.push_back(mk(s.xc, C(st[k])));
                            raw.push_back(mk(s.xc, C(st[k + 1])));
                        }
                        raw.push_back(st[k + 1]);
                    }
                }
                // Drop repeated and collinear points.
                std::vector<P2> clean;
                for (const P2 &p : raw)
                {
                    if (!clean.empty() && std::fabs(clean.back().x - p.x) < 0.01f && std::fabs(clean.back().y - p.y) < 0.01f)
                        continue;
                    while (clean.size() >= 2)
                    {
                        const P2 &a = clean[clean.size() - 2], &b = clean.back();
                        float cr = (b.x - a.x) * (p.y - b.y) - (b.y - a.y) * (p.x - b.x);
                        if (std::fabs(cr) < 0.01f)
                            clean.pop_back();
                        else
                            break;
                    }
                    clean.push_back(p);
                }
                e.path = clean;
            }
        }

        // ------------------------------------------------------------------
        // Star topology. The module with the most cables sits in the middle,
        // the others on a ring around it. Cables to the hub are straight
        // spokes inside the ring (they can never cross each other). Cables
        // between two ring modules run on arcs outside the ring, nested in
        // lanes, so they never touch a spoke. The ring order is searched to
        // minimise interleaving arcs, the only crossings left.
        // ------------------------------------------------------------------
        static bool rayRect(P2 o, float dx, float dy, float rx, float ry, float rw, float rh, float &t0, float &t1)
        {
            float lo = -1e30f, hi = 1e30f;
            const float O[2] = {o.x, o.y}, D[2] = {dx, dy}, A[2] = {rx, ry}, B[2] = {rx + rw, ry + rh};
            for (int k = 0; k < 2; ++k)
            {
                if (std::fabs(D[k]) < 1e-9f)
                {
                    if (O[k] < A[k] || O[k] > B[k])
                        return false;
                    continue;
                }
                float a = (A[k] - O[k]) / D[k], b = (B[k] - O[k]) / D[k];
                if (a > b)
                    std::swap(a, b);
                lo = std::max(lo, a);
                hi = std::min(hi, b);
            }
            t0 = lo;
            t1 = hi;
            return hi >= lo && hi > 0.f;
        }

        void layoutStar(float gap)
        {
            const int n = (int)nodes.size();
            width = height = 0.f;
            layerStart.clear();
            layerSize.clear();
            star = true;
            tree = false;
            hub = -1;
            for (Edge &e : edges)
                e.soft = e.hasBase = false;
            if (n == 0)
                return;
            for (Edge &e : edges)
            {
                e.via.clear();
                e.pts.clear();
                e.path.clear();
            }

            // Hub: the module with the most cables.
            std::vector<int> deg(n, 0);
            for (const Edge &e : edges)
            {
                deg[e.from] += e.count;
                deg[e.to] += e.count;
            }
            hub = 0;
            for (int v = 1; v < n; ++v)
                if (deg[v] > deg[hub])
                    hub = v;

            std::vector<int> ring;
            for (int v = 0; v < n; ++v)
                if (v != hub)
                    ring.push_back(v);
            const int m = (int)ring.size();

            // Cables between ring modules (these become outer arcs).
            struct RE
            {
                int a, b;
            };
            std::vector<RE> re;
            std::vector<std::vector<int>> adj(n, std::vector<int>(n, 0));
            for (const Edge &e : edges)
                if (e.from != hub && e.to != hub)
                {
                    re.push_back({e.from, e.to});
                    adj[e.from][e.to]++;
                    adj[e.to][e.from]++;
                }

            if (m > 2 && !re.empty())
            {
                std::vector<int> pos(n, 0);
                auto cost = [&](const std::vector<int> &o) -> long
                {
                    for (int i = 0; i < m; ++i)
                        pos[o[i]] = i;
                    long cr = 0, span = 0;
                    for (size_t i = 0; i < re.size(); ++i)
                    {
                        int a = pos[re[i].a], b = pos[re[i].b];
                        if (a > b)
                            std::swap(a, b);
                        int d = b - a;
                        span += std::min(d, m - d);
                        for (size_t j = i + 1; j < re.size(); ++j)
                        {
                            if (re[j].a == re[i].a || re[j].a == re[i].b || re[j].b == re[i].a || re[j].b == re[i].b)
                                continue;
                            int c = pos[re[j].a], dd = pos[re[j].b];
                            bool ic = c > a && c < b, id = dd > a && dd < b;
                            if (ic != id)
                                cr++;
                        }
                    }
                    return cr * 1000 + span;
                };
                auto climb = [&](std::vector<int> o) -> std::pair<long, std::vector<int>>
                {
                    long c = cost(o);
                    for (int round = 0; round < 60; ++round)
                    {
                        bool imp = false;
                        for (int i = 0; i < m; ++i)
                            for (int j = i + 1; j < m; ++j)
                            {
                                std::swap(o[i], o[j]);
                                long c2 = cost(o);
                                if (c2 < c)
                                {
                                    c = c2;
                                    imp = true;
                                }
                                else
                                    std::swap(o[i], o[j]);
                            }
                        for (int i = 0; i < m; ++i)
                            for (int j = 0; j < m; ++j)
                            {
                                if (i == j)
                                    continue;
                                std::vector<int> t = o;
                                int v = t[i];
                                t.erase(t.begin() + i);
                                t.insert(t.begin() + j, v);
                                long c2 = cost(t);
                                if (c2 < c)
                                {
                                    o = t;
                                    c = c2;
                                    imp = true;
                                }
                            }
                        if (!imp)
                            break;
                    }
                    return {c, o};
                };

                // Start 1: a chain that keeps connected modules next to each other.
                std::vector<int> chain, used(n, 0);
                auto rdeg = [&](int v)
                {
                    int s = 0;
                    for (int w = 0; w < n; ++w)
                        s += adj[v][w];
                    return s;
                };
                while ((int)chain.size() < m)
                {
                    int next = -1;
                    if (!chain.empty())
                    {
                        int best = 0;
                        for (int v : ring)
                            if (!used[v] && adj[chain.back()][v] > best)
                                best = adj[chain.back()][v], next = v;
                    }
                    if (next < 0)
                    {
                        int best = -1;
                        for (int v : ring)
                            if (!used[v] && rdeg(v) > best)
                                best = rdeg(v), next = v;
                    }
                    used[next] = 1;
                    chain.push_back(next);
                }
                auto bestRes = climb(chain);

                // More starts from shuffled orders (deterministic).
                uint32_t seed = 12345u;
                const int starts = m <= 9 ? 10 : (m <= 16 ? 5 : 2);
                for (int s = 0; s < starts && bestRes.first >= 1000; ++s)
                {
                    std::vector<int> o = ring;
                    for (int i = m - 1; i > 0; --i)
                    {
                        seed = seed * 1664525u + 1013904223u;
                        std::swap(o[i], o[(seed >> 8) % (uint32_t)(i + 1)]);
                    }
                    auto r = climb(o);
                    if (r.first < bestRes.first)
                        bestRes = r;
                }
                ring = bestRes.second;
            }

            // Placement: hub in the middle, ring radius grown until nothing overlaps.
            Node &H = nodes[hub];
            H.layer = 0;
            H.moved = false;
            H.baseX = H.x = -H.w * 0.5f;
            H.baseY = H.y = -H.h * 0.5f;
            for (int v : ring)
            {
                nodes[v].layer = 1;
                nodes[v].moved = false;
            }
            const float PI2 = 6.2831853f;
            auto place = [&](float R)
            {
                for (int k = 0; k < m; ++k)
                {
                    float th = -1.5707963f + PI2 * (float)k / (float)m;
                    Node &nd = nodes[ring[k]];
                    nd.baseX = nd.x = R * std::cos(th) - nd.w * 0.5f;
                    nd.baseY = nd.y = R * std::sin(th) - nd.h * 0.5f;
                }
            };
            auto overlap = [&](const Node &a, const Node &b, float mg)
            {
                return a.x < b.x + b.w + mg && b.x < a.x + a.w + mg && a.y < b.y + b.h + mg && b.y < a.y + a.h + mg;
            };
            float R = 50.f;
            for (int it = 0; it < 3000; ++it)
            {
                place(R);
                bool ok = true;
                for (int i = 0; i < m && ok; ++i)
                {
                    if (overlap(nodes[ring[i]], H, gap * 1.8f))
                        ok = false;
                    for (int j = i + 1; j < m && ok; ++j)
                        if (overlap(nodes[ring[i]], nodes[ring[j]], gap * 0.8f))
                            ok = false;
                }
                if (ok)
                    break;
                R += 5.f;
            }
            routeStar();
            float x0, y0, x1, y1;
            bounds(x0, y0, x1, y1);
            width = x1 - x0;
            height = y1 - y0;
        }

        void routeStar()
        {
            const int n = (int)nodes.size();
            if (hub < 0 || hub >= n)
                return;
            auto ctr = [&](int v)
            { return P2(nodes[v].x + nodes[v].w * 0.5f, nodes[v].y + nodes[v].h * 0.5f); };
            const P2 hc = ctr(hub);
            for (Edge &e : edges)
            {
                e.path.clear();
                e.pts.clear();
            }

            // Spokes: straight lines between the hub and a ring module. Two
            // opposite cables between the same pair run side by side.
            for (Edge &e : edges)
            {
                if (e.from != hub && e.to != hub)
                    continue;
                P2 c0 = ctr(e.from), c1 = ctr(e.to);
                float dx = c1.x - c0.x, dy = c1.y - c0.y, L = std::hypot(dx, dy);
                if (L < 1e-3f)
                {
                    dx = 1.f;
                    dy = 0.f;
                    L = 1.f;
                }
                const float ux = dx / L, uy = dy / L;
                bool both = false;
                for (const Edge &o : edges)
                    if (o.from == e.to && o.to == e.from)
                        both = true;
                const float s = both ? 4.f : 0.f;
                P2 s0(c0.x - uy * s, c0.y + ux * s), s1(c1.x - uy * s, c1.y + ux * s);
                const Node &A = nodes[e.from], &B = nodes[e.to];
                float a0 = 0.f, a1 = 0.f, b0 = 0.f, b1 = 0.f;
                rayRect(s0, ux, uy, A.x, A.y, A.w, A.h, a0, a1);
                rayRect(s1, -ux, -uy, B.x, B.y, B.w, B.h, b0, b1);
                e.p0 = P2(s0.x + ux * a1, s0.y + uy * a1);
                e.p1 = P2(s1.x - ux * b1, s1.y - uy * b1);
                e.n0 = P2(ux, uy);
                e.n1 = P2(-ux, -uy);
                e.path.push_back(e.p0);
                e.path.push_back(e.p1);
            }

            // Arcs between ring modules, outside the ring.
            const float PI = 3.14159265f, TWO = 6.2831853f;
            auto wrap = [&](float a)
            {
                while (a > PI)
                    a -= TWO;
                while (a <= -PI)
                    a += TWO;
                return a;
            };
            auto wrap02 = [&](float a)
            {
                while (a >= TWO)
                    a -= TWO;
                while (a < 0.f)
                    a += TWO;
                return a > TWO - 1e-4f ? 0.f : a;
            };
            struct Arc
            {
                int edge;
                float ts, L, d;
                int level;
                float off[2], phi[2], t[2];
            };
            std::vector<Arc> arcs;
            std::vector<float> th(n, 0.f);
            for (int v = 0; v < n; ++v)
                if (v != hub)
                {
                    P2 c = ctr(v);
                    th[v] = std::atan2(c.y - hc.y, c.x - hc.x);
                }
            for (size_t ei = 0; ei < edges.size(); ++ei)
            {
                const Edge &e = edges[ei];
                if (e.from == hub || e.to == hub)
                    continue;
                Arc a{};
                a.edge = (int)ei;
                a.d = wrap(th[e.to] - th[e.from]);
                a.ts = a.d >= 0.f ? th[e.from] : th[e.to];
                a.L = std::fabs(a.d);
                arcs.push_back(a);
            }
            const int na = (int)arcs.size();
            if (!na)
                return;

            // Lane of every arc: nested arcs sit inside the arcs that contain them.
            std::vector<int> ord(na);
            for (int i = 0; i < na; ++i)
                ord[i] = i;
            std::stable_sort(ord.begin(), ord.end(), [&](int a, int b)
                             { return arcs[a].L < arcs[b].L; });
            for (int oi = 0; oi < na; ++oi)
            {
                Arc &X = arcs[ord[oi]];
                X.level = 0;
                for (int oj = 0; oj < oi; ++oj)
                {
                    const Arc &Y = arcs[ord[oj]];
                    if (wrap02(Y.ts - X.ts) + Y.L <= X.L + 1e-4f)
                        X.level = std::max(X.level, Y.level + 1);
                }
            }

            // Ports on the outer side of every module. Arcs reaching towards
            // smaller angles take the low side (inner lane first), arcs towards
            // larger angles the high side (outer lane first), so legs never
            // cross another arc.
            struct Port
            {
                int arc, which, dir, level;
            };
            std::vector<std::vector<Port>> ports(n);
            for (int i = 0; i < na; ++i)
            {
                const Edge &e = edges[arcs[i].edge];
                int df = arcs[i].d >= 0.f ? 1 : -1;
                ports[e.from].push_back({i, 0, df, arcs[i].level});
                ports[e.to].push_back({i, 1, -df, arcs[i].level});
            }
            float base = 0.f;
            for (int v = 0; v < n; ++v)
            {
                if (ports[v].empty())
                    continue;
                std::vector<Port> lo, hi;
                for (const Port &p : ports[v])
                    (p.dir < 0 ? lo : hi).push_back(p);
                std::sort(lo.begin(), lo.end(), [](const Port &a, const Port &b)
                          { return a.level < b.level; });
                std::sort(hi.begin(), hi.end(), [](const Port &a, const Port &b)
                          { return a.level > b.level; });
                lo.insert(lo.end(), hi.begin(), hi.end());
                P2 c = ctr(v);
                float Rn = std::max(40.f, std::hypot(c.x - hc.x, c.y - hc.y));
                float delta = std::min(0.12f, 11.f / Rn);
                const int M = (int)lo.size();
                const Node &nd = nodes[v];
                for (int k = 0; k < M; ++k)
                {
                    float off = ((float)k - (float)(M - 1) * 0.5f) * delta;
                    float t0 = 0.f, t1 = 0.f;
                    bool hit = false;
                    for (int tries = 0; tries < 7 && !hit; ++tries)
                    {
                        hit = rayRect(hc, std::cos(th[v] + off), std::sin(th[v] + off), nd.x, nd.y, nd.w, nd.h, t0, t1);
                        if (!hit)
                            off *= 0.5f;
                    }
                    if (!hit)
                    {
                        off = 0.f;
                        t1 = Rn + nd.h * 0.5f;
                    }
                    Arc &a = arcs[lo[k].arc];
                    a.off[lo[k].which] = off;
                    a.phi[lo[k].which] = th[v] + off;
                    a.t[lo[k].which] = t1;
                    base = std::max(base, t1 + 14.f);
                }
            }

            for (Arc &a : arcs)
            {
                Edge &e = edges[a.edge];
                const float r = base + 13.f * (float)a.level;
                auto at = [&](float phi, float rad)
                { return P2(hc.x + std::cos(phi) * rad, hc.y + std::sin(phi) * rad); };
                e.p0 = at(a.phi[0], a.t[0]);
                e.p1 = at(a.phi[1], a.t[1]);
                e.n0 = P2(std::cos(a.phi[0]), std::sin(a.phi[0]));
                e.n1 = P2(std::cos(a.phi[1]), std::sin(a.phi[1]));
                float delta = a.d + (a.off[1] - a.off[0]);
                int steps = std::max(2, (int)std::ceil(std::fabs(delta) / 0.1f));
                e.path.push_back(e.p0);
                for (int k = 0; k <= steps; ++k)
                    e.path.push_back(at(a.phi[0] + delta * (float)k / (float)steps, r));
                e.path.push_back(e.p1);
            }
        }

        // ------------------------------------------------------------------
        // Tree style. Every module becomes a node of a spanning forest: the
        // roots are the pure sources (or, when that leaves fewer cables
        // outside the tree, the pure sinks), a module's parent is a module it
        // is cabled to one level closer to the root. Parents are centred over
        // their children and the children of a parent share one bus line, so
        // the tree itself never crosses. Cables that are not part of the tree
        // ("cross links", drawn dashed) get their own lanes in the gaps between
        // the levels, or run in the margin when they span several levels. The
        // order of the siblings is chosen to keep cross links short.
        // ------------------------------------------------------------------
        static void tidyPath(std::vector<P2> &raw)
        {
            std::vector<P2> clean;
            for (const P2 &p : raw)
            {
                if (!clean.empty() && std::fabs(clean.back().x - p.x) < 0.01f && std::fabs(clean.back().y - p.y) < 0.01f)
                    continue;
                while (clean.size() >= 2)
                {
                    const P2 &a = clean[clean.size() - 2], &b = clean.back();
                    float cr = (b.x - a.x) * (p.y - b.y) - (b.y - a.y) * (p.x - b.x);
                    if (std::fabs(cr) < 0.01f)
                        clean.pop_back();
                    else
                        break;
                }
                clean.push_back(p);
            }
            raw = clean;
        }

        // Plain elbow between two modules, used once a module has been dragged.
        void freeRoute(Edge &e)
        {
            const Node &a = nodes[e.from], &b = nodes[e.to];
            P2 ca(a.x + a.w * 0.5f, a.y + a.h * 0.5f), cb(b.x + b.w * 0.5f, b.y + b.h * 0.5f);
            float gx = std::max(b.x - (a.x + a.w), a.x - (b.x + b.w));
            float gy = std::max(b.y - (a.y + a.h), a.y - (b.y + b.h));
            std::vector<P2> v;
            if (gx >= gy)
            {
                float s = cb.x >= ca.x ? 1.f : -1.f;
                e.p0 = P2(s > 0 ? a.x + a.w : a.x, ca.y);
                e.p1 = P2(s > 0 ? b.x : b.x + b.w, cb.y);
                e.n0 = P2(s, 0.f);
                e.n1 = P2(-s, 0.f);
                float mx = (e.p0.x + e.p1.x) * 0.5f;
                v = {e.p0, P2(mx, e.p0.y), P2(mx, e.p1.y), e.p1};
            }
            else
            {
                float s = cb.y >= ca.y ? 1.f : -1.f;
                e.p0 = P2(ca.x, s > 0 ? a.y + a.h : a.y);
                e.p1 = P2(cb.x, s > 0 ? b.y : b.y + b.h);
                e.n0 = P2(0.f, s);
                e.n1 = P2(0.f, -s);
                float my = (e.p0.y + e.p1.y) * 0.5f;
                v = {e.p0, P2(e.p0.x, my), P2(e.p1.x, my), e.p1};
            }
            tidyPath(v);
            e.path = v;
        }

        void routeTree()
        {
            for (Edge &e : edges)
            {
                const Node &a = nodes[e.from], &b = nodes[e.to];
                if (!a.moved && !b.moved && e.hasBase)
                {
                    e.path = e.base;
                    e.p0 = e.b0;
                    e.p1 = e.b1;
                    e.n0 = e.bn0;
                    e.n1 = e.bn1;
                }
                else
                    freeRoute(e);
            }
        }

        void layoutTree(bool leftToRight, float layerGap, float nodeGap)
        {
            const int n = (int)nodes.size();
            width = height = 0.f;
            layerStart.clear();
            layerSize.clear();
            star = false;
            hub = -1;
            tree = true;
            for (Edge &e : edges)
            {
                e.via.clear();
                e.pts.clear();
                e.path.clear();
                e.soft = false;
                e.hasBase = false;
            }
            if (n == 0)
                return;

            std::vector<int> degAll(n, 0);
            for (const Edge &e : edges)
            {
                degAll[e.from] += e.count;
                degAll[e.to] += e.count;
            }

            // 1. Spanning forest, built twice (roots = sources / roots = sinks).
            struct Forest
            {
                std::vector<int> parent, depth, roots;
                std::vector<std::vector<int>> kids;
                int cross = 0;
            };
            auto build = [&](bool rev) -> Forest
            {
                Forest f;
                f.parent.assign(n, -1);
                f.depth.assign(n, -1);
                f.kids.assign(n, std::vector<int>());
                std::vector<std::vector<int>> down(n), up(n);
                for (const Edge &e : edges)
                {
                    int a = rev ? e.to : e.from, b = rev ? e.from : e.to; // a sits above b
                    down[a].push_back(b);
                    up[b].push_back(a);
                }
                std::vector<int> queue;
                auto bfs = [&](size_t from)
                {
                    for (size_t q = from; q < queue.size(); ++q)
                        for (int w : down[queue[q]])
                            if (f.depth[w] < 0)
                            {
                                f.depth[w] = f.depth[queue[q]] + 1;
                                queue.push_back(w);
                            }
                };
                for (int v = 0; v < n; ++v)
                    if (up[v].empty())
                    {
                        f.depth[v] = 0;
                        f.roots.push_back(v);
                        queue.push_back(v);
                    }
                bfs(0);
                for (;;) // modules only reachable through a loop
                {
                    int best = -1;
                    for (int v = 0; v < n; ++v)
                        if (f.depth[v] < 0 && (best < 0 || degAll[v] > degAll[best]))
                            best = v;
                    if (best < 0)
                        break;
                    f.depth[best] = 0;
                    f.roots.push_back(best);
                    size_t from = queue.size();
                    queue.push_back(best);
                    bfs(from);
                }
                std::vector<int> order(n);
                for (int i = 0; i < n; ++i)
                    order[i] = i;
                std::stable_sort(order.begin(), order.end(), [&](int a, int b)
                                 { return f.depth[a] < f.depth[b]; });
                for (int v : order)
                {
                    if (f.depth[v] == 0)
                        continue;
                    int bp = -1;
                    for (int u : up[v])
                        if (f.depth[u] == f.depth[v] - 1 && (bp < 0 || f.kids[u].size() < f.kids[bp].size()))
                            bp = u;
                    f.parent[v] = bp;
                    if (bp >= 0)
                        f.kids[bp].push_back(v);
                }
                for (const Edge &e : edges)
                    if (f.parent[e.to] != e.from && f.parent[e.from] != e.to)
                        f.cross++;
                return f;
            };
            Forest F = build(false);
            {
                Forest F1 = build(true);
                if (F1.cross < F.cross)
                    F = F1;
            }
            std::vector<int> &depth = F.depth;
            std::vector<std::vector<int>> &kids = F.kids;
            std::vector<int> &roots = F.roots;
            auto isTreePair = [&](const Edge &e)
            { return F.parent[e.to] == e.from || F.parent[e.from] == e.to; };

            int L = 0;
            for (int v = 0; v < n; ++v)
            {
                nodes[v].layer = depth[v];
                nodes[v].moved = false;
                L = std::max(L, depth[v] + 1);
            }
            std::vector<int> byDepth(n);
            for (int i = 0; i < n; ++i)
                byDepth[i] = i;
            std::stable_sort(byDepth.begin(), byDepth.end(), [&](int a, int b)
                             { return depth[a] < depth[b]; });

            auto cs = [&](int v)
            { return leftToRight ? nodes[v].h : nodes[v].w; };
            auto ms = [&](int v)
            { return leftToRight ? nodes[v].w : nodes[v].h; };

            std::vector<std::vector<int>> xnb(n); // modules joined by cross links
            bool hasCross = false;
            for (const Edge &e : edges)
                if (!isTreePair(e))
                {
                    xnb[e.from].push_back(e.to);
                    xnb[e.to].push_back(e.from);
                    hasCross = true;
                }

            // 2. Cross positions: subtree spans, parents centred over children.
            std::vector<float> cc(n, 0.f);
            auto computePos = [&]()
            {
                std::vector<float> span(n, 0.f), start(n, 0.f);
                auto kidsTotal = [&](int v)
                {
                    float tot = 0.f;
                    for (size_t k = 0; k < kids[v].size(); ++k)
                        tot += span[kids[v][k]] + (k ? nodeGap : 0.f);
                    return tot;
                };
                for (int i = n - 1; i >= 0; --i)
                {
                    int v = byDepth[i];
                    span[v] = std::max(cs(v), kidsTotal(v));
                }
                float cur = 0.f;
                for (int r : roots)
                {
                    start[r] = cur;
                    cur += span[r] + nodeGap * 1.6f;
                }
                for (int i = 0; i < n; ++i)
                {
                    int v = byDepth[i];
                    float s = start[v] + (span[v] - kidsTotal(v)) * 0.5f;
                    for (int k : kids[v])
                    {
                        start[k] = s;
                        s += span[k] + nodeGap;
                    }
                }
                for (int i = n - 1; i >= 0; --i)
                {
                    int v = byDepth[i];
                    if (kids[v].empty())
                        cc[v] = start[v] + span[v] * 0.5f;
                    else
                    {
                        float mid = 0.5f * (cc[kids[v].front()] + cc[kids[v].back()]);
                        cc[v] = std::max(start[v] + cs(v) * 0.5f, std::min(mid, start[v] + span[v] - cs(v) * 0.5f));
                    }
                }
            };
            auto keyOf = [&](int v) -> float
            {
                float s = 0.f;
                int c = 0;
                std::vector<int> st{v};
                while (!st.empty())
                {
                    int x = st.back();
                    st.pop_back();
                    for (int y : xnb[x])
                        s += cc[y], c++;
                    for (int k : kids[x])
                        st.push_back(k);
                }
                return c ? s / (float)c : cc[v];
            };
            auto sortList = [&](std::vector<int> &lst)
            {
                if (lst.size() < 2)
                    return;
                std::vector<std::pair<float, int>> k;
                for (int v : lst)
                    k.push_back({keyOf(v), v});
                std::stable_sort(k.begin(), k.end(), [](const std::pair<float, int> &a, const std::pair<float, int> &b)
                                 { return a.first < b.first; });
                for (size_t i = 0; i < k.size(); ++i)
                    lst[i] = k[i].second;
            };
            auto costNow = [&]()
            {
                float c = 0.f;
                for (const Edge &e : edges)
                    if (!isTreePair(e))
                        c += std::fabs(cc[e.from] - cc[e.to]) + 30.f * (float)std::abs(depth[e.from] - depth[e.to]);
                return c;
            };
            computePos();
            if (hasCross)
            {
                float bestCost = costNow();
                auto bestKids = kids;
                auto bestRoots = roots;
                for (int it = 0; it < 8; ++it)
                {
                    for (int v = 0; v < n; ++v)
                        sortList(kids[v]);
                    sortList(roots);
                    computePos();
                    float c = costNow();
                    if (c < bestCost - 1e-3f)
                    {
                        bestCost = c;
                        bestKids = kids;
                        bestRoots = roots;
                    }
                }
                kids = bestKids;
                roots = bestRoots;
                computePos();
            }
            float minC = 1e30f, maxC = -1e30f;
            for (int v = 0; v < n; ++v)
            {
                minC = std::min(minC, cc[v] - cs(v) * 0.5f);
                maxC = std::max(maxC, cc[v] + cs(v) * 0.5f);
            }
            for (int v = 0; v < n; ++v)
                cc[v] -= minC;
            maxC -= minC;

            // 3. Cross links and the lanes they need in every gap.
            struct XL
            {
                int edge, u, w; // u is the upper module (or the left one on the same level)
                bool far = false, ushape = false;
                int gu = 0, gw = 0, side = 1;
                float X = 0.f, offU = 0.f, offW = 0.f, laneU = 0.f, laneW = 0.f;
            };
            std::vector<XL> xs;
            std::vector<int> lanes(L, 0);
            for (size_t ei = 0; ei < edges.size(); ++ei)
            {
                const Edge &e = edges[ei];
                if (isTreePair(e))
                    continue;
                int a = e.from, b = e.to;
                XL x;
                x.edge = (int)ei;
                if (depth[a] < depth[b] || (depth[a] == depth[b] && cc[a] <= cc[b]))
                    x.u = a, x.w = b;
                else
                    x.u = b, x.w = a;
                x.ushape = depth[a] == depth[b];
                x.far = depth[x.w] > depth[x.u] + 1;
                x.gu = depth[x.u];
                x.gw = x.ushape ? x.gu : depth[x.w] - 1;
                lanes[x.gu]++;
                if (x.far)
                    lanes[x.gw]++;
                x.side = (cc[x.u] + cc[x.w]) * 0.5f < maxC * 0.5f ? -1 : 1;
                xs.push_back(x);
            }

            // 4. Main axis: level thickness and gap sizes.
            std::vector<float> thick(L, 0.f), mainStart(L, 0.f), gapStart(L, 0.f), gapSize(L, 0.f);
            for (int v = 0; v < n; ++v)
                thick[depth[v]] = std::max(thick[depth[v]], ms(v));
            float mp = 0.f;
            for (int l = 0; l < L; ++l)
            {
                mainStart[l] = mp;
                gapStart[l] = mp + thick[l];
                if (l < L - 1)
                    gapSize[l] = layerGap + 10.f * (float)lanes[l];
                else
                    gapSize[l] = lanes[l] ? 14.f + 10.f * (float)lanes[l] : 0.f;
                mp += thick[l] + gapSize[l];
            }
            layerStart = mainStart;
            layerSize = thick;
            auto toXY = [&](float m, float c)
            {
                P2 p;
                p.x = leftToRight ? m : c;
                p.y = leftToRight ? c : m;
                return p;
            };
            std::vector<float> topM(n), botM(n);
            for (int v = 0; v < n; ++v)
            {
                float m0 = mainStart[depth[v]] + (thick[depth[v]] - ms(v)) * 0.5f;
                topM[v] = m0;
                botM[v] = m0 + ms(v);
                P2 p = toXY(m0, cc[v] - cs(v) * 0.5f);
                nodes[v].baseX = nodes[v].x = p.x;
                nodes[v].baseY = nodes[v].y = p.y;
            }
            const P2 nMain = toXY(1.f, 0.f), nBack(-nMain.x, -nMain.y);

            // 5a. Margin lanes of the cross links that span several levels.
            for (int side = -1; side <= 1; side += 2)
            {
                std::vector<int> ids;
                for (size_t i = 0; i < xs.size(); ++i)
                    if (xs[i].far && xs[i].side == side)
                        ids.push_back((int)i);
                const int m = (int)ids.size();
                if (!m)
                    continue;
                std::stable_sort(ids.begin(), ids.end(), [&](int a, int b)
                                 { return xs[a].gw - xs[a].gu < xs[b].gw - xs[b].gu; });
                auto cost = [&](const std::vector<int> &o)
                {
                    int c = 0;
                    for (int a = 0; a < m; ++a)
                        for (int b = a + 1; b < m; ++b)
                        {
                            const XL &in = xs[o[a]], &out = xs[o[b]];
                            for (int g : {out.gu, out.gw})
                                if (in.gu < g && g < in.gw)
                                    c++;
                        }
                    return c;
                };
                int bc = cost(ids);
                for (int pass = 0; pass < 20; ++pass)
                {
                    bool imp = false;
                    for (int a = 0; a < m; ++a)
                        for (int b = a + 1; b < m; ++b)
                        {
                            std::swap(ids[a], ids[b]);
                            int c = cost(ids);
                            if (c < bc)
                            {
                                bc = c;
                                imp = true;
                            }
                            else
                                std::swap(ids[a], ids[b]);
                        }
                    if (!imp)
                        break;
                }
                for (int k = 0; k < m; ++k)
                    xs[ids[k]].X = side < 0 ? -(16.f + 10.f * (float)k) : maxC + 16.f + 10.f * (float)k;
            }

            // 5b. Ports of the cross links on the modules (stems use the centre).
            struct Req
            {
                int link, which;
                float target;
            };
            std::vector<std::vector<Req>> bottomReq(n), topReq(n);
            for (size_t i = 0; i < xs.size(); ++i)
            {
                const XL &x = xs[i];
                float tu = x.far ? x.X : cc[x.w], tw = x.far ? x.X : cc[x.u];
                bottomReq[x.u].push_back({(int)i, 0, tu});
                (x.ushape ? bottomReq[x.w] : topReq[x.w]).push_back({(int)i, 1, tw});
            }
            auto assign = [&](int v, std::vector<Req> &rq)
            {
                std::vector<Req> lo, hi;
                for (const Req &r : rq)
                    (r.target < cc[v] ? lo : hi).push_back(r);
                std::sort(lo.begin(), lo.end(), [](const Req &a, const Req &b)
                          { return a.target > b.target; });
                std::sort(hi.begin(), hi.end(), [](const Req &a, const Req &b)
                          { return a.target < b.target; });
                float maxOff = 0.f;
                auto off = [&](int i)
                { return 9.f + 7.f * (float)i; };
                for (size_t i = 0; i < lo.size(); ++i)
                    maxOff = std::max(maxOff, off((int)i));
                for (size_t i = 0; i < hi.size(); ++i)
                    maxOff = std::max(maxOff, off((int)i));
                float lim = cs(v) * 0.5f - 6.f, sc = (maxOff > lim && lim > 2.f) ? lim / maxOff : 1.f;
                for (size_t i = 0; i < lo.size(); ++i)
                    (lo[i].which ? xs[lo[i].link].offW : xs[lo[i].link].offU) = -off((int)i) * sc;
                for (size_t i = 0; i < hi.size(); ++i)
                    (hi[i].which ? xs[hi[i].link].offW : xs[hi[i].link].offU) = off((int)i) * sc;
            };
            for (int v = 0; v < n; ++v)
            {
                assign(v, bottomReq[v]);
                assign(v, topReq[v]);
            }

            // 5c. Order the lanes of every gap so that they cross as little as possible.
            struct Use
            {
                int link;
                float x1, x2;
                bool u; // both legs come from the top (same-level link)
                float y; // lane position (filled in below; aggregate init leaves it 0)
            };
            std::vector<Use> uses;
            std::vector<std::vector<int>> gapUses(L);
            std::vector<int> useU(xs.size(), -1), useW(xs.size(), -1);
            for (size_t i = 0; i < xs.size(); ++i)
            {
                const XL &x = xs[i];
                float cu = cc[x.u] + x.offU, cw = cc[x.w] + x.offW;
                if (!x.far)
                {
                    uses.push_back({(int)i, cu, cw, x.ushape, 0.f});
                    gapUses[x.gu].push_back((int)uses.size() - 1);
                    useU[i] = useW[i] = (int)uses.size() - 1;
                }
                else
                {
                    uses.push_back({(int)i, cu, x.X, false, 0.f});
                    gapUses[x.gu].push_back((int)uses.size() - 1);
                    useU[i] = (int)uses.size() - 1;
                    uses.push_back({(int)i, x.X, cw, false, 0.f});
                    gapUses[x.gw].push_back((int)uses.size() - 1);
                    useW[i] = (int)uses.size() - 1;
                }
            }
            auto inside = [](float v, float a, float b)
            { return v > std::min(a, b) + 0.5f && v < std::max(a, b) - 0.5f; };
            for (int g = 0; g < L; ++g)
            {
                std::vector<int> &o = gapUses[g];
                const int m = (int)o.size();
                if (!m)
                    continue;
                std::stable_sort(o.begin(), o.end(), [&](int a, int b)
                                 { return uses[a].x1 + uses[a].x2 < uses[b].x1 + uses[b].x2; });
                auto cost = [&]()
                {
                    int c = 0;
                    for (int p = 0; p < m; ++p)
                        for (int q = p + 1; q < m; ++q)
                        {
                            const Use &P = uses[o[p]], &Q = uses[o[q]];
                            if (!P.u && inside(P.x2, Q.x1, Q.x2))
                                c++;
                            if (inside(Q.x1, P.x1, P.x2))
                                c++;
                            if (Q.u && inside(Q.x2, P.x1, P.x2))
                                c++;
                        }
                    return c;
                };
                int bc = cost();
                for (int pass = 0; pass < 30; ++pass)
                {
                    bool imp = false;
                    for (int a = 0; a < m; ++a)
                        for (int b = a + 1; b < m; ++b)
                        {
                            std::swap(o[a], o[b]);
                            int c = cost();
                            if (c < bc)
                            {
                                bc = c;
                                imp = true;
                            }
                            else
                                std::swap(o[a], o[b]);
                        }
                    if (!imp)
                        break;
                }
                float first = gapStart[g] + (g < L - 1 ? layerGap * 0.5f + 9.f : 14.f);
                for (int k = 0; k < m; ++k)
                    uses[o[k]].y = first + 10.f * (float)k;
            }

            // 6. Paths.
            for (size_t ei = 0; ei < edges.size(); ++ei)
                edges[ei].soft = false;
            auto finish = [&](Edge &e, std::vector<P2> pts, P2 nStart, P2 nEnd)
            {
                tidyPath(pts);
                e.path = pts;
                e.p0 = pts.front();
                e.p1 = pts.back();
                e.n0 = nStart;
                e.n1 = nEnd;
                e.base = e.path;
                e.b0 = e.p0;
                e.b1 = e.p1;
                e.bn0 = e.n0;
                e.bn1 = e.n1;
                e.hasBase = true;
            };
            for (Edge &e : edges)
            {
                if (!isTreePair(e))
                    continue;
                const int P = F.parent[e.to] == e.from ? e.from : e.to, C = P == e.from ? e.to : e.from;
                const float s = 0.f; // opposite cables between the same pair share one line (arrow heads at both ends)
                const float busY = gapStart[depth[P]] + layerGap * 0.5f + s;
                std::vector<P2> pts = {toXY(botM[P], cc[P] + s), toXY(busY, cc[P] + s), toXY(busY, cc[C] + s), toXY(topM[C], cc[C] + s)};
                if (e.from == P)
                    finish(e, pts, nMain, nBack);
                else
                {
                    std::reverse(pts.begin(), pts.end());
                    finish(e, pts, nBack, nMain);
                }
            }
            for (size_t i = 0; i < xs.size(); ++i)
            {
                const XL &x = xs[i];
                Edge &e = edges[x.edge];
                e.soft = true;
                const float cu = cc[x.u] + x.offU, cw = cc[x.w] + x.offW;
                std::vector<P2> pts;
                P2 nU = nMain, nW = x.ushape ? nMain : nBack;
                if (!x.far)
                {
                    float y = uses[useU[i]].y;
                    pts = {toXY(botM[x.u], cu), toXY(y, cu), toXY(y, cw), toXY(x.ushape ? botM[x.w] : topM[x.w], cw)};
                }
                else
                {
                    float yu = uses[useU[i]].y, yw = uses[useW[i]].y;
                    pts = {toXY(botM[x.u], cu), toXY(yu, cu), toXY(yu, x.X), toXY(yw, x.X), toXY(yw, cw), toXY(topM[x.w], cw)};
                }
                if (e.from == x.w)
                {
                    std::reverse(pts.begin(), pts.end());
                    finish(e, pts, nW, nU);
                }
                else
                    finish(e, pts, nU, nW);
            }
            float x0, y0, x1, y1;
            bounds(x0, y0, x1, y1);
            width = x1 - x0;
            height = y1 - y0;
        }

        // Bounding box of modules and cable paths at their current positions.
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
                for (const P2 &p : e.path)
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
    // Freeform sketch canvas (the "default" style of PatchDesign).
    //
    // A sketch is a set of blocks with named input sockets on the left and
    // output sockets on the right, and typed cables (audio / CV / gate) from
    // an output socket to an input socket. Nothing here touches the real patch.
    // Everything lives on a 10 unit grid: blocks snap to it, socket rows are
    // 20 units apart, and the router below finds orthogonal cable paths on it.
    // Feedback loops (cables that go right to left) and branching (one output
    // feeding several inputs) are normal cases for the router.
    // ------------------------------------------------------------------
    struct SkNode
    {
        int64_t id = 0;
        std::string name;
        std::vector<std::string> ins, outs; // socket labels, top to bottom
        int color = 0;                      // 0 = automatic, else an index of the caller's fill presets
        int64_t moduleId = 0;               // imported blocks: id of the Rack module they stand for (0 = none)
        float x = 0.f, y = 0.f, w = 80.f, h = 30.f;
    };

    struct SkCable
    {
        int64_t from = 0, to = 0; // block ids
        int out = 0, in = 0;      // socket indices on `from` (outputs) and `to` (inputs)
        int type = 0;             // 0 audio, 1 CV, 2 gate
        std::vector<P2> path;     // orthogonal polyline from the output socket to the input socket
    };

    struct Sketch
    {
        std::vector<SkNode> nodes; // drawing order: the last one is on top
        std::vector<SkCable> cables;
        int64_t nextId = 1;

        static float snap(float v) { return std::floor(v / 10.f + 0.5f) * 10.f; }
        static int rows(const SkNode &n) { return (int)std::max(n.ins.size(), n.outs.size()); }

        int indexOf(int64_t id) const
        {
            for (size_t i = 0; i < nodes.size(); ++i)
                if (nodes[i].id == id)
                    return (int)i;
            return -1;
        }

        // Block size from the measured text widths: header, widest input label, widest output label.
        static void setBlockSize(SkNode &n, float nameW, float inW, float outW)
        {
            float w = std::max(std::max(nameW + 28.f, inW + outW + 44.f), 80.f);
            n.w = std::ceil(w / 10.f) * 10.f;
            int r = rows(n);
            n.h = r ? 40.f + 20.f * (float)r : 30.f;
        }

        // Rough size without a font (used until the caller has measured the text).
        static void estimateSize(SkNode &n)
        {
            size_t li = 0, lo = 0;
            for (const std::string &s : n.ins)
                li = std::max(li, s.size());
            for (const std::string &s : n.outs)
                lo = std::max(lo, s.size());
            setBlockSize(n, 7.5f * (float)n.name.size(), 5.6f * (float)li, 5.6f * (float)lo);
        }

        int64_t addNode(const std::string &name, float x, float y)
        {
            SkNode n;
            n.id = nextId++;
            n.name = name;
            n.x = snap(x);
            n.y = snap(y);
            estimateSize(n);
            nodes.push_back(n);
            return n.id;
        }

        void removeNode(int64_t id)
        {
            for (int i = (int)cables.size() - 1; i >= 0; --i)
                if (cables[i].from == id || cables[i].to == id)
                    cables.erase(cables.begin() + i);
            int k = indexOf(id);
            if (k >= 0)
                nodes.erase(nodes.begin() + k);
        }

        void addSocket(int64_t id, bool out, const std::string &label)
        {
            int k = indexOf(id);
            if (k < 0)
                return;
            (out ? nodes[k].outs : nodes[k].ins).push_back(label);
            estimateSize(nodes[k]);
        }

        void removeSocket(int64_t id, bool out, int idx)
        {
            int k = indexOf(id);
            if (k < 0)
                return;
            std::vector<std::string> &v = out ? nodes[k].outs : nodes[k].ins;
            if (idx < 0 || idx >= (int)v.size())
                return;
            for (int i = (int)cables.size() - 1; i >= 0; --i)
            {
                SkCable &c = cables[i];
                if (out && c.from == id)
                {
                    if (c.out == idx)
                        cables.erase(cables.begin() + i);
                    else if (c.out > idx)
                        c.out--;
                }
                else if (!out && c.to == id)
                {
                    if (c.in == idx)
                        cables.erase(cables.begin() + i);
                    else if (c.in > idx)
                        c.in--;
                }
            }
            v.erase(v.begin() + idx);
            estimateSize(nodes[k]);
        }

        bool connect(int64_t from, int out, int64_t to, int in, int type)
        {
            int a = indexOf(from), b = indexOf(to);
            if (a < 0 || b < 0 || out < 0 || out >= (int)nodes[a].outs.size() || in < 0 || in >= (int)nodes[b].ins.size())
                return false;
            for (const SkCable &c : cables)
                if (c.from == from && c.out == out && c.to == to && c.in == in)
                    return false;
            SkCable c;
            c.from = from;
            c.out = out;
            c.to = to;
            c.in = in;
            c.type = type;
            cables.push_back(c);
            return true;
        }

        P2 socketPos(const SkNode &n, bool out, int idx) const
        {
            return P2(out ? n.x + n.w : n.x, n.y + 40.f + 20.f * (float)idx);
        }

        bool socketUsed(int64_t id, bool out, int idx, int *type = nullptr) const
        {
            for (const SkCable &c : cables)
                if (out ? (c.from == id && c.out == idx) : (c.to == id && c.in == idx))
                {
                    if (type)
                        *type = c.type;
                    return true;
                }
            return false;
        }

        // ---- hit testing (canvas coordinates) ----
        bool hitSocket(float x, float y, float r, int &ni, bool &isOut, int &si) const
        {
            for (int i = (int)nodes.size() - 1; i >= 0; --i)
            {
                const SkNode &n = nodes[i];
                for (int k = 0; k < (int)n.ins.size(); ++k)
                {
                    P2 p = socketPos(n, false, k);
                    if (std::hypot(x - p.x, y - p.y) <= r)
                    {
                        ni = i;
                        isOut = false;
                        si = k;
                        return true;
                    }
                }
                for (int k = 0; k < (int)n.outs.size(); ++k)
                {
                    P2 p = socketPos(n, true, k);
                    if (std::hypot(x - p.x, y - p.y) <= r)
                    {
                        ni = i;
                        isOut = true;
                        si = k;
                        return true;
                    }
                }
            }
            return false;
        }

        int hitNode(float x, float y) const
        {
            for (int i = (int)nodes.size() - 1; i >= 0; --i)
                if (x >= nodes[i].x && x <= nodes[i].x + nodes[i].w && y >= nodes[i].y && y <= nodes[i].y + nodes[i].h)
                    return i;
            return -1;
        }

        int hitCable(float x, float y, float tol) const
        {
            int best = -1;
            float bd = tol;
            for (size_t i = 0; i < cables.size(); ++i)
            {
                const std::vector<P2> &p = cables[i].path;
                for (size_t k = 0; k + 1 < p.size(); ++k)
                {
                    float dx = p[k + 1].x - p[k].x, dy = p[k + 1].y - p[k].y;
                    float l2 = dx * dx + dy * dy;
                    float t = l2 > 0.f ? std::max(0.f, std::min(1.f, ((x - p[k].x) * dx + (y - p[k].y) * dy) / l2)) : 0.f;
                    float d = std::hypot(x - (p[k].x + dx * t), y - (p[k].y + dy * t));
                    if (d <= bd)
                    {
                        bd = d;
                        best = (int)i;
                    }
                }
            }
            return best;
        }

        // Bounding box of blocks and cable paths; false when the sketch is empty.
        bool bounds(float &x0, float &y0, float &x1, float &y1) const
        {
            if (nodes.empty())
                return false;
            x0 = y0 = 1e30f;
            x1 = y1 = -1e30f;
            for (const SkNode &n : nodes)
            {
                x0 = std::min(x0, n.x - 6.f);
                y0 = std::min(y0, n.y);
                x1 = std::max(x1, n.x + n.w + 6.f);
                y1 = std::max(y1, n.y + n.h);
            }
            for (const SkCable &c : cables)
                for (const P2 &p : c.path)
                {
                    x0 = std::min(x0, p.x);
                    y0 = std::min(y0, p.y);
                    x1 = std::max(x1, p.x);
                    y1 = std::max(y1, p.y);
                }
            return true;
        }

        // Points where cables that start at the same output split up (drawn as dots).
        std::vector<P2> junctions() const
        {
            auto near = [](const P2 &a, const P2 &b)
            { return std::fabs(a.x - b.x) < 0.5f && std::fabs(a.y - b.y) < 0.5f; };
            std::vector<P2> out;
            for (size_t i = 0; i < cables.size(); ++i)
                for (size_t j = i + 1; j < cables.size(); ++j)
                {
                    const SkCable &a = cables[i], &b = cables[j];
                    if (a.from != b.from || a.out != b.out || a.path.size() < 2 || b.path.size() < 2)
                        continue;
                    size_t k = 0;
                    while (k < a.path.size() && k < b.path.size() && near(a.path[k], b.path[k]))
                        k++;
                    if (k == 0 || k >= a.path.size() || k >= b.path.size())
                        continue;
                    const P2 base = a.path[k - 1], pa = a.path[k], pb = b.path[k];
                    float ax = pa.x - base.x, ay = pa.y - base.y, bx = pb.x - base.x, by = pb.y - base.y;
                    P2 d = base;
                    if (std::fabs(ax * by - ay * bx) < 0.01f && ax * bx + ay * by > 0.f)
                        d = (ax * ax + ay * ay <= bx * bx + by * by) ? pa : pb; // both run on along one line
                    bool dup = false;
                    for (const P2 &q : out)
                        if (near(q, d))
                            dup = true;
                    if (!dup)
                        out.push_back(d);
                }
            return out;
        }

        // ---------------- cable routing ----------------
        // Orthogonal A* on a 10 unit grid. A cable leaves its output to the
        // right and arrives at its input from the left. Cells near a block are
        // forbidden, every bend costs a little, and cells already used by a
        // cable of another output cost extra (a lot when crossing, even more
        // when running along it), so cables detour to avoid intersections and
        // spread over parallel lanes. Cables of the same output may share
        // cells freely, which gives clean branching. Cables are routed
        // shortest first; those not listed in `which` keep their path and only
        // act as obstacles.
        void routeAll()
        {
            std::vector<int> w;
            for (size_t i = 0; i < cables.size(); ++i)
                w.push_back((int)i);
            route(w);
        }

        void routeNode(int64_t id)
        {
            std::vector<int> w;
            for (size_t i = 0; i < cables.size(); ++i)
                if (cables[i].from == id || cables[i].to == id)
                    w.push_back((int)i);
            route(w);
        }

        void route(const std::vector<int> &which)
        {
            const float G = 10.f;
            if (cables.empty() || nodes.empty())
                return;
            std::vector<char> routeIt(cables.size(), 0);
            for (int i : which)
                if (i >= 0 && i < (int)cables.size())
                    routeIt[i] = 1;

            float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
            for (const SkNode &n : nodes)
            {
                x0 = std::min(x0, n.x);
                y0 = std::min(y0, n.y);
                x1 = std::max(x1, n.x + n.w);
                y1 = std::max(y1, n.y + n.h);
            }
            const float pad = 110.f;
            const float ox = std::floor((x0 - pad) / G) * G, oy = std::floor((y0 - pad) / G) * G;
            const int W = (int)std::ceil((x1 + pad - ox) / G) + 1, H = (int)std::ceil((y1 + pad - oy) / G) + 1;
            const size_t N = (size_t)W * (size_t)H;
            const bool tooBig = N > 300000;

            auto cellX = [&](float x)
            { return (int)std::floor((x - ox) / G + 0.5f); };
            auto cellY = [&](float y)
            { return (int)std::floor((y - oy) / G + 0.5f); };

            std::vector<char> blocked(tooBig ? 0 : N, 0);
            std::vector<int> netH(tooBig ? 0 : N, -1), netV(tooBig ? 0 : N, -1);
            if (!tooBig)
                for (const SkNode &n : nodes)
                {
                    const float ex0 = n.x - 6.f, ex1 = n.x + n.w + 6.f, ey0 = n.y - 6.f, ey1 = n.y + n.h + 6.f;
                    int cx0 = std::max(0, (int)std::floor((ex0 - ox) / G)), cx1 = std::min(W - 1, (int)std::ceil((ex1 - ox) / G));
                    int cy0 = std::max(0, (int)std::floor((ey0 - oy) / G)), cy1 = std::min(H - 1, (int)std::ceil((ey1 - oy) / G));
                    for (int cy = cy0; cy <= cy1; ++cy)
                        for (int cx = cx0; cx <= cx1; ++cx)
                        {
                            float px = ox + (float)cx * G, py = oy + (float)cy * G;
                            if (px > ex0 && px < ex1 && py > ey0 && py < ey1)
                                blocked[(size_t)cy * W + cx] = 1;
                        }
                }

            std::vector<int> netOf(cables.size(), -1);
            for (size_t i = 0; i < cables.size(); ++i)
                netOf[i] = indexOf(cables[i].from) * 64 + std::min(63, cables[i].out);

            auto mark = [&](const std::vector<P2> &p, int net)
            {
                if (tooBig)
                    return;
                for (size_t k = 0; k + 1 < p.size(); ++k)
                {
                    int ax = cellX(p[k].x), ay = cellY(p[k].y), bx = cellX(p[k + 1].x), by = cellY(p[k + 1].y);
                    const bool horiz = ay == by;
                    int sx = bx > ax ? 1 : (bx < ax ? -1 : 0), sy = by > ay ? 1 : (by < ay ? -1 : 0);
                    int cx = ax, cy = ay;
                    for (;;)
                    {
                        if (cx >= 0 && cx < W && cy >= 0 && cy < H)
                        {
                            int &slot = horiz ? netH[(size_t)cy * W + cx] : netV[(size_t)cy * W + cx];
                            slot = (slot == -1 || slot == net) ? net : -2;
                        }
                        if (cx == bx && cy == by)
                            break;
                        cx += sx;
                        cy += sy;
                    }
                }
            };
            for (size_t i = 0; i < cables.size(); ++i)
                if (!routeIt[i] && cables[i].path.size() >= 2)
                    mark(cables[i].path, netOf[i]);

            std::vector<int> todo;
            for (size_t i = 0; i < cables.size(); ++i)
                if (routeIt[i])
                    todo.push_back((int)i);
            auto span = [&](int i)
            {
                int a = indexOf(cables[i].from), b = indexOf(cables[i].to);
                if (a < 0 || b < 0)
                    return 0.f;
                P2 p = socketPos(nodes[a], true, cables[i].out), q = socketPos(nodes[b], false, cables[i].in);
                return std::fabs(p.x - q.x) + std::fabs(p.y - q.y);
            };
            std::stable_sort(todo.begin(), todo.end(), [&](int a, int b)
                             { return span(a) < span(b); });

            // A* scratch space (generation stamps avoid clearing it per cable).
            std::vector<unsigned> stamp(tooBig ? 0 : N * 4, 0);
            std::vector<float> dist(tooBig ? 0 : N * 4, 0.f);
            std::vector<int> par(tooBig ? 0 : N * 4, -1);
            unsigned gen = 0;
            const int DX[4] = {1, -1, 0, 0}, DY[4] = {0, 0, 1, -1};
            const float BEND = 2.f, CROSS = 6.f, OVERLAP = 10.f;

            for (int ci : todo)
            {
                SkCable &c = cables[ci];
                const int a = indexOf(c.from), b = indexOf(c.to);
                c.path.clear();
                if (a < 0 || b < 0)
                    continue;
                const P2 sp = socketPos(nodes[a], true, c.out), tp = socketPos(nodes[b], false, c.in);
                std::vector<P2> pts;
                bool found = false;
                if (!tooBig)
                {
                    const int sx = cellX(sp.x + G), sy = cellY(sp.y), gx = cellX(tp.x - G), gy = cellY(tp.y);
                    if (sx >= 0 && sx < W && sy >= 0 && sy < H && gx >= 0 && gx < W && gy >= 0 && gy < H)
                    {
                        blocked[(size_t)sy * W + sx] = 0;
                        blocked[(size_t)gy * W + gx] = 0;
                        for (int pass = 0; pass < 2 && !found; ++pass)
                        {
                            const bool needDir = pass == 0; // first try to arrive straight from the left
                            ++gen;
                            typedef std::pair<float, int> QI;
                            std::priority_queue<QI, std::vector<QI>, std::greater<QI> > pq;
                            auto h = [&](int cx, int cy)
                            { return (float)(std::abs(gx - cx) + std::abs(gy - cy)); };
                            const int s0 = (int)(((size_t)sy * W + sx) * 4 + 0);
                            stamp[s0] = gen;
                            dist[s0] = 0.f;
                            par[s0] = -1;
                            pq.push(QI(h(sx, sy), s0));
                            int goalState = -1;
                            int guard = 0;
                            while (!pq.empty() && guard++ < 400000)
                            {
                                QI top = pq.top();
                                pq.pop();
                                const int s = top.second, d = s & 3;
                                const size_t cell = (size_t)(s >> 2);
                                const int cx = (int)(cell % (size_t)W), cy = (int)(cell / (size_t)W);
                                if (top.first > dist[s] + h(cx, cy) + 1e-3f)
                                    continue; // stale entry
                                if (cx == gx && cy == gy && (!needDir || d == 0))
                                {
                                    goalState = s;
                                    break;
                                }
                                for (int nd = 0; nd < 4; ++nd)
                                {
                                    if (nd == (d ^ 1))
                                        continue; // no U turns
                                    const int nx = cx + DX[nd], ny = cy + DY[nd];
                                    if (nx < 0 || nx >= W || ny < 0 || ny >= H)
                                        continue;
                                    const size_t nc = (size_t)ny * W + nx;
                                    if (blocked[nc])
                                        continue;
                                    float cost = 1.f + (nd != d ? BEND : 0.f);
                                    const bool horiz = nd < 2;
                                    const int along = horiz ? netH[nc] : netV[nc], across = horiz ? netV[nc] : netH[nc];
                                    if (along != -1 && along != netOf[ci])
                                        cost += OVERLAP;
                                    if (across != -1 && across != netOf[ci])
                                        cost += CROSS;
                                    const int ns = (int)(nc * 4 + (size_t)nd);
                                    const float ng = dist[s] + cost;
                                    if (stamp[ns] != gen || ng < dist[ns])
                                    {
                                        stamp[ns] = gen;
                                        dist[ns] = ng;
                                        par[ns] = s;
                                        pq.push(QI(ng + h(nx, ny), ns));
                                    }
                                }
                            }
                            if (goalState >= 0)
                            {
                                std::vector<P2> cellsPts;
                                for (int s = goalState; s >= 0; s = par[s])
                                {
                                    size_t cell = (size_t)(s >> 2);
                                    cellsPts.push_back(P2(ox + (float)(cell % (size_t)W) * G, oy + (float)(cell / (size_t)W) * G));
                                }
                                std::reverse(cellsPts.begin(), cellsPts.end());
                                pts.push_back(sp);
                                for (const P2 &p : cellsPts)
                                    pts.push_back(p);
                                pts.push_back(tp);
                                found = true;
                            }
                        }
                    }
                }
                if (!found)
                {
                    // Plain elbow as a last resort.
                    const P2 s1(sp.x + G, sp.y), t1(tp.x - G, tp.y);
                    pts.clear();
                    pts.push_back(sp);
                    if (s1.x <= t1.x)
                    {
                        float mx = std::floor((s1.x + t1.x) * 0.5f / G + 0.5f) * G;
                        pts.push_back(P2(mx, sp.y));
                        pts.push_back(P2(mx, tp.y));
                    }
                    else
                    {
                        float ym = std::max(nodes[a].y + nodes[a].h, nodes[b].y + nodes[b].h) + 20.f;
                        pts.push_back(s1);
                        pts.push_back(P2(s1.x, ym));
                        pts.push_back(P2(t1.x, ym));
                        pts.push_back(t1);
                    }
                    pts.push_back(tp);
                }
                Graph::tidyPath(pts);
                c.path = pts;
                mark(c.path, netOf[ci]);
            }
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