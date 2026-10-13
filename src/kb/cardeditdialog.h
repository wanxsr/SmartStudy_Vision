// ===== 知识卡片编辑对话框：卡片面板「新增卡片/编辑该卡片」共用的表单 =====
//        字段：类型/细类/标题/摘要/详解/关键词/起止时间（AI 产物也可人工修订）。
//        只做表单校验与组装：落库由调用方走 CardStore::addCard / updateCard，
//        时间输入支持 HH:MM:SS 与 MM:SS（留空 = 0，即无时间归属）。
#ifndef CARDEDITDIALOG_H
#define CARDEDITDIALOG_H

#include "cardstore.h"

#include <QDialog>

class QComboBox;
class QLineEdit;
class QTextEdit;

class CardEditDialog : public QDialog
{
    Q_OBJECT
public:
    explicit CardEditDialog(QWidget *parent = nullptr);

    // 表单 ↔ 卡片：loadCard 铺进表单；fillCard 把可编辑字段回填到 base 上
    //（id/path/缩略图/OCR/创建时间等库内属性原样保留）
    void loadCard(const KnowledgeCard &card);
    KnowledgeCard fillCard(const KnowledgeCard &base) const;

protected:
    void accept() override; // 确定前校验：标题非空、时间格式合法、结束不早于开始

private:
    QComboBox *m_type = nullptr;     // 分段/答疑/断点/总览
    QComboBox *m_subType = nullptr;  // 总结/重点/概念/公式/例题/提问
    QLineEdit *m_title = nullptr;
    QTextEdit *m_summary = nullptr;
    QTextEdit *m_detail = nullptr;
    QLineEdit *m_keywords = nullptr; // 顿号/逗号分隔
    QLineEdit *m_start = nullptr;    // HH:MM:SS 或 MM:SS
    QLineEdit *m_end = nullptr;
};

// 便捷入口：弹出表单，确定后回填 card 并返回 true（isNew 只影响窗口标题）
bool editKnowledgeCard(QWidget *parent, KnowledgeCard &card, bool isNew);

#endif // CARDEDITDIALOG_H
