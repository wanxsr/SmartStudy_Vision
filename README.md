# 知映 Knowledge Mapping

Qt 6 / C++17 桌面视频学习播放器。围绕一条「AI 学习流水线」构建：本地离线语音识别实时生成字幕 → LLM 校对纠错 → 云端内容总结 / AI 断点 / 关键帧视觉理解，外加音频降噪、断点管理、文献阅读批注与统一的任务队列。

> 仓库沿用早期项目名 SmartStudy_Vision，应用已更名「知映」。

## 核心特性

- **实时字幕（本地离线）**：集成 SenseVoice 识别模型（sherpa-onnx / ONNX Runtime，约 17 倍实时），以播放位置为锚点的滚动窗口识别——正在看的片段先出字，识别进度跑在播放前面持续回填；跳转自动重锚，部分进度周期落盘、重开视频从断点续接，不整段重跑。
- **字幕 AI 校对**：整片识别完成后分块交 LLM 纠错；输出按行号一一对应解析，配多重护栏——行数不匹配整批丢弃、编辑距离护栏拦截大改写、数字格式护栏拦截「一↔1 / 上下标」——只修错别字，不改写句子。
- **云端 AI 能力**：内容总结（长字幕 map-reduce 分块 + 并发请求）、AI 自动断点（从字幕标注章节/题目）、关键帧抽取结合视觉模型理解画面、字幕翻译、AI 助手问答。
- **音频处理**：FFmpeg 降噪副本（afftdn 标准 / arnndn AI 档），全片缓存 + 原子写入防半成品，生成完成后无缝换源、不丢播放进度。
- **导出引擎**：画质增强 / 烧录字幕（样式与播放一致）/ 音频降噪 / 时间段裁剪，流复制失败自动回退重编码。
- **学习辅助**：课程列表、断点管理（手动 / 关键词 / 段落 / AI）、字幕编辑器（关键词高亮）、PDF 文献阅读与批注、知识库 / 思维导图 / 测验卡片。
- **工程化**：SQLite 持久化（续播进度 / 字幕成稿 / 断点 / 批注，含库结构迁移）；全部耗时任务统一进任务队列（排队 / 执行 / 单任务取消 / 拖拽调序）；windeployqt 绿色免安装打包。

## 构建

Windows 平台，Qt 6（Widgets / Multimedia / Sql / Network / Concurrent / Pdf）+ MinGW + CMake + Ninja。

```bash
cmake -B build -G Ninja -DCMAKE_PREFIX_PATH=<Qt 安装目录>
cmake --build build
```

或用 Qt Creator 打开 `CMakeLists.txt` 选择 Kit 直接构建。

## 运行时依赖（体积原因不入库，需自行放置）

| 依赖 | 用途 | 期望位置 |
|---|---|---|
| ffmpeg（shared 版） | 转码 / 降噪 / 导出 / 音频切片 | exe 同目录 / `ffmpeg/bin/` / PATH |
| SenseVoice int8 onnx + tokens.txt | 本地语音识别 | `tools/sherpa/` |
| rnnoise 模型（可选） | AI 降噪档 | `tools/rnnoise/` |
| 可商用字体（可选） | 导出烧录字幕 | `tools/fonts/` |

云端功能（总结 / 校对 / AI 断点 / 视觉理解）走 OpenAI 兼容 API（默认智谱 GLM 免费档），在设置页填 Key 即可；不填只影响云端功能，本地识别字幕不受影响。

## 目录

```
src/
  app/       主窗口、设置、日志、SQLite 历史库
  player/    播放器、全屏舞台、字幕叠加
  subtitle/  实时字幕控制器、ASR 引擎封装、AI 校对、编辑器、成稿缓存
  fx/        音频降噪
  task/      任务队列
  export/    导出
  clip/      断点管理
  course/    课程列表
  llm/       云端 LLM 组件（总结 / 断点 / 关键帧 / OCR / 助手 / 知识抽取…）
  pdf/       PDF 文献阅读与批注
  kb/        知识库、思维导图、卡片
  agent/     AI 助手
  summary/   内容总结面板
tools/       离屏探针与自测脚本
```

## 说明

个人学习与比赛作品，持续迭代中。
