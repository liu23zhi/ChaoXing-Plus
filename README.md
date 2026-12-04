# 超星学习助手

[![持续集成](https://github.com/liu23zhi/ChaoXing-Plus/actions/workflows/ci-linux.yml/badge.svg)](https://github.com/liu23zhi/ChaoXing-Plus/actions/workflows/ci-linux.yml)

内部项目，不接受外部贡献。

## 扩展诊断日志

扩展自动向已配置的 TiKuHelper 服务回传结构化诊断日志，管理员可在 WebUI 查看或关闭。弹窗仅显示服务地址与管理状态，没有个人开关。未配置服务地址、密钥或尚无扩展设备身份时不会上传；正式服务使用 HTTPS，本机调试可用回环 HTTP。

日志沿用现有扩展设备 ID；每次浏览器启动或扩展重新加载会开始新的日志文件，打开页面或后台 worker 被唤醒不会换文件。事件仅包含版本、类型、时间、耗时、次数；不记录网页地址、题目、答案或控制台原文。网络暂时离线时只有限重试，不阻塞正常使用。

纯扩展仅沿用设备标识；使用自有 EXE 打开的独立浏览器复用同一宿主设备标识，并区分宿主为该浏览器分配的会话标识。原生 C 首页只回传自身完成授权、准备交付时与题库成功同步的一条固定事件；Node 宿主只回传自身已授权会话的启动和配置事件。这不是第三方考试已经开始的证明。普通访问密钥不能作为考试启动或日志凭据。日志接口本身不登记设备、不创建或续期脚本会话，也不采集外部考试客户端内部事件。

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

`windows/node-source/build-windows-node.sh` 为已弃用的历史入口，不在此维护。
