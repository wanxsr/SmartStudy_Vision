#include "mindmap.h"

#include <QCryptographicHash>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <cmath>

#include <algorithm>

// ===== 思维导图纯数据层实现（设计见 mindmap.h）=====

namespace MindMap {

namespace {

constexpr int kMaxDepth = 4;   // 根 + 3 层
constexpr int kMaxNodes = 80;  // 节点总数上限（防模型输出失控撑爆画布）
constexpr int kTitleCap = 40;  // 标题入库上限（提示词要求 ≤12 字，这里兜底）

// 递归解析一个 JSON 对象为节点。budget 为剩余节点预算（共享指针，全树共 80 个额度，
// 进入即扣减：实际解析的节点数恒 ≤ 上限）。leafTitles 为全树已见的叶子标题集——
// 去重护栏（2026-10-18）：glm-4-flash 实测会把同一要点按材料出处复制成一墙同名叶子
//（38×质心位置/22×质心计算 撞满 80 节点预算），提示词约束不住，必须在解析端硬去重。
bool parseNode(const QJsonObject &o, int depth, int *budget, const RefResolver &resolve,
               QSet<QString> *leafTitles, Node *out)
{
    if (*budget <= 0)
        return false;
    --*budget;
    Node n;
    n.title = o.value(QStringLiteral("title")).toString().simplified().left(kTitleCap);

    // ref：叶子指出处行号 → 回调反查时间/来源/原文。分支节点没有 ref 也正常。
    const int ref = o.value(QStringLiteral("ref")).toInt(-1.0) >= 0
                        ? int(o.value(QStringLiteral("ref")).toDouble())
                        : -1;
    if (ref > 0 && resolve)
        resolve(ref, &n.startMs, &n.source, &n.note);
    if (n.note.isEmpty())
        n.note = o.value(QStringLiteral("note")).toString().simplified();

    if (const QJsonValue cv = o.value(QStringLiteral("children")); cv.isArray()) {
        const QJsonArray arr = cv.toArray();
        for (const QJsonValue &v : arr) {
            if (*budget <= 0 || depth >= kMaxDepth)
                break; // 预算耗尽/到深度上限：剩余子树截断
            if (!v.isObject())
                continue;
            Node child;
            if (!parseNode(v.toObject(), depth + 1, budget, resolve, leafTitles, &child))
                continue;
            // 同名兄弟分支合并：先到者保留，后到者的子树并入（叶撞叶/叶撞枝则无可并，
            // 自然丢弃）。不同父节点下的同名分支不受影响——那是合法结构。
            const QString key = child.title.toLower();
            Node *dup = nullptr;
            for (Node &e : n.children) {
                if (e.title.toLower() == key) {
                    dup = &e;
                    break;
                }
            }
            if (dup)
                dup->children += child.children;
            else
                n.children << child;
        }
    }

    // 空 title 且无子节点：模型噪声，丢弃
    if (n.title.isEmpty() && n.children.isEmpty())
        return false;
    if (n.title.isEmpty())
        n.title = QStringLiteral("…");
    // 叶子同名去重（全树只留首个，大小写不敏感）：导图里同一要点只该有一个节点
    if (n.children.isEmpty()) {
        const QString key = n.title.toLower();
        if (leafTitles->contains(key))
            return false;
        leafTitles->insert(key);
    }
    *out = n;
    return true;
}

// 子树的叶子数（布局按叶子堆叠）
int leafCount(const QVector<FlatNode> &flat, int idx, const QHash<int, QVector<int>> &kids)
{
    const auto it = kids.constFind(idx);
    if (it == kids.constEnd() || it->isEmpty())
        return 1;
    int n = 0;
    for (int c : it.value())
        n += leafCount(flat, c, kids);
    return n;
}

// 多余关闭符净化（2026-10-19）：glm-4-flash 实测会在每个一级分支闭合后多打一个 '}'、
// 末尾多打一个 ']'（109'}' 对 102'{' 的非法 JSON，finish_reason=stop——不是截断，
// 截断抢救救不了）。字符串感知地扫一遍：关闭符与栈顶配对则弹栈保留，不配对或栈空
// 则丢弃（多余的关闭符只会破坏结构，丢掉后由 QJsonDocument 验证兜底）。
QString sanitizeClosers(const QString &s)
{
    QChar stack[128];
    int sp = 0;
    bool inStr = false;
    bool esc = false;
    QString out;
    out.reserve(s.size());
    for (QChar c : s) {
        if (inStr) {
            out += c;
            if (esc)
                esc = false;
            else if (c == '\\')
                esc = true;
            else if (c == '"')
                inStr = false;
            continue;
        }
        if (c == '"') {
            inStr = true;
        } else if (c == '{' || c == '[') {
            if (sp < 128)
                stack[sp++] = c;
        } else if (c == '}' || c == ']') {
            const QChar want = (c == '}') ? QLatin1Char('{') : QLatin1Char('[');
            if (sp > 0 && stack[sp - 1] == want) {
                --sp;
            } else {
                continue; // 多余/错位的关闭符：丢弃
            }
        }
        out += c;
    }
    return out;
}

// 缺逗号拼接修复（2026-10-19）：finish_reason=stop 的非法 JSON 里，除多余关闭符外
// 还有"直接拼接缺分隔逗号"形态——`}{"title"`（对象拼对象）、`"a""children"`（值后
// 直接跟下一键）。字符串感知地扫一遍：串外刚结束一个值（字符串/对象/数组闭合）后，
// 紧跟（跳过空白）开符（{/[）或引号（"）处补一个逗号——这一位置在合法 JSON 里
// 不可能出现，补逗号是唯一有意义的解释。
QString insertMissingCommas(const QString &s)
{
    QString out;
    out.reserve(s.size() + 8);
    bool inStr = false;
    bool esc = false;
    for (int i = 0; i < s.size(); ++i) {
        const QChar c = s.at(i);
        out += c;
        bool closedValue = false; // 串外刚结束一个值（字符串/对象/数组闭合）
        if (inStr) {
            if (esc)
                esc = false;
            else if (c == '\\')
                esc = true;
            else if (c == '"')
                closedValue = true; // 字符串值闭合（inStr 在下一轮重置前先记事件）
            if (closedValue)
                inStr = false;
        } else if (c == '"') {
            inStr = true;
        } else if (c == '}' || c == ']') {
            closedValue = true;
        }
        if (!closedValue)
            continue;
        int j = i + 1;
        while (j < s.size() && s.at(j).isSpace())
            ++j;
        if (j < s.size() && (s.at(j) == '{' || s.at(j) == '[' || s.at(j) == '"'))
            out += ',';
    }
    return out;
}

// 截断抢救（2026-10-17）：max_tokens 截断的 JSON 补齐关闭符后救活。
// 感知字符串/转义地扫一遍记下未闭合括号栈；再剥掉末尾悬挂的半个键值对
// （截断点常落在键名/冒号/逗号中间），最后按栈逆序补齐 } ] 。
// 深度上限 128 —— 导图节点 ≤80、层深 ≤4，实际栈深远够；溢出只会导致
// 补齐不全而被 QJsonDocument 验证拒绝，无副作用。
QString repairTruncatedJson(const QString &s)
{
    QChar stack[128];
    int sp = 0;
    bool inStr = false;
    bool esc = false;
    for (QChar c : s) {
        if (inStr) {
            if (esc)
                esc = false;
            else if (c == '\\')
                esc = true;
            else if (c == '"')
                inStr = false;
            continue;
        }
        if (c == '"') {
            inStr = true;
        } else if (c == '{' || c == '[') {
            if (sp < 128)
                stack[sp++] = c;
        } else if (c == '}' || c == ']') {
            if (sp > 0)
                --sp;
        }
    }

    QString t = s;
    if (inStr)
        t += '"'; // 截在字符串中间：先把字符串关上
    // 剥悬挂残渣：末尾是 ':' / ',' 直接剥；末尾是 "..." 且其配对开引号前是
    // ',' / '{' / '[' → 是没写完的键名（后面本该有 ':'），整段剥掉；
    // 配对开引号前是 ':' → 是完整值字符串，保留。
    while (!t.isEmpty()) {
        while (!t.isEmpty() && t.at(t.size() - 1).isSpace())
            t.chop(1);
        if (t.endsWith(QLatin1Char(':')) || t.endsWith(QLatin1Char(','))) {
            t.chop(1);
            continue;
        }
        if (t.endsWith(QLatin1Char('"'))) {
            int i = t.size() - 2;
            while (i >= 0) {
                if (t.at(i) == '"') {
                    int bs = 0;
                    int j = i - 1;
                    while (j >= 0 && t.at(j) == '\\') {
                        ++bs;
                        --j;
                    }
                    if (bs % 2 == 0)
                        break; // 未转义的配对开引号
                }
                --i;
            }
            if (i < 0)
                break;
            int k = i - 1;
            while (k >= 0 && t.at(k).isSpace())
                --k;
            const QChar prev = k >= 0 ? t.at(k) : QChar();
            if (prev == ',' || prev == '{' || prev == '[') {
                t.chop(t.size() - i); // 剥掉悬挂键名
                continue;
            }
        }
        break;
    }
    while (sp > 0)
        t += (stack[--sp] == '{') ? QLatin1Char('}') : QLatin1Char(']');
    return t;
}

} // namespace

int nodeCount(const Node &root)
{
    int n = 1;
    for (const Node &c : root.children)
        n += nodeCount(c);
    return n;
}

int depthOf(const Node &root)
{
    int d = 1;
    for (const Node &c : root.children)
        d = qMax(d, 1 + depthOf(c));
    return d;
}

bool parseLlmJson(const QString &text, const RefResolver &resolve, Node *root)
{
    if (!root)
        return false;
    // 剥 markdown 围栏行（```json / ```）
    QString t = text;
    if (t.contains(QLatin1String("```"))) {
        QStringList keep;
        const QStringList lines = t.split(QLatin1Char('\n'));
        for (const QString &l : lines)
            if (!l.trimmed().startsWith(QLatin1String("```")))
                keep << l;
        t = keep.join(QLatin1Char('\n'));
    }
    // 容忍前后杂文：取首个 { 起（一个 } 都没有的深度截断也整段交给抢救）
    const int b = t.indexOf(QLatin1Char('{'));
    if (b < 0)
        return false;
    const int e = t.lastIndexOf(QLatin1Char('}'));
    const QString body = (e > b) ? t.mid(b, e - b + 1) : t.mid(b);
    QJsonDocument doc = QJsonDocument::fromJson(body.toUtf8());
    if (!doc.isObject()) {
        // 截断抢救：max_tokens 截断的输出补齐 } ] 后再试一次（救不活才算真无效）
        doc = QJsonDocument::fromJson(repairTruncatedJson(body).toUtf8());
        // 多余关闭符抢救：模型分支闭合后多打 }/]（finish_reason=stop 的非法 JSON，
        // 与截断相反方向）——先丢多余关闭符，再补可能缺的尾部关闭符
        if (!doc.isObject())
            doc = QJsonDocument::fromJson(repairTruncatedJson(sanitizeClosers(body)).toUtf8());
        // 缺逗号拼接抢救：}{ 直接相邻（对象拼接缺分隔逗号）——补逗号后再走
        // 净化/补齐链（同一份坏输出可能同时带多余关闭符与缺逗号）
        if (!doc.isObject())
            doc = QJsonDocument::fromJson(
                repairTruncatedJson(sanitizeClosers(insertMissingCommas(body))).toUtf8());
        if (!doc.isObject())
            return false;
    }

    int budget = kMaxNodes;
    QSet<QString> leafTitles;
    Node r;
    if (!parseNode(doc.object(), 1, &budget, resolve, &leafTitles, &r))
        return false;
    *root = r;
    return true;
}

QJsonObject toJson(const Node &root)
{
    QJsonObject o;
    o.insert(QStringLiteral("t"), root.title);
    if (!root.note.isEmpty())
        o.insert(QStringLiteral("n"), root.note);
    if (root.startMs >= 0)
        o.insert(QStringLiteral("ms"), double(root.startMs));
    if (root.source != None)
        o.insert(QStringLiteral("s"), root.source);
    if (!root.children.isEmpty()) {
        QJsonArray ch;
        for (const Node &c : root.children)
            ch << toJson(c);
        o.insert(QStringLiteral("ch"), ch);
    }
    return o;
}

bool fromJson(const QJsonObject &o, Node *root)
{
    if (!root || !o.contains(QStringLiteral("t")))
        return false;
    Node n;
    n.title = o.value(QStringLiteral("t")).toString();
    n.note = o.value(QStringLiteral("n")).toString();
    n.startMs = o.value(QStringLiteral("ms")).toInt(-1);
    n.source = o.value(QStringLiteral("s")).toInt(None);
    if (const QJsonValue cv = o.value(QStringLiteral("ch")); cv.isArray()) {
        for (const QJsonValue &v : cv.toArray()) {
            Node c;
            if (v.isObject() && fromJson(v.toObject(), &c))
                n.children << c;
        }
    }
    if (n.title.isEmpty())
        return false;
    *root = n;
    return true;
}

QString materialFingerprint(const QString &summary, int pointCount, int cardCount,
                            const QString &clipDigest)
{
    const QString basis = QStringLiteral("%1|%2|%3|%4")
                              .arg(summary)
                              .arg(pointCount)
                              .arg(cardCount)
                              .arg(clipDigest);
    return QString::fromUtf8(
        QCryptographicHash::hash(basis.toUtf8(), QCryptographicHash::Sha1).toHex());
}

QString assessQuality(const Node &root, int materialLines, int withTsLines)
{
    const int nodes = nodeCount(root) - 1; // 不含根的有效节点数
    if (materialLines >= 15 && nodes < 4)
        return QStringLiteral("节点过少（仅 %1 个，材料 %2 行）").arg(nodes).arg(materialLines);
    if (materialLines >= 20 && root.children.size() < 2)
        return QStringLiteral("分支过少（仅 %1 个一级分支）").arg(root.children.size());
    if (materialLines >= 25 && depthOf(root) < 3)
        return QStringLiteral("没有层级（全部平铺在根下）");
    // ref 协议体检：材料带足够时间戳时，多数叶子应带出处（模型编行号或无视协议 → 不可信）
    if (withTsLines >= 10) {
        int leafMs = 0, leafNoMs = 0;
        std::function<void(const Node &)> walk = [&](const Node &n) {
            if (n.children.isEmpty()) {
                if (n.startMs >= 0)
                    ++leafMs;
                else
                    ++leafNoMs;
            }
            for (const Node &c : n.children)
                walk(c);
        };
        walk(root);
        if (leafNoMs > leafMs)
            return QStringLiteral("叶子大量缺出处（%1/%2 无 ref）")
                .arg(leafNoMs)
                .arg(leafNoMs + leafMs);
    }
    return QString();
}

QVector<FlatNode> flatten(const Node &root)
{
    QVector<FlatNode> out;
    // 递归先序展开（lambda 自递归需显式 std::function）
    std::function<void(const Node &, int, int)> walk = [&](const Node &n, int parent, int depth) {
        FlatNode f;
        f.title = n.title;
        f.note = n.note;
        f.startMs = n.startMs;
        f.source = n.source;
        f.parent = parent;
        f.depth = depth;
        const int idx = out.size();
        out << f;
        for (const Node &c : n.children)
            walk(c, idx, depth + 1);
    };
    walk(root, -1, 0);
    return out;
}

QVector<Vec2> layoutTree(const QVector<FlatNode> &flat, const LayoutParams &p)
{
    QVector<Vec2> pos(flat.size());
    if (flat.isEmpty())
        return pos;

    // 父 → 子下标表（保序）
    QHash<int, QVector<int>> kids;
    for (int i = 1; i < flat.size(); ++i)
        kids[flat.at(i).parent] << i;

    const qreal colStep = p.nodeWidth + p.hGap;
    const qreal rowStep = p.nodeHeight + p.vGap;

    // 单侧布局：该侧子树（根的若干孩子）按叶子纵向堆叠，父居子跨度质心。
    // sideX 为深度列基准（右+左-），返回该侧的 y 范围。
    qreal cursor = 0; // 叶子堆叠游标（布局中共享）
    std::function<void(int, int, qreal)> place = [&](int idx, int side, qreal colBase) {
        const auto it = kids.constFind(idx);
        const bool leaf = it == kids.constEnd() || it->isEmpty();
        if (leaf) {
            pos[idx].x = colBase;
            pos[idx].y = cursor;
            cursor += rowStep;
            return;
        }
        // 先摆子节点，再居中父节点
        qreal firstY = 0, lastY = 0;
        bool first = true;
        for (int c : it.value()) {
            place(c, side, colBase + side * colStep);
            if (first) {
                firstY = pos.at(c).y;
                first = false;
            }
            lastY = pos.at(c).y;
        }
        pos[idx].x = colBase;
        pos[idx].y = (firstY + lastY) / 2;
    };

    // 根的孩子按子树叶子数贪心分到左右（保持各自原顺序），体量更小的一侧先放
    const auto rootKids = kids.value(0);
    QVector<int> left, right;
    qreal leftLeaf = 0, rightLeaf = 0;
    for (int c : rootKids) {
        const int lc = leafCount(flat, c, kids);
        if (leftLeaf <= rightLeaf) {
            left << c;
            leftLeaf += lc;
        } else {
            right << c;
            rightLeaf += lc;
        }
    }

    // 右侧先摆、左侧续后：两次 place 共用 cursor，左右叶子天然串在一条纵带上；
    // 右翼从 +colStep 起、左翼从 -colStep 起（side 决定更深层的延伸方向），实现水平镜像
    cursor = 0;
    for (int c : right)
        place(c, +1, colStep);
    for (int c : left)
        place(c, -1, -colStep);

    // 根居两翼质心
    qreal sumY = 0;
    for (int c : rootKids)
        sumY += pos.at(c).y;
    pos[0].x = 0;
    pos[0].y = rootKids.isEmpty() ? 0 : sumY / rootKids.size();

    // 垂直居中到 y=0
    qreal lo = 0, hi = 0;
    for (const Vec2 &v : pos) {
        lo = qMin(lo, v.y);
        hi = qMax(hi, v.y);
    }
    const qreal mid = (lo + hi) / 2;
    for (Vec2 &v : pos)
        v.y -= mid;
    return pos;
}

// ---- 手动编辑（设计见 mindmap.h）----

// 路径分段导航："0" → 根；"0.2.1" → 逐级下标。越界/坏路径返回 nullptr。
Node *nodeAt(Node &root, const QString &path)
{
    const QStringList segs = path.split(QLatin1Char('.'), Qt::KeepEmptyParts);
    if (segs.isEmpty() || segs.first() != QStringLiteral("0"))
        return nullptr;
    Node *cur = &root;
    for (int i = 1; i < segs.size(); ++i) {
        bool ok = false;
        const int idx = segs.at(i).toInt(&ok);
        if (!ok || idx < 0 || idx >= cur->children.size())
            return nullptr;
        cur = &cur->children[idx];
    }
    return cur;
}

bool removeNode(Node &root, const QString &path)
{
    const int lastSep = path.lastIndexOf(QLatin1Char('.'));
    if (lastSep < 0)
        return false; // "0"（根）或坏路径：根不可删
    Node *parent = nodeAt(root, path.left(lastSep));
    if (!parent)
        return false;
    bool ok = false;
    const int idx = path.mid(lastSep + 1).toInt(&ok);
    if (!ok || idx < 0 || idx >= parent->children.size())
        return false;
    parent->children.removeAt(idx);
    return true;
}

// 递归摘除：只取最顶层 source==Manual 的子树（其内部不再扫描——整棵都是用户的）。
void takeManualWalk(Node &node, QVector<Node> *out)
{
    for (int i = node.children.size() - 1; i >= 0; --i) {
        if (node.children.at(i).source == Manual) {
            out->prepend(node.children.takeAt(i)); // prepend 保持原有从左到右顺序
        } else {
            takeManualWalk(node.children[i], out);
        }
    }
}

QVector<Node> takeManualNodes(Node &root)
{
    QVector<Node> out;
    takeManualWalk(root, &out);
    return out;
}

void mergeManualNodes(Node &root, const QVector<Node> &manuals)
{
    for (const Node &m : manuals) {
        // 与根的一级分支同名 → 并入该分支（用户的子节点追加到同名分支下）；否则挂根下
        Node *target = nullptr;
        for (Node &c : root.children) {
            if (c.title == m.title) {
                target = &c;
                break;
            }
        }
        if (target)
            target->children.append(m.children);
        else
            root.children.append(m);
    }
}

} // namespace MindMap
