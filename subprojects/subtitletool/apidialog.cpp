#include "apidialog.h"

#include "apiconfigstore.h"
#include "llmutils.h"
#include "theme.h"

#include <QFormLayout>
#include <QHBoxLayout>
#include <QPointer>
#include <QSettings>
#include <QVBoxLayout>

namespace {

// base_url → 完整端点（与 LlmUtils::onlineChatEndpoint 同规则；这里作用于对话框
// 当前填写值，供"未保存先测试"。base 已在调用前校验非空，这里只做 URL 规整）
QString completeEndpoint(QString base)
{
    base = base.trimmed();
    if (!base.contains(QStringLiteral("chat/completions")))
        base += base.endsWith(QLatin1Char('/')) ? QStringLiteral("chat/completions")
                                                : QStringLiteral("/chat/completions");
    return base;
}

} // namespace

ApiDialog::ApiDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(QStringLiteral("在线 API 设置（OpenAI 兼容）"));
    setStyleSheet(Theme::appStylesheet());
    setMinimumWidth(480);

    auto *form = new QFormLayout;

    m_base = new QLineEdit(this);
    form->addRow(QStringLiteral("API 地址"), m_base);

    m_key = new QLineEdit(this);
    m_key->setEchoMode(QLineEdit::Password);
    m_key->setPlaceholderText(QStringLiteral("sk-… / 各家控制台签发的 Key"));
    form->addRow(QStringLiteral("API Key"), m_key);

    m_model = new QLineEdit(this);
    form->addRow(QStringLiteral("模型名"), m_model);

    // 模型档位：决定校对/翻译的并发与分块策略（QSettings llm/apiTier）
    m_tier = new QComboBox(this);
    m_tier->addItem(QStringLiteral("免费（并发保守，默认）"), QStringLiteral("free"));
    m_tier->addItem(QStringLiteral("收费（并发拉满，逼近上限）"), QStringLiteral("paid"));
    form->addRow(QStringLiteral("模型档位"), m_tier);
    m_tier->setItemData(
        0, QStringLiteral("免费 Key 并发红线实测 2：45 条/块 + 2 并发（已有提速定案）"),
        Qt::ToolTipRole);
    m_tier->setItemData(
        1, QStringLiteral("收费 Key 并发上限高：90 条/块 + 6 并发，逼近模型速率上限"),
        Qt::ToolTipRole);

    m_status = new QLabel(QStringLiteral("校对与翻译共用此配置"), this);
    m_status->setWordWrap(true);

    auto *btnRow = new QHBoxLayout;
    m_testBtn = new QPushButton(QStringLiteral("测试连接"), this);
    auto *saveBtn = new QPushButton(QStringLiteral("保存"), this);
    saveBtn->setDefault(true);
    auto *cancelBtn = new QPushButton(QStringLiteral("取消"), this);
    btnRow->addWidget(m_testBtn);
    btnRow->addStretch(1);
    btnRow->addWidget(saveBtn);
    btnRow->addWidget(cancelBtn);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 16, 16, 12);
    layout->addLayout(form);
    layout->addWidget(m_status);
    layout->addLayout(btnRow);

    // 载入当前配置（SQLite 本地库；下次打开自动回填用户上次保存的值）
    const ApiConfigStore::Config c = ApiConfigStore::load();
    m_base->setText(c.base);
    m_key->setText(c.key);
    m_model->setText(c.model);
    // 档位落 QSettings（llm/apiTier，默认 free）——与三字段分开，保存时一并写入
    const QSettings settings;
    m_tier->setCurrentIndex(
        m_tier->findData(settings.value(QStringLiteral("llm/apiTier"), QStringLiteral("free"))
                             .toString()) < 0
            ? 0
            : m_tier->findData(
                  settings.value(QStringLiteral("llm/apiTier"), QStringLiteral("free"))
                      .toString()));

    connect(m_testBtn, &QPushButton::clicked, this, &ApiDialog::testConnection);
    connect(saveBtn, &QPushButton::clicked, this, &ApiDialog::save);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
}

void ApiDialog::testConnection()
{
    const QString base = m_base->text().trimmed();
    const QString key = m_key->text().trimmed();
    const QString model = m_model->text().trimmed();
    if (base.isEmpty() || key.isEmpty() || model.isEmpty()) {
        m_status->setText(QStringLiteral("请先完整填写 API 地址 / API Key / 模型名（无默认值）"));
        return;
    }
    m_testBtn->setEnabled(false);
    m_status->setText(QStringLiteral("测试中…"));

    LlmUtils::ChatParams p;
    p.maxNewTokens = 8;
    p.temperature = 0.0;
    p.stream = false;
    p.timeoutMs = 15000;
    p.model = model;
    p.endpoint = completeEndpoint(base);
    p.apiKey = key;                            // 用对话框当前值（未保存也可测）
    p.serviceLabel = QStringLiteral("连接测试");

    QPointer<ApiDialog> guard(this); // 对话框先关/先析构时回调安全跳过
    LlmUtils::postChat(
        QStringLiteral("请只回复两个字母：OK"), p,
        [guard](const QString &r) {
            if (!guard)
                return;
            guard->m_testBtn->setEnabled(true);
            guard->m_status->setText(
                QStringLiteral("连接成功，模型已响应（返回 %1 字符）").arg(r.trimmed().size()));
        },
        [guard](const QString &err) {
            if (!guard)
                return;
            guard->m_testBtn->setEnabled(true);
            guard->m_status->setText(QStringLiteral("连接失败：") + err);
        });
}

void ApiDialog::save()
{
    const QString base = m_base->text().trimmed();
    const QString key = m_key->text().trimmed();
    const QString model = m_model->text().trimmed();
    if (base.isEmpty() || key.isEmpty() || model.isEmpty()) {
        // 三项必填、无隐藏默认：缺项不保存也不关闭，状态栏指明原因
        m_status->setText(QStringLiteral("三项均需填写（无默认值），保存未生效"));
        return;
    }
    // 落 SQLite（apiconfig.db）：下次打开对话框自动回填；管线经 compat getter
    // 现读同库，保存即生效、无需重启。档位落 QSettings（llm/apiTier），
    // 校对/翻译的并发与分块即时按新档位生效（管线每轮现读）
    ApiConfigStore::save(base, key, model);
    QSettings settings;
    settings.setValue(QStringLiteral("llm/apiTier"), m_tier->currentData().toString());
    accept();
}
