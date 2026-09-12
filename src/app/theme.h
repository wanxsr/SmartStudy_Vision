// ===== 全局深色主题：集中维护配色与通用 QSS 片段，保证各控件跨模块风格统一。
#ifndef THEME_H
#define THEME_H

#include <QString>

namespace Theme {

inline const QString kWindowBg    = QStringLiteral("#2D2D2D"); // 主窗口背景
inline const QString kDarkBg      = QStringLiteral("#1A1A1A"); // 视频/左列背景
inline const QString kAccent      = QStringLiteral("#4A90D9"); // 强调/开关按下
inline const QString kClipMark    = QStringLiteral("#FFD700"); // 断点金色
inline const QString kText        = QStringLiteral("#E6E6E6");
inline const QString kTextDim     = QStringLiteral("#9E9E9E");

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
    spacing: 4px;
}
QMenuBar::item {
    padding: 4px 10px;
    background: transparent;
}
QMenuBar::item:selected { background: #4A90D9; }
QMenu {
    background-color: #383838;
    border: 1px solid #555555;
}
QMenu::item { padding: 6px 24px 6px 12px; background: transparent; }
QMenu::item:selected { background: #4A90D9; }
QMenu::separator { height: 1px; background: #555555; margin: 4px 8px; }

QToolBar {
    background: #333333;
    spacing: 8px;
    padding: 2px 0px;
}
QToolBar::separator { width: 2px; background: #555555; margin: 6px 4px; }
QToolButton, QPushButton {
    background: #444444;
    border: 1px solid #555555;
    border-radius: 3px;
    padding: 4px 10px;
    color: #E6E6E6;
}
QToolButton:hover, QPushButton:hover { background: #505050; }
QToolButton:pressed, QPushButton:pressed { background: #3A3A3A; }
QToolButton:checked { background: #4A90D9; color: #FFFFFF; border-color: #5AA0E8; }
QToolButton:disabled, QPushButton:disabled { color: #777777; }

QSplitter::handle { background: #3A3A3A; }
QSplitter::handle:horizontal { width: 2px; }
QSplitter::handle:vertical { height: 2px; }

QTabWidget::pane {
    border: 1px solid #444444;
    top: -1px;
}
QTabBar::tab {
    background: #333333;
    padding: 6px 16px;
    border: 1px solid #444444;
    border-bottom: none;
    margin-right: 2px;
}
QTabBar::tab:selected { background: #3F3F3F; color: #FFFFFF; border-top: 2px solid #4A90D9; }
QTabBar::tab:hover:!selected { background: #3A3A3A; }

QListWidget, QTableWidget, QPlainTextEdit, QLineEdit, QTextEdit {
    background-color: #242424;
    border: 1px solid #444444;
    alternate-background-color: #2A2A2A;
    selection-background-color: #4A90D9;
    selection-color: #FFFFFF;
}
QListWidget::item { padding: 6px 8px; }
QListWidget::item:hover { background: #333333; }
QListWidget::item:selected { background: #4A90D9; color: #FFFFFF; }
QHeaderView::section {
    background: #383838;
    color: #DADADA;
    border: 1px solid #4A4A4A;
    padding: 4px 8px;
}
QTableWidget { gridline-color: #3A3A3A; }

QComboBox {
    background: #444444;
    border: 1px solid #555555;
    border-radius: 3px;
    padding: 2px 6px;
    min-height: 20px;
}
QComboBox QAbstractItemView {
    background: #383838;
    border: 1px solid #555555;
    selection-background-color: #4A90D9;
}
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
QSlider::add-page:horizontal { background: #4A4A4A; border-radius: 3px; }
QCheckBox::indicator { width: 14px; height: 14px; }
QScrollBar:vertical { background: #2A2A2A; width: 10px; }
QScrollBar::handle:vertical { background: #555555; border-radius: 5px; min-height: 24px; }
QScrollBar::add-line, QScrollBar::sub-line { height: 0; }
QScrollBar:horizontal { background: #2A2A2A; height: 10px; }
QScrollBar::handle:horizontal { background: #555555; border-radius: 5px; min-width: 24px; }
QStatusBar { background: #333333; color: #BBBBBB; }

#videoSurface { background-color: #1A1A1A; }
#logEdit {
    font-family: "Consolas", "Courier New", monospace;
    font-size: 12px;
}
#placeholderTitle { color: #9E9E9E; font-size: 14px; }
)");
}

} // namespace Theme

#endif // THEME_H
