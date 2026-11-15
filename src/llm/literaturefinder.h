// ===== 学术文献检索组件（AI 助手"查文献/对比文献"的工具层）：
//        Semantic Scholar Graph API（引用数/venue/影响力等硬指标，匿名免费）为主源，
//        arXiv Atom API（最新预印本，免费）自动回退；检索结果作为材料喂给云端 LLM
//        生成推荐/对比（防幻觉惯例：只准引用材料内数据）。另提供 openAccessPdf 下载
//        （QSaveFile 原子落盘）——下载完成后由主窗口挂讲义关联并入队解析（文献→讲义闭环）。
//        ⚠ 网络请求全部 GUI 线程（QNetworkAccessManager 惯例）；自建懒单例 NAM——
//        LlmUtils 的云端并发闸是 postChat 专用调度，裸 GET 与其无关，独立组件反而干净。
//        取消一律走 LlmUtils::cancelReply（禁裸 abort：会被判传输超时触发 fail，曾致 UAF）。
#ifndef LITERATUREFINDER_H
#define LITERATUREFINDER_H

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <atomic>

class QNetworkAccessManager;
class QNetworkReply;
class QSaveFile;

// 一篇文献的元数据（检索/对比共用；字段缺失时留空——解析端不补默认值，
// 材料组装端如实呈现"未知"，防编造）
struct PaperInfo
{
    QString title;
    QStringList authors;
    int year = 0;               // 发表年（0=未知）
    QString venue;              // 期刊/会议（预印本常为空或 "arXiv"）
    int citationCount = -1;     // 被引数（-1=该源无此数据，arXiv 即如此）
    int influentialCount = -1;  // S2 高影响力引用数（-1=无）
    QString abstract;           // 摘要（组装材料时截断）
    QString pdfUrl;             // 开放获取 PDF 直链（无则该篇不提供入库）
    QString externalId;         // ArXiv id 或 S2 paperId（入库文件名去重用）
    QString source;             // "s2" / "arxiv"（材料里标注元数据口径）
};

// 响应解析纯函数（命名空间暴露供离线自测抽取真实实现）：
// 输入原始字节，输出结构化列表；解析失败返回空表（调用方判空报错）。
// ⚠ 自测从源码抽取本组函数——改动实现/签名需同步 tools/tests/gen_literature_parse.sh
namespace LitParse {

// Semantic Scholar /graph/v1/paper/search 或 /search/match 的 JSON 响应
QVector<PaperInfo> parseS2Response(const QByteArray &json);

// arXiv /api/query 的 Atom XML 响应（entry 逐条；published 取年、id 提 arXiv id）
QVector<PaperInfo> parseArxivAtom(const QByteArray &xml);

} // namespace LitParse

class LiteratureFinder : public QObject
{
    Q_OBJECT
public:
    explicit LiteratureFinder(QObject *parent = nullptr);
    ~LiteratureFinder() override;

    bool busy() const { return m_busy; }

    // 关键词检索：S2 主源，失败/限流自动回退 arXiv。结果经 searchFinished 一次性返回
    //（含查询词，供调用方关联本次结果集）
    void searchAsync(const QString &query, int limit = 10);

    // 标题精确匹配单篇（对比用）：S2 /search/match 端点（404=未收录该题）。
    // 结果经 lookupFinished 返回；reason 非空=未找到/失败
    void lookupAsync(const QString &title);

    // 引用下钻（W4 前半，2026-11-16）：标题 → S2 match 拿 paperId →
    // /paper/{id}/references 拉参考文献列表（title/year/citationCount/openAccessPdf，
    // 最多 100 条）。结果经 referencesFinished 一次性返回（papers 空=未收录；
    // reason 非空=失败原因）。可入库：结果集与 searchAsync 同构，直接喂卡片链。
    void referencesAsync(const QString &title);

    // 下载开放获取 PDF：paper.pdfUrl 为空直接 fail；存 <papersDir>/<清洗标题>_<id>.pdf
    // （QSaveFile 原子提交，下载中经 progress 发 0~100）。完成经 downloadFinished(pdfPath)
    void downloadPdfAsync(const PaperInfo &paper, const QString &papersDir);

    void stop(); // 中止在途请求并作废回调（代次守卫）

signals:
    void stateChanged(const QString &info); // "检索文献…（Semantic Scholar）" 等
    // 检索完成（source = 实际使用的源："s2"/"arxiv"，材料组装端标注口径）
    void searchFinished(const QString &query, const QVector<PaperInfo> &papers,
                        const QString &source);
    // 单篇匹配完成（paper.externalId 为空 = 未找到；reason 非空 = 失败原因）
    void lookupFinished(const QString &title, const PaperInfo &paper,
                        const QString &reason);
    // 引用下钻完成（papers 空=未收录该题；reason 非空=失败原因）
    void referencesFinished(const QString &title, const QVector<PaperInfo> &papers,
                            const QString &reason);
    void downloadProgress(int percent);           // 0~100
    void downloadFinished(const QString &pdfPath, const QString &title);
    void failed(const QString &reason);

private:
    void startS2Search(const QString &query, int limit);
    void startArxivSearch(const QString &query, int limit);
    void startS2Match(const QString &title);
    void startArxivLookup(const QString &title);   // S2 匹配失败（非 404）的回退
    void startS2References(const QString &paperId, const QString &title);
    void startDownload(const PaperInfo &paper, const QString &target);
    QNetworkAccessManager *nam(); // 懒建（GUI 线程）

    bool m_busy = false;
    std::atomic<int> m_generation{0};
    QNetworkAccessManager *m_nam = nullptr;
    QNetworkReply *m_reply = nullptr;      // 当前在途（同一时刻至多一个请求）
    QSaveFile *m_saveFile = nullptr;       // 下载中的目标文件（finished 提交/放弃）
    QString m_downloadTitle;
    QString m_downloadDir;                 // 下载目录（中断重试复用）
    int m_downloadAttempt = 0;             // 已尝试次数（0 起，中断自动重试 1 次）
    PaperInfo m_downloadPaper;             // 在下载的文献（重试复用）
    qint64 m_downloadBytes = 0;
};

#endif // LITERATUREFINDER_H
