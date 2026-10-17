// ===== Markdown 子集渲染器自测（离线 harness）=====
// 校验对象：src/kb/mdrender.cpp 整文件直接编译（纯函数、无 UI 依赖——比抽取更强，
// 测的就是源文件本体）。覆盖：标题/引用/列表缩进/加粗/HTML转义/裸时间戳链化（v1）
// + 管道表格/代码围栏/图片/callout/md链接（v2）。
#include <cstdio>

#include "mdrender.h"

static int g_fail = 0;

#define CHECK(cond, msg)                                                     \
    do {                                                                     \
        if (cond) {                                                          \
            std::printf("  [OK] %s\n", msg);                                 \
        } else {                                                             \
            std::printf("  [FAIL] %s\n", msg);                               \
            ++g_fail;                                                        \
        }                                                                    \
    } while (0)

int main()
{
    std::printf("== MdRender::toHtml v2 ==\n");

    // ---- v1 回归：标题层级 ----
    const QString h = MdRender::toHtml(
        QStringLiteral("# 大标题\n## 二级\n### [01:05] 卡片"));
    CHECK(h.contains(QStringLiteral("<h3>大标题</h3>")), "一级标题 → h3");
    CHECK(h.contains(QStringLiteral("<h4>二级</h4>")), "二级标题 → h4");
    CHECK(h.contains(QStringLiteral("<h5>")), "三级标题 → h5");
    // ---- 四级标题（2026-10-18：总结方言实存 #### 小节，此前漏渲染成正文段落）----
    const QString h4 = MdRender::toHtml(
        QStringLiteral("#### 圆环类题目步骤\n正文"));
    CHECK(h4.contains(QStringLiteral("<h6>圆环类题目步骤</h6>")), "四级标题 → h6");
    CHECK(!h4.contains(QStringLiteral("####")), "四级标题不再漏成正文");
    CHECK(MdRender::toHtml(QStringLiteral("###### 深层"))
              .contains(QStringLiteral("<h6>深层</h6>")),
          "五六级标题按 h6 兜底");

    // ---- v1 回归：引用 / 列表缩进 / 加粗 / 转义 / 裸时间戳 ----
    CHECK(MdRender::toHtml(QStringLiteral("> 注：可能过时"))
              .contains(QStringLiteral("<i>注：可能过时</i>")),
          "引用行 → 灰色斜体段落");
    const QString list = MdRender::toHtml(QStringLiteral("- 根\n  - 分支\n    - 叶子 [12:30]"));
    CHECK(list.contains(QStringLiteral("• 根")), "列表项带圆点");
    CHECK(list.contains(QStringLiteral("3px 18px")), "一级缩进 18px");
    CHECK(list.contains(QStringLiteral("3px 34px")), "二级缩进 34px");
    CHECK(MdRender::toHtml(QStringLiteral("- **多模态**：讲解"))
              .contains(QStringLiteral("<b>多模态</b>")),
          "加粗转换");
    const QString esc = MdRender::toHtml(QStringLiteral("- 标签 <b>与 & 符号 [12:30]"));
    CHECK(esc.contains(QStringLiteral("&lt;b&gt;")), "HTML 特殊字符转义");
    CHECK(esc.contains(QStringLiteral("<a href=\"#t=750\">[12:30]</a>")), "12:30 → 750s 链接");
    CHECK(MdRender::toHtml(QStringLiteral("[1:02:03]")).contains(QStringLiteral("href=\"#t=3723\"")),
          "1:02:03 → 3723s 链接");
    CHECK(MdRender::toHtml(QStringLiteral("a\n\nb")).count(QStringLiteral("<p")) == 2,
          "空行不产出段落");

    // ---- v2：管道表格 ----
    const QString tbl = MdRender::toHtml(QStringLiteral(
        "| 结构 | 平均 | 最坏 |\n|---|---|---|\n| 数组 | O(1) | O(1) |\n| 链表 | O(n) | O(n) |"));
    CHECK(tbl.contains(QStringLiteral("<table>")), "表格 → <table>");
    CHECK(tbl.contains(QStringLiteral("<th>结构</th>")) && tbl.contains(QStringLiteral("<th>最坏</th>")),
          "表头单元格");
    CHECK(tbl.contains(QStringLiteral("<td>O(1)</td>")), "数据单元格");
    CHECK(!tbl.contains(QStringLiteral("O(n)</th>")), "分隔行不渲染");
    // 非法分隔行 → 退回正文（不产出表格）
    CHECK(!MdRender::toHtml(QStringLiteral("| a | b |\n没有分隔行")).contains(QStringLiteral("<table")),
          "无分隔行不渲染表格");

    // ---- v2：代码围栏（公式）----
    const QString code = MdRender::toHtml(QStringLiteral(
        "```\nf(x) = ax² + bx + c\n判别式 Δ = b² - 4ac\n```"));
    CHECK(code.contains(QStringLiteral("Consolas,monospace")), "代码块 → 等宽深底");
    CHECK(code.contains(QStringLiteral("f(x) = ax² + bx + c")), "代码内容保留");
    CHECK(!code.contains(QStringLiteral("```")), "围栏符号剥离");

    // ---- v2：图片 ----
    CHECK(MdRender::toHtml(QStringLiteral("![画面说明](thumbs/keyframe_0.jpg)"), QStringLiteral("C:/base"))
              .contains(QStringLiteral("[图缺失]")),
          "图片不存在 → 缺失占位（file:/// 仅对存在文件生成）");
    CHECK(MdRender::toHtml(QStringLiteral("![说明](x.jpg)")).contains(QStringLiteral("[图]")),
          "无 baseDir → 占位");

    // ---- v2：callout（自测题）----
    const QString quiz = MdRender::toHtml(QStringLiteral(
        "> [!question] 第1题：栈的特点是什么？\n> 追加题干行\n"
        "> [!success]- 答案\n> 后进先出 LIFO"));
    CHECK(quiz.contains(QStringLiteral("<b>Q：</b>")), "题干 → Q： 前缀");
    CHECK(quiz.contains(QStringLiteral("追加题干行")), "题干多行收集");
    CHECK(quiz.contains(QStringLiteral("答案：")), "答案 → 答案： 前缀");
    CHECK(quiz.contains(QStringLiteral("color:#9E9E9E")), "答案灰色样式");

    // ---- v2：md 链接（zhiying:// 跨协议）----
    const QString link = MdRender::toHtml(QStringLiteral(
        "[12:30](zhiying://open?video=%E7%8C%B4%E5%8D%9A%E5%A3%AB.mp4&t=750)"));
    CHECK(link.contains(QStringLiteral("<a href=\"zhiying://open?video=")), "zhiying 链接原样透出");
    CHECK(link.contains(QStringLiteral(">12:30</a>")), "链接文本保留（方括号由 md 语法消费）");

    if (g_fail == 0) {
        std::printf("\n全部通过\n");
        return 0;
    }
    std::printf("\n%d 个用例失败\n", g_fail);
    return 1;
}
