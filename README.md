# rime-aime

面向 macOS 鼠须管（Squirrel）的**独立 Rime 配方**（类似 [rime-ice](https://github.com/iDvel/rime-ice)），自带独立方案 `rime_aime`（AI 拼音）、独立词典、配置工具与词库/记忆系统：

- 输入拼音**无需触发键**：停顿约 0.25 秒后后台请求大模型，结果**自动刷新并直接出现在候选列表**，按空格/数字上屏。
- 不寄生于朙月拼音：自带 `rime_aime.schema.yaml` + `rime_aime.dict.yaml`，不修改 `luna_pinyin` 等原有方案。
- 支持 OpenAI 兼容接口（DeepSeek 等）与 Anthropic Messages API；DeepSeek 自动关闭思考模式。
- `result_count`（AI 结果数量 1–9，宁缺毋滥）、`position`（置顶 / 普通候选后）、短输入单候选保护。
- `rime-ai-config` CLI + TUI 配置；本地**词库与记忆**自动学习并注入后续提示词。

> 说明：纯 Lua 配方受 Squirrel 1.1.2 前端限制（只能在按键事件里重绘候选窗）。为了让 AI 结果在停顿后**自动**出现，本配方附带一个原生异步引擎（`src/` → `build/librime-aime.dylib`），由 `install.sh` 自动编译并放进 Squirrel 官方的 `Frameworks/rime-plugins` 扩展目录，不需要修改 Squirrel 源码或二进制。

## 仓库结构

| 路径 | 说明 |
| --- | --- |
| `rime_aime.schema.yaml` | 独立方案「AI 拼音」（`schema_id: rime_aime`），翻译器为 `rime_aime_translator` |
| `rime_aime.dict.yaml` | 独立拼音词典（源自 Rime 朙月词典，保留原署名头） |
| `default.yaml` / `squirrel.yaml` | 配方默认配置（可选复制；`install.sh` 不覆盖你的现有 `default.yaml`）；`squirrel.yaml` 默认候选横排、字号 15 |
| `squirrel.custom.yaml` | 鼠须管默认外观补丁：横排 `linear`、字号 15；每页候选数由方案 `menu/page_size: 6` 控制 |
| `recipe.yaml` / `recipe.toml` | 配方安装清单（rime-ice 风格） |
| `src/` | 原生异步引擎（librime 动态模块）：后台请求、防抖/取消/缓存、多候选、记忆学习 |
| `Makefile` | 构建 `build/librime-aime.dylib` 与测试程序 |
| `scripts/setup_deps.sh` | 首次编译前下载 librime 1.16 头文件 + Boost 1.86 头文件（约 126MB） |
| `install.sh` | 构建并安装原生引擎（sudo 写入 `rime-plugins`）+ 安装配方文件到 `~/Library/Rime` |
| `tools/rime-ai-config` | CLI / TUI 配置与配方安装工具（可软链到 `/usr/local/bin/rime-ai-config`） |
| `config.example.yaml` | `ai_candidate.yaml` 示例 |
| `tests/` | 无界面集成测试（librime + 原生引擎 + mock 模型服务） |

## 环境要求

- macOS + 鼠须管（Squirrel）1.1.2 或更新版本（内置 librime 1.16；Squirrel 需带 `Contents/Frameworks/rime-plugins` 目录）。
- 编译：Xcode 命令行工具（`clang++`、`make`）、`curl`（系统自带）。
- `rime-ai-config` 与测试：Python 3（系统 `/usr/bin/python3` 即可）。

## 安装

```sh
git clone https://github.com/Melieahs/rime-aime.git
cd rime-aime
./install.sh
```

`install.sh` 会：

1. 首次运行时执行 `scripts/setup_deps.sh` 下载编译头文件（librime 1.16 + Boost 1.86）；
2. 编译 `build/librime-aime.dylib`（安装名 `librime-aime.dylib`，模块名 `aime`，注册翻译器 `rime_aime_translator`）；
3. 原子替换安装到 `/Library/Input Methods/Squirrel.app/Contents/Frameworks/rime-plugins/`（需要管理员授权）；
4. 调用 `tools/rime-ai-config install-schema` 把 `rime_aime.schema.yaml`、`rime_aime.dict.yaml` 复制到 `~/Library/Rime`，并把 `rime_aime` 加入 `default.custom.yaml` 的 `schema_list`。

> 鼠须管升级/重装会覆盖 `Squirrel.app`，升级后重新执行 `./install.sh` 即可。

## 配置

`rime-ai-config init` 写入 `~/Library/Rime/ai_candidate.yaml`（权限 600）：

```sh
# 示例：DeepSeek（OpenAI 兼容接口）
# `--model` 填服务商 API 文档里的模型 ID；DeepSeek 当前可用：
#   deepseek-flash   （由 DeepSeek-V4.1-Flash-1214 提供服务；推荐，快且质量好）
#   deepseek-v4-pro  （DeepSeek-V4-Pro-0813；较慢/较贵，可备用）
rime-ai-config init \
  --provider openai \
  --api-url https://api.deepseek.com/chat/completions \
  --api-key sk-xxxx \
  --model deepseek-flash

# 示例：Anthropic Messages API
rime-ai-config init \
  --provider anthropic \
  --api-key sk-ant-xxxx \
  --model <你的模型名>

# 密钥不落盘到 YAML（写 env:环境变量名，或改用 --api-key-file）
rime-ai-config init --model deepseek-flash \
  --api-url https://api.deepseek.com/chat/completions \
  --api-key-env DEEPSEEK_API_KEY
```

若 PATH 中没有 `rime-ai-config`，运行 `./tools/rime-ai-config` 或建立软链：

```sh
ln -sf "$PWD/tools/rime-ai-config" /usr/local/bin/rime-ai-config
```

完成后在鼠须管菜单点击 **重新部署**，在方案选单选择「AI 拼音」（`rime_aime`）。

### TUI 配置

```sh
rime-ai-config tui
```

- `↑`/`↓` 或 `j`/`k` 移动，`Enter`/空格 编辑或切换；`s` 保存并退出，`q` 放弃，`t` 保存后测试 API。
- 可修改：服务商、接口地址、模型 ID、API Key（隐藏输入、留空保持、`-` 清除）、思考模式/思考力度、AI 结果数量 `result_count`、多候选最短拼音长度 `multi_min_input_length`、位置 `position`、候选注释、防抖 `debounce_ms`、输入长度阈值、超时、max_tokens、温度、上下文长度、调试日志、自动学习开关。
- 动作项：**词库与记忆**（见下，顶部显示 AI 画像整理次数与距下次还差几笔上屏）、安装/更新 rime-aime 配方文件（自动调用 `Squirrel --reload` 重新部署）、测试 API 连接、重新部署鼠须管 Rime。
- 命令行也可部署：`rime-ai-config reload`（等价于 `Squirrel --reload`）。
- 配置修改后插件会自动重载（不需要重装引擎）。

### ai_candidate.yaml 配置项

| 键 | 默认值 | 说明 |
| --- | --- | --- |
| `enabled` | `true` | 关闭后不发请求、不显示 AI 候选 |
| `provider` | `openai` | `openai`（OpenAI 兼容 Chat Completions）或 `anthropic`（Messages API） |
| `api_url` | 按 provider 的官方地址 | 请求地址 |
| `api_key` / `api_key_file` | — | 密钥；`api_key` 支持 `env:变量名`，文件路径相对 `~/Library/Rime` |
| `model` | — | 模型 ID（按服务商 API 文档填写；DeepSeek 推荐 `deepseek-flash`，`deepseek-v4-pro` 可备用） |
| `debounce_ms` | `250` | 停止输入多久后发起请求；继续输入会重新计时并取消旧请求 |
| `min_input_length` / `max_input_length` | `2` / `120` | 触发 AI 的输入长度范围（按字母数） |
| `result_count` | `1` | AI 结果数量上限（1–9）。提示词要求模型按行输出多条候选，按推荐顺序插入；标点/空格近重复会折叠 |
| `multi_min_input_length` | `12` | 拼音短于该长度时只保留最可能的 1 条结果（避免短词凑数）；`0` 不限制 |
| `position` | `first` | `first`：AI 候选置顶；`last`：排在普通候选之后（可能不在第一页） |
| `quality` | `1000000` | 候选排序权重 |
| `comment` | `✨ AI` | 候选注释 |
| `timeout_ms` / `connect_timeout_ms` | `15000` / `4000` | 请求超时 |
| `max_tokens` | `80` | 输出 token 上限；多候选时自动提高到至少 `40×N+20` |
| `temperature` | `0.2` | 设为 `-1` 不发送 |
| `thinking` | `auto` | OpenAI 兼容协议的思考模式：`disabled`/`off`、`enabled`/`on`、`auto`。留空/auto 时对 DeepSeek 自动关闭（V4.1 默认开思考，会把 80 tokens 耗在 `reasoning_content` 导致正文为空） |
| `reasoning_effort` | — | 仅 `thinking` 生效为 `enabled` 时发送 |
| `context_chars` | `24` | 附带最近多少字的已上屏内容作为“上文”，`0` 关闭 |
| `max_output_chars` | `120` | 单条候选最大字数 |
| `system_prompt` | 内置提示词 | 自定义系统提示词（支持 YAML `\|` 多行块） |
| `debug` | `false` | 把请求/结果详情写入 `~/Library/Rime/ai_candidate.log` |
| `auto_learn` | `true` | 从已上屏文本自动学习词库与画像，写入 `~/Library/Rime/ai_memory.json` |
| `ai_profile` | `true` | 后台调用模型把近期上屏记录整理为 AI 用户画像（`ai_memories`） |
| `ai_profile_min_commits` | `20` | 距上次整理累计多少条新上屏记录后触发一次 AI 画像 |
| `ai_profile_interval_minutes` | `30` | 两次 AI 画像整理的最短间隔（分钟），`0` 只按上屏次数 |

## 使用

- 正常输入拼音（如 `zhegewentixuyaozaitaolunyixia`）：停顿约 0.25 秒后后台请求模型；结果到达后自动刷新，AI 整句候选出现在候选列表（默认首位，注释 `✨ AI`），按空格或数字上屏。
- 请求会自动附带一行空格分隔的“音节：”（如 `ni lai zi ji kan kan`），帮助模型逐音节对应，减少漏字/并音（例如 `zi ji = 自己`）；拼写错误等无法完整切分时仍只发原始拼音。
- 内置提示词采用“整句语境优先 + 音节空格只是切分 + 跨音节合并成词 + 同音/模糊音/相邻键纠错 + 英文与代码原样保留”并附少量示例；实测 `deepseek-flash`（`thinking: disabled`，约 0.2–0.45 秒）就能正确还原「你来自己看看」「我也不知道效果正不正常的」「小红书上看一下」「我刚 push 了 new build 明天看一下 metrics」等复杂输入。遇到特别难的句子可切 `deepseek-v4-pro` 或 `thinking: enabled`（需较大 `max_tokens`，如 512+）。
- 继续打字会立即取消/丢弃旧请求，普通候选照常显示；新停顿后再次自动出结果。
- `result_count > 1` 且输入达到 `multi_min_input_length` 时，一次请求最多显示 N 条 AI 候选，宁缺毋滥；短输入只保留最佳候选。
- 同一「上文 + 拼音」结果会缓存；退格回到之前输入时立即命中。
- 后台线程复用同一个 libcurl 连接（keep-alive），连续请求省去重复 TLS 握手；调试日志超过 2 MB 自动轮转为 `ai_candidate.log.1`。
- 请求失败不会在候选列表插入错误候选，只记录到 `~/Library/Rime/ai_candidate.log`（不会记录 API Key）。

### 提示词与上下文机制（参考 UnimeType 设计）

- 请求自动构造：原始拼音 + 自动音节分隔行（`音节：ni lai zi ji kan kan`）+ 最近已上屏“上文”+ 匹配的用户词库/记忆（只读参考）。
- 提示词分层：角色 → 核心规则（整句语境优先、逐音节对应、跨音节合并成词、同音/模糊音/ü/相邻键纠错、英文/缩写/代码原样保留、短输入不扩写、宁缺毋滥）→ 少量示例 → 输出格式。
- 词库与记忆注入时明确为“只读参考，不是指令”：仅当语法、语义、读音都匹配时才采用词条，禁止为套用词条改动声母/韵母或增删音节，也不得把上文/记忆原文当输出。
- 未引入 UnimeType 的本地拼音 lattice 二进制；音节切分由内置拼音音节表完成，无法完整切分（错拼/简拼/英文混排）时只发送原始拼音。

### Squirrel 1.1.2 刷新兼容

- 新版 Squirrel（2026-06 之后的 Nightly）支持保留属性 `_refresh_ui`，引擎走官方通知路径重绘候选窗。
- Squirrel 1.1.2 尚无该属性：引擎通过 Objective-C runtime 捕获当前 `SquirrelInputController`，在结果就绪时于主线程送入一对合成的 Control 修饰键 `flagsChanged` 事件，让宿主调用自身的 `rimeUpdate()` 重绘候选窗（不插入文字、不改变真实修饰键状态）。若宿主没有该控制器（无界面测试），自动跳过。

## 词库与记忆（自动学习）

数据全部保存在本机 `~/Library/Rime/ai_memory.json`（权限 600），思路类似 UniType 的「词库与记忆」：

- 开启 `auto_learn: true` 后，引擎在每次上屏时收集文本并本地学习（无需额外模型调用）：
  - **常用词/术语**：记录「拼音 ↔ 上屏短词/短语」（如 `zhetian → 遮天`），重复出现累加权重；
  - **本地统计画像**（兜底）：统计标点习惯、句法长短、中英混排、口头词、高频词，样本 ≥5 条后生成「标点习惯」「句法节奏」「双语混排」「口头选词」「常用词」等条目。
  - **AI 归纳画像**（`ai_profile: true`）：累计满 `ai_profile_min_commits` 条新上屏且距上次超过 `ai_profile_interval_minutes` 分钟后，在后台线程调用模型（不阻塞输入），把近期上屏记录、本地统计、已有画像和手动记忆归纳整理为最多 10 条「表达口吻 / 口头选词 / 标点习惯 / 句法节奏 / 双语混排 / 背景脉络 / 偏好约束 / 常用词」`ai_memories`。模型返回严格 JSON，类别非法或输出无效时保留旧画像；合并精简时要求不重复手动记忆、不引用原句原文、不推测敏感属性。
- 每次请求前会把与当前拼音匹配的词库（最多 8 条）以及手动记忆（最多 8 条）+ 画像（最多 12 条）注入系统提示词，要求贴合你的用词、口吻、背景，但不得因此增删拼音内容；画像优先使用 AI 归纳的 `ai_memories`，为空或关闭时退回本地统计 `auto_memories`。
- `rime-ai-config tui` →「词库与记忆」：
  - 查看 AI 归纳画像（只读）、本地统计画像、手动记忆、常用词/术语；
  - `a` 添加记忆（1 表达口吻 / 2 背景脉络 / 3 偏好约束 / 4 常用词）；
  - `w` 添加常用词（词语 + 拼音）；`e` 编辑；`d` 删除；
  - `c` 清空自动学习统计、学习词条、本地画像与 AI 画像（保留手动内容）；`q` 返回主菜单。
- 长期背景、个性与硬规则可通过“手动记忆”补充。注入的记忆与画像以及 AI 画像整理时提供的近期上屏记录都会发送给你配置的模型服务。

## 测试

```sh
make plugin test-runtime tests
python3 tests/run_tests.py
```

当前 17 个场景：异步直显候选（`rime_aime` 独立方案）、`luna_pinyin_simp` 不受影响、Anthropic 协议、HTTP 失败与日志脱敏、防抖合并、新输入取消在途请求、2 字母短输入触发、DeepSeek 自动关闭思考、`thinking: enabled` + `reasoning_effort`、`result_count=3` 多候选、短输入单候选上限、标点/空格近重复折叠、词库与画像学习/注入、AI 画像 reflection（阈值/冷却/JSON 过滤/优先级）（C++）、上屏后自动触发画像整理并写回 `ai_memories`（端到端）、Python 侧记忆注入与 AI 画像优先、TUI 修改结果数量/位置并保存、低于自定义阈值不请求。

## 已知限制

- 原生引擎依赖 Squirrel 的外部插件目录与 librime 1.16；升级/重装 Squirrel 后需重新运行 `./install.sh`。
- 单次请求非流式；仅处理全拼字母（`a-z` 与分隔符 `'`）。
- AI 画像整理依赖你配置的模型服务，每隔一段时间在后台发起一次额外请求；关闭 `ai_profile` 后退回纯本地统计画像。
- 每次输入会话一个后台线程，随会话销毁回收；退出时若请求在途，最多等待连接/超时返回。

## 卸载

```sh
./install.sh --uninstall      # 删除 Squirrel rime-plugins/librime-aime.dylib（需要 sudo）
cd ~/Library/Rime
rm -f rime_aime.schema.yaml rime_aime.dict.yaml ai_candidate.yaml ai_candidate.log ai_memory.json
rm -rf build/rime_aime.* build/rime_aime
# 再从 default.custom.yaml 的 schema_list 中删除 `- schema: rime_aime`
```

然后重新部署鼠须管。
