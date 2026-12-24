# background_review

Claude Code 插件 `bgreview`：对话进行一段时间后，在后台回看并整理出 memory 和 skill。功能、命令和设置见 [plugin/README.md](plugin/README.md)。

## 安装

在 [Releases](https://github.com/caiuschou/background_review/releases) 下载对应平台的包，解压到一个固定位置：

| 平台 | 文件 |
|---|---|
| Windows x64 | `bgreview-windows-x64.zip` |
| Linux x64 / arm64（glibc 2.35 及以上） | `bgreview-linux-x64.tar.gz` / `bgreview-linux-arm64.tar.gz` |
| macOS（Apple 芯片和 Intel） | `bgreview-macos-universal.tar.gz` |

```sh
claude plugin marketplace add /path/to/bgreview
claude plugin install bgreview@bgreview-local
```

macOS 版没有签名，从浏览器下载后先运行 `xattr -dr com.apple.quarantine /path/to/bgreview`。各平台的可执行文件都叫 `bgreview.exe`，这样 hook 配置只需一份。

## 从源码构建

Windows 运行 `build.cmd`（需要 Visual Studio C++ 生成工具），Linux 和 macOS 运行 `make`。测试需要 Node.js：`node tests/run.js`。

## 发布

改 `plugin/.claude-plugin/plugin.json` 里的 `version`，提交后推送同名标签（如 `v0.3.0`）。Actions 在所有平台测试通过后创建 Release。

## 许可证

MIT，见 [LICENSE](LICENSE)。
