#include "videoPlayerWidget.h"

#include "clipdetector.h"
#include "logger.h"
#include "mediautils.h"
#include "processregistry.h"
#include "denoisepreset.h"
#include "remaster.h"
#include "videoenhancer.h"
#include "videoframeview.h"
#include "videofxworker.h"

#include <QApplication>
#include <QAudioDevice>
#include <QAudioOutput>
#include <QComboBox>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEventLoop>
#include <QMimeData>
#include <QThread>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMediaDevices>
#include <QMenu>
#include <QMouseEvent>
#include <QPair>
#include <QPainter>
#include <QProcess>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QSlider>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QTimer>
#include <QAbstractScrollArea>
#include <QAbstractSpinBox>
#include <QKeySequenceEdit>
#include <QLineEdit>
#include <QTabBar>
#ifdef Q_OS_WIN
#include <windows.h>
#endif
#include <QToolButton>
#include <QVBoxLayout>
#include <QVector>
#include <QVideoFrame>
#include <QVideoSink>

#include <algorithm>
#include <functional>

namespace {

// 查找已生成的 AI 画质重制副本：缓存键含"音轨降噪"位，而播放侧不知道副本生成时
// 降噪开关的状态——两个可能路径都探测，命中哪个用哪个（任务侧按入队时刻状态入键）
inline QString findRemasterCopy(const QString &logicalPath)
{
    const QString withDenoise = Remaster::remasterCachePath(logicalPath, true);
    if (QFileInfo::exists(withDenoise))
        return withDenoise;
    return Remaster::remasterCachePath(logicalPath, false);
}

// 字幕折叠辅助：手动按像素宽“贪婪填满”折行，每行尽量满宽、尽量少行，
// 不因句中标点提前断成碎片行。
inline QStringList wrapCueLines(const QString &text, int maxPx, const QFontMetrics &fm)
{
    QStringList lines;
    const int n = text.size();
    if (n == 0)
        return lines;
    int i = 0;
    while (i < n) {
        // 行首跳过标点/空格，避免出现“(，、”开头
        while (i < n && (text.at(i).isSpace() || text.at(i).isPunct()))
            ++i;
        if (i >= n)
            break;
        int width = 0;
        int j = i;
        while (j < n) {
            const int cw = fm.horizontalAdvance(text.at(j));
            if (width + cw > maxPx && j > i)
                break;
            width += cw;
            ++j;
        }
        if (j == i)
            j = i + 1;
        lines << text.mid(i, j - i).trimmed();
        i = j;
    }
    return lines;
}

// 在已转义的整行文本里，把关键词的出现处包成高亮色 span（其余文字保持字幕色）。
// 关键词与正文用同一套 toHtmlEscaped，故直接在转义后的串上匹配——若先匹配原文再转义，
// 转义会改变偏移量（`<` 变 `&lt;` 等），位置会错位。
inline QString markKeywords(const QString &escaped, const QStringList &keywords,
                            const QColor &color)
{
    struct Hit
    {
        int pos = 0;
        int len = 0;
    };
    QVector<Hit> hits;
    for (const QString &kw : keywords) {
        if (kw.isEmpty())
            continue;
        const QString needle = kw.toHtmlEscaped();
        const int len = static_cast<int>(needle.size());
        int from = 0;
        while (true) {
            // 大小写不敏感便于英文关键词命中（中文无影响）
            const int at = escaped.indexOf(needle, from, Qt::CaseInsensitive);
            if (at < 0)
                break;
            hits.append({at, len});
            from = at + len;
        }
    }
    if (hits.isEmpty())
        return escaped;
    // 长词优先、按位置排序；重叠（如同时标了"二叉"和"二叉树"）只取先到的那段
    std::sort(hits.begin(), hits.end(), [](const Hit &a, const Hit &b) {
        return a.pos != b.pos ? a.pos < b.pos : a.len > b.len;
    });
    QString out;
    int cursor = 0;
    for (const Hit &h : hits) {
        if (h.pos < cursor)
            continue;
        out += escaped.mid(cursor, h.pos - cursor);
        out += QStringLiteral("<span style=\"color:%1;\">%2</span>")
                   .arg(color.name(), escaped.mid(h.pos, h.len));
        cursor = h.pos + h.len;
    }
    out += escaped.mid(cursor);
    return out;
}

// 把一条字幕折成若干 HTML 行：`<br/>` 分列、关键词着高亮色，返回(html, 最宽像素)。
// 双语（2026-11-13 自子项目移植）：translation 非空时追加译文行（按宽独立折行，
// `<br/>` 拼接）——译文不做关键词着色（关键词只属原文）；有译文即双行显示，无开关。
inline QPair<QString, int> cueHtmlWrapped(const QString &text, const QString &translation,
                                          const QStringList &keywords, const QColor &hlColor,
                                          bool hlOn, int maxPx, const QFontMetrics &fm)
{
    const auto render = [&](const QString &s, bool mark) -> QPair<QString, int> {
        const QStringList lines = wrapCueLines(s, maxPx, fm);
        QStringList parts;
        int widest = 0;
        for (const QString &line : lines) {
            widest = qMax(widest, fm.horizontalAdvance(line));
            QString esc = line.toHtmlEscaped();
            if (mark && hlOn)
                esc = markKeywords(esc, keywords, hlColor); // 只给关键词本身着色
            parts << esc;
        }
        return qMakePair(parts.join(QStringLiteral("<br/>")), widest + 8);
    };
    const QPair<QString, int> mainLine = render(text, true);
    const QString tr = translation.trimmed();
    if (tr.isEmpty())
        return mainLine;
    const QPair<QString, int> trLine = render(tr, false);
    return qMakePair(mainLine.first + QStringLiteral("<br/>") + trLine.first,
                     qMax(mainLine.second, trLine.second));
}

// 给指定字号构造度量用字体
inline QFontMetrics subFontMetrics(const QFont &base, int px)
{
    QFont f = base;
    f.setPixelSize(px);
    return QFontMetrics(f);
}

// 倍速选项（主控制栏与全屏控制条共用）
inline QStringList rateOptionStrings()
{
    return {QStringLiteral("0.5x"), QStringLiteral("0.75x"), QStringLiteral("1.0x"),
            QStringLiteral("1.25x"), QStringLiteral("1.5x"), QStringLiteral("1.75x"),
            QStringLiteral("2.0x")};
}

inline QString markerTime(qint64 ms)
{
    return MediaUtils::formatHms(ms); // 统一口径：进度条/断点时间显示
}

// 播放快捷键路由的"不抢名单"：焦点控件自己要用方向键/空格的就别抢——
// 文本输入（打字）、列表/表格/树/文档区（方向键导航滚动）、组合框（↑↓换选中）、
// 旋钮/微调框（↑↓改值）、标签条（←→换页）。列表/文本框都是 QAbstractScrollArea 派生。
bool hotkeyPassWidget(const QWidget *w)
{
    for (const QWidget *it = w; it; it = it->parentWidget()) {
        if (qobject_cast<const QLineEdit *>(it) || qobject_cast<const QComboBox *>(it)
            || qobject_cast<const QAbstractSpinBox *>(it) || qobject_cast<const QTabBar *>(it)
            || qobject_cast<const QKeySequenceEdit *>(it)
            || qobject_cast<const QAbstractScrollArea *>(it))
            return true;
    }
    return false;
}

// 带断点标记的进度条：在原生滑条上叠加类型色竖刻度（与断点管理面板同色），悬停刻度显示断点标签。
class SeekBar : public QSlider
{
public:
    explicit SeekBar(Qt::Orientation o, QWidget *parent = nullptr)
        : QSlider(o, parent)
    {
        setMouseTracking(true);
    }

    void setMarkers(const QVector<ClipMarker> &markers)
    {
        m_markers = markers;
        update();
    }
    void setDurationMs(qint64 duration)
    {
        m_dur = duration;
        update();
    }

protected:
    // 滚轮不调进度：QSlider 默认 wheelEvent 会按步长拨动滑块（=拖动进度条触发跳转），
    // 鼠标恰悬在进度条上滚动滚轮时视频会莫名快进/快退。吞掉事件但不做任何事。
    void wheelEvent(QWheelEvent *event) override
    {
        event->accept();
    }

    void paintEvent(QPaintEvent *event) override
    {
        QSlider::paintEvent(event);
        if (m_dur <= 0)
            return;

        QStyleOptionSlider opt;
        initStyleOption(&opt);
        const QRect groove = style()->subControlRect(QStyle::CC_Slider, &opt,
                                                     QStyle::SC_SliderGroove, this);
        if (groove.width() <= 0)
            return;

        QPainter p(this);
        p.setPen(Qt::NoPen);
        p.setRenderHint(QPainter::Antialiasing, false);

        if (!m_visible || m_markers.isEmpty())
            return;
        for (const ClipMarker &mk : m_markers) {
            const qint64 pos = qBound<qint64>(0, mk.startMs, m_dur);
            const int x = groove.left()
                + static_cast<int>(static_cast<double>(pos) / static_cast<double>(m_dur)
                                   * (groove.width() - 1));
            const int top = qMax(0, groove.top() - 3);
            const int bot = qMin(height(), groove.bottom() + 4);
            const QColor color = mk.color.isValid() ? mk.color : QColor(255, 215, 0, 215);
            p.fillRect(QRect(x - 1, top, 3, bot - top), color);
        }
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        QSlider::mouseMoveEvent(event);
        if (isSliderDown() || m_dur <= 0 || m_markers.isEmpty())
            return; // 拖动时保留进度预览，不做断点提示

        QStyleOptionSlider opt;
        initStyleOption(&opt);
        const QRect groove = style()->subControlRect(QStyle::CC_Slider, &opt,
                                                     QStyle::SC_SliderGroove, this);
        int best = -1;
        int bestDist = 9;
        for (int i = 0; i < m_markers.size(); ++i) {
            const qint64 pos = qBound<qint64>(0, m_markers.at(i).startMs, m_dur);
            const int x = groove.left()
                + static_cast<int>(static_cast<double>(pos) / static_cast<double>(m_dur)
                                   * (groove.width() - 1));
            const int d = qAbs(event->pos().x() - x);
            if (d < bestDist) {
                bestDist = d;
                best = i;
            }
        }
        if (best >= 0)
            setToolTip(QStringLiteral("%1  %2").arg(m_markers.at(best).label, markerTime(m_markers.at(best).startMs)));
        else
            setToolTip(QString());
    }

private:
    QVector<ClipMarker> m_markers;
    bool m_visible = true;
    qint64 m_dur = 0;
};

// 字幕叠层统一样式（普通窗口与全屏 OSD 共用，保证两处观感一致）：
// 文字色/字号/字族/字重 + 可选描边（多向 text-shadow）+ 可选半透明底条
inline QString subtitleLabelCss(const QColor &text, int px, const QString &family, int weight,
                                bool outline, int bgOpacity)
{
    QString css = QStringLiteral("color:%1;font-size:%2px;font-weight:%3;")
                      .arg(text.name())
                      .arg(px)
                      .arg(qBound(400, weight, 700));
    if (!family.isEmpty())
        css += QStringLiteral("font-family:%1;").arg(family);
    if (bgOpacity > 0)
        css += QStringLiteral("background:rgba(0,0,0,%1%);padding:2px 10px;border-radius:4px;")
                   .arg(qBound(0, bgOpacity, 80));
    else
        css += QStringLiteral("background:transparent;padding:0 2px;");
    if (outline)
        css += QStringLiteral("text-shadow:0 0 3px #000,0 0 3px #000,"
                              "1px 1px 2px #000,-1px 1px 2px #000,"
                              "1px -1px 2px #000,-1px -1px 2px #000;");
    return css;
}

// 全屏 OSD 舞台：视频铺满窗口；底部半透明控制条（播放/时间/进度/音量/退出全屏）
// 随鼠标活动显隐——鼠标一移动就出现，静止 2s 自动隐藏。
// 字幕不随控制条隐藏：有活动字幕句时全程可见，控制条出现时让位上移。
// 拖动进度或音量期间保持显示，松手后重新计时。
class FullscreenStage : public QWidget
{
public:
    FullscreenStage(VideoFrameView *view,
                    std::function<void()> onExit,
                    std::function<void()> onTogglePlay,
                    std::function<void(qint64)> onSeek,
                    std::function<void(int)> onVolume,
                    std::function<void(qreal)> onRate,
                    std::function<void(bool)> onSubtitleToggle,
                    std::function<int()> onSeekStep,
                    std::function<void()> onAddMarker,
                    std::function<void()> onPrevClip = {},
                    std::function<void()> onNextClip = {})
        : QWidget(nullptr, Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint)
        , m_onExit(std::move(onExit))
        , m_onTogglePlay(std::move(onTogglePlay))
        , m_onSeek(std::move(onSeek))
        , m_onVolume(std::move(onVolume))
        , m_onRate(std::move(onRate))
        , m_onSubtitleToggle(std::move(onSubtitleToggle))
        , m_onSeekStep(std::move(onSeekStep))
        , m_onAddMarker(std::move(onAddMarker))
        , m_onPrevClip(std::move(onPrevClip))
        , m_onNextClip(std::move(onNextClip))
    {
        setStyleSheet(QStringLiteral("background:#000000;"));
        setMouseTracking(true);

        // 视频层占满整个窗口
        auto *lay = new QVBoxLayout(this);
        lay->setContentsMargins(0, 0, 0, 0);
        m_view = view;
        m_view->setParent(this);
        lay->addWidget(m_view);
        m_view->show();
        m_view->setMouseTracking(true);

        // ---- 底部浮动控制条（不放进布局，几何手动定位在最底部） ----
        m_bar = new QWidget(this);
        m_bar->setObjectName(QStringLiteral("fsBar"));
        m_bar->setMouseTracking(true);
        m_bar->setStyleSheet(
            QStringLiteral("#fsBar{background:rgba(14,16,22,185);border-radius:9px;}"
                           "QToolButton{color:white;background:transparent;border:none;"
                           "padding:5px 14px;font-size:14px;}"
                           "QToolButton:hover{background:rgba(255,255,255,40);border-radius:6px;}"
                           "QToolButton:checked{background:rgba(64,196,255,90);border-radius:6px;}"
                           "QLabel{color:white;background:transparent;font-size:13px;}"
                           "QComboBox{background:rgba(255,255,255,26);color:white;border:none;"
                           "border-radius:6px;padding:2px 6px;font-size:13px;}"
                           "QComboBox::drop-down{border:none;}"
                           "QComboBox QAbstractItemView{background:#2D2D2D;color:white;"
                           "selection-background-color:#4A90D9;}"
                           "QSlider::groove:horizontal{height:4px;background:rgba(255,255,255,90);"
                           "border-radius:2px;}"
                           "QSlider::sub-page:horizontal{background:#4A90D9;border-radius:2px;}"
                           "QSlider::handle:horizontal{width:12px;height:12px;margin:-4px 0;"
                           "background:#ffffff;border-radius:6px;}"));
        auto *row = new QHBoxLayout(m_bar);
        row->setContentsMargins(10, 6, 10, 6);
        row->setSpacing(12);

        m_playBtn = new QToolButton(m_bar);
        m_playBtn->setText(QStringLiteral("播放"));
        m_playBtn->setCursor(Qt::PointingHandCursor);

        // 快进/快退只保留 ←/→ 快捷键（步长 = onSeekStep()，设置 5~30，默认 10）
        m_pos = new QLabel(QStringLiteral("00:00:00"), m_bar);

        // 与主窗口同一 SeekBar：滚轮不再拨动进度（纯 QSlider 的 wheelEvent 会拖动进度条）
        m_seek = new SeekBar(Qt::Horizontal, m_bar);
        m_seek->setRange(0, kMax);
        m_seek->setValue(0);
        m_seek->setCursor(Qt::PointingHandCursor);

        m_dur = new QLabel(QStringLiteral("00:00:00"), m_bar);

        // 倍速：与主控制栏同一组选项，双向同步（setRate 内已阻断信号）
        m_rateCombo = new QComboBox(m_bar);
        for (const QString &r : rateOptionStrings())
            m_rateCombo->addItem(r, r.chopped(1).toDouble());
        m_rateCombo->setCurrentIndex(m_rateCombo->findData(1.0));
        m_rateCombo->setToolTip(QStringLiteral("倍速"));

        auto *volLabel = new QLabel(QStringLiteral("音量"), m_bar);
        m_vol = new QSlider(Qt::Horizontal, m_bar);
        m_vol->setRange(0, 100);
        m_vol->setValue(70);
        m_vol->setFixedWidth(88);
        m_vol->setCursor(Qt::PointingHandCursor);

        // 字幕开关：勾选状态由 syncFullscreenSubtitleState 统一回写，这里只发起请求
        m_subBtn = new QToolButton(m_bar);
        m_subBtn->setText(QStringLiteral("字幕"));
        m_subBtn->setCheckable(true);
        m_subBtn->setCursor(Qt::PointingHandCursor);
        m_subBtn->setToolTip(QStringLiteral("显示/隐藏字幕"));

        m_exitBtn = new QToolButton(m_bar);
        m_exitBtn->setText(QStringLiteral("退出全屏"));
        m_exitBtn->setCursor(Qt::PointingHandCursor);

        row->addWidget(m_playBtn);
        row->addWidget(m_pos);
        row->addWidget(m_seek, 1);
        row->addWidget(m_dur);
        row->addWidget(m_rateCombo);
        row->addWidget(volLabel);
        row->addWidget(m_vol);
        row->addWidget(m_subBtn);
        row->addWidget(m_exitBtn);

        // ---- 字幕层：与控制条同显隐，居控制条上方 ----
        m_sub = new QLabel(this);
        m_sub->hide();
        m_sub->setTextFormat(Qt::RichText);
        m_sub->setWordWrap(true);
        m_sub->setAlignment(Qt::AlignHCenter);
        m_sub->setCursor(Qt::PointingHandCursor);
        m_sub->setStyleSheet(QStringLiteral("color:white;font-size:19px;font-weight:600;"
                                            "background:transparent;padding:0 4px;"));

        // ---- 轻提示（快进/快退步长等瞬态信息）----
        m_toast = new QLabel(this);
        m_toast->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        m_toast->setStyleSheet(QStringLiteral("color:#E6FFB0;background:rgba(20,22,26,200);"
                                              "padding:4px 14px;border-radius:6px;font-size:14px;"));
        m_toast->hide();
        m_toastTimer = new QTimer(this);
        m_toastTimer->setSingleShot(true);
        connect(m_toastTimer, &QTimer::timeout, this, [this]() { m_toast->hide(); });

        connect(m_playBtn, &QToolButton::clicked, this, [this]() { m_onTogglePlay(); });
        connect(m_exitBtn, &QToolButton::clicked, this, [this]() { m_onExit(); });
        connect(m_subBtn, &QToolButton::toggled, this, [this](bool on) { m_onSubtitleToggle(on); });
        connect(m_rateCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [this](int) {
                    if (m_rateCombo->currentData().isValid())
                        m_onRate(m_rateCombo->currentData().toDouble());
                });

        // 进度条：拖动时只预览目标时间，松手才真正跳转
        connect(m_seek, &QSlider::sliderPressed, this, [this]() { beginDrag(); });
        connect(m_seek, &QSlider::sliderMoved, this, [this](int v) {
            m_pos->setText(markerTime(static_cast<qint64>(v) * m_durMs / kMax));
        });
        connect(m_seek, &QSlider::sliderReleased, this, [this]() {
            endDrag();
            if (m_durMs > 0)
                m_onSeek(static_cast<qint64>(m_seek->value()) * m_durMs / kMax);
        });

        connect(m_vol, &QSlider::sliderPressed, this, [this]() { beginDrag(); });
        connect(m_vol, &QSlider::sliderReleased, this, [this]() { endDrag(); });
        connect(m_vol, &QSlider::valueChanged, this, [this](int v) { m_onVolume(v); });

        // 点击字幕跳转到本句开头
        m_sub->installEventFilter(this);

        // 鼠标静止 2s 隐藏控制条/字幕
        m_hideTimer = new QTimer(this);
        m_hideTimer->setSingleShot(true);
        connect(m_hideTimer, &QTimer::timeout, this, [this]() { hideControls(); });

        // 监控视频/字幕/控制条及其全部子控件，保证在上方移动鼠标也能“唤醒”
        watch(m_view);
        watch(m_bar);
        watch(m_sub);
        const auto kids = m_bar->findChildren<QWidget *>();
        for (QWidget *w : kids)
            watch(w);
    }

    void setPlaying(bool playing)
    {
        m_playBtn->setText(playing ? QStringLiteral("暂停") : QStringLiteral("播放"));
    }

    // 主线程 setRate 时回写全屏倍速框（阻断信号防回环）
    void setRate(qreal rate)
    {
        if (!m_rateCombo)
            return;
        const int idx = m_rateCombo->findData(rate);
        if (idx >= 0) {
            QSignalBlocker b(m_rateCombo);
            m_rateCombo->setCurrentIndex(idx);
        }
    }

    // 字幕开关状态回写（阻断信号防回环）
    void setSubtitleToggleState(bool on)
    {
        QSignalBlocker b(m_subBtn);
        m_subBtn->setChecked(on);
    }

    // 全屏快退/快进：按钮与 ←/→ 共用
    void stepSkip(int dir)
    {
        const int stepSec = m_onSeekStep ? qMax(1, m_onSeekStep()) : 5;
        qint64 target;
        if (dir > 0)
            target = m_durMs > 0 ? qMin(m_durMs, m_posMs + qint64(stepSec) * 1000)
                                 : m_posMs + qint64(stepSec) * 1000;
        else
            target = qMax<qint64>(0, m_posMs - qint64(stepSec) * 1000);
        m_onSeek(target);
        showSeekToast((dir > 0 ? QStringLiteral("快进 %1 秒 »")
                               : QStringLiteral("« 快退 %1 秒")).arg(stepSec));
    }

    // 瞬态提示：快进/快退时显示步长，1 秒内自动消失
    void showSeekToast(const QString &text)
    {
        m_toast->setText(text);
        m_toast->adjustSize();
        const int y = m_bar->isHidden() ? height() - m_toast->height() - 72
                                        : m_bar->geometry().top() - m_toast->height() - 30;
        m_toast->move((width() - m_toast->width()) / 2, qMax(8, y));
        m_toast->show();
        m_toast->raise();
        m_toastTimer->start(1000);
    }

    void setDuration(qint64 ms)
    {
        m_durMs = ms;
        m_dur->setText(markerTime(ms));
        m_seek->setEnabled(ms > 0);
    }

    void setPosition(qint64 ms)
    {
        if (ms < 0)
            ms = 0;
        m_posMs = ms;
        if (!m_seek->isSliderDown()) {
            m_seek->setValue(m_durMs > 0
                             ? int(qMin<qint64>(ms, m_durMs) * kMax / m_durMs) : 0);
            m_pos->setText(markerTime(ms));
        }
        updateCue(ms);
    }

    void setVolume(int percent)
    {
        QSignalBlocker blocker(m_vol);
        m_vol->setValue(qBound(0, percent, 100));
    }

    void setSubtitleState(const QVector<Subtitle::Cue> &cues, bool enabled,
                          bool highlightOn, const QColor &color)
    {
        m_cues = cues;
        m_subEnabled = enabled;
        m_hlOn = highlightOn;
        m_hlColor = color;
        updateCue(m_posMs);
    }

    void setTextStyle(const QColor &textColor, int px, const QString &family = QString(),
                      int weight = 600, bool outline = false, int bgOpacity = 0)
    {
        m_fontPx = qMax(8, px);
        m_sub->setStyleSheet(subtitleLabelCss(textColor, m_fontPx, family, weight, outline,
                                              bgOpacity));
        m_sub->setWordWrap(false); // 行折叠交给手动折行，避免 Qt 断行不可控
        if (!m_sub->isHidden() && !m_sub->text().isEmpty())
            repositionSub();
    }

    void setBottomMargin(int px) // 字幕底部额外边距（跟随设置）
    {
        m_bottomMargin = qBound(0, px, 200);
        if (!m_sub->isHidden() && !m_sub->text().isEmpty())
            repositionSub();
    }

    void startSession() // 进入全屏先显示一次，之后按鼠标活动显隐
    {
        showControls();
    }

    // 基类 eventFilter 为 public，重写时须保持 public
    bool eventFilter(QObject *obj, QEvent *event) override
    {
        switch (event->type()) {
        case QEvent::MouseMove:
        case QEvent::MouseButtonPress:
        case QEvent::Wheel:
            wake();
            break;
        case QEvent::MouseButtonRelease:
            if (obj == m_sub) {
                if (m_activeCueStartMs >= 0)
                    m_onSeek(m_activeCueStartMs);
                return true;
            }
            wake();
            break;
        default:
            break;
        }
        return QWidget::eventFilter(obj, event);
    }

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        relayout();
        QWidget::resizeEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        wake();
        QWidget::mouseMoveEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent *) override
    {
        m_onExit();
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        switch (event->key()) {
        case Qt::Key_Escape:
            m_onExit();
            return;
        case Qt::Key_Space:
            m_onTogglePlay();
            return;
        case Qt::Key_Left:
            // Ctrl+← = 上一标签：主窗口菜单 QAction 是 WindowShortcut，全屏是
            // 独立顶层窗口、菜单快捷键不随身，这里补一路转发（Ctrl+→ 同理）
            if (event->modifiers() & Qt::ControlModifier) {
                if (m_onPrevClip)
                    m_onPrevClip();
                return;
            }
            stepSkip(-1);
            return;
        case Qt::Key_Right:
            if (event->modifiers() & Qt::ControlModifier) {
                if (m_onNextClip)
                    m_onNextClip();
                return;
            }
            stepSkip(1);
            return;
        case Qt::Key_Up:
            m_onVolume(qMin(100, m_vol->value() + 1)); // 步长 1：0~100 逐级微调
            return;
        case Qt::Key_Down:
            m_onVolume(qMax(0, m_vol->value() - 1));
            return;
        case Qt::Key_B:
            if (m_onAddMarker)
                m_onAddMarker(); // 全屏下 B = 在当前时刻加断点（与普通窗口一致）
            return;
        default:
            break;
        }
        QWidget::keyPressEvent(event);
    }

private:
    static constexpr int kMax = 1000; // 与主进度条一致，换算用整数避免浮点误差
    static constexpr int kHideMs = 2000;

    void watch(QWidget *w)
    {
        w->installEventFilter(this);
        w->setMouseTracking(true);
    }

    void showControls()
    {
        relayout();
        m_bar->show();
        m_bar->raise();
        m_sub->setVisible(m_subVisible());
        if (!m_sub->isHidden())
            repositionSub();
        m_sub->raise();
        m_hideTimer->start(kHideMs);
    }

    // 控制条隐藏时字幕不跟着隐藏：只要有活动字幕句就继续显示（移到画面底部）
    void hideControls()
    {
        m_bar->hide();
        if (!m_sub->isHidden() && m_activeCueStartMs >= 0)
            repositionSub();
    }

    void wake() // 任意鼠标活动：显示控件并重启隐藏计时
    {
        if (m_dragging)
            return;
        if (m_bar->isHidden())
            showControls();
        else
            m_hideTimer->start(kHideMs);
    }

    void beginDrag() // 拖动期间保持显示，避免拖到一半被隐藏
    {
        m_dragging = true;
        m_hideTimer->stop();
    }

    void endDrag()
    {
        m_dragging = false;
        m_hideTimer->start(kHideMs);
    }

    void relayout()
    {
        const int w = width();
        const int h = height();
        if (w <= 0 || h <= 0)
            return;
        m_bar->resize(w - 32, m_bar->sizeHint().height());
        m_bar->move(16, h - m_bar->height() - 14);
        // 舞台定型后按真实宽度重折行，字幕不再因切全屏时宽度未定而“折半”
        updateCue(m_posMs);
        repositionSub();
    }

    void repositionSub()
    {
        if (m_sub->isHidden() || m_sub->text().isEmpty())
            return;
        const int w = width();
        if (w <= 0)
            return;
        m_sub->adjustSize();
        // 字幕位置不再绑定控制条：控制条显示时在其上方留 18px；
        // 隐藏时贴画面底部 24px——字幕全程可见，只是随控制条让位
        int y = m_bar->isHidden() ? height() - m_sub->height() - (24 + m_bottomMargin)
                                  : m_bar->geometry().top() - m_sub->height() - 18;
        if (y < 8)
            y = 8;
        m_sub->move((w - m_sub->width()) / 2, y);
    }

    bool m_subVisible() const
    {
        return m_activeCueStartMs >= 0; // 只取决于有没有字幕句，与控制条显隐无关
    }

    void updateCue(qint64 ms)
    {
        int active = -1;
        if (m_subEnabled && !m_cues.isEmpty()) {
            for (int i = 0; i < m_cues.size(); ++i) {
                if (ms >= m_cues.at(i).start && ms < m_cues.at(i).end) {
                    active = i;
                    break;
                }
            }
        }
        if (active >= 0) {
            const Subtitle::Cue &cue = m_cues.at(active);
            const int w = width();
            const int maxPx = (w > 0) ? qMax(120, int(qMin(w * 0.86, double(m_fontPx) * 34)))
                                      : 760;
            const QFontMetrics fm = subFontMetrics(m_sub->font(), m_fontPx);
            const auto hw = cueHtmlWrapped(cue.text, cue.translation, cue.keywords, m_hlColor,
                                           m_hlOn && !cue.keywords.isEmpty(), maxPx, fm);
            // 舞台宽度变化（如刚进全屏时由默认尺寸定型）也要重算折行，否则字幕按旧宽度“折半”
            if (cue.start != m_activeCueStartMs || hw.first != m_lastHtml || w != m_lastWrapW) {
                m_sub->setWordWrap(false);
                m_sub->setMaximumWidth(hw.second + 24); // 留足边距，防最右侧字被裁
                m_sub->setText(hw.first);
                m_lastHtml = hw.first;
                m_lastWrapW = w;
            }
            m_activeCueStartMs = cue.start;
            m_sub->show(); // 有字幕句就显示，不随控制条隐藏
            repositionSub();
        } else {
            m_activeCueStartMs = -1;
            m_lastHtml.clear();
            m_lastWrapW = 0;
            m_sub->hide();
        }
    }

    VideoFrameView *m_view = nullptr;
    QWidget *m_bar = nullptr;
    QToolButton *m_playBtn = nullptr;
    QToolButton *m_exitBtn = nullptr;
    QToolButton *m_subBtn = nullptr;
    QComboBox *m_rateCombo = nullptr;
    QLabel *m_pos = nullptr;
    QLabel *m_dur = nullptr;
    QSlider *m_seek = nullptr;
    QSlider *m_vol = nullptr;
    QLabel *m_sub = nullptr;
    QLabel *m_toast = nullptr;
    QTimer *m_hideTimer = nullptr;
    QTimer *m_toastTimer = nullptr;

    qint64 m_durMs = 0;
    qint64 m_posMs = 0;
    qint64 m_activeCueStartMs = -1;
    int m_fontPx = 22;
    int m_bottomMargin = 0; // 字幕底部额外边距（跟随设置）
    bool m_dragging = false;

    QVector<Subtitle::Cue> m_cues;
    bool m_subEnabled = false;
    bool m_hlOn = true;
    QColor m_hlColor = Theme::colorGold(); // 关键词高亮默认金
    QString m_lastHtml;
    int m_lastWrapW = 0; // 上次折行所用舞台宽度，宽度变化时强制重算

    std::function<void()> m_onExit;
    std::function<void()> m_onTogglePlay;
    std::function<void(qint64)> m_onSeek;
    std::function<void(int)> m_onVolume;
    std::function<void(qreal)> m_onRate;
    std::function<void(bool)> m_onSubtitleToggle;
    std::function<int()> m_onSeekStep;
    std::function<void()> m_onAddMarker;
    std::function<void()> m_onPrevClip; // Ctrl+← 上一标签（全屏转发主窗口 jumpToClip）
    std::function<void()> m_onNextClip; // Ctrl+→ 下一标签
};

} // namespace

VideoPlayerWidget::VideoPlayerWidget(QWidget *parent)
    : QWidget(parent)
{
    setFocusPolicy(Qt::StrongFocus); // 让 ←/→ 在视频区域可做快退快进
    setAcceptDrops(true);            // 拖视频文件到画面直接播放（不必拖进课程列表）
    // 应用级快捷键路由：事件过滤装在 qApp 上，播放快捷键不再依赖播放器持有焦点
    //（eventFilter 的 KeyPress 分支见下；析构时摘除）
    qApp->installEventFilter(this); // qApp 宏：QObject 实例方法非静态
    buildUi();
    connect(m_player, &QMediaPlayer::playbackStateChanged, this,
            &VideoPlayerWidget::onPlayerStateChanged);
    connect(m_player, &QMediaPlayer::mediaStatusChanged, this,
            &VideoPlayerWidget::onMediaStatusChanged);
    connect(m_player, &QMediaPlayer::durationChanged, this,
            &VideoPlayerWidget::onDurationChanged);
    connect(m_player, &QMediaPlayer::positionChanged, this,
            &VideoPlayerWidget::onPositionChanged);

    // 解码帧 -> 自绘视频面板（在 GUI 线程转换绘制）
    connect(m_sink, &QVideoSink::videoFrameChanged, this, [this](const QVideoFrame &frame) {
        if (!frame.isValid())
            return;
        // 最小化/隐藏时不做任何处理（增强链/场景采样全部跳过，省 CPU），恢复显示后自动继续。
        // 全屏例外：全屏时本部件是 hide() 的（画面挂在全屏舞台），不能误判为隐藏。
        // 注意 isMinimized() 只对顶层窗口有意义——本控件是子控件，必须问 window()
        const bool fullscreen = m_fullscreenStage != nullptr;
        if (!fullscreen && (window()->isMinimized() || !isVisible()))
            return;
        QImage img = frame.toImage();
        if (img.isNull())
            return;
        m_lastRaw = img;
        // 视频未加载不进行画质调整（理论上无帧时回调不触发，这里双保险）。
        // 正在播 AI 画质重制副本时旁路实时增强链（副本已是离线重制画面，再叠实时链=二次增强）
        if (m_enhanceOn && m_fxWorker && hasMedia() && m_remasterActiveFile.isEmpty())
            m_fxWorker->submit(img, m_player ? m_player->position() : 0); // 滤镜/Agent 在后台线程执行
        else
            m_view->setImage(img);   // 未开滤镜：原帧直通，保证流畅

        // 实时场景帧差采样（350ms 一次，64px 小图 HSV 直方图）——断点检测与画质 Agent 共用
        // 这一次分析：Agent 拿"场景突变"重置状态机，断点检测按门限+去重发候选
        if (!m_sceneDetector)
            return;
        const qint64 pos = m_player->position();
        const qint64 dur = m_player->duration();
        if (dur <= 0 || pos < 0 || pos >= dur)
            return;
        if (pos - m_lastSceneSampleMs < 350)
            return;
        // 跳转/拖动会造成相邻采样时间差很大，重建基准避免误报
        if (m_lastSceneFrameMs >= 0 && qAbs(pos - m_lastSceneFrameMs) > 3000)
            m_sceneDetector->reset();
        m_lastSceneFrameMs = pos;
        m_lastSceneSampleMs = pos;

        const QImage small = img.scaled(64, 64, Qt::KeepAspectRatio, Qt::FastTransformation);
        const float diff = m_sceneDetector->addFrame(small);
        if (diff >= 0.5f) { // 阈值与 m_sceneDetector 构造值同源（0.5f），勿在此另写一数
            // 画质 Agent：场景突变 → 评估中重置计数 / 已锁定回评估中
            m_enhanceAgent.notifySceneChange();
            // 断点场景检测：开关 + 距上次发出 ≥8s
            // 断点场景候选：距上次发出 ≥8s（常开——场景断点是文档化功能，此前开关从未被
            // 调用过导致从未生效，现随检测器常驻一并修复）
            if (pos - m_lastSceneEmitMs >= 8000) {
                m_lastSceneEmitMs = pos;
                emit sceneClipCandidate(pos);
            }        }
    });

    // 滤镜后台线程：结果经队列回到 GUI 线程画到画面
    m_fxWorker = new VideoFxWorker;
    m_fxWorker->setResultSink([this](const QImage &out) {
        QMetaObject::invokeMethod(this, [this, out]() { m_view->setImage(out); },
                                  Qt::QueuedConnection);
    });
    m_fxWorker->configure(VideoFx::Options{}); // 默认全关（设置页四段参数随后推入）

    // 画质 Agent 状态流转：工作线程回调 → 队列回 GUI → 信号（主窗口刷徽章/日志）
    m_enhanceAgent.setStateCallback(
        [this](int state, const VideoFx::Options &params, const QString &reason) {
            const QString summary = QStringLiteral("%1 ｜ 色彩%2 降噪%3 亮度%4 锐化%5 ｜ ffmpeg: %6")
                                        .arg(reason)
                                        .arg(params.vivid.strength)
                                        .arg(params.denoise.strength)
                                        .arg(params.tone.strength)
                                        .arg(params.sharpen.strength)
                                        .arg(VideoFx::toFfmpegChain(params));
            QMetaObject::invokeMethod(
                this,
                [this, state, summary]() {
                    m_enhanceAgentSummary = summary;
                    emit enhanceAgentStateChanged(state, summary);
                },
                Qt::QueuedConnection);
        });
    applySubtitleStyle(); // 用默认文字颜色/字号刷新普通叠加样式
}

VideoPlayerWidget::~VideoPlayerWidget()
{
    qApp->removeEventFilter(this); // qApp 级过滤器必须显式摘除
    delete m_fxWorker; // 停线程(join)后再析构其余成员
    m_fxWorker = nullptr;
}

void VideoPlayerWidget::applyPreferredAudioDevice()
{
    if (!m_audio)
        return;
    const QList<QAudioDevice> outs = QMediaDevices::audioOutputs();
    if (outs.isEmpty())
        return;
    // 名称启发式判断蓝牙设备（不同厂商描述差异大，按常见关键字匹配）
    auto isBluetooth = [](const QString &name) {
        const QString n = name.toLower();
        return n.contains(QStringLiteral("蓝牙")) || n.contains(QStringLiteral("bluetooth"))
               || n.contains(QStringLiteral("airpods")) || n.contains(QStringLiteral("buds"))
               || n.contains(QStringLiteral("freebuds"));
    };
    // 优先级：蓝牙设备 > 系统默认设备(含本机自带) > 第一个可用设备
    QAudioDevice pick;
    for (const QAudioDevice &d : outs) {
        if (isBluetooth(d.description())) {
            pick = d;
            break;
        }
    }
    if (pick.isNull())
        for (const QAudioDevice &d : outs) {
            if (d.isDefault()) {
                pick = d;
                break;
            }
        }
    if (pick.isNull())
        pick = outs.first();
    if (pick.id() != m_audio->device().id()) {
        Logger::instance().info(QStringLiteral("音频输出切换：%1").arg(pick.description()));
        m_audio->setDevice(pick);
    }
}

void VideoPlayerWidget::buildUi()
{
    m_player = new QMediaPlayer(this);
    m_audio = new QAudioOutput(this);
    m_audio->setVolume(0.7);
    m_player->setAudioOutput(m_audio);
    // 音频输出设备：优先蓝牙耳机/音箱，其次系统默认（含本机自带）；
    // 系统设备变化(蓝牙连上/断开)时自动热切换
    applyPreferredAudioDevice();
    connect(&m_mediaDevices, &QMediaDevices::audioOutputsChanged, this,
            &VideoPlayerWidget::applyPreferredAudioDevice);

    m_sink = new QVideoSink(this);
    m_player->setVideoOutput(m_sink);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // ---- 窗口模式底部控制栏（进度条+控制栏）：浮层**常显**（2026-09-27 用户要求取消
    // 自动隐藏；此前为“播放中鼠标静止 2s → 整条隐藏，移动显形”的 FullscreenStage 同款节奏）。
    // 保留浮层（而非布局子项）：hide 引发的视频区拉伸重排问题不再存在，但布局不动最稳。
    m_lowerBar = new QWidget(this);
    m_lowerBar->setObjectName(QStringLiteral("lowerBar"));
    auto *lowerLay = new QVBoxLayout(m_lowerBar);
    lowerLay->setContentsMargins(0, 0, 0, 0);
    lowerLay->setSpacing(0);
    m_lowerBar->installEventFilter(this); // 控制栏内鼠标事件仍走过滤器（常显后仅兜底保显）

    // 视频舞台 + 叠加层
    m_stage = new QWidget(this);
    m_stage->setObjectName(QStringLiteral("videoSurface"));
    auto *stageLay = new QVBoxLayout(m_stage);
    stageLay->setContentsMargins(0, 0, 0, 0);
    m_view = new VideoFrameView(m_stage);
    stageLay->addWidget(m_view);

    // 画面叠加层：字幕 + 状态角标（时间只在进度条两侧显示，不占画面）
    m_labelSubtitle = new QLabel(m_stage);
    m_labelSubtitle->hide();
    m_labelSubtitle->setAttribute(Qt::WA_TransparentForMouseEvents, false);
    m_labelSubtitle->setCursor(Qt::PointingHandCursor); // 保留"可点击"手型，悬停不再弹跳转提示
    // （跳转提示 tooltip 已按用户要求去掉，但点击字幕跳转功能保留）

    m_labelBadge = new QLabel(m_stage);
    m_labelBadge->hide();
    m_labelBadge->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_labelBadge->setStyleSheet(QStringLiteral("color:#E6FFB0;background:rgba(30,30,30,150);"
                                               "padding:2px 8px;border-radius:3px;font-size:12px;"));
    // 讲义页码浮层（右上角）：pdf_align 对齐命中时显示"此刻讲到讲义第 N 页"
    m_labelHandoutPage = new QLabel(m_stage);
    m_labelHandoutPage->hide();
    m_labelHandoutPage->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_labelHandoutPage->setStyleSheet(QStringLiteral("color:#8BC7A0;background:rgba(30,30,30,150);"
                                                     "padding:2px 8px;border-radius:3px;font-size:12px;"));
    m_labelSubtitle->setStyleSheet(QStringLiteral("color:white;font-size:18px;font-weight:600;"
                                                  "background:transparent;"));

    root->addWidget(m_stage, 1);

    // 进度条（自绘断点标记）+ 两侧时间：左=当前观看位置，右=总时长
    // （快进/快退只保留 ←/→ 快捷键，不再占控制栏）
    m_seek = new SeekBar(Qt::Horizontal, this);
    m_seek->setRange(0, kSliderMax);
    m_seek->setValue(0);
    m_seek->setEnabled(false);

    auto *seekRow = new QWidget(this);
    auto *seekLay = new QHBoxLayout(seekRow);
    seekLay->setContentsMargins(10, 2, 10, 2);
    seekLay->setSpacing(8);
    m_seekPosLabel = new QLabel(QStringLiteral("00:00:00"), seekRow);
    m_seekDurLabel = new QLabel(QStringLiteral("00:00:00"), seekRow);
    // 定宽：秒数变化时进度条不被挤动。按 13px 字号量宽（此时 QSS 字号尚未应用到控件字体，
    // 直接取 fontMetrics() 会偏窄把末尾数字裁掉）
    QFont timeFont = QApplication::font();
    timeFont.setPixelSize(13);
    const int timeW = QFontMetrics(timeFont).horizontalAdvance(QStringLiteral("00:00:00")) + 6;
    for (QLabel *lab : {m_seekPosLabel, m_seekDurLabel}) {
        lab->setStyleSheet(QStringLiteral("color:#CFCFCF;font-size:13px;background:transparent;"));
        lab->setFixedWidth(timeW);
    }
    seekLay->addWidget(m_seekPosLabel);
    seekLay->addWidget(m_seek, 1);
    seekLay->addWidget(m_seekDurLabel);
    lowerLay->addWidget(seekRow);

    // 控制栏
    auto *controlBar = new QWidget(m_lowerBar);
    auto *ctrl = new QHBoxLayout(controlBar);
    ctrl->setContentsMargins(10, 4, 10, 4);
    ctrl->setSpacing(10);

    m_btnPlay = new QToolButton(controlBar);
    m_btnPlay->setText(QStringLiteral("播放"));

    m_rateCombo = new QComboBox(controlBar);
    m_rateCombo->setFixedWidth(64);
    for (const QString &r : rateOptionStrings())
        m_rateCombo->addItem(r, r.chopped(1).toDouble());
    m_rateCombo->setCurrentIndex(m_rateCombo->findData(1.0));

    m_volumeSlider = new QSlider(Qt::Horizontal, controlBar);
    m_volumeSlider->setObjectName(QStringLiteral("volumeSlider")); // 探针/测试定位用
    m_volumeSlider->setRange(0, 100);
    m_volumeSlider->setValue(70);
    m_volumeSlider->setFixedWidth(80);
    m_volumeSlider->setToolTip(QStringLiteral("音量"));

    m_subtitleCombo = new QComboBox(controlBar);
    m_subtitleCombo->addItem(QStringLiteral("无"));
    m_subtitleCombo->addItem(QStringLiteral("中文"));
    m_subtitleCombo->setFixedWidth(84);
    m_subtitleCombo->setToolTip(QStringLiteral("是否在画面上叠加字幕（本地中文识别）"));

    // 字幕面板开关（勾选后主窗口在视频下方展开字幕编辑面板），放在「全屏」左边
    m_btnSubtitlePanel = new QToolButton(controlBar);
    m_btnSubtitlePanel->setText(QStringLiteral("字幕面板"));
    m_btnSubtitlePanel->setCheckable(true);
    m_btnSubtitlePanel->setToolTip(
        QStringLiteral("在视频下方展开/收起字幕编辑面板（逐句改词、标关键词、SRT 导入导出）"));

    m_btnFullscreen = new QToolButton(controlBar);
    m_btnFullscreen->setText(QStringLiteral("全屏"));

    ctrl->addWidget(m_btnPlay);
    ctrl->addWidget(m_rateCombo);
    ctrl->addWidget(m_volumeSlider);
    ctrl->addWidget(m_subtitleCombo);
    ctrl->addStretch();
    ctrl->addWidget(m_btnSubtitlePanel);
    ctrl->addWidget(m_btnFullscreen);
    lowerLay->addWidget(controlBar);

    // 交互连接
    connect(m_btnPlay, &QToolButton::clicked, this, &VideoPlayerWidget::togglePlayPause);
    connect(m_btnFullscreen, &QToolButton::clicked, this, &VideoPlayerWidget::toggleFullscreen);
    connect(m_btnSubtitlePanel, &QToolButton::toggled, this,
            &VideoPlayerWidget::subtitlePanelToggled);
    connect(m_rateCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        if (m_rateCombo->currentData().isValid())
            setRate(m_rateCombo->currentData().toDouble());
    });
    connect(m_volumeSlider, &QSlider::valueChanged, this, &VideoPlayerWidget::setVolume);
    connect(m_subtitleCombo, &QComboBox::currentIndexChanged, this, [this](int idx) {
        emit subtitleToggleRequested(idx == 1);
    });

    connect(m_seek, &QSlider::sliderPressed, this, &VideoPlayerWidget::onSeekPressed);
    connect(m_seek, &QSlider::sliderMoved, this, &VideoPlayerWidget::onSeekMoved);
    connect(m_seek, &QSlider::sliderReleased, this, [this]() {
        if (durationMs() <= 0) {
            m_seeking = false;
            return;
        }
        const qint64 ms = static_cast<qint64>(m_seek->value()) * durationMs() / kSliderMax;
        // 与 seekToMs 同口径：让位两段式恢复校验 + 画质 Agent 重回评估
        //（此前拖进度条直达 setPosition，武装期内会被校验强拉回恢复目标）
        m_restoreTarget = -1;
        m_player->setPosition(ms);
        m_enhanceAgent.reset(QStringLiteral("播放跳转，重新评估"));
        m_endReached = false;
        m_endPaused = false;
        m_seeking = false;
    });

    m_view->installEventFilter(this);
    m_stage->installEventFilter(this);
    m_labelSubtitle->installEventFilter(this);

    connect(m_player, &QMediaPlayer::playbackStateChanged, this, [this](QMediaPlayer::PlaybackState st) {
        if (m_fullscreenStage) {
            auto *fs = static_cast<FullscreenStage *>(m_fullscreenStage);
            fs->setPlaying(st == QMediaPlayer::PlayingState);
        }
    });

    // 浮层控制栏内所有后代控件装过滤：Qt 事件不冒泡，鼠标在滑杆/按钮上移动时
    // 否则收不到 Move，会在用户操作控制栏时被 2s 计时藏掉
    for (QWidget *child : m_lowerBar->findChildren<QWidget *>())
        child->installEventFilter(this);
    m_lowerBar->raise();
    repositionLowerBar();
}

bool VideoPlayerWidget::openMedia(const QString &filePath)
{
    const QFileInfo info(filePath);
    if (!info.exists() || !info.isFile()) {
        emit statusMessage(QStringLiteral("文件不存在：%1").arg(filePath));
        Logger::instance().warn(QStringLiteral("打开媒体失败（不存在）：%1").arg(filePath));
        return false;
    }
    m_player->stop();
    m_logicalPath = info.absoluteFilePath();
    m_loadedPath = m_logicalPath;
    m_denoiseActiveFile.clear();
    m_restoreTarget = -1; // 换片清旧武装：续播由 m_pendingRestorePos 重新武装
    // 换片后画面特性全变：画质 Agent 清空场景记忆、重回评估中；滤镜工作线程
    // 清静止跳帧缓存（上片收敛帧不得带进新片）
    m_enhanceAgent.clearSceneMemory();
    m_enhanceAgent.reset(QStringLiteral("打开新视频，重新评估"));
    if (m_fxWorker)
        m_fxWorker->resetForNewMedia();
    m_remasterActiveFile.clear(); // 换片后重制副本活动态自然失效（副本挂在原片路径上）
    // 续播：加载完成（LoadedMedia）时由 onMediaStatusChanged 统一恢复位置并开播——
    // 与降噪换源的恢复共用同一机制，避免“LoadedMedia 时机 seek 丢失”的问题
    m_pendingRestorePos = m_resumePosMs > 5000 ? m_resumePosMs : -1;
    m_pendingRestorePlay = true;
    m_resumePosMs = -1;
    m_view->clear();
    m_labelSubtitle->hide();
    m_activeCueStartMs = -1;
    m_endReached = false;
    m_endPaused = false;

    // 音频降噪开着：已有降噪副本直接播副本；没有则发信号请求生成（主窗口入任务队列，
    // 队列串行 + 生成进程降优先级，不会与起播解码抢资源），就绪后 applyDenoiseCopyIfActive 换源
    QString actual = m_logicalPath;
    if (m_denoiseAudioOn) {
        const QString cached = denoisedCachePath(m_logicalPath);
        if (QFileInfo::exists(cached)) {
            actual = cached;
        } else {
            emit denoiseCopyRequested(m_logicalPath);
        }
    }
    // 画质增强开着且已有 AI 画质重制副本（配置指纹命中）：优先播重制版
    //（重制版画面已含增强，实时链自动旁路；降噪副本与重制副本同时存在时重制版优先——
    //  它的画面/音轨都是重制产物。此处只查不触发生成，副本由用户在画质页/右键显式发起）
    if (m_enhanceOn) {
        const QString rc = findRemasterCopy(m_logicalPath);
        if (QFileInfo::exists(rc)) {
            actual = rc;
            m_remasterActiveFile = rc;
        }
    }
    m_loadedPath = actual; // 播的可能是副本：实际媒体路径随之（换源判定依赖它）

    m_player->setSource(QUrl::fromLocalFile(actual));
    m_player->play();
    m_seek->setEnabled(true);
    setFocus(Qt::OtherFocusReason); // 打开即让 ←/→ 快退快进可用
    Logger::instance().info(QStringLiteral("正在打开视频：%1%2")
                                .arg(info.fileName(),
                                     actual == m_logicalPath
                                         ? QString()
                                         : QStringLiteral("（降噪音频版）")));
    return true;
}

void VideoPlayerWidget::shutdownPlayback()
{
    if (!m_player)
        return;
    // 断开媒体信号，防止关闭期间回调整到半析构的 widget
    disconnect(m_player, nullptr, this, nullptr);
    m_player->stop();
    if (m_player->mediaStatus() != QMediaPlayer::NoMedia)
        m_player->setSource(QUrl());
    // 有超时地等后端回到 NoMedia，规避 seek 进行中销毁造成的退出死锁
    QDeadlineTimer deadline(1500);
    while (m_player->mediaStatus() != QMediaPlayer::NoMedia && !deadline.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 20);
        QThread::msleep(5);
    }
    if (m_player->mediaStatus() == QMediaPlayer::NoMedia)
        Logger::instance().info(QStringLiteral("播放器已安全下线"));
    else
        Logger::instance().warn(QStringLiteral("播放器下线超时（媒体状态 %1）")
                                    .arg(m_player->mediaStatus()));
}

qint64 VideoPlayerWidget::durationMs() const
{
    return m_player->duration();
}

qint64 VideoPlayerWidget::positionMs() const
{
    return m_player->position();
}

bool VideoPlayerWidget::hasMedia() const
{
    return !m_logicalPath.isEmpty();
}

bool VideoPlayerWidget::isPlaying() const
{
    return m_player->playbackState() == QMediaPlayer::PlayingState;
}

void VideoPlayerWidget::togglePlayPause()
{
    if (!hasMedia()) {
        emit statusMessage(QStringLiteral("请先打开一个视频文件"));
        return;
    }
    if (m_player->playbackState() == QMediaPlayer::PlayingState) {
        m_player->pause();
        return;
    }
    // 已播到结尾：第一次按下只停在结尾暂停，不自动从头重播；再按一次才重播
    if (m_endReached) {
        if (!m_endPaused) {
            m_endPaused = true;
            updatePlayButton();
            emit statusMessage(QStringLiteral("已到结尾，再次播放将从头重播"));
            return;
        }
        m_endPaused = false;
        m_endReached = false;
        m_restoreTarget = -1; // 重播让位两段式恢复校验（旧武装目标不得在新一轮播放生效）
        m_player->setPosition(0);
        m_player->play();
        return;
    }
    m_player->play();
}

void VideoPlayerWidget::setRate(qreal rate)
{
    m_currentRate = rate;
    m_player->setPlaybackRate(rate);
    const int idx = m_rateCombo->findData(rate);
    if (idx >= 0) {
        QSignalBlocker blocker(m_rateCombo);
        m_rateCombo->setCurrentIndex(idx);
    }
    if (m_fullscreenStage)
        static_cast<FullscreenStage *>(m_fullscreenStage)->setRate(rate);
}

void VideoPlayerWidget::setVolume(int percent)
{
    const qreal v = qBound<qreal>(0.0, percent / 100.0, 1.0);
    m_audio->setVolume(v);
    // 全屏里调音量后，主界面控制栏滑条需保持一致
    if (m_volumeSlider) {
        QSignalBlocker blocker(m_volumeSlider);
        m_volumeSlider->setValue(qBound(0, percent, 100));
    }
    // 主入口的音量变化（含全屏 ↑/↓ 回调）需回写全屏音量条，
    // 否则全屏按键每次都从旧的滑条值起步，音量会在第一次按键后卡住
    if (m_fullscreenStage)
        static_cast<FullscreenStage *>(m_fullscreenStage)->setVolume(qBound(0, percent, 100));
}

void VideoPlayerWidget::seekToMs(qint64 ms)
{
    // 显式跳转让位两段式恢复校验：武装期内用户/指令 seek 后若被校验强拉回恢复目标，
    // 手动跳转就失效了（理论边界，恢复窗口通常 <1s，防御性消除）。恢复链路自身的
    // 补 seek 直调 m_player->setPosition，不经本函数，不受影响。
    m_restoreTarget = -1;
    m_player->setPosition(ms);
    m_endReached = false;
    m_endPaused = false;
    // 跳转后画面/重点片段环境都变了，画质 Agent 重回评估中
    m_enhanceAgent.reset(QStringLiteral("播放跳转，重新评估"));
}

void VideoPlayerWidget::setSeekStepSeconds(int seconds)
{
    m_seekStepSec = qBound(5, seconds, 30);
    Logger::instance().info(QStringLiteral("快进/快退步长：%1 秒").arg(m_seekStepSec));
}

// 应用级播放快捷键路由（2026-10-16 快捷键失效修复）：事件过滤装在 qApp 上，按键
// 在进入任何控件之前就按"焦点该不该让给播放器"截获。不再依赖播放器持有焦点——
// 此前 ←/→/↑/↓ 挂在本类 keyPressEvent 上，焦点一离开播放器（点过课程列表/面板/
// 音量条）即失效；空格/B 是菜单 QAction，会被聚焦控件吞掉（按钮吃空格做激活、
// 列表吃空格做选中）。全屏也走同一路由（FullscreenStage 的键盘处理保持为兜底）。
// 返回 true = 本键已被播放器消费（调用方终止投递）。
bool VideoPlayerWidget::routeHotkey(QKeyEvent *ke)
{
    if (ke->modifiers() != Qt::NoModifier)
        return false; // 组合键不归播放器（Ctrl+←/→ 标签跳转：普通窗口 QAction/全屏 stage）
    if (!hasMedia())
        return false;
    // 焦点窗口不属于播放器地盘（助手窗/知识窗/设置对话框等独立顶层）不抢；
    // 无焦点窗口（activeWindow 为空，如启动初期）放行给播放器
    if (QWidget *active = QApplication::activeWindow()) {
        const bool ours = active == window()
                          || (m_fullscreenStage && active == m_fullscreenStage);
        if (!ours)
            return false;
    }
    // 焦点控件自己要用这些键的（文本输入/列表/组合框等）不抢
    QWidget *focus = QWidget::focusWidget();
    if (focus && hotkeyPassWidget(focus))
        return false;
    switch (ke->key()) {
    case Qt::Key_Space:
        togglePlayPause();
        ke->accept();
        return true;
    case Qt::Key_Left:
        seekByStep(-1);
        ke->accept();
        return true;
    case Qt::Key_Right:
        seekByStep(1);
        ke->accept();
        return true;
    case Qt::Key_Up:
        nudgeVolume(1);
        ke->accept();
        return true;
    case Qt::Key_Down:
        nudgeVolume(-1);
        ke->accept();
        return true;
    case Qt::Key_B:
        emit addMarkerRequested();
        ke->accept();
        return true;
    default:
        return false;
    }
}

// ↑/↓ 音量微调（步长 1，0~100），与全屏行为一致
void VideoPlayerWidget::nudgeVolume(int direction)
{
    const int cur = m_volumeSlider ? m_volumeSlider->value() : 70;
    setVolume(cur + direction);
}

// 普通窗口 ←/→ 快退快进兜底（正常已被 qApp 级 routeHotkey 先行消费；
// 保留以覆盖直接投递到本控件的合成按键事件）
void VideoPlayerWidget::keyPressEvent(QKeyEvent *event)
{
    if (!m_fullscreenStage && event->modifiers() == Qt::NoModifier) {
        if (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right) {
            seekByStep(event->key() == Qt::Key_Right ? 1 : -1);
            event->accept();
            return;
        }
        // 普通窗口 ↑/↓ 调音量（步长 1，范围 0~100），与全屏行为一致
        if (event->key() == Qt::Key_Up || event->key() == Qt::Key_Down) {
            const int cur = m_volumeSlider ? m_volumeSlider->value() : 70;
            setVolume(event->key() == Qt::Key_Up ? cur + 1 : cur - 1);
            event->accept();
            return;
        }
    }
    QWidget::keyPressEvent(event);
}

// ←/→ 快进快退：步长来自设置（5~30 秒），并在状态栏给出反馈
void VideoPlayerWidget::seekByStep(int direction)
{
    if (!hasMedia() || durationMs() <= 0)
        return;
    const qint64 stepMs = qint64(m_seekStepSec) * 1000;
    const qint64 target = qBound<qint64>(0, positionMs() + direction * stepMs, durationMs());
    seekToMs(target);
    emit statusMessage(QStringLiteral("%1 %2 秒 → %3")
                           .arg(direction > 0 ? QStringLiteral("快进") : QStringLiteral("快退"))
                           .arg(m_seekStepSec)
                           .arg(formatMs(target)));
}

QString VideoPlayerWidget::formatMs(qint64 ms)
{
    return MediaUtils::formatHms(ms); // 统一口径：状态栏/全屏时间显示
}

void VideoPlayerWidget::updatePlayButton()
{
    m_btnPlay->setText(isPlaying() ? QStringLiteral("暂停") : QStringLiteral("播放"));
}

void VideoPlayerWidget::onPlayerStateChanged(QMediaPlayer::PlaybackState state)
{
    updatePlayButton();
    emit playbackStateChanged(state == QMediaPlayer::PlayingState);
}

void VideoPlayerWidget::onMediaStatusChanged(QMediaPlayer::MediaStatus status)
{
    if (status == QMediaPlayer::EndOfMedia) {
        m_endReached = true;
        m_seek->setValue(kSliderMax);
        updatePlayButton();
    } else if (status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia) {
        // 媒体真正就绪时对外发一次 mediaLoaded。此前该信号只在 onDurationChanged 里发，
        // 重开同一视频时后端时长值不变、不重发 durationChanged → 订阅链（知识面板绑定/
        // 字幕缓存装载/断点静音同步）整条跳过，面板停在「未选择视频」占位态。
        // 只在 LoadedMedia 发（BufferedMedia 播放中会反复触发）；订阅方均已幂等，
        // 与 durationChanged 的那次重复触发无害（startFor 同视频重入早退）。
        if (status == QMediaPlayer::LoadedMedia)
            emit mediaLoaded(m_logicalPath, durationMs());
        // 降噪换源后恢复播放位置/状态（openMedia 正常打开时 pending 为 -1 跳过；
        // openMedia 设置的 pending 即“续播位置”，在这里恢复最可靠）。
        // 先进播放/暂停态再 setPosition；若这次 seek 仍被吞，由 onPositionChanged 的
        // 恢复校验补一次（m_restoreTarget）
        if (m_pendingRestorePos >= 0) {
            const qint64 target = m_pendingRestorePos;
            const bool shouldPlay = m_pendingRestorePlay;
            m_pendingRestorePos = -1;
            m_pendingRestorePlay = false;
            // 先 seek 到目标位置、再进播放/暂停态——让“播放态”最后生效，
            // 否则降噪换源后容易停在暂停态等用户点播放；位置被 ffmpeg 后端吞掉时
            // 由 onPositionChanged 的 m_restoreTarget 校验补 seek。
            m_player->setPosition(target);
            if (target > 0)
                m_restoreTarget = target; // 武装位置校验
            if (shouldPlay)
                m_player->play();
            else
                m_player->pause();
            Logger::instance().info(QStringLiteral("已恢复播放位置：%1（%2）")
                                        .arg(formatMs(target),
                                             shouldPlay ? QStringLiteral("播放") : QStringLiteral("暂停")));
        }
        Logger::instance().info(QStringLiteral("媒体就绪，时长 %1").arg(formatMs(durationMs())));
    } else if (status == QMediaPlayer::InvalidMedia) {
        emit statusMessage(QStringLiteral("无法播放该媒体：%1").arg(m_loadedPath));
        Logger::instance().error(QStringLiteral("媒体无效：%1").arg(m_loadedPath));
    }
}

void VideoPlayerWidget::onDurationChanged(qint64 ms)
{
    m_seekDurLabel->setText(formatMs(ms));
    if (auto *bar = static_cast<SeekBar *>(m_seek))
        bar->setDurationMs(ms);
    if (m_fullscreenStage) {
        auto *fs = static_cast<FullscreenStage *>(m_fullscreenStage);
        fs->setDuration(ms);
        fs->setPosition(m_player->position());
    }
    // 对外一律发逻辑路径：降噪换源后字幕/断点/静音等订阅方不受影响。
    // 注意 onMediaStatusChanged(LoadedMedia) 也会发同一信号（重开同视频时本信号
    // 因时长未变不再触发，LoadedMedia 那次是唯一通知）——订阅方须容忍重复触发。
    emit mediaLoaded(m_logicalPath, ms);
}

void VideoPlayerWidget::setClipMarkers(const QVector<ClipMarker> &markers)
{
    m_clipMarkers = markers;
    if (auto *bar = static_cast<SeekBar *>(m_seek))
        bar->setMarkers(markers);
}

void VideoPlayerWidget::onPositionChanged(qint64 ms)
{
    // 换源/续播恢复校验：LoadedMedia 时的 setPosition 可能被 ffmpeg 后端吞掉
    //（首个位置回报仍≈0 → 用户看到“重头播放”）。发现没到目标就补一次 seek，
    // 到位（或用户已手动seek过目标附近）即解除。
    if (m_restoreTarget > 0) {
        if (ms < m_restoreTarget - 2000) {
            m_player->setPosition(m_restoreTarget);
            return;
        }
        m_restoreTarget = -1;
    }
    if (!m_seeking)
        m_seekPosLabel->setText(formatMs(ms)); // 拖动中让位给目标时间预览
    if (!m_seeking && durationMs() > 0)
        m_seek->setValue(static_cast<int>(ms * kSliderMax / durationMs()));
    // 公开位置节流回报（讲义页码浮层等外部消费；页码粒度 500ms 足够）
    if (m_lastPosSignalMs < 0 || ms - m_lastPosSignalMs >= 500 || ms < m_lastPosSignalMs) {
        m_lastPosSignalMs = ms;
        emit positionMsChanged(ms);
    }
    if (m_fullscreenStage) {
        auto *fs = static_cast<FullscreenStage *>(m_fullscreenStage);
        fs->setPosition(ms);
    }
    updateSubtitle(ms);
}

void VideoPlayerWidget::setEnhanceEnabled(bool on)
{
    m_enhanceOn = on;
    Logger::instance().info(QStringLiteral("实时画质增强：%1").arg(on ? QStringLiteral("ON") : QStringLiteral("OFF")));
    if (hasMedia()) {
        if (on) {
            // 已有 AI 画质重制副本（配置指纹命中）直接无缝换到重制版（实时链随之旁路）
            applyRemasterCopyIfActive(m_logicalPath);
        } else if (!m_remasterActiveFile.isEmpty()) {
            swapPlaybackTo(m_logicalPath, m_logicalPath); // 关增强：切回原片
        }
    }
    applyFxConfig();
}

void VideoPlayerWidget::setDenoiseEnabled(bool on)
{
    m_denoiseAudioOn = on;
    Logger::instance().info(QStringLiteral("音频降噪：%1").arg(on ? QStringLiteral("ON") : QStringLiteral("OFF")));
    if (!hasMedia())
        return;
    if (on) {
        // 已有降噪副本直接无缝换源；没有则发信号请求生成（主窗口入任务队列，界面可见可取消）
        const QString cached = DenoisePreset::denoisedCachePath(m_logicalPath);
        if (QFileInfo::exists(cached)) {
            applyDenoiseCopyIfActive(m_logicalPath);
        } else if (m_denoiseActiveFile.isEmpty()) {
            emit denoiseCopyRequested(m_logicalPath);
        }
    } else if (!m_denoiseActiveFile.isEmpty()) {
        swapPlaybackTo(m_logicalPath, m_logicalPath); // 切回原声
    }
}

void VideoPlayerWidget::setEnhanceSettings(const VideoFx::Options &opt)
{
    m_enhanceOpt = opt;
    applyFxConfig();
}

// ---- 画质 Agent（智能增强模式）----

void VideoPlayerWidget::setEnhanceAgentMode(bool on)
{
    if (m_enhanceAgentMode == on)
        return;
    m_enhanceAgentMode = on;
    Logger::instance().info(QStringLiteral("画质增强模式：%1")
                                .arg(on ? QStringLiteral("智能 Agent") : QStringLiteral("手动")));
    applyFxConfig();
}

void VideoPlayerWidget::setKeySegments(const QVector<QPair<qint64, qint64>> &segments)
{
    m_enhanceAgent.setKeySegments(segments); // 协作接口：内容 Agent 的重点片段时间戳
}

void VideoPlayerWidget::applyEnhanceUserOffsets(int vivid, int denoise, int tone, int sharpen)
{
    // 用户微调：AI 冻结当前基调，应用 基调+偏移；画面大变后 AI 重检测并叠加偏移
    m_enhanceAgent.applyUserOffsets(vivid, denoise, tone, sharpen);
    // 暂停/无新帧时也要立即可见：重投当前帧让微调结果马上显示
    if (m_enhanceOn && !m_lastRaw.isNull() && hasMedia())
        m_fxWorker->submit(m_lastRaw, m_player ? m_player->position() : 0);
}

void VideoPlayerWidget::clearEnhanceUserOffsets()
{
    m_enhanceAgent.clearUserOffsets(); // 恢复 AI 全自动
    if (m_enhanceOn && !m_lastRaw.isNull() && hasMedia())
        m_fxWorker->submit(m_lastRaw, m_player ? m_player->position() : 0);
}

// 当前生效参数的等价 FFmpeg 滤镜串（导出联动：导出与播放所见一致）。
// 智能模式用 Agent 最近应用的参数（锁定后即锁定参数），手动模式用四段滑杆参数。
QString VideoPlayerWidget::enhanceFfmpegChain() const
{
    if (!m_enhanceOn)
        return {};
    const VideoFx::Options cur = m_enhanceAgentMode ? m_enhanceAgent.lastApplied() : m_enhanceOpt;
    return VideoFx::toFfmpegChain(cur);
}

QString VideoPlayerWidget::enhancePreferenceJson() const
{
    return m_enhanceAgent.preferenceJson();
}

void VideoPlayerWidget::loadEnhancePreferenceJson(const QString &json)
{
    m_enhanceAgent.loadPreferenceJson(json);
}

// 画质 Agent 实时状态文本（设置页 0.5s 轮询展示）；未加载视频时不显示运行参数
QString VideoPlayerWidget::enhanceAgentStatusText() const
{
    if (!hasMedia())
        return QStringLiteral("待视频：未加载视频，不进行画质调整。\n"
                              "打开视频并开启工具栏「画质增强」后，这里实时显示 Agent 的评估与调参。");
    if (!m_enhanceOn)
        return QStringLiteral("未开启：视频已加载，但工具栏「画质增强」总开关未打开。");
    if (!m_enhanceAgentMode)
        return QStringLiteral("手动模式：参数由设置页滑杆直接控制，Agent 未运行。");

    const VideoFx::Options cur = m_enhanceAgent.lastApplied(); // 无锁快照，不阻塞工作线程
    const QString stateText =
        m_enhanceAgent.state() == EnhanceAgent::Locked
            ? QStringLiteral("已锁定（参数固定，仅低频心跳监测画面变化）")
            : QStringLiteral("评估中（逐帧感知→决策→执行→自检）");
    QString text = QStringLiteral("状态：%1\n"
                                  "当前参数：色彩 %2 ｜ 降噪 %3 ｜ 亮度 %4 ｜ 锐化 %5"
                                  "（强度 0~100，0=该段不调整）\n"
                                  "优化方式：按信息区（非白底区域）特征自动调参——信息区偏暗→"
                                  "提亮暗部（白底/高光不动），灰淡→色彩，噪多→降噪，模糊→锐化；"
                                  "课件/白底画面自动克制色彩防染色；画质越差力度越放开；"
                                  "AI/手动断点的重点片段内更激进")
                       .arg(stateText)
                       .arg(cur.vivid.strength)
                       .arg(cur.denoise.strength)
                       .arg(cur.tone.strength)
                       .arg(cur.sharpen.strength);
    const QString chain = VideoFx::toFfmpegChain(cur);
    if (!chain.isEmpty())
        text += QStringLiteral("\n等价滤镜：%1").arg(chain);
    if (!m_enhanceAgentSummary.isEmpty())
        text += QStringLiteral("\n最近流转：%1").arg(m_enhanceAgentSummary);
    const QString diag = m_enhanceAgent.diagnosis(); // 退化诊断（块效应/低清模糊引导）
    if (!diag.isEmpty())
        text += QStringLiteral("\n诊断：%1").arg(diag);
    const int lvl = VideoFx::degradeLevel(); // 负载降级阶梯当前级数
    if (lvl > 0)
        text += QStringLiteral("\n负载降级：L%1（%2）")
                    .arg(lvl)
                    .arg(lvl >= 4 ? QStringLiteral("整链旁路保流畅")
                                  : lvl >= 2 ? QStringLiteral("已降工作分辨率")
                                             : QStringLiteral("已暂时停用降噪"));
    return text;
}

QWidget *VideoPlayerWidget::videoSurfaceWidget() const
{
    return m_view; // 视频画面区域（主窗口的切换按钮与其等高对齐）
}

int VideoPlayerWidget::lowerBarHeight() const
{
    // 窗口模式浮层控制栏（进度条+控制栏）的高度；主窗口的右栏面板底部垫条与
    // 切换条底边都截止在它的顶线，实现"面板与视频等高"的对齐
    return m_lowerBar ? m_lowerBar->sizeHint().height() : 0;
}

void VideoPlayerWidget::applyFxConfig()
{
    if (!m_fxWorker)
        return;
    if (m_enhanceOn && m_enhanceAgentMode) {
        // 智能 Agent 模式：worker 逐帧走 Agent（感知→决策→约束→执行→自检）
        m_fxWorker->setProcessHook([this](const QImage &f, qint64 pos) {
            return m_enhanceAgent.process(f, pos);
        });
        m_fxWorker->configure(VideoFx::Options{}); // 钩子接管执行，固定参数不用
    } else {
        // 手动模式：四段固定参数直通滤镜链
        m_fxWorker->setProcessHook({});
        m_fxWorker->configure(m_enhanceOn ? m_enhanceOpt : VideoFx::Options{});
    }
    // 静态跳帧门：仅当 Agent 已锁定（参数稳定，复用输出=恒等）或手动模式时允许；
    // 评估中的画面必须逐帧喂给 Agent 收敛，不能跳
    m_fxWorker->setStillnessGate([this]() {
        return !m_enhanceAgentMode || m_enhanceAgent.state() == EnhanceAgent::Locked;
    });
    // 暂停时开/关滤镜也能立刻在当前帧上看到效果（视频未加载则不动）
    if (m_enhanceOn && !m_lastRaw.isNull() && hasMedia())
        m_fxWorker->submit(m_lastRaw, m_player ? m_player->position() : 0);
}

// ---- 音频降噪（副本由任务队列生成，本控件负责换源与应用） ----

// 缓存键 = 路径+大小+mtime 的哈希；源文件变化自动失效
QString VideoPlayerWidget::denoisedCachePath(const QString &logicalPath) const
{
    return DenoisePreset::denoisedCachePath(logicalPath);
}

// 副本生成完毕（任务队列回调）：若降噪仍开着且仍在播该视频 → 无缝换源
void VideoPlayerWidget::applyDenoiseCopyIfActive(const QString &logicalPath)
{
    if (!m_denoiseAudioOn || logicalPath.isEmpty() || !hasMedia()
        || m_logicalPath != logicalPath)
        return;
    // 重制副本在播时让位（重制优先是既定契约）：重制版画面/音轨都是重制产物，
    // 降级换到"原片画面+降噪音轨"会丢掉重制画面，且重制旁路仍生效导致增强失效
    if (!m_remasterActiveFile.isEmpty())
        return;
    const QString cached = DenoisePreset::denoisedCachePath(logicalPath);
    if (QFileInfo::exists(cached) && m_loadedPath != cached)
        swapPlaybackTo(cached, logicalPath);
}

// 移除课程等“彻底清理”时删除该视频的降噪副本。
// 正在播放的副本不动（文件被占用删除也只会失败），切走后不再引用。
void VideoPlayerWidget::removeDenoiseCopy(const QString &logicalPath)
{
    if (logicalPath.isEmpty())
        return;
    const QString cached = denoisedCachePath(logicalPath);
    if (cached == m_denoiseActiveFile)
        return;
    QFile::remove(cached);
    QFile::remove(cached + QStringLiteral(".part"));
}

// ---- AI 画质重制副本（离线重制管线产物；开「画质增强」时优先播放它） ----

// 副本生成完毕（任务队列回调）：若画质增强开着且仍在播该视频 → 无缝换到重制版。
// 换源后实时增强链自动旁路（副本已是重制画面，再叠实时链=二次增强）。
void VideoPlayerWidget::applyRemasterCopyIfActive(const QString &logicalPath)
{
    if (!m_enhanceOn || logicalPath.isEmpty() || !hasMedia()
        || m_logicalPath != logicalPath)
        return;
    const QString cached = findRemasterCopy(logicalPath);
    if (QFileInfo::exists(cached) && m_loadedPath != cached) {
        m_remasterActiveFile = cached;
        swapPlaybackTo(cached, logicalPath);
    }
}

// 移除课程等"彻底清理"时删除该视频的重制副本（生成耗时较长，正在生成中的 .part 不动）
void VideoPlayerWidget::removeRemasterCopy(const QString &logicalPath)
{
    if (logicalPath.isEmpty())
        return;
    // 音轨降噪两个键都可能存在（不同时期生成的副本），逐个检查删除
    const QString candidates[] = {Remaster::remasterCachePath(logicalPath, true),
                                  Remaster::remasterCachePath(logicalPath, false)};
    for (const QString &cached : candidates) {
        if (cached == m_remasterActiveFile || cached == m_loadedPath)
            continue; // 在播的副本不删（文件占用也删不掉），切走/关增强后由 TEMP 清理兜底
        QFile::remove(cached);
        QFile::remove(cached + QStringLiteral(".part"));
    }
}

// 降噪配置（算法/强度/模型）变更：换回原声并删除在播的旧副本。
// 旧副本的缓存键含旧配置指纹，设置已改便无法再算出旧键路径——只能靠活动文件指针清理。
// 删除后由主窗口按新配置重新入队生成，完成后 applyDenoiseCopyIfActive 无缝换回降噪版。
void VideoPlayerWidget::invalidateDenoiseCopy()
{
    const QString old = m_denoiseActiveFile;
    if (old.isEmpty())
        return; // 未在播副本（没有/未就绪）：磁盘上没有需要清的旧键文件
    swapPlaybackTo(m_logicalPath, m_logicalPath); // 先换回原声释放文件占用，再删
    QFile::remove(old);
    QFile::remove(old + QStringLiteral(".part"));
}

// 无缝换源：记住位置与播放态，setSource 后在 LoadedMedia 里恢复。
// 字幕/断点/静音全部挂在逻辑路径上，换源不影响它们的显示与数据。
void VideoPlayerWidget::swapPlaybackTo(const QString &actualFile, const QString &logicalPath)
{
    if (!QFileInfo::exists(actualFile))
        return;
    const qint64 pos = positionMs();
    const bool wasPlaying = isPlaying();
    m_restoreTarget = -1; // 清旧武装：LoadedMedia 按 m_pendingRestorePos 重新武装
    m_loadedPath = actualFile;
    // 降噪副本活动态只在切到"降噪副本缓存路径"时记录——任何非原片换源都记成
    // 降噪副本会把重制副本误标（改降噪强度时把它当旧降噪副本删掉；降噪完成时
    // 用降噪音轨顶掉重制画面），两种副本必须分清
    m_denoiseActiveFile = (actualFile != logicalPath
                           && actualFile == DenoisePreset::denoisedCachePath(logicalPath))
                              ? actualFile
                              : QString();
    if (actualFile == logicalPath)
        m_remasterActiveFile.clear(); // 切回原片：重制副本活动态一并清除
    m_pendingRestorePos = pos;
    m_pendingRestorePlay = wasPlaying;
    m_endReached = false;
    m_endPaused = false;
    m_player->setSource(QUrl::fromLocalFile(actualFile));
    const bool back = (actualFile == logicalPath);
    Logger::instance().info(back ? QStringLiteral("已切回原片：%1").arg(QFileInfo(logicalPath).fileName())
                                 : QStringLiteral("已切换到高画质副本：%1").arg(QFileInfo(actualFile).fileName()));
    emit statusMessage(back ? QStringLiteral("已切回原片") : QStringLiteral("已切换到高画质副本"));
}

void VideoPlayerWidget::setBadgeText(const QString &text)
{
    if (text.isEmpty()) {
        m_labelBadge->hide();
        return;
    }
    m_labelBadge->setText(text);
    m_labelBadge->show();
    placeStageOverlays(m_stage);
}

// 徽章悬浮详情（画质 Agent：触发原因/当前参数/等价 ffmpeg 链）
void VideoPlayerWidget::setBadgeToolTip(const QString &tip)
{
    if (m_labelBadge)
        m_labelBadge->setToolTip(tip);
}

// 讲义页码浮层（右上角；空文本隐藏）：主窗口按 pdf_align 区间随播放位置注入
void VideoPlayerWidget::setHandoutPageText(const QString &text)
{
    if (text.isEmpty()) {
        m_labelHandoutPage->hide();
        return;
    }
    m_labelHandoutPage->setText(text);
    m_labelHandoutPage->show();
    placeStageOverlays(m_stage);
}

void VideoPlayerWidget::setSubtitles(const QVector<Subtitle::Cue> &cues)
{
    m_cues = cues;
    std::sort(m_cues.begin(), m_cues.end(),
              [](const Subtitle::Cue &a, const Subtitle::Cue &b) { return a.start < b.start; });
    m_activeCueStartMs = -1; // 字幕集变化即作废同句守卫（同 start 的文本可能已被编辑）
    if (m_cues.isEmpty() || !m_subEnabled) {
        m_labelSubtitle->hide();
    } else {
        updateSubtitle(positionMs());
    }
    syncFullscreenSubtitleState();
}

void VideoPlayerWidget::clearSubtitles()
{
    m_cues.clear();
    m_labelSubtitle->hide();
    m_activeCueStartMs = -1;
    syncFullscreenSubtitleState();
}

void VideoPlayerWidget::setSubtitleEnabled(bool enabled)
{
    m_subEnabled = enabled;
    if (enabled && !m_cues.isEmpty())
        updateSubtitle(positionMs());
    else if (!enabled) {
        m_labelSubtitle->hide();
        m_activeCueStartMs = -1;
    }
    syncFullscreenSubtitleState();
}

void VideoPlayerWidget::setSubtitleHighlightColor(const QColor &color)
{
    m_highlightColor = color;
    applySubtitleStyle();
    if (m_subEnabled && !m_cues.isEmpty())
        updateSubtitle(positionMs());
    syncFullscreenSubtitleState();
}

void VideoPlayerWidget::setSubtitleTextColor(const QColor &color)
{
    m_subTextColor = color;
    applySubtitleStyle();
}

void VideoPlayerWidget::setSubtitleOutline(bool on)
{
    m_subOutline = on;
    applySubtitleStyle();
}

void VideoPlayerWidget::setSubtitleBgOpacity(int percent)
{
    m_subBgOpacity = qBound(0, percent, 80);
    applySubtitleStyle();
}

void VideoPlayerWidget::setSubtitleBottomMargin(int px)
{
    m_subBottomMargin = qBound(0, px, 200);
    placeStageOverlays(m_stage); // 贴底位置随边距变化
    if (m_fullscreenStage)
        static_cast<FullscreenStage *>(m_fullscreenStage)->setBottomMargin(m_subBottomMargin);
}

void VideoPlayerWidget::setSubtitleWeight(int weight)
{
    m_subWeight = qBound(400, weight, 700);
    applySubtitleStyle();
    refreshSubtitleNow(); // 字重影响字宽：同句守卫下立即按新字重重渲染
}

void VideoPlayerWidget::setSubtitleFontSize(int px)
{
    m_subFontPx = qMax(8, px);
    applySubtitleStyle();
    refreshSubtitleNow(); // 字号影响折行：同句守卫下立即按新字号重渲染
}

void VideoPlayerWidget::setSubtitleFontFamily(const QString &family)
{
    m_subFontFamily = family;
    applySubtitleStyle();
    refreshSubtitleNow();
}

void VideoPlayerWidget::applySubtitleStyle()
{
    // 基础色始终用设置里的文字颜色；高亮由渲染时按句覆盖；描边/底条/字重跟随设置
    const QColor color = m_subTextColor;
    m_labelSubtitle->setStyleSheet(subtitleLabelCss(color, m_subFontPx, m_subFontFamily,
                                                    m_subWeight, m_subOutline, m_subBgOpacity));
    m_lastSubHtml.clear(); // 样式变了：同句守卫失效，下一帧按新样式重渲染
    if (m_fullscreenStage) {
        auto *fs = static_cast<FullscreenStage *>(m_fullscreenStage);
        fs->setTextStyle(color, m_subFontPx, m_subFontFamily, m_subWeight, m_subOutline,
                         m_subBgOpacity);
        fs->setBottomMargin(m_subBottomMargin);
    }
}

// 样式/字号变化后立即刷新当前句（不等下一个 positionChanged tick）
void VideoPlayerWidget::refreshSubtitleNow()
{
    if (m_subEnabled && !m_cues.isEmpty())
        updateSubtitle(positionMs());
}

void VideoPlayerWidget::syncFullscreenSubtitleState()
{
    if (!m_fullscreenStage)
        return;
    auto *fs = static_cast<FullscreenStage *>(m_fullscreenStage);
    fs->setSubtitleState(m_cues, m_subEnabled, m_highlightOn, m_highlightColor);
    fs->setSubtitleToggleState(m_subEnabled); // 全屏「字幕」按钮与实际状态一致
    fs->setRate(m_currentRate);
    fs->setPosition(positionMs());
}

void VideoPlayerWidget::setSubtitleComboIndex(int index)
{
    QSignalBlocker blocker(m_subtitleCombo);
    m_subtitleCombo->setCurrentIndex(index);
}

void VideoPlayerWidget::updateSubtitle(qint64 positionMs)
{
    if (!m_subEnabled || m_cues.isEmpty()) {
        m_labelSubtitle->hide();
        return;
    }
    applySubtitleAt(positionMs);
}

void VideoPlayerWidget::applySubtitleAt(qint64 positionMs)
{
    // m_cues 按 start 升序：二分定位最后一个 start<=position 的条目。
    // positionChanged 每 tick 都进来，线性扫描在数千条字幕时是持续开销
    int active = -1;
    int lo = 0;
    int hi = m_cues.size() - 1;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        if (m_cues.at(mid).start <= positionMs) {
            active = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    if (active < 0 || !(positionMs < m_cues.at(active).end)) {
        if (!m_labelSubtitle->isHidden()) {
            m_labelSubtitle->hide();
            m_activeCueStartMs = -1;
            m_lastSubHtml.clear();
            m_lastSubWrapW = 0;
        }
        return;
    }
    const Subtitle::Cue &cue = m_cues.at(active);
    const int avail = m_stage ? m_stage->width() : width();
    // 同句且宽度未变：跳过重折行/重设富文本（与全屏层 m_lastHtml 守卫同款）
    if (cue.start != m_activeCueStartMs || avail != m_lastSubWrapW) {
        const int maxPx = (avail > 0) ? qMax(120, int(qMin(avail * 0.9, double(m_subFontPx) * 34)))
                                      : 760;
        const QFontMetrics fm = subFontMetrics(m_labelSubtitle->font(), m_subFontPx);
        const auto hw = cueHtmlWrapped(cue.text, cue.translation, cue.keywords, m_highlightColor,
                                       m_highlightOn && !cue.keywords.isEmpty(), maxPx, fm);
        m_labelSubtitle->setTextFormat(Qt::RichText);
        m_labelSubtitle->setWordWrap(false); // 手动折行，避免 Qt 断行把行折得过碎
        m_labelSubtitle->setMaximumWidth(hw.second + 24); // 留足边距，防最右侧字被裁
        m_labelSubtitle->setText(hw.first);
        m_lastSubHtml = hw.first;
        m_lastSubWrapW = avail;
    }
    m_activeCueStartMs = cue.start;
    m_labelSubtitle->show();
    placeStageOverlays(m_stage);
}

void VideoPlayerWidget::onSeekPressed()
{
    m_seeking = true;
}

// ---- 窗口模式底部控制栏（常显）：定位与兜底保显 ----

// lowerBar 贴播放器底部；stage 每次 Resize（含窗口缩放/字幕面板开合）都会走到这里重排
void VideoPlayerWidget::repositionLowerBar()
{
    if (!m_lowerBar)
        return;
    const int w = width();
    const int h = m_lowerBar->sizeHint().height();
    m_lowerBar->setGeometry(0, height() - h, w, h);
    m_lowerBar->raise();
    if (m_fullscreenStage)
        m_lowerBar->hide(); // 全屏中主窗口浮层不可见（画面挂在全屏舞台）
}

// 显隐接口保留（全屏进出等流程仍可能调用）：常显模式下 false 不再被任何流程触发，
// true 时确保可见并贴底重排；不再做光标隐藏与计时
void VideoPlayerWidget::setLowerBarVisible(bool on)
{
    if (!m_lowerBar)
        return;
    m_lowerBar->setVisible(on);
    if (on)
        repositionLowerBar();
}

// 兜底保显：控制栏若因任何流程被隐藏（如全屏切换残留），鼠标活动时拉回
void VideoPlayerWidget::wakeLowerBar()
{
    if (!m_lowerBar || m_fullscreenStage)
        return;
    if (!m_lowerBar->isVisible())
        setLowerBarVisible(true);
}

void VideoPlayerWidget::onSeekMoved(int value)
{
    m_seeking = true;
    if (durationMs() > 0) {
        const qint64 ms = static_cast<qint64>(value) * durationMs() / kSliderMax;
        m_seekPosLabel->setText(formatMs(ms)); // 拖动时预览目标时间
        m_seek->setToolTip(formatMs(ms));
    }
}

void VideoPlayerWidget::placeStageOverlays(QWidget *stage)
{
    const int w = stage->width();
    const int h = stage->height();
    if (w <= 0 || h <= 0)
        return;
    const int margin = 16;
    if (!m_labelBadge->isHidden() && !m_labelBadge->text().isEmpty()) {
        m_labelBadge->adjustSize();
        m_labelBadge->move(margin, margin);
        m_labelBadge->raise();
    }

    // 讲义页码浮层贴右上角（与左上角徽章错开）
    if (!m_labelHandoutPage->isHidden() && !m_labelHandoutPage->text().isEmpty()) {
        m_labelHandoutPage->adjustSize();
        m_labelHandoutPage->move(w - m_labelHandoutPage->width() - margin, margin);
        m_labelHandoutPage->raise();
    }

    if (!m_labelSubtitle->isHidden() && !m_labelSubtitle->text().isEmpty()) {
        m_labelSubtitle->adjustSize();
        // 贴画面底部放置：小窗贴**常显控制栏**上沿（与全屏“字幕在控制条上方”同口径），
        // 否则控制栏常显后会把贴底字幕永远压在控件后面；顶部最低贴 4px，避免超高字幕跑出画面
        const int barH = (m_lowerBar && !m_lowerBar->isHidden()) ? m_lowerBar->sizeHint().height()
                                                                 : 0;
        const int y = h - m_labelSubtitle->height() - (16 + m_subBottomMargin) - barH;
        m_labelSubtitle->move((w - m_labelSubtitle->width()) / 2, qMax(4, y));
        m_labelSubtitle->raise();
    }
}

bool VideoPlayerWidget::eventFilter(QObject *obj, QEvent *event)
{
    // qApp 级快捷键路由（本过滤器同时挂在 qApp 上，这里 obj 泛指任意事件目标）：
    // 在按键进入任何控件/快捷键系统之前截获，见 routeHotkey
    if (event->type() == QEvent::KeyPress) {
        if (routeHotkey(static_cast<QKeyEvent *>(event)))
            return true;
    }
    // 以下分支都是"本播放器的子控件"专用逻辑，只认 QWidget 目标——qApp 过滤器
    // 会看到任意 QObject（含控件内部模型等非控件对象）的事件，不得向下强转
    auto *widgetObj = qobject_cast<QWidget *>(obj);
    if (!widgetObj)
        return QWidget::eventFilter(obj, event);
    if (obj == m_labelSubtitle && event->type() == QEvent::MouseButtonRelease) {
        if (m_activeCueStartMs >= 0)
            seekToMs(m_activeCueStartMs);
        return true;
    }
    if (obj == m_stage && event->type() == QEvent::Resize) {
        if (m_subEnabled && !m_cues.isEmpty())
            updateSubtitle(positionMs()); // 窗口变窄时按新宽度重新折行
        placeStageOverlays(m_stage);
        repositionLowerBar(); // 浮层控制栏跟随播放器高度（窗口缩放/字幕面板开合）
        return false;
    }
    if (m_lowerBar && (obj == m_lowerBar || m_lowerBar->isAncestorOf(widgetObj))
        && event->type() == QEvent::MouseMove) {
        wakeLowerBar(); // 鼠标在控制栏内（含滑杆/按钮上）活动：保持显形
        return false;
    }
    if ((obj == m_view || obj == m_stage) && event->type() == QEvent::MouseMove) {
        wakeLowerBar(); // 鼠标在视频区活动：显形控制栏并重启隐藏计时
        return false;
    }
    if (obj == m_view) {
        if (event->type() == QEvent::MouseButtonRelease) {
            auto *me = static_cast<QMouseEvent *>(event);
            if (me->button() == Qt::LeftButton) {
                setFocus(Qt::MouseFocusReason); // 点视频后 ←/→ 即可快退快进
                if (m_suppressClickRelease) { // 双击序列的第二次抬起，丢弃
                    m_suppressClickRelease = false;
                    return true;
                }
                // 单击立即切换播放/暂停（旧实现要等双击判定窗 ~460ms，点画面暂停明显迟滞）。
                // 双击序列必先经过一次本回调：双击处理里会切换回来抵消，播放状态不受影响。
                if (hasMedia())
                    togglePlayPause();
            }
            return false;
        }
        if (event->type() == QEvent::MouseButtonDblClick) {
            // 抵消双击序列第一次 Release 已做的播放切换（还原状态），再进/出全屏
            if (hasMedia())
                togglePlayPause();
            m_suppressClickRelease = true;
            toggleFullscreen();
            return true;
        }
        if (event->type() == QEvent::ContextMenu) {
            auto *ce = static_cast<QContextMenuEvent *>(event);
            if (!m_fullscreenStage)
                showVideoContextMenu(ce->globalPos());
            return true;
        }
    }
    return QWidget::eventFilter(obj, event);
}

// ---- 拖拽视频文件到画面：直接播放（不必拖进课程列表再双击）----
void VideoPlayerWidget::dragEnterEvent(QDragEnterEvent *event)
{
    if (event->mimeData()->hasUrls()) {
        for (const QUrl &u : event->mimeData()->urls()) {
            if (u.isLocalFile()) {
                event->acceptProposedAction();
                return;
            }
        }
    }
    event->ignore();
}

void VideoPlayerWidget::dragMoveEvent(QDragMoveEvent *event)
{
    if (event->mimeData()->hasUrls())
        event->acceptProposedAction();
    else
        event->ignore();
}

void VideoPlayerWidget::dropEvent(QDropEvent *event)
{
    QStringList files;
    if (event->mimeData()->hasUrls()) {
        for (const QUrl &u : event->mimeData()->urls()) {
            if (u.isLocalFile())
                files << u.toLocalFile();
        }
    }
    if (files.isEmpty()) {
        event->ignore();
        return;
    }
    event->acceptProposedAction();
    emit filesDropped(files); // 主窗口过滤扩展名并分发（播放/入课程列表/自动字幕）
}

void VideoPlayerWidget::showVideoContextMenu(const QPoint &globalPos)
{
    QMenu menu(this);
    QAction *toggle = menu.addAction(isPlaying() ? QStringLiteral("暂停") : QStringLiteral("播放"));
    QAction *full = menu.addAction(QStringLiteral("全屏"));
    QAction *chosen = menu.exec(globalPos);
    if (chosen == toggle)
        togglePlayPause();
    else if (chosen == full)
        toggleFullscreen();
}

void VideoPlayerWidget::enterFullscreen()
{
    if (m_fullscreenStage)
        return;
    auto *fs = new FullscreenStage(m_view,
                                   [this]() { exitFullscreen(); },
                                   [this]() { togglePlayPause(); },
                                   [this](qint64 ms) { seekToMs(ms); },
                                   [this](int p) { setVolume(p); },
                                   [this](qreal r) { setRate(r); },
                                   [this](bool on) {
                                       // 走字幕组合框的既有管线：触发 subtitleToggleRequested
                                       // → 主窗口统一处理（含生成字幕等逻辑），状态再同步回全屏
                                       m_subtitleCombo->setCurrentIndex(on ? 1 : 0);
                                   },
                                   [this]() { return m_seekStepSec; },
                                   [this]() { emit addMarkerRequested(); },
                                   [this]() { emit clipJumpRequested(false); },
                                   [this]() { emit clipJumpRequested(true); });
    fs->setPlaying(isPlaying());
    fs->setVolume(m_volumeSlider ? m_volumeSlider->value() : 70);
    fs->setDuration(durationMs());
    fs->setSubtitleState(m_cues, m_subEnabled, m_highlightOn, m_highlightColor);
    fs->setRate(m_currentRate);
    fs->setSubtitleToggleState(m_subEnabled);
    fs->setPosition(positionMs());
    m_fullscreenStage = fs;
    applySubtitleStyle(); // 把用户文字颜色/字号套到全屏 OSD 字幕
    hide();
    fs->showFullScreen();
    fs->startSession();
    emit fullscreenChanged(true);
    Logger::instance().info(QStringLiteral("进入全屏播放"));
}

void VideoPlayerWidget::exitFullscreen()
{
    if (!m_fullscreenStage)
        return;
    QWidget *stage = m_fullscreenStage;
    m_fullscreenStage = nullptr;
    m_view->setParent(m_stage);
    static_cast<QVBoxLayout *>(m_stage->layout())->addWidget(m_view);
    m_view->show();
    stage->deleteLater();
    show();
    emit fullscreenChanged(false);
    Logger::instance().info(QStringLiteral("退出全屏播放"));
}

void VideoPlayerWidget::toggleFullscreen()
{
    if (m_fullscreenStage)
        exitFullscreen();
    else
        enterFullscreen();
}
