export module paniterm.ui.icons;

import std;
import huxerui;

using namespace huxerui;

namespace paniterm::ui {

export enum class IconGlyph {
    BrandMark,
    Add,
    Remove,
    Close,
    Terminal,
    Connect,
    Sftp,
    Folder,
    File,
    Key,
    Shield,
    Lock,
    Network,
    Serial,
    Socket,
    Container,
    Hosts,
    Settings,
    Search,
    Refresh,
    Edit,
    Delete,
    Copy,
    Download,
    Upload,
    Up,
    Reconnect,
    ChevronDown,
    ChevronRight,
    Check,
    Sun,
    Moon,
    Monitor,
    Home,
    Grid,
    List,
    More,
    Server,
    Clock,
    Pulse,
    Duplicate,
    SidebarToggle,
    CollapseAll,
    ExpandAll,
};

namespace {

constexpr float kPi = 3.14159265358979323846F;

// 将 24x24 设计网格上的坐标直接线性映射到 Canvas 局部像素，避开 HuxerUI Linux 端
// VectorAsset 的 gtk_snapshot_transform_matrix 在 GTK4 Cairo 渲染器下回退为粉色方块的缺陷
struct IconCanvas {
    PaintContext& ctx;
    Color color;
    float scale = 1.0F;
    float ox = 0.0F;
    float oy = 0.0F;
    StrokeStyle stroke{};

    IconCanvas(PaintContext& paint, Size size, Color fg, float stroke_scale)
        : ctx(paint), color(fg) {
        const float dim = std::min(size.width, size.height);
        scale = dim / 24.0F;
        ox = (size.width - dim) * 0.5F;
        oy = (size.height - dim) * 0.5F;
        stroke = StrokeStyle{
            .width = std::max(1.15F, 1.75F * scale * stroke_scale),
            .cap = StrokeCap::Round,
            .join = StrokeJoin::Round,
        };
    }

    Point P(float x, float y) const noexcept {
        return {ox + x * scale, oy + y * scale};
    }

    void Line(float x1, float y1, float x2, float y2) {
        ctx.DrawLine(P(x1, y1), P(x2, y2), color, stroke);
    }

    void Poly(std::initializer_list<std::pair<float, float>> pts, bool close = false) {
        if (pts.size() < 2) return;
        Path path;
        bool first = true;
        for (const auto& [x, y] : pts) {
            if (first) {
                path.MoveTo(P(x, y));
                first = false;
            } else {
                path.LineTo(P(x, y));
            }
        }
        if (close) path.Close();
        ctx.StrokePath(std::move(path), color, stroke);
    }

    void RoundRect(float x, float y, float w, float h, float r) {
        const Rect rect{ox + x * scale, oy + y * scale, w * scale, h * scale};
        ctx.StrokePath(Path::RoundedRect(rect, CornerRadii{r * scale}), color, stroke);
    }

    void CircleOutline(float cx, float cy, float r) {
        ctx.DrawArc(P(cx, cy), r * scale, 0.0F, 2.0F * kPi, color, stroke);
    }

    void Arc(float cx, float cy, float r, float start_deg, float sweep_deg) {
        ctx.DrawArc(P(cx, cy), r * scale, start_deg * (kPi / 180.0F), sweep_deg * (kPi / 180.0F), color, stroke);
    }

    void Dot(float cx, float cy, float r) {
        ctx.DrawCircle(P(cx, cy), r * scale, color);
    }
};

void PaintGlyph(IconGlyph glyph, PaintContext& paint, Size size, Color color, float stroke_scale) {
    if (size.width <= 0.0F || size.height <= 0.0F || color.alpha <= 0.0F) {
        return;
    }
    IconCanvas ic(paint, size, color, stroke_scale);
    switch (glyph) {
        case IconGlyph::BrandMark:
            ic.RoundRect(2.5F, 3.5F, 19.0F, 17.0F, 4.0F);
            ic.Poly({{7.5F, 9.0F}, {11.0F, 12.0F}, {7.5F, 15.0F}});
            ic.Line(12.8F, 15.0F, 16.8F, 15.0F);
            break;
        case IconGlyph::Add:
            ic.Line(12.0F, 5.0F, 12.0F, 19.0F);
            ic.Line(5.0F, 12.0F, 19.0F, 12.0F);
            break;
        case IconGlyph::Remove:
            ic.Line(5.0F, 12.0F, 19.0F, 12.0F);
            break;
        case IconGlyph::Close:
            ic.Line(6.5F, 6.5F, 17.5F, 17.5F);
            ic.Line(17.5F, 6.5F, 6.5F, 17.5F);
            break;
        case IconGlyph::Terminal:
            ic.RoundRect(3.0F, 4.0F, 18.0F, 16.0F, 2.8F);
            ic.Poly({{7.2F, 9.2F}, {10.5F, 12.0F}, {7.2F, 14.8F}});
            ic.Line(12.5F, 14.8F, 16.8F, 14.8F);
            break;
        case IconGlyph::Connect:
            ic.Poly({{13.0F, 3.0F}, {6.0F, 13.0F}, {12.0F, 13.0F}, {11.0F, 21.0F}, {18.0F, 11.0F}, {12.0F, 11.0F}}, true);
            break;
        case IconGlyph::Sftp:
            ic.Line(7.5F, 4.5F, 7.5F, 15.5F);
            ic.Poly({{4.2F, 7.8F}, {7.5F, 4.5F}, {10.8F, 7.8F}});
            ic.Line(16.5F, 19.5F, 16.5F, 8.5F);
            ic.Poly({{13.2F, 16.2F}, {16.5F, 19.5F}, {19.8F, 16.2F}});
            break;
        case IconGlyph::Folder:
            ic.Poly({{3.0F, 6.5F}, {3.0F, 18.5F}, {21.0F, 18.5F}, {21.0F, 8.5F}, {12.0F, 8.5F}, {9.8F, 5.5F}, {4.0F, 5.5F}}, true);
            break;
        case IconGlyph::File:
            ic.Poly({{6.0F, 3.5F}, {14.0F, 3.5F}, {18.5F, 8.0F}, {18.5F, 20.5F}, {6.0F, 20.5F}}, true);
            ic.Poly({{14.0F, 3.5F}, {14.0F, 8.0F}, {18.5F, 8.0F}});
            break;
        case IconGlyph::Key:
            ic.CircleOutline(8.2F, 12.0F, 4.2F);
            ic.Line(12.4F, 12.0F, 20.8F, 12.0F);
            ic.Line(17.4F, 12.0F, 17.4F, 15.4F);
            ic.Line(20.4F, 12.0F, 20.4F, 14.6F);
            break;
        case IconGlyph::Shield: {
            Path path;
            path.MoveTo(ic.P(12.0F, 3.0F));
            path.LineTo(ic.P(19.2F, 5.8F));
            path.LineTo(ic.P(19.2F, 11.4F));
            path.QuadraticTo(ic.P(19.2F, 17.4F), ic.P(12.0F, 21.0F));
            path.QuadraticTo(ic.P(4.8F, 17.4F), ic.P(4.8F, 11.4F));
            path.LineTo(ic.P(4.8F, 5.8F));
            path.Close();
            paint.StrokePath(std::move(path), color, ic.stroke);
            ic.Poly({{9.2F, 12.0F}, {11.2F, 14.0F}, {15.2F, 9.8F}});
            break;
        }
        case IconGlyph::Lock:
            ic.RoundRect(5.0F, 11.0F, 14.0F, 9.5F, 2.2F);
            ic.Arc(12.0F, 11.0F, 4.0F, 180.0F, 180.0F);
            ic.Line(8.0F, 11.0F, 8.0F, 8.5F);
            ic.Line(16.0F, 11.0F, 16.0F, 8.5F);
            ic.Dot(12.0F, 15.6F, 1.25F);
            break;
        case IconGlyph::Network:
            ic.CircleOutline(12.0F, 12.0F, 8.5F);
            ic.Line(3.8F, 12.0F, 20.2F, 12.0F);
            ic.Line(5.6F, 7.6F, 18.4F, 7.6F);
            ic.Line(5.6F, 16.4F, 18.4F, 16.4F);
            ic.Line(12.0F, 3.5F, 12.0F, 20.5F);
            break;
        case IconGlyph::Serial:
            ic.RoundRect(6.5F, 6.5F, 11.0F, 11.0F, 2.0F);
            ic.Line(9.5F, 3.0F, 9.5F, 6.5F);
            ic.Line(14.5F, 3.0F, 14.5F, 6.5F);
            ic.Line(9.5F, 17.5F, 9.5F, 21.0F);
            ic.Line(14.5F, 17.5F, 14.5F, 21.0F);
            ic.Line(3.0F, 9.5F, 6.5F, 9.5F);
            ic.Line(3.0F, 14.5F, 6.5F, 14.5F);
            ic.Line(17.5F, 9.5F, 21.0F, 9.5F);
            ic.Line(17.5F, 14.5F, 21.0F, 14.5F);
            break;
        case IconGlyph::Socket:
            ic.CircleOutline(12.0F, 12.0F, 8.2F);
            ic.Dot(9.0F, 10.5F, 1.35F);
            ic.Dot(15.0F, 10.5F, 1.35F);
            ic.Line(12.0F, 14.5F, 12.0F, 16.8F);
            break;
        case IconGlyph::Container:
            ic.Poly({{12.0F, 3.0F}, {20.0F, 7.4F}, {20.0F, 16.6F}, {12.0F, 21.0F}, {4.0F, 16.6F}, {4.0F, 7.4F}}, true);
            ic.Poly({{4.0F, 7.4F}, {12.0F, 11.8F}, {20.0F, 7.4F}});
            ic.Line(12.0F, 11.8F, 12.0F, 21.0F);
            break;
        case IconGlyph::Hosts:
            ic.RoundRect(3.0F, 4.0F, 18.0F, 16.0F, 2.5F);
            ic.Line(9.0F, 4.0F, 9.0F, 20.0F);
            break;
        case IconGlyph::Settings: {
            ic.CircleOutline(12.0F, 12.0F, 3.2F);
            ic.CircleOutline(12.0F, 12.0F, 6.8F);
            for (int i = 0; i < 6; ++i) {
                const float angle = static_cast<float>(i) * (kPi / 3.0F);
                const float c = std::cos(angle);
                const float s = std::sin(angle);
                ic.Line(12.0F + c * 6.8F, 12.0F + s * 6.8F, 12.0F + c * 9.5F, 12.0F + s * 9.5F);
            }
            break;
        }
        case IconGlyph::Search:
            ic.CircleOutline(10.8F, 10.8F, 6.2F);
            ic.Line(15.4F, 15.4F, 20.2F, 20.2F);
            break;
        case IconGlyph::Refresh:
        case IconGlyph::Reconnect:
            ic.Arc(12.0F, 12.0F, 7.2F, -35.0F, 295.0F);
            ic.Poly({{16.4F, 4.6F}, {19.5F, 8.0F}, {15.2F, 8.8F}});
            break;
        case IconGlyph::Edit:
            ic.Poly({{4.5F, 19.5F}, {6.0F, 14.5F}, {16.2F, 4.3F}, {19.7F, 7.8F}, {9.5F, 18.0F}}, true);
            ic.Line(13.8F, 6.7F, 17.3F, 10.2F);
            break;
        case IconGlyph::Delete:
            ic.Line(4.5F, 6.8F, 19.5F, 6.8F);
            ic.Poly({{9.2F, 6.8F}, {9.8F, 4.2F}, {14.2F, 4.2F}, {14.8F, 6.8F}});
            ic.Poly({{6.5F, 6.8F}, {7.6F, 19.6F}, {16.4F, 19.6F}, {17.5F, 6.8F}});
            ic.Line(10.2F, 10.5F, 10.2F, 16.0F);
            ic.Line(13.8F, 10.5F, 13.8F, 16.0F);
            break;
        case IconGlyph::Copy:
            ic.RoundRect(8.5F, 8.5F, 11.5F, 12.0F, 2.0F);
            ic.Poly({{15.5F, 8.5F}, {15.5F, 4.8F}, {5.0F, 4.8F}, {5.0F, 15.5F}, {8.5F, 15.5F}});
            break;
        case IconGlyph::Download:
            ic.Line(12.0F, 4.0F, 12.0F, 15.0F);
            ic.Poly({{7.8F, 11.2F}, {12.0F, 15.4F}, {16.2F, 11.2F}});
            ic.Poly({{4.5F, 16.5F}, {4.5F, 19.5F}, {19.5F, 19.5F}, {19.5F, 16.5F}});
            break;
        case IconGlyph::Upload:
            ic.Line(12.0F, 15.0F, 12.0F, 4.5F);
            ic.Poly({{7.8F, 8.6F}, {12.0F, 4.4F}, {16.2F, 8.6F}});
            ic.Poly({{4.5F, 16.5F}, {4.5F, 19.5F}, {19.5F, 19.5F}, {19.5F, 16.5F}});
            break;
        case IconGlyph::Up:
            ic.Line(12.0F, 19.0F, 12.0F, 5.5F);
            ic.Poly({{6.5F, 11.0F}, {12.0F, 5.5F}, {17.5F, 11.0F}});
            break;
        case IconGlyph::ChevronDown:
            ic.Poly({{6.5F, 9.5F}, {12.0F, 15.0F}, {17.5F, 9.5F}});
            break;
        case IconGlyph::ChevronRight:
            ic.Poly({{9.5F, 6.5F}, {15.0F, 12.0F}, {9.5F, 17.5F}});
            break;
        case IconGlyph::Check:
            ic.Poly({{5.2F, 12.4F}, {9.8F, 17.0F}, {18.8F, 7.6F}});
            break;
        case IconGlyph::Sun: {
            ic.CircleOutline(12.0F, 12.0F, 4.0F);
            for (int i = 0; i < 8; ++i) {
                const float angle = static_cast<float>(i) * (kPi / 4.0F);
                const float c = std::cos(angle);
                const float s = std::sin(angle);
                ic.Line(12.0F + c * 6.8F, 12.0F + s * 6.8F, 12.0F + c * 9.2F, 12.0F + s * 9.2F);
            }
            break;
        }
        case IconGlyph::Moon: {
            Path path;
            path.MoveTo(ic.P(18.6F, 14.4F));
            path.ArcTo({7.4F * ic.scale, 7.4F * ic.scale}, 0.0F, ArcSize::Large, ArcDirection::Clockwise, ic.P(9.6F, 5.4F));
            path.ArcTo({5.8F * ic.scale, 5.8F * ic.scale}, 0.0F, ArcSize::Small, ArcDirection::CounterClockwise, ic.P(18.6F, 14.4F));
            path.Close();
            paint.StrokePath(std::move(path), color, ic.stroke);
            break;
        }
        case IconGlyph::Monitor:
            ic.RoundRect(3.2F, 4.5F, 17.6F, 12.2F, 2.0F);
            ic.Line(12.0F, 16.7F, 12.0F, 19.6F);
            ic.Line(8.2F, 19.6F, 15.8F, 19.6F);
            break;
        case IconGlyph::Home:
            ic.Poly({{3.5F, 11.2F}, {12.0F, 4.0F}, {20.5F, 11.2F}});
            ic.Poly({{5.8F, 10.2F}, {5.8F, 19.6F}, {18.2F, 19.6F}, {18.2F, 10.2F}});
            ic.Poly({{9.8F, 19.6F}, {9.8F, 13.8F}, {14.2F, 13.8F}, {14.2F, 19.6F}});
            break;
        case IconGlyph::Grid:
            ic.RoundRect(3.8F, 3.8F, 6.8F, 6.8F, 1.5F);
            ic.RoundRect(13.4F, 3.8F, 6.8F, 6.8F, 1.5F);
            ic.RoundRect(3.8F, 13.4F, 6.8F, 6.8F, 1.5F);
            ic.RoundRect(13.4F, 13.4F, 6.8F, 6.8F, 1.5F);
            break;
        case IconGlyph::List:
            ic.Line(8.2F, 6.5F, 20.0F, 6.5F);
            ic.Line(8.2F, 12.0F, 20.0F, 12.0F);
            ic.Line(8.2F, 17.5F, 20.0F, 17.5F);
            ic.Dot(4.5F, 6.5F, 1.15F);
            ic.Dot(4.5F, 12.0F, 1.15F);
            ic.Dot(4.5F, 17.5F, 1.15F);
            break;
        case IconGlyph::More:
            ic.Dot(5.8F, 12.0F, 1.35F);
            ic.Dot(12.0F, 12.0F, 1.35F);
            ic.Dot(18.2F, 12.0F, 1.35F);
            break;
        case IconGlyph::Server:
            ic.RoundRect(3.5F, 4.2F, 17.0F, 6.4F, 1.8F);
            ic.RoundRect(3.5F, 13.4F, 17.0F, 6.4F, 1.8F);
            ic.Dot(7.0F, 7.4F, 1.0F);
            ic.Dot(7.0F, 16.6F, 1.0F);
            ic.Line(11.0F, 7.4F, 17.0F, 7.4F);
            ic.Line(11.0F, 16.6F, 17.0F, 16.6F);
            break;
        case IconGlyph::Clock:
            ic.CircleOutline(12.0F, 12.0F, 8.2F);
            ic.Line(12.0F, 7.5F, 12.0F, 12.2F);
            ic.Line(12.0F, 12.2F, 15.6F, 14.2F);
            break;
        case IconGlyph::Pulse:
            ic.Poly({{3.0F, 12.0F}, {7.0F, 12.0F}, {9.4F, 6.0F}, {13.6F, 18.0F}, {16.2F, 12.0F}, {21.0F, 12.0F}});
            break;
        case IconGlyph::Duplicate:
            ic.RoundRect(8.2F, 8.2F, 12.0F, 12.0F, 2.0F);
            ic.Poly({{15.8F, 8.2F}, {15.8F, 4.2F}, {4.2F, 4.2F}, {4.2F, 15.8F}, {8.2F, 15.8F}});
            break;
        case IconGlyph::SidebarToggle:
            ic.RoundRect(3.2F, 4.2F, 17.6F, 15.6F, 2.4F);
            ic.Line(9.0F, 4.2F, 9.0F, 19.8F);
            break;
        case IconGlyph::CollapseAll:
            ic.Poly({{7.0F, 9.5F}, {12.0F, 5.2F}, {17.0F, 9.5F}});
            ic.Poly({{7.0F, 14.5F}, {12.0F, 18.8F}, {17.0F, 14.5F}});
            break;
        case IconGlyph::ExpandAll:
            ic.Poly({{7.0F, 8.0F}, {12.0F, 12.2F}, {17.0F, 8.0F}});
            ic.Poly({{7.0F, 14.0F}, {12.0F, 18.2F}, {17.0F, 14.0F}});
            break;
    }
}

} // namespace

// 绘制固定尺寸的单色矢量图标，全平台不依赖外部 SVG 变换矩阵
export View GlyphIcon(IconGlyph glyph, float size, Color color, float stroke_scale = 1.0F) {
    return Canvas([glyph, color, stroke_scale](PaintContext& paint, Size sz) {
        PaintGlyph(glyph, paint, sz, color, stroke_scale);
    }).With(Frame{.width = size, .height = size});
}

// 绘制用于连接状态、隧道运行态的纯色状态圆点
export View StatusDot(Color color, float diameter = 7.0F) {
    return Canvas([color](PaintContext& paint, Size sz) {
        const float r = std::min(sz.width, sz.height) * 0.5F;
        if (r > 0.0F) {
            paint.DrawCircle({sz.width * 0.5F, sz.height * 0.5F}, r, color);
        }
    }).With(Frame{.width = diameter, .height = diameter});
}

} // namespace paniterm::ui
