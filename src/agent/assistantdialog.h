// ===== AI 助手提问浮窗（千问式无边框悬浮小窗；仅对话，与知识窗口相互独立）=====
//        助手拆分后的「提问部分」：视频状态行/聊天区/快捷短语/输入行。
//        标题条「知识」按钮打开知识窗口（独立窗口，与本窗互不嵌套）；
//        对话内对知识内容的增删改查经意图指令（maintain/generate 等）由主窗口执行。
//        无边框：自绘标题条（拖动/置顶/知识/最小化/关闭），右下角 QSizeGrip 缩放。
//        对话区：用户气泡 / 助手流式气泡 / 系统提示 / 画面缩略图嵌帧；时间戳可点。
#ifndef ASSISTANTDIALOG_H
#define ASSISTANTDIALOG_H

#include <QDialog>
#include <QRegularExpression>
#include <QTimer>
#include <QVector>

class QLabel;
class QLineEdit;
class QPushButton;
class QTextBrowser;
class QToolButton;
class QSizeGrip;

class AssistantDialog : public QDialog
{
    Q_OBJECT
public:
    explicit AssistantDialog(QWidget *parent = nullptr);

    // 顶部当前视频状态行（HTML；主窗口在换片/数据变化时刷新）
    void setVideoInfo(const QString &html);

    // 消息流：用户消息（原样转义）/ 助手流式气泡 / 助手最终气泡 / 系统提示
    void appendUserMessage(const QString &text);
    void beginAgentMessage();                        // 开一个流式气泡（无内容）
    void appendAgentDelta(const QString &fullText);  // 流式：喂入"累积到当前的全文"
    void finishAgentMessage(bool ok, const QString &html); // 收尾（无流式气泡则新开）
    void appendSystemMessage(const QString &html);   // 灰色斜体提示（✓/✗ 任务回执）

    // 在对话流末尾追加画面缩略图（AI 回答嵌帧/截图指令共用）：
    // frames = {视频内毫秒, jpg 绝对路径}；每帧一行、点击图片跳转该时刻
    void appendAgentImages(const QVector<QPair<qint64, QString>> &frames);

    void setBusy(bool busy, const QString &info);    // 状态行 + 发送钮变暂停钮
    bool isBusy() const { return m_busy; }

    // 「暂停」收尾：若流式气泡还挂着则关闭它（防 ▌光标残留），再给系统提示
    void finishStopped();

    // 新对话：清空消息流与流式状态（对话历史重置经 newChatRequested 由主窗口做）
    void clearConversation();

    // 知识面板合并（主窗口 setKnowledgeMerged 执行搬移；这里只挂载与切 UI 状态）
    void attachKnowledge(QWidget *w);
    void detachKnowledge();
    void applyKnowledgeAttachedUi(bool attached);
    bool knowledgeAttached() const { return m_knowledgeAttached; }

    // 纯文本 → HTML：转义后把 [HH:MM:SS] 换成可点链接（anchor "#t=秒"）
    static QString linkifyTimestamps(const QString &plain);

    // 时间引用（[MM:SS]/[HH:MM:SS]，兼容全角【】）的统一识别与换算——对话链接化/
    // 自动嵌帧/点击跳转全链路共用这一份，保证模型换种括号也能点、也能配图
    static const QRegularExpression &timestampRegex();
    static qint64 timestampMs(const QString &hms); // "MM:SS"/"H:MM:SS" → 毫秒

signals:
    void userSubmitted(const QString &text);
    void seekRequested(qint64 ms);
    void stopRequested();    // 生成/作答中点「暂停」（主窗口中止在途请求）
    void newChatRequested(); // 「新对话」（主窗口重置意图引擎的对话历史）
    // 知识面板合并/拆分开关（标题条「知识」钮）：merged=true 知识并入本窗右侧；
    // false 拆回独立知识窗口。实际搬移由主窗口 setKnowledgeMerged 执行。
    void knowledgeMergeRequested(bool merged);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override; // 标题条拖动移动窗口
    void resizeEvent(QResizeEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void closeEvent(QCloseEvent *event) override;

private:
    void sendCurrentInput();
    void submitPreset(const QString &text);
    void render();                 // 全量重绘聊天区（会话消息量小，重绘最稳）
    void saveGeometry_() const;    // 尾缀 _ 避免与 QDialog::saveGeometry 重名
    QWidget *buildChatColumn(QWidget *parent); // 对话列（视频行/聊天区/状态/短语/输入）
    QWidget *buildTitleBar();                  // 自绘标题条（拖动/置顶/知识/最小化/关闭）
    void positionPanelGrip();                  // 右下角缩放柄贴角

    enum Role
    {
        User,
        Agent,
        System
    };
    struct Entry
    {
        Role role;
        QString html;
    };

    QVector<Entry> m_entries;
    QString m_streamText;     // 流式中气泡的累积 HTML（空 = 无流式气泡）
    bool m_streamActive = false;
    bool m_busy = false;
    bool m_flushPending = false;

    // 知识面板合并状态（merged=知识面板在本窗右侧；拆分时右栏隐藏）
    bool m_knowledgeAttached = false;
    QWidget *m_titleBar = nullptr;
    QToolButton *m_pinBtn = nullptr;   // 置顶悬浮开关
    QToolButton *m_kbBtn = nullptr;    // 知识合并/拆分开关
    QSizeGrip *m_grip = nullptr;       // 右下角拖拽缩放
    QWidget *m_rightPlace = nullptr;   // 右侧分栏容器（拆分时隐藏）
    QWidget *m_knowledgeSlot = nullptr; // 知识面板挂载点
    QLabel *m_knowledgeHint = nullptr; // 拆分态提示
    bool m_pinned = false;             // 置顶悬浮（记忆）
    bool m_pinFlip = false;            // 置顶切换的 hide/show 过程标记（防误触发拆分）
    qint64 m_stopGuardMs = 0;          // 刚点过暂停的时间戳：双击暂停的第二击不转发送

    QTextBrowser *m_chat = nullptr;
    QLabel *m_video = nullptr;
    QLabel *m_status = nullptr;
    QLineEdit *m_input = nullptr;
    QPushButton *m_send = nullptr;
    QPushButton *m_newChat = nullptr; // 头部「新对话」
    QString m_lastUserText;           // 最近一句用户输入（失败重试用）
    QVector<QPushButton *> m_chips;
    QTimer m_flushTimer;
};

#endif // ASSISTANTDIALOG_H
