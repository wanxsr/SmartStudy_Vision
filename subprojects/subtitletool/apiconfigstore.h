// ===== 在线 API 配置存储（SQLite，子项目自有）=====
//        用户在「API 设置…」填写的 地址/Key/模型名 落入本地 SQLite
//        （%APPDATA%/ZhiYing/ZhiYingSub/apiconfig.db，单行表），下次启动对话框
//        从这里读回填入；管线（compat 的 AppSettings llm getter）也以它为唯一数据源。
//        与知映主程序的 history.db / QSettings 完全无关（"与知映区分"既定语义）。
//        无隐藏默认值：三项均需用户显式保存；库打不开时按"无配置"降级（记日志）。
#ifndef APICONFIGSTORE_H
#define APICONFIGSTORE_H

#include <QString>

namespace ApiConfigStore {

struct Config
{
    QString base;  // llm/apiBase（API 地址，必填）
    QString key;   // llm/apiKey（API Key，必填）
    QString model; // llm/apiModel（模型名，必填）
    bool isEmpty() const { return base.isEmpty() && key.isEmpty() && model.isEmpty(); }
};

// 打开（必要时建库建表）并读取单行配置；无行/库不可用返回空字段
Config load();

// 保存（UPSERT 单行 + updated_at）。库打不开时记警告且不保存（调用方对话框保持打开）
void save(const QString &base, const QString &key, const QString &model);

// 三项均非空（管线校对/翻译的前置门）
bool isComplete();

} // namespace ApiConfigStore

#endif // APICONFIGSTORE_H
