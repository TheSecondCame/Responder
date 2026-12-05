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

## 自动化测试

环境：CMake 3.20+、Node.js（默认通过 `RESPONDER_REQUIRE_NODE_TESTS=ON` 强制要求）。

```powershell
cmake -B build_cmake -S .
cmake --build build_cmake --config Release
ctest --test-dir build_cmake --output-on-failure -C Release
```

- `cpp_regression_tests`（37 组）：覆盖安全认证/会话(12h TTL+24h 上限)/CSRF/去全局死锁限流/全方法 Pre-Routing 门禁与 503 过载保护、网络端口绑定恢复、严格题库解析与多代恢复、并发比赛列表与持久化、真暂停与抽题幂等、`session` 回滚以及 10 条 JSON API 契约与日志轮转。
- `js_display_flow_tests`（18 组）：校验 `assets/templates/competition_display.html` 与大屏 6+1 JS 模块流程（401/403 恢复、轮答/抢答、确认计分、单飞锁/超时取消、键盘过滤、deadline 倒计时与恢复校准不叠加扣秒）及表单动态增删队伍。
- `build_updater_tests`：在 `/W4 /WX` 下编译 `Server/build_updater.cpp` 并测试有效版本号自增及损坏输入原子不覆写。

> 面向开发者的架构说明、重构变更、接口契约与最新验证记录见
> [`HANDOFF.md`](HANDOFF.md)（Build 526 早期历史基线归档见 [`开发者交接文档.md`](开发者交接文档.md)）。

## 打包部署

完成 Release x64 编译并把 `x64\Release\Server.exe` 复制到根目录后，运行 `./publish.ps1`。脚本检查 `assets/` 静态资源引用完整性与 12 MB 体积上限，生成 `Responder-x64.zip`。解压后保留 `Server.exe` 与 `assets` 的相对位置即可启动，支持 `./tests/smoke_test.ps1 -ExePath .\Server.exe -Port 18087` 指定自定义端口验收。

## 源码结构（关键文件）

| 文件 | 职责 |
|---|---|
| `Server/main.cpp` | 入口：切换工作目录、解析 `--console`/`--port`(`-p`)、初始化日志并按模式启动 |
| `Server/gui_main.cpp` / `gui_theme.cpp` / `gui_controls.cpp` / `question_dialog.cpp` | Win32 桌面控制台（含「重置 PIN」与「从备份恢复」）、主题、自绘控件与单题增改弹窗 |
| `Server/logging.h/.cpp` | 全局日志：接管 `std::cout`/`std::cerr`，写入带时间戳与 CR/LF 过滤的 `server.log`（10 MB × 3 轮转）与循环缓冲；`write_console_only` 仅写终端不落盘 |
| `Server/server_core.h` / `Server/Server.cpp` | HTTP 服务核心：路由注册、动态 `--port` 绑定、`SO_EXCLUSIVEADDRUSE` 与启动恢复清理 |
| `Server/template_engine.h/.cpp` | 外置 HTML 模板引擎（路径归一化与多级向上探测、单遍 `{{KEY}}` 替换） |
| `Server/problem_bank_service.h/.cpp` | 纯内存题库操作（`bank_ops`）与统一题库服务（`ProblemBankService`，含暂存预校验发布与 10 代备份/恢复） |
| `Server/competition_scoring.h/.cpp` | 比赛成绩流解析与排名计算（`-1` 淘汰哨兵） |
| `Server/main_pages.cpp` / `problem_pages.cpp` / `competition_pages.cpp` | 控制台主页、网页题库管理（含 `action=restore` / `release_orphaned`）、比赛全流程与 JSON API（含 `/logout_all` 与 `draw_token` 幂等） |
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
