#include "icons.h"
#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <vector>

namespace {

struct Map {
    Gfx& g;
    RectF b;
    float sx, sy, u;
    Color c;
    float sw;
    Map(Gfx& gfx, const RectF& box, Color col, float stroke)
        : g(gfx), b(box), sx(W(box) / 24.0f), sy(H(box) / 24.0f), u(std::min(W(box), H(box)) / 24.0f), c(col), sw(stroke) {}
    // Coordinates arrive as double literals from the 24x24 viewbox; narrow once here.
    float X(double v) const { return b.left + static_cast<float>(v) * sx; }
    float Y(double v) const { return b.top + static_cast<float>(v) * sy; }
    float U(double v) const { return static_cast<float>(v) * u; }
    D2D1_POINT_2F P(double x, double y) const { return D2D1::Point2F(X(x), Y(y)); }
    void Line(double x1, double y1, double x2, double y2, double w = 1.0) const {
        g.Line(X(x1), Y(y1), X(x2), Y(y2), c, sw * static_cast<float>(w));
    }
};

struct Geo {
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<ID2D1GeometrySink> sink;
    explicit Geo(Gfx& g) {
        g.Factory()->CreatePathGeometry(path.GetAddressOf());
        path->Open(sink.GetAddressOf());
    }
    Geo& Begin(float x, float y, bool filled = false) {
        sink->BeginFigure(D2D1::Point2F(x, y), filled ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
        return *this;
    }
    Geo& BeginP(D2D1_POINT_2F p, bool filled = false) {
        sink->BeginFigure(p, filled ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
        return *this;
    }
    Geo& Line(float x, float y) { sink->AddLine(D2D1::Point2F(x, y)); return *this; }
    Geo& Bez(float c1x, float c1y, float c2x, float c2y, float x, float y) {
        sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(c1x, c1y), D2D1::Point2F(c2x, c2y), D2D1::Point2F(x, y)));
        return *this;
    }
    Geo& Arc(float x, float y, float rx, float ry, D2D1_SWEEP_DIRECTION dir = D2D1_SWEEP_DIRECTION_CLOCKWISE,
             D2D1_ARC_SIZE size = D2D1_ARC_SIZE_SMALL) {
        sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(x, y), D2D1::SizeF(rx, ry), 0.0f, dir, size));
        return *this;
    }
    Geo& End(bool closed = true) { sink->EndFigure(closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN); return *this; }
    void Stroke(Gfx& g, Color c, float sw) {
        sink->Close();
        g.RT()->DrawGeometry(path.Get(), g.Brush(c), sw, g.RoundStroke(sw));
    }
    void Fill(Gfx& g, Color c) {
        sink->Close();
        g.RT()->FillGeometry(path.Get(), g.Brush(c));
    }
};

void Poly(Gfx& g, const Map& m, std::initializer_list<D2D1_POINT_2F> pts, bool closed, float wMul = 1.0f) {
    Geo geo(g);
    bool first = true;
    for (auto& p : pts) {
        if (first) { geo.BeginP(p); first = false; }
        else geo.Line(p.x, p.y);
    }
    geo.End(closed).Stroke(g, m.c, m.sw * wMul);
}

void FillPoly(Gfx& g, const Map& m, std::initializer_list<D2D1_POINT_2F> pts) {
    Geo geo(g);
    bool first = true;
    for (auto& p : pts) {
        if (first) { geo.BeginP(p, true); first = false; }
        else geo.Line(p.x, p.y);
    }
    geo.End(true).Fill(g, m.c);
}

void CircleFigure(Geo& geo, const Map& m, float cx, float cy, float r) {
    float x = m.X(cx), y = m.Y(cy), rx = m.U(r), ry = m.U(r);
    geo.Begin(x + rx, y, true);
    geo.Arc(x - rx, y, rx, ry);
    geo.Arc(x + rx, y, rx, ry);
    geo.End(true);
}

void StarPoints(std::vector<D2D1_POINT_2F>& out, float cx, float cy, float ro, float ri, int n, float startDeg) {
    for (int i = 0; i < n * 2; ++i) {
        float a = (startDeg + i * 180.0f / n) * 3.14159265f / 180.0f;
        float r = (i % 2 == 0) ? ro : ri;
        out.push_back(D2D1::Point2F(cx + std::cos(a) * r, cy + std::sin(a) * r));
    }
}

void FillStar(Gfx& g, float cx, float cy, float ro, float ri, int n, float startDeg, Color c) {
    std::vector<D2D1_POINT_2F> pts;
    StarPoints(pts, cx, cy, ro, ri, n, startDeg);
    Geo geo(g);
    geo.BeginP(pts[0], true);
    for (size_t i = 1; i < pts.size(); ++i) geo.Line(pts[i].x, pts[i].y);
    geo.End(true).Fill(g, c);
}

void Spark4(Gfx& g, float cx, float cy, float r, Color c) {
    FillStar(g, cx, cy, r, r * 0.28f, 4, -90.0f, c);
}

} // namespace

void DrawIcon(Gfx& g, Icon icon, const RectF& box, Color c, float stroke) {
    Map m(g, box, c, stroke);
    switch (icon) {
    case Icon::FilePen: {
        Poly(g, m, { m.P(6.2, 3.4), m.P(13.8, 3.4), m.P(18.6, 8.2), m.P(18.6, 20.6), m.P(6.2, 20.6) }, true, 1.05f);
        Poly(g, m, { m.P(13.8, 3.4), m.P(13.8, 8.2), m.P(18.6, 8.2) }, false);
        m.Line(9.6, 16.8, 15.6, 10.8);
        m.Line(14.0, 9.2, 16.4, 11.6);
        break;
    }
    case Icon::Compass: {
        g.Ring(m.X(12), m.Y(12), m.U(9.0), c, stroke * 1.05f);
        FillPoly(g, m, { m.P(16.4, 7.6), m.P(13.5, 13.5), m.P(7.6, 16.4), m.P(10.5, 10.5) });
        break;
    }
    case Icon::Download: {
        m.Line(12, 3.6, 12, 15.2, 1.05f);
        Poly(g, m, { m.P(7.4, 10.8), m.P(12, 15.4), m.P(16.6, 10.8) }, false, 1.05f);
        Geo(g).Begin(m.X(4.6), m.Y(15.2), true).Line(m.X(4.6), m.Y(18.2))
            .Bez(m.X(4.6), m.Y(19.6), m.X(5.4), m.Y(20.4), m.X(6.8), m.Y(20.4))
            .Line(m.X(17.2), m.Y(20.4))
            .Bez(m.X(18.6), m.Y(20.4), m.X(19.4), m.Y(19.6), m.X(19.4), m.Y(18.2))
            .Line(m.X(19.4), m.Y(15.2)).End(false).Stroke(g, c, stroke);
        break;
    }
    case Icon::User: {
        g.Circle(m.X(12), m.Y(8.2), m.U(3.7), c);
        Geo geo(g);
        geo.Begin(m.X(4.4), m.Y(20.4), true).Bez(m.X(4.4), m.Y(16.4), m.X(7.7), m.Y(14.0), m.X(12), m.Y(14.0))
            .Bez(m.X(16.3), m.Y(14.0), m.X(19.6), m.Y(16.4), m.X(19.6), m.Y(20.4))
            .Line(m.X(19.6), m.Y(21)).Line(m.X(4.4), m.Y(21)).End(true).Fill(g, c);
        break;
    }
    case Icon::Gear: {
        float cx = m.X(12), cy = m.Y(12);
        g.Ring(cx, cy, m.U(3.4), c, stroke * 1.1f);
        g.Ring(cx, cy, m.U(6.3), c, stroke);
        for (int i = 0; i < 8; ++i) {
            float a = i * 3.14159265f / 4.0f + 0.39f;
            g.Line(cx + std::cos(a) * m.U(7.6), cy + std::sin(a) * m.U(7.6),
                   cx + std::cos(a) * m.U(9.6), cy + std::sin(a) * m.U(9.6), c, stroke * 1.5f);
        }
        break;
    }
    case Icon::History:
    case Icon::Clock: {
        g.Ring(m.X(12), m.Y(12), m.U(8.4), c, stroke * 1.05f);
        Poly(g, m, { m.P(12, 7.2), m.P(12, 12), m.P(15.8, 14.0) }, false, 1.05f);
        break;
    }
    case Icon::LayoutGrid: {
        g.FillRound(R(m.X(4), m.Y(4), m.U(7), m.U(7)), m.U(1.8), c);
        g.StrokeRound(R(m.X(13), m.Y(4), m.U(7), m.U(7)), m.U(1.8), c, stroke);
        g.StrokeRound(R(m.X(4), m.Y(13), m.U(7), m.U(7)), m.U(1.8), c, stroke);
        g.StrokeRound(R(m.X(13), m.Y(13), m.U(7), m.U(7)), m.U(1.8), c, stroke);
        break;
    }
    case Icon::PanelLeft: {
        g.StrokeRound(R(m.X(3.4), m.Y(4.6), m.U(17.2), m.U(14.8)), m.U(2.4), c, stroke);
        g.Line(m.X(9.6), m.Y(4.8), m.X(9.6), m.Y(19.2), c, stroke);
        g.FillRound(R(m.X(4.8), m.Y(6.0), m.U(3.6), m.U(12.0)), m.U(1.2), c);
        break;
    }
    case Icon::PanelRight: {
        g.StrokeRound(R(m.X(3.4), m.Y(4.6), m.U(17.2), m.U(14.8)), m.U(2.4), c, stroke);
        g.Line(m.X(14.4), m.Y(4.8), m.X(14.4), m.Y(19.2), c, stroke);
        break;
    }
    case Icon::PanelBottom: {
        g.StrokeRound(R(m.X(3.4), m.Y(4.6), m.U(17.2), m.U(14.8)), m.U(2.4), c, stroke);
        g.Line(m.X(3.8), m.Y(14.8), m.X(20.2), m.Y(14.8), c, stroke);
        g.FillRound(R(m.X(4.9), m.Y(16.0), m.U(14.2), m.U(2.3)), m.U(0.9), c);
        break;
    }
    case Icon::Plus:
        m.Line(12, 5, 12, 19, 1.1f);
        m.Line(5, 12, 19, 12, 1.1f);
        break;
    case Icon::Search:
        g.Ring(m.X(10.8), m.Y(10.8), m.U(6.2), c, stroke * 1.1f);
        m.Line(15.4, 15.4, 19.6, 19.6, 1.15f);
        break;
    case Icon::ChevronRight:
        Poly(g, m, { m.P(9.4, 6), m.P(15.4, 12), m.P(9.4, 18) }, false, 1.05f);
        break;
    case Icon::ChevronDown:
        Poly(g, m, { m.P(6, 9.4), m.P(12, 15.4), m.P(18, 9.4) }, false, 1.05f);
        break;
    case Icon::Book: {
        Geo geo(g);
        geo.Begin(m.X(12), m.Y(6.4)).Bez(m.X(9.8), m.Y(5.1), m.X(7.0), m.Y(4.8), m.X(4.2), m.Y(5.2))
            .Line(m.X(4.2), m.Y(18.2))
            .Bez(m.X(7.0), m.Y(17.8), m.X(9.8), m.Y(18.1), m.X(12), m.Y(19.4))
            .Bez(m.X(14.2), m.Y(18.1), m.X(17.0), m.Y(17.8), m.X(19.8), m.Y(18.2))
            .Line(m.X(19.8), m.Y(5.2))
            .Bez(m.X(17.0), m.Y(4.8), m.X(14.2), m.Y(5.1), m.X(12), m.Y(6.4))
            .End(true).Stroke(g, c, stroke * 1.15f);
        m.Line(12, 6.6, 12, 19.2, 1.0f);
        break;
    }
    case Icon::Script: {
        g.Ring(m.X(10.8), m.Y(13.2), m.U(5.4), c, stroke * 1.1f);
        g.Circle(m.X(18.6), m.Y(5.6), m.U(2.1), c);
        m.Line(15.2, 9.2, 17.2, 7.4, 0.9f);
        g.Circle(m.X(11.2), m.Y(13.0), m.U(1.4), c);
        break;
    }
    case Icon::Folder:
    case Icon::FolderOpen: {
        g.FillRound(R(m.X(3), m.Y(4.2), m.U(8.6), m.U(4.6)), m.U(1.3), c);
        g.FillRound(R(m.X(3), m.Y(5.8), m.U(18), m.U(13.2)), m.U(2.2), c);
        break;
    }
    case Icon::Play: {
        Geo geo(g);
        geo.Begin(m.X(7.2), m.Y(4.8), true).Line(m.X(19.6), m.Y(12)).Line(m.X(7.2), m.Y(19.2)).End(true);
        geo.Fill(g, c);
        geo.Stroke(g, c, stroke * 1.3f);
        break;
    }
    case Icon::Trash: {
        m.Line(4.6, 6.8, 19.4, 6.8, 1.05f);
        Poly(g, m, { m.P(8.6, 6.6), m.P(8.6, 5.2), m.P(9.8, 4.0), m.P(14.2, 4.0), m.P(15.4, 5.2), m.P(15.4, 6.6) }, false);
        Poly(g, m, { m.P(6.4, 6.8), m.P(7.2, 19.0), m.P(8.4, 20.4), m.P(15.6, 20.4), m.P(16.8, 19.0), m.P(17.6, 6.8) }, false);
        m.Line(10.2, 10.2, 10.6, 17.0);
        m.Line(13.8, 10.2, 13.4, 17.0);
        break;
    }
    case Icon::Save: {
        g.StrokeRound(R(m.X(4.2), m.Y(4.2), m.U(15.6), m.U(15.6)), m.U(2.2), c, stroke);
        Poly(g, m, { m.P(8.4, 4.4), m.P(8.4, 9.0), m.P(15.0, 9.0), m.P(15.0, 4.4) }, false);
        g.StrokeRound(R(m.X(7.6), m.Y(13.2), m.U(8.8), m.U(6.4)), m.U(1.2), c, stroke);
        break;
    }
    case Icon::Copy: {
        g.StrokeRound(R(m.X(8.6), m.Y(8.6), m.U(11.4), m.U(11.4)), m.U(2.0), c, stroke);
        Poly(g, m, { m.P(15.4, 8.4), m.P(15.4, 5.8), m.P(14.2, 4.2), m.P(6.4, 4.2), m.P(4.2, 6.4), m.P(4.2, 14.2), m.P(5.8, 15.4), m.P(8.4, 15.4) }, false);
        break;
    }
    case Icon::Sparkles: {
        Spark4(g, m.X(10.2), m.Y(10.4), m.U(6.2), c);
        Spark4(g, m.X(18.2), m.Y(5.4), m.U(3.0), c);
        Spark4(g, m.X(17.6), m.Y(17.8), m.U(2.6), c);
        break;
    }
    case Icon::Roblox: {
        // Solid tilted Roblox square with a cut-out square center, matching the
        // Launch Roblox mark (clockwise tilt, thick frame, small hole).
        float cx = m.X(12), cy = m.Y(12);
        g.SetRotate(cx, cy, 16.0f);
        const float half = m.U(16.4f) * 0.5f;
        const float hole = m.U(4.6f) * 0.5f;
        Geo geo(g);
        geo.sink->SetFillMode(D2D1_FILL_MODE_ALTERNATE);
        geo.Begin(cx - half, cy - half, true)
            .Line(cx + half, cy - half)
            .Line(cx + half, cy + half)
            .Line(cx - half, cy + half)
            .End(true);
        geo.Begin(cx - hole, cy - hole, true)
            .Line(cx + hole, cy - hole)
            .Line(cx + hole, cy + hole)
            .Line(cx - hole, cy + hole)
            .End(true);
        geo.Fill(g, c);
        g.ResetTransform();
        break;
    }
    case Icon::Home: {
        Poly(g, m, { m.P(3.4, 11.2), m.P(12, 4.0), m.P(20.6, 11.2) }, false, 1.05f);
        Poly(g, m, { m.P(5.8, 9.4), m.P(5.8, 20.0), m.P(10.0, 20.0), m.P(10.0, 14.2), m.P(14.0, 14.2), m.P(14.0, 20.0), m.P(18.2, 20.0), m.P(18.2, 9.4) }, false, 1.05f);
        break;
    }
    case Icon::Shield: {
        Geo geo(g);
        geo.Begin(m.X(12), m.Y(3.2)).Line(m.X(19.2), m.Y(6.2)).Line(m.X(19.2), m.Y(11.2))
            .Bez(m.X(19.2), m.Y(15.8), m.X(16.2), m.Y(19.2), m.X(12), m.Y(20.8))
            .Bez(m.X(7.8), m.Y(19.2), m.X(4.8), m.Y(15.8), m.X(4.8), m.Y(11.2))
            .Line(m.X(4.8), m.Y(6.2)).End(true).Stroke(g, c, stroke * 1.05f);
        Poly(g, m, { m.P(8.8, 12.0), m.P(11.2, 14.4), m.P(15.4, 9.8) }, false, 1.05f);
        break;
    }
    case Icon::Palette: {
        g.Ring(m.X(12), m.Y(12), m.U(8.2), c, stroke * 1.05f);
        g.Circle(m.X(8.2), m.Y(9.8), m.U(1.25), c);
        g.Circle(m.X(12.2), m.Y(7.6), m.U(1.25), c);
        g.Circle(m.X(16.0), m.Y(10.0), m.U(1.25), c);
        g.Circle(m.X(15.6), m.Y(14.2), m.U(1.25), c);
        g.Ring(m.X(9.6), m.Y(14.6), m.U(1.7), c, stroke);
        break;
    }
    case Icon::File: {
        Poly(g, m, { m.P(6.4, 3.4), m.P(13.6, 3.4), m.P(18.4, 8.2), m.P(18.4, 20.6), m.P(6.4, 20.6) }, true, 1.05f);
        Poly(g, m, { m.P(13.6, 3.4), m.P(13.6, 8.2), m.P(18.4, 8.2) }, false);
        break;
    }
    case Icon::Discord: {
        // Official Discord mark (127.14 x 96.36 art fitted into the 24x24
        // viewbox). The two eye subpaths sit inside the body and are carved
        // out as holes by the path geometry's alternate fill rule.
        Geo geo(g);
        geo.Begin(m.X(20.33), m.Y(4.429), true)
            .Bez(m.X(18.754), m.Y(3.707), m.X(17.089), m.Y(3.194), m.X(15.379), m.Y(2.905))
            .Bez(m.X(15.145), m.Y(3.323), m.X(14.933), m.Y(3.754), m.X(14.745), m.Y(4.194))
            .Bez(m.X(12.923), m.Y(3.92), m.X(11.071), m.Y(3.92), m.X(9.25), m.Y(4.194))
            .Bez(m.X(9.061), m.Y(3.754), m.X(8.849), m.Y(3.323), m.X(8.615), m.Y(2.905))
            .Bez(m.X(6.904), m.Y(3.197), m.X(5.239), m.Y(3.71), m.X(3.66), m.Y(4.432))
            .Bez(m.X(0.527), m.Y(9.068), m.X(-0.323), m.Y(13.589), m.X(0.102), m.Y(18.046))
            .Line(m.X(0.102), m.Y(18.046))
            .Bez(m.X(1.937), m.Y(19.402), m.X(3.991), m.Y(20.433), m.X(6.175), m.Y(21.095))
            .Bez(m.X(6.666), m.Y(20.434), m.X(7.101), m.Y(19.732), m.X(7.475), m.Y(18.998))
            .Bez(m.X(6.765), m.Y(18.732), m.X(6.08), m.Y(18.405), m.X(5.427), m.Y(18.02))
            .Bez(m.X(5.599), m.Y(17.895), m.X(5.767), m.Y(17.767), m.X(5.929), m.Y(17.642))
            .Bez(m.X(9.774), m.Y(19.451), m.X(14.226), m.Y(19.451), m.X(18.071), m.Y(17.642))
            .Bez(m.X(18.235), m.Y(17.776), m.X(18.403), m.Y(17.905), m.X(18.573), m.Y(18.02))
            .Bez(m.X(17.919), m.Y(18.406), m.X(17.232), m.Y(18.734), m.X(16.521), m.Y(19.0))
            .Bez(m.X(16.894), m.Y(19.734), m.X(17.329), m.Y(20.435), m.X(17.822), m.Y(21.095))
            .Bez(m.X(20.007), m.Y(20.436), m.X(22.063), m.Y(19.405), m.X(23.898), m.Y(18.048))
            .Line(m.X(23.898), m.Y(18.048))
            .Bez(m.X(24.396), m.Y(12.88), m.X(23.047), m.Y(8.4), m.X(20.33), m.Y(4.429))
            .End(true);
        geo.Begin(m.X(8.013), m.Y(15.305), true)
            .Bez(m.X(6.83), m.Y(15.305), m.X(5.852), m.Y(14.231), m.X(5.852), m.Y(12.91))
            .Bez(m.X(5.852), m.Y(11.588), m.X(6.796), m.Y(10.505), m.X(8.009), m.Y(10.505))
            .Bez(m.X(9.223), m.Y(10.505), m.X(10.193), m.Y(11.588), m.X(10.173), m.Y(12.91))
            .Bez(m.X(10.152), m.Y(14.231), m.X(9.219), m.Y(15.305), m.X(8.013), m.Y(15.305))
            .End(true);
        geo.Begin(m.X(15.987), m.Y(15.305), true)
            .Bez(m.X(14.801), m.Y(15.305), m.X(13.827), m.Y(14.231), m.X(13.827), m.Y(12.91))
            .Bez(m.X(13.827), m.Y(11.588), m.X(14.771), m.Y(10.505), m.X(15.987), m.Y(10.505))
            .Bez(m.X(17.202), m.Y(10.505), m.X(18.165), m.Y(11.588), m.X(18.144), m.Y(12.91))
            .Bez(m.X(18.124), m.Y(14.231), m.X(17.193), m.Y(15.305), m.X(15.987), m.Y(15.305))
            .End(true);
        geo.Fill(g, c);
        break;
    }
    case Icon::Sliders: {
        float ys[3] = { 6.2f, 12.0f, 17.8f };
        float ks[3] = { 15.4f, 8.4f, 16.4f };
        for (int i = 0; i < 3; ++i) {
            m.Line(3.8, ys[i], 20.2, ys[i], 1.0f);
            g.Circle(m.X(ks[i]), m.Y(ys[i]), m.U(2.3), c);
        }
        break;
    }
    case Icon::Plug: {
        m.Line(9.2, 3.4, 9.2, 7.6, 1.05f);
        m.Line(14.8, 3.4, 14.8, 7.6, 1.05f);
        g.StrokeRound(R(m.X(6.4), m.Y(7.4), m.U(11.2), m.U(8.2)), m.U(3.2), c, stroke);
        m.Line(12, 15.6, 12, 20.6, 1.05f);
        break;
    }
    case Icon::CodeCircle: {
        g.Ring(m.X(12), m.Y(12), m.U(8.6), c, stroke * 1.05f);
        Poly(g, m, { m.P(10.4, 9.0), m.P(7.4, 12.0), m.P(10.4, 15.0) }, false);
        Poly(g, m, { m.P(13.6, 9.0), m.P(16.6, 12.0), m.P(13.6, 15.0) }, false);
        break;
    }
    case Icon::Roller: {
        g.StrokeRound(R(m.X(3.6), m.Y(4.4), m.U(12.6), m.U(5.6)), m.U(1.6), c, stroke);
        Poly(g, m, { m.P(16.2, 7.2), m.P(19.8, 7.2), m.P(19.8, 11.4), m.P(12.0, 11.4), m.P(12.0, 14.0) }, false);
        g.StrokeRound(R(m.X(9.8), m.Y(14.0), m.U(4.4), m.U(6.2)), m.U(1.4), c, stroke);
        break;
    }
    case Icon::Server: {
        g.StrokeRound(R(m.X(4.2), m.Y(4.4), m.U(15.6), m.U(6.4)), m.U(1.8), c, stroke);
        g.StrokeRound(R(m.X(4.2), m.Y(13.2), m.U(15.6), m.U(6.4)), m.U(1.8), c, stroke);
        g.Circle(m.X(8.0), m.Y(7.6), m.U(1.0), c);
        g.Circle(m.X(8.0), m.Y(16.4), m.U(1.0), c);
        m.Line(11.4, 7.6, 16.2, 7.6, 0.9f);
        m.Line(11.4, 16.4, 16.2, 16.4, 0.9f);
        break;
    }
    case Icon::Keyboard: {
        g.StrokeRound(R(m.X(2.8), m.Y(5.8), m.U(18.4), m.U(12.4)), m.U(2.4), c, stroke);
        for (float x : { 6.8f, 10.2f, 13.6f, 17.0f }) g.Circle(m.X(x), m.Y(9.8f), m.U(0.95f), c);
        m.Line(8.2, 14.2, 15.8, 14.2, 1.0f);
        break;
    }
    case Icon::Globe: {
        g.Ring(m.X(12), m.Y(12), m.U(8.6), c, stroke * 1.05f);
        g.Ellipse(m.X(12), m.Y(12), m.U(3.8), m.U(8.6), c);
        m.Line(3.6, 12, 20.4, 12, 0.9f);
        m.Line(5.2, 8.2, 18.8, 8.2, 0.85f);
        m.Line(5.2, 15.8, 18.8, 15.8, 0.85f);
        break;
    }
    case Icon::Key: {
        g.Ring(m.X(8.0), m.Y(9.2), m.U(4.2), c, stroke * 1.05f);
        m.Line(11.0, 12.2, 19.8, 20.6, 1.05f);
        m.Line(16.2, 17.2, 18.4, 15.0, 1.05f);
        m.Line(18.6, 19.4, 20.6, 17.4, 1.05f);
        break;
    }
    case Icon::Refresh: {
        Geo geo(g);
        geo.Begin(m.X(18.0), m.Y(6.4)).Arc(m.X(6.2), m.Y(6.2), m.U(8.2), m.U(8.2),
                                           D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_LARGE).End(false).Stroke(g, c, stroke * 1.05f);
        FillPoly(g, m, { m.P(18.4, 5.8), m.P(18.4, 1.6), m.P(13.8, 5.4) });
        break;
    }
    case Icon::Star: {
        FillStar(g, m.X(12), m.Y(12.4), m.U(8.6), m.U(3.9), 5, -90.0f, c);
        break;
    }
    case Icon::Check:
        Poly(g, m, { m.P(5.0, 12.6), m.P(10.0, 17.4), m.P(19.4, 7.0) }, false, 1.15f);
        break;
    case Icon::Warning: {
        Poly(g, m, { m.P(12, 3.8), m.P(21.0, 19.4), m.P(3.0, 19.4) }, true, 1.1f);
        m.Line(12, 9.6, 12, 14.2, 1.15f);
        g.Circle(m.X(12), m.Y(16.9), m.U(0.85), c);
        break;
    }
    case Icon::Eye: {
        Geo geo(g);
        geo.Begin(m.X(2.8), m.Y(12)).Bez(m.X(6.0), m.Y(7.2), m.X(9.0), m.Y(5.4), m.X(12), m.Y(5.4))
            .Bez(m.X(15.0), m.Y(5.4), m.X(18.0), m.Y(7.2), m.X(21.2), m.Y(12))
            .Bez(m.X(18.0), m.Y(16.8), m.X(15.0), m.Y(18.6), m.X(12), m.Y(18.6))
            .Bez(m.X(9.0), m.Y(18.6), m.X(6.0), m.Y(16.8), m.X(2.8), m.Y(12)).End(true).Stroke(g, c, stroke);
        g.Circle(m.X(12), m.Y(12), m.U(2.8), c);
        break;
    }
    case Icon::Heart: {
        Geo geo(g);
        geo.Begin(m.X(12), m.Y(20.0), true)
            .Bez(m.X(5.4), m.Y(15.6), m.X(2.6), m.Y(12.2), m.X(3.4), m.Y(8.6))
            .Bez(m.X(4.2), m.Y(5.0), m.X(9.2), m.Y(4.4), m.X(12), m.Y(8.2))
            .Bez(m.X(14.8), m.Y(4.4), m.X(19.8), m.Y(5.0), m.X(20.6), m.Y(8.6))
            .Bez(m.X(21.4), m.Y(12.2), m.X(18.6), m.Y(15.6), m.X(12), m.Y(20.0)).End(true).Fill(g, c);
        break;
    }
    case Icon::X:
        m.Line(4.0, 4.0, 20.0, 20.0, 1.15f);
        m.Line(20.0, 4.0, 4.0, 20.0, 1.15f);
        break;
    case Icon::Archive: {
        g.StrokeRound(R(m.X(3.6), m.Y(4.2), m.U(16.8), m.U(4.8)), m.U(1.3), c, stroke);
        Poly(g, m, { m.P(5.0, 9.0), m.P(5.0, 18.0), m.P(6.2, 19.8), m.P(17.8, 19.8), m.P(19.0, 18.0), m.P(19.0, 9.0) }, false);
        m.Line(9.6, 13.0, 14.4, 13.0);
        break;
    }
    case Icon::Square:
        g.StrokeRound(R(m.X(4.4), m.Y(4.4), m.U(15.2), m.U(15.2)), m.U(3.2), c, stroke * 1.15f);
        break;
    case Icon::CheckSquare: {
        g.FillRound(R(m.X(3.8), m.Y(3.8), m.U(16.4), m.U(16.4)), m.U(4.0), c);
        g.Line(m.X(8.0), m.Y(12.4), m.X(10.8), m.Y(15.2), Col::Bg, stroke * 1.35f);
        g.Line(m.X(10.8), m.Y(15.2), m.X(16.2), m.Y(9.0), Col::Bg, stroke * 1.35f);
        break;
    }
    case Icon::RadioOn: {
        g.Ring(m.X(12), m.Y(12), m.U(8.2), c, stroke * 1.1f);
        g.Circle(m.X(12), m.Y(12), m.U(4.0), c);
        break;
    }
    case Icon::RadioOff:
        g.Ring(m.X(12), m.Y(12), m.U(8.2), c, stroke * 1.1f);
        break;
    case Icon::UserCircle: {
        g.Ring(m.X(12), m.Y(12), m.U(8.8), c, stroke * 1.05f);
        g.Circle(m.X(12), m.Y(10.0), m.U(2.8), c);
        Poly(g, m, { m.P(6.6, 17.8), m.P(7.6, 15.8), m.P(9.4, 14.8), m.P(12, 14.6), m.P(14.6, 14.8), m.P(16.4, 15.8), m.P(17.4, 17.8) }, false);
        break;
    }
    case Icon::Bolt:
        FillPoly(g, m, { m.P(13.2, 2.8), m.P(5.0, 13.4), m.P(11.2, 13.4), m.P(10.4, 21.2), m.P(19.0, 10.2), m.P(12.6, 10.2) });
        break;
    case Icon::Syringe: {
        // needle
        m.Line(3.4, 20.6, 9.5, 14.5, 0.95f);
        // barrel (rotated rectangle along the needle axis)
        Poly(g, m, { m.P(11.1, 16.1), m.P(18.1, 9.1), m.P(14.9, 5.9), m.P(7.9, 12.9) }, true, 1.15f);
        // finger flange at the barrel top
        m.Line(14.7, 5.7, 18.3, 9.3, 1.05f);
        // plunger rod + thumb rest
        m.Line(16.5, 7.5, 19.6, 4.4, 1.05f);
        m.Line(18.2, 3.1, 20.9, 5.8, 1.05f);
        // measure ticks
        m.Line(11.2, 11.3, 12.7, 12.8, 0.8f);
        m.Line(12.6, 9.9, 14.1, 11.4, 0.8f);
        m.Line(14.0, 8.5, 15.5, 10.0, 0.8f);
        break;
    }
    case Icon::Stop:
        g.FillRound(R(m.X(5.6), m.Y(5.6), m.U(12.8), m.U(12.8)), m.U(2.2), c);
        break;
    case Icon::Info: {
        g.Ring(m.X(12), m.Y(12), m.U(8.4), c, stroke * 1.05f);
        m.Line(12, 11, 12, 16.4, 1.05f);
        g.Circle(m.X(12), m.Y(7.8), m.U(0.95), c);
        break;
    }
    case Icon::ArrowRight:
        m.Line(4.5, 12, 19.2, 12, 1.05f);
        Poly(g, m, { m.P(13.6, 6.4), m.P(19.4, 12), m.P(13.6, 17.6) }, false, 1.05f);
        break;
    // Window controls share one optical footprint (4..20 in the 24-unit
    // viewbox) so minus, square, restore and X read as the same size.
    case Icon::Minus:
        m.Line(4.0, 12.0, 20.0, 12.0);
        break;
    case Icon::Maximize:
        g.StrokeRound(R(m.X(4.0), m.Y(4.0), m.U(16.0), m.U(16.0)), m.U(2.0), c, stroke);
        break;
    case Icon::Restore: {
        Geo geo(g);
        geo.Begin(m.X(7.0), m.Y(16.0));
        geo.Bez(m.X(5.7), m.Y(16.0), m.X(4.0), m.Y(15.3), m.X(4.0), m.Y(14.0));
        geo.Line(m.X(4.0), m.Y(6.0));
        geo.Bez(m.X(4.0), m.Y(4.7), m.X(5.7), m.Y(4.0), m.X(7.0), m.Y(4.0));
        geo.Line(m.X(12.0), m.Y(4.0));
        geo.Bez(m.X(13.3), m.Y(4.0), m.X(16.0), m.Y(4.7), m.X(16.0), m.Y(6.0));
        geo.End(false).Stroke(g, m.c, m.sw);
        g.StrokeRound(R(m.X(8.0), m.Y(8.0), m.U(12.0), m.U(12.0)), m.U(1.5), c, stroke);
        break;
    }
    }
}

void DrawLogo(Gfx& g, const RectF& box, Color c) {
    // Aurion 'A' mark: lambda stroke (flat apex, right leg cut at the
    // crossbar) plus the crossbar continuing into the lower right leg.
    float x = box.left, y = box.top, w = W(box), h = H(box);
    float sw = w * 0.17f;
    auto P = [&](float u, float v) { return D2D1::Point2F(x + u * w, y + v * h); };
    {
        D2D1_POINT_2F pts[4] = { P(0.30f, 0.78f), P(0.46f, 0.24f), P(0.53f, 0.24f), P(0.66f, 0.50f) };
        Geo geo(g);
        geo.BeginP(pts[0], false);
        for (int i = 1; i < 4; ++i) geo.Line(pts[i].x, pts[i].y);
        geo.End(false);
        geo.Stroke(g, c, sw);
    }
    {
        D2D1_POINT_2F pts[3] = { P(0.36f, 0.58f), P(0.68f, 0.58f), P(0.80f, 0.78f) };
        Geo geo(g);
        geo.BeginP(pts[0], false);
        for (int i = 1; i < 3; ++i) geo.Line(pts[i].x, pts[i].y);
        geo.End(false);
        geo.Stroke(g, c, sw);
    }
    // Christmas hat over the apex (matches the aurion-logo-white.png art).
    if (h >= 14.0f)
    {
        // Hat art must follow the caller's alpha like the strokes do,
        // otherwise the faint background watermark keeps a solid-opacity hat.
        const float alpha = std::clamp(c.a, 0.0f, 1.0f);
        const Color hatRed{0.78f, 0.08f, 0.13f, alpha};
        const Color furWhite{0.96f, 0.96f, 0.98f, alpha};
        {
            Geo hat(g);
            hat.BeginP(P(0.26f, 0.42f), true);
            auto B = [&](D2D1_POINT_2F c1, D2D1_POINT_2F c2, D2D1_POINT_2F e) {
                hat.Bez(c1.x, c1.y, c2.x, c2.y, e.x, e.y);
            };
            B(P(0.30f, 0.26f), P(0.36f, 0.15f), P(0.46f, 0.11f));
            B(P(0.56f, 0.09f), P(0.64f, 0.16f), P(0.675f, 0.27f));
            B(P(0.69f, 0.31f), P(0.685f, 0.335f), P(0.655f, 0.345f));
            const D2D1_POINT_2F bandLeft = P(0.27f, 0.43f);
            hat.Line(bandLeft.x, bandLeft.y);
            hat.End(true);
            hat.Fill(g, hatRed);
        }
        {
            Geo band(g);
            const D2D1_POINT_2F b0 = P(0.255f, 0.43f);
            const D2D1_POINT_2F b1 = P(0.66f, 0.335f);
            band.BeginP(b0, false);
            band.Line(b1.x, b1.y);
            band.End(false);
            band.Stroke(g, furWhite, sw * 0.42f);
        }
        const D2D1_POINT_2F pom = P(0.225f, 0.465f);
        g.FillEllipse(pom.x, pom.y, w * 0.058f, w * 0.058f, furWhite);
    }
}
