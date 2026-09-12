#include "videoPlayerWidget.h"

#include "clipdetector.h"
#include "logger.h"
#include "processregistry.h"
#include "silencedetector.h"
#include "denoisepreset.h"
#include "videoenhancer.h"
#include "videoframeview.h"
#include "videofxworker.h"

#include <QApplication>
#include <QAudioDevice>
#include <QAudioOutput>
#include <QComboBox>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QEventLoop>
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
#ifdef Q_OS_WIN
#include <windows.h>
#endif
#include <QToolButton>
#include <QVBoxLayout>
#include <QVideoFrame>
#include <QVideoSink>

#include <functional>

namespace {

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

// 把一条字幕折成若干 HTML 行：`<br/>` 分列、可对短关键词着高亮色，返回(html, 最宽像素)
inline QPair<QString, int> cueHtmlWrapped(const QString &text, const QStringList &keywords,
                                          const QColor &hlColor, bool hlOn, int maxPx,
                                          const QFontMetrics &fm)
{
    const QStringList lines = wrapCueLines(text, maxPx, fm);
    QStringList parts;
    int widest = 0;
    for (const QString &line : lines) {
        widest = qMax(widest, fm.horizontalAdvance(line));
        QString esc = line.toHtmlEscaped();
        if (hlOn) {
            // 整句强调：本句有关键词时全句用高亮色，删除关键词后自动恢复普通色
            esc = QStringLiteral("<span style=\"color:%1;\">%2</span>").arg(hlColor.name(), esc);
        }
        parts << esc;
    }
    return qMakePair(parts.join(QStringLiteral("<br/>")), widest + 8);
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
    if (ms < 0)
        ms = 0;
    const qint64 secs = ms / 1000;
    const int h = static_cast<int>(secs / 3600);
    const int m = static_cast<int>((secs % 3600) / 60);
    const int s = static_cast<int>(secs % 60);
    return QStringLiteral("%1:%2:%3")
        .arg(h, 2, 10, QLatin1Char('0'))
        .arg(m, 2, 10, QLatin1Char('0'))
        .arg(s, 2, 10, QLatin1Char('0'));
}

// 带断点标记的进度条：在原生滑条上叠加金色竖刻度，悬停刻度显示断点标签。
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
    void setMarkersVisible(bool visible)
    {
        m_visible = visible;
        update();
    }
    void setDurationMs(qint64 duration)
    {
        m_dur = duration;
        update();
    }
    void setMarkerColor(const QColor &color)
    {
        m_markerColor = color;
        update();
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        QSlider::paintEvent(event);
        if (!m_visible || m_markers.isEmpty() || m_dur <= 0)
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
        for (const ClipMarker &mk : m_markers) {
            const qint64 pos = qBound<qint64>(0, mk.startMs, m_dur);
            const int x = groove.left()
                + static_cast<int>(static_cast<double>(pos) / static_cast<double>(m_dur)
                                   * (groove.width() - 1));
            const int top = qMax(0, groove.top() - 3);
            const int bot = qMin(height(), groove.bottom() + 4);
            p.fillRect(QRect(x - 1, top, 3, bot - top), m_markerColor);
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
    QColor m_markerColor = QColor(255, 215, 0, 215); // 断点标记颜色(可设置)
    bool m_visible = true;
    qint64 m_dur = 0;
};

// ←/→ 快退/快进按钮文案：步长跟随设置（5~30 秒，默认 10）
inline QString skipLabel(int dir, int sec)
{
    return (dir > 0 ? QStringLiteral("+%1s") : QStringLiteral("-%1s"))
        .arg(qBound(5, sec, 30));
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
                    std::function<int()> onSeekStep)
        : QWidget(nullptr, Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint)
        , m_onExit(std::move(onExit))
        , m_onTogglePlay(std::move(onTogglePlay))
        , m_onSeek(std::move(onSeek))
        , m_onVolume(std::move(onVolume))
        , m_onRate(std::move(onRate))
        , m_onSubtitleToggle(std::move(onSubtitleToggle))
        , m_onSeekStep(std::move(onSeekStep))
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
                           "selection-background-color:#40C4FF;}"
                           "QSlider::groove:horizontal{height:4px;background:rgba(255,255,255,90);"
                           "border-radius:2px;}"
                           "QSlider::sub-page:horizontal{background:#40C4FF;border-radius:2px;}"
                           "QSlider::handle:horizontal{width:12px;height:12px;margin:-4px 0;"
                           "background:#ffffff;border-radius:6px;}"));
        auto *row = new QHBoxLayout(m_bar);
        row->setContentsMargins(10, 6, 10, 6);
        row->setSpacing(12);

        m_playBtn = new QToolButton(m_bar);
        m_playBtn->setText(QStringLiteral("播放"));
        m_playBtn->setCursor(Qt::PointingHandCursor);

        // 快退/快进按钮：步长 = onSeekStep()（设置 5~30，默认 10），←/→ 亦可
        const int fsStep = m_onSeekStep ? qMax(1, m_onSeekStep()) : 10;
        m_btnSkipBack = new QToolButton(m_bar);
        m_btnSkipBack->setText(skipLabel(-1, fsStep));
        m_btnSkipBack->setCursor(Qt::PointingHandCursor);
        m_btnSkipBack->setToolTip(QStringLiteral("快退 %1 秒（←）").arg(fsStep));
        m_btnSkipFwd = new QToolButton(m_bar);
        m_btnSkipFwd->setText(skipLabel(1, fsStep));
        m_btnSkipFwd->setCursor(Qt::PointingHandCursor);
        m_btnSkipFwd->setToolTip(QStringLiteral("快进 %1 秒（→）").arg(fsStep));

        m_pos = new QLabel(QStringLiteral("00:00:00"), m_bar);

        m_seek = new QSlider(Qt::Horizontal, m_bar);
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
        row->addWidget(m_btnSkipBack);
        row->addWidget(m_btnSkipFwd);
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
        connect(m_btnSkipBack, &QToolButton::clicked, this, [this]() { stepSkip(-1); });
        connect(m_btnSkipFwd, &QToolButton::clicked, this, [this]() { stepSkip(1); });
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

    // 步长变化时刷新 −N/+N 按钮文案（普通窗口 setSeekStepSeconds 会同步进来）
    void setStepText(int sec)
    {
        if (!m_btnSkipBack || !m_btnSkipFwd)
            return;
        m_btnSkipBack->setText(skipLabel(-1, sec));
        m_btnSkipFwd->setText(skipLabel(1, sec));
        m_btnSkipBack->setToolTip(QStringLiteral("快退 %1 秒（←）").arg(sec));
        m_btnSkipFwd->setToolTip(QStringLiteral("快进 %1 秒（→）").arg(sec));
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

    void setTextStyle(const QColor &textColor, int px, const QString &family = QString())
    {
        m_fontPx = qMax(8, px);
        QString css = QStringLiteral("color:%1;font-size:%2px;font-weight:600;"
                                     "background:transparent;padding:0 4px;")
                          .arg(textColor.name())
                          .arg(m_fontPx);
        if (!family.isEmpty())
            css += QStringLiteral("font-family:%1;").arg(family);
        m_sub->setStyleSheet(css);
        m_sub->setWordWrap(false); // 行折叠交给手动折行，避免 Qt 断行不可控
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
            stepSkip(-1);
            return;
        case Qt::Key_Right:
            stepSkip(1);
            return;
        case Qt::Key_Up:
            m_onVolume(qMin(100, m_vol->value() + 1)); // 步长 1：0~100 逐级微调
            return;
        case Qt::Key_Down:
            m_onVolume(qMax(0, m_vol->value() - 1));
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
        int y = m_bar->isHidden() ? height() - m_sub->height() - 24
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
            const auto hw = cueHtmlWrapped(cue.text, cue.keywords, m_hlColor,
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
    QToolButton *m_btnSkipBack = nullptr; // −N 秒 快退
    QToolButton *m_btnSkipFwd = nullptr;  // ＋N 秒 快进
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
    bool m_dragging = false;

    QVector<Subtitle::Cue> m_cues;
    bool m_subEnabled = false;
    bool m_hlOn = true;
    QColor m_hlColor = QColor(QStringLiteral("#FFD700"));
    QString m_lastHtml;
    int m_lastWrapW = 0; // 上次折行所用舞台宽度，宽度变化时强制重算

    std::function<void()> m_onExit;
    std::function<void()> m_onTogglePlay;
    std::function<void(qint64)> m_onSeek;
    std::function<void(int)> m_onVolume;
    std::function<void(qreal)> m_onRate;
    std::function<void(bool)> m_onSubtitleToggle;
    std::function<int()> m_onSeekStep;
};

} // namespace

VideoPlayerWidget::VideoPlayerWidget(QWidget *parent)
    : QWidget(parent)
{
    setFocusPolicy(Qt::StrongFocus); // 让 ←/→ 在视频区域可做快退快进
    buildUi();

    // 单击视频 = 播放/暂停。延迟到双击判定窗口结束再触发，
    // 这样快速双击仍只进/出全屏，不会先误切换一次播放状态。
    m_clickTimer = new QTimer(this);
    m_clickTimer->setSingleShot(true);
    connect(m_clickTimer, &QTimer::timeout, this, [this]() {
        m_suppressClickRelease = false;
        if (hasMedia())
            togglePlayPause();
    });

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
        QImage img = frame.toImage();
        if (img.isNull())
            return;
        m_lastRaw = img;
        if (m_enhanceOn && m_fxWorker)
            m_fxWorker->submit(img); // 滤镜在后台线程执行，结果异步回画
        else
            m_view->setImage(img);   // 未开滤镜：原帧直通，保证流畅

        // 实时场景断点：播放中定时对小图做 HSV 直方图比较
        if (!m_sceneDetect || !m_sceneDetector)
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
        if (diff >= 0.5f && pos - m_lastSceneEmitMs >= 8000) {
            m_lastSceneEmitMs = pos;
            emit sceneClipCandidate(pos);
        }
    });

    // 滤镜后台线程：结果经队列回到 GUI 线程画到画面
    m_fxWorker = new VideoFxWorker;
    m_fxWorker->setResultSink([this](const QImage &out) {
        QMetaObject::invokeMethod(this, [this, out]() { m_view->setImage(out); },
                                  Qt::QueuedConnection);
    });
    m_fxWorker->configure(false, false);
    applySubtitleStyle(); // 用默认文字颜色/字号刷新普通叠加样式
}

VideoPlayerWidget::~VideoPlayerWidget()
{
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

    // 视频舞台 + 叠加层
    m_stage = new QWidget(this);
    m_stage->setObjectName(QStringLiteral("videoSurface"));
    auto *stageLay = new QVBoxLayout(m_stage);
    stageLay->setContentsMargins(0, 0, 0, 0);
    m_view = new VideoFrameView(m_stage);
    stageLay->addWidget(m_view);

    m_labelPos = new QLabel(QStringLiteral("00:00:00"), m_stage);
    m_labelDur = new QLabel(QStringLiteral("00:00:00"), m_stage);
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
    m_labelPos->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_labelDur->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_labelPos->setStyleSheet(QStringLiteral("color:white;background:rgba(0,0,0,120);"
                                             "padding:2px 6px;border-radius:3px;font-size:13px;"));
    m_labelDur->setStyleSheet(QStringLiteral("color:white;background:rgba(0,0,0,120);"
                                             "padding:2px 6px;border-radius:3px;font-size:13px;"));
    m_labelSubtitle->setStyleSheet(QStringLiteral("color:white;font-size:18px;font-weight:600;"
                                                  "background:transparent;"));

    root->addWidget(m_stage, 1);

    // 进度条（自绘断点标记）
    m_seek = new SeekBar(Qt::Horizontal, this);
    m_seek->setRange(0, kSliderMax);
    m_seek->setValue(0);
    m_seek->setEnabled(false);
    root->addWidget(m_seek);

    // 控制栏
    auto *controlBar = new QWidget(this);
    auto *ctrl = new QHBoxLayout(controlBar);
    ctrl->setContentsMargins(10, 4, 10, 4);
    ctrl->setSpacing(10);

    m_btnPlay = new QToolButton(controlBar);
    m_btnPlay->setText(QStringLiteral("播放"));

    // 快退/快进：步长 = seekStepSeconds()（设置 5~30，默认 10），←/→ 亦可
    m_btnSkipBack = new QToolButton(controlBar);
    m_btnSkipBack->setCursor(Qt::PointingHandCursor);
    m_btnSkipBack->setToolTip(QStringLiteral("快退 %1 秒（←）").arg(m_seekStepSec));
    m_btnSkipFwd = new QToolButton(controlBar);
    m_btnSkipFwd->setCursor(Qt::PointingHandCursor);
    m_btnSkipFwd->setToolTip(QStringLiteral("快进 %1 秒（→）").arg(m_seekStepSec));
    applySkipStepUi();

    m_rateCombo = new QComboBox(controlBar);
    m_rateCombo->setFixedWidth(64);
    for (const QString &r : rateOptionStrings())
        m_rateCombo->addItem(r, r.chopped(1).toDouble());
    m_rateCombo->setCurrentIndex(m_rateCombo->findData(1.0));

    m_volumeSlider = new QSlider(Qt::Horizontal, controlBar);
    m_volumeSlider->setRange(0, 100);
    m_volumeSlider->setValue(70);
    m_volumeSlider->setFixedWidth(80);
    m_volumeSlider->setToolTip(QStringLiteral("音量"));

    m_subtitleCombo = new QComboBox(controlBar);
    m_subtitleCombo->addItem(QStringLiteral("无"));
    m_subtitleCombo->addItem(QStringLiteral("中文"));
    m_subtitleCombo->setFixedWidth(84);
    m_subtitleCombo->setToolTip(QStringLiteral("是否在画面上叠加字幕（本地中文识别）"));

    m_btnFullscreen = new QToolButton(controlBar);
    m_btnFullscreen->setText(QStringLiteral("全屏"));

    ctrl->addWidget(m_btnPlay);
    ctrl->addWidget(m_btnSkipBack);
    ctrl->addWidget(m_btnSkipFwd);
    ctrl->addWidget(m_rateCombo);
    ctrl->addWidget(m_volumeSlider);
    ctrl->addWidget(m_subtitleCombo);
    ctrl->addStretch();
    ctrl->addWidget(m_btnFullscreen);
    root->addWidget(controlBar);

    // 交互连接
    connect(m_btnPlay, &QToolButton::clicked, this, &VideoPlayerWidget::togglePlayPause);
    connect(m_btnSkipBack, &QToolButton::clicked, this, [this]() { seekByStep(-1); });
    connect(m_btnSkipFwd, &QToolButton::clicked, this, [this]() { seekByStep(1); });
    connect(m_btnFullscreen, &QToolButton::clicked, this, &VideoPlayerWidget::toggleFullscreen);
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
        m_player->setPosition(ms);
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

    // 音频降噪开着：已有降噪副本直接播副本；否则延迟 2.5s 后台生成（就绪后自动无缝切换）。
    // 延迟的原因：ffmpeg 生成副本要整读一遍视频文件，立即启动会与起播解码爆发期
    // 抢磁盘/CPU，造成“开降噪后起播卡顿”
    QString actual = m_logicalPath;
    if (m_denoiseAudioOn) {
        const QString cached = denoisedCachePath(m_logicalPath);
        if (QFileInfo::exists(cached)) {
            actual = cached;
        } else {
            const QString lp = m_logicalPath;
            QTimer::singleShot(2500, this, [this, lp]() {
                // 期间可能已切走视频/关了降噪/已有副本：满足条件才真正启动
                if (m_denoiseAudioOn && hasMedia() && m_logicalPath == lp
                    && m_loadedPath == lp && m_denoiseActiveFile.isEmpty())
                    startDenoiseBuild(lp);
            });
        }
    }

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
    m_player->setPosition(ms);
    m_endReached = false;
    m_endPaused = false;
}

void VideoPlayerWidget::setSeekStepSeconds(int seconds)
{
    m_seekStepSec = qBound(5, seconds, 30);
    Logger::instance().info(QStringLiteral("快进/快退步长：%1 秒").arg(m_seekStepSec));
    applySkipStepUi();
    if (m_fullscreenStage)
        static_cast<FullscreenStage *>(m_fullscreenStage)->setStepText(m_seekStepSec);
}

void VideoPlayerWidget::applySkipStepUi()
{
    if (!m_btnSkipBack || !m_btnSkipFwd)
        return;
    m_btnSkipBack->setText(skipLabel(-1, m_seekStepSec));
    m_btnSkipFwd->setText(skipLabel(1, m_seekStepSec));
    m_btnSkipBack->setToolTip(QStringLiteral("快退 %1 秒（←）").arg(m_seekStepSec));
    m_btnSkipFwd->setToolTip(QStringLiteral("快进 %1 秒（→）").arg(m_seekStepSec));
}

// 普通窗口 ←/→ 快退快进（全屏由 FullscreenStage 自己的键盘处理）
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
    if (ms < 0)
        ms = 0;
    const qint64 secs = ms / 1000;
    const int h = static_cast<int>(secs / 3600);
    const int m = static_cast<int>((secs % 3600) / 60);
    const int s = static_cast<int>(secs % 60);
    return QStringLiteral("%1:%2:%3")
        .arg(h, 2, 10, QLatin1Char('0'))
        .arg(m, 2, 10, QLatin1Char('0'))
        .arg(s, 2, 10, QLatin1Char('0'));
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
        // 降噪换源后恢复播放位置/状态（openMedia 正常打开时 pending 为 -1 跳过；
        // openMedia 设置的 pending 即“续播位置”，在这里恢复最可靠）
        if (m_pendingRestorePos >= 0) {
            m_player->setPosition(m_pendingRestorePos);
            if (m_pendingRestorePlay)
                m_player->play();
            else
                m_player->pause();
            Logger::instance().info(QStringLiteral("已恢复播放位置：%1")
                                        .arg(formatMs(m_pendingRestorePos)));
            m_pendingRestorePos = -1;
        }
        Logger::instance().info(QStringLiteral("媒体就绪，时长 %1").arg(formatMs(durationMs())));
    } else if (status == QMediaPlayer::InvalidMedia) {
        emit statusMessage(QStringLiteral("无法播放该媒体：%1").arg(m_loadedPath));
        Logger::instance().error(QStringLiteral("媒体无效：%1").arg(m_loadedPath));
    }
}

void VideoPlayerWidget::onDurationChanged(qint64 ms)
{
    m_labelDur->setText(formatMs(ms));
    if (auto *bar = static_cast<SeekBar *>(m_seek))
        bar->setDurationMs(ms);
    if (m_fullscreenStage) {
        auto *fs = static_cast<FullscreenStage *>(m_fullscreenStage);
        fs->setDuration(ms);
        fs->setPosition(m_player->position());
    }
    // 对外一律发逻辑路径：降噪换源后字幕/断点/静音等订阅方不受影响
    emit mediaLoaded(m_logicalPath, ms);
}

void VideoPlayerWidget::setClipMarkers(const QVector<ClipMarker> &markers)
{
    m_clipMarkers = markers;
    if (auto *bar = static_cast<SeekBar *>(m_seek))
        bar->setMarkers(markers);
}

void VideoPlayerWidget::setClipMarkersVisible(bool visible)
{
    m_markersVisible = visible;
    if (auto *bar = static_cast<SeekBar *>(m_seek))
        bar->setMarkersVisible(visible);
}

void VideoPlayerWidget::setClipMarkerColor(const QColor &color)
{
    if (auto *bar = static_cast<SeekBar *>(m_seek))
        bar->setMarkerColor(color);
}

void VideoPlayerWidget::setSceneDetectEnabled(bool on)
{
    m_sceneDetect = on;
    if (on && !m_sceneDetector)
        m_sceneDetector = std::make_unique<SceneChangeDetector>(0.55f);
    if (!on) {
        m_lastSceneSampleMs = -1000;
        m_lastSceneEmitMs = -100000;
        m_lastSceneFrameMs = -1;
        if (m_sceneDetector)
            m_sceneDetector->reset();
    }
}

void VideoPlayerWidget::onPositionChanged(qint64 ms)
{
    m_labelPos->setText(formatMs(ms));
    if (!m_seeking && durationMs() > 0)
        m_seek->setValue(static_cast<int>(ms * kSliderMax / durationMs()));
    if (m_fullscreenStage) {
        auto *fs = static_cast<FullscreenStage *>(m_fullscreenStage);
        fs->setPosition(ms);
    }
    updateSubtitle(ms);

    // 智能去静音：播放中进入静音段则自动跳到段尾
    if (m_silenceSkip && !m_seeking && !m_silenceRanges.isEmpty()
        && m_player->playbackState() == QMediaPlayer::PlayingState) {
        for (const auto &range : m_silenceRanges) {
            if (ms >= range.first && ms < range.second && ms - range.first >= 400) {
                // 防抖：跳到段尾后若仍贴近下一段起始，避免来回跳
                if (ms - m_lastSilenceSeekMs >= 2000) {
                    m_lastSilenceSeekMs = ms;
                    m_player->setPosition(range.second);
                    m_endReached = false;
                    m_endPaused = false;
                }
                break;
            }
        }
    }
}

void VideoPlayerWidget::setEnhanceEnabled(bool on)
{
    m_enhanceOn = on;
    Logger::instance().info(QStringLiteral("实时画质增强：%1").arg(on ? QStringLiteral("ON") : QStringLiteral("OFF")));
    applyFxConfig();
}

void VideoPlayerWidget::setDenoiseEnabled(bool on)
{
    m_denoiseAudioOn = on;
    Logger::instance().info(QStringLiteral("音频降噪：%1").arg(on ? QStringLiteral("ON") : QStringLiteral("OFF")));
    if (!hasMedia()) {
        if (!on)
            stopDenoiseBuild();
        return;
    }
    if (on) {
        // 已有降噪副本直接无缝换源；否则后台生成，就绪后自动切换
        const QString cached = denoisedCachePath(m_logicalPath);
        if (QFileInfo::exists(cached)) {
            if (m_loadedPath != cached)
                swapPlaybackTo(cached, m_logicalPath);
        } else if (m_denoiseActiveFile.isEmpty()) {
            startDenoiseBuild(m_logicalPath);
        }
    } else {
        stopDenoiseBuild();
        if (!m_denoiseActiveFile.isEmpty())
            swapPlaybackTo(m_logicalPath, m_logicalPath); // 切回原声
    }
}

void VideoPlayerWidget::applyFxConfig()
{
    if (!m_fxWorker)
        return;
    // 降噪已改为音频处理，画面滤镜只剩画质增强
    m_fxWorker->configure(m_enhanceOn, false);
    // 暂停时开/关滤镜也能立刻在当前帧上看到效果
    if (m_enhanceOn && !m_lastRaw.isNull())
        m_fxWorker->submit(m_lastRaw);
}

// ---- 音频降噪（后台生成降噪副本 + 无缝换源） ----

// 缓存键 = 路径+大小+mtime 的哈希；源文件变化自动失效
QString VideoPlayerWidget::denoisedCachePath(const QString &logicalPath) const
{
    const QFileInfo fi(logicalPath);
    const QString basis = QStringLiteral("%1|%2|%3")
                              .arg(fi.absoluteFilePath())
                              .arg(fi.size())
                              .arg(fi.lastModified().toMSecsSinceEpoch());
    const QString key = QString::fromUtf8(
        QCryptographicHash::hash(basis.toUtf8(), QCryptographicHash::Md5).toHex().left(16));
    return QDir::temp().filePath(QStringLiteral("ssv_denoise_%1.mkv").arg(key));
}

// 移除课程等“彻底清理”时删除该视频的降噪副本。
// 正在播放的副本 / 正在生成的副本不动（文件被占用删除也只会失败），切走后不再引用。
void VideoPlayerWidget::removeDenoiseCopy(const QString &logicalPath)
{
    if (logicalPath.isEmpty())
        return;
    const QString cached = denoisedCachePath(logicalPath);
    if (cached == m_denoiseActiveFile || m_denoiseBuildLogical == logicalPath)
        return;
    QFile::remove(cached);
    QFile::remove(cached + QStringLiteral(".part"));
}

void VideoPlayerWidget::startDenoiseBuild(const QString &logicalPath)
{
    if (m_denoiseProc) {
        if (m_denoiseBuildLogical == logicalPath)
            return; // 同一片已在生成
        stopDenoiseBuild();
    }
    const QString ff = SilenceDetector::findFfmpeg();
    if (ff.isEmpty()) {
        emit statusMessage(QStringLiteral("未找到 ffmpeg，无法进行音频降噪"));
        Logger::instance().warn(QStringLiteral("音频降噪需要 ffmpeg，但未找到"));
        return;
    }
    const QString out = denoisedCachePath(logicalPath);
    const QString part = out + QStringLiteral(".part");
    m_denoiseBuildLogical = logicalPath;
    m_denoiseProc = new QProcess(this);
    auto *proc = m_denoiseProc;
    connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, proc](int code, QProcess::ExitStatus st) {
                Q_UNUSED(st);
                if (m_denoiseProc != proc)
                    return; // 已被取消/替换（stopDenoiseBuild 已清理）
                m_denoiseProc = nullptr;
                proc->deleteLater();
                const QString logical = m_denoiseBuildLogical;
                m_denoiseBuildLogical.clear();
                const QString out = denoisedCachePath(logical);
                const QString part = out + QStringLiteral(".part");
                if (code != 0 || !QFileInfo::exists(part)) {
                    QFile::remove(part);
                    Logger::instance().warn(QStringLiteral("音频降噪处理失败（退出码 %1）：%2")
                                                .arg(code)
                                                .arg(QFileInfo(logical).fileName()));
                    emit statusMessage(QStringLiteral("音频降噪处理失败，继续播放原声"));
                    return;
                }
                QFile::remove(out);
                if (!QFile::rename(part, out)) {
                    QFile::remove(part);
                    Logger::instance().warn(QStringLiteral("降噪副本保存失败：%1").arg(out));
                    return;
                }
                Logger::instance().info(QStringLiteral("音频降噪副本已生成：%1")
                                            .arg(QFileInfo(logical).fileName()));
                // 生成期间用户可能已切换视频/关闭降噪：满足条件才真正切换
                if (m_denoiseAudioOn && hasMedia() && m_logicalPath == logical
                    && m_loadedPath != out) {
                    swapPlaybackTo(out, logical);
                }
            });
    connect(proc, &QProcess::started, proc, [proc]() {
#ifdef Q_OS_WIN
        // 生成进程降到“低于正常”优先级：afftdn+编码虽轻，也绝不与播放解码抢 CPU/磁盘
        const auto pid = proc->processId();
        if (pid != 0) {
            HANDLE h = ::OpenProcess(PROCESS_SET_INFORMATION, FALSE, pid);
            if (h) {
                ::SetPriorityClass(h, BELOW_NORMAL_PRIORITY_CLASS);
                ::CloseHandle(h);
            }
        }
#else
        Q_UNUSED(proc);
#endif
    });
    // 视频流直接复制（快且无损），只对音轨做降噪后转 AAC；滤镜链由 DenoisePreset 统一构造
    // （标准 afftdn / AI arnndn + 强度档位 + 带宽前置），与导出共用同一份配置。
    // 输出扩展名是 .part（写完原子改名），ffmpeg 认不出该扩展名 → 必须显式 -f matroska，
    // 否则报 "Unable to choose an output format"（降噪开启失败的根因，实测复现）
    proc->start(ff, {QStringLiteral("-y"), QStringLiteral("-hide_banner"),
                     QStringLiteral("-loglevel"), QStringLiteral("error"),
                     QStringLiteral("-i"), logicalPath,
                     QStringLiteral("-c:v"), QStringLiteral("copy"),
                     QStringLiteral("-af"), DenoisePreset::buildDenoiseChain(),
                     QStringLiteral("-c:a"), QStringLiteral("aac"),
                     QStringLiteral("-b:a"), QStringLiteral("160k"),
                     QStringLiteral("-f"), QStringLiteral("matroska"),
                     part});
    ProcessRegistry::add(proc);
    emit statusMessage(QStringLiteral("正在生成降噪音频，完成后自动切换…"));
    Logger::instance().info(QStringLiteral("开始生成音频降噪副本：%1")
                                .arg(QFileInfo(logicalPath).fileName()));
}

void VideoPlayerWidget::stopDenoiseBuild()
{
    if (m_denoiseProc) {
        m_denoiseProc->kill();
        m_denoiseProc->deleteLater();
        m_denoiseProc = nullptr;
    }
    m_denoiseBuildLogical.clear();
}

// 无缝换源：记住位置与播放态，setSource 后在 LoadedMedia 里恢复。
// 字幕/断点/静音全部挂在逻辑路径上，换源不影响它们的显示与数据。
void VideoPlayerWidget::swapPlaybackTo(const QString &actualFile, const QString &logicalPath)
{
    if (!QFileInfo::exists(actualFile))
        return;
    const qint64 pos = positionMs();
    const bool wasPlaying = isPlaying();
    m_loadedPath = actualFile;
    m_denoiseActiveFile = (actualFile != logicalPath) ? actualFile : QString();
    m_pendingRestorePos = pos;
    m_pendingRestorePlay = wasPlaying;
    m_endReached = false;
    m_endPaused = false;
    m_player->setSource(QUrl::fromLocalFile(actualFile));
    const bool back = (actualFile == logicalPath);
    Logger::instance().info(back ? QStringLiteral("已切回原声：%1").arg(QFileInfo(logicalPath).fileName())
                                 : QStringLiteral("已切换到降噪音频：%1").arg(QFileInfo(logicalPath).fileName()));
    emit statusMessage(back ? QStringLiteral("已切回原声") : QStringLiteral("已切换到降噪音频"));
}

void VideoPlayerWidget::setSilenceSkipEnabled(bool on)
{
    m_silenceSkip = on;
    m_lastSilenceSeekMs = -100000;
    Logger::instance().info(on ? QStringLiteral("智能去静音已开启") : QStringLiteral("智能去静音已关闭"));
}

void VideoPlayerWidget::setSilenceRegions(const QVector<QPair<qint64, qint64>> &ranges)
{
    m_silenceRanges = ranges;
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

void VideoPlayerWidget::setSubtitles(const QVector<Subtitle::Cue> &cues)
{
    m_cues = cues;
    std::sort(m_cues.begin(), m_cues.end(),
              [](const Subtitle::Cue &a, const Subtitle::Cue &b) { return a.start < b.start; });
    if (m_cues.isEmpty() || !m_subEnabled) {
        m_labelSubtitle->hide();
        m_activeCueStartMs = -1;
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

void VideoPlayerWidget::setSubtitleHighlight(bool enabled, const QColor &color)
{
    m_highlightOn = enabled;
    m_highlightColor = color;
    applySubtitleStyle(); // 立即按高亮/文字颜色刷新样式
    if (m_subEnabled && !m_cues.isEmpty())
        updateSubtitle(positionMs());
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

void VideoPlayerWidget::setSubtitleFontSize(int px)
{
    m_subFontPx = qMax(8, px);
    applySubtitleStyle();
}

void VideoPlayerWidget::setSubtitleFontFamily(const QString &family)
{
    m_subFontFamily = family;
    applySubtitleStyle();
}

void VideoPlayerWidget::applySubtitleStyle()
{
    // 基础色始终用设置里的文字颜色；高亮由"本句是否有关键词"决定，在渲染时按句覆盖
    const QColor color = m_subTextColor;
    QString css = QStringLiteral("color:%1;font-size:%2px;font-weight:600;"
                                 "background:transparent;padding:0 2px;")
                      .arg(color.name())
                      .arg(m_subFontPx);
    if (!m_subFontFamily.isEmpty())
        css += QStringLiteral("font-family:%1;").arg(m_subFontFamily);
    m_labelSubtitle->setStyleSheet(css);
    if (m_fullscreenStage)
        static_cast<FullscreenStage *>(m_fullscreenStage)
            ->setTextStyle(color, m_subFontPx, m_subFontFamily);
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
    int active = -1;
    for (int i = 0; i < m_cues.size(); ++i) {
        if (positionMs >= m_cues.at(i).start && positionMs < m_cues.at(i).end) {
            active = i;
            break;
        }
    }
    if (active < 0) {
        if (!m_labelSubtitle->isHidden()) {
            m_labelSubtitle->hide();
            m_activeCueStartMs = -1;
        }
        return;
    }
    const Subtitle::Cue &cue = m_cues.at(active);
    const int avail = m_stage ? m_stage->width() : width();
    const int maxPx = (avail > 0) ? qMax(120, int(qMin(avail * 0.9, double(m_subFontPx) * 34)))
                                  : 760;
    const QFontMetrics fm = subFontMetrics(m_labelSubtitle->font(), m_subFontPx);
    const auto hw = cueHtmlWrapped(cue.text, cue.keywords, m_highlightColor,
                                   m_highlightOn && !cue.keywords.isEmpty(), maxPx, fm);
    m_labelSubtitle->setTextFormat(Qt::RichText);
    m_labelSubtitle->setWordWrap(false); // 手动折行，避免 Qt 断行把行折得过碎
    m_labelSubtitle->setMaximumWidth(hw.second + 24); // 留足边距，防最右侧字被裁
    m_labelSubtitle->setText(hw.first);
    m_activeCueStartMs = cue.start;
    m_labelSubtitle->show();
    placeStageOverlays(m_stage);
}

void VideoPlayerWidget::onSeekPressed()
{
    m_seeking = true;
}

void VideoPlayerWidget::onSeekMoved(int value)
{
    m_seeking = true;
    if (durationMs() > 0)
        m_seek->setToolTip(formatMs(static_cast<qint64>(value) * durationMs() / kSliderMax));
}

void VideoPlayerWidget::placeStageOverlays(QWidget *stage)
{
    const int w = stage->width();
    const int h = stage->height();
    if (w <= 0 || h <= 0)
        return;
    const int margin = 16;
    m_labelPos->adjustSize();
    m_labelDur->adjustSize();
    m_labelPos->move(margin, h - m_labelPos->height() - margin);
    m_labelDur->move(w - m_labelDur->width() - margin, h - m_labelDur->height() - margin);
    m_labelDur->raise();

    if (!m_labelBadge->isHidden() && !m_labelBadge->text().isEmpty()) {
        m_labelBadge->adjustSize();
        m_labelBadge->move(margin, margin);
        m_labelBadge->raise();
    }

    if (!m_labelSubtitle->isHidden() && !m_labelSubtitle->text().isEmpty()) {
        m_labelSubtitle->adjustSize();
        // 贴画面底部放置(小窗也靠下)；顶部最低贴 4px，避免超高字幕跑出画面
        const int y = h - m_labelSubtitle->height() - 16;
        m_labelSubtitle->move((w - m_labelSubtitle->width()) / 2, qMax(4, y));
        m_labelSubtitle->raise();
    }
}

bool VideoPlayerWidget::eventFilter(QObject *obj, QEvent *event)
{
    if (obj == m_labelSubtitle && event->type() == QEvent::MouseButtonRelease) {
        if (m_activeCueStartMs >= 0)
            seekToMs(m_activeCueStartMs);
        return true;
    }
    if (obj == m_stage && event->type() == QEvent::Resize) {
        if (m_subEnabled && !m_cues.isEmpty())
            updateSubtitle(positionMs()); // 窗口变窄时按新宽度重新折行
        placeStageOverlays(m_stage);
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
                if (!m_clickTimer->isActive())
                    m_clickTimer->start(QApplication::doubleClickInterval() + 60);
            }
            return false;
        }
        if (event->type() == QEvent::MouseButtonDblClick) {
            if (m_clickTimer->isActive())
                m_clickTimer->stop(); // 这次是双击，取消待触发的“单击切换播放”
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
                                   [this]() { return m_seekStepSec; });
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
