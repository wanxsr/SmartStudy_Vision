// ===== 思维导图纯数据层：AI 导图的节点模型/解析/序列化 + 布局。
//        本层只做纯计算（QtCore 可独立编译，供 tools/mindmap_selftest.sh 离线自测），
//        不碰数据库、不碰 UI：
//          · Node            —— AI 生成的层级导图（叶子可携带时间戳与来源）
//          · parseLlmJson    —— 解析大模型输出的 JSON 层级（ref 行号经回调反查出处）
//          · toJson/fromJson —— history.db 持久化序列化
//          · flatten/layoutTree —— 经典思维导图布局（根居中、子树左右分布）
//        （原 buildGraph/relaxGraph 术语共现图已随术语网下线整体移除，2026-10-07）
#ifndef MINDMAP_H
#define MINDMAP_H

#include <QJsonObject>
#include <QString>
#include <QVector>

#include <functional>

namespace MindMap {

// 节点出处（决定徽标文案与颜色；导图叶子/术语网术语共用）
enum Source
{
    None = 0,    // 分支/主题（无出处）
    Summary = 1, // 来自内容总结
    Point = 2,   // 来自知识点
    Card = 3,    // 来自知识卡片
    Clip = 4,    // 来自断点标签
    Manual = 5   // 用户手动添加（紫色；重新生成时自动保留并重新挂载）
};

// 思维导图节点：title 必填；叶子可带 startMs（点击跳转）与出处。
struct Node
{
    QString title;
    QString note;        // 补充说明（tooltip：出处原文）
    qint64 startMs = -1; // 关联时间戳（-1 = 无；分支/主题节点恒为 -1）
    int source = None;
    QVector<Node> children;
};

int nodeCount(const Node &root);
int depthOf(const Node &root); // 根=1

// ---- LLM 输出解析 ----
// 模型输出的 JSON 层级里，叶子用 "ref":行号 指出来源材料行（模型不推算时间，
// 时间/来源/原文由本回调按行号反查——与 KnowledgeExtractor 同一套防幻觉思路）。
using RefResolver = std::function<void(int ref, qint64 *startMs, int *source, QString *note)>;

// 解析大模型输出：容忍 ```json 围栏与前后杂文（取首个 { 到最后一个 }）。
// 限制：层级 ≤4（根+3 层）、节点总数 ≤80；坏字段忽略、空 title 子树丢弃。
bool parseLlmJson(const QString &text, const RefResolver &resolve, Node *root);

// ---- 持久化序列化（紧凑 JSON；键名压缩为 t/n/ms/s/ch）----
QJsonObject toJson(const Node &root);
bool fromJson(const QJsonObject &o, Node *root);

// 材料指纹：总结正文 + 知识点数 + 分段卡数 + 断点标签摘要（clipDigest，可空）的 SHA1。
// 生成侧（TaskManager）与展示侧（知识页）用同一函数比对，材料变了提示可重新生成。
// clipDigest 让"重打断点标签"也触发过时提示（2026-10-18 前只比前三者，标签改了图悄悄变旧）。
QString materialFingerprint(const QString &summary, int pointCount, int cardCount,
                            const QString &clipDigest = QString());

// 生成结果质量体检（2026-10-18）：空串=合格；非空=不达标原因（供生成端自动重试一次）。
// 依据材料规模分级判定——小材料不苛求：节点过少 / 分支过少 / 全平铺无层级 /
// 大量叶子不带 ref（材料有时间戳而模型无视行号协议）。
QString assessQuality(const Node &root, int materialLines, int withTsLines);

// ---- 树布局（经典思维导图：根居中，子树按体量对半分到左右两侧）----
struct Vec2
{
    qreal x = 0, y = 0;
};

// 扁平化：先序遍历，flat[0] 恒为根；parent 为 flat 下标（根为 -1）。
struct FlatNode
{
    QString title;
    QString note;
    qint64 startMs = -1;
    int source = None;
    int parent = -1;
    int depth = 0; // 根=0
};
QVector<FlatNode> flatten(const Node &root);

struct LayoutParams
{
    qreal nodeWidth = 168;
    qreal nodeHeight = 32;
    qreal hGap = 52;  // 层间水平间距
    qreal vGap = 8;   // 叶子纵向间距
};

// 布局：返回与 flat 对齐的坐标数组（根在原点，整体垂直居中）。
// 叶子纵向均匀排布、父节点居子节点跨度质心；根的子树按叶子数贪心分往两侧。
QVector<Vec2> layoutTree(const QVector<FlatNode> &flat, const LayoutParams &p);

// ---- 手动编辑（纯树操作，供视图右键与重生成保留逻辑共用；可离线自测）----
// 路径 "0"=根，"0.2.1"=根的第2个孩子的第1个孩子；越界返回 nullptr。
Node *nodeAt(Node &root, const QString &path);
// 摘除路径所指节点（根不可删返回 false；路径不存在返回 false）
bool removeNode(Node &root, const QString &path);
// 摘出树中全部手动节点（source==Manual；只取最顶层手动子树，不深入其内部）。
// 供重新生成前抢救用户补充——摘除后旧树即不含手动内容。
QVector<Node> takeManualNodes(Node &root);
// 把手动节点挂回新树：与根的一级分支同名者优先并入该分支（其子节点追加），
// 否则挂在根下。供重新生成后恢复用户补充。
void mergeManualNodes(Node &root, const QVector<Node> &manuals);

} // namespace MindMap

#endif // MINDMAP_H
