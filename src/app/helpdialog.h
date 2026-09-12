// ===== 帮助对话框（M7）：以只读富文本呈现各功能的使用说明。
#ifndef HELPDIALOG_H
#define HELPDIALOG_H

#include <QDialog>

class HelpDialog : public QDialog
{
    Q_OBJECT
public:
    explicit HelpDialog(QWidget *parent = nullptr);
};

#endif // HELPDIALOG_H
