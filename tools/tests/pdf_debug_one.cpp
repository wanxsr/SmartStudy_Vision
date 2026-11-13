// ===== 最小调试探针：单页原始 selection 多边形（分组前）=====
// 目的：解释 align2 探针 dump 中的异常——同一 \n 行的多边形散布多个视觉行/不同 x，
//        但 selection.text() 回环 100% 精确。直接打印前几行的原始多边形坐标定位。
// 用法: pdf_debug_one <pdf> <page0based>
#include <QGuiApplication>
#include <QPdfDocument>
#include <QPdfSelection>
#include <QStringList>
#include <cstdio>

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    if (argc < 3) {
        std::printf("用法: pdf_debug_one <pdf> <page0based>\n");
        return 2;
    }
    QPdfDocument doc;
    if (doc.load(QString::fromLocal8Bit(argv[1])) != QPdfDocument::Error::None) {
        std::printf("load 失败\n");
        return 1;
    }
    const int page = QString::fromLocal8Bit(argv[2]).toInt();
    const QPdfSelection all = doc.getAllText(page);
    const QString text = all.text();
    std::printf("pageText 字符数=%d gaPoly=%d\n", text.size(), all.bounds().size());

    // 前 6 个非空 \n 行：打印行文本/区间 + 该行 selection 的全部原始多边形
    int cursor = 0, shown = 0;
    for (int i = 0; i <= text.size() && shown < 6; ++i) {
        if (i != text.size() && text[i] != QLatin1Char('\n'))
            continue;
        const int lineStart = cursor;
        const int lineLen = i - cursor;
        const QString line = text.mid(lineStart, lineLen);
        cursor = i + 1;
        if (line.trimmed().isEmpty())
            continue;
        ++shown;
        const QPdfSelection sel = doc.getSelectionAtIndex(page, lineStart, lineLen);
        std::printf("---- 行%d [%d,%d) poly=%d rt=%s\n", shown, lineStart, lineLen,
                    sel.bounds().size(), (sel.text() == line ? "exact" : "MISMATCH"));
        std::printf("      text=\"%s\"\n", line.left(60).toUtf8().constData());
        int k = 0;
        for (const QPolygonF &poly : sel.bounds()) {
            const QRectF br = poly.boundingRect();
            std::printf("      poly[%d] top=%.1f left=%.1f w=%.1f h=%.1f\n", k++, br.top(),
                        br.left(), br.width(), br.height());
            if (k >= 8) {
                std::printf("      ...（仅显示前 8 个）\n");
                break;
            }
        }
    }
    return 0;
}
