// ===== UI 公共小工具：表格统一配置。
//        断点管理/静音分析/任务队列/字幕编辑器/快捷键表五处此前各自手写同一套
//        表格初始化（隐藏竖头/行选择/隔行变色/只读），收敛到一个入口避免口径漂移。
#ifndef UIHELPERS_H
#define UIHELPERS_H

#include <QAbstractItemView>
#include <QHeaderView>
#include <QStringList>
#include <QTableWidget>

namespace UiHelpers {

// 表格统一初始化：headers 为列标题；editable=false 时禁用编辑触发。
// 列宽模式/选择模式/拖拽等各面板差异项由调用方在其后自行设置。
inline void setupTable(QTableWidget *table, const QStringList &headers,
                       QAbstractItemView::SelectionMode mode = QAbstractItemView::ExtendedSelection,
                       bool editable = false)
{
    table->setColumnCount(headers.size());
    table->setHorizontalHeaderLabels(headers);
    table->verticalHeader()->setVisible(false);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(mode);
    table->setAlternatingRowColors(true);
    if (!editable)
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
}

} // namespace UiHelpers

#endif // UIHELPERS_H
