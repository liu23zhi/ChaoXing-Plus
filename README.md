# 超星学习助手

[![持续集成](https://github.com/liu23zhi/ChaoXing-Plus/actions/workflows/ci-linux.yml/badge.svg)](https://github.com/liu23zhi/ChaoXing-Plus/actions/workflows/ci-linux.yml)

内部项目，不接受外部贡献。

## 客户端授权和诊断日志

扩展和原生多浏览器需要确认当前用户协议。撤回后可在本地查看设置并重新签收，搜题、查询服务器状态和日志回传会停止。诊断回传需要 HTTPS、有效的设备和凭据、当前协议同意以及管理员开启回传。本机回环 HTTP 的协议调试例外不适用于诊断上传。

普通扩展的「启用扩展」只控制学习工具，关闭后仍可查看用户协议。签收含扩展开关告知的内置 `v1.0` 后诊断自动开启，工具栏显示回传状态。撤回同意会清空本地待传队列，停止自动连接题库服务。需要恢复时可在「查看用户协议」中主动重新获取并签署。

扩展单独上报已登记设备的开关状态。管理员可查看当前绑定设备的最新状态和上报时间。开启时段按北京时间和设备 ID 去重，支持近 30 天和全部历史。解绑时删除开关画像中的绑定和安装关联、最近状态与精确接收时间。历史统计只长期保留分小时生成的去重标识与开启过的小时段，最近开启日期在 30 个自然日后清除。重新绑定时等待新上报。

日志沿用现有扩展设备 ID。每次浏览器启动或扩展重新加载会开始新的日志文件，打开页面或后台 worker 被唤醒不会换文件。事件仅包含版本、类型、时间、耗时、次数，不记录网页地址、题目、答案或控制台原文。网络暂时离线时只有限重试，不阻塞正常使用。

多浏览器使用宿主设备标识和各浏览器的会话标识，由宿主回传日志。考试模式只能使用已签收脚本兑换的短期令牌。可见考试页额外提供可选诊断，使用者单独同意后可以手动发送一条第一方就绪事件。静默启动不会发送这条事件。

项目文档和开发清单见 [TikuDoc](https://github.com/liu23zhi/TikuDoc)，本地入口 `../TikuDoc/ChaoXing-Plus/TASKLIST.md`。

## 联合 CI 与人工验收

每个发往 `main` 的 PR 以及合并后的 `main` 都运行[同一个工作流](https://github.com/liu23zhi/ChaoXing-Plus/actions/workflows/ci-linux.yml)。不按浏览器/客户端路径跳过检查。最终的 **三模式联合门禁** 只有在以下检查全部成功时才通过；失败、取消或跳过都不能当作通过。

- **Ubuntu：** 第一方源码、类型检查、扩展构建和分组覆盖率，以及连接固定版本 TiKuHelper 的三模式发送器契约。契约测试使用临时 SQLite 和回环服务，覆盖普通扩展、同设备多浏览器与考试租约。
- **托管 Windows：** 打包扩展和标签页暂停、Chrome／Edge 临时会话、自有 x86 窗口／授权／回环 WinHTTP 夹具、离线设备配置跨版本兼容，以及合成发布包布局与 SHA-256。上传覆盖率和回归 TAP，不上传可执行安装包。

**仍需要 Windows 真机测试。** 托管夹具不能代替原生正式发行构建、真实网络与签名配对等现场验收。[查看待验收清单](https://github.com/liu23zhi/TikuDoc/blob/main/ChaoXing-Plus/docs/2026-12-02-windows-physical-acceptance.md)。

**真实第三方客户端只做人工验收。** Actions 不下载或运行第三方客户端、访问真实账号或读取用户数据。人工结果单独记录对应提交、授权环境、验收人、日期及结论；未验收就标记「未执行」。CI 通过不等于这部分已通过。

## 构建

安装当前系统的 Node.js（22.12 或更新）与 npm，在仓库根目录运行：

| 环境 | 浏览器扩展构建命令 |
| --- | --- |
| Windows · 命令提示符 | `build-browser.cmd` |
| Windows · PowerShell | `.\build-browser.ps1` |
| Linux / WSL | `./build-browser.sh` |

三个入口都会安装依赖、检查 TypeScript 并构建到 `dist/`。Windows 不需要 WSL，Linux/WSL 不调用 Windows 工具；不要跨系统共用 `node_modules`。在 Chrome 或 Edge 中选择“加载已解压的扩展程序”后，打开 `dist/` 即可。这里不构建原生 EXE；原生宿主入口见 [Windows 构建说明](windows/native-source/README.md)。

Windows 发布只提供原生 EXE。Node.js 用于构建和测试。
