# bgreview

Claude Code 插件，用 C 编写，移植自 [Hermes Agent](https://github.com/NousResearch/hermes-agent) 的 background review（`agent/background_review.py`，MIT）。对话进行一段时间后，它在后台另起一个只读的 Claude 回看这段对话，把值得留下的内容整理成 memory 或 skill，也会定期或按你的命令把零散的 skill 合并成更宽的一个。主对话不等待，也不会被写入任何内容。

## 流程

1. `UserPromptSubmit` hook 累计用户轮数；`Stop` hook 增量读取 transcript，累计带工具调用的模型响应数。
2. 用户轮数满 10 触发 memory 复盘，工具步数满 10 触发 skill 复盘，同时到期则合并成一次。Claude 自己写过 memory 或 skill 时，对应计数清零。
3. `Stop` hook 启动一个脱离的 worker 后立即返回。worker 运行 `claude -p --resume <会话> --fork-session`，沿用原会话的提示缓存。
4. 复盘进程只能用 Read / Grep / Glob，其他工具一律被 `guard` hook 拒绝。它输出一份 JSON 改动清单，由 C 程序校验后写入。
5. 下一次发消息时显示结果。

复盘时会告诉模型会话的起止日期和今天的日期，并要求它先核对“未提交”“未验证”这类会变的状态；核对不了就不写，或注明是哪天看到的。所以隔了很久再复盘旧会话，也不应把旧状态当成现状。

## 安装

从 [Releases](https://github.com/caiuschou/background_review/releases) 下载对应平台的包并解压，或者自己编译：Windows 运行 `build.cmd`（需要 Visual Studio C++ 生成工具），Linux / macOS 运行 `make`。然后（路径换成实际位置）：

    claude plugin marketplace add /path/to/bgreview
    claude plugin install bgreview@bgreview-local

只想试一个会话：`claude --plugin-dir /path/to/bgreview/plugin`

## 合并 skill

skill 应该覆盖一类任务，而不是一次任务。复盘时会优先修改已有的 skill；已经零散的，定期自动合并，也可以随时用 `/bgreview:tidy` 合并（做法参考 Hermes 的 `agent/curator.py`）：

1. 后台另起一个全新的只读 Claude，读可合并的 skill，给出合并方案。不 fork 当前会话。
2. C 程序检查方案，合格的按 `skill_mode` 处理：`auto` 直接写入，`ask` 排队等 `/bgreview:apply <id>`。
3. 每组合并整体写入，任何一步失败就全部还原。旧 skill 移入归档，可用 `/bgreview:rollback <id>` 恢复。

### 自动合并

`Stop` hook 会检查，同时满足以下条件就在后台跑一次，写入方式同样由 `skill_mode` 决定：

- 距上次合并满 `tidy_days` 天（默认 7，手动合并也算一次）。
- 上次之后新增了至少 3 个可合并的 skill（`BGREVIEW_TIDY_MIN_NEW`）。合并产生的、回滚恢复的不算新增。
- 没有还在等批准的合并方案。

第一次运行只记下现有的 skill，不合并。到期后跑的那次会看全部可合并的 skill，不只是新增的；不想让某个 skill 参与就 pin 住它。失败的隔一天再试。有合并或失败时，结果显示在下一个发消息或打开的会话里；没有可合并的只记日志。`tidy_days` 设为 0 就只在 `/bgreview:tidy` 时合并。

### 限制

只有 bgreview 创建的 skill 能合并，其他的先用 `/bgreview:adopt` 纳入。0.2.0 之前创建的没有来源记录，也要 adopt。以下情况不参与合并：已 pin；含自动执行的命令、`hooks`、`allowed-tools` 或 `disable-model-invocation`；目录里有链接。

以下方案会被拒绝：旧 skill 有文件没交代去向；`SKILL.md` 或移动过来的文档指向不存在的文件；`SKILL.md` 超过 24000 字符；方案给出后相关 skill 又被改过。

程序查不出提炼时漏掉的规则，`ask` 模式下批准前请看 `/bgreview:pending`，`auto` 模式下可以事后回滚。合并后旧名称失效，仍提到旧名称的 `CLAUDE.md`、命令、agent、skill 和定时任务会列出来，但不会自动修改。

## 命令

| 命令 | 作用 |
|---|---|
| `/bgreview:refine [重点]` | 本轮结束后立刻复盘 |
| `/bgreview:pending` | 查看待批准的改动 |
| `/bgreview:apply <id\|all>` | 批准 |
| `/bgreview:reject <id\|all>` | 丢弃 |
| `/bgreview:status` | 设置、自动合并进度、最近几次复盘及费用 |
| `/bgreview:skills` | 列出 skill、是否可合并、最近的改动 |
| `/bgreview:tidy [重点]` | 找可以合并的 skill |
| `/bgreview:adopt <名称>` | 允许合并一个不是 bgreview 创建的 skill |
| `/bgreview:pin <名称>` / `unpin` | 禁止 / 恢复合并 |
| `/bgreview:rollback <id>` | 撤销一次 skill 改动；之后又改过的文件不会被覆盖 |

除 `refine` 外都由 hook 直接应答，不消耗模型调用（`tidy` 的后台进程除外）。终端里也可运行 `bgreview.exe status`、`pending`、`show`、`skills`，但不能批准。

## 设置

用 `claude plugin configure bgreview` 查看。也可用环境变量 `BGREVIEW_<大写键名>` 覆盖。

| 键 | 默认 | 说明 |
|---|---|---|
| `enabled` | true | 关闭后只响应 `refine` |
| `memory_interval` / `skill_interval` | 10 / 10 | 触发间隔 |
| `memory_mode` | auto | auto 直接写，ask 等批准，off 关闭 |
| `skill_mode` | ask | 同上 |
| `tidy_days` | 7 | 自动合并 skill 的最短间隔天数，0 = 不自动合并 |
| `model` | 空 | 空 = 原模型 fork；填其他模型则发送压缩后的对话 |
| `max_budget_usd` | 1 | 单次运行的费用上限。Claude 在每次请求之后才检查，所以第一次请求就可能超出。fork 没命中缓存而超支时，会改用压缩后的对话重做一次（再用一次这个上限），该会话之后的复盘也都用压缩对话 |
| `preempt` | false | 发新消息时取消正在进行的复盘 |

只能用环境变量设置：`BGREVIEW_TIMEOUT`（300 秒）、`BGREVIEW_MAX_TURNS`（16）、`BGREVIEW_TIDY_TIMEOUT`（900 秒）、`BGREVIEW_TIDY_MAX_TURNS`（60）、`BGREVIEW_TIDY_MIN_NEW`（3）、`BGREVIEW_HEADLESS`（默认在 `claude -p` 会话里不运行）、`BGREVIEW_CLAUDE_BIN`、`BGREVIEW_MEMORY_DIR`、`BGREVIEW_SKILLS_DIR`。

## 写入限制

- memory 只能是 memory 目录下的 `<名称>.md`；skill 只能是 `~/.claude/skills/<名称>/` 下的 `SKILL.md` 和 `references`、`templates`、`scripts`。项目内和插件自带的 skill 不会被改。
- 复盘不能覆盖已有文件，不能删除；替换要求原文恰好出现一次。只有合并能整文件重写和移除旧 skill。
- 修改前先留底：memory 在数据目录的 `backups/`，skill 在 `archive/<id>/`，skill 的每次改动记在 `ledger.jsonl`。这些不会自动清理。
- 文件被别的程序短暂占用时会重试约 2 秒；仍写不进去的改动转为等待批准，不会丢。
- 拒绝会自动执行的 skill 内容：`` !`命令` ``、`hooks`、`allowed-tools`。
- 拒绝经由链接写到目录之外，也不写 `skills/synced`。

## 与 Hermes 的差异

| | Hermes | bgreview |
|---|---|---|
| 执行 | 进程内线程 | 独立进程，关掉会话也会跑完 |
| 写入 | 复盘 agent 自己调用写工具 | agent 只读，C 程序写入 |
| skill 改动 | 默认直接生效 | 默认等用户批准 |
| 合并 skill | curator 定期运行，合并默认关闭 | 默认每 7 天、且有 3 个新 skill 时运行，也可手动；是否直接写入看 `skill_mode` |
| 闲置 skill | 30 天后归档 | 不处理 |
| 新消息到来 | 取消复盘 | 默认继续，可开 `preempt` |
| 本地模型空闲排队、附件、语音 | 有 | 无 |

## 测试

`node tests/run.js`，或分片并行：`node tests/run.js 1/4` 到 `4/4`。用假的 `claude` 驱动真实的可执行文件。
