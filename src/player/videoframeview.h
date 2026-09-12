// ===== 视频帧视图：接收 QImage 按比例自绘(letterbox)，替代会与全局 QSS 冲突的 QVideoWidget。
#ifndef VIDEOFRAMEVIEW_H
#define VIDEOFRAMEVIEW_H

#include <QImage>
#include <QWidget>

// 自绘视频面板：接收解码出的帧并用 QPainter 按比例绘制。
// 不依赖原生视频窗口，因此可安全叠加 QSS / 画面滤镜 / 字幕层，
// 全屏时移动本控件不会打断解码。
class VideoFrameView : public QWidget
{
    Q_OBJECT
public:
    explicit VideoFrameView(QWidget *parent = nullptr);

    void setImage(const QImage &image);
    void clear();
    QImage currentImage() const { return m_image; }

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QImage m_image;
};

#endif // VIDEOFRAMEVIEW_H
