#include "helpdialog.h"

#include <QHBoxLayout>
#include <QPushButton>
#include <QTextBrowser>
#include <QVBoxLayout>

HelpDialog::HelpDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(QStringLiteral("使用说明"));
    resize(680, 560);

    auto *browser = new QTextBrowser(this);
    browser->setOpenExternalLinks(true);
    browser->setHtml(QStringLiteral(
        "<h2>SmartStudy Vision — 使用说明</h2>"
        "<p>面向课程录像的本地学习工具：字幕、断点、画质增强、静音跳过、批量处理与导出。</p>"
        "<h3>1. 打开与课程管理</h3>"
        "<p>「文件 → 打开/导入视频」或工具栏按钮加入课程列表（可单选直接播放，也可多选一次导入）。"
        "课程列表右键可对单条视频执行"
        "播放、生成字幕、检测断点、静音分析等；支持按住 Ctrl 多选后到「任务队列」批量处理。</p>"
        "<h3>2. 字幕（生成 / 编辑 / 烧录）</h3>"
        "<p>「工具 → 生成字幕」为当前视频生成字幕（当前为模拟引擎，供体验流程；真实语音引擎预留接口）。"
        "底部「字幕编辑」页可直接增删、改词与时间，改动即时叠加到播放画面。"
        "导出时可选择把字幕烧录进画面。</p>"
        "<h3>3. 断点（导航 / 自动标记）</h3>"
        "<p>「检测断点」按字幕段落间隔生成断点；开启「场景断点」会在播放中自动记录画面切换。"
        "进度条金色标记即断点；用「上一/下一断点」快捷键（Ctrl+←/→）快速跳转，右键断点可删除。</p>"
        "<h3>4. 画质增强 / 音频降噪 / 静音分析</h3>"
        "<p>工具栏勾选「画质增强」实时增强画面；「降噪」对音频做降噪（抑制背景噪声，首次开启会后台处理，"
        "完成后自动切换到降噪音轨，画面不受影响）；算法与强度在「设置 → 通用 → 音频降噪」选择"
        "（标准 afftdn / AI 增强 arnndn）。开启「静音分析」页的「自动跳过静音」可在播放到静音段时自动跳过，"
        "静音数据来自该页调用本机 ffmpeg 的检测结果，可调阈值见「设置」。</p>"
        "<h3>5. 播放快捷键与全屏</h3>"
        "<p>空格 = 播放/暂停；控制条与全屏的「−N 秒 / ＋N 秒」按钮或 ← / → 键 = 快退/快进"
        "（步长在「设置 → 通用」调整，5~30 秒）；双击画面进/出全屏。全屏控制条含倍速、音量与字幕开关；"
        "↑ / ↓ 调音量，Esc 退出全屏。</p>"
        "<h3>6. 批量任务</h3>"
        "<p>在课程列表多选视频 → 底部「任务队列」页选择操作（生成字幕 / 检测断点 / 分析静音）→ 加入队列 → 开始执行。"
        "队列逐条后台执行，任务表内实时显示状态与说明，可随时取消。</p>"
        "<h3>7. 导出视频</h3>"
        "<p>「文件 → 导出视频」把当前视频按需处理导出：自定义起止时间、画质增强、音频降噪、跳过静音段、烧录字幕。"
        "处理通过本机 ffmpeg 完成，输出到所选路径（默认 xxx_enhanced.mp4）。</p>"
        "<h3>8. 设置</h3>"
        "<p>「设置」分页管理：通用/引擎（ffmpeg、识别引擎、本地大模型）、字体、静音检测、"
        "在线 API（内容总结默认走免费大模型 GLM-4-Flash，填入 API Key 即可，断网自动回退本地）、"
        "快捷键。设置自动保存。</p>"
        "<p>识别并 AI 校对完成的字幕文本会与续播记录存在同一份数据文件里，"
        "下次打开同一视频直接调用，无需重新识别；从课程列表移除视频时这些数据一并清除。</p>"
        "<p>技术依赖：Qt 6 · FFmpeg（本机命令行）。所有分析均在本机进行，不上传数据。</p>"));

    auto *closeBtn = new QPushButton(QStringLiteral("关闭"), this);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);

    auto *lay = new QVBoxLayout(this);
    lay->addWidget(browser, 1);
    auto *row = new QHBoxLayout;
    row->addStretch();
    row->addWidget(closeBtn);
    lay->addLayout(row);
}
