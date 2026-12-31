#include "about_dialog.h"
#include "src/ui/theme/icons.h"
#include "src/ui/theme/theme_manager.h"

#include <QDesktopServices>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPointF>
#include <QPolygonF>
#include <QPushButton>
#include <QTimer>
#include <QToolTip>
#include <QUrl>
#include <QVBoxLayout>
#include <QVariantAnimation>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>

namespace {

constexpr const char* kAppVersion      = "Version 4.1.0";
constexpr const char* kGithubUrl       = "https://github.com/NeTRuNNeRGLiTCH/manga-cleaner";
constexpr const char* kDiscordUrl      = "https://discord.gg/zcTQ9yG3rE";
// Paste your Buy Me a Coffee / Ko-fi URL here once your payout wallet is set up
constexpr const char* kBuyMeACoffeeUrl = "";

constexpr int kDialogWidth         = 446;
constexpr int kCompactHeight       = 368;
constexpr int kExpandedHeight      = 654;
constexpr int kSecretClickTarget   = 5;
constexpr qint64 kClickResetMs     = 2400;

constexpr double kPi = 3.14159265358979323846;

uint32_t xorshift32(uint32_t& state) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

double rand01(uint32_t& state) {
    return static_cast<double>(xorshift32(state) & 0x00FFFFFFu) / 16777216.0;
}

// ============================================================================
// Subtle Clickable Axis V4 Emblem with Crisp Pulse Feedback on Clicks 3 & 4
// Visually 100% identical to a static 60x60 centered QLabel when idle.
// ============================================================================
class AxisLogoTrigger final : public QWidget {
public:
    explicit AxisLogoTrigger(const QPixmap& pm, QWidget* parent = nullptr)
        : QWidget(parent), m_pixmap(pm) {
        setFixedSize(76, 68);
        setAttribute(Qt::WA_TranslucentBackground);

        m_pulse_timer = new QTimer(this);
        m_pulse_timer->setInterval(16);
        connect(m_pulse_timer, &QTimer::timeout, this, [this]() {
            m_pulse_t += 0.058;
            if (m_pulse_t >= 1.0) {
                m_pulse_t = 1.0;
                m_pulse_timer->stop();
            }
            update();
        });
    }

    void set_click_callback(std::function<void()> cb) {
        m_on_click = std::move(cb);
    }

    void set_ring_color(const QColor& c) {
        m_ring_color = c;
    }

    void trigger_pulse(double strength = 1.0) {
        m_pulse_strength = std::clamp(strength, 0.4, 1.4);
        m_pulse_t = 0.0;
        if (!m_pulse_timer->isActive()) m_pulse_timer->start();
        update();
    }

protected:
    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton) {
            if (m_on_click) m_on_click();
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);

        const QPointF center(width() * 0.5, height() * 0.5);

        // Understated concentric monochrome ink-ripple on clicks 3, 4 & unlock
        if (m_pulse_t < 1.0) {
            const double ease = 1.0 - std::pow(1.0 - m_pulse_t, 3.0);
            const double fade = (1.0 - m_pulse_t) * (1.0 - m_pulse_t);
            const double radius = 24.0 + ease * (11.0 * m_pulse_strength);

            QColor ring = m_ring_color;
            ring.setAlphaF(std::clamp(0.42 * fade * m_pulse_strength, 0.0, 0.65));
            p.setPen(QPen(ring, 1.15));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(center, radius, radius);
        }

        if (!m_pixmap.isNull()) {
            const double bump = (m_pulse_t < 1.0)
                ? (std::sin(m_pulse_t * kPi) * 0.048 * m_pulse_strength)
                : 0.0;
            const double draw_sz = 60.0 * (1.0 + bump);
            const QRectF dst(center.x() - draw_sz * 0.5, center.y() - draw_sz * 0.5, draw_sz, draw_sz);
            p.drawPixmap(dst, m_pixmap, QRectF(m_pixmap.rect()));
        }
    }

private:
    QPixmap m_pixmap;
    QColor m_ring_color{ 140, 140, 148 };
    QTimer* m_pulse_timer = nullptr;
    std::function<void()> m_on_click;
    double m_pulse_t = 1.0;
    double m_pulse_strength = 1.0;
};

// ============================================================================
// The Mangaka's Ink Atelier — Authentic Japanese Kent Paper Manuscript Board
// * Non-photo-blue genkō yōshi bleed/trim & tombo corner crop marks
// * Velocity-sensitive calligraphic Sumi G-Pen with fast-flick ink splatter
// * Paper-locked 45-deg halftone Screentone Brush
// * Right-click animated Shūchūsen focus-lines + halftone burst
// ============================================================================
class MangaAtelierCanvas final : public QWidget {
public:
    enum class Tool {
        GPen = 0,
        Screentone = 1
    };

    explicit MangaAtelierCanvas(QWidget* parent = nullptr)
        : QWidget(parent) {
        setFixedHeight(198);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setMouseTracking(true);
        setCursor(Qt::CrossCursor);

        m_anim_timer = new QTimer(this);
        m_anim_timer->setInterval(16);
        connect(m_anim_timer, &QTimer::timeout, this, &MangaAtelierCanvas::tick_burst);
    }

    void set_tool(Tool tool) {
        m_tool = tool;
    }

    void clear_sheet() {
        m_burst_active = false;
        m_anim_timer->stop();
        if (!m_ink_layer.isNull()) {
            m_ink_layer.fill(Qt::transparent);
        }
        m_has_marks = false;
        update();
    }

    void set_frame_border_color(const QColor& c) {
        m_frame_border = c;
        update();
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QWidget::resizeEvent(event);
        ensure_buffers();
    }

    void mousePressEvent(QMouseEvent* event) override {
        ensure_buffers();
        if (event->button() == Qt::RightButton) {
            trigger_focus_burst(event->position());
            event->accept();
            return;
        }
        if (event->button() == Qt::LeftButton) {
            m_drawing = true;
            m_has_marks = true;
            const QPointF pt = event->position();
            m_last_pt = pt;
            m_last_mid = pt;
            m_smooth_vel = 0.20;
            m_last_width = 2.6;
            m_stroke_clock.start();
            m_last_splatter_ms = -100;

            if (m_tool == Tool::GPen) {
                stamp_gpen_dot(pt, 1.35);
            }
            else {
                stamp_screentone_dab(pt, 13.5);
            }
            update();
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (!m_drawing) {
            QWidget::mouseMoveEvent(event);
            return;
        }
        ensure_buffers();
        const QPointF cur = event->position();
        const QPointF delta = cur - m_last_pt;
        const double dist = std::hypot(delta.x(), delta.y());
        if (dist < 0.75) {
            event->accept();
            return;
        }

        const qint64 elapsed_ms = (std::max)(qint64(2), m_stroke_clock.restart());
        const double inst_vel = dist / static_cast<double>(elapsed_ms); // logical px / ms
        m_smooth_vel = m_smooth_vel * 0.62 + inst_vel * 0.38;

        if (m_tool == Tool::GPen) {
            // Velocity -> calligraphic G-Pen nib flex (thick rich pressure on slow curves, razor taper on fast flicks)
            const double vel_t = std::clamp((m_smooth_vel - 0.12) / 1.65, 0.0, 1.0);
            const double target_w = 4.55 - 3.90 * std::pow(vel_t, 0.72);
            const QPointF new_mid = (m_last_pt + cur) * 0.5;
            draw_gpen_quad_curve(m_last_mid, m_last_pt, new_mid, m_last_width, target_w);

            // Authentic subtle micro Sumi ink droplets on brisk G-Pen flicks
            m_total_stroke_ms += elapsed_ms;
            if (inst_vel > 1.38 && (m_total_stroke_ms - m_last_splatter_ms) > 26 && rand01(m_rng) < 0.34) {
                m_last_splatter_ms = m_total_stroke_ms;
                emit_flick_splatter(cur, delta / dist, inst_vel);
            }

            m_last_mid = new_mid;
            m_last_width = target_w;
        }
        else {
            // Smooth continuous Screentone Brush sweep along paper-locked 45-deg halftone matrix
            const int steps = (std::max)(1, static_cast<int>(std::ceil(dist / 4.2)));
            for (int i = 1; i <= steps; ++i) {
                const double f = static_cast<double>(i) / static_cast<double>(steps);
                stamp_screentone_dab(m_last_pt + delta * f, 13.5);
            }
        }

        m_last_pt = cur;
        update();
        event->accept();
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && m_drawing) {
            m_drawing = false;
            if (m_tool == Tool::GPen) {
                // Crisp calligraphic release taper toward endpoint
                const QPointF cur = event->position();
                const QPointF tail = (m_last_mid + cur) * 0.5;
                draw_gpen_quad_curve(m_last_mid, tail, cur, m_last_width, (std::min)(m_last_width, 0.70));
                update();
            }
            event->accept();
            return;
        }
        QWidget::mouseReleaseEvent(event);
    }

    void paintEvent(QPaintEvent*) override {
        ensure_buffers();

        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);

        // Rounded manuscript board clip
        QPainterPath clip;
        clip.addRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 6.0, 6.0);
        p.setClipPath(clip);

        // Subtle crisp impact shake during active Shūchūsen burst
        QPointF shake(0.0, 0.0);
        if (m_burst_active) {
            const double kick = (1.0 - m_burst_t) * (1.0 - m_burst_t) * 1.65;
            shake = QPointF(std::sin(m_burst_t * 36.0) * kick, std::cos(m_burst_t * 44.0) * kick * 0.75);
        }

        p.save();
        p.translate(shake);
        p.drawImage(0, 0, m_paper_cache);
        p.drawImage(0, 0, m_ink_layer);

        if (m_burst_active) {
            paint_focus_burst(p, m_burst_t);
        }

        // Delicate non-photo-blue instruction hint when paper is untouched
        if (!m_has_marks && !m_burst_active) {
            QFont f("Cascadia Mono");
            f.setStyleHint(QFont::Monospace);
            f.setPixelSize(9);
            p.setFont(f);
            p.setPen(QColor(96, 168, 206, 152));
            p.drawText(QRectF(26.0, height() - 37.0, width() - 52.0, 14.0),
                       Qt::AlignCenter,
                       "Drag: G-Pen / Screentone  ·  Right-click: Focus Lines");
        }
        p.restore();

        // Crisp hairline recessed edge around the physical Kent manuscript sheet
        p.setClipping(false);
        p.setPen(QPen(m_frame_border, 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 6.0, 6.0);
    }

private:
    struct FocusLine {
        double angle = 0.0;
        double inner_r = 42.0;
        double base_half_w = 2.0;
        double delay = 0.0;
    };

    struct BurstDot {
        double angle = 0.0;
        double radius = 50.0;
        double size = 1.6;
    };

    void ensure_buffers() {
        const qreal dpr = (std::max)(1.0, devicePixelRatioF());
        const int pw = (std::max)(1, static_cast<int>(std::round(width() * dpr)));
        const int ph = (std::max)(1, static_cast<int>(std::round(height() * dpr)));

        if (m_paper_cache.width() == pw && m_paper_cache.height() == ph) {
            return;
        }

        m_paper_cache = QImage(pw, ph, QImage::Format_ARGB32_Premultiplied);
        m_paper_cache.setDevicePixelRatio(dpr);
        render_manuscript_paper();

        QImage new_ink(pw, ph, QImage::Format_ARGB32_Premultiplied);
        new_ink.setDevicePixelRatio(dpr);
        new_ink.fill(Qt::transparent);
        if (!m_ink_layer.isNull()) {
            QPainter cp(&new_ink);
            cp.drawImage(0, 0, m_ink_layer);
        }
        m_ink_layer = std::move(new_ink);
    }

    void render_manuscript_paper() {
        // Warm authentic Japanese Kent paper (#F7F5EF) with ultra-subtle physical fiber tooth
        m_paper_cache.fill(QColor(0xF7, 0xF5, 0xEF));

        uint32_t grain_rng = 0x41B72C9Du;
        const int pw = m_paper_cache.width();
        const int ph = m_paper_cache.height();
        for (int y = 0; y < ph; ++y) {
            QRgb* row = reinterpret_cast<QRgb*>(m_paper_cache.scanLine(y));
            for (int x = 0; x < pw; ++x) {
                const int n = static_cast<int>(xorshift32(grain_rng) & 0x07u) - 3; // [-3..+4] delicate tooth
                const int r = std::clamp(0xF7 + (n / 2), 0, 255);
                const int g = std::clamp(0xF5 + (n / 2), 0, 255);
                const int b = std::clamp(0xEF + (n / 2), 0, 255);
                row[x] = qRgb(r, g, b);
            }
        }

        QPainter p(&m_paper_cache);
        p.setRenderHint(QPainter::Antialiasing, true);

        const double w = static_cast<double>(width());
        const double h = static_cast<double>(height());

        // Classic non-photo-blue cyan (#66B2D6) manga manuscript guides
        const QColor npb_bleed(102, 178, 214, 96);
        const QColor npb_inner(94, 172, 210, 128);
        const QColor npb_crop(86, 166, 206, 168);

        const QRectF bleed(12.5, 11.5, w - 25.0, h - 23.0);
        const QRectF inner(22.5, 20.5, w - 45.0, h - 41.0);

        // Outer bleed line (tachikiri) & inner panel border (uchi-waku)
        p.setPen(QPen(npb_bleed, 0.75, Qt::SolidLine));
        p.setBrush(Qt::NoBrush);
        p.drawRect(bleed);

        p.setPen(QPen(npb_inner, 0.85, Qt::SolidLine));
        p.drawRect(inner);

        // Authentic Japanese corner Tombo (trim/bleed double L-brackets)
        p.setPen(QPen(npb_crop, 0.90));
        auto draw_tombo = [&](double bx, double by, double sx, double sy) {
            // sx, sy point outward from manuscript interior
            const double gap = 3.0;
            const double len = 7.5;
            // Outer bleed arm
            p.drawLine(QPointF(bx, by + sy * gap), QPointF(bx, by + sy * (gap + len)));
            p.drawLine(QPointF(bx + sx * gap, by), QPointF(bx + sx * (gap + len), by));
            // Inner trim L-shoulder
            const double ix = bx - sx * 3.5;
            const double iy = by - sy * 3.5;
            p.drawLine(QPointF(ix, by + sy * 2.0), QPointF(ix, by + sy * (gap + len - 1.5)));
            p.drawLine(QPointF(bx + sx * 2.0, iy), QPointF(bx + sx * (gap + len - 1.5), iy));
        };
        draw_tombo(bleed.left(),  bleed.top(),    -1.0, -1.0);
        draw_tombo(bleed.right(), bleed.top(),     1.0, -1.0);
        draw_tombo(bleed.left(),  bleed.bottom(), -1.0,  1.0);
        draw_tombo(bleed.right(), bleed.bottom(),  1.0,  1.0);

        // Midpoint center cross registration marks (center-tombo) on all 4 edges
        const double mx = w * 0.5;
        const double my = h * 0.5;
        p.drawLine(QPointF(mx - 5.0, 5.5), QPointF(mx + 5.0, 5.5));
        p.drawLine(QPointF(mx, 2.5),       QPointF(mx, 9.5));
        p.drawLine(QPointF(mx - 5.0, h - 5.5), QPointF(mx + 5.0, h - 5.5));
        p.drawLine(QPointF(mx, h - 9.5),       QPointF(mx, h - 2.5));
        p.drawLine(QPointF(5.5, my - 5.0), QPointF(5.5, my + 5.0));
        p.drawLine(QPointF(2.5, my),       QPointF(9.5, my));
        p.drawLine(QPointF(w - 5.5, my - 5.0), QPointF(w - 5.5, my + 5.0));
        p.drawLine(QPointF(w - 9.5, my),       QPointF(w - 2.5, my));

        // Fine millimeter subdivision ticks along inner frame margins
        p.setPen(QPen(QColor(102, 178, 214, 72), 0.7));
        for (double x = inner.left() + 16.0; x < inner.right() - 10.0; x += 16.0) {
            p.drawLine(QPointF(x, inner.top() - 3.0), QPointF(x, inner.top()));
            p.drawLine(QPointF(x, inner.bottom()),    QPointF(x, inner.bottom() + 3.0));
        }

        // Subtle manuscript sheet header/folio marks in non-photo-blue
        QFont f("Cascadia Mono");
        f.setStyleHint(QFont::Monospace);
        f.setPixelSize(8);
        p.setFont(f);
        p.setPen(QColor(92, 168, 206, 138));
        p.drawText(QRectF(inner.left(), 2.0, 110.0, 10.0), Qt::AlignLeft | Qt::AlignVCenter, "AXIS B4 · 135kg");
        p.drawText(QRectF(inner.right() - 48.0, h - 12.0, 48.0, 10.0), Qt::AlignRight | Qt::AlignVCenter, "P. 04");
    }

    void stamp_gpen_dot(const QPointF& pt, double radius) {
        QPainter p(&m_ink_layer);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0x14, 0x14, 0x18));
        p.drawEllipse(pt, radius, radius);
    }

    void draw_gpen_quad_curve(const QPointF& p0, const QPointF& ctrl, const QPointF& p1,
                              double w0, double w1) {
        QPainter p(&m_ink_layer);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0x14, 0x14, 0x18));

        const double approx_len = std::hypot(ctrl.x() - p0.x(), ctrl.y() - p0.y())
                                + std::hypot(p1.x() - ctrl.x(), p1.y() - ctrl.y());
        const int steps = (std::max)(2, static_cast<int>(std::ceil(approx_len * 2.2)));

        for (int i = 0; i <= steps; ++i) {
            const double t = static_cast<double>(i) / static_cast<double>(steps);
            const double omt = 1.0 - t;
            const QPointF pos = (p0 * (omt * omt)) + (ctrl * (2.0 * omt * t)) + (p1 * (t * t));
            const double w = w0 + (w1 - w0) * t;
            const double r = (std::max)(0.30, w * 0.5);
            p.drawEllipse(pos, r, r);
        }
    }

    void emit_flick_splatter(const QPointF& origin, const QPointF& dir, double speed) {
        QPainter p(&m_ink_layer);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0x15, 0x15, 0x1A, 232));

        const QPointF perp(-dir.y(), dir.x());
        const int count = (speed > 2.3) ? 3 : 2;
        for (int i = 0; i < count; ++i) {
            const double fwd = 2.5 + rand01(m_rng) * (6.5 + (std::min)(8.0, speed * 2.2));
            const double lat = (rand01(m_rng) * 2.0 - 1.0) * 7.5;
            const double r = 0.52 + rand01(m_rng) * 0.98;
            const QPointF dp = origin + dir * fwd + perp * lat;
            p.drawEllipse(dp, r, r);
        }
    }

    void stamp_screentone_dab(const QPointF& center, double brush_r) {
        // Paper-locked 45-degree rotated halftone dot grid (classic 60 LPI manga screentone!)
        QPainter p(&m_ink_layer);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0x17, 0x17, 0x1D, 224));

        constexpr double kPitch = 4.6;
        constexpr double kInvSqrt2 = 0.7071067811865475;

        const double cu = (center.x() + center.y()) * kInvSqrt2;
        const double cv = (-center.x() + center.y()) * kInvSqrt2;
        const int iu_min = static_cast<int>(std::floor((cu - brush_r - kPitch) / kPitch));
        const int iu_max = static_cast<int>(std::ceil((cu + brush_r + kPitch) / kPitch));
        const int iv_min = static_cast<int>(std::floor((cv - brush_r - kPitch) / kPitch));
        const int iv_max = static_cast<int>(std::ceil((cv + brush_r + kPitch) / kPitch));

        for (int iu = iu_min; iu <= iu_max; ++iu) {
            const double u = static_cast<double>(iu) * kPitch;
            for (int iv = iv_min; iv <= iv_max; ++iv) {
                const double v = static_cast<double>(iv) * kPitch;
                const double x = (u - v) * kInvSqrt2;
                const double y = (u + v) * kInvSqrt2;
                const double d = std::hypot(x - center.x(), y - center.y());
                if (d <= brush_r) {
                    const double edge = std::clamp((brush_r - d) / 4.2, 0.0, 1.0);
                    const double dot_r = 0.62 + 0.56 * edge;
                    p.drawEllipse(QPointF(x, y), dot_r, dot_r);
                }
            }
        }
    }

    void trigger_focus_burst(const QPointF& center) {
        // If an earlier burst was still mid-flight, bake it cleanly first
        if (m_burst_active) {
            bake_focus_burst();
        }

        m_has_marks = true;
        m_burst_center = center;
        m_burst_t = 0.0;
        m_burst_active = true;
        m_focus_lines.clear();
        m_burst_dots.clear();

        // Generate 54 razor-tapered authentic Japanese manga Shūchūsen wedges
        constexpr int kLineCount = 54;
        m_focus_lines.reserve(kLineCount);
        for (int i = 0; i < kLineCount; ++i) {
            const double base_ang = (2.0 * kPi * static_cast<double>(i)) / static_cast<double>(kLineCount);
            const double jitter   = (rand01(m_rng) - 0.5) * (2.0 * kPi / static_cast<double>(kLineCount)) * 0.72;
            const bool thick_accent = (i % 4 == 0) || (rand01(m_rng) < 0.22);

            FocusLine fl{};
            fl.angle       = base_ang + jitter;
            fl.inner_r     = 26.0 + rand01(m_rng) * 34.0;
            fl.base_half_w = thick_accent ? (1.85 + rand01(m_rng) * 1.85) : (0.55 + rand01(m_rng) * 0.95);
            fl.delay       = rand01(m_rng) * 0.22;
            m_focus_lines.push_back(fl);
        }

        // Accompany with crisp radiating halftone screentone impact droplets
        constexpr int kDotCount = 42;
        m_burst_dots.reserve(kDotCount);
        for (int i = 0; i < kDotCount; ++i) {
            BurstDot bd{};
            bd.angle  = rand01(m_rng) * 2.0 * kPi;
            bd.radius = 22.0 + rand01(m_rng) * 58.0;
            bd.size   = 0.85 + rand01(m_rng) * 1.45;
            m_burst_dots.push_back(bd);
        }

        if (!m_anim_timer->isActive()) m_anim_timer->start();
        update();
    }

    void paint_focus_burst(QPainter& p, double progress) const {
        p.save();
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);

        const double outer_r = std::hypot(static_cast<double>(width()), static_cast<double>(height())) + 24.0;

        // Tapered Sumi ink Shūchūsen wedges streaking inward from outer border
        p.setBrush(QColor(0x14, 0x14, 0x18, 240));
        for (const FocusLine& fl : m_focus_lines) {
            const double local_t = std::clamp((progress - fl.delay) / (std::max)(0.15, 1.0 - fl.delay), 0.0, 1.0);
            if (local_t <= 0.001) continue;
            const double ease = 1.0 - std::pow(1.0 - local_t, 3.0);

            const double cur_tip_r = outer_r + (fl.inner_r - outer_r) * ease;
            const double ca = std::cos(fl.angle);
            const double sa = std::sin(fl.angle);
            const QPointF dir(ca, sa);
            const QPointF perp(-sa, ca);

            const QPointF tip   = m_burst_center + dir * cur_tip_r;
            const QPointF base1 = m_burst_center + dir * outer_r + perp * fl.base_half_w;
            const QPointF base2 = m_burst_center + dir * outer_r - perp * fl.base_half_w;

            QPolygonF wedge;
            wedge << tip << base1 << base2;
            p.drawPolygon(wedge);
        }

        // Halftone screentone burst halo expanding crisp radial dots around the focal ring
        const double dot_ease = 1.0 - std::pow(1.0 - std::clamp(progress * 1.25, 0.0, 1.0), 3.0);
        p.setBrush(QColor(0x17, 0x17, 0x1D, 208));
        for (const BurstDot& bd : m_burst_dots) {
            const double r_now = bd.radius * (0.45 + 0.55 * dot_ease);
            const QPointF pt = m_burst_center + QPointF(std::cos(bd.angle) * r_now, std::sin(bd.angle) * r_now);
            const double sz = bd.size * (0.35 + 0.65 * dot_ease);
            p.drawEllipse(pt, sz, sz);
        }

        p.restore();
    }

    void bake_focus_burst() {
        ensure_buffers();
        QPainter p(&m_ink_layer);
        paint_focus_burst(p, 1.0);
        m_burst_active = false;
    }

    void tick_burst() {
        if (!m_burst_active) {
            m_anim_timer->stop();
            return;
        }
        m_burst_t += 0.055;
        if (m_burst_t >= 1.0) {
            m_burst_t = 1.0;
            bake_focus_burst();
            m_anim_timer->stop();
        }
        update();
    }

    Tool m_tool = Tool::GPen;
    QImage m_paper_cache;
    QImage m_ink_layer;
    QColor m_frame_border{ 60, 60, 66 };

    bool m_drawing = false;
    bool m_has_marks = false;
    QPointF m_last_pt;
    QPointF m_last_mid;
    double m_smooth_vel = 0.0;
    double m_last_width = 2.4;
    QElapsedTimer m_stroke_clock;
    qint64 m_total_stroke_ms = 0;
    qint64 m_last_splatter_ms = -100;

    bool m_burst_active = false;
    double m_burst_t = 0.0;
    QPointF m_burst_center;
    std::vector<FocusLine> m_focus_lines;
    std::vector<BurstDot> m_burst_dots;
    QTimer* m_anim_timer = nullptr;

    uint32_t m_rng = 0x5EED2B42u;
};

} // namespace

about_dialog::about_dialog(QWidget* parent) : QDialog(parent) {
    const StudioTheme& t = theme_manager::instance().current();
    setWindowTitle("About Axis Studio");
    setFixedSize(kDialogWidth, kCompactHeight);

    const QColor coffee_accent  = t.is_light ? QColor("#B47B1A") : QColor("#E5B454");
    const QColor discord_accent = t.is_light ? QColor("#4C5BD4") : QColor("#8594F5");

    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(28, 22, 28, 20);
    lay->setSpacing(10);

    // Axis V4 emblem (visually identical to static 60x60 centered icon; 5 clicks unlocks Ink Atelier)
    const QPixmap raw_pm(":/axis_cleaner/assets/axis_cleaner.png");
    const QPixmap scaled_pm = raw_pm.isNull()
        ? QPixmap()
        : raw_pm.scaled(120, 120, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    auto* logo = new AxisLogoTrigger(scaled_pm, this);
    logo->set_ring_color(t.border_strong);
    logo->set_click_callback([this]() { handle_logo_click(); });
    m_logo_trigger = logo;

    auto* logo_row = new QHBoxLayout();
    logo_row->setContentsMargins(0, 0, 0, 0);
    logo_row->addStretch();
    logo_row->addWidget(logo);
    logo_row->addStretch();
    lay->addLayout(logo_row);

    auto* title = new QLabel("Axis Studio", this);
    title->setObjectName("AboutTitle");
    title->setAlignment(Qt::AlignCenter);
    lay->addWidget(title);

    auto* ver = new QLabel(kAppVersion, this);
    ver->setObjectName("AboutVer");
    ver->setAlignment(Qt::AlignCenter);
    lay->addWidget(ver);

    auto* summary = new QLabel(
        "Desktop scanlation studio for manga and webtoon translation, cleaning, and typesetting.", this);
    summary->setObjectName("AboutSummary");
    summary->setAlignment(Qt::AlignCenter);
    summary->setWordWrap(true);
    lay->addWidget(summary);

    // Minimal hairline-bordered metadata strip
    auto* strip = new QFrame(this);
    strip->setObjectName("MetaStrip");
    auto* sl = new QVBoxLayout(strip);
    sl->setContentsMargins(14, 9, 14, 9);
    sl->setSpacing(6);

    auto add_row = [&](const QString& key, const QString& val) {
        auto* r = new QHBoxLayout();
        r->setContentsMargins(0, 0, 0, 0);
        auto* kl = new QLabel(key, strip);
        kl->setObjectName("MetaKey");
        auto* vl = new QLabel(val, strip);
        vl->setObjectName("MetaVal");
        r->addWidget(kl);
        r->addStretch();
        r->addWidget(vl);
        sl->addLayout(r);
    };

    add_row("Stack", "Qt 6 · OpenCV · TensorRT-RTX");
    auto* div = new QFrame(strip);
    div->setObjectName("MetaDiv");
    div->setFixedHeight(1);
    sl->addWidget(div);
    add_row("License", "Apache-2.0");

    lay->addWidget(strip);

    // Community & Support Links Row: GitHub · Discord · Buy Me a Coffee
    auto* links_row = new QHBoxLayout();
    links_row->setSpacing(8);

    auto* github_btn = new QPushButton(" GitHub", this);
    github_btn->setObjectName("AboutBtn");
    github_btn->setFixedHeight(32);
    github_btn->setCursor(Qt::PointingHandCursor);
    github_btn->setToolTip(kGithubUrl);
    github_btn->setIcon(ui_icons::icon("github", t.text_primary, 14));
    github_btn->setIconSize(QSize(14, 14));
    connect(github_btn, &QPushButton::clicked, this, []() {
        QDesktopServices::openUrl(QUrl(kGithubUrl));
    });

    auto* discord_btn = new QPushButton(" Discord", this);
    discord_btn->setObjectName("DiscordBtn");
    discord_btn->setFixedHeight(32);
    discord_btn->setCursor(Qt::PointingHandCursor);
    discord_btn->setToolTip(kDiscordUrl);
    discord_btn->setIcon(ui_icons::icon("discord", discord_accent, 14));
    discord_btn->setIconSize(QSize(14, 14));
    connect(discord_btn, &QPushButton::clicked, this, []() {
        QDesktopServices::openUrl(QUrl(kDiscordUrl));
    });

    auto* coffee_btn = new QPushButton(" Buy Me a Coffee", this);
    coffee_btn->setObjectName("CoffeeBtn");
    coffee_btn->setFixedHeight(32);
    coffee_btn->setCursor(Qt::PointingHandCursor);
    coffee_btn->setIcon(ui_icons::icon("coffee", coffee_accent, 14));
    coffee_btn->setIconSize(QSize(14, 14));
    const QString bmc_url = QString::fromUtf8(kBuyMeACoffeeUrl).trimmed();
    coffee_btn->setToolTip(bmc_url.isEmpty() ? "Support page coming soon" : bmc_url);
    connect(coffee_btn, &QPushButton::clicked, this, [coffee_btn, bmc_url]() {
        if (!bmc_url.isEmpty()) {
            QDesktopServices::openUrl(QUrl(bmc_url));
        }
        else {
            QToolTip::showText(
                coffee_btn->mapToGlobal(QPoint(coffee_btn->width() / 2, 0)),
                "Support link coming soon!",
                coffee_btn);
        }
    });

    links_row->addWidget(github_btn, 2);
    links_row->addWidget(discord_btn, 2);
    links_row->addWidget(coffee_btn, 3);
    lay->addLayout(links_row);

    // Hidden Easter Egg Panel: The Mangaka's Ink Atelier (folded by default)
    m_atelier_panel = new QFrame(this);
    m_atelier_panel->setObjectName("AtelierPanel");
    m_atelier_panel->setVisible(false);

    auto* al = new QVBoxLayout(m_atelier_panel);
    al->setContentsMargins(10, 9, 10, 10);
    al->setSpacing(8);

    auto* toolbar = new QHBoxLayout();
    toolbar->setContentsMargins(2, 0, 2, 0);
    toolbar->setSpacing(5);

    auto* atelier_tag = new QLabel("INK ATELIER · B4", m_atelier_panel);
    atelier_tag->setObjectName("AtelierTag");
    toolbar->addWidget(atelier_tag);
    toolbar->addStretch();

    auto* canvas = new MangaAtelierCanvas(m_atelier_panel);
    m_atelier_canvas = canvas;

    m_gpen_btn = new QPushButton("G-Pen", m_atelier_panel);
    m_gpen_btn->setObjectName("AtelierToolPill");
    m_gpen_btn->setCheckable(true);
    m_gpen_btn->setChecked(true);
    m_gpen_btn->setFixedHeight(22);
    m_gpen_btn->setCursor(Qt::PointingHandCursor);

    m_tone_btn = new QPushButton("Screentone", m_atelier_panel);
    m_tone_btn->setObjectName("AtelierToolPill");
    m_tone_btn->setCheckable(true);
    m_tone_btn->setChecked(false);
    m_tone_btn->setFixedHeight(22);
    m_tone_btn->setCursor(Qt::PointingHandCursor);

    auto* clear_btn = new QPushButton("Clear", m_atelier_panel);
    clear_btn->setObjectName("AtelierActionPill");
    clear_btn->setFixedHeight(22);
    clear_btn->setCursor(Qt::PointingHandCursor);

    auto* fold_btn = new QPushButton("Close Atelier", m_atelier_panel);
    fold_btn->setObjectName("AtelierActionPill");
    fold_btn->setFixedHeight(22);
    fold_btn->setCursor(Qt::PointingHandCursor);

    connect(m_gpen_btn, &QPushButton::clicked, this, [this, canvas]() {
        m_gpen_btn->setChecked(true);
        m_tone_btn->setChecked(false);
        canvas->set_tool(MangaAtelierCanvas::Tool::GPen);
    });
    connect(m_tone_btn, &QPushButton::clicked, this, [this, canvas]() {
        m_tone_btn->setChecked(true);
        m_gpen_btn->setChecked(false);
        canvas->set_tool(MangaAtelierCanvas::Tool::Screentone);
    });
    connect(clear_btn, &QPushButton::clicked, this, [canvas]() {
        canvas->clear_sheet();
    });
    connect(fold_btn, &QPushButton::clicked, this, [this]() {
        set_atelier_open(false, true);
    });

    toolbar->addWidget(m_gpen_btn);
    toolbar->addWidget(m_tone_btn);
    toolbar->addWidget(clear_btn);
    toolbar->addWidget(fold_btn);
    al->addLayout(toolbar);
    al->addWidget(canvas);

    lay->addWidget(m_atelier_panel);
    lay->addStretch();

    auto* foot = new QHBoxLayout();
    auto* close_btn = new QPushButton("Close", this);
    close_btn->setObjectName("AboutBtn");
    close_btn->setFixedSize(96, 32);
    close_btn->setCursor(Qt::PointingHandCursor);
    connect(close_btn, &QPushButton::clicked, this, &QDialog::accept);
    foot->addStretch();
    foot->addWidget(close_btn);
    lay->addLayout(foot);

    m_height_anim = new QVariantAnimation(this);
    m_height_anim->setDuration(260);
    m_height_anim->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_height_anim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
        setFixedHeight(v.toInt());
    });
    connect(m_height_anim, &QVariantAnimation::finished, this, [this]() {
        if (!m_atelier_open && m_atelier_panel) {
            m_atelier_panel->setVisible(false);
        }
    });

    apply_theme();
    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() {
        apply_theme();
    });
}

void about_dialog::apply_theme() {
    const StudioTheme& t = theme_manager::instance().current();
    const QColor coffee_accent  = t.is_light ? QColor("#B47B1A") : QColor("#E5B454");
    const QColor discord_accent = t.is_light ? QColor("#4C5BD4") : QColor("#8594F5");

    setStyleSheet(QString(
        "QDialog { background: %1; }"
        "QLabel#AboutTitle { color: %5; font-size: 18px; font-weight: 600; background: transparent; }"
        "QLabel#AboutVer { color: %10; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 11px; background: transparent; }"
        "QLabel#AboutSummary { color: %11; font-size: 12px; background: transparent; padding: 2px 6px; }"
        "QLabel#MetaKey { color: %10; font-size: 11px; background: transparent; }"
        "QLabel#MetaVal { color: %5; font-size: 11px; font-weight: 500; background: transparent; }"
        "QLabel#AtelierTag { color: %10; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 9px; font-weight: 600; letter-spacing: 0.8px; background: transparent; }"
        "QFrame#MetaStrip, QFrame#AtelierPanel { background: %2; border: 1px solid %3; border-radius: 8px; }"
        "QFrame#MetaDiv { background: %3; border: none; }"
        "QPushButton#AboutBtn { background: %4; color: %5; border: 1px solid %3; border-radius: 7px; padding: 0 12px; font-size: 12px; font-weight: 500; }"
        "QPushButton#AboutBtn:hover { background: %6; border-color: %7; }"
        "QPushButton#DiscordBtn { background: %4; color: %5; border: 1px solid %3; border-radius: 7px; padding: 0 12px; font-size: 12px; font-weight: 500; }"
        "QPushButton#DiscordBtn:hover { background: %6; border-color: %8; }"
        "QPushButton#CoffeeBtn { background: %4; color: %5; border: 1px solid %3; border-radius: 7px; padding: 0 12px; font-size: 12px; font-weight: 500; }"
        "QPushButton#CoffeeBtn:hover { background: %6; border-color: %9; }"
        "QPushButton#AtelierToolPill { background: %4; color: %11; border: 1px solid %3; border-radius: 5px; padding: 0 8px; font-size: 10px; font-weight: 500; }"
        "QPushButton#AtelierToolPill:hover { background: %6; color: %5; border-color: %7; }"
        "QPushButton#AtelierToolPill:checked { background: %5; color: %1; border-color: %5; font-weight: 600; }"
        "QPushButton#AtelierActionPill { background: transparent; color: %10; border: 1px solid %3; border-radius: 5px; padding: 0 7px; font-size: 10px; font-weight: 500; }"
        "QPushButton#AtelierActionPill:hover { background: %6; color: %5; border-color: %7; }")
        .arg(t.bg_base.name(),
             t.bg_surface.name(),
             t.border.name(),
             t.bg_elevated.name(),
             t.text_primary.name(),
             t.bg_hover.name(),
             t.border_strong.name(),
             discord_accent.name(),
             coffee_accent.name(),
             t.text_muted.name(),
             t.text_secondary.name()));

    if (auto* logo = static_cast<AxisLogoTrigger*>(m_logo_trigger)) {
        logo->set_ring_color(t.border_strong);
    }
    if (auto* canvas = static_cast<MangaAtelierCanvas*>(m_atelier_canvas)) {
        canvas->set_frame_border_color(t.border_strong);
    }
}

void about_dialog::handle_logo_click() {
    auto* logo = static_cast<AxisLogoTrigger*>(m_logo_trigger);

    if (m_atelier_open) {
        if (logo) logo->trigger_pulse(0.75);
        set_atelier_open(false, true);
        m_logo_click_count = 0;
        return;
    }

    if (m_logo_click_timer.isValid() && m_logo_click_timer.elapsed() > kClickResetMs) {
        m_logo_click_count = 0;
    }
    m_logo_click_timer.restart();
    ++m_logo_click_count;

    // Tactile crisp pulse feedback on clicks 3 & 4 so attentive users feel it awakening
    if (m_logo_click_count == 3 && logo) {
        logo->trigger_pulse(0.80);
    }
    else if (m_logo_click_count == 4 && logo) {
        logo->trigger_pulse(1.15);
    }
    else if (m_logo_click_count >= kSecretClickTarget) {
        m_logo_click_count = 0;
        if (logo) logo->trigger_pulse(1.30);
        set_atelier_open(true, true);
    }
}

void about_dialog::set_atelier_open(bool open, bool animate) {
    if (m_atelier_open == open) return;
    m_atelier_open = open;

    if (open && m_atelier_panel) {
        m_atelier_panel->setVisible(true);
    }

    const int target_h = open ? kExpandedHeight : kCompactHeight;
    if (!animate || !m_height_anim) {
        setFixedHeight(target_h);
        if (!open && m_atelier_panel) {
            m_atelier_panel->setVisible(false);
        }
        return;
    }

    m_height_anim->stop();
    m_height_anim->setStartValue(height());
    m_height_anim->setEndValue(target_h);
    m_height_anim->start();
}
