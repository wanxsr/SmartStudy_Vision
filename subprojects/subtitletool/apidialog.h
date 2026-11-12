// ===== 在线 API 设置对话框（OpenAI 兼容 chat/completions）=====
//        三个字段：API 地址 / Key / 模型名，**全部必填、无隐藏默认值**——工具只用
//        用户显式保存的值（LlmUtils 的"空=智谱默认"兜底是主程序口径，子项目不用）。
//        读写走 SQLite 本地库（apiconfigstore：apiconfig.db 单行表）——下次打开自动
//        回填上次保存的值；管线经 compat getter 现读同库，保存即生效、无需重启。
//        「测试连接」用对话框里当前填写的值（未保存也可测）发一次极小请求验证连通性。
#ifndef APIDIALOG_H
#define APIDIALOG_H

#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>

class ApiDialog : public QDialog
{
    Q_OBJECT
public:
    explicit ApiDialog(QWidget *parent = nullptr);

private:
    void testConnection();
    void save();

    QLineEdit *m_base;     // API 地址（base_url 或完整 chat/completions 端点，必填）
    QLineEdit *m_key;      // API Key（密码框显示，必填）
    QLineEdit *m_model;    // 模型名（必填）
    QComboBox *m_tier;     // 模型档位：免费（并发保守，默认）/ 收费（并发拉满逼近上限）
    QPushButton *m_testBtn;
    QLabel *m_status;
};

#endif // APIDIALOG_H
