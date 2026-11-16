// ===== AI 助手对话窗（千问式无边框；左=对话列，右=知识五视图，合并单窗可折叠）=====
//        知识不再是独立窗口：本窗创建后由主窗口把知识面板挂进右侧（attachKnowledge），
//        主窗口所有"打开知识"的入口都落到本窗（自动合并，无合并/拆分开关、无置顶）。
//        右侧知识区可经标题条「知识库」钮折叠到左侧（对话列占满、窗口可收窄，
//        折叠态跨会话记忆）；对话内对知识内容的增删改查经意图指令由主窗口执行。
//        无边框：自绘标题条（拖动/最小化/关闭），右下角 QSizeGrip 缩放。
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
class QSplitter;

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

    // 知识面板挂载（主窗口在创建本窗后立即调用，把知识五视图挂进右侧；此后常驻）
    void attachKnowledge(QWidget *w);

    // 纯文本 → HTML：转义后把 [HH:MM:SS] 换成可点链接（anchor "#t=秒"）
    static QString linkifyTimestamps(const QString &plain);

    // 全锚点链接化：时间戳 + 讲义页码 [页 N]（docPaths=候选 PDF 表，点击端消歧用）。
    // 成稿收尾统一走这里——页码锚点的实现收敛在 LlmUtils::linkifyPageRefs 一处
    static QString linkifyAll(const QString &plain, const QStringList &docPaths);

    // 时间引用（[MM:SS]/[HH:MM:SS]，兼容全角【】）的统一识别与换算——对话链接化/
    // 自动嵌帧/点击跳转全链路共用这一份，保证模型换种括号也能点、也能配图
    static const QRegularExpression &timestampRegex();
    static qint64 timestampMs(const QString &hms); // "MM:SS"/"H:MM:SS" → 毫秒

signals:
    void userSubmitted(const QString &text);
    void seekRequested(qint64 ms);
    void stopRequested();    // 生成/作答中点「暂停」（主窗口中止在途请求）
    void newChatRequested(); // 「新对话」（主窗口重置意图引擎的对话历史）
    // 讲义页码链接被点（docList=候选 PDF 绝对路径表 '|' 分隔；多份时主窗口消歧）
    void openPdfPageRequested(const QString &docList, int page);
    // 文献「📥 入库」链接被点（idx=本次检索结果集的下标，主窗口下载 PDF 并挂讲义）
    void downloadPaperRequested(int idx);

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
    QWidget *buildTitleBar();                  // 自绘标题条（拖动/知识库折叠/最小化/关闭）
    void positionPanelGrip();                  // 右下角缩放柄贴角
    // 右侧知识区折叠/展开（2026-11-16）：折叠=整块收入左侧、对话列占满窗口，
    // 并允许窗口收窄成纯对话小窗（最小宽放松）；状态记忆到 QSettings，跨会话保留。
    // persist=false（默认收起的构造期路径）只应用不落键——键缺失保持"未设置"语义
    void applyKnowledgePanel(bool visible, bool persist = true);
    void toggleKnowledgePanel();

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

    QWidget *m_titleBar = nullptr;
    QSizeGrip *m_grip = nullptr;        // 右下角拖拽缩放
    QWidget *m_rightPlace = nullptr;    // 右侧分栏容器（知识面板常驻，可折叠）
    QWidget *m_knowledgeSlot = nullptr; // 知识面板挂载点
    QToolButton *m_knowledgeToggle = nullptr; // 标题条「知识库」折叠钮（checked=展开态）
    QSplitter *m_split = nullptr;       // 左右分栏体（折叠前存列宽，展开时还原）
    QList<int> m_lastSplitSizes;        // 折叠前的分栏宽度（空=用默认 400/700）
    qint64 m_stopGuardMs = 0;           // 刚点过暂停的时间戳：双击暂停的第二击不转发送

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
