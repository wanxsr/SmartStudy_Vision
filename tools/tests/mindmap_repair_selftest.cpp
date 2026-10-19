// 思维导图「截断抢救」自测：直接编入修改后的 src/kb/mindmap.cpp（纯数据层，无 Q_OBJECT），
// 覆盖 parseLlmJson 对 max_tokens 截断 JSON 的端到端恢复能力。
// 构建（Git Bash，仓库根执行）：
//   g++ -std=c++17 -I C:/Qt/6.8.3/mingw_64/include -I C:/Qt/6.8.3/mingw_64/include/QtCore \
//       tools/tests/mindmap_repair_selftest.cpp -LC:/Qt/6.8.3/mingw_64/lib -lQt6Core \
//       -o build/mindmap_repair_selftest.exe
//   PATH="/c/Qt/6.8.3/mingw_64/bin:$PATH" ./build/mindmap_repair_selftest.exe
#include "../../src/kb/mindmap.cpp"

#include <QFile>
#include <cstdio>

static int failures = 0;

static void check(const char *name, const QString &truncated, bool expectOk,
                  const QString &expectTitle = QString(), int expectTopChildren = -1)
{
    MindMap::Node root;
    const bool ok = MindMap::parseLlmJson(truncated, MindMap::RefResolver(), &root);
    if (ok != expectOk) {
        printf("FAIL %s: 解析结果 ok=%d（期望 %d）\n", name, int(ok), int(expectOk));
        ++failures;
        return;
    }
    if (ok && !expectTitle.isEmpty() && root.title != expectTitle) {
        printf("FAIL %s: title=\"%s\"（期望 \"%s\"）\n", name, qPrintable(root.title),
               qPrintable(expectTitle));
        ++failures;
        return;
    }
    if (ok && expectTopChildren >= 0 && root.children.size() != expectTopChildren) {
        printf("FAIL %s: 一级分支 %d 个（期望 %d）\n", name, root.children.size(),
               expectTopChildren);
        ++failures;
        return;
    }
    printf("PASS %s\n", name);
}

int main()
{
    // 1. 完整 JSON 不受影响（回归保护）
    check(QStringLiteral("完整JSON原样通过").toUtf8().constData(),
          QStringLiteral("{\"title\":\"数据结构\",\"children\":[{\"title\":\"栈\"},{\"title\":\"队列\"}]}"),
          true, QStringLiteral("数据结构"), 2);
    // 2. 截断在嵌套数组中（今晚日志场景：写到一半）
    check("截断-嵌套数组中",
          QStringLiteral("{\"title\":\"数据结构\",\"children\":[{\"title\":\"栈\"},{\"title\":\"链表\""),
          true, QStringLiteral("数据结构"), 1);
    // 3. 截断在字符串中间（深度截断：连一个 } 都没有）。
    //    补引号后 {"title":"前序"} 即为完整叶子——恢复出已写完的 1 个分支
    check("截断-字符串中间且无闭括号",
          QStringLiteral("{\"title\":\"二叉树的遍历\",\"children\":[{\"title\":\"前序"),
          true, QStringLiteral("二叉树的遍历"), 1);
    // 4. 悬挂键名（"c 后截断）
    check("悬挂键名",
          QStringLiteral("{\"title\":\"a\",\"note"),
          true, QStringLiteral("a"));
    // 5. 悬挂键名+冒号（"c": 后截断）
    check("悬挂键与冒号",
          QStringLiteral("{\"title\":\"a\",\"note\":"),
          true, QStringLiteral("a"));
    // 6. 截断在数值中（ref:12 → 12 保留）
    check("截断在数字后",
          QStringLiteral("{\"title\":\"a\",\"children\":[{\"title\":\"b\",\"ref\":12"),
          true, QStringLiteral("a"), 1);
    // 7. 带转义引号的字符串截断
    check("转义引号截断",
          QStringLiteral("{\"title\":\"讲\\\"栈\\\"这一节\",\"children\":[{\"title\":\"x\""),
          true, QStringLiteral("讲\"栈\"这一节"), 1);
    // 8. 带 markdown 围栏 + 前后杂文 + 截断（组合场景）
    check("围栏杂文+截断",
          QStringLiteral("好的，以下是导图：\n```json\n{\"title\":\"操作系统\",\"children\":"
                         "[{\"title\":\"进程\"},{\"title\":\"内存\"}\n```\n希望有帮助"),
          true, QStringLiteral("操作系统"), 2);
    // 9. 彻底的垃圾（连 { 都没有）：必须仍然失败
    check("无JSON仍失败", QStringLiteral("模型说：我整理不出来"), false);
    // 10. 只有半个对象且无法成json：{"title  ← 连引号都没闭合完整键名也没值
    //     抢救后 {"title → 补"→ {"title" 悬挂键名剥掉 → {} → 无 title 键 → parseNode 空 → false
    check("残渣剥离后仍无效则失败", QStringLiteral("{\"title"), false);
    // 11. 多余关闭符（2026-10-19 真实抓包场景）：模型每个一级分支闭合后多打一个 '}'、
    //     末尾多打一个 ']'（finish_reason=stop 的非法 JSON，与截断相反方向）。
    //     sanitizeClosers 丢弃多余关闭符后应恢复出 2 个一级分支。
    check("多余关闭符-分支后多余}",
          QStringLiteral("{\"title\":\"质心\",\"children\":[{\"title\":\"规则物体\",\"children\":"
                         "[{\"title\":\"形状中心\",\"ref\":4}]}},{\"title\":\"圆环\",\"children\":"
                         "[{\"title\":\"质心计算\",\"ref\":12}]}]}]"),
          true, QStringLiteral("质心"), 2);
    // 12. 多余关闭符 + 字符串里的括号字面量（净化必须字符串感知，不碰串内字符）
    check("多余关闭符-串内括号",
          QStringLiteral("{\"title\":\"a{b}c\",\"children\":[{\"title\":\"x\",\"ref\":1}}},"
                         "{\"title\":\"y\",\"ref\":2}]}"),
          true, QStringLiteral("a{b}c"), 2);
    // 14. 缺逗号-对象直接拼接（2026-10-19）：}{ 相邻，finish_reason=stop 的另一坏形态
    check("缺逗号-对象拼接",
          QStringLiteral("{\"title\":\"质心\",\"children\":[{\"title\":\"规则\",\"ref\":1}"
                         "{\"title\":\"圆环\",\"ref\":2}]}"),
          true, QStringLiteral("质心"), 2);
    // 15. 缺逗号-值后直接跟下一键（"a""children"，中间隔着空白同样处理）
    check("缺逗号-值后跟键",
          QStringLiteral("{\"title\":\"质心\" \"children\":[{\"title\":\"规则\",\"ref\":1}]}"),
          true, QStringLiteral("质心"), 1);
    // 16. 缺逗号 + 围栏杂文组合（拼接修复与围栏剥离/截取路径叠加）
    check("缺逗号+围栏杂文",
          QStringLiteral("好的：\n{\"title\":\"质心\",\"children\":[{\"title\":\"规则\",\"ref\":1}"
                         "{\"title\":\"圆环\",\"ref\":2}]}\n以上"),
          true, QStringLiteral("质心"), 2);

    // 13. 真实坏样例回归（fixtures/mindmap_bad_extra_closers.txt：2026-10-19 猴博士.mp4
    // 真实模型输出，109'}' 对 102'{' + 9']' 对 8'['）。文件在则必测，不在跳过（发布环境）
    {
        QFile f(QStringLiteral("tools/tests/fixtures/mindmap_bad_extra_closers.txt"));
        if (f.open(QIODevice::ReadOnly)) {
            const QString raw = QString::fromUtf8(f.readAll());
            MindMap::Node root;
            const bool ok = MindMap::parseLlmJson(raw, MindMap::RefResolver(), &root);
            if (!ok) {
                printf("FAIL 真实坏样例: parseLlmJson 仍失败\n");
                ++failures;
            } else {
                printf("PASS 真实坏样例（title=%s 一级分支 %d 节点 %d）\n",
                       qPrintable(root.title), int(root.children.size()),
                       MindMap::nodeCount(root));
            }
        }
    }

    if (failures) {
        printf("%d 个用例失败\n", failures);
        return 1;
    }
    printf("全部通过\n");
    return 0;
}
