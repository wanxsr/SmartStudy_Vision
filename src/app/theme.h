// ===== 全局深色主题：集中维护配色与通用 QSS 片段，保证各控件跨模块风格统一。
#ifndef THEME_H
#define THEME_H

#include <QColor>
#include <QString>

namespace Theme {

// 语义状态色：任务队列/课程列表/播放器全屏层等共用一套，
// 避免同一含义出现两种颜色（此前"失败"就有 #EF5350 与 #FF5A5A 两套）。
inline QColor colorAccent()  { return QColor(QStringLiteral("#4A90D9")); } // 全局强调色
inline QColor colorSuccess() { return QColor(QStringLiteral("#66BB6A")); } // 成功
inline QColor colorDanger()  { return QColor(QStringLiteral("#EF5350")); } // 失败
inline QColor colorWarning() { return QColor(QStringLiteral("#FFB74D")); } // 已取消/告警
inline QColor colorPending() { return QColor(QStringLiteral("#FFB020")); } // 进行中
inline QColor colorHint()    { return QColor(QStringLiteral("#9E9E9E")); } // 次要说明文字
inline QColor colorGold()    { return QColor(QStringLiteral("#FFD700")); } // 断点标记默认金

inline QString appStylesheet()
{
    return QStringLiteral(R"(
QMainWindow, QWidget {
    background-color: #2D2D2D;
    color: #E6E6E6;
    font-size: 13px;
}
QMenuBar {
    background-color: #333333;
    border-bottom: 1px solid #3A3A3A;
    spacing: 4px;
}
QMenuBar::item {
    padding: 4px 10px;
    background: transparent;
    border-radius: 4px;
}
QMenuBar::item:selected { background: #414141; }
QMenuBar::item:pressed { background: #4A4A4A; }
QMenu {
    background-color: #383838;
    border: 1px solid #4A4A4A;
    border-radius: 6px;
    padding: 4px;
}
QMenu::item { padding: 6px 24px 6px 12px; background: transparent; border-radius: 4px; }
QMenu::item:selected { background: #4A90D9; }
QMenu::item:disabled { color: #777777; }
QMenu::separator { height: 1px; background: #4A4A4A; margin: 4px 8px; }

QToolBar {
    background: #333333;
    border-bottom: 1px solid #3A3A3A;
    spacing: 6px;
    padding: 3px 6px;
}
QToolBar::separator { width: 1px; background: #454545; margin: 5px 5px; }
/* 工具栏按钮扁平化：无底无边，hover 才浮出圆角底——一行按钮不再像一排砖头 */
QToolBar QToolButton {
    background: transparent;
    border: none;
    border-radius: 6px;
    padding: 4px 12px;
    color: #D6D6D6;
}
QToolBar QToolButton:hover { background: #414449; color: #FFFFFF; }
QToolBar QToolButton:pressed { background: #383B40; }
QToolButton, QPushButton {
    background: #444444;
    border: 1px solid #555555;
    border-radius: 6px;
    padding: 4px 12px;
    color: #E6E6E6;
}
QToolButton:hover, QPushButton:hover { background: #505050; border-color: #616161; }
QToolButton:pressed, QPushButton:pressed { background: #3A3A3A; }
QPushButton:focus { border-color: #4A90D9; }
QToolButton:checked { background: #4A90D9; color: #FFFFFF; border-color: #5AA0E8; }
QToolButton:disabled, QPushButton:disabled { color: #777777; background: #3A3A3A; border-color: #4A4A4A; }

QToolTip {
    background-color: #3C3C3C;
    color: #E6E6E6;
    border: 1px solid #5A5A5A;
    border-radius: 4px;
    padding: 4px 8px;
}

QSplitter::handle { background: #3A3A3A; }
QSplitter::handle:horizontal { width: 2px; }
QSplitter::handle:vertical { height: 2px; }

QTabWidget::pane {
    border: 1px solid #444444;
    border-radius: 0 0 4px 4px;
    top: -1px;
}
QTabBar::tab {
    background: transparent;
    padding: 6px 16px;
    border: none;
    border-bottom: 2px solid transparent;
    margin-right: 2px;
    color: #B8B8B8;
}
QTabBar::tab:selected { color: #FFFFFF; border-bottom: 2px solid #4A90D9; }
QTabBar::tab:hover:!selected { color: #E0E0E0; }

QListWidget, QTableWidget, QPlainTextEdit, QLineEdit, QTextEdit {
    background-color: #242424;
    border: 1px solid #444444;
    border-radius: 6px;
    alternate-background-color: #2A2A2A;
    selection-background-color: #4A90D9;
    selection-color: #FFFFFF;
}
QPlainTextEdit:focus, QLineEdit:focus, QTextEdit:focus { border-color: #4A90D9; }
QListWidget { border-radius: 4px; }
QListWidget::item { padding: 6px 8px; border-radius: 4px; }
QListWidget::item:hover { background: #333333; }
QListWidget::item:selected { background: #4A90D9; color: #FFFFFF; }
QHeaderView {
    background: transparent;
    border: none;
}
QHeaderView::section {
    background: #383838;
    color: #DADADA;
    border: none;
    border-bottom: 1px solid #4A4A4A;
    padding: 5px 8px;
}
QTableWidget { gridline-color: #3A3A3A; }

QComboBox {
    background: #444444;
    border: 1px solid #555555;
    border-radius: 6px;
    padding: 2px 8px;
    min-height: 20px;
}
QComboBox:hover { background: #505050; border-color: #616161; }
QComboBox:focus { border-color: #4A90D9; }
QComboBox::drop-down { border: none; width: 18px; }
QComboBox QAbstractItemView {
    background: #383838;
    border: 1px solid #4A4A4A;
    border-radius: 4px;
    selection-background-color: #4A90D9;
    outline: none;
}
QSpinBox {
    background: #444444;
    border: 1px solid #555555;
    border-radius: 6px;
    padding: 2px 6px;
}
QSpinBox:focus { border-color: #4A90D9; }
QSlider::groove:horizontal {
    height: 6px;
    background: #4A4A4A;
    border-radius: 3px;
}
QSlider::sub-page:horizontal { background: #4A90D9; border-radius: 3px; }
QSlider::handle:horizontal {
    width: 14px;
    margin: -5px 0;
    border-radius: 7px;
    background: #E6E6E6;
}
QSlider::handle:horizontal:hover { background: #FFFFFF; }
QSlider::add-page:horizontal { background: #4A4A4A; border-radius: 3px; }
QCheckBox::indicator { width: 14px; height: 14px; }
QScrollBar:vertical { background: transparent; width: 8px; margin: 0; }
QScrollBar::handle:vertical { background: #4A4A4A; border-radius: 4px; min-height: 24px; }
QScrollBar::handle:vertical:hover { background: #5A5A5A; }
QScrollBar::add-line, QScrollBar::sub-line { height: 0; }
QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }
QScrollBar:horizontal { background: transparent; height: 8px; margin: 0; }
QScrollBar::handle:horizontal { background: #4A4A4A; border-radius: 4px; min-width: 24px; }
QScrollBar::handle:horizontal:hover { background: #5A5A5A; }
QStatusBar {
    background: #333333;
    color: #BBBBBB;
    border-top: 1px solid #3A3A3A;
}
QStatusBar::item { border: none; }

#videoSurface { background-color: #1A1A1A; }
#logEdit {
    font-family: "Consolas", "Courier New", monospace;
    font-size: 12px;
}
#placeholderTitle { color: #9E9E9E; font-size: 14px; }

/* ---- 右栏浮层面板（#rightPanel）紧凑化：行高/内距收紧，同屏多信息 ---- */
#rightPanel QTabWidget::pane { border: 1px solid #555555; border-top: none; }
/* 标签水平 padding 22×2（2026-09-29 用户要求每标签再加宽 10px；改这里必须同步
   panelFittedWidth 的"文本+47"公式，否则面板贴合宽算错） */
#rightPanel QTabBar::tab { padding: 3px 22px; margin-right: 1px; }
#rightPanel QTableWidget::item, #rightPanel QTreeWidget::item,
#rightPanel QListWidget::item { padding: 0px 4px; }
#rightPanel QTableWidget { gridline-color: #333333; }
#rightPanel QHeaderView::section { padding: 2px 6px; font-size: 12px; }
#rightPanel { border-left: 1px solid #555555; }

/* ---- GPT 骨架左侧栏（#sideBar）：导航按钮扁平全宽，hover 浮出 ---- */
#sideBar {
    background: #2A2A2A;
    border-right: 1px solid #3A3A3A;
}
#sideBar QToolButton {
    background: transparent;
    border: none;
    border-radius: 6px;
    padding: 6px 10px;
    color: #D6D6D6;
    text-align: left;
}
#sideBar QToolButton:hover { background: #3C3F45; color: #FFFFFF; }
#sideBar QToolButton:pressed { background: #383B40; }
)");
}

} // namespace Theme

#endif // THEME_H
