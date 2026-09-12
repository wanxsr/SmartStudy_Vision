#include "videoframeview.h"

#include <QPainter>

VideoFrameView::VideoFrameView(QWidget *parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setAutoFillBackground(false);
    setMouseTracking(true);
    setStyleSheet(QStringLiteral("background:#000000;"));
}

void VideoFrameView::setImage(const QImage &image)
{
    m_image = image;
    update();
}

void VideoFrameView::clear()
{
    m_image = QImage();
    update();
}

void VideoFrameView::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), QColor(QStringLiteral("#000000")));
    if (m_image.isNull())
        return;

    // 保持宽高比居中缩放（黑边）
    const QSizeF src = m_image.size();
    QRectF target;
    if (src.width() <= 0 || src.height() <= 0)
        return;
    const qreal scale = qMin(width() / src.width(), height() / src.height());
    const QSizeF scaled = src * scale;
    target = QRectF((width() - scaled.width()) / 2.0,
                    (height() - scaled.height()) / 2.0,
                    scaled.width(), scaled.height());

    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    p.drawImage(target, m_image);
}
