// GENERATED from src/export/exportdialog.cpp — do not edit
#include <QString>
#include <QString>

QString escapeFilterPath(QString path)
{
    path.replace(QLatin1Char('\\'), QLatin1Char('/'));
    return path.replace(QLatin1Char(':'), QStringLiteral("\\\\:"));
}

QString escapeFilterPathQuoted(QString path)
{
    path.replace(QLatin1Char('\\'), QLatin1Char('/'));
    return path.replace(QLatin1Char(':'), QStringLiteral("\\:"));
}
