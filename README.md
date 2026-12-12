# Responder（桌面管理版）

在 Windows 上双击 Server.exe，使用左侧导航管理服务、题库、比赛和设置。题库管理支持按题型筛选，通过题号、题干、答案、选项或线索即时搜索，以及直接新增和编辑题目。首次使用可从本机导入题库。

## 从源码编译

环境：Visual Studio 2026 / Build Tools（平台工具集 **v145**）、Windows SDK 10.0、C++20。

```powershell
# 在 Developer Command Prompt for VS / VsDevCmd.bat (-arch=amd64) 环境中，从仓库根目录执行：
msbuild "Responder by STA.slnx" /p:Configuration=Release /p:Platform=x64 /p:PreBuildEventUseInBuild=false /m
```

- `Server\build_updater.exe` 是**编译期预构建工具**（由 `Server\build_updater.cpp` 编译，已在 [CMakeLists.txt](CMakeLists.txt) 中纳管并以 `/W4 /WX` 测试，支持 `--dir <目录>`；无 `/p:PreBuildEventUseInBuild=false` 时会把 `Server\build.h` 版本号 +1）；日常手工/CI 构建请附带 `/p:PreBuildEventUseInBuild=false` 以保持版本号稳定。
- 程序为 Windows 桌面子系统：支持命令行参数 `--port <N>`（或 `-p <N>`）指定监听端口（默认 `8087`）及 `--console` 控制台模式；图形模式下不创建控制台窗口，`--console` 模式优先附着父控制台（无父控制台时新建控制台窗口）并在终端输出首次登录 PIN（明文 PIN 不会写入 `server.log`）。
- 桌面端与认证管理：桌面端支持「重置 PIN」与「从备份恢复」题库（`data/problems_backup/` 与最多 10 份 `data/problems_backups/` 快照）；Web 端支持 `POST /logout` 与 `POST /logout_all` 强制注销全部会话。
- **局域网传输说明**：服务端面向局域网现场直连提供 HTTP 服务，会话 Cookie 为 `HttpOnly; SameSite=Lax`（未设置 `Secure` 以兼容纯 HTTP 浏览器）；若在跨网段或不可信网络环境部署，请前置 IIS/Nginx/Caddy 等反向代理终结 TLS。
- 产物默认动态链接 VC++ 运行库：**目标机若没装过 Visual Studio，需先安装
  Microsoft Visual C++ Redistributable (x64)**，否则会提示缺少
  `MSVCP140.dll` / `VCRUNTIME140.dll`。

## AI 重复考点审查（可选功能）

软件支持对题库执行「本地确定性预筛（文本归一化 / SimHash / 3-gram）+ AI 语义考点判重」，**默认关闭**。未启用时桌面端与网页端均不渲染 AI 审查入口，相关 HTTP 接口统一返回 `403 ai_review_disabled`。

### 启用步骤

1. 发布包与仓库中均附带样例文件 `data/ai.example.json`（默认 `"enabled": false`）。
2. 将 `data/ai.example.json` 复制为同目录下的 `data/ai.json`，填入您自行选用的 OpenAI 兼容 API 接口地址、模型名与密钥：
   - 可填写任意自定义 `provider` 名称（例如 `"openai"`、`"deepseek"`、`"siliconflow"`、`"ollama"` 等）；除 `"local"` / `"local-only"` / `"none"` 仅执行本地预筛外，其余值均走标准 OpenAI 兼容 Chat Completions 接口。
   - **强烈建议通过环境变量 `RESPONDER_AI_KEY` 提供密钥**，避免将明文密钥长期保存在配置文件或日志中。
3. 重启服务或刷新题库管理页，即可使用桌面端「AI 审查」按钮或网页端 `/main/problems` 中的审查面板。

### 关键配置字段

| 字段 | 默认值 | 说明 |
|---|---|---|
| `enabled` | `false` | 功能总开关 |
| `provider` | `"openai-compatible"` | AI 提供商标识，由用户自行填写；`"local"`/`"local-only"`/`"none"` 不访问外部接口 |
| `endpoint` | `""` | 接口 URL（自动补全 `/chat/completions`，支持自定义完整地址） |
| `model` | `"gpt-4o-mini"` | 模型名称 |
| `api_key` | `""` | API 密钥；若设置了环境变量 `RESPONDER_AI_KEY`，优先使用环境变量 |
| `send_content` | `false` | `false`（脱敏模式）：向 AI 发送题干与答案，不发送选项、线索与难度；`true`（完整模式）：额外发送选项/线索与难度 |
| `allow_insecure_http` | `false` | 安全护栏：默认拒绝非本机回环（non-loopback）的明文 `http://` 接口，仅在内网明确可信时显式设为 `true` |
| `batch_size` / `concurrency` / `timeout_ms` | `12` / `2` / `45000` | 语义标注批大小、并发数与单次请求超时（毫秒） |

> 安全边界：AI HTTP 客户端严格禁用 30x 跨主机重定向（绝不转发 `Authorization` 头或重放请求体）；审查过程仅在开头快照与结尾回写 `tags` 时短暂加锁，不阻塞比赛抽题；任何题目删除均须人工勾选确认并提前自动备份至 `data/problems_backup/`、记录 `[AUDIT]` 全文日志，且在存在进行中/已抽题比赛时一律拦截。

## 自动化测试

环境：CMake 3.20+、Node.js（默认通过 `RESPONDER_REQUIRE_NODE_TESTS=ON` 强制要求）。

```powershell
cmake -B build_cmake -S .
cmake --build build_cmake --config Release
ctest --test-dir build_cmake --output-on-failure -C Release
```

- `cpp_regression_tests`（40 组）：覆盖安全认证/会话(12h TTL+24h 上限)/CSRF/去全局死锁限流/全方法 Pre-Routing 门禁与 503 过载保护、网络端口绑定恢复、严格题库解析与多代恢复、并发比赛列表与持久化、真暂停与抽题幂等、`session` 回滚、AI 审查 P0/P1 流程（含重定向拦截、并发互斥、异步取消、缓存失效、可容错 `tags` 与确定性删除审计）以及 JSON API 契约与日志轮转。
- `js_display_flow_tests`（18 组）：校验 `assets/templates/competition_display.html` 与大屏 6+1 JS 模块流程（401/403 恢复、轮答/抢答、确认计分、单飞锁/超时取消、键盘过滤、deadline 倒计时与恢复校准不叠加扣秒）及表单动态增删队伍。
- `build_updater_tests`：在 `/W4 /WX` 下编译 `Server/build_updater.cpp` 并测试有效版本号自增及损坏输入原子不覆写。

> 面向开发者的架构说明、重构变更、接口契约与最新验证记录见
> [`HANDOFF.md`](HANDOFF.md)（Build 526 早期历史基线归档见 [`开发者交接文档.md`](开发者交接文档.md)）。

## 打包部署

完成 Release x64 编译并把 `x64\Release\Server.exe` 复制到根目录后，运行 `./publish.ps1`。脚本检查 `assets/` 静态资源引用完整性与 12 MB 体积上限，并将 `Server.exe`、`assets/` 与 `data/ai.example.json` 一并打包为 `Responder-x64.zip`。解压后保留目录相对位置即可启动，支持 `./tests/smoke_test.ps1 -ExePath .\Server.exe -Port 18087` 指定自定义端口验收（含禁用/启用 AI 路由验收）。

## 源码结构（关键文件）

| 文件 | 职责 |
|---|---|
| `Server/main.cpp` | 入口：切换工作目录、解析 `--console`/`--port`(`-p`)、初始化日志并按模式启动 |
| `Server/gui_main.cpp` / `gui_theme.cpp` / `gui_controls.cpp` / `question_dialog.cpp` / `review_dialog.cpp` | Win32 桌面控制台（含「重置 PIN」「从备份恢复」与「AI 审查」弹窗）、主题、自绘控件与增改删弹窗 |
| `Server/ai_client.h/.cpp` | WinHTTP 异步可取消 OpenAI 兼容客户端（禁用 30x 重定向、`RESPONDER_AI_KEY`、密钥脱敏、非回环 HTTP 门禁） |
| `Server/problem_review.h/.cpp` | P0 确定性预筛（文本归一化 / SimHash / 3-gram）与 P1 AI 语义标注、双层缓存、簇内二次判重及进程级审查互斥 |
| `Server/logging.h/.cpp` | 全局日志：接管 `std::cout`/`std::cerr`，写入带时间戳与 CR/LF 过滤的 `server.log`（10 MB × 3 轮转）与循环缓冲；`write_console_only` 仅写终端不落盘 |
| `Server/server_core.h` / `Server/Server.cpp` | HTTP 服务核心：路由注册、动态 `--port` 绑定、`SO_EXCLUSIVEADDRUSE` 与启动恢复清理 |
| `Server/template_engine.h/.cpp` | 外置 HTML 模板引擎（路径归一化与多级向上探测、单遍 `{{KEY}}` 替换） |
| `Server/problem_bank_service.h/.cpp` | 纯内存题库操作（`bank_ops`）与统一题库服务（`ProblemBankService`，含暂存预校验发布、多代恢复、原子 `tags` 回写与审计删题） |
| `Server/competition_scoring.h/.cpp` | 比赛成绩流解析与排名计算（`-1` 淘汰哨兵） |
| `Server/main_pages.cpp` / `problem_pages.cpp` / `competition_pages.cpp` | 控制台主页、网页题库管理（含 AI 审查异步启动/轮询/取消/删题确认）、比赛全流程与 JSON API |
| `Server/responder_*.{h,cpp}` | 请求上下文、鉴权会话（24h 上限 + IP 退避 + 全方法 Pre-Routing + 安全头）、模板基类、比赛与题目模型 |
| `Server/build_updater.cpp` | 编译期 `build.h` 版本自增工具（支持 `--dir`、原子写入校验并受 `build_updater_tests` 覆盖） |
| `Server/httplib.h` / `Server/json.hpp` | 第三方单头库 |


### 一键构建和发布

在 Windows 仓库根目录运行 `pwsh -File scripts/build.ps1`。脚本定位 Visual Studio 的 x64 MSBuild，
构建 Release、校验并打包资源，在 `dist/` 下生成 ZIP 和可直接运行的解包目录，打印 ZIP 的 SHA-256。
构建过程保留 `build.h` 的版本号。用 `Start-Process .\Server.exe -ArgumentList '--version' -NoNewWindow -Wait`
查看解包后程序的版本，也可在资源管理器的文件属性中查看。

### 离线题库查重预筛

赛前对题库快照运行 `python scripts/review_duplicates.py data/problems > duplicate-review.json`。
报告列出归一化后相同或字面相似的题干，包含题型、题号、理由和相似度，需人工核实。
工具只读文件，不联网，不修改题库；明显不同问法的同考点题仍需语义审查。
