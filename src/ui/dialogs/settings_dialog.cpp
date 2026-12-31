#include "settings_dialog.h"
#include "model_setup_dialog.h"
#include "src/core/hardware/system_scanner.h"
#include "src/core/input/shortcut_mgr.h"
#include "src/core/pipeline/ai_backend.h"
#include "src/storage/config_mgr.h"
#include "src/ui/theme/icons.h"
#include "src/ui/theme/theme_manager.h"

#include <QDesktopServices>
#include <QEasingCurve>
#include <QEvent>
#include <QFocusEvent>
#include <QFontMetrics>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLinearGradient>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPropertyAnimation>
#include <QRadialGradient>
#include <QRandomGenerator>
#include <QResizeEvent>
#include <QScrollArea>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStyle>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace {

constexpr double kPi = 3.14159265358979323846;

bool circle_hits_rect(const QPointF& c, qreal r, const QRectF& rect) {
    const qreal nx = std::clamp(c.x(), rect.left(), rect.right());
    const qreal ny = std::clamp(c.y(), rect.top(), rect.bottom());
    const qreal dx = c.x() - nx;
    const qreal dy = c.y() - ny;
    return (dx * dx + dy * dy) < (r * r);
}

bool circle_hits_upper_ellipse(const QPointF& c, qreal r, const QPointF& ec, qreal rx, qreal ry) {
    if (c.y() > ec.y() + r) return false;
    const qreal erx = std::max(1.0, rx + r);
    const qreal ery = std::max(1.0, ry + r);
    const qreal ux = (c.x() - ec.x()) / erx;
    const qreal uy = (c.y() - ec.y()) / ery;
    return (ux * ux + uy * uy) < 1.0;
}

qreal point_to_seg_dist_sq(const QPointF& p, const QPointF& a, const QPointF& b) {
    const qreal abx = b.x() - a.x();
    const qreal aby = b.y() - a.y();
    const qreal len2 = abx * abx + aby * aby;
    if (len2 <= 1e-9) {
        const qreal dx = p.x() - a.x();
        const qreal dy = p.y() - a.y();
        return dx * dx + dy * dy;
    }
    const qreal t = std::clamp(((p.x() - a.x()) * abx + (p.y() - a.y()) * aby) / len2, 0.0, 1.0);
    const qreal px = a.x() + t * abx;
    const qreal py = a.y() + t * aby;
    const qreal dx = p.x() - px;
    const qreal dy = p.y() - py;
    return dx * dx + dy * dy;
}

bool circle_hits_triangle(const QPointF& c, qreal r, const QPointF& a, const QPointF& b, const QPointF& d) {
    auto cross2d = [](const QPointF& o, const QPointF& p1, const QPointF& p2) -> qreal {
        return (p1.x() - o.x()) * (p2.y() - o.y()) - (p1.y() - o.y()) * (p2.x() - o.x());
    };
    const qreal d1 = cross2d(c, a, b);
    const qreal d2 = cross2d(c, b, d);
    const qreal d3 = cross2d(c, d, a);
    const bool has_neg = (d1 < 0.0) || (d2 < 0.0) || (d3 < 0.0);
    const bool has_pos = (d1 > 0.0) || (d2 > 0.0) || (d3 > 0.0);
    if (!(has_neg && has_pos)) return true;

    const qreal r2 = r * r;
    if (point_to_seg_dist_sq(c, a, b) < r2) return true;
    if (point_to_seg_dist_sq(c, b, d) < r2) return true;
    if (point_to_seg_dist_sq(c, d, a) < r2) return true;
    return false;
}

QFrame* make_divider(QWidget* parent) {
    auto* sep = new QFrame(parent);
    sep->setObjectName("SetDiv");
    sep->setFixedHeight(1);
    return sep;
}

} // namespace

// ==========================================================
// ShortcutCaptureButton
// ==========================================================
ShortcutCaptureButton::ShortcutCaptureButton(const QString& action_id, const QString& initial_seq, QWidget* parent)
    : QPushButton(parent), m_action_id(action_id), m_sequence(initial_seq) {
    setObjectName("ShortcutCapBtn");
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    setFixedHeight(26);
    setMinimumWidth(84);
    setText(m_sequence.isEmpty() ? "Unbound" : m_sequence);
    connect(this, &QPushButton::clicked, this, [this]() {
        if (m_capturing) cancel_capture();
        else begin_capture();
    });
}

void ShortcutCaptureButton::set_sequence(const QString& seq) {
    m_sequence = seq;
    m_capturing = false;
    setText(m_sequence.isEmpty() ? "Unbound" : m_sequence);
    update_visual_state();
}

void ShortcutCaptureButton::begin_capture() {
    m_capturing = true;
    setText("Press keys...");
    setFocus(Qt::MouseFocusReason);
    update_visual_state();
}

void ShortcutCaptureButton::cancel_capture() {
    if (!m_capturing) return;
    m_capturing = false;
    setText(m_sequence.isEmpty() ? "Unbound" : m_sequence);
    update_visual_state();
}

void ShortcutCaptureButton::update_visual_state() {
    setProperty("capturing", m_capturing);
    style()->unpolish(this);
    style()->polish(this);
    update();
}

bool ShortcutCaptureButton::event(QEvent* e) {
    if (m_capturing) {
        if (e->type() == QEvent::ShortcutOverride) {
            e->accept();
            return true;
        }
        if (e->type() == QEvent::KeyPress) {
            keyPressEvent(static_cast<QKeyEvent*>(e));
            return true;
        }
    }
    return QPushButton::event(e);
}

void ShortcutCaptureButton::keyPressEvent(QKeyEvent* e) {
    if (!m_capturing) {
        QPushButton::keyPressEvent(e);
        return;
    }

    const int key = e->key();
    if (key == Qt::Key_Escape) {
        cancel_capture();
        e->accept();
        return;
    }

    if (key == Qt::Key_Control || key == Qt::Key_Shift || key == Qt::Key_Alt ||
        key == Qt::Key_Meta || key == Qt::Key_AltGr || key == Qt::Key_unknown) {
        e->accept();
        return;
    }

    const QString text = QKeySequence(e->keyCombination()).toString(QKeySequence::NativeText);
    if (!text.isEmpty()) {
        m_sequence = text;
        m_capturing = false;
        setText(m_sequence);
        update_visual_state();
        emit sequence_captured(m_action_id, m_sequence);
    }
    e->accept();
}

void ShortcutCaptureButton::focusOutEvent(QFocusEvent* e) {
    cancel_capture();
    QPushButton::focusOutEvent(e);
}

// ==========================================================
// MiniGameSwitcher (2-segment animated sliding pill)
// ==========================================================
MiniGameSwitcher::MiniGameSwitcher(QWidget* parent) : QWidget(parent) {
    setFixedSize(224, 30);
    setMouseTracking(true);
    setCursor(Qt::PointingHandCursor);

    m_anim = new QVariantAnimation(this);
    m_anim->setDuration(200);
    m_anim->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_anim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
        m_pill_pos = v.toReal();
        update();
    });
    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() { update(); });
}

void MiniGameSwitcher::set_index(int index, bool animate) {
    const int clamped = std::clamp(index, 0, 1);
    if (m_index == clamped && (!animate || m_anim->state() != QAbstractAnimation::Running)) {
        m_pill_pos = static_cast<qreal>(clamped);
        update();
        return;
    }
    m_index = clamped;
    const qreal target = static_cast<qreal>(clamped);
    if (animate) {
        m_anim->stop();
        m_anim->setStartValue(m_pill_pos);
        m_anim->setEndValue(target);
        m_anim->start();
    }
    else {
        m_anim->stop();
        m_pill_pos = target;
        update();
    }
}

QRectF MiniGameSwitcher::segment_rect(int idx) const {
    const qreal pad = 3.0;
    const qreal w = (width() - pad * 2.0) / 2.0;
    return QRectF(pad + idx * w, pad, w, height() - pad * 2.0);
}

int MiniGameSwitcher::segment_at(const QPoint& pos) const {
    for (int i = 0; i < 2; ++i) {
        if (segment_rect(i).contains(pos)) return i;
    }
    return -1;
}

void MiniGameSwitcher::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) return;
    const int idx = segment_at(event->pos());
    if (idx >= 0 && idx != m_index) {
        set_index(idx, true);
        emit index_changed(idx);
    }
}

void MiniGameSwitcher::mouseMoveEvent(QMouseEvent* event) {
    const int idx = segment_at(event->pos());
    if (idx != m_hover) {
        m_hover = idx;
        update();
    }
}

void MiniGameSwitcher::leaveEvent(QEvent*) {
    m_hover = -1;
    update();
}

void MiniGameSwitcher::paintEvent(QPaintEvent*) {
    const StudioTheme& t = theme_manager::instance().current();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    const QRectF outer(0.5, 0.5, width() - 1.0, height() - 1.0);
    p.setBrush(t.bg_base);
    p.setPen(QPen(t.border, 1.0));
    p.drawRoundedRect(outer, 8.0, 8.0);

    if (m_hover >= 0 && m_hover != m_index) {
        p.setPen(Qt::NoPen);
        p.setBrush(t.bg_hover);
        p.drawRoundedRect(segment_rect(m_hover), 6.0, 6.0);
    }

    const qreal pad = 3.0;
    const qreal seg_w = (width() - pad * 2.0) / 2.0;
    const QRectF pill(pad + std::clamp(m_pill_pos, 0.0, 1.0) * seg_w, pad, seg_w, height() - pad * 2.0);

    QColor tint = t.accent_redraw;
    tint.setAlpha(t.is_light ? 20 : 26);
    QColor hairline = t.accent_redraw;
    hairline.setAlpha(t.is_light ? 140 : 125);

    p.setBrush(t.bg_elevated);
    p.setPen(Qt::NoPen);
    p.drawRoundedRect(pill, 6.0, 6.0);

    p.setBrush(tint);
    p.setPen(QPen(hairline, 1.0));
    p.drawRoundedRect(pill.adjusted(0.5, 0.5, -0.5, -0.5), 6.0, 6.0);

    const char* labels[2] = { "Snowfall", "Ramadan" };
    QFont f = font();
    f.setPixelSize(11);

    for (int i = 0; i < 2; ++i) {
        const bool active = (i == m_index);
        const QColor ic_col = active ? t.accent_redraw : (i == m_hover ? t.text_primary : t.text_secondary);
        const QColor tx_col = active ? t.text_primary : (i == m_hover ? t.text_primary : t.text_secondary);
        f.setWeight(active ? QFont::DemiBold : QFont::Medium);
        p.setFont(f);

        const QRectF r = segment_rect(i);
        const QFontMetrics fm(f);
        const int tw = fm.horizontalAdvance(labels[i]);
        const qreal total_w = 12.0 + 6.0 + tw;
        const qreal sx = r.center().x() - total_w * 0.5;
        const QPointF ic_center(sx + 6.0, r.center().y());

        // Minimal bespoke snowflake / crescent glyph
        p.save();
        if (i == 0) {
            p.setPen(QPen(ic_col, 1.2, Qt::SolidLine, Qt::RoundCap));
            for (int a = 0; a < 3; ++a) {
                const double rad = a * (kPi / 3.0);
                const QPointF d(std::cos(rad) * 4.5, std::sin(rad) * 4.5);
                p.drawLine(ic_center - d, ic_center + d);
            }
        }
        else {
            QPainterPath moon;
            moon.addEllipse(ic_center, 4.8, 4.8);
            QPainterPath cut;
            cut.addEllipse(ic_center + QPointF(2.1, -1.3), 4.2, 4.2);
            p.setPen(Qt::NoPen);
            p.setBrush(ic_col);
            p.drawPath(moon.subtracted(cut));
        }
        p.restore();

        p.setPen(tx_col);
        p.drawText(QRectF(sx + 17.0, r.top(), tw + 4.0, r.height()), Qt::AlignVCenter | Qt::AlignLeft, labels[i]);
    }
}

// ==========================================================
// SnowfallGameWidget (Interactive Snowball Rolling & Snowman Stacking)
// ==========================================================
SnowfallGameWidget::SnowfallGameWidget(QWidget* parent) : QWidget(parent) {
    setMinimumHeight(252);
    setFixedHeight(252);
    setMouseTracking(true);
    setCursor(Qt::ArrowCursor);

    m_floor_snow.fill(24.0, kFloorBins);
    seed_scene();

    m_timer.setInterval(30);
    connect(&m_timer, &QTimer::timeout, this, &SnowfallGameWidget::step);
}

SnowfallGameWidget::Flake SnowfallGameWidget::make_flake(bool random_y) const {
    auto* rng = QRandomGenerator::global();
    const qreal w = std::max(120.0, m_scene_w);
    const qreal h = static_cast<qreal>(std::max(252, height()));

    Flake f;
    const int r_layer = rng->bounded(100);
    f.layer = (r_layer < 36) ? 0 : (r_layer < 78 ? 1 : 2);
    f.x = rng->generateDouble() * w;
    f.y = random_y ? (rng->generateDouble() * (h - 36.0)) : (-6.0 - rng->generateDouble() * 24.0);
    f.phase = rng->generateDouble() * kPi * 2.0;
    f.spin = rng->generateDouble() * kPi * 2.0;
    f.spin_speed = (rng->generateDouble() - 0.5) * 0.04;

    if (f.layer == 0) {
        f.radius = 1.1 + rng->generateDouble() * 0.9;
        f.vy = 0.42 + rng->generateDouble() * 0.28;
        f.sway = 0.24 + rng->generateDouble() * 0.24;
    }
    else if (f.layer == 1) {
        f.radius = 1.9 + rng->generateDouble() * 1.2;
        f.vy = 0.72 + rng->generateDouble() * 0.40;
        f.sway = 0.42 + rng->generateDouble() * 0.34;
    }
    else {
        f.radius = 3.0 + rng->generateDouble() * 1.7;
        f.vy = 1.02 + rng->generateDouble() * 0.48;
        f.sway = 0.58 + rng->generateDouble() * 0.42;
    }
    return f;
}

qreal SnowfallGameWidget::floor_snow_height_at(qreal x) const {
    if (m_floor_snow.size() != kFloorBins) return 22.0;
    const qreal w = std::max(1.0, static_cast<qreal>(width() > 1 ? width() : static_cast<int>(m_scene_w)));
    const qreal fidx = std::clamp(x / w, 0.0, 1.0) * static_cast<qreal>(kFloorBins - 1);
    const int i0 = std::clamp(static_cast<int>(std::floor(fidx)), 0, kFloorBins - 1);
    const int i1 = std::min(kFloorBins - 1, i0 + 1);
    const qreal frac = fidx - static_cast<qreal>(i0);
    return m_floor_snow[i0] * (1.0 - frac) + m_floor_snow[i1] * frac;
}

qreal SnowfallGameWidget::floor_surface_y(qreal x) const {
    const qreal h = static_cast<qreal>(std::max(252, height()));
    return h - floor_snow_height_at(x);
}

void SnowfallGameWidget::add_floor_snow(qreal x, qreal amount, qreal spread_px) {
    if (m_floor_snow.size() != kFloorBins || amount <= 0.0) return;
    const qreal w = std::max(1.0, static_cast<qreal>(width() > 1 ? width() : static_cast<int>(m_scene_w)));
    const qreal bin_w = w / static_cast<qreal>(kFloorBins - 1);
    const int radius_bins = std::max(1, static_cast<int>(std::ceil(spread_px / std::max(1.0, bin_w))));
    const int center = std::clamp(static_cast<int>(std::round((x / w) * (kFloorBins - 1))), 0, kFloorBins - 1);

    for (int i = std::max(0, center - radius_bins); i <= std::min(kFloorBins - 1, center + radius_bins); ++i) {
        const qreal bx = static_cast<qreal>(i) * bin_w;
        const qreal d = std::abs(bx - x);
        if (d > spread_px) continue;
        const qreal k = 0.5 * (1.0 + std::cos((d / std::max(1.0, spread_px)) * kPi));
        m_floor_snow[i] = std::min(58.0, m_floor_snow[i] + amount * k);
    }
}

qreal SnowfallGameWidget::scoop_floor_snow(qreal x, qreal amount, qreal spread_px) {
    if (m_floor_snow.size() != kFloorBins || amount <= 0.0) return 0.0;
    const qreal w = std::max(1.0, static_cast<qreal>(width() > 1 ? width() : static_cast<int>(m_scene_w)));
    const qreal bin_w = w / static_cast<qreal>(kFloorBins - 1);
    const int radius_bins = std::max(1, static_cast<int>(std::ceil(spread_px / std::max(1.0, bin_w))));
    const int center = std::clamp(static_cast<int>(std::round((x / w) * (kFloorBins - 1))), 0, kFloorBins - 1);

    qreal removed_total = 0.0;
    constexpr qreal kMinSnowDepth = 6.0;
    for (int i = std::max(0, center - radius_bins); i <= std::min(kFloorBins - 1, center + radius_bins); ++i) {
        const qreal bx = static_cast<qreal>(i) * bin_w;
        const qreal d = std::abs(bx - x);
        if (d > spread_px) continue;
        const qreal k = 0.5 * (1.0 + std::cos((d / std::max(1.0, spread_px)) * kPi));
        const qreal prev = m_floor_snow[i];
        const qreal next = std::max(kMinSnowDepth, prev - amount * k);
        m_floor_snow[i] = next;
        removed_total += (prev - next);
    }
    return removed_total;
}

int SnowfallGameWidget::find_ball_index(int id) const {
    for (int i = 0; i < m_balls.size(); ++i) {
        if (m_balls[i].id == id) return i;
    }
    return -1;
}

int SnowfallGameWidget::child_of(int parent_id) const {
    for (const Snowball& b : m_balls) {
        if (b.parent_id == parent_id) return b.id;
    }
    return -1;
}

int SnowfallGameWidget::stack_root_of(int ball_id) const {
    int cur = ball_id;
    for (int guard = 0; guard < 16; ++guard) {
        const int idx = find_ball_index(cur);
        if (idx < 0 || m_balls[idx].parent_id == -1) return cur;
        cur = m_balls[idx].parent_id;
    }
    return cur;
}

QVector<int> SnowfallGameWidget::stack_chain_from_root(int root_id) const {
    QVector<int> chain;
    int cur = root_id;
    for (int guard = 0; guard < 16; ++guard) {
        if (find_ball_index(cur) < 0) break;
        chain.push_back(cur);
        const int nxt = child_of(cur);
        if (nxt < 0) break;
        cur = nxt;
    }
    return chain;
}

void SnowfallGameWidget::detach_above(int ball_id) {
    auto* rng = QRandomGenerator::global();
    int cur = child_of(ball_id);
    int guard = 0;
    while (cur != -1 && guard++ < 16) {
        const int next_child = child_of(cur);
        const int idx = find_ball_index(cur);
        if (idx >= 0) {
            m_balls[idx].parent_id = -1;
            m_balls[idx].grounded = false;
            m_balls[idx].collapsing = false;
            m_balls[idx].collapse_timer = 0.0;
            m_balls[idx].wobble_amp = 0.0;
            m_balls[idx].vx = (rng->generateDouble() - 0.5) * 1.4;
            m_balls[idx].vy = -0.5;
        }
        cur = next_child;
    }
}

void SnowfallGameWidget::check_stack_stability(int root_id) {
    const QVector<int> chain = stack_chain_from_root(root_id);
    if (chain.size() < 2) return;

    bool unstable = (chain.size() >= 4);

    if (!unstable) {
        const int root_idx = find_ball_index(chain.first());
        const int top_idx = find_ball_index(chain.last());
        if (root_idx >= 0 && top_idx >= 0) {
            if (std::abs(m_balls[top_idx].x - m_balls[root_idx].x) > m_balls[root_idx].radius * 0.95) {
                unstable = true;
            }
        }
    }

    if (!unstable) {
        for (int i = 1; i < chain.size(); ++i) {
            const int lo_idx = find_ball_index(chain[i - 1]);
            const int hi_idx = find_ball_index(chain[i]);
            if (lo_idx < 0 || hi_idx < 0) continue;
            const Snowball& lo = m_balls[lo_idx];
            const Snowball& hi = m_balls[hi_idx];
            if (hi.radius > lo.radius * 1.25) {
                unstable = true;
                break;
            }
            if (std::abs(hi.stack_offset_x) > (lo.radius + hi.radius) * 0.40) {
                unstable = true;
                break;
            }
        }
    }

    if (unstable) {
        for (int id : chain) {
            const int idx = find_ball_index(id);
            if (idx >= 0 && !m_balls[idx].collapsing) {
                m_balls[idx].collapsing = true;
                m_balls[idx].collapse_timer = 0.72;
                m_balls[idx].wobble_phase = 0.0;
                m_balls[idx].wobble_amp = 1.6;
            }
        }
    }
}

void SnowfallGameWidget::spawn_snow_burst(qreal x, qreal y, int count, qreal speed, qreal min_r, qreal max_r, bool adds_to_floor) {
    auto* rng = QRandomGenerator::global();
    for (int i = 0; i < count; ++i) {
        const qreal ang = rng->generateDouble() * kPi * 2.0;
        const qreal spd = speed * (0.25 + rng->generateDouble() * 0.85);
        SnowParticle sp;
        sp.x = x + (rng->generateDouble() - 0.5) * 6.0;
        sp.y = y + (rng->generateDouble() - 0.5) * 6.0;
        sp.vx = std::cos(ang) * spd;
        sp.vy = std::sin(ang) * spd - speed * 0.35;
        sp.radius = min_r + rng->generateDouble() * std::max(0.2, max_r - min_r);
        sp.max_life = 0.85 + rng->generateDouble() * 0.75;
        sp.life = sp.max_life;
        sp.adds_to_floor = adds_to_floor;
        m_particles.push_back(sp);
    }
}

void SnowfallGameWidget::collapse_stack(int root_id) {
    const QVector<int> chain = stack_chain_from_root(root_id);
    for (int id : chain) {
        const int idx = find_ball_index(id);
        if (idx < 0) continue;
        const Snowball b = m_balls[idx];
        const int burst_n = std::clamp(static_cast<int>(b.radius * 0.95), 14, 24);
        spawn_snow_burst(b.x, b.y, burst_n, 3.6, 1.8, 4.6, true);
        m_poofs.push_back({ b.x, b.y, b.radius * 0.5, b.radius * 2.3, 1.0 });
        if (m_held_id == b.id) m_held_id = -1;
    }
    for (int id : chain) {
        const int idx = find_ball_index(id);
        if (idx >= 0) m_balls.removeAt(idx);
    }
}

void SnowfallGameWidget::crumble_ball(const Snowball& b) {
    spawn_snow_burst(b.x, b.y, 16, 2.2, 1.3, 3.0, true);
    m_poofs.push_back({ b.x, b.y, 4.0, 22.0, 1.0 });
    const int idx = find_ball_index(b.id);
    if (idx >= 0) m_balls.removeAt(idx);
    if (m_held_id == b.id) m_held_id = -1;
    setCursor(Qt::ArrowCursor);
}

int SnowfallGameWidget::count_snowmen() const {
    int count = 0;
    for (const Snowball& b : m_balls) {
        if (b.parent_id == -1 && b.grounded) {
            if (stack_chain_from_root(b.id).size() >= 2) {
                ++count;
            }
        }
    }
    return count;
}

void SnowfallGameWidget::update_hover_cursor(const QPointF& pos) {
    if (m_held_id != -1) {
        setCursor(Qt::ClosedHandCursor);
        return;
    }
    for (int i = static_cast<int>(m_balls.size()) - 1; i >= 0; --i) {
        const Snowball& b = m_balls[i];
        if (b.collapsing) continue;
        if (std::hypot(pos.x() - b.x, pos.y() - b.y) <= b.radius + 7.0) {
            setCursor(Qt::OpenHandCursor);
            return;
        }
    }
    if (pos.y() >= floor_surface_y(pos.x()) - 18.0 && floor_snow_height_at(pos.x()) > 6.0) {
        setCursor(Qt::PointingHandCursor);
    }
    else {
        setCursor(Qt::ArrowCursor);
    }
}

void SnowfallGameWidget::seed_scene() {
    m_flakes.clear();
    m_balls.clear();
    m_particles.clear();
    m_poofs.clear();
    m_next_ball_id = 1;
    m_held_id = -1;
    m_gust_force = 0.0;
    m_shed_accum = 0.0;
    m_roll_spray_accum = 0.0;
    m_held_vel = QPointF(0.0, 0.0);

    m_floor_snow.resize(kFloorBins);
    for (int i = 0; i < kFloorBins; ++i) {
        const qreal u = static_cast<qreal>(i) / static_cast<qreal>(kFloorBins - 1);
        m_floor_snow[i] = 24.0 + 4.8 * std::sin(u * kPi * 2.2 + 0.4) + 2.4 * std::cos(u * kPi * 4.1);
    }

    m_flakes.reserve(68);
    for (int i = 0; i < 68; ++i) {
        m_flakes.push_back(make_flake(true));
    }

    const qreal w = std::max(160.0, m_scene_w);

    // Pre-built charming 2-ball snowman on the right side
    const qreal sm_x = w * 0.77;
    Snowball base;
    base.id = m_next_ball_id++;
    base.radius = 22.0;
    base.x = sm_x;
    base.y = floor_surface_y(sm_x) - base.radius * 0.78;
    base.grounded = true;
    base.parent_id = -1;
    base.scarf_phase = 0.6;
    m_balls.push_back(base);

    Snowball head;
    head.id = m_next_ball_id++;
    head.radius = 15.0;
    head.x = sm_x;
    head.y = base.y - (base.radius + head.radius) * 0.84;
    head.grounded = true;
    head.parent_id = base.id;
    head.stack_offset_x = 0.0;
    head.scarf_phase = 0.6;
    m_balls.push_back(head);

    // One resting small snowball nearby so players immediately see what they can roll & stack
    const qreal sb_x = w * 0.56;
    Snowball loose;
    loose.id = m_next_ball_id++;
    loose.radius = 11.5;
    loose.x = sb_x;
    loose.y = floor_surface_y(sb_x) - loose.radius * 0.78;
    loose.grounded = true;
    loose.parent_id = -1;
    loose.scarf_phase = 2.1;
    m_balls.push_back(loose);
}

void SnowfallGameWidget::trigger_gust() {
    m_gust_force = 3.8;
    auto* rng = QRandomGenerator::global();
    const qreal w = std::max(120.0, static_cast<qreal>(width()));
    for (Flake& f : m_flakes) {
        f.vx += (1.3 + rng->generateDouble() * 1.7) * (0.5 + f.layer * 0.35);
        f.vy -= 0.35 * rng->generateDouble();
    }
    for (int i = 0; i < 14; ++i) {
        const qreal sx = rng->generateDouble() * w;
        const qreal sy = floor_surface_y(sx);
        SnowParticle sp;
        sp.x = sx;
        sp.y = sy - 1.0;
        sp.vx = 2.0 + rng->generateDouble() * 2.4;
        sp.vy = -(0.6 + rng->generateDouble() * 1.2);
        sp.radius = 1.2 + rng->generateDouble() * 1.4;
        sp.max_life = 0.75 + rng->generateDouble() * 0.45;
        sp.life = sp.max_life;
        sp.adds_to_floor = false;
        m_particles.push_back(sp);
    }
    update();
}

void SnowfallGameWidget::reset_scene() {
    seed_scene();
    setCursor(Qt::ArrowCursor);
    update();
}

void SnowfallGameWidget::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) return;
    const QPointF pos = event->position();
    m_cursor = pos;
    m_cursor_in = true;
    m_shed_accum = 0.0;
    m_roll_spray_accum = 0.0;
    m_held_vel = QPointF(0.0, 0.0);

    // 1. Check existing non-collapsing snowballs (topmost / nearest first)
    int hit_idx = -1;
    qreal best_d = 1e9;
    for (int i = static_cast<int>(m_balls.size()) - 1; i >= 0; --i) {
        const Snowball& b = m_balls[i];
        if (b.collapsing) continue;
        const qreal d = std::hypot(pos.x() - b.x, pos.y() - b.y);
        if (d <= b.radius + 8.0 && d < best_d) {
            best_d = d;
            hit_idx = i;
        }
    }

    if (hit_idx >= 0) {
        const int picked_id = m_balls[hit_idx].id;
        detach_above(picked_id);
        const int idx = find_ball_index(picked_id);
        if (idx >= 0) {
            Snowball& b = m_balls[idx];
            b.parent_id = -1;
            b.grounded = false;
            b.collapsing = false;
            b.collapse_timer = 0.0;
            b.wobble_amp = 0.0;
            b.vx = 0.0;
            b.vy = 0.0;
            m_held_id = b.id;
            m_grab_offset = (QPointF(b.x, b.y) - pos) * 0.25;
            setCursor(Qt::ClosedHandCursor);
            update();
        }
        return;
    }

    // 2. Scoop a brand-new snowball from the floor snow layer
    const qreal surf_y = floor_surface_y(pos.x());
    if (pos.y() >= surf_y - 18.0 && floor_snow_height_at(pos.x()) > 6.0) {
        auto* rng = QRandomGenerator::global();
        scoop_floor_snow(pos.x(), 2.8, 18.0);

        Snowball nb;
        nb.id = m_next_ball_id++;
        nb.radius = kScoopRadius;
        nb.x = std::clamp(pos.x(), nb.radius + 4.0, std::max(nb.radius + 4.0, width() - nb.radius - 4.0));
        nb.y = std::min(pos.y(), surf_y - nb.radius * 0.65);
        nb.grounded = false;
        nb.parent_id = -1;
        nb.scarf_phase = rng->generateDouble() * kPi * 2.0;
        m_balls.push_back(nb);

        m_held_id = nb.id;
        m_grab_offset = QPointF(0.0, 0.0);
        spawn_snow_burst(nb.x, surf_y, 7, 1.9, 1.2, 2.4, false);
        setCursor(Qt::ClosedHandCursor);
        update();
        return;
    }

    // 3. Gentle swirl if clicking in the sky
    for (Flake& f : m_flakes) {
        const qreal dx = f.x - pos.x();
        const qreal dy = f.y - pos.y();
        const qreal d = std::hypot(dx, dy);
        if (d > 1.0 && d < 100.0) {
            const qreal k = (1.0 - d / 100.0) * 2.1;
            f.vx += (dx / d) * k + 0.6 * (-dy / d);
            f.vy += (dy / d) * k - 0.8;
        }
    }
    update();
}

void SnowfallGameWidget::mouseMoveEvent(QMouseEvent* event) {
    m_cursor = event->position();
    m_cursor_in = true;
    update_hover_cursor(m_cursor);
}

void SnowfallGameWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) return;
    if (m_held_id != -1) {
        const int idx = find_ball_index(m_held_id);
        if (idx >= 0) {
            Snowball& b = m_balls[idx];
            b.vx = std::clamp(m_held_vel.x() * 0.28, -4.0, 4.0);
            b.vy = std::clamp(m_held_vel.y() * 0.28, -3.2, 4.2);
            b.grounded = false;
            b.parent_id = -1;
        }
        m_held_id = -1;
        update_hover_cursor(event->position());
        update();
    }
}

void SnowfallGameWidget::leaveEvent(QEvent*) {
    if (m_held_id == -1) {
        m_cursor_in = false;
        setCursor(Qt::ArrowCursor);
    }
}

void SnowfallGameWidget::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    const qreal new_w = static_cast<qreal>(std::max(1, event->size().width()));
    if (m_scene_w > 0.0 && std::abs(new_w - m_scene_w) > 0.5) {
        const qreal sx = new_w / m_scene_w;
        for (Flake& f : m_flakes) f.x *= sx;
        for (Snowball& b : m_balls) b.x *= sx;
        for (SnowParticle& sp : m_particles) sp.x *= sx;
        for (PoofRing& pf : m_poofs) pf.x *= sx;
        m_scene_w = new_w;

        // Re-seat grounded stacks cleanly after horizontal scaling
        for (Snowball& b : m_balls) {
            if (b.grounded && b.parent_id == -1) {
                b.x = std::clamp(b.x, b.radius + 6.0, std::max(b.radius + 6.0, new_w - b.radius - 6.0));
                b.y = floor_surface_y(b.x) - b.radius * 0.78;
                const QVector<int> chain = stack_chain_from_root(b.id);
                for (int i = 1; i < chain.size(); ++i) {
                    const int lo_i = find_ball_index(chain[i - 1]);
                    const int hi_i = find_ball_index(chain[i]);
                    if (lo_i < 0 || hi_i < 0) continue;
                    const Snowball& lo = m_balls[lo_i];
                    Snowball& hi = m_balls[hi_i];
                    const qreal seat = (lo.radius + hi.radius) * 0.84;
                    const qreal off = std::clamp(hi.stack_offset_x, -seat * 0.82, seat * 0.82);
                    hi.x = lo.x + off;
                    hi.y = lo.y - std::sqrt(std::max(1.0, seat * seat - off * off));
                }
            }
        }
    }
}

void SnowfallGameWidget::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (!m_timer.isActive()) m_timer.start();
}

void SnowfallGameWidget::hideEvent(QHideEvent* event) {
    QWidget::hideEvent(event);
    m_timer.stop();
}

void SnowfallGameWidget::step() {
    auto* rng = QRandomGenerator::global();
    const qreal w = static_cast<qreal>(std::max(120, width()));
    const qreal h = static_cast<qreal>(std::max(160, height()));
    constexpr qreal dt = 0.03;
    m_time += dt;
    m_gust_force *= 0.945;

    // 1. Update held snowball: rolling on floor snow grows it; moving through open air sheds snow & shrinks it
    if (m_held_id != -1) {
        const int idx = find_ball_index(m_held_id);
        if (idx >= 0) {
            Snowball& b = m_balls[idx];
            const qreal tx = std::clamp(m_cursor.x() + m_grab_offset.x(), b.radius + 4.0, std::max(b.radius + 4.0, w - b.radius - 4.0));
            const qreal surf_y = floor_surface_y(tx);
            const qreal max_y = std::min(h - std::max(8.0, b.radius * 0.5), surf_y - b.radius * 0.65);
            const qreal ty = std::clamp(m_cursor.y() + m_grab_offset.y(), b.radius + 4.0, std::max(b.radius + 4.0, max_y));

            const qreal dx = tx - b.x;
            const qreal dy = ty - b.y;
            const qreal dist = std::hypot(dx, dy);

            b.x = tx;
            b.y = ty;
            m_held_vel = m_held_vel * 0.45 + QPointF(dx, dy) * 0.55;

            const qreal snow_depth = floor_snow_height_at(b.x);
            const bool touching_floor_snow = ((b.y + b.radius) >= (surf_y - 5.0));

            if (touching_floor_snow) {
                if (dist > 0.35) {
                    b.roll_angle += dx / std::max(6.0, b.radius);
                    scoop_floor_snow(b.x, dist * 0.048, b.radius * 1.15);
                    if (b.radius < kMaxBallRadius) {
                        const qreal growth = dist * 0.044 * std::clamp(snow_depth / 15.0, 0.35, 1.35);
                        b.radius = std::min(kMaxBallRadius, b.radius + growth);
                    }
                    m_roll_spray_accum += dist;
                    while (m_roll_spray_accum >= 9.0) {
                        m_roll_spray_accum -= 9.0;
                        const qreal dir = (dx >= 0.0) ? -1.0 : 1.0;
                        SnowParticle sp;
                        sp.x = b.x + dir * b.radius * 0.5 + (rng->generateDouble() - 0.5) * 4.0;
                        sp.y = surf_y - 1.0;
                        sp.vx = dir * (0.6 + rng->generateDouble() * 1.2);
                        sp.vy = -(0.8 + rng->generateDouble() * 1.3);
                        sp.radius = 1.2 + rng->generateDouble() * 1.3;
                        sp.max_life = 0.55 + rng->generateDouble() * 0.35;
                        sp.life = sp.max_life;
                        sp.adds_to_floor = true;
                        m_particles.push_back(sp);
                    }
                }
            }
            else if (dist > 0.35) {
                // Moving through open air sheds snow particles and shrinks the snowball
                const qreal speed_factor = 1.0 + std::clamp(dist / 22.0, 0.0, 1.8);
                b.radius -= dist * 0.0145 * speed_factor;
                m_shed_accum += dist * speed_factor;

                const qreal inv_d = 1.0 / dist;
                while (m_shed_accum >= 5.0) {
                    m_shed_accum -= 5.0;
                    SnowParticle sp;
                    sp.x = b.x - dx * inv_d * b.radius * 0.55 + (rng->generateDouble() - 0.5) * b.radius * 0.7;
                    sp.y = b.y - dy * inv_d * b.radius * 0.55 + (rng->generateDouble() - 0.5) * b.radius * 0.7;
                    sp.vx = -dx * 0.14 + (rng->generateDouble() - 0.5) * 1.0;
                    sp.vy = -dy * 0.08 + 0.35 + rng->generateDouble() * 0.6;
                    sp.radius = 1.3 + rng->generateDouble() * 1.5;
                    sp.max_life = 0.75 + rng->generateDouble() * 0.55;
                    sp.life = sp.max_life;
                    sp.adds_to_floor = true;
                    m_particles.push_back(sp);
                }

                if (b.radius < kMinBallRadius) {
                    const Snowball doomed = b;
                    crumble_ball(doomed);
                }
            }
        }
        else {
            m_held_id = -1;
        }
    }

    // 2. Update free-falling / settling / stacking snowballs
    for (int i = 0; i < m_balls.size(); ++i) {
        Snowball& b = m_balls[i];
        if (b.id == m_held_id || b.collapsing) continue;

        if (!b.grounded) {
            b.vy += 0.38;
            b.vx *= 0.965;
            b.x += b.vx;
            b.y += b.vy;
            b.roll_angle += b.vx / std::max(6.0, b.radius);

            if (b.x < b.radius + 6.0) {
                b.x = b.radius + 6.0;
                b.vx = std::abs(b.vx) * 0.3;
            }
            else if (b.x > w - b.radius - 6.0) {
                b.x = w - b.radius - 6.0;
                b.vx = -std::abs(b.vx) * 0.3;
            }

            // Check snapping/stacking on top of another resting snowball
            bool stacked = false;
            if (b.vy >= -0.4) {
                int best_target = -1;
                qreal best_dist = 1e9;
                for (int j = 0; j < m_balls.size(); ++j) {
                    if (j == i) continue;
                    const Snowball& t = m_balls[j];
                    if (!t.grounded || t.collapsing || t.id == m_held_id) continue;
                    if (child_of(t.id) != -1) continue;
                    if (b.y > t.y + t.radius * 0.25) continue;

                    const qreal dx = b.x - t.x;
                    const qreal sum_r = t.radius + b.radius;
                    if (std::abs(dx) < sum_r * 0.72) {
                        const qreal seat_dist = sum_r * 0.84;
                        const qreal clamped_dx = std::clamp(dx, -seat_dist * 0.82, seat_dist * 0.82);
                        const qreal seat_y = t.y - std::sqrt(std::max(1.0, seat_dist * seat_dist - clamped_dx * clamped_dx));
                        if (b.y >= seat_y - 5.0 && b.y <= t.y + t.radius * 0.25) {
                            const qreal d = std::abs(dx);
                            if (d < best_dist) {
                                best_dist = d;
                                best_target = j;
                            }
                        }
                    }
                }

                if (best_target >= 0) {
                    const Snowball& t = m_balls[best_target];
                    const qreal dx = b.x - t.x;
                    const qreal sum_r = t.radius + b.radius;
                    const qreal raw_off_ratio = std::abs(dx) / std::max(1.0, sum_r);
                    const qreal seat_dist = sum_r * 0.84;
                    const qreal off_x = (raw_off_ratio > 0.46)
                        ? std::clamp(dx * 0.88, -seat_dist * 0.82, seat_dist * 0.82)
                        : std::clamp(dx * 0.28, -seat_dist * 0.50, seat_dist * 0.50);

                    b.parent_id = t.id;
                    b.stack_offset_x = off_x;
                    b.x = t.x + off_x;
                    b.y = t.y - std::sqrt(std::max(1.0, seat_dist * seat_dist - off_x * off_x));
                    b.vx = 0.0;
                    b.vy = 0.0;
                    b.grounded = true;
                    stacked = true;

                    spawn_snow_burst((b.x + t.x) * 0.5, (b.y + t.y) * 0.5, 6, 1.5, 1.2, 2.2, false);
                    check_stack_stability(stack_root_of(b.id));
                }
            }

            if (!stacked) {
                // Soft landing on floor snowdrift
                const qreal surf_y = floor_surface_y(b.x);
                const qreal rest_y = surf_y - b.radius * 0.78;
                if (b.y >= rest_y) {
                    b.y = rest_y;
                    if (b.vy > 1.9) {
                        b.vy = -b.vy * 0.22;
                        b.vx *= 0.62;
                        spawn_snow_burst(b.x, surf_y, 5, 1.6, 1.2, 2.3, false);
                    }
                    else {
                        b.vy = 0.0;
                        b.vx *= 0.72;
                        if (std::abs(b.vx) < 0.14) {
                            b.vx = 0.0;
                            b.grounded = true;
                            b.parent_id = -1;
                        }
                    }
                }
            }
        }
    }

    // 3. Keep grounded root snowballs gently settled into changing snowdrift & sync stacked children
    for (Snowball& b : m_balls) {
        if (b.grounded && b.parent_id == -1 && b.id != m_held_id) {
            const qreal target_y = floor_surface_y(b.x) - b.radius * 0.78;
            b.y += (target_y - b.y) * 0.16;
            const QVector<int> chain = stack_chain_from_root(b.id);
            for (int c = 1; c < chain.size(); ++c) {
                const int lo_i = find_ball_index(chain[c - 1]);
                const int hi_i = find_ball_index(chain[c]);
                if (lo_i < 0 || hi_i < 0) continue;
                const Snowball& lo = m_balls[lo_i];
                Snowball& hi = m_balls[hi_i];
                const qreal seat = (lo.radius + hi.radius) * 0.84;
                const qreal off = std::clamp(hi.stack_offset_x, -seat * 0.82, seat * 0.82);
                hi.x = lo.x + off;
                hi.y = lo.y - std::sqrt(std::max(1.0, seat * seat - off * off));
            }
        }
    }

    // 4. Advance wobbling collapsing stacks and trigger dramatic snow bursts when timer finishes
    QVector<int> roots_to_collapse;
    for (Snowball& b : m_balls) {
        if (!b.collapsing) continue;
        b.collapse_timer -= dt;
        b.wobble_phase += 0.95;
        b.wobble_amp = std::min(5.2, b.wobble_amp + 0.14);
        if (rng->bounded(100) < 26) {
            spawn_snow_burst(b.x, b.y, 1, 1.3, 1.2, 2.2, true);
        }
        if (b.collapse_timer <= 0.0 && b.parent_id == -1) {
            roots_to_collapse.push_back(b.id);
        }
    }
    for (int root_id : roots_to_collapse) {
        collapse_stack(root_id);
    }

    // 5. Update drifting atmospheric snowflakes & gather them on the floor snowdrift
    const int held_idx = (m_held_id != -1) ? find_ball_index(m_held_id) : -1;
    for (Flake& f : m_flakes) {
        const qreal base_sway = std::sin(m_time * (1.2 + f.layer * 0.32) + f.phase) * f.sway;
        f.vx = f.vx * 0.92 + (base_sway + m_gust_force * (0.35 + f.layer * 0.25)) * 0.08;
        const qreal target_vy = (f.layer == 0 ? 0.50 : (f.layer == 1 ? 0.84 : 1.22));
        f.vy = f.vy * 0.94 + target_vy * 0.06;

        f.x += f.vx;
        f.y += f.vy;
        f.spin += f.spin_speed;

        if (f.x < -12.0) f.x += w + 24.0;
        else if (f.x > w + 12.0) f.x -= w + 24.0;

        // If a slow/still held snowball catches a drifting snowflake directly, add tiny mass
        if (held_idx >= 0 && std::hypot(m_held_vel.x(), m_held_vel.y()) < 1.2) {
            Snowball& hb = m_balls[held_idx];
            if (std::hypot(f.x - hb.x, f.y - hb.y) < hb.radius + f.radius) {
                hb.radius = std::min(kMaxBallRadius, hb.radius + 0.16);
                f = make_flake(false);
                continue;
            }
        }

        const qreal surf_y = floor_surface_y(f.x);
        if (f.y >= surf_y) {
            const qreal deposit = (f.layer == 2) ? 0.55 : (f.layer == 1 ? 0.30 : 0.16);
            add_floor_snow(f.x, deposit, 12.0);
            f = make_flake(false);
        }
    }

    // 6. Update snow particles (shedding, burst, collapse showers) & add fallen snow back to floor
    for (int i = static_cast<int>(m_particles.size()) - 1; i >= 0; --i) {
        SnowParticle& sp = m_particles[i];
        sp.vy += 0.14;
        sp.vx = sp.vx * 0.97 + m_gust_force * 0.04;
        sp.x += sp.vx;
        sp.y += sp.vy;
        sp.life -= dt;

        const qreal surf_y = floor_surface_y(sp.x);
        if (sp.y >= surf_y) {
            if (sp.adds_to_floor) {
                add_floor_snow(sp.x, sp.radius * 0.24, 14.0);
            }
            m_particles.removeAt(i);
            continue;
        }
        if (sp.life <= 0.0) {
            m_particles.removeAt(i);
        }
    }

    // 7. Gentle snowdrift smoothing so carved scoops & piles look organic and soft
    for (int i = 1; i < kFloorBins - 1; ++i) {
        m_floor_snow[i] = m_floor_snow[i] * 0.988 + (m_floor_snow[i - 1] + m_floor_snow[i + 1]) * 0.006;
    }

    // 8. Update poof rings
    for (int i = static_cast<int>(m_poofs.size()) - 1; i >= 0; --i) {
        m_poofs[i].life -= 0.055;
        m_poofs[i].radius += (m_poofs[i].max_radius - m_poofs[i].radius) * 0.20;
        if (m_poofs[i].life <= 0.0) m_poofs.removeAt(i);
    }

    update();
}

void SnowfallGameWidget::draw_snowball(QPainter& p, const Snowball& b, bool is_held) const {
    const qreal wobble_dx = b.collapsing ? (std::sin(b.wobble_phase) * b.wobble_amp) : 0.0;
    const QPointF c(b.x + wobble_dx, b.y);
    const qreal r = b.radius;

    // Soft cast shadow on snowdrift for grounded root balls
    if (b.grounded && b.parent_id == -1 && !is_held) {
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(34, 54, 84, 72));
        p.drawEllipse(QPointF(c.x(), c.y() + r * 0.72), r * 0.92, std::max(2.5, r * 0.24));
    }

    // Subtle frosty aura while held
    if (is_held) {
        QRadialGradient aura(c, r + 10.0);
        aura.setColorAt(0.0, QColor(222, 240, 255, 65));
        aura.setColorAt(1.0, QColor(222, 240, 255, 0));
        p.setPen(Qt::NoPen);
        p.setBrush(aura);
        p.drawEllipse(c, r + 10.0, r + 10.0);
    }

    // Sculpted 3D winter-lit snowball body
    QRadialGradient grad(c + QPointF(-r * 0.28, -r * 0.30), r * 1.28);
    grad.setColorAt(0.0, QColor("#FFFFFF"));
    grad.setColorAt(0.58, QColor("#E4EEF9"));
    grad.setColorAt(1.0, QColor("#B4C8E0"));
    p.setBrush(grad);
    p.setPen(QPen(QColor(246, 251, 255, 195), 1.0));
    p.drawEllipse(c, r, r);

    // Subtle rotating snow-packing dimples so rolling feels tactile
    if (r >= 8.0) {
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(170, 192, 218, 95));
        for (int k = 0; k < 3; ++k) {
            const qreal a = b.roll_angle + k * (kPi * 2.0 / 3.0);
            const qreal dr = r * 0.48;
            const QPointF dp = c + QPointF(std::cos(a) * dr, std::sin(a) * dr);
            p.drawEllipse(dp, std::max(1.0, r * 0.08), std::max(1.0, r * 0.08));
        }
    }
}

void SnowfallGameWidget::draw_snowman_details(QPainter& p, const QVector<int>& chain) const {
    if (chain.size() < 2) return;

    const int head_idx = find_ball_index(chain.last());
    const int neck_below_idx = find_ball_index(chain[chain.size() - 2]);
    if (head_idx < 0 || neck_below_idx < 0) return;

    const Snowball& head = m_balls[head_idx];
    const Snowball& below = m_balls[neck_below_idx];

    auto draw_center = [](const Snowball& s) -> QPointF {
        const qreal wx = s.collapsing ? (std::sin(s.wobble_phase) * s.wobble_amp) : 0.0;
        return QPointF(s.x + wx, s.y);
    };

    const QPointF hc = draw_center(head);
    const QPointF bc = draw_center(below);
    const qreal r = head.radius;

    // 1. On a 3-ball snowman, draw 3 crisp coal buttons on the middle belly ball
    if (chain.size() >= 3) {
        const int mid_idx = find_ball_index(chain[1]);
        if (mid_idx >= 0) {
            const Snowball& mid = m_balls[mid_idx];
            const QPointF mc = draw_center(mid);
            const qreal mr = mid.radius;
            const qreal btn_r = std::clamp(mr * 0.115, 1.5, 3.0);
            for (int k = -1; k <= 1; ++k) {
                const QPointF bp(mc.x(), mc.y() + k * mr * 0.34);
                p.setPen(Qt::NoPen);
                p.setBrush(QColor("#1A2230"));
                p.drawEllipse(bp, btn_r, btn_r);
                p.setBrush(QColor(255, 255, 255, 140));
                p.drawEllipse(bp + QPointF(-btn_r * 0.28, -btn_r * 0.28), btn_r * 0.30, btn_r * 0.30);
            }
        }
    }

    // 2. Cozy crimson knit scarf wrapped around the neck seam + two fluttering tails
    const qreal neck_x = (hc.x() * 0.65 + bc.x() * 0.35);
    const qreal neck_y = hc.y() + r * 0.78;
    const qreal neck_hw = std::clamp(r * 0.88, 7.5, 26.0);
    const qreal band_h = std::clamp(r * 0.34, 4.2, 7.6);
    const qreal knot_x = neck_x + neck_hw * 0.52;
    const qreal knot_y = neck_y + band_h * 0.25;

    const qreal gust_push = std::clamp(m_gust_force * 4.2, 0.0, 14.0);
    const qreal wave1 = std::sin(m_time * 3.8 + head.scarf_phase) * (2.6 + m_gust_force * 1.2);
    const qreal wave2 = std::sin(m_time * 4.5 + head.scarf_phase + 1.25) * (3.2 + m_gust_force * 1.5);
    const qreal tail_len = std::clamp(r * 1.28, 12.0, 26.0);
    const qreal tail_w = std::clamp(band_h * 0.76, 3.2, 5.6);

    // Back fluttering scarf tail
    {
        const QPointF t_start(knot_x, knot_y);
        const QPointF t_ctrl(knot_x + tail_len * 0.45 + gust_push * 0.55, knot_y + tail_len * 0.28 + wave2 * 0.6);
        const QPointF t_end(knot_x + tail_len * 0.82 + gust_push, knot_y + tail_len * 0.78 + wave2);

        QPainterPath tail;
        tail.moveTo(t_start + QPointF(-tail_w * 0.4, 0.0));
        tail.quadTo(t_ctrl + QPointF(-tail_w * 0.4, tail_w * 0.3), t_end + QPointF(-tail_w * 0.45, tail_w * 0.35));
        tail.lineTo(t_end + QPointF(tail_w * 0.45, -tail_w * 0.35));
        tail.quadTo(t_ctrl + QPointF(tail_w * 0.45, -tail_w * 0.3), t_start + QPointF(tail_w * 0.45, 0.0));
        tail.closeSubpath();

        p.setPen(QPen(QColor("#781620"), 0.8));
        p.setBrush(QColor("#A3202D"));
        p.drawPath(tail);
    }

    // Front fluttering scarf tail
    {
        const QPointF t_start(knot_x, knot_y);
        const QPointF t_ctrl(knot_x + tail_len * 0.58 + gust_push * 0.65, knot_y + tail_len * 0.08 + wave1 * 0.55);
        const QPointF t_end(knot_x + tail_len * 1.15 + gust_push * 1.15, knot_y + tail_len * 0.42 + wave1);

        QPainterPath tail;
        tail.moveTo(t_start + QPointF(0.0, -tail_w * 0.45));
        tail.quadTo(t_ctrl + QPointF(0.0, -tail_w * 0.48), t_end + QPointF(0.0, -tail_w * 0.52));
        tail.lineTo(t_end + QPointF(-tail_w * 0.22, tail_w * 0.52));
        tail.quadTo(t_ctrl + QPointF(0.0, tail_w * 0.48), t_start + QPointF(0.0, tail_w * 0.45));
        tail.closeSubpath();

        p.setPen(QPen(QColor("#8C1924"), 0.85));
        p.setBrush(QColor("#D1303E"));
        p.drawPath(tail);

        // Warm cream knit stripe near tail tip
        const QPointF stripe_p = t_start * 0.24 + t_end * 0.76;
        p.setPen(QPen(QColor("#F7DFBA"), 1.5, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(stripe_p + QPointF(-0.8, -tail_w * 0.34), stripe_p + QPointF(0.2, tail_w * 0.34));
    }

    // Snug curved scarf collar wrapping the neck seam
    QPainterPath collar;
    collar.moveTo(neck_x - neck_hw, neck_y - band_h * 0.45);
    collar.quadTo(neck_x, neck_y + band_h * 0.35, neck_x + neck_hw, neck_y - band_h * 0.45);
    collar.lineTo(neck_x + neck_hw * 0.94, neck_y + band_h * 0.55);
    collar.quadTo(neck_x, neck_y + band_h * 1.25, neck_x - neck_hw * 0.94, neck_y + band_h * 0.55);
    collar.closeSubpath();

    QLinearGradient scarf_grad(neck_x - neck_hw, neck_y, neck_x + neck_hw, neck_y);
    scarf_grad.setColorAt(0.0, QColor("#A8202D"));
    scarf_grad.setColorAt(0.45, QColor("#D93342"));
    scarf_grad.setColorAt(1.0, QColor("#B42331"));
    p.setBrush(scarf_grad);
    p.setPen(QPen(QColor("#7E1621"), 0.9));
    p.drawPath(collar);

    // Subtle knit stripe ticks across collar
    p.setPen(QPen(QColor(247, 223, 186, 170), 1.1));
    for (int s = -2; s <= 2; ++s) {
        const qreal sx = neck_x + s * neck_hw * 0.30;
        p.drawLine(QPointF(sx, neck_y - band_h * 0.05), QPointF(sx, neck_y + band_h * 0.65));
    }

    // Cozy scarf knot
    p.setBrush(QColor("#CC2A39"));
    p.setPen(QPen(QColor("#821822"), 0.85));
    p.drawEllipse(QPointF(knot_x, knot_y), band_h * 0.58, band_h * 0.52);

    // 3. Two crisp coal eyes with tiny specular glints
    const qreal eye_r = std::clamp(r * 0.125, 1.4, 3.1);
    const QPointF eye_l(hc.x() - r * 0.30, hc.y() - r * 0.20);
    const QPointF eye_r_pos(hc.x() + r * 0.30, hc.y() - r * 0.20);
    for (const QPointF& ep : { eye_l, eye_r_pos }) {
        p.setPen(Qt::NoPen);
        p.setBrush(QColor("#1A2230"));
        p.drawEllipse(ep, eye_r, eye_r);
        p.setBrush(QColor(255, 255, 255, 190));
        p.drawEllipse(ep + QPointF(-eye_r * 0.3, -eye_r * 0.3), eye_r * 0.32, eye_r * 0.32);
    }

    // 4. Dotted coal smile (5 charcoal dots in a warm curve)
    const qreal dot_r = std::clamp(r * 0.075, 1.0, 2.0);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor("#1E2635"));
    for (int k = -2; k <= 2; ++k) {
        const qreal dk = static_cast<qreal>(k);
        const qreal sx = hc.x() + dk * r * 0.16;
        const qreal sy = hc.y() + r * 0.36 - (dk * dk) * r * 0.032;
        p.drawEllipse(QPointF(sx, sy), dot_r, dot_r);
    }

    // 5. Bright orange tapered carrot nose sticking slightly sideways
    const qreal nose_base_x = hc.x() + r * 0.02;
    const qreal nose_base_y = hc.y() + r * 0.04;
    const qreal nose_half_h = std::clamp(r * 0.155, 1.8, 3.8);
    const qreal nose_len = std::clamp(r * 0.90, 8.5, 22.0);
    const QPointF nose_tip(nose_base_x + nose_len, nose_base_y + nose_len * 0.10);

    QPainterPath carrot;
    carrot.moveTo(nose_base_x, nose_base_y - nose_half_h);
    carrot.lineTo(nose_tip.x(), nose_tip.y());
    carrot.lineTo(nose_base_x, nose_base_y + nose_half_h);
    carrot.quadTo(nose_base_x - nose_half_h * 0.45, nose_base_y, nose_base_x, nose_base_y - nose_half_h);
    carrot.closeSubpath();

    QLinearGradient nose_grad(nose_base_x, nose_base_y - nose_half_h, nose_tip.x(), nose_tip.y() + nose_half_h);
    nose_grad.setColorAt(0.0, QColor("#FF9533"));
    nose_grad.setColorAt(0.65, QColor("#EE6E1B"));
    nose_grad.setColorAt(1.0, QColor("#D14F0F"));
    p.setBrush(nose_grad);
    p.setPen(QPen(QColor("#9E3A0C"), 0.8));
    p.drawPath(carrot);

    // Subtle carrot texture ridge lines
    p.setPen(QPen(QColor(158, 58, 12, 125), 0.75));
    const qreal r1x = nose_base_x + nose_len * 0.34;
    const qreal r2x = nose_base_x + nose_len * 0.62;
    p.drawLine(QPointF(r1x, nose_base_y - nose_half_h * 0.55), QPointF(r1x - 0.5, nose_base_y + nose_half_h * 0.35));
    p.drawLine(QPointF(r2x, nose_base_y - nose_half_h * 0.25), QPointF(r2x - 0.4, nose_base_y + nose_half_h * 0.32));
}

void SnowfallGameWidget::paintEvent(QPaintEvent*) {
    const StudioTheme& t = theme_manager::instance().current();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    const qreal w = static_cast<qreal>(width());
    const qreal h = static_cast<qreal>(height());
    const QRectF bounds(0.5, 0.5, w - 1.0, h - 1.0);
    QPainterPath clip;
    clip.addRoundedRect(bounds, 10.0, 10.0);
    p.setClipPath(clip);

    // Calm wintry twilight sky
    QLinearGradient sky(0.0, 0.0, 0.0, h);
    sky.setColorAt(0.0, QColor("#111826"));
    sky.setColorAt(0.54, QColor("#19263B"));
    sky.setColorAt(1.0, QColor("#25364F"));
    p.fillRect(bounds, sky);

    // Subtle winter moonlight horizon glow
    QRadialGradient mist(w * 0.5, h * 0.94, w * 0.68);
    mist.setColorAt(0.0, QColor(152, 190, 236, 38));
    mist.setColorAt(1.0, QColor(152, 190, 236, 0));
    p.fillRect(bounds, mist);

    // Distant calm winter mountain ridge silhouette behind snowdrift
    QPainterPath ridge;
    ridge.moveTo(0.0, h);
    ridge.lineTo(0.0, h - 46.0);
    ridge.cubicTo(w * 0.20, h - 76.0, w * 0.38, h - 40.0, w * 0.58, h - 62.0);
    ridge.cubicTo(w * 0.78, h - 82.0, w * 0.90, h - 48.0, w, h - 54.0);
    ridge.lineTo(w, h);
    ridge.closeSubpath();
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(21, 33, 52, 185));
    p.drawPath(ridge);

    // Drifting multi-layer snowflakes (far & mid behind snowmen)
    for (const Flake& f : m_flakes) {
        if (f.layer == 2) continue;
        const int alpha = (f.layer == 0) ? 105 : 165;
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(226, 237, 250, alpha));
        p.drawEllipse(QPointF(f.x, f.y), f.radius, f.radius);
    }

    // Soft curved floor snowdrift (heightfield m_floor_snow)
    if (m_floor_snow.size() == kFloorBins) {
        const qreal dx = w / static_cast<qreal>(kFloorBins - 1);
        QPainterPath crest;
        crest.moveTo(0.0, h - m_floor_snow[0]);
        for (int i = 0; i < kFloorBins - 1; ++i) {
            const QPointF p0(static_cast<qreal>(i) * dx, h - m_floor_snow[i]);
            const QPointF p1(static_cast<qreal>(i + 1) * dx, h - m_floor_snow[i + 1]);
            const QPointF mid((p0.x() + p1.x()) * 0.5, (p0.y() + p1.y()) * 0.5);
            crest.quadTo(p0, mid);
        }
        crest.lineTo(w, h - m_floor_snow.last());

        QPainterPath bank = crest;
        bank.lineTo(w, h);
        bank.lineTo(0.0, h);
        bank.closeSubpath();

        QLinearGradient snow_grad(0.0, h - 58.0, 0.0, h);
        snow_grad.setColorAt(0.0, QColor(232, 241, 252, 240));
        snow_grad.setColorAt(0.55, QColor(206, 221, 240, 245));
        snow_grad.setColorAt(1.0, QColor(178, 198, 222, 250));
        p.setBrush(snow_grad);
        p.setPen(Qt::NoPen);
        p.drawPath(bank);

        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(250, 253, 255, 200), 1.3));
        p.drawPath(crest);
    }

    // Subtle scoop highlight when hovering over floor snow with empty hand
    if (m_cursor_in && m_held_id == -1) {
        const qreal sy = floor_surface_y(m_cursor.x());
        if (m_cursor.y() >= sy - 18.0 && floor_snow_height_at(m_cursor.x()) > 6.0) {
            QRadialGradient hg(QPointF(m_cursor.x(), sy), 24.0);
            hg.setColorAt(0.0, QColor(255, 255, 255, 95));
            hg.setColorAt(1.0, QColor(255, 255, 255, 0));
            p.setPen(Qt::NoPen);
            p.setBrush(hg);
            p.drawEllipse(QPointF(m_cursor.x(), sy), 24.0, 12.0);
        }
    }

    // Stack target snap hint ring while carrying a snowball above another resting snowball
    if (m_held_id != -1) {
        const int held_idx = find_ball_index(m_held_id);
        if (held_idx >= 0) {
            const Snowball& hb = m_balls[held_idx];
            for (const Snowball& tb : m_balls) {
                if (tb.id == hb.id || !tb.grounded || tb.collapsing || child_of(tb.id) != -1) continue;
                const qreal dx = hb.x - tb.x;
                const qreal sum_r = tb.radius + hb.radius;
                if (std::abs(dx) < sum_r * 0.72 && hb.y < tb.y) {
                    const qreal seat_y = tb.y - sum_r * 0.84;
                    QPen hint_pen(QColor(242, 249, 255, 115), 1.1, Qt::DashLine);
                    p.setPen(hint_pen);
                    p.setBrush(Qt::NoBrush);
                    p.drawEllipse(QPointF(tb.x, seat_y), hb.radius, hb.radius);
                    break;
                }
            }
        }
    }

    // Draw grounded stacks bottom-to-top, then snowman details on top of each >=2 stack
    QVector<int> drawn_ids;
    for (const Snowball& b : m_balls) {
        if (b.id == m_held_id) continue;
        if (b.parent_id == -1) {
            const QVector<int> chain = stack_chain_from_root(b.id);
            for (int cid : chain) {
                const int cidx = find_ball_index(cid);
                if (cidx >= 0 && cid != m_held_id) {
                    draw_snowball(p, m_balls[cidx], false);
                    drawn_ids.push_back(cid);
                }
            }
            if (chain.size() >= 2) {
                draw_snowman_details(p, chain);
            }
        }
    }
    // Any remaining unattached non-held snowballs (safety fallback)
    for (const Snowball& b : m_balls) {
        if (b.id == m_held_id || drawn_ids.contains(b.id)) continue;
        draw_snowball(p, b, false);
    }

    // Draw held snowball on top
    if (m_held_id != -1) {
        const int hidx = find_ball_index(m_held_id);
        if (hidx >= 0) {
            draw_snowball(p, m_balls[hidx], true);
        }
    }

    // Foreground near snowflakes
    for (const Flake& f : m_flakes) {
        if (f.layer != 2) continue;
        p.setPen(QPen(QColor(238, 245, 254, 210), 1.15, Qt::SolidLine, Qt::RoundCap));
        for (int a = 0; a < 3; ++a) {
            const double rad = f.spin + a * (kPi / 3.0);
            const QPointF d(std::cos(rad) * f.radius, std::sin(rad) * f.radius);
            p.drawLine(QPointF(f.x, f.y) - d, QPointF(f.x, f.y) + d);
        }
    }

    // Snow shedding / burst / collapse particles
    p.setPen(Qt::NoPen);
    for (const SnowParticle& sp : m_particles) {
        const qreal a = std::clamp(sp.life / std::max(0.05, sp.max_life), 0.0, 1.0);
        p.setBrush(QColor(242, 248, 255, static_cast<int>(a * 235.0)));
        p.drawEllipse(QPointF(sp.x, sp.y), sp.radius, sp.radius);
    }

    // Soft snow poof rings on crumble / collapse
    p.setBrush(Qt::NoBrush);
    for (const PoofRing& pf : m_poofs) {
        QColor rc(236, 246, 255, static_cast<int>(std::clamp(pf.life, 0.0, 1.0) * 145.0));
        p.setPen(QPen(rc, 1.4));
        p.drawEllipse(QPointF(pf.x, pf.y), pf.radius, pf.radius);
    }

    // Minimal HUD top-left (auto-sized pill)
    QFont hf("Cascadia Mono", 9);
    hf.setPixelSize(10);
    hf.setWeight(QFont::DemiBold);
    p.setFont(hf);

    const QString hud_text = QString("Snowmen: %1 · Snowballs: %2")
        .arg(count_snowmen())
        .arg(m_balls.size());
    const QFontMetrics hfm(hf);
    const qreal pill_w = static_cast<qreal>(hfm.horizontalAdvance(hud_text)) + 20.0;
    const QRectF hud_pill(12.0, 10.0, pill_w, 22.0);
    p.setBrush(QColor(12, 18, 28, 165));
    p.setPen(QPen(QColor(255, 255, 255, 36), 1.0));
    p.drawRoundedRect(hud_pill, 6.0, 6.0);
    p.setPen(QColor("#E8F1FB"));
    p.drawText(hud_pill, Qt::AlignCenter, hud_text);

    // Subtle top-right instruction
    QFont tipf = font();
    tipf.setPixelSize(10);
    p.setFont(tipf);
    p.setPen(QColor(216, 228, 242, 175));
    p.drawText(QRectF(hud_pill.right() + 10.0, 10.0, std::max(10.0, w - hud_pill.right() - 22.0), 22.0),
               Qt::AlignRight | Qt::AlignVCenter,
               "Drag floor snow to roll · Stack 2+ for a snowman");

    // Outer crisp frame
    p.setClipping(false);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(t.border_strong, 1.0));
    p.drawRoundedRect(bounds, 10.0, 10.0);
}

// ==========================================================
// RamadanGameWidget (Fragile Fallen Lanterns & Mosque Skyline)
// ==========================================================
RamadanGameWidget::RamadanGameWidget(QWidget* parent) : QWidget(parent) {
    setMinimumHeight(252);
    setFixedHeight(252);
    setMouseTracking(true);
    setFocusPolicy(Qt::ClickFocus);
    setCursor(Qt::ArrowCursor);

    seed_scene();

    m_timer.setInterval(30);
    connect(&m_timer, &QTimer::timeout, this, &RamadanGameWidget::step);
}

void RamadanGameWidget::rebuild_mosque(qreal w, qreal h) {
    m_mosque = MosqueGeometry{};
    m_mosque.w = w;
    m_mosque.h = h;
    m_mosque.ground_y = h - 18.0;
    m_mosque.cx = w * 0.5;
    m_mosque.scale = std::clamp(w / 640.0, 0.70, 1.12);

    const qreal cx = m_mosque.cx;
    const qreal gy = m_mosque.ground_y;
    const qreal s = m_mosque.scale;

    // 1. Main central sanctuary hall & left/right colonnade wings
    const QRectF main_hall(cx - 58.0 * s, gy - 34.0 * s, 116.0 * s, 34.0 * s);
    const QRectF left_wing(cx - 92.0 * s, gy - 23.0 * s, 36.0 * s, 23.0 * s);
    const QRectF right_wing(cx + 56.0 * s, gy - 23.0 * s, 36.0 * s, 23.0 * s);

    // 2. Twin slender minarets (shafts, upper balconies, pointed conical spires)
    const qreal mx_l = cx - 98.0 * s;
    const qreal mx_r = cx + 98.0 * s;
    const QRectF min_l_shaft(mx_l - 5.5 * s, gy - 78.0 * s, 11.0 * s, 78.0 * s);
    const QRectF min_l_balc(mx_l - 8.5 * s, gy - 58.0 * s, 17.0 * s, 4.5 * s);
    const TriPrim min_l_spire{
        QPointF(mx_l - 5.5 * s, gy - 78.0 * s),
        QPointF(mx_l, gy - 100.0 * s),
        QPointF(mx_l + 5.5 * s, gy - 78.0 * s)
    };

    const QRectF min_r_shaft(mx_r - 5.5 * s, gy - 78.0 * s, 11.0 * s, 78.0 * s);
    const QRectF min_r_balc(mx_r - 8.5 * s, gy - 58.0 * s, 17.0 * s, 4.5 * s);
    const TriPrim min_r_spire{
        QPointF(mx_r - 5.5 * s, gy - 78.0 * s),
        QPointF(mx_r, gy - 100.0 * s),
        QPointF(mx_r + 5.5 * s, gy - 78.0 * s)
    };

    // 3. Central grand dome + left/right side domes + slim dome finial spire
    const EllipsePrim center_dome{ QPointF(cx, gy - 34.0 * s), 34.0 * s, 36.0 * s };
    const EllipsePrim left_dome{ QPointF(cx - 43.0 * s, gy - 34.0 * s), 17.0 * s, 18.0 * s };
    const EllipsePrim right_dome{ QPointF(cx + 43.0 * s, gy - 34.0 * s), 17.0 * s, 18.0 * s };
    const QRectF dome_finial(cx - 1.5 * s, gy - 81.0 * s, 3.0 * s, 13.0 * s);

    m_mosque.rects = {
        main_hall, left_wing, right_wing,
        min_l_shaft, min_l_balc,
        min_r_shaft, min_r_balc,
        dome_finial
    };
    m_mosque.ellipses = { center_dome, left_dome, right_dome };
    m_mosque.tris = { min_l_spire, min_r_spire };

    // Build unified silhouette QPainterPath from the exact collision primitives
    QPainterPath path;
    path.setFillRule(Qt::WindingFill);
    for (const QRectF& r : m_mosque.rects) {
        QPainterPath rp;
        rp.addRect(r);
        path = path.united(rp);
    }
    for (const EllipsePrim& e : m_mosque.ellipses) {
        QPainterPath ep;
        ep.addEllipse(e.center, e.rx, e.ry);
        path = path.united(ep);
    }
    for (const TriPrim& tr : m_mosque.tris) {
        QPolygonF tri;
        tri << tr.a << tr.b << tr.c << tr.a;
        QPainterPath tp;
        tp.addPolygon(tri);
        path = path.united(tp);
    }
    m_mosque.silhouette = path;
}

bool RamadanGameWidget::collides_with_mosque(qreal x, qreal y, qreal hit_r) const {
    const QPointF c(x, y);
    for (const QRectF& rect : m_mosque.rects) {
        if (circle_hits_rect(c, hit_r, rect)) return true;
    }
    for (const EllipsePrim& e : m_mosque.ellipses) {
        if (circle_hits_upper_ellipse(c, hit_r, e.center, e.rx, e.ry)) return true;
    }
    for (const TriPrim& tr : m_mosque.tris) {
        if (circle_hits_triangle(c, hit_r, tr.a, tr.b, tr.c)) return true;
    }
    return false;
}

RamadanGameWidget::Lantern RamadanGameWidget::make_falling_lantern(bool stagger_y, qreal forced_x) const {
    auto* rng = QRandomGenerator::global();
    const qreal w = std::max(160.0, m_scene_w);
    const qreal mx_l = m_mosque.cx - 98.0 * m_mosque.scale;
    const qreal mx_r = m_mosque.cx + 98.0 * m_mosque.scale;

    qreal chosen_x = forced_x;
    if (chosen_x < 0.0) {
        qreal safe_fallback = m_mosque.cx;
        for (int tries = 0; tries < 18; ++tries) {
            const qreal cand = 30.0 + rng->generateDouble() * std::max(60.0, w - 60.0);
            // Spawn cleanly away from minaret tips
            if (std::abs(cand - mx_l) < 24.0 || std::abs(cand - mx_r) < 24.0) continue;
            safe_fallback = cand;

            bool crowded = false;
            for (const Lantern& other : m_lanterns) {
                if (other.state == LanternState::Falling && std::abs(cand - other.base_x) < 46.0) {
                    crowded = true;
                    break;
                }
                if (other.state == LanternState::Placed && std::abs(cand - other.x) < 24.0) {
                    crowded = true;
                    break;
                }
            }
            if (!crowded) {
                chosen_x = cand;
                break;
            }
        }
        if (chosen_x < 0.0) {
            chosen_x = safe_fallback;
        }
    }

    Lantern l;
    l.state = LanternState::Falling;
    l.base_x = chosen_x;
    l.x = chosen_x;
    l.y = stagger_y ? (30.0 + rng->generateDouble() * 68.0) : (-18.0 - rng->generateDouble() * 24.0);
    l.vy = 0.40 + rng->generateDouble() * 0.24;
    l.sway_phase = rng->generateDouble() * kPi * 2.0;
    l.sway_amp = 4.0 + rng->generateDouble() * 4.5;
    l.flame = 1.0;
    l.extinguished = false;
    l.flicker_phase = rng->generateDouble() * kPi * 2.0;
    l.hue_variant = rng->bounded(3);
    return l;
}

int RamadanGameWidget::find_lantern_index(int id) const {
    for (int i = 0; i < m_lanterns.size(); ++i) {
        if (m_lanterns[i].id == id) return i;
    }
    return -1;
}

int RamadanGameWidget::count_lit_placed() const {
    int count = 0;
    for (const Lantern& l : m_lanterns) {
        if (l.state == LanternState::Placed && !l.extinguished && l.flame > 0.05) {
            ++count;
        }
    }
    return count;
}

int RamadanGameWidget::count_falling() const {
    int count = 0;
    for (const Lantern& l : m_lanterns) {
        if (l.state == LanternState::Falling) ++count;
    }
    return count;
}

void RamadanGameWidget::spawn_smoke(qreal x, qreal y, int count, qreal spread_vx) {
    auto* rng = QRandomGenerator::global();
    for (int i = 0; i < count; ++i) {
        SmokeWisp sm;
        sm.x = x + (rng->generateDouble() - 0.5) * 5.0;
        sm.y = y - 6.0 + (rng->generateDouble() - 0.5) * 3.0;
        sm.vx = (rng->generateDouble() - 0.5) * spread_vx;
        sm.vy = -(0.55 + rng->generateDouble() * 0.65);
        sm.radius = 2.0 + rng->generateDouble() * 2.2;
        sm.life = 0.85 + rng->generateDouble() * 0.35;
        m_smoke.push_back(sm);
    }
}

void RamadanGameWidget::shatter_lantern(int id, const QString& note_text) {
    const int idx = find_lantern_index(id);
    if (idx < 0) return;
    const Lantern l = m_lanterns[idx];
    m_lanterns.removeAt(idx);
    if (m_held_id == id) {
        m_held_id = -1;
        setCursor(Qt::ArrowCursor);
    }
    ++m_broken;

    auto* rng = QRandomGenerator::global();
    const bool was_lit = (!l.extinguished && l.flame > 0.05);

    // Amber/gold (or dark slate if unlit) glass shards
    for (int i = 0; i < 11; ++i) {
        const qreal ang = rng->generateDouble() * kPi * 2.0;
        const qreal spd = 1.1 + rng->generateDouble() * 2.8;
        ShatterPiece sp;
        sp.x = l.x + (rng->generateDouble() - 0.5) * 6.0;
        sp.y = l.y + (rng->generateDouble() - 0.5) * 8.0;
        sp.vx = std::cos(ang) * spd;
        sp.vy = std::sin(ang) * spd - 1.3;
        sp.rot = rng->generateDouble() * kPi * 2.0;
        sp.vrot = (rng->generateDouble() - 0.5) * 0.35;
        sp.size = 2.4 + rng->generateDouble() * 2.6;
        sp.life = 0.85 + rng->generateDouble() * 0.55;
        sp.kind = 0;
        if (was_lit) {
            sp.color = (i % 2 == 0) ? QColor("#F8C86A") : QColor("#EFA044");
        }
        else {
            sp.color = (i % 2 == 0) ? QColor("#4A5A78") : QColor("#2D384F");
        }
        m_shatter.push_back(sp);
    }

    // Brass metal frame bits
    for (int i = 0; i < 6; ++i) {
        const qreal ang = rng->generateDouble() * kPi * 2.0;
        const qreal spd = 0.9 + rng->generateDouble() * 2.2;
        ShatterPiece sp;
        sp.x = l.x;
        sp.y = l.y;
        sp.vx = std::cos(ang) * spd;
        sp.vy = std::sin(ang) * spd - 1.1;
        sp.rot = rng->generateDouble() * kPi * 2.0;
        sp.vrot = (rng->generateDouble() - 0.5) * 0.40;
        sp.size = 3.2 + rng->generateDouble() * 2.4;
        sp.life = 0.9 + rng->generateDouble() * 0.45;
        sp.kind = 1;
        sp.color = was_lit ? QColor("#C99A52") : QColor("#74614A");
        m_shatter.push_back(sp);
    }

    // Fading golden sparks when a lit lantern shatters
    if (was_lit) {
        for (int i = 0; i < 12; ++i) {
            const qreal ang = rng->generateDouble() * kPi * 2.0;
            const qreal spd = 1.4 + rng->generateDouble() * 3.2;
            ShatterPiece sp;
            sp.x = l.x;
            sp.y = l.y;
            sp.vx = std::cos(ang) * spd;
            sp.vy = std::sin(ang) * spd - 1.5;
            sp.size = 1.2 + rng->generateDouble() * 1.4;
            sp.life = 0.55 + rng->generateDouble() * 0.45;
            sp.kind = 2;
            sp.color = (i % 2 == 0) ? QColor("#FFF4CC") : QColor("#F9B752");
            m_shatter.push_back(sp);
        }
        m_rings.push_back({ l.x, l.y, 4.0, 26.0, 1.0, QColor("#F6B458") });
    }
    else {
        spawn_smoke(l.x, l.y, 4, 0.9);
        m_rings.push_back({ l.x, l.y, 4.0, 20.0, 0.85, QColor("#7E8FA8") });
    }

    if (!note_text.isEmpty()) {
        m_notes.push_back({
            std::clamp(l.x, 42.0, std::max(42.0, m_mosque.w - 42.0)),
            std::max(38.0, l.y - 12.0),
            1.0,
            note_text,
            was_lit ? QColor("#F8C06C") : QColor("#B4C0D2")
        });
    }
}

void RamadanGameWidget::update_hover_cursor(const QPointF& pos) {
    if (m_held_id != -1) {
        setCursor(Qt::ClosedHandCursor);
        return;
    }
    for (const Lantern& l : m_lanterns) {
        const qreal hit_r = (l.state == LanternState::Falling) ? 24.0 : 18.0;
        if (std::hypot(pos.x() - l.x, pos.y() - l.y) <= hit_r) {
            setCursor(Qt::OpenHandCursor);
            return;
        }
    }
    setCursor(Qt::ArrowCursor);
}

void RamadanGameWidget::seed_scene() {
    auto* rng = QRandomGenerator::global();
    const qreal w = std::max(160.0, m_scene_w);
    const qreal h = static_cast<qreal>(std::max(252, height()));
    rebuild_mosque(w, h);

    m_stars.clear();
    m_stars.reserve(54);
    for (int i = 0; i < 54; ++i) {
        Star st;
        st.nx = rng->generateDouble();
        st.ny = 0.04 + rng->generateDouble() * 0.60;
        st.size = 0.8 + rng->generateDouble() * 1.4;
        st.phase = rng->generateDouble() * kPi * 2.0;
        st.sparkle = (i % 7 == 0);
        m_stars.push_back(st);
    }

    m_lanterns.clear();
    m_shatter.clear();
    m_smoke.clear();
    m_rings.clear();
    m_notes.clear();
    m_next_lantern_id = 1;
    m_held_id = -1;
    m_broken = 0;
    m_smooth_speed = 0.0;
    m_smooth_vy = 0.0;
    m_spawn_cooldown = 1.6;

    const qreal rest_y = m_mosque.ground_y - kLanternHalfH;
    const qreal left_x = std::clamp(w * 0.11, 24.0, std::max(24.0, m_mosque.cx - 124.0 * m_mosque.scale));
    const qreal right_x = std::clamp(w * 0.89, std::min(w - 24.0, m_mosque.cx + 124.0 * m_mosque.scale), w - 24.0);

    // Pre-seed 2 safely placed glowing lanterns on the open courtyard edges
    Lantern p_left;
    p_left.id = m_next_lantern_id++;
    p_left.state = LanternState::Placed;
    p_left.x = left_x;
    p_left.base_x = left_x;
    p_left.y = rest_y;
    p_left.flame = 1.0;
    p_left.flicker_phase = 0.4;
    p_left.hue_variant = 0;
    m_lanterns.push_back(p_left);

    Lantern p_right;
    p_right.id = m_next_lantern_id++;
    p_right.state = LanternState::Placed;
    p_right.x = right_x;
    p_right.base_x = right_x;
    p_right.y = rest_y;
    p_right.flame = 1.0;
    p_right.flicker_phase = 2.1;
    p_right.hue_variant = 1;
    m_lanterns.push_back(p_right);

    // Pre-seed 3 gently falling lanterns in the starry sky (clear of minaret tips & placed lanterns)
    struct InitFall { qreal frac_x; qreal y; qreal vy; int hue; };
    const InitFall inits[] = {
        { 0.25, 62.0, 0.44, 1 },
        { 0.50, 34.0, 0.48, 0 },
        { 0.75, 84.0, 0.42, 2 }
    };
    for (const InitFall& it : inits) {
        Lantern f = make_falling_lantern(false, w * it.frac_x);
        f.id = m_next_lantern_id++;
        f.y = it.y;
        f.vy = it.vy;
        f.hue_variant = it.hue;
        m_lanterns.push_back(f);
    }

    m_skyline_glow = 0.44;
}

void RamadanGameWidget::reset_game() {
    seed_scene();
    setCursor(Qt::ArrowCursor);
    update();
}

void RamadanGameWidget::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) return;
    setFocus(Qt::MouseFocusReason);
    const QPointF pos = event->position();
    m_cursor_pos = pos;

    // Priority 1: catch any falling lantern mid-air
    int hit_idx = -1;
    qreal best_d = 1e9;
    for (int i = 0; i < m_lanterns.size(); ++i) {
        const Lantern& l = m_lanterns[i];
        if (l.state != LanternState::Falling) continue;
        const qreal d = std::hypot(pos.x() - l.x, pos.y() - l.y);
        if (d <= 26.0 && d < best_d) {
            best_d = d;
            hit_idx = i;
        }
    }

    // Priority 2: carefully pick up an existing placed lantern
    if (hit_idx < 0) {
        for (int i = 0; i < m_lanterns.size(); ++i) {
            const Lantern& l = m_lanterns[i];
            if (l.state != LanternState::Placed) continue;
            const qreal d = std::hypot(pos.x() - l.x, pos.y() - l.y);
            if (d <= 20.0 && d < best_d) {
                best_d = d;
                hit_idx = i;
            }
        }
    }

    if (hit_idx >= 0) {
        Lantern& l = m_lanterns[hit_idx];
        l.state = LanternState::Held;
        l.vx = 0.0;
        l.vy = 0.0;
        m_held_id = l.id;
        QPointF off = QPointF(l.x, l.y) - pos;
        const qreal off_len = std::hypot(off.x(), off.y());
        if (off_len > 6.0) off *= (6.0 / off_len);
        m_grab_offset = off;
        m_smooth_speed = 0.0;
        m_smooth_vy = 0.0;
        setCursor(Qt::ClosedHandCursor);
        update();
    }
}

void RamadanGameWidget::mouseMoveEvent(QMouseEvent* event) {
    m_cursor_pos = event->position();
    update_hover_cursor(m_cursor_pos);
}

void RamadanGameWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) return;
    if (m_held_id != -1) {
        const int idx = find_lantern_index(m_held_id);
        if (idx >= 0) {
            Lantern& l = m_lanterns[idx];
            const qreal rest_y = m_mosque.ground_y - kLanternHalfH;
            const bool near_ground = (std::abs(l.y - rest_y) <= 16.0);
            const bool gentle_release = (m_smooth_vy <= 4.2 && m_smooth_speed <= 6.5);

            bool blocked = collides_with_mosque(l.x, rest_y, kLanternHitR);
            if (!blocked) {
                for (const Lantern& other : m_lanterns) {
                    if (other.id == l.id) continue;
                    if (std::hypot(l.x - other.x, rest_y - other.y) < kLanternHitR * 1.95) {
                        blocked = true;
                        break;
                    }
                }
            }

            if (near_ground && gentle_release && !blocked) {
                l.y = rest_y;
                l.base_x = l.x;
                l.vx = 0.0;
                l.vy = 0.0;
                l.tilt = 0.0;
                l.state = LanternState::Placed;
                if (!l.extinguished && l.flame > 0.05) {
                    l.flame = 1.0;
                    m_rings.push_back({ l.x, rest_y, 5.0, 26.0, 1.0, QColor("#F9D27A") });
                }
                else {
                    m_rings.push_back({ l.x, rest_y, 4.0, 18.0, 0.8, QColor("#7E8CA4") });
                }
            }
            else {
                // Released in mid-air or too fast: falls freely (and shatters if uncaught!)
                l.state = LanternState::Falling;
                l.base_x = l.x;
                l.sway_phase = 0.0;
                l.sway_amp = 3.5;
                l.vy = std::max(0.78, m_smooth_vy * 0.72);
            }
        }
        m_held_id = -1;
        update_hover_cursor(event->position());
        update();
    }
}

void RamadanGameWidget::leaveEvent(QEvent*) {
    if (m_held_id == -1) {
        setCursor(Qt::ArrowCursor);
    }
}

void RamadanGameWidget::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    const qreal new_w = static_cast<qreal>(std::max(1, event->size().width()));
    const qreal new_h = static_cast<qreal>(std::max(160, event->size().height()));
    if (m_scene_w > 0.0 && std::abs(new_w - m_scene_w) > 0.5) {
        const qreal sx = new_w / m_scene_w;
        for (Lantern& l : m_lanterns) {
            l.x *= sx;
            l.base_x *= sx;
        }
        for (ShatterPiece& sp : m_shatter) sp.x *= sx;
        for (SmokeWisp& sm : m_smoke) sm.x *= sx;
        for (GlowRing& r : m_rings) r.x *= sx;
        for (FloatNote& n : m_notes) n.x *= sx;
        m_scene_w = new_w;
    }
    rebuild_mosque(new_w, new_h);

    // Keep placed lanterns seated cleanly on courtyard outside the mosque silhouette
    const qreal rest_y = m_mosque.ground_y - kLanternHalfH;
    for (Lantern& l : m_lanterns) {
        if (l.state == LanternState::Placed) {
            l.y = rest_y;
            l.x = std::clamp(l.x, 16.0, std::max(16.0, new_w - 16.0));
            if (collides_with_mosque(l.x, l.y, kLanternHitR)) {
                const qreal left_edge = m_mosque.cx - 116.0 * m_mosque.scale;
                const qreal right_edge = m_mosque.cx + 116.0 * m_mosque.scale;
                l.x = (l.x < m_mosque.cx) ? std::max(16.0, left_edge) : std::min(new_w - 16.0, right_edge);
            }
            l.base_x = l.x;
        }
    }
}

void RamadanGameWidget::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (!m_timer.isActive()) m_timer.start();
}

void RamadanGameWidget::hideEvent(QHideEvent* event) {
    QWidget::hideEvent(event);
    m_timer.stop();
}

void RamadanGameWidget::step() {
    auto* rng = QRandomGenerator::global();
    const qreal w = static_cast<qreal>(std::max(160, width()));
    const qreal h = static_cast<qreal>(std::max(160, height()));
    if (std::abs(m_mosque.w - w) > 0.5 || std::abs(m_mosque.h - h) > 0.5) {
        rebuild_mosque(w, h);
    }

    constexpr qreal dt = 0.03;
    m_time += dt;
    const qreal rest_y = m_mosque.ground_y - kLanternHalfH;

    // 1. Update held lantern with substepped collision checks & speed-sensitive flame dimming
    if (m_held_id != -1) {
        const int idx = find_lantern_index(m_held_id);
        if (idx >= 0) {
            const qreal prev_x = m_lanterns[idx].x;
            const qreal prev_y = m_lanterns[idx].y;
            const qreal tx = std::clamp(m_cursor_pos.x() + m_grab_offset.x(), 12.0, std::max(12.0, w - 12.0));
            const qreal ty = std::clamp(m_cursor_pos.y() + m_grab_offset.y(), 14.0, rest_y + 14.0);

            const qreal dx = tx - prev_x;
            const qreal dy = ty - prev_y;
            const qreal move_dist = std::hypot(dx, dy);

            m_smooth_speed = std::max(move_dist, m_smooth_speed * 0.52 + move_dist * 0.48);
            m_smooth_vy = (dy > 0.0) ? std::max(dy, m_smooth_vy * 0.48 + dy * 0.52) : (m_smooth_vy * 0.40);

            // Flame sensitivity: fast movement dims flame quickly and turns it OFF completely
            constexpr qreal kSafeCarrySpeed = 6.0;
            {
                Lantern& l = m_lanterns[idx];
                const qreal target_tilt = std::clamp(-dx * 0.055, -0.58, 0.58);
                l.tilt = l.tilt * 0.70 + target_tilt * 0.30;

                if (!l.extinguished) {
                    if (m_smooth_speed > kSafeCarrySpeed) {
                        const qreal excess = m_smooth_speed - kSafeCarrySpeed;
                        l.flame = std::max(0.0, l.flame - (0.048 + excess * 0.026));
                        l.smoke_accum += excess;
                        if (l.smoke_accum >= 2.2) {
                            l.smoke_accum = 0.0;
                            spawn_smoke(l.x, l.y, 1, 0.45);
                        }
                        if (l.flame <= 0.001) {
                            l.flame = 0.0;
                            l.extinguished = true;
                            spawn_smoke(l.x, l.y, 7, 0.85);
                            m_notes.push_back({
                                std::clamp(l.x, 44.0, std::max(44.0, w - 44.0)),
                                std::max(38.0, l.y - 16.0),
                                1.0,
                                "Flame out",
                                QColor("#B8C4D8")
                            });
                        }
                    }
                    else if (l.flame < 1.0) {
                        // Moving slowly and steadily lets a dimmed (not yet off) flame recover warmly
                        l.flame = std::min(1.0, l.flame + 0.016);
                    }
                }
                else if (move_dist > 1.2 && rng->bounded(100) < 28) {
                    spawn_smoke(l.x, l.y, 1, 0.35);
                }
            }

            // Substepped movement prevents tunneling through minarets, domes, or other lanterns
            const int substeps = std::clamp(static_cast<int>(std::ceil(move_dist / 3.5)), 1, 24);
            bool shattered = false;
            for (int s = 1; s <= substeps; ++s) {
                const qreal frac = static_cast<qreal>(s) / static_cast<qreal>(substeps);
                const qreal nx = prev_x + dx * frac;
                qreal ny = prev_y + dy * frac;

                // Rule 3a: Colliding with mosque dome / minaret / building -> BREAKS immediately
                if (collides_with_mosque(nx, ny, kLanternHitR)) {
                    m_lanterns[idx].x = nx;
                    m_lanterns[idx].y = ny;
                    shatter_lantern(m_held_id, "Hit mosque");
                    shattered = true;
                    break;
                }

                // Rule 3b: Colliding with another lantern (placed or falling) -> BOTH BREAK immediately
                int hit_other_id = -1;
                for (const Lantern& other : m_lanterns) {
                    if (other.id == m_held_id) continue;
                    if (std::hypot(nx - other.x, ny - other.y) < kLanternHitR * 1.92) {
                        hit_other_id = other.id;
                        break;
                    }
                }
                if (hit_other_id != -1) {
                    m_lanterns[idx].x = nx;
                    m_lanterns[idx].y = ny;
                    const int held_copy = m_held_id;
                    shatter_lantern(hit_other_id, QString());
                    shatter_lantern(held_copy, "Collided");
                    shattered = true;
                    break;
                }

                // Rule 3c: Hitting ground fast -> BREAKS immediately; lowering gently rests cleanly on courtyard
                if (ny >= rest_y) {
                    constexpr qreal kGentleGroundVy = 4.2;
                    constexpr qreal kGentleGroundSpeed = 6.5;
                    if (m_smooth_vy > kGentleGroundVy || m_smooth_speed > kGentleGroundSpeed) {
                        m_lanterns[idx].x = nx;
                        m_lanterns[idx].y = rest_y;
                        shatter_lantern(m_held_id, "Too hard");
                        shattered = true;
                        break;
                    }
                    ny = rest_y;
                }

                m_lanterns[idx].x = nx;
                m_lanterns[idx].y = ny;
            }
            if (shattered) {
                m_held_id = -1;
            }
        }
        else {
            m_held_id = -1;
        }
    }

    // 2. Advance falling lanterns & check uncaught collisions (ground, mosque, other lanterns)
    QVector<QPair<int, QString>> pending_shatters;
    auto queue_shatter = [&pending_shatters](int id, const QString& note) {
        for (const auto& entry : pending_shatters) {
            if (entry.first == id) return;
        }
        pending_shatters.push_back({ id, note });
    };

    for (Lantern& l : m_lanterns) {
        if (l.state != LanternState::Falling) continue;
        l.y += l.vy;
        const qreal sway_val = std::sin(m_time * 1.15 + l.sway_phase) * l.sway_amp;
        l.x = std::clamp(l.base_x + sway_val, 16.0, std::max(16.0, w - 16.0));
        l.tilt = std::cos(m_time * 1.15 + l.sway_phase) * 0.08;
        if (l.extinguished && rng->bounded(100) < 16) {
            spawn_smoke(l.x, l.y, 1, 0.3);
        }
    }

    for (int i = 0; i < m_lanterns.size(); ++i) {
        const Lantern& l = m_lanterns[i];
        if (l.state != LanternState::Falling) continue;

        if ((l.y + kLanternHalfH) >= m_mosque.ground_y) {
            queue_shatter(l.id, "Shattered");
            continue;
        }
        if (collides_with_mosque(l.x, l.y, kLanternHitR)) {
            queue_shatter(l.id, "Hit mosque");
            continue;
        }
        for (int j = 0; j < m_lanterns.size(); ++j) {
            if (i == j) continue;
            const Lantern& other = m_lanterns[j];
            if (other.id == m_held_id) continue;
            if (std::hypot(l.x - other.x, l.y - other.y) < kLanternHitR * 1.92) {
                queue_shatter(l.id, "Collided");
                queue_shatter(other.id, QString());
                break;
            }
        }
    }

    for (const auto& entry : pending_shatters) {
        shatter_lantern(entry.first, entry.second);
    }

    // 3. Keep 2-3 lanterns gently drifting down from the night sky
    const int falling_n = count_falling();
    if (falling_n < 3) {
        m_spawn_cooldown -= dt;
        if (m_spawn_cooldown <= 0.0) {
            Lantern nl = make_falling_lantern(false);
            nl.id = m_next_lantern_id++;
            m_lanterns.push_back(nl);
            m_spawn_cooldown = (falling_n == 0) ? 1.35 : 2.55;
        }
    }

    // 4. Placed extinguished lanterns emit occasional faint wisps briefly, skyline warms with lit lanterns
    const qreal target_glow = std::clamp(0.18 + static_cast<qreal>(count_lit_placed()) * 0.13, 0.18, 1.0);
    m_skyline_glow += (target_glow - m_skyline_glow) * 0.06;

    // 5. Update shatter glass shards, brass bits, and fading sparks
    for (int i = static_cast<int>(m_shatter.size()) - 1; i >= 0; --i) {
        ShatterPiece& sp = m_shatter[i];
        sp.vy += (sp.kind == 2 ? 0.06 : 0.19);
        sp.vx *= 0.985;
        sp.x += sp.vx;
        sp.y += sp.vy;
        sp.rot += sp.vrot;
        if (sp.y >= m_mosque.ground_y - 1.5 && sp.vy > 0.0) {
            sp.y = m_mosque.ground_y - 1.5;
            sp.vy = -sp.vy * 0.28;
            sp.vx *= 0.65;
            sp.vrot *= 0.6;
        }
        sp.life -= (sp.kind == 2 ? 0.036 : 0.022);
        if (sp.life <= 0.0) m_shatter.removeAt(i);
    }

    // 6. Update curling smoke wisps
    for (int i = static_cast<int>(m_smoke.size()) - 1; i >= 0; --i) {
        SmokeWisp& sm = m_smoke[i];
        sm.x += sm.vx + std::sin(m_time * 3.0 + sm.y * 0.1) * 0.16;
        sm.y += sm.vy;
        sm.radius += 0.12;
        sm.life -= 0.028;
        if (sm.life <= 0.0) m_smoke.removeAt(i);
    }

    // 7. Update glow rings & floating notes
    for (int i = static_cast<int>(m_rings.size()) - 1; i >= 0; --i) {
        m_rings[i].life -= 0.045;
        m_rings[i].radius += (m_rings[i].max_radius - m_rings[i].radius) * 0.18;
        if (m_rings[i].life <= 0.0) m_rings.removeAt(i);
    }
    for (int i = static_cast<int>(m_notes.size()) - 1; i >= 0; --i) {
        m_notes[i].y -= 0.42;
        m_notes[i].life -= 0.028;
        if (m_notes[i].life <= 0.0) m_notes.removeAt(i);
    }

    update();
}

void RamadanGameWidget::draw_lantern(QPainter& p, const Lantern& l) const {
    const bool lit = (!l.extinguished && l.flame > 0.02);
    const qreal flicker = lit
        ? (0.90 + 0.10 * std::sin(m_time * 9.5 + l.flicker_phase)
           - (l.flame < 0.75 ? 0.18 * std::abs(std::sin(m_time * 24.0 + l.flicker_phase)) : 0.0))
        : 0.0;
    const qreal glow_strength = lit ? std::clamp(l.flame * flicker, 0.05, 1.0) : 0.0;

    // Warm radial ambient lantern glow
    if (lit) {
        const qreal halo_r = 14.0 + 18.0 * glow_strength;
        const QColor glow_c = (l.hue_variant == 2)
            ? QColor(246, 174, 108, static_cast<int>(glow_strength * 115.0))
            : (l.hue_variant == 1
                ? QColor(252, 218, 128, static_cast<int>(glow_strength * 120.0))
                : QColor(250, 196, 94, static_cast<int>(glow_strength * 120.0)));
        QRadialGradient lg(QPointF(l.x, l.y), halo_r);
        lg.setColorAt(0.0, glow_c);
        lg.setColorAt(0.55, QColor(glow_c.red(), glow_c.green(), glow_c.blue(), glow_c.alpha() / 3));
        lg.setColorAt(1.0, QColor(glow_c.red(), glow_c.green(), glow_c.blue(), 0));
        p.setPen(Qt::NoPen);
        p.setBrush(lg);
        p.drawEllipse(QPointF(l.x, l.y), halo_r, halo_r);
    }

    p.save();
    p.translate(l.x, l.y);
    p.rotate(l.tilt * (180.0 / kPi));

    // Gentle grasp indicator around the hanging ring while held
    if (l.state == LanternState::Held) {
        QColor ring_c = lit ? QColor(252, 224, 148, 115) : QColor(156, 172, 196, 95);
        p.setPen(QPen(ring_c, 1.0, Qt::DotLine));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(QPointF(0.0, -11.8), 5.0, 5.0);
    }

    const QColor brass_hi = lit ? QColor("#DDB26A") : QColor("#7C6B56");
    const QColor brass_lo = lit ? QColor("#A97A3B") : QColor("#534638");

    // Top hanging ring
    p.setPen(QPen(brass_hi, 1.25));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(QPointF(0.0, -11.5), 2.1, 2.1);

    // Pointed dome cap
    QPainterPath cap;
    cap.moveTo(-6.2, -5.5);
    cap.quadTo(0.0, -10.8, 6.2, -5.5);
    cap.closeSubpath();
    p.setBrush(brass_hi);
    p.setPen(QPen(brass_lo, 0.8));
    p.drawPath(cap);

    // Glass body
    QPainterPath body;
    body.moveTo(-5.5, -5.5);
    body.lineTo(5.5, -5.5);
    body.lineTo(4.2, 8.2);
    body.lineTo(-4.2, 8.2);
    body.closeSubpath();

    if (lit) {
        const QColor base_glass = (l.hue_variant == 2) ? QColor("#F5B676")
                                : (l.hue_variant == 1 ? QColor("#FAE08E") : QColor("#F7CB6E"));
        const QColor dim_glass("#3A3533");
        const qreal mix = std::clamp(glow_strength, 0.0, 1.0);
        const QColor glass(
            static_cast<int>(dim_glass.red() + (base_glass.red() - dim_glass.red()) * mix),
            static_cast<int>(dim_glass.green() + (base_glass.green() - dim_glass.green()) * mix),
            static_cast<int>(dim_glass.blue() + (base_glass.blue() - dim_glass.blue()) * mix)
        );
        p.setBrush(glass);
        p.setPen(QPen(brass_lo, 1.1));
        p.drawPath(body);

        // Delicate brass vertical mullions
        p.setPen(QPen(QColor(156, 108, 46, 130), 0.75));
        p.drawLine(QPointF(-2.0, -5.2), QPointF(-1.5, 8.0));
        p.drawLine(QPointF(2.0, -5.2), QPointF(1.5, 8.0));

        // Inner teardrop candle flame (shrinks & bends as flame dims!)
        const qreal fh = 1.6 + 3.4 * glow_strength;
        const qreal fw = 0.9 + 1.4 * glow_strength;
        const qreal bend = std::clamp(-l.tilt * 3.5, -2.0, 2.0);
        QPainterPath flame_p;
        flame_p.moveTo(0.0, 5.2);
        flame_p.quadTo(-fw, 5.2 - fh * 0.45, bend, 5.2 - fh * 1.45);
        flame_p.quadTo(fw, 5.2 - fh * 0.45, 0.0, 5.2);
        flame_p.closeSubpath();
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(255, 248, 220, static_cast<int>(130.0 + glow_strength * 125.0)));
        p.drawPath(flame_p);
    }
    else {
        // Extinguished / unlit cold lantern
        p.setBrush(QColor("#1A2234"));
        p.setPen(QPen(brass_lo, 1.1));
        p.drawPath(body);

        // Cold glass moonlight reflection & dark wick
        p.setPen(QPen(QColor(136, 156, 188, 65), 0.8));
        p.drawLine(QPointF(-3.2, -4.0), QPointF(-2.5, 6.2));
        p.setPen(QPen(QColor("#3C465A"), 1.0));
        p.drawLine(QPointF(0.0, 5.4), QPointF(0.0, 2.6));
    }

    // Flat brass base pedestal (sits flush at +11.5)
    p.setPen(Qt::NoPen);
    p.setBrush(brass_lo);
    p.drawRoundedRect(QRectF(-5.4, 8.2, 10.8, 3.3), 1.2, 1.2);
    p.restore();
}

void RamadanGameWidget::paintEvent(QPaintEvent*) {
    const StudioTheme& t = theme_manager::instance().current();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    const qreal w = static_cast<qreal>(width());
    const qreal h = static_cast<qreal>(height());
    if (std::abs(m_mosque.w - w) > 0.5 || std::abs(m_mosque.h - h) > 0.5) {
        rebuild_mosque(w, h);
    }

    const QRectF bounds(0.5, 0.5, w - 1.0, h - 1.0);
    QPainterPath clip;
    clip.addRoundedRect(bounds, 10.0, 10.0);
    p.setClipPath(clip);

    // Midnight-indigo starry sky
    QLinearGradient sky(0.0, 0.0, 0.0, h);
    sky.setColorAt(0.0, QColor("#080D1C"));
    sky.setColorAt(0.58, QColor("#111B35"));
    sky.setColorAt(1.0, QColor("#1A2644"));
    p.fillRect(bounds, sky);

    // Warm horizon illumination driven by placed lit lanterns
    QRadialGradient horizon_glow(w * 0.5, m_mosque.ground_y + 4.0, w * 0.62);
    horizon_glow.setColorAt(0.0, QColor(246, 186, 88, static_cast<int>(m_skyline_glow * 105.0)));
    horizon_glow.setColorAt(0.55, QColor(226, 150, 70, static_cast<int>(m_skyline_glow * 40.0)));
    horizon_glow.setColorAt(1.0, QColor(226, 150, 70, 0));
    p.fillRect(bounds, horizon_glow);

    // Twinkling stars
    for (const Star& st : m_stars) {
        const qreal sx = st.nx * w;
        const qreal sy = st.ny * h;
        const qreal tw = 0.52 + 0.48 * std::sin(m_time * 2.1 + st.phase);
        QColor sc(248, 236, 204, static_cast<int>(tw * 205.0));
        if (st.sparkle) {
            p.setPen(QPen(sc, 1.0));
            const qreal r = st.size * 1.9;
            p.drawLine(QPointF(sx - r, sy), QPointF(sx + r, sy));
            p.drawLine(QPointF(sx, sy - r), QPointF(sx, sy + r));
        }
        else {
            p.setPen(Qt::NoPen);
            p.setBrush(sc);
            p.drawEllipse(QPointF(sx, sy), st.size, st.size);
        }
    }

    // Luminous golden crescent moon (positioned cleanly below the top-right instruction)
    const QPointF moon_c(w - 46.0, 56.0);
    QRadialGradient moon_halo(moon_c, 40.0);
    moon_halo.setColorAt(0.0, QColor(248, 214, 134, 74));
    moon_halo.setColorAt(0.55, QColor(244, 198, 108, 24));
    moon_halo.setColorAt(1.0, QColor(244, 198, 108, 0));
    p.setPen(Qt::NoPen);
    p.setBrush(moon_halo);
    p.drawEllipse(moon_c, 40.0, 40.0);

    QPainterPath moon_outer;
    moon_outer.addEllipse(moon_c, 14.5, 14.5);
    QPainterPath moon_cut;
    moon_cut.addEllipse(moon_c + QPointF(6.4, -3.8), 12.8, 12.8);
    p.setBrush(QColor("#F8DE96"));
    p.drawPath(moon_outer.subtracted(moon_cut));

    // Detailed Mosque Silhouette (drawn pixel-for-pixel from exact collision geometry!)
    p.setBrush(QColor("#0B1122"));
    p.setPen(QPen(QColor(244, 198, 114, static_cast<int>(38.0 + m_skyline_glow * 78.0)), 1.0));
    p.drawPath(m_mosque.silhouette);

    // Tiny golden crescent accents on dome finial & twin minaret spires
    const qreal cx = m_mosque.cx;
    const qreal gy = m_mosque.ground_y;
    const qreal s = m_mosque.scale;
    p.setPen(QPen(QColor(248, 212, 136, 190), 1.1));
    p.drawEllipse(QPointF(cx, gy - 82.0 * s), 2.0, 2.0);
    p.drawLine(QPointF(cx - 98.0 * s, gy - 100.0 * s), QPointF(cx - 98.0 * s, gy - 104.0 * s));
    p.drawLine(QPointF(cx + 98.0 * s, gy - 100.0 * s), QPointF(cx + 98.0 * s, gy - 104.0 * s));

    // Warm arched mosque windows illuminated by placed lit lanterns
    const int win_alpha = static_cast<int>(42.0 + m_skyline_glow * 200.0);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(250, 202, 110, win_alpha));
    const qreal main_wins[] = { -40.0, -20.0, 0.0, 20.0, 40.0 };
    for (qreal ox : main_wins) {
        const qreal wx = cx + ox * s;
        const qreal wy = gy - 15.0 * s;
        QPainterPath arch;
        arch.moveTo(wx - 3.6 * s, wy + 9.0 * s);
        arch.lineTo(wx - 3.6 * s, wy);
        arch.quadTo(wx, wy - 6.5 * s, wx + 3.6 * s, wy);
        arch.lineTo(wx + 3.6 * s, wy + 9.0 * s);
        arch.closeSubpath();
        p.drawPath(arch);
    }
    const qreal wing_wins[] = { -79.0, -66.0, 66.0, 79.0 };
    for (qreal ox : wing_wins) {
        const qreal wx = cx + ox * s;
        const qreal wy = gy - 11.0 * s;
        QPainterPath arch;
        arch.moveTo(wx - 2.6 * s, wy + 6.5 * s);
        arch.lineTo(wx - 2.6 * s, wy);
        arch.quadTo(wx, wy - 4.5 * s, wx + 2.6 * s, wy);
        arch.lineTo(wx + 2.6 * s, wy + 6.5 * s);
        arch.closeSubpath();
        p.drawPath(arch);
    }
    // Delicate minaret lantern slits
    p.setBrush(QColor(250, 206, 120, std::min(220, win_alpha + 20)));
    for (qreal side : { -98.0, 98.0 }) {
        p.drawRoundedRect(QRectF(cx + side * s - 1.3 * s, gy - 70.0 * s, 2.6 * s, 6.5 * s), 1.0, 1.0);
    }

    // Flat open stone courtyard ground strip along the bottom
    QLinearGradient floor_grad(0.0, gy, 0.0, h);
    floor_grad.setColorAt(0.0, QColor("#162038"));
    floor_grad.setColorAt(1.0, QColor("#0B1020"));
    p.setPen(Qt::NoPen);
    p.setBrush(floor_grad);
    p.drawRect(QRectF(0.0, gy, w, h - gy));

    p.setPen(QPen(QColor(196, 184, 158, 62), 1.0));
    p.drawLine(QPointF(0.0, gy), QPointF(w, gy));

    // Warm golden pools of light cast onto the courtyard beneath lit placed lanterns
    p.setPen(Qt::NoPen);
    for (const Lantern& l : m_lanterns) {
        if (l.state == LanternState::Placed && !l.extinguished && l.flame > 0.05) {
            QRadialGradient pool(QPointF(l.x, gy + 1.0), 28.0);
            pool.setColorAt(0.0, QColor(252, 206, 112, 92));
            pool.setColorAt(0.6, QColor(242, 174, 82, 28));
            pool.setColorAt(1.0, QColor(242, 174, 82, 0));
            p.setBrush(pool);
            p.drawEllipse(QPointF(l.x, gy + 1.0), 28.0, 7.0);
        }
    }

    // Subtle safe-ground landing pool directly below a held lantern when approaching open courtyard
    if (m_held_id != -1) {
        const int hidx = find_lantern_index(m_held_id);
        if (hidx >= 0) {
            const Lantern& hl = m_lanterns[hidx];
            const qreal rest_y = gy - kLanternHalfH;
            const qreal dist_to_ground = rest_y - hl.y;
            if (dist_to_ground >= -4.0 && dist_to_ground < 46.0) {
                const bool safe_spot = !collides_with_mosque(hl.x, rest_y, kLanternHitR);
                const qreal prox = 1.0 - std::clamp(dist_to_ground / 46.0, 0.0, 1.0);
                QColor guide_c = safe_spot
                    ? QColor(248, 212, 128, static_cast<int>(prox * 75.0))
                    : QColor(232, 98, 86, static_cast<int>(prox * 85.0));
                p.setBrush(guide_c);
                p.drawEllipse(QPointF(hl.x, gy + 0.5), 14.0, 3.5);
            }
        }
    }

    // Draw placed lanterns first, then falling lanterns, then held lantern on top
    for (const Lantern& l : m_lanterns) {
        if (l.state == LanternState::Placed) draw_lantern(p, l);
    }
    for (const Lantern& l : m_lanterns) {
        if (l.state == LanternState::Falling) draw_lantern(p, l);
    }
    if (m_held_id != -1) {
        const int hidx = find_lantern_index(m_held_id);
        if (hidx >= 0) draw_lantern(p, m_lanterns[hidx]);
    }

    // Smoke wisps from dimming or extinguished lanterns
    p.setPen(Qt::NoPen);
    for (const SmokeWisp& sm : m_smoke) {
        const qreal a = std::clamp(sm.life, 0.0, 1.0);
        p.setBrush(QColor(186, 198, 216, static_cast<int>(a * 115.0)));
        p.drawEllipse(QPointF(sm.x, sm.y), sm.radius, sm.radius);
    }

    // Shattered amber glass shards, brass frame bits, and fading sparks
    for (const ShatterPiece& sp : m_shatter) {
        const qreal a = std::clamp(sp.life, 0.0, 1.0);
        QColor c = sp.color;
        c.setAlpha(static_cast<int>(a * 240.0));
        if (sp.kind == 2) {
            p.setPen(Qt::NoPen);
            p.setBrush(c);
            p.drawEllipse(QPointF(sp.x, sp.y), sp.size, sp.size);
        }
        else if (sp.kind == 1) {
            p.save();
            p.translate(sp.x, sp.y);
            p.rotate(sp.rot * (180.0 / kPi));
            p.setPen(QPen(c, 1.4, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(-sp.size * 0.5, 0.0), QPointF(sp.size * 0.5, 0.0));
            p.restore();
        }
        else {
            p.save();
            p.translate(sp.x, sp.y);
            p.rotate(sp.rot * (180.0 / kPi));
            p.setPen(Qt::NoPen);
            p.setBrush(c);
            QPolygonF shard;
            shard << QPointF(0.0, -sp.size * 0.65)
                  << QPointF(sp.size * 0.45, sp.size * 0.15)
                  << QPointF(-sp.size * 0.35, sp.size * 0.55);
            p.drawPolygon(shard);
            p.restore();
        }
    }

    // Glow / shatter rings
    p.setBrush(Qt::NoBrush);
    for (const GlowRing& r : m_rings) {
        QColor c = r.color;
        c.setAlpha(static_cast<int>(std::clamp(r.life, 0.0, 1.0) * 185.0));
        p.setPen(QPen(c, 1.3));
        p.drawEllipse(QPointF(r.x, r.y), r.radius, r.radius);
    }

    // Subtle floating status notes ("Flame out", "Too hard", "Hit mosque", etc.)
    QFont nf = font();
    nf.setPixelSize(10);
    nf.setWeight(QFont::DemiBold);
    p.setFont(nf);
    for (const FloatNote& n : m_notes) {
        QColor c = n.color;
        c.setAlpha(static_cast<int>(std::clamp(n.life, 0.0, 1.0) * 225.0));
        p.setPen(c);
        p.drawText(QRectF(n.x - 44.0, n.y - 8.0, 88.0, 16.0), Qt::AlignCenter, n.text);
    }

    // Minimal HUD top-left (auto-sized pill)
    QFont hf("Cascadia Mono", 9);
    hf.setPixelSize(10);
    hf.setWeight(QFont::DemiBold);
    p.setFont(hf);

    const QString hud_text = QString("Lit: %1 · Broken: %2")
        .arg(count_lit_placed())
        .arg(m_broken);
    const QFontMetrics hfm(hf);
    const qreal pill_w = static_cast<qreal>(hfm.horizontalAdvance(hud_text)) + 20.0;
    const QRectF hud_pill(12.0, 10.0, pill_w, 22.0);
    p.setBrush(QColor(10, 15, 30, 172));
    p.setPen(QPen(QColor(246, 214, 142, 62), 1.0));
    p.drawRoundedRect(hud_pill, 6.0, 6.0);
    p.setPen(QColor("#F7E5B8"));
    p.drawText(hud_pill, Qt::AlignCenter, hud_text);

    // Subtle top-right instruction
    QFont tipf = font();
    tipf.setPixelSize(10);
    p.setFont(tipf);
    p.setPen(QColor(224, 216, 200, 175));
    p.drawText(QRectF(hud_pill.right() + 10.0, 10.0, std::max(10.0, w - hud_pill.right() - 22.0), 22.0),
               Qt::AlignRight | Qt::AlignVCenter,
               "Catch gently & place on ground · Slow hands keep the flame lit");

    // Outer crisp frame
    p.setClipping(false);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(t.border_strong, 1.0));
    p.drawRoundedRect(bounds, 10.0, 10.0);
}

// ==========================================================
// settings_dialog
// ==========================================================
settings_dialog::settings_dialog(QWidget* parent, ai_backend* backend, int initial_tab)
    : QDialog(parent), m_backend(backend) {
    setWindowTitle("Axis Studio — Settings");
    setMinimumSize(880, 600);
    resize(980, 680);
    setWindowFlag(Qt::WindowMaximizeButtonHint, true);

    build_ui(initial_tab);
    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() { apply_theme(); });
    apply_theme();
}

void settings_dialog::build_ui(int initial_tab) {
    auto* root = new QHBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // === LEFT SIDEBAR ===
    auto* side = new QFrame(this);
    side->setObjectName("SetSidebar");
    side->setFixedWidth(218);
    auto* sl = new QVBoxLayout(side);
    sl->setContentsMargins(14, 20, 14, 16);
    sl->setSpacing(5);

    auto* heading = new QLabel("SETTINGS", side);
    heading->setObjectName("SetKicker");
    sl->addWidget(heading);
    sl->addSpacing(6);

    m_nav_group = new QButtonGroup(this);
    m_nav_group->setExclusive(true);

    struct NavItem { const char* name; const char* icon; };
    const NavItem navs[] = {
        { "Appearance",          "palette" },
        { "Models",              "gpu" },
        { "Redraw",              "sliders" },
        { "Translation",         "translate" },
        { "Export",              "export" },
        { "Shortcuts && Games",  "command" }
    };

    for (int i = 0; i < 6; ++i) {
        auto* b = new QPushButton("  " + QString(navs[i].name), side);
        b->setObjectName("SetNavBtn");
        b->setProperty("iconName", QString(navs[i].icon));
        b->setCheckable(true);
        b->setFixedHeight(34);
        b->setCursor(Qt::PointingHandCursor);
        m_nav_group->addButton(b, i);
        m_nav_btns.push_back(b);
        sl->addWidget(b);
    }

    sl->addStretch(1);

    // Muted version label above Save/Reset (3 clicks unlocks secret Advanced Options tab)
    m_btn_version = new QPushButton("v4.1.0", side);
    m_btn_version->setObjectName("SetVersionLabel");
    m_btn_version->setFlat(true);
    m_btn_version->setFocusPolicy(Qt::NoFocus);
    m_btn_version->setFixedHeight(22);
    connect(m_btn_version, &QPushButton::clicked, this, [this]() {
        if (m_advanced_unlocked) return;
        if (++m_version_clicks >= 3) {
            reveal_advanced_tab(true);
        }
    });
    sl->addWidget(m_btn_version, 0, Qt::AlignLeft);

    // Hidden animated container that slides open the 7th tab directly beneath v2.0.0
    m_adv_slot = new QWidget(side);
    m_adv_slot->setMinimumHeight(0);
    m_adv_slot->setMaximumHeight(0);
    m_adv_slot->setVisible(false);
    auto* adv_lay = new QVBoxLayout(m_adv_slot);
    adv_lay->setContentsMargins(0, 2, 0, 4);
    adv_lay->setSpacing(0);

    m_btn_advanced = new QPushButton("  Advanced Options", m_adv_slot);
    m_btn_advanced->setObjectName("SetNavBtn");
    m_btn_advanced->setProperty("iconName", QString("shield"));
    m_btn_advanced->setCheckable(true);
    m_btn_advanced->setFixedHeight(34);
    m_btn_advanced->setCursor(Qt::PointingHandCursor);
    m_nav_group->addButton(m_btn_advanced, 6);
    m_nav_btns.push_back(m_btn_advanced);
    adv_lay->addWidget(m_btn_advanced);
    sl->addWidget(m_adv_slot);

    sl->addSpacing(4);

    // Action buttons (flat elevated, subtle 1px border)
    auto* act_row = new QHBoxLayout();
    act_row->setSpacing(6);
    auto* btn_save = new QPushButton("Save", side);
    btn_save->setObjectName("SetPrimaryBtn");
    btn_save->setFixedHeight(32);
    btn_save->setCursor(Qt::PointingHandCursor);
    connect(btn_save, &QPushButton::clicked, this, [this]() {
        config_mgr::instance().save();
        emit settings_applied();
    });

    auto* btn_reset = new QPushButton("Reset", side);
    btn_reset->setObjectName("SetGhostBtn");
    btn_reset->setFixedHeight(32);
    btn_reset->setCursor(Qt::PointingHandCursor);
    connect(btn_reset, &QPushButton::clicked, this, [this]() {
        if (QMessageBox::question(this, "Reset Preferences",
                "Restore all studio settings and shortcuts to defaults?\nYour export folders remain untouched.")
            == QMessageBox::Yes) {
            config_mgr::instance().reset_to_defaults();
            theme_manager::instance().set_theme(config_mgr::instance().get_settings().theme_id);
            if (m_backend) m_backend->apply_hardware_settings();
            reload_all_controls();
            emit shortcuts_changed();
            emit settings_applied();
        }
    });
    act_row->addWidget(btn_save, 1);
    act_row->addWidget(btn_reset, 1);
    sl->addLayout(act_row);

    auto* btn_close = new QPushButton("Close", side);
    btn_close->setObjectName("SetGhostBtn");
    btn_close->setFixedHeight(32);
    btn_close->setCursor(Qt::PointingHandCursor);
    connect(btn_close, &QPushButton::clicked, this, &QDialog::accept);
    sl->addWidget(btn_close);

    root->addWidget(side);

    // === RIGHT CONTENT STACK ===
    m_stack = new QStackedWidget(this);
    m_stack->addWidget(make_scroll_wrap(create_appearance_page()));
    m_stack->addWidget(make_scroll_wrap(create_models_page()));
    m_stack->addWidget(make_scroll_wrap(create_redraw_page()));
    m_stack->addWidget(make_scroll_wrap(create_translation_page()));
    m_stack->addWidget(make_scroll_wrap(create_export_page()));
    auto* sc_wrap = qobject_cast<QScrollArea*>(make_scroll_wrap(create_shortcuts_games_page()));
    m_shortcuts_page_scroll = sc_wrap;
    m_stack->addWidget(sc_wrap);
    m_stack->addWidget(make_scroll_wrap(create_advanced_page()));
    root->addWidget(m_stack, 1);

    connect(m_nav_group, &QButtonGroup::idClicked, this, [this](int id) {
        if (id >= 0 && id < m_stack->count()) {
            m_stack->setCurrentIndex(id);
        }
    });

    if (initial_tab == 6) {
        unlock_advanced_and_show();
    }
    else {
        const int tab = qBound(0, initial_tab, 5);
        m_nav_btns[tab]->setChecked(true);
        m_stack->setCurrentIndex(tab);
    }
}

void settings_dialog::reveal_advanced_tab(bool animate) {
    m_advanced_unlocked = true;
    m_adv_slot->setVisible(true);
    if (animate) {
        auto* anim = new QPropertyAnimation(m_adv_slot, "maximumHeight", this);
        anim->setDuration(240);
        anim->setEasingCurve(QEasingCurve::OutCubic);
        anim->setStartValue(m_adv_slot->maximumHeight());
        anim->setEndValue(40);
        anim->start(QAbstractAnimation::DeleteWhenStopped);
    }
    else {
        m_adv_slot->setMaximumHeight(40);
    }
}

void settings_dialog::unlock_advanced_and_show() {
    reveal_advanced_tab(false);
    if (m_btn_advanced) m_btn_advanced->setChecked(true);
    if (m_stack) m_stack->setCurrentIndex(6);
}

void settings_dialog::select_mini_game(int index) {
    const int idx = std::clamp(index, 0, 1);
    if (m_game_switcher) m_game_switcher->set_index(idx, false);
    if (m_game_stack) m_game_stack->setCurrentIndex(idx);
    if (m_btn_gust) m_btn_gust->setVisible(idx == 0);
    if (m_shortcuts_page_scroll && m_game_card) {
        m_shortcuts_page_scroll->ensureWidgetVisible(m_game_card, 0, 16);
    }
}

QWidget* settings_dialog::make_scroll_wrap(QWidget* inner) {
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(inner);
    return scroll;
}

QWidget* settings_dialog::make_toggle_row(const QString& title, const QString& desc, bool init, toggle_switch*& out_tog, QWidget* parent) {
    auto* row = new QWidget(parent);
    auto* hl = new QHBoxLayout(row);
    hl->setContentsMargins(0, 3, 0, 3);
    hl->setSpacing(12);
    auto* vl = new QVBoxLayout();
    vl->setSpacing(2);
    auto* tl = new QLabel(title, row);
    tl->setObjectName("SetRowTitle");
    vl->addWidget(tl);
    if (!desc.isEmpty()) {
        auto* dl = new QLabel(desc, row);
        dl->setObjectName("SetMuted");
        dl->setWordWrap(true);
        vl->addWidget(dl);
    }
    out_tog = new toggle_switch(init, row);
    hl->addLayout(vl, 1);
    hl->addWidget(out_tog, 0, Qt::AlignVCenter);
    return row;
}

// ------------------------------------------------------------------ 1. Appearance
QWidget* settings_dialog::create_appearance_page() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(28, 24, 28, 24);
    lay->setSpacing(16);

    auto* h = new QLabel("Appearance", page);
    h->setObjectName("SetHeading");
    lay->addWidget(h);

    auto* grid = new QGridLayout();
    grid->setSpacing(12);

    const auto& all_themes = theme_manager::instance().themes();
    for (int i = 0; i < all_themes.size(); ++i) {
        const StudioTheme& th = all_themes[i];
        auto* card = new QPushButton(page);
        card->setObjectName("ThemePickCard");
        card->setFixedHeight(98);
        card->setCursor(Qt::PointingHandCursor);

        auto* cl = new QVBoxLayout(card);
        cl->setContentsMargins(14, 12, 14, 12);
        cl->setSpacing(6);

        // Calm swatch strip
        auto* sw_row = new QHBoxLayout();
        sw_row->setSpacing(6);
        for (const QColor& c : { th.canvas_bg, th.bg_surface, th.bg_elevated, th.accent_redraw, th.accent_export }) {
            auto* dot = new QLabel(card);
            dot->setFixedSize(16, 16);
            dot->setAttribute(Qt::WA_TransparentForMouseEvents, true);
            dot->setStyleSheet(QString("background: %1; border: 1px solid %2; border-radius: 4px;")
                .arg(c.name(), th.border_strong.name()));
            sw_row->addWidget(dot);
        }
        sw_row->addStretch();
        cl->addLayout(sw_row);

        auto* n = new QLabel(th.name, card);
        n->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        n->setStyleSheet(QString("color: %1; font-size: 13px; font-weight: 600; background: transparent;").arg(th.text_primary.name()));
        cl->addWidget(n);

        auto* d = new QLabel(th.tagline, card);
        d->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        d->setWordWrap(true);
        d->setStyleSheet(QString("color: %1; font-size: 11px; background: transparent;").arg(th.text_secondary.name()));
        cl->addWidget(d);

        const QString tid = th.id;
        connect(card, &QPushButton::clicked, this, [this, tid]() {
            theme_manager::instance().set_theme(tid);
            AppSettings s = config_mgr::instance().get_settings();
            s.theme_id = tid;
            config_mgr::instance().update_settings(s);
            emit settings_applied();
        });

        m_theme_cards.push_back({ th.id, card });
        grid->addWidget(card, i / 2, i % 2);
    }
    lay->addLayout(grid);

    const AppSettings s = config_mgr::instance().get_settings();
    auto* opt_card = new QFrame(page);
    opt_card->setObjectName("SetCard");
    auto* ol = new QVBoxLayout(opt_card);
    ol->setContentsMargins(16, 12, 16, 12);
    ol->addWidget(make_toggle_row(
        "Screentone Canvas Grid",
        "Show a subtle halftone dot matrix behind pages.",
        s.canvas_screentone_grid, m_tog_screentone, opt_card));
    connect(m_tog_screentone, &toggle_switch::toggled, this, [this](bool on) {
        AppSettings st = config_mgr::instance().get_settings();
        st.canvas_screentone_grid = on;
        config_mgr::instance().update_settings(st);
        emit settings_applied();
    });
    lay->addWidget(opt_card);

    lay->addStretch();
    return page;
}

// ------------------------------------------------------------------ 2. Models
QWidget* settings_dialog::create_models_page() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(28, 24, 28, 24);
    lay->setSpacing(14);

    auto* h = new QLabel("Models", page);
    h->setObjectName("SetHeading");
    lay->addWidget(h);

    const ComputeDevice gpu = system_scanner::get_best_device();
    const AppSettings s = config_mgr::instance().get_settings();

    // Compact Hardware Card
    auto* hw = new QFrame(page);
    hw->setObjectName("SetCard");
    auto* hwl = new QVBoxLayout(hw);
    hwl->setContentsMargins(16, 12, 16, 12);
    hwl->setSpacing(8);

    auto add_spec = [&](const QString& k, const QString& v) -> QLabel* {
        auto* r = new QHBoxLayout();
        auto* kl = new QLabel(k, hw); kl->setObjectName("SetMuted");
        auto* vl = new QLabel(v, hw); vl->setObjectName("SetMonoVal");
        r->addWidget(kl);
        r->addStretch();
        r->addWidget(vl);
        hwl->addLayout(r);
        return vl;
    };
    add_spec("Detected GPU", gpu.name);
    add_spec("Dedicated VRAM", gpu.get_vram_string());
    m_lbl_active_runtime = add_spec("Active Runtime", QStringLiteral("Detecting..."));

    hwl->addWidget(make_divider(hw));

    // Hardware Vendor selector (exact 3 options)
    auto* vrow = new QHBoxLayout();
    auto* vl = new QLabel("Hardware Vendor", hw);
    vl->setObjectName("SetRowTitle");
    m_combo_vendor = new QComboBox(hw);
    m_combo_vendor->addItems({
        "NVIDIA (TensorRT-RTX)",
        "AMD (Coming Soon)",
        "Intel / CPU (OpenVINO)"
    });
    const int init_vendor = (m_backend && m_backend->status().is_openvino)
        ? 2
        : std::clamp(s.gpu_vendor, 0, 2);
    m_combo_vendor->setCurrentIndex(init_vendor);
    m_combo_vendor->setFixedWidth(232);
    connect(m_combo_vendor, &QComboBox::currentIndexChanged, this, [this](int idx) {
        AppSettings st = config_mgr::instance().get_settings();
        st.gpu_vendor = std::clamp(idx, 0, 2);
        config_mgr::instance().update_settings(st);
        if (m_backend) m_backend->apply_hardware_settings();
        update_intel_visibility();
        refresh_model_status(true);
        emit settings_applied();
    });
    vrow->addWidget(vl, 1);
    vrow->addWidget(m_combo_vendor);
    hwl->addLayout(vrow);

    // Secondary OpenVINO Device row (visible only when Intel / CPU OpenVINO is selected)
    m_intel_device_row = new QWidget(hw);
    auto* irow = new QHBoxLayout(m_intel_device_row);
    irow->setContentsMargins(0, 0, 0, 0);
    auto* il = new QLabel("OpenVINO Device", m_intel_device_row);
    il->setObjectName("SetRowTitle");
    m_combo_intel_device = new QComboBox(m_intel_device_row);
    m_combo_intel_device->addItems({
        "Auto GPU (Arc / iGPU)",
        "Intel iGPU",
        "CPU (Intel / AMD AVX2)"
    });
    m_combo_intel_device->setCurrentIndex(std::clamp(s.intel_device, 0, 2));
    m_combo_intel_device->setFixedWidth(232);
    connect(m_combo_intel_device, &QComboBox::currentIndexChanged, this, [this](int idx) {
        AppSettings st = config_mgr::instance().get_settings();
        st.intel_device = std::clamp(idx, 0, 2);
        config_mgr::instance().update_settings(st);
        if (m_backend) m_backend->apply_hardware_settings();
        update_intel_visibility();
        refresh_model_status(true);
        emit settings_applied();
    });
    irow->addWidget(il, 1);
    irow->addWidget(m_combo_intel_device);
    hwl->addWidget(m_intel_device_row);

    hwl->addWidget(make_divider(hw));

    // Active Model Pack selector + Setup Wizard launcher
    auto* pack_row = new QHBoxLayout();
    pack_row->setSpacing(8);
    auto* pack_lbl = new QLabel("Active Model Pack", hw);
    pack_lbl->setObjectName("SetRowTitle");

    m_combo_model_pack = new QComboBox(hw);
    m_combo_model_pack->addItem("Cleaning Set (4 models)", 1);
    m_combo_model_pack->addItem("Detecting & Cleaning Set (8 models)", 2);
    m_combo_model_pack->addItem("Full Scanlation Set (10 models)", 3);
    const int pack_idx = m_combo_model_pack->findData(std::clamp(s.selected_model_pack, 1, 3));
    if (pack_idx >= 0) m_combo_model_pack->setCurrentIndex(pack_idx);
    m_combo_model_pack->setFixedWidth(232);
    connect(m_combo_model_pack, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (idx < 0) return;
        AppSettings st = config_mgr::instance().get_settings();
        st.selected_model_pack = std::clamp(m_combo_model_pack->itemData(idx).toInt(), 1, 3);
        config_mgr::instance().update_settings(st);
        emit settings_applied();
    });

    auto* btn_wizard = new QPushButton("Setup Wizard...", hw);
    btn_wizard->setObjectName("SetGhostBtn");
    btn_wizard->setFixedHeight(30);
    btn_wizard->setCursor(Qt::PointingHandCursor);
    connect(btn_wizard, &QPushButton::clicked, this, [this]() {
        model_setup_dialog wiz(model_setup_dialog::Mode::FirstRunSetup, m_backend, this);
        connect(&wiz, &model_setup_dialog::download_requested, this, &settings_dialog::download_models_requested);
        if (wiz.exec() == QDialog::Accepted) {
            const AppSettings st = config_mgr::instance().get_settings();
            if (m_combo_vendor) {
                const QSignalBlocker blk(m_combo_vendor);
                m_combo_vendor->setCurrentIndex(std::clamp(st.gpu_vendor, 0, 2));
            }
            if (m_combo_intel_device) {
                const QSignalBlocker blk(m_combo_intel_device);
                m_combo_intel_device->setCurrentIndex(std::clamp(st.intel_device, 0, 2));
            }
            if (m_combo_model_pack) {
                const QSignalBlocker blk(m_combo_model_pack);
                const int pi = m_combo_model_pack->findData(std::clamp(st.selected_model_pack, 1, 3));
                if (pi >= 0) m_combo_model_pack->setCurrentIndex(pi);
            }
            update_intel_visibility();
            refresh_model_status(true);
            emit settings_applied();
        }
    });

    pack_row->addWidget(pack_lbl, 1);
    pack_row->addWidget(m_combo_model_pack);
    pack_row->addWidget(btn_wizard);
    hwl->addLayout(pack_row);

    hwl->addWidget(make_divider(hw));

    // Scan Models bar
    auto* scan_row = new QHBoxLayout();
    scan_row->setSpacing(8);
    m_lbl_models_summary = new QLabel("0 of 10 models found", hw);
    m_lbl_models_summary->setObjectName("SetMuted");

    m_btn_download_models = new QPushButton("Download Models", hw);
    m_btn_download_models->setObjectName("SetGhostBtn");
    m_btn_download_models->setFixedHeight(30);
    m_btn_download_models->setCursor(Qt::PointingHandCursor);
    connect(m_btn_download_models, &QPushButton::clicked, this, [this]() {
        const DetectedGpuArch arch = model_setup_dialog::detect_gpu_and_models_dir(m_backend);
        if (arch.can_download()) {
            int active_pack = std::clamp(config_mgr::instance().get_settings().selected_model_pack, 1, 3);
            if (m_combo_model_pack && m_combo_model_pack->currentIndex() >= 0) {
                active_pack = std::clamp(m_combo_model_pack->currentData().toInt(), 1, 3);
            }
            emit download_models_requested(active_pack, arch.sm_folder, arch.arch_label, arch.models_dir);
            return;
        }
        QDesktopServices::openUrl(QUrl(model_setup_dialog::huggingface_download_url(arch.sm_folder)));
    });

    auto* btn_scan = new QPushButton("Scan Models", hw);
    btn_scan->setObjectName("SetGhostBtn");
    btn_scan->setFixedSize(110, 30);
    btn_scan->setCursor(Qt::PointingHandCursor);
    connect(btn_scan, &QPushButton::clicked, this, [this]() {
        refresh_model_status(true);
    });
    scan_row->addWidget(m_lbl_models_summary, 1);
    scan_row->addWidget(m_btn_download_models);
    scan_row->addWidget(btn_scan);
    hwl->addLayout(scan_row);

    lay->addWidget(hw);

    // Model Availability List (all 10 individual models, dynamically populated)
    auto* kicker = new QLabel("MODEL AVAILABILITY", page);
    kicker->setObjectName("SetKicker");
    lay->addWidget(kicker);

    auto* list_card = new QFrame(page);
    list_card->setObjectName("SetCard");
    m_models_list_layout = new QVBoxLayout(list_card);
    m_models_list_layout->setContentsMargins(16, 10, 16, 10);
    m_models_list_layout->setSpacing(0);

    lay->addWidget(list_card);
    lay->addStretch();

    update_intel_visibility();
    refresh_model_status(false);
    return page;
}

void settings_dialog::update_intel_visibility() {
    if (!m_intel_device_row || !m_combo_vendor) return;
    m_intel_device_row->setVisible(m_combo_vendor->currentIndex() == 2);
}

void settings_dialog::refresh_model_status(bool run_scan) {
    if (!m_models_list_layout) return;

    BackendStatus st;
    const BackendStatus* st_ptr = nullptr;
    if (m_backend) {
        st = run_scan ? m_backend->refresh_models() : m_backend->status();
        st_ptr = &st;
    }

    const DetectedGpuArch arch = model_setup_dialog::detect_gpu_and_models_dir(m_backend);

    if (m_lbl_active_runtime) {
        const QString dot = QString(QChar(0x00B7));
        QString rt_text;
        if (!arch.supported_nvidia && !arch.is_openvino) {
            rt_text = arch.arch_label;
        }
        else if (m_backend && !st.runtime_name.trimmed().isEmpty() && (st.is_openvino == arch.is_openvino)) {
            const QString rt = st.runtime_name.trimmed();
            const QString dev = st.active_device_name.trimmed();
            rt_text = QString("%1 %2 %3").arg(rt, dot, dev.isEmpty() ? arch.gpu_name : dev);
        }
        else if (arch.is_openvino) {
            rt_text = QString("OpenVINO %1 %2").arg(dot, arch.gpu_name);
        }
        else {
            rt_text = QString("TensorRT-RTX %1 %2").arg(dot, arch.gpu_name);
        }
        m_lbl_active_runtime->setText(rt_text);
        m_lbl_active_runtime->setToolTip(rt_text);
    }

    if (m_btn_download_models) {
        m_btn_download_models->setToolTip(arch.can_download()
            ? QString("Download %1 %2 automatically in the background from Hugging Face")
                  .arg(arch.arch_label, arch.is_openvino ? QStringLiteral("models") : QStringLiteral("engines"))
            : model_setup_dialog::huggingface_download_url(arch.sm_folder));
    }

    // Clear existing rows cleanly
    while (QLayoutItem* item = m_models_list_layout->takeAt(0)) {
        if (QWidget* w = item->widget()) w->deleteLater();
        delete item;
    }

    struct DisplayModelRow {
        QString title;
        QString subtitle;
        bool available = false;
    };
    QVector<DisplayModelRow> rows;

    // Prefer all 10 individual slots directly from m_backend->status().models when matching
    // the active backend; otherwise fall back cleanly to the canonical 10-model catalog scanned on disk.
    if (m_backend && st.models.size() >= 10 && (st.is_openvino == arch.is_openvino)
        && (arch.supported_nvidia || arch.is_openvino)) {
        rows.reserve(static_cast<int>(st.models.size()));
        for (const ModelSlotInfo& m : st.models) {
            rows.push_back({ m.role, m.description, m.available });
        }
    }
    else {
        const auto& catalog = model_setup_dialog::catalog_for_folder(arch.sm_folder);
        rows.reserve(catalog.size());
        for (const ModelCatalogEntry& e : catalog) {
            const bool found = model_setup_dialog::is_model_available(e, arch, st_ptr);
            rows.push_back({ e.role, e.filename, found });
        }
    }

    QWidget* list_parent = m_models_list_layout->parentWidget();
    int found_count = 0;
    for (int i = 0; i < rows.size(); ++i) {
        if (i > 0) m_models_list_layout->addWidget(make_divider(list_parent));

        const DisplayModelRow& r = rows[i];
        if (r.available) ++found_count;

        auto* row = new QWidget(list_parent);
        auto* rl = new QHBoxLayout(row);
        rl->setContentsMargins(0, 5, 0, 5);
        rl->setSpacing(10);

        auto* name_lbl = new QLabel(r.title, row);
        name_lbl->setObjectName("SetRowTitle");

        auto* pill = new QLabel(r.available ? "Found" : "Missing", row);
        pill->setObjectName(r.available ? "ModelPillFound" : "ModelPillMissing");
        pill->setAlignment(Qt::AlignCenter);
        pill->setFixedSize(68, 22);

        rl->addWidget(name_lbl, 1);
        rl->addWidget(pill, 0, Qt::AlignVCenter);
        m_models_list_layout->addWidget(row);
    }

    if (m_lbl_models_summary) {
        m_lbl_models_summary->setText(QString("%1 of %2 models found").arg(found_count).arg(rows.size()));
    }
}

// ------------------------------------------------------------------ 3. Redraw
QWidget* settings_dialog::create_redraw_page() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(28, 24, 28, 24);
    lay->setSpacing(14);

    auto* h = new QLabel("Redraw", page);
    h->setObjectName("SetHeading");
    lay->addWidget(h);

    const AppSettings s = config_mgr::instance().get_settings();
    auto* card = new QFrame(page);
    card->setObjectName("SetCard");
    auto* cl = new QVBoxLayout(card);
    cl->setContentsMargins(16, 14, 16, 14);
    cl->setSpacing(12);

    // 1. Include SFX toggle
    const bool include_sfx = s.clean_sfx && s.sfx_mode > 0;
    m_last_active_sfx_mode = (s.sfx_mode == 1) ? 1 : 2;
    cl->addWidget(make_toggle_row("Include SFX", QString(), include_sfx, m_tog_include_sfx, card));
    connect(m_tog_include_sfx, &toggle_switch::toggled, this, [this](bool on) {
        AppSettings st = config_mgr::instance().get_settings();
        if (on) {
            const int mode = (m_last_active_sfx_mode == 1) ? 1 : 2;
            st.sfx_mode = mode;
            st.clean_sfx = true;
            st.typeset_sfx = (mode == 2);
            if (m_combo_sfx_mode) {
                const QSignalBlocker blk(m_combo_sfx_mode);
                m_combo_sfx_mode->setCurrentIndex(mode == 1 ? 0 : 1);
            }
        }
        else {
            if (st.sfx_mode == 1 || st.sfx_mode == 2) {
                m_last_active_sfx_mode = st.sfx_mode;
            }
            st.sfx_mode = 0;
            st.clean_sfx = false;
            st.typeset_sfx = false;
        }
        config_mgr::instance().update_settings(st);
        update_sfx_visibility();
        emit settings_applied();
    });

    // 2. SFX Mode selector (visible only when Include SFX is ON)
    m_sfx_mode_row = new QWidget(card);
    auto* sfx_row = new QHBoxLayout(m_sfx_mode_row);
    sfx_row->setContentsMargins(0, 0, 0, 0);
    auto* sl = new QLabel("SFX Mode", m_sfx_mode_row);
    sl->setObjectName("SetRowTitle");
    m_combo_sfx_mode = new QComboBox(m_sfx_mode_row);
    m_combo_sfx_mode->addItems({ "Just Clean", "Clean & Typeset" });
    m_combo_sfx_mode->setCurrentIndex(m_last_active_sfx_mode == 1 ? 0 : 1);
    m_combo_sfx_mode->setFixedWidth(180);
    connect(m_combo_sfx_mode, &QComboBox::currentIndexChanged, this, [this](int idx) {
        const int mode = (idx == 0) ? 1 : 2;
        m_last_active_sfx_mode = mode;
        if (m_tog_include_sfx && m_tog_include_sfx->is_checked()) {
            AppSettings st = config_mgr::instance().get_settings();
            st.sfx_mode = mode;
            st.clean_sfx = true;
            st.typeset_sfx = (mode == 2);
            config_mgr::instance().update_settings(st);
            emit settings_applied();
        }
    });
    sfx_row->addWidget(sl, 1);
    sfx_row->addWidget(m_combo_sfx_mode);
    cl->addWidget(m_sfx_mode_row);

    cl->addWidget(make_divider(card));

    // 3. Remove Watermarks toggle
    cl->addWidget(make_toggle_row("Remove Watermarks", QString(), s.remove_watermarks, m_tog_watermarks, card));
    connect(m_tog_watermarks, &toggle_switch::toggled, this, [this](bool on) {
        AppSettings st = config_mgr::instance().get_settings();
        st.remove_watermarks = on;
        config_mgr::instance().update_settings(st);
        emit settings_applied();
    });

    lay->addWidget(card);
    lay->addStretch();

    update_sfx_visibility();
    return page;
}

void settings_dialog::update_sfx_visibility() {
    if (!m_sfx_mode_row || !m_tog_include_sfx) return;
    m_sfx_mode_row->setVisible(m_tog_include_sfx->is_checked());
}

// ------------------------------------------------------------------ 4. Translation
QWidget* settings_dialog::create_translation_page() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(28, 24, 28, 24);
    lay->setSpacing(14);

    auto* h = new QLabel("Translation", page);
    h->setObjectName("SetHeading");
    lay->addWidget(h);

    const AppSettings s = config_mgr::instance().get_settings();
    auto* card = new QFrame(page);
    card->setObjectName("SetCard");
    auto* cl = new QVBoxLayout(card);
    cl->setContentsMargins(16, 14, 16, 14);
    cl->setSpacing(12);

    auto* prow = new QHBoxLayout();
    auto* pl = new QLabel("Provider", card);
    pl->setObjectName("SetRowTitle");
    m_combo_trans_provider = new QComboBox(card);
    m_combo_trans_provider->addItems({
        "Google Translate",
        "Exclude (Placeholder)",
        "Local Model"
    });
    m_combo_trans_provider->setCurrentIndex(std::clamp(s.trans_provider, 0, 2));
    m_combo_trans_provider->setFixedWidth(232);
    connect(m_combo_trans_provider, &QComboBox::currentIndexChanged, this, [this](int idx) {
        AppSettings st = config_mgr::instance().get_settings();
        st.trans_provider = std::clamp(idx, 0, 2);
        config_mgr::instance().update_settings(st);
        refresh_model_status(false);
        emit settings_applied();
    });
    prow->addWidget(pl, 1);
    prow->addWidget(m_combo_trans_provider);
    cl->addLayout(prow);

    lay->addWidget(card);
    lay->addStretch();
    return page;
}

// ------------------------------------------------------------------ 5. Export
QWidget* settings_dialog::create_export_page() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(28, 24, 28, 24);
    lay->setSpacing(14);

    auto* h = new QLabel("Export", page);
    h->setObjectName("SetHeading");
    lay->addWidget(h);

    const AppSettings s = config_mgr::instance().get_settings();
    auto* card = new QFrame(page);
    card->setObjectName("SetCard");
    auto* cl = new QVBoxLayout(card);
    cl->setContentsMargins(16, 14, 16, 14);
    cl->setSpacing(12);

    auto* frow = new QHBoxLayout();
    auto* fl = new QLabel("Default Format", card);
    fl->setObjectName("SetRowTitle");
    m_combo_export_fmt = new QComboBox(card);
    m_combo_export_fmt->addItems({ "JPG", "PNG", "WEBP", "PSD (Layered)" });
    m_combo_export_fmt->setCurrentIndex(std::clamp(s.export_format_idx, 0, 3));
    m_combo_export_fmt->setFixedWidth(210);
    connect(m_combo_export_fmt, &QComboBox::currentIndexChanged, this, [this](int idx) {
        AppSettings st = config_mgr::instance().get_settings();
        st.export_format_idx = idx;
        st.wiz_batch_format_idx = idx;
        config_mgr::instance().update_settings(st);
        update_export_visibility();
        emit settings_applied();
    });
    frow->addWidget(fl, 1);
    frow->addWidget(m_combo_export_fmt);
    cl->addLayout(frow);

    // Quality slider (visible only for JPG or PSD)
    m_quality_row = new QWidget(card);
    auto* qrow = new QHBoxLayout(m_quality_row);
    qrow->setContentsMargins(0, 2, 0, 2);
    qrow->setSpacing(10);
    auto* ql = new QLabel("Quality", m_quality_row);
    ql->setObjectName("SetRowTitle");
    m_slider_quality = new QSlider(Qt::Horizontal, m_quality_row);
    m_slider_quality->setRange(10, 100);
    m_slider_quality->setValue(std::clamp(s.jpg_quality, 10, 100));
    m_slider_quality->setFixedWidth(164);
    m_lbl_quality = new QLabel(QString("%1%").arg(m_slider_quality->value()), m_quality_row);
    m_lbl_quality->setObjectName("SetMonoVal");
    m_lbl_quality->setFixedWidth(38);
    m_lbl_quality->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    connect(m_slider_quality, &QSlider::valueChanged, this, [this](int v) {
        m_lbl_quality->setText(QString("%1%").arg(v));
        AppSettings st = config_mgr::instance().get_settings();
        st.jpg_quality = v;
        config_mgr::instance().update_settings(st);
    });
    qrow->addWidget(ql, 1);
    qrow->addWidget(m_slider_quality);
    qrow->addWidget(m_lbl_quality);
    cl->addWidget(m_quality_row);

    // Include Text Layer in PSD (visible only when PSD is selected)
    m_psd_text_row = make_toggle_row("Include Text Layer in PSD", QString(), s.psd_include_text_layer, m_tog_psd_text, card);
    connect(m_tog_psd_text, &toggle_switch::toggled, this, [](bool v) {
        AppSettings st = config_mgr::instance().get_settings();
        st.psd_include_text_layer = v;
        config_mgr::instance().update_settings(st);
    });
    cl->addWidget(m_psd_text_row);

    cl->addWidget(make_divider(card));

    cl->addWidget(make_toggle_row("Compress chapter into .zip", QString(), s.wiz_create_zip, m_tog_zip, card));
    connect(m_tog_zip, &toggle_switch::toggled, this, [](bool v) {
        AppSettings st = config_mgr::instance().get_settings();
        st.wiz_create_zip = v;
        config_mgr::instance().update_settings(st);
    });

    lay->addWidget(card);
    lay->addStretch();

    update_export_visibility();
    return page;
}

void settings_dialog::update_export_visibility() {
    if (!m_combo_export_fmt) return;
    const int idx = m_combo_export_fmt->currentIndex();
    const bool show_quality = (idx != 1); // Hide only for lossless PNG (keep for JPG, WEBP, PSD)
    const bool is_psd = (idx == 3);
    if (m_quality_row) m_quality_row->setVisible(show_quality);
    if (m_psd_text_row) m_psd_text_row->setVisible(is_psd);
}

// ------------------------------------------------------------------ 6. Shortcuts & Games
QWidget* settings_dialog::create_shortcuts_games_page() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(28, 24, 28, 24);
    lay->setSpacing(14);

    auto* h = new QLabel("Shortcuts & Games", page);
    h->setObjectName("SetHeading");
    lay->addWidget(h);

    // Editable Keyboard Shortcuts card
    auto* sc_card = new QFrame(page);
    sc_card->setObjectName("SetCard");
    auto* sc_lay = new QVBoxLayout(sc_card);
    sc_lay->setContentsMargins(16, 12, 16, 14);
    sc_lay->setSpacing(10);

    auto* sc_head = new QHBoxLayout();
    auto* sc_title = new QLabel("KEYBOARD SHORTCUTS", sc_card);
    sc_title->setObjectName("SetKicker");
    auto* btn_reset_sc = new QPushButton("Reset Shortcuts", sc_card);
    btn_reset_sc->setObjectName("SetGhostBtn");
    btn_reset_sc->setFixedHeight(26);
    btn_reset_sc->setCursor(Qt::PointingHandCursor);
    connect(btn_reset_sc, &QPushButton::clicked, this, [this]() {
        AppSettings st = config_mgr::instance().get_settings();
        st.shortcuts.clear();
        config_mgr::instance().update_settings(st);
        for (const ShortcutBindingInfo& info : shortcut_mgr::editable_bindings()) {
            if (auto* btn = m_shortcut_btns.value(info.id, nullptr)) {
                btn->set_sequence(info.default_key);
            }
        }
        emit shortcuts_changed();
    });
    sc_head->addWidget(sc_title);
    sc_head->addStretch();
    sc_head->addWidget(btn_reset_sc);
    sc_lay->addLayout(sc_head);

    auto* sc_inner = new QWidget(sc_card);
    auto* grid = new QGridLayout(sc_inner);
    grid->setContentsMargins(0, 2, 6, 2);
    grid->setHorizontalSpacing(16);
    grid->setVerticalSpacing(5);

    const QVector<ShortcutBindingInfo> bindings = shortcut_mgr::editable_bindings();
    m_shortcut_btns.clear();
    for (int i = 0; i < bindings.size(); ++i) {
        const ShortcutBindingInfo& b = bindings[i];
        const int row = i / 2;
        const int col = (i % 2) * 2;

        auto* lbl = new QLabel(b.label, sc_inner);
        lbl->setObjectName("SetMuted");

        auto* cap = new ShortcutCaptureButton(b.id, shortcut_mgr::active_sequence_for(b.id), sc_inner);
        connect(cap, &ShortcutCaptureButton::sequence_captured, this, [this](const QString& action_id, const QString& seq) {
            AppSettings st = config_mgr::instance().get_settings();
            st.shortcuts.insert(action_id, seq);
            config_mgr::instance().update_settings(st);
            emit shortcuts_changed();
        });
        m_shortcut_btns.insert(b.id, cap);

        grid->addWidget(lbl, row, col);
        grid->addWidget(cap, row, col + 1, Qt::AlignRight);
    }
    grid->setColumnStretch(0, 1);
    grid->setColumnStretch(2, 1);

    auto* sc_scroll = new QScrollArea(sc_card);
    sc_scroll->setWidgetResizable(true);
    sc_scroll->setFrameShape(QFrame::NoFrame);
    sc_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    sc_scroll->setFixedHeight(214);
    sc_scroll->setWidget(sc_inner);
    sc_lay->addWidget(sc_scroll);
    lay->addWidget(sc_card);

    // Seasonal Mini-Games Card with Animated Sliding-Pill Switcher
    auto* game_card = new QFrame(page);
    m_game_card = game_card;
    game_card->setObjectName("SetCard");
    auto* gl = new QVBoxLayout(game_card);
    gl->setContentsMargins(16, 12, 16, 14);
    gl->setSpacing(10);

    auto* gh = new QHBoxLayout();
    gh->setSpacing(8);

    m_game_switcher = new MiniGameSwitcher(game_card);
    gh->addWidget(m_game_switcher);
    gh->addStretch();

    m_btn_gust = new QPushButton("Gust", game_card);
    m_btn_gust->setObjectName("SetGhostBtn");
    m_btn_gust->setFixedSize(64, 28);
    m_btn_gust->setCursor(Qt::PointingHandCursor);
    gh->addWidget(m_btn_gust);

    auto* btn_clear_game = new QPushButton("Reset", game_card);
    btn_clear_game->setObjectName("SetGhostBtn");
    btn_clear_game->setFixedSize(64, 28);
    btn_clear_game->setCursor(Qt::PointingHandCursor);
    gh->addWidget(btn_clear_game);

    gl->addLayout(gh);

    m_game_stack = new QStackedWidget(game_card);
    m_snowfall = new SnowfallGameWidget(m_game_stack);
    m_ramadan = new RamadanGameWidget(m_game_stack);
    m_game_stack->addWidget(m_snowfall);
    m_game_stack->addWidget(m_ramadan);
    gl->addWidget(m_game_stack);

    connect(m_game_switcher, &MiniGameSwitcher::index_changed, this, [this](int idx) {
        m_game_stack->setCurrentIndex(idx);
        m_btn_gust->setVisible(idx == 0);
        if (idx == 1) m_ramadan->setFocus();
    });
    connect(m_btn_gust, &QPushButton::clicked, m_snowfall, &SnowfallGameWidget::trigger_gust);
    connect(btn_clear_game, &QPushButton::clicked, this, [this]() {
        if (m_game_stack->currentIndex() == 0) m_snowfall->reset_scene();
        else m_ramadan->reset_game();
    });

    lay->addWidget(game_card);
    lay->addStretch();
    return page;
}

// ------------------------------------------------------------------ 7. Advanced Options (Hidden)
QWidget* settings_dialog::create_advanced_page() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(28, 24, 28, 24);
    lay->setSpacing(14);

    auto* h = new QLabel("Advanced Options", page);
    h->setObjectName("SetHeading");
    lay->addWidget(h);

    const AppSettings s = config_mgr::instance().get_settings();

    // Numeric tuning card
    auto* num_card = new QFrame(page);
    num_card->setObjectName("SetCard");
    auto* nl = new QVBoxLayout(num_card);
    nl->setContentsMargins(16, 12, 16, 12);
    nl->setSpacing(10);

    auto add_spin_row = [&](const QString& label, QWidget* editor) {
        auto* r = new QHBoxLayout();
        auto* l = new QLabel(label, num_card);
        l->setObjectName("SetRowTitle");
        editor->setFixedWidth(128);
        r->addWidget(l, 1);
        r->addWidget(editor);
        nl->addLayout(r);
    };

    m_spin_steps = new QSpinBox(num_card);
    m_spin_steps->setRange(4, 80);
    m_spin_steps->setValue(std::clamp(s.moebius_default_steps, 4, 80));
    connect(m_spin_steps, qOverload<int>(&QSpinBox::valueChanged), this, [](int v) {
        AppSettings st = config_mgr::instance().get_settings();
        st.moebius_default_steps = v;
        config_mgr::instance().update_settings(st);
    });
    add_spin_row("Diffusion Steps", m_spin_steps);

    m_spin_seed = new QSpinBox(num_card);
    m_spin_seed->setRange(-1, 999999999);
    m_spin_seed->setSpecialValueText("Random");
    m_spin_seed->setValue(std::clamp(s.random_seed, -1, 999999999));
    connect(m_spin_seed, qOverload<int>(&QSpinBox::valueChanged), this, [](int v) {
        AppSettings st = config_mgr::instance().get_settings();
        st.random_seed = v;
        config_mgr::instance().update_settings(st);
    });
    add_spin_row("Random Seed", m_spin_seed);

    nl->addWidget(make_divider(num_card));

    m_spin_var_solid = new QDoubleSpinBox(num_card);
    m_spin_var_solid->setRange(0.0, 1.0);
    m_spin_var_solid->setSingleStep(0.01);
    m_spin_var_solid->setDecimals(2);
    m_spin_var_solid->setValue(std::clamp(s.var_solid_thresh, 0.0, 1.0));
    connect(m_spin_var_solid, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [](double v) {
        AppSettings st = config_mgr::instance().get_settings();
        st.var_solid_thresh = v;
        config_mgr::instance().update_settings(st);
    });
    add_spin_row("Solid Variance Cutoff", m_spin_var_solid);

    m_spin_var_heavy = new QDoubleSpinBox(num_card);
    m_spin_var_heavy->setRange(0.0, 1.0);
    m_spin_var_heavy->setSingleStep(0.01);
    m_spin_var_heavy->setDecimals(2);
    m_spin_var_heavy->setValue(std::clamp(s.var_heavy_thresh, 0.0, 1.0));
    connect(m_spin_var_heavy, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [](double v) {
        AppSettings st = config_mgr::instance().get_settings();
        st.var_heavy_thresh = v;
        config_mgr::instance().update_settings(st);
    });
    add_spin_row("Heavy Inpaint Variance Cutoff", m_spin_var_heavy);

    nl->addWidget(make_divider(num_card));

    m_spin_dilation = new QSpinBox(num_card);
    m_spin_dilation->setRange(0, 48);
    m_spin_dilation->setSuffix(" px");
    m_spin_dilation->setValue(std::clamp(s.mask_dilation_px, 0, 48));
    connect(m_spin_dilation, qOverload<int>(&QSpinBox::valueChanged), this, [](int v) {
        AppSettings st = config_mgr::instance().get_settings();
        st.mask_dilation_px = v;
        config_mgr::instance().update_settings(st);
    });
    add_spin_row("Mask Dilation Padding (px)", m_spin_dilation);

    lay->addWidget(num_card);

    // Runtime & CPU fill toggles card
    auto* tog_card = new QFrame(page);
    tog_card->setObjectName("SetCard");
    auto* tl = new QVBoxLayout(tog_card);
    tl->setContentsMargins(16, 12, 16, 12);
    tl->setSpacing(8);

    tl->addWidget(make_toggle_row("CPU Solid Fill", QString(), s.cpu_solid_fill, m_tog_cpu_solid, tog_card));
    tl->addWidget(make_divider(tog_card));
    tl->addWidget(make_toggle_row("TensorRT-RTX JIT Kernel Cache", QString(), s.trt_rtx_jit_cache, m_tog_jit_cache, tog_card));
    tl->addWidget(make_divider(tog_card));
    tl->addWidget(make_toggle_row("FP16 Precision", QString(), s.fp16_precision, m_tog_fp16, tog_card));

    connect(m_tog_cpu_solid, &toggle_switch::toggled, this, [](bool v) {
        AppSettings st = config_mgr::instance().get_settings();
        st.cpu_solid_fill = v;
        config_mgr::instance().update_settings(st);
    });
    connect(m_tog_jit_cache, &toggle_switch::toggled, this, [](bool v) {
        AppSettings st = config_mgr::instance().get_settings();
        st.trt_rtx_jit_cache = v;
        config_mgr::instance().update_settings(st);
    });
    connect(m_tog_fp16, &toggle_switch::toggled, this, [](bool v) {
        AppSettings st = config_mgr::instance().get_settings();
        st.fp16_precision = v;
        config_mgr::instance().update_settings(st);
    });

    lay->addWidget(tog_card);
    lay->addStretch();
    return page;
}

void settings_dialog::reload_all_controls() {
    const AppSettings s = config_mgr::instance().get_settings();

    if (m_tog_screentone) m_tog_screentone->set_checked(s.canvas_screentone_grid, false);

    if (m_combo_vendor) {
        const QSignalBlocker b(m_combo_vendor);
        const int init_vendor = (m_backend && m_backend->status().is_openvino)
            ? 2
            : std::clamp(s.gpu_vendor, 0, 2);
        m_combo_vendor->setCurrentIndex(init_vendor);
    }
    if (m_combo_intel_device) {
        const QSignalBlocker b(m_combo_intel_device);
        m_combo_intel_device->setCurrentIndex(std::clamp(s.intel_device, 0, 2));
    }
    if (m_combo_model_pack) {
        const QSignalBlocker b(m_combo_model_pack);
        const int pi = m_combo_model_pack->findData(std::clamp(s.selected_model_pack, 1, 3));
        if (pi >= 0) m_combo_model_pack->setCurrentIndex(pi);
    }
    update_intel_visibility();
    refresh_model_status(false);

    const bool include_sfx = s.clean_sfx && s.sfx_mode > 0;
    m_last_active_sfx_mode = (s.sfx_mode == 1) ? 1 : 2;
    if (m_tog_include_sfx) m_tog_include_sfx->set_checked(include_sfx, false);
    if (m_combo_sfx_mode) {
        const QSignalBlocker b(m_combo_sfx_mode);
        m_combo_sfx_mode->setCurrentIndex(m_last_active_sfx_mode == 1 ? 0 : 1);
    }
    update_sfx_visibility();
    if (m_tog_watermarks) m_tog_watermarks->set_checked(s.remove_watermarks, false);

    if (m_combo_trans_provider) {
        const QSignalBlocker b(m_combo_trans_provider);
        m_combo_trans_provider->setCurrentIndex(std::clamp(s.trans_provider, 0, 2));
    }

    if (m_combo_export_fmt) {
        const QSignalBlocker b(m_combo_export_fmt);
        m_combo_export_fmt->setCurrentIndex(std::clamp(s.export_format_idx, 0, 3));
    }
    if (m_slider_quality && m_lbl_quality) {
        const QSignalBlocker b(m_slider_quality);
        const int q = std::clamp(s.jpg_quality, 10, 100);
        m_slider_quality->setValue(q);
        m_lbl_quality->setText(QString("%1%").arg(q));
    }
    if (m_tog_psd_text) m_tog_psd_text->set_checked(s.psd_include_text_layer, false);
    if (m_tog_zip) m_tog_zip->set_checked(s.wiz_create_zip, false);
    update_export_visibility();

    for (const ShortcutBindingInfo& info : shortcut_mgr::editable_bindings()) {
        if (auto* btn = m_shortcut_btns.value(info.id, nullptr)) {
            btn->set_sequence(shortcut_mgr::active_sequence_for(info.id));
        }
    }

    if (m_spin_steps)     { const QSignalBlocker b(m_spin_steps);     m_spin_steps->setValue(std::clamp(s.moebius_default_steps, 4, 80)); }
    if (m_spin_seed)      { const QSignalBlocker b(m_spin_seed);      m_spin_seed->setValue(std::clamp(s.random_seed, -1, 999999999)); }
    if (m_spin_var_solid) { const QSignalBlocker b(m_spin_var_solid); m_spin_var_solid->setValue(std::clamp(s.var_solid_thresh, 0.0, 1.0)); }
    if (m_spin_var_heavy) { const QSignalBlocker b(m_spin_var_heavy); m_spin_var_heavy->setValue(std::clamp(s.var_heavy_thresh, 0.0, 1.0)); }
    if (m_spin_dilation)  { const QSignalBlocker b(m_spin_dilation);  m_spin_dilation->setValue(std::clamp(s.mask_dilation_px, 0, 48)); }
    if (m_tog_cpu_solid)  m_tog_cpu_solid->set_checked(s.cpu_solid_fill, false);
    if (m_tog_jit_cache)  m_tog_jit_cache->set_checked(s.trt_rtx_jit_cache, false);
    if (m_tog_fp16)       m_tog_fp16->set_checked(s.fp16_precision, false);
}

void settings_dialog::apply_theme() {
    const StudioTheme& t = theme_manager::instance().current();

    QColor nav_bg = t.accent_redraw;
    nav_bg.setAlpha(t.is_light ? 22 : 30);
    QColor nav_border = t.accent_redraw;
    nav_border.setAlpha(t.is_light ? 115 : 105);

    QColor found_bg = t.accent_export;
    found_bg.setAlpha(t.is_light ? 26 : 36);
    QColor found_border = t.accent_export;
    found_border.setAlpha(t.is_light ? 130 : 120);

    const QColor missing_fg = t.is_light ? QColor("#8A6228") : QColor("#C69B56");
    QColor missing_bg = missing_fg;
    missing_bg.setAlpha(t.is_light ? 22 : 28);
    QColor missing_border = missing_fg;
    missing_border.setAlpha(t.is_light ? 105 : 95);

    const QColor primary_border = t.accent_redraw.darker(118);
    const QColor primary_hover = t.is_light ? t.accent_redraw.darker(108) : t.accent_redraw.lighter(110);

    setStyleSheet(QString(
        "QDialog { background: %1; }"
        "QFrame#SetSidebar { background: %2; border-right: 1px solid %3; }"
        "QFrame#SetCard { background: %2; border: 1px solid %3; border-radius: 10px; }"
        "QFrame#SetDiv { background: %3; border: none; }"
        "QLabel#SetHeading { color: %4; font-size: 16px; font-weight: 600; background: transparent; }"
        "QLabel#SetKicker { color: %5; font-size: 10px; font-weight: 600; letter-spacing: 1.0px; background: transparent; }"
        "QLabel#SetRowTitle { color: %4; font-size: 12px; font-weight: 500; background: transparent; }"
        "QLabel#SetMuted { color: %5; font-size: 11px; background: transparent; }"
        "QLabel#SetMonoVal { color: %4; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 11px; font-weight: 600; background: transparent; }"
        "QLabel#ModelPillFound { color: %6; background: %7; border: 1px solid %8; border-radius: 5px; font-size: 10px; font-weight: 600; }"
        "QLabel#ModelPillMissing { color: %9; background: %10; border: 1px solid %11; border-radius: 5px; font-size: 10px; font-weight: 600; }"
        "QPushButton#SetNavBtn { background: transparent; color: %12; border: 1px solid transparent; border-radius: 7px; text-align: left; padding-left: 10px; font-size: 12px; font-weight: 500; }"
        "QPushButton#SetNavBtn:hover { background: %13; color: %4; }"
        "QPushButton#SetNavBtn:checked { background: %14; color: %4; border-color: %15; font-weight: 600; }"
        "QPushButton#SetVersionLabel { background: transparent; color: %5; border: none; text-align: left; padding-left: 10px; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 10px; font-weight: 500; }"
        "QPushButton#SetVersionLabel:hover { color: %12; }"
        "QPushButton#SetPrimaryBtn { background: %16; color: %17; border: 1px solid %18; border-radius: 7px; font-size: 12px; font-weight: 600; }"
        "QPushButton#SetPrimaryBtn:hover { background: %19; }"
        "QPushButton#SetGhostBtn { background: %20; color: %4; border: 1px solid %3; border-radius: 7px; padding: 0 10px; font-size: 11px; font-weight: 500; }"
        "QPushButton#SetGhostBtn:hover { background: %13; border-color: %21; }"
        "QPushButton#ShortcutCapBtn { background: %20; color: %4; border: 1px solid %3; border-radius: 5px; padding: 0 8px; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 10px; font-weight: 600; }"
        "QPushButton#ShortcutCapBtn:hover { background: %13; border-color: %21; }"
        "QPushButton#ShortcutCapBtn[capturing=\"true\"] { background: %14; color: %4; border: 1px solid %16; }")
        .arg(t.bg_base.name())
        .arg(t.bg_surface.name())
        .arg(t.border.name())
        .arg(t.text_primary.name())
        .arg(t.text_muted.name())
        .arg(t.accent_export.name())
        .arg(found_bg.name(QColor::HexArgb))
        .arg(found_border.name(QColor::HexArgb))
        .arg(missing_fg.name())
        .arg(missing_bg.name(QColor::HexArgb))
        .arg(missing_border.name(QColor::HexArgb))
        .arg(t.text_secondary.name())
        .arg(t.bg_hover.name())
        .arg(nav_bg.name(QColor::HexArgb))
        .arg(nav_border.name(QColor::HexArgb))
        .arg(t.accent_redraw.name())
        .arg(t.text_on_accent.name())
        .arg(primary_border.name())
        .arg(primary_hover.name())
        .arg(t.bg_elevated.name())
        .arg(t.border_strong.name()));

    for (QPushButton* b : m_nav_btns) {
        const QString icon_name = b->property("iconName").toString();
        b->setIcon(ui_icons::stateful_icon(icon_name, t.text_secondary, t.accent_redraw, 15));
        b->setIconSize(QSize(15, 15));
    }

    const auto& all_themes = theme_manager::instance().themes();
    for (int i = 0; i < m_theme_cards.size() && i < all_themes.size(); ++i) {
        const StudioTheme& th = all_themes[i];
        const bool selected = (th.id == t.id);
        m_theme_cards[i].second->setStyleSheet(QString(
            "QPushButton { background: %1; border: %2px solid %3; border-radius: 10px; text-align: left; }"
            "QPushButton:hover { border-color: %4; }")
            .arg(th.bg_surface.name())
            .arg(selected ? 2 : 1)
            .arg(selected ? t.accent_redraw.name() : th.border.name(), th.accent_redraw.name()));
    }
}
