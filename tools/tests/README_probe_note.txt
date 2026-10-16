fxworker_probe.cpp / summary_live_probe.cpp（2026-10-16 一次性探针，未接 .sh 构建脚本）：
- fxworker_probe：VideoFxWorker 24fps 跟帧实测（1080p 全开 ~20% 丢帧自降档；720p 0.8%）
- summary_live_probe：SummaryGenerator 真实 GLM 端到端（并发闸排队/分块/单次三段）
构建方式参照 tools/fixes_probe.sh 的全量 obj 链接（两者均 QCoreApplication 即可）。
注意 summary_live_probe 会消耗真实 API 配额（~9 次请求）。
