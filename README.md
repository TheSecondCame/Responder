# Responder（桌面管理版）

在 Windows 上双击 Server.exe，使用左侧导航管理服务、题库、比赛和设置。题库管理支持按题型筛选，通过题号、题干、答案、选项或线索即时搜索，以及直接新增和编辑题目。首次使用可从本机导入题库。

## 从源码编译与一键打包

环境：Visual Studio 2026 / Build Tools（平台工具集 **v145**）、Windows SDK 10.0、C++20。

在普通 PowerShell 中直接执行一键构建脚本即可完成定位 MSBuild、Release x64 编译、资源检查、生成可运行目录与 ZIP 并打印 SHA-256：

```powershell
# 一键编译并打包到 dist/Responder-x64 与 dist/Responder-x64.zip（默认保留构建号）
.\scripts\build.ps1

# 需要递增值构建号（修改 Server/build.h）时追加 -IncrementBuild；仅编译不打包可加 -BuildOnly
.\scripts\build.ps1 -IncrementBuild
```

也可在 Developer Command Prompt / PowerShell 中手动调用 MSBuild：

```powershell
msbuild "Responder by STA.slnx" /p:Configuration=Release /p:Platform=x64 /p:PreBuildEventUseInBuild=false /m
```

- 编译期构建号更新已由 `scripts/update_build.ps1` 接管（以 UTF-8 无 BOM 原子递增 `Server/build.h`），不再依赖仓库内的 `build_updater.exe` 二进制；日常手工/CI 构建请附带 `/p:PreBuildEventUseInBuild=false`（或使用默认 `.\scripts\build.ps1`）以保持版本号稳定。
- `Server.exe` 内嵌显式应用清单 [Server/app.manifest](Server/app.manifest)（声明 Per-Monitor v2 DPI 感知、`asInvoker` 权限与 Windows 7–11 兼容性）及版本资源 [Server/version.rc](Server/version.rc)（文件属性可查看 `2.0 Beta 5 Build N`）。
- 程序为 Windows 桌面子系统：支持 `--version` 查看版本（`2.0 Beta 5 Build N`）、`--port <N>`（或 `-p <N>`）指定监听端口（默认 `8087`）及 `--console` 控制台模式；图形模式下不创建控制台窗口，`--console` 模式优先附着父控制台（无父控制台时新建控制台窗口）并在终端输出首次登录 PIN（明文 PIN 不会写入 `server.log`）。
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
| `enabled` | `false` | 远程 AI 生成与重复审查总开关（草稿箱与离线出题可独立使用） |
| `provider` | `"openai-compatible"` | AI 提供商标识，由用户自行填写；`"local"`/`"local-only"`/`"none"` 不访问外部接口 |
| `endpoint` | `"https://api.deepseek.com/chat/completions"` | Chat Completions 接口 URL |
| `exact_endpoint` | `false` | 设为 `true` 时使用原始完整路径；默认按需补全 `/chat/completions`（仅支持 Chat Completions 格式） |
| `model` | `"deepseek-chat"` | 模型名称 |
| `api_key` | `""` | API 密钥；若设置了环境变量 `RESPONDER_AI_KEY`，优先使用环境变量 |
| `send_content` | `false` | 仅控制重复审查：`false` 发送题干、答案与媒体标识，不含选项/线索与难度；`true` 额外发送选项/线索与难度 |
| `allow_insecure_http` | `false` | 安全护栏：默认拒绝非本机回环（non-loopback）的明文 `http://` 接口，仅在内网明确可信时显式设为 `true` |
| `batch_size` / `concurrency` / `timeout_ms` | `30` / `4` / `60000` | 语义标注批大小、并发数与单次请求超时（毫秒） |

> 安全边界：AI HTTP 客户端严格禁用 30x 跨主机重定向（绝不转发 `Authorization` 头或重放请求体）；审查过程仅在开头快照与结尾回写 `tags` 时短暂加锁，不阻塞比赛抽题；任何题目删除均须人工勾选确认并提前自动备份至 `data/problems_backup/`、记录 `[AUDIT]` 全文日志，且在存在进行中/已抽题比赛时一律拦截。

## 多媒体题库、`.zip` 题库包与跨平台出题工具

- **媒体存储与格式**：支持题干图片、选择题选项图片（纯图选项与 `2×2` 大屏网格）与题干音频（支持 `audio_start`/`audio_end` 片段播放）；格式白名单为 `png`/`jpg`(`jpeg`→`jpg`)/`webp`/`gif`（上限 `10 MB`）和 `mp3`/`wav`/`ogg`/`m4a`（上限 `50 MB`），严格魔数校验与 SHA-256 去重（拒绝 SVG/HTML/XML），大文件走 `4 MB` 分片上传（全局 `kMaxPayloadBytes = 8 MB` 不变）。
- **`.zip` 题库包（`schema_version: 1`）**：详见 [docs/PACKAGE_FORMAT.md](docs/PACKAGE_FORMAT.md)。支持导出（不含 `used`）、只读预检、防 zip slip / zip bomb / 伪造媒体校验，以及按不可变 `uid` 合并（`keep` / `overwrite` / `save_as_new`；已用或题型不匹配题目禁止覆盖）。
- **离线独立编辑器**：直接浏览器双击 [assets/editor/index.html](assets/editor/index.html) 即可离线出题（零 CDN、零 ES module、内置 `fflate` 与纯 JS SHA-256 回退、IndexedDB 自动保存、拖拽与 `Ctrl+V` 粘贴、图片压缩建议弹窗、音频片段试听、16:9 投屏实时预览、旧 `.txt` 与 `.zip` 导入导出）。
- **网页工作台与媒体维护**：`/main/problems` 内置同款编辑器（对接服务端 `/main/problems/api/*`、`expected_hash` 乐观锁冲突保留草稿、旧 `.txt` 覆盖多媒体题库强警告），并提供孤立媒体 GC（`GET/POST /main/problems/media/gc`，扫描主库/主备份/全部历史备份/全部比赛快照，1 小时保护窗并与 AI 审查及上传互斥）。
- **桌面端对齐**：`BankList` 展示 `[图]`/`[音]`、草稿/已用/未用状态及「署名」列，并支持 `.zip` 导入（默认保留冲突，复杂冲突引导至浏览器编辑器）、`.zip` 导出与一键「在浏览器编辑器中打开」。
- **AI 审查适配**：`kPromptVersion` 升至 `3`（自动失效旧缓存），预筛与 AI 请求附带媒体摘要标记避免误判纯图/纯音通用题干重复；Web 审查报告支持缩略图与音频播放器，桌面端审查弹窗展示轻量媒体标签。
- **AI 辅助出题工作台（PR #61）**：从 `/main/problems` 进入「打开出题工作台」（`assets/author.html?server=1`）或离线双击 `assets/author.html`，支持每批 1–8 题、3 个干扰项、4 条线索、题干润色与歧义检查，以及标记「待补图片 / 待补音频」草稿（统一 `status: "draft"` 与 `source: "ai"`，入池前须补齐待配媒体）。大屏已支持多媒体播放与显示（#58），因此已补齐媒体且标为 `ready` 的题目可正常计入可用题量并参与抽取；`draft` 与仍含 `pending_media` 的占位题仍会被抽取与统计拦截。

## 自动化测试

环境：CMake 3.20+、Node.js（默认通过 `RESPONDER_REQUIRE_NODE_TESTS=ON` 强制要求）。

```powershell
cmake -B build_cmake -S .
cmake --build build_cmake --config Release
ctest --test-dir build_cmake --output-on-failure -C Release
```

- `authoring_schema_tests` & `js_authoring_tests`：校验 PR #61 出题工作台的结构校验、草稿隔离以及离线/服务端出题流程。
- `cpp_regression_tests`：覆盖安全认证/会话(12h TTL+24h 上限)/CSRF/去全局死锁限流/全方法 Pre-Routing 门禁与 503 过载保护、网络端口绑定恢复、严格题库解析与多代恢复、并发比赛列表与持久化、真暂停与抽题幂等、`session` 回滚、AI 审查 P0/P1 流程（含重定向拦截、并发互斥、异步取消、缓存失效、`kPromptVersion=3` 媒体感知、可容错 `tags` 与确定性删除审计）、多媒体存储/Range/CRUD API、`.zip` 题库包安全校验与 UID 冲突合并、孤立媒体 GC 保护、PR #61 AI 出题草稿入池校验以及日志轮转。
- `js_display_flow_tests`：校验 `assets/templates/competition_display.html` 与大屏 JS 模块流程（含多媒体音频生命周期/片段裁剪/灯箱/按键屏蔽、401/403 恢复、轮答/抢答、确认计分、单飞锁/超时取消、键盘过滤、deadline 倒计时与恢复校准不叠加扣秒）及表单动态增删队伍。
- `js_editor_core_tests`：校验纯 JS SHA-256、媒体魔数校验与 `.jpeg` 归一化、旧 `.txt` 解析、媒体感知查重、`.zip` 往返读写（无 `used`、纯图选项、纯音题干）及 zip slip 防护。
- `build_updater_tests`：测试 `scripts/update_build.ps1` 的 UTF-8 无 BOM 版本自增、损坏/GBK 输入拒写与缺失文件失败保护。
- `publish_tests`：测试 `scripts/publish.ps1` 重复发布时仅更新发布产物（`Server.exe`、`assets/`、`data/ai.example.json`），完整保留已有运行期 `data/`（题库、比赛、`ai.json`、`desktop.ini`）与 `server.log`，且 ZIP 包不泄漏运行数据。

> 面向开发者的架构说明、重构变更、接口契约与最新验证记录见
> [`HANDOFF.md`](HANDOFF.md)（Build 526 早期历史基线归档见 [`开发者交接文档.md`](开发者交接文档.md)）。

## 打包部署

若已通过 Visual Studio 或 MSBuild 编译 `x64\Release\Server.exe`，可直接运行 `./scripts/publish.ps1`（或根目录兼容入口 `./publish.ps1`）。脚本检查 `assets/` 静态资源引用完整性与 12 MB 体积上限，生成可直接运行的 `dist/Responder-x64/` 目录（含 `Server.exe`、`assets/`、`data/ai.example.json`）与 ZIP 包，并输出 SHA-256 摘要；重复执行时仅刷新 `Server.exe`、`assets/` 与 `data/ai.example.json`，不会删除 `dist/Responder-x64/` 中已有运行期 `data/` 或 `server.log`。支持 `./tests/smoke_test.ps1 -ExePath .\dist\Responder-x64\Server.exe -AssetsDir .\dist\Responder-x64\assets -Port 18087` 验证 PE/版本/清单/`--version` 及全链路 HTTP 路由。

## 源码结构（关键文件）

| 文件 | 职责 |
|---|---|
| `Server/main.cpp` | 入口：切换工作目录、解析 `--version`/`--console`/`--port`(`-p`)、初始化日志并按模式启动 |
| `Server/version.h` / `Server/version.rc` / `Server/app.manifest` | 版本宏定义、Windows `VERSIONINFO` 资源与 DPI/UAC/系统兼容性清单 |
| `Server/gui_main.cpp` / `gui_theme.cpp` / `gui_controls.cpp` / `question_dialog.cpp` / `review_dialog.cpp` | Win32 桌面控制台（含「重置 PIN」「从备份恢复」与「AI 审查」弹窗）、主题、自绘控件与增改删弹窗 |
| `Server/ai_client.h/.cpp` | WinHTTP 异步可取消 OpenAI 兼容客户端（禁用 30x 重定向、`RESPONDER_AI_KEY`、密钥脱敏、非回环 HTTP 门禁） |
| `Server/problem_review.h/.cpp` | P0 确定性预筛（文本归一化 / SimHash / 3-gram）与 P1 AI 语义标注、双层缓存、簇内二次判重及进程级审查互斥 |
| `Server/logging.h/.cpp` | 全局日志：接管 `std::cout`/`std::cerr`，写入带时间戳与 CR/LF 过滤的 `server.log`（10 MB × 3 轮转）与循环缓冲；`write_console_only` 仅写终端不落盘 |
| `Server/server_core.h` / `Server/Server.cpp` | HTTP 服务核心：路由注册、动态 `--port` 绑定、`SO_EXCLUSIVEADDRUSE` 与启动恢复清理 |
| `Server/template_engine.h/.cpp` | 外置 HTML 模板引擎（路径归一化与多级向上探测、单遍 `{{KEY}}` 替换） |
| `Server/problem_bank_service.h/.cpp` | 纯内存题库操作（`bank_ops`）与统一题库服务（`ProblemBankService`，含暂存预校验发布、多代恢复、原子 `tags` 回写、审计删题与孤立媒体 GC） |
| `Server/media_service.h/.cpp` | 多媒体内容哈希存储（SHA-256、`.jpeg`→`.jpg` 归一化）、魔数校验、4 MB 分片上传管理与硬链接备份辅助 |
| `Server/bank_package.h/.cpp` / `Server/miniz.h/.c` | `.zip` 题库包（`schema_version: 1`）安全解压、预校验、按 `uid` 合并导入与筛选导出 |
| `Server/competition_scoring.h/.cpp` | 比赛成绩流解析与排名计算（`-1` 淘汰哨兵） |
| `Server/main_pages.cpp` / `problem_pages.cpp` / `competition_pages.cpp` | 控制台主页、网页题库管理（含多媒体 CRUD、`.zip` 合并导出、AI 审查与可选 AI 辅助出题）、比赛全流程与 JSON API |
| `Server/responder_*.{h,cpp}` | 请求上下文、鉴权会话（24h 上限 + IP 退避 + 全方法 Pre-Routing + 安全头）、模板基类、比赛与题目模型 |
| `assets/editor/index.html` / `assets/js/editor_*.js` / `assets/vendor/fflate/` | 离线独立与 Web 嵌入共用多媒体题目编辑器（零 CDN、IndexedDB 自动保存、16:9 预览、`.zip` 往返读写） |
| `scripts/build.ps1` / `scripts/publish.ps1` / `scripts/update_build.ps1` | 一键定位 MSBuild 编译打包脚本、产物校验（含 POSIX ZIP 路径与 `assets/editor/`）与 SHA-256 发布脚本、`build.h` 预构建自增脚本 |
| `Server/httplib.h` / `Server/json.hpp` | 第三方单头库 |

