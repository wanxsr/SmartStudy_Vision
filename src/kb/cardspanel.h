// ===== 知识卡片面板（右栏「卡片」页，内容 Agent 的展示层）：
//        生成入口（经任务队列）、Obsidian 导出入口、按类型/关键词过滤、
//        卡片列表 + 详情浏览（详情里的 [HH:MM:SS] 时间戳可点击跳转视频）。
//        只做展示与请求：生成走 TaskManager（TaskOp::Cards），数据源是 CardStore，
//        卡片增删改经 changed 信号自动刷新，与主窗口的耦合最小化。
#ifndef CARDSPANEL_H
#define CARDSPANEL_H

#include "cardstore.h"

#include <QVector>
#include <QWidget>

class QComboBox;
class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSplitter;
class QTextBrowser;

class CardsPanel : public QWidget
{
    Q_OBJECT
public:
    explicit CardsPanel(QWidget *parent = nullptr);

    QString videoPath() const { return m_path; }
    // 绑定视频（切换视频时调用）；durationMs<=0 表示未知
    void setVideo(const QString &path, qint64 durationMs);
    // 生成中/排队中：禁用「生成卡片」并显示状态（由主窗口驱动，模式同内容总结面板）
    void setGenerating(bool busy, const QString &info);
    // 答疑问答区：提问中禁输入；答案（含流式半截）展示到详情区
    void setAskBusy(bool busy, const QString &info);
    void presentAnswer(const QString &question, const QString &answer);

signals:
    void generateRequested(const QString &path);   // 点「生成卡片」→ 主窗口入队（是否结合断点画面读设置）
    void exportDocRequested(const QString &path);  // 导出菜单「整合文档」→ 主窗口出文件对话框（总结+卡片+地图单文件）
    void exportRequested(const QString &path);     // 导出菜单「Obsidian Vault」→ 主窗口执行增量同步
    void seekRequested(qint64 ms);                 // 双击卡片/点时间戳 → 跳转视频
    void settingsRequested();                      // 点「设置」→ 打开设置的知识卡片页
    void askRequested(const QString &path, const QString &question); // 答疑提问（云端流式）

private:
    void buildUi();
    void rebuild(); // 从 CardStore 重读 + 按过滤条件刷新列表
    void showCard(const KnowledgeCard &card);
    static QString toDetailHtml(const KnowledgeCard &card); // 摘要里 [HH:MM:SS] → 可点链接

    QLabel *m_title = nullptr;
    QPushButton *m_genBtn = nullptr;
    QPushButton *m_addBtn = nullptr;   // 新增卡片（手动添加知识条目，经 CardEditDialog）
    QPushButton *m_exportBtn = nullptr;
    QPushButton *m_cfgBtn = nullptr;
    QLabel *m_status = nullptr;
    
    QComboBox *m_typeFilter = nullptr;
    QLineEdit *m_filterEdit = nullptr;
    QListWidget *m_list = nullptr;
    QTextBrowser *m_detail = nullptr;
    QSplitter *m_split = nullptr;
    QLineEdit *m_askEdit = nullptr;    // 答疑提问输入
    QPushButton *m_askBtn = nullptr;
    QLabel *m_askStatus = nullptr;

    QString m_path;
    qint64 m_durationMs = 0;
    QVector<KnowledgeCard> m_cards; // 当前视频的全部卡片（过滤前）
};

#endif // CARDSPANEL_H
