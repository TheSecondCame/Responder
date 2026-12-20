# Responder 架构重构与可测性改造 —— 交接文档

| 项目 | 说明 |
|---|---|
| 仓库 / 工作目录 | `e:\Responder-main`（对应 `TheSecondCame/Responder` 架构重构工作副本，当前目录无 `.git`） |
| 交接时间 | 2026-12-04 |
| 参考文档 | 原有系统基线说明见 [开发者交接文档.md](file:///e:/Responder-main/开发者交接文档.md) 与 [README.md](file:///e:/Responder-main/README.md) |
| 本轮目标 | 按依赖顺序完成架构重构（**#11 → #30 → #31 → #32 → #33**）、代码审查修复（**#39 → #49**）及 [01-独立复审报告.md](file:///e:/Responder-main/review/01-独立复审报告.md) 全部复审问题修复（H1–H4、M1–M21、L2/L4–L11） |
| 当前状态 | **#11–#33（5 / 5）、#39–#49（11 / 11）、独立复审全量修复，以及 Issue #2「AI 重复考点审查」+ 第三方独立审查 P0/P1 修复已全部落地并通过 Build 528 全量实测** |

---

## 1. 总体进度总览

| 序号 | Issue | 主题 | 状态 | 核心交付与说明 |
|---:|---|---|---:|---|
| 1 | **#11** | 题库与计分核心逻辑缺自动化测试（可测性改造） | **已完成并验证** | 抽取纯逻辑层与 CMake/CTest 体系，新增 4 组纯逻辑单测 |
| 2 | **#30** | 抽取统一题库操作与抽题核心，消除 GUI/Web 双份实现及三类题型分支重复 | **已完成并验证** | 抽离 `bank_ops` 泛型核心与 `ProblemBankService`，消除 3 类题型重复分支 |
| 3 | **#31** | 拆分 `Server/gui.cpp`（2400+ 行）为独立桌面 UI 模块 | **已完成并验证** | 删除 `Server/gui.cpp`，拆分为 4 个高内聚桌面 UI 模块并注册到 `.vcxproj` |
| 4 | **#32** | 剥离 C++ 内联 HTML/JS 模板，统一接口响应格式与 SweetAlert 版本 | **已完成并验证** | 建立 `template_engine`、12 个 HTML 模板、4 个页面 JS、统一 `{ ok, error, data }` JSON API 与 SweetAlert2；删除 `sweetalert.min.js` |
| 5 | **#33** | 模块化拆分 `assets/js/competition_display.js`，收敛全局状态机 | **已完成并验证** | 拆分为 6 个独立 IIFE 模块 + 1 个薄入口并收敛至 `DisplayState`，扩展信息题自动下一信息与可抢答倒计时，18 组 JS 单测全绿 |
| 6 | **复审全量修复** | 落地 [01-独立复审报告.md](file:///e:/Responder-main/review/01-独立复审报告.md) 全部 P0/P1/P2 修复 | **已完成并验证** | 覆盖 H1–H4（严格 `.txt`/预发布校验与多代恢复、去全局死锁+`503`、全方法/chunked pre-routing 门禁、前端 401/403 恢复）、M1–M21（大屏状态机/单飞锁/幂等/`session` 落盘/维护模式/日志轮转/测试真绿/`build_updater` CTest）与 L2/L4–L11，CTest 3/3 + 冒烟 + 实测探针全绿 |
| 7 | **#2 + 第三方复审修复** | AI 重复考点审查及全量安全/一致性加固 | **已完成并验证** | 覆盖 P0 本地预筛（归一化/SimHash/3-gram 倒排与四段鸽笼索引）+ P1 AI 语义标注/双层缓存/簇内判重（支持自定义 `provider`、异步取消、`WINHTTP_OPTION_REDIRECT_POLICY_NEVER`）+ P2 桌面端与网页端审删面板，以及第三方独立审查 P0-1..P0-4、P1 全项与 `info_12.json` 修复 |

---

## 2. 已完成重构详细清单

### 2.1 Issue #11 & #30：核心逻辑可测性改造与统一题库服务

#### 新增文件
- [Server/competition_scoring.h](file:///e:/Responder-main/Server/competition_scoring.h) / [Server/competition_scoring.cpp](file:///e:/Responder-main/Server/competition_scoring.cpp)
  - 抽取 `competition_result_info::get_ranking(const competition& c, teamlist& result)`（替代原内联逻辑并修复 BUG）：
    - **修复严格弱序 UB**：原 `a.team_name.compare(b.team_name)` 在排序比较器中返回整数而非严格弱序布尔值，已改为 `a.team_name < b.team_name`。
    - **修复淘汰队排名与越界防护**：`score == -1` 淘汰队伍始终排在最后且 `ranking = -1`；当 `c.team_scores.size() < c.teams.size()` 时安全补默认 `0`。
  - 抽取流式分数解析 `parse_scores_stream(std::istream& in, size_t team_count, std::vector<int>& out_scores, std::ostream& log, const std::string& source_label)`，使成绩读取逻辑脱离磁盘 I/O 可直接注入 `std::istringstream` 单元测试。
- [Server/problem_bank_service.h](file:///e:/Responder-main/Server/problem_bank_service.h) / [Server/problem_bank_service.cpp](file:///e:/Responder-main/Server/problem_bank_service.cpp)
  - **`bank_ops` 纯内存/流操作集合**：
    - 数据结构：`ProblemBankPaths`、`ProblemRecord`、`ProblemTypeStat`、`DrawnProblem`、`DrawStatus`（`Ok` / `InvalidType` / `NoUnused`）。
    - 泛型模板复用三类题型（选择 / 填空 / 信息）：`to_record`、`find_problem_entry_index`、`find_problem_by_id`、`is_duplicate_problem`。
    - 业务纯函数：`parse_problems_stream`、`deduplicate_problem_list`（去重时保留「已使用」标记并重排 ID）、`merge_problem_lists`、`restore_used_problems`、`collect_bank_stats`、`total_problem_count`、`lookup_problem`、`choose_round_complexity`、`draw_problem`。
  - **`ProblemBankService` 统一题库服务（GUI 与 Web 共用）**：
    - `*_unlocked` 系列（要求调用方已持有 `problem_bank_mutex`）：`reload_unlocked`、`backup_unlocked`、`run_backup_unlocked`、`run_convert_unlocked`、`run_merge_unlocked`、`run_dedup_unlocked`、`return_problems_unlocked`。
    - 内部加锁并执行备份 + 原子写盘的单题增改接口：`save_question(draft, original, live, unused, log)`。
- [CMakeLists.txt](file:///e:/Responder-main/CMakeLists.txt)
  - 注册 CTest 测试套件：`cpp_regression_tests`（编译全部核心服务端逻辑与 [tests/regression_tests.cpp](file:///e:/Responder-main/tests/regression_tests.cpp)，含 **37** 组测试函数）、`js_display_flow_tests`（`RESPONDER_REQUIRE_NODE_TESTS` 默认 `ON`，通过 Node 执行 [tests/display_flow_test.js](file:///e:/Responder-main/tests/display_flow_test.js)）与 `build_updater_tests`（默认开启 `/W4 /WX` 构建 `build_updater` 并通过 [tests/test_build_updater.cmake](file:///e:/Responder-main/tests/test_build_updater.cmake) 验证 `--dir` 自增与损坏保护）。

#### 修改文件
- [Server/responder_problem.h](file:///e:/Responder-main/Server/responder_problem.h) / [Server/responder_problem.cpp](file:///e:/Responder-main/Server/responder_problem.cpp)：`count_unused` 改为接收 `const std::vector<...>&`；`delete_duplicates`、`convert`、`merge` 统一委托 `bank_ops` 实现。
- [Server/responder_competition.cpp](file:///e:/Responder-main/Server/responder_competition.cpp)：`competition::load` 改为调用 `parse_scores_stream`。
- [Server/competition_pages.cpp](file:///e:/Responder-main/Server/competition_pages.cpp)：抽题与归还题目消除三类题型重复 `switch` 分支，改用 `bank_ops::choose_round_complexity`、`bank_ops::draw_problem`、`bank_ops::lookup_problem` 与 `ProblemBankService::return_problems_unlocked`。
- [tests/regression_tests.cpp](file:///e:/Responder-main/tests/regression_tests.cpp)：新增 4 组覆盖纯逻辑的单元测试：
  - `TestBankOpsParseAndMerge`
  - `TestDeleteDuplicatesThreeWayAndUsedFlag`
  - `TestProblemBankServiceAndGenericDraw`
  - `TestCompetitionRankingAndScoresParsing`

---

### 2.2 Issue #31：拆分 `Server/gui.cpp` 为独立桌面 UI 模块

#### 删除文件
- `Server/gui.cpp`（已彻底删除，同步到 Git 仓库时请务必删除对应文件）。

#### 拆分后的 4 个模块
1. [Server/gui_theme.h](file:///e:/Responder-main/Server/gui_theme.h) / [Server/gui_theme.cpp](file:///e:/Responder-main/Server/gui_theme.cpp)
   - 定义 Win32 控件 ID、蓝白配色主题常量、DPI 缩放、字体集 `GuiFonts` 与 GDI+ 绘图辅助。
   - **头文件宏避坑**：`<objidl.h>` 必须在 `<gdiplus.h>` 之前引入；`<rpcndr.h>` 定义了 `#define small char`，因此小字体成员统一命名为 `smallFont`。
2. [Server/gui_controls.h](file:///e:/Responder-main/Server/gui_controls.h) / [Server/gui_controls.cpp](file:///e:/Responder-main/Server/gui_controls.cpp)
   - 命名空间 `gui`：自绘按钮动画（`TrackOwnerButton`、`ReadButtonMotion`）、控件工厂 `Mk`、弹出下拉菜单 `ShowDropdownMenu`、剪贴板 `CopyTextToClipboard`、状态徽章 `DrawStatusBadge`、`DrawButton` 与列表表头子类化 `ListHeaderSubclass`。
3. [Server/question_dialog.h](file:///e:/Responder-main/Server/question_dialog.h) / [Server/question_dialog.cpp](file:///e:/Responder-main/Server/question_dialog.cpp)
   - 桌面端单题新增 / 编辑模态弹窗 `gui::ShowQuestionDialog` 与返回结构 `gui::QuestionDialogResult`，通过 `ProblemBankService::save_question` 落盘。
4. [Server/gui_main.cpp](file:///e:/Responder-main/Server/gui_main.cpp)
   - 主窗口 `WndProc` 与程序界面入口 `RunGui()`，全量通过 `ProblemBankService` 与题库交互。

#### 构建工程同步
- [Server/Server.vcxproj](file:///e:/Responder-main/Server/Server.vcxproj) 与 [Server/Server.vcxproj.filters](file:///e:/Responder-main/Server/Server.vcxproj.filters) 已移除 `gui.cpp` 并加入上述新增源码及头文件。

---

### 2.3 Issue #32：剥离内联 HTML/JS 模板 + 统一 JSON API 与 SweetAlert2

#### 1) 轻量模板引擎
- [Server/template_engine.h](file:///e:/Responder-main/Server/template_engine.h) / [Server/template_engine.cpp](file:///e:/Responder-main/Server/template_engine.cpp)
  - `set_template_dir(dir)`：允许测试或宿主显式指定模板目录。
  - `render_template(name, vars)`：校验模板名无路径穿越（禁止 `..`、`/`、`\`），按顺序探测：显式目录 → `./assets/templates` → `<exe_dir>/assets/templates` → `../assets/templates` → `../../assets/templates`；执行单遍 `{{KEY}}` 替换（不会对替换结果二次展开）。
  - 已加入 [Server/Server.vcxproj](file:///e:/Responder-main/Server/Server.vcxproj)、[Server/Server.vcxproj.filters](file:///e:/Responder-main/Server/Server.vcxproj.filters)、[CMakeLists.txt](file:///e:/Responder-main/CMakeLists.txt) 与 [.github/workflows/windows-ci.yml](file:///e:/Responder-main/.github/workflows/windows-ci.yml)。

#### 2) 全部 12 个外置 HTML 模板（`assets/templates/*.html`）

| 模板文件 | 用途 | 关键占位符 |
|---|---|---|
| [layout_frame.html](file:///e:/Responder-main/assets/templates/layout_frame.html) | 全站基础框架（含 jQuery + `sweetalert2.js` + Bootstrap 5 + `main.js`） | `{{BROWSER_TITLE}}`、`{{BUILD_VERSION}}`、`{{HOME_HREF}}`、`{{HEADER_RIGHT}}`、`{{CONTENT}}`、`{{VERSION}}`、`{{COMPILE_SUFFIX}}` |
| [layout_index.html](file:///e:/Responder-main/assets/templates/layout_index.html) | 控制台浅蓝顶栏页内壳 | `{{BREADCRUMB_HTML}}`、`{{PAGE_TITLE}}`、`{{CONTENT}}` |
| [welcome.html](file:///e:/Responder-main/assets/templates/welcome.html) | `/` 欢迎页 | 无占位符 |
| [start.html](file:///e:/Responder-main/assets/templates/start.html) | `/start` PIN 登录页 | `{{BUILD_VERSION}}` |
| [main.html](file:///e:/Responder-main/assets/templates/main.html) | `/main` 控制台主页（题库存量与比赛列表） | `{{CHOICE_*}}`、`{{COMPLETION_*}}`、`{{INFO_*}}`、`{{COMPETITION_ROWS}}`、`{{EMPTY_COMPETITION_HINT}}` |
| [problems.html](file:///e:/Responder-main/assets/templates/problems.html) | `/main/problems` 题库管理表单 | `{{BUILD_VERSION}}` |
| [problems_result.html](file:///e:/Responder-main/assets/templates/problems_result.html) | `/main/problems` 操作结果页 | `{{RESULT_SUMMARY}}`、`{{DETAIL_ITEMS}}` |
| [error.html](file:///e:/Responder-main/assets/templates/error.html) | 通用错误提示卡片 | `{{TITLE}}`、`{{DETAIL}}`、`{{BACK_HREF}}`、`{{BACK_LABEL}}` |
| [problem_card.html](file:///e:/Responder-main/assets/templates/problem_card.html) | 大屏单题 DOM 片段与 `problemMeta` | `{{TYPE}}`、`{{ID}}`、`{{CONTENT}}`、`{{OPT1}}`..`{{OPT4}}`、`{{ANSWER}}` |
| [competition_form.html](file:///e:/Responder-main/assets/templates/competition_form.html) | 新建/编辑比赛共用表单 | `{{HEADING_HELP}}`、`{{NAME_VALUE}}`、`{{DESC_VALUE}}`、`{{TEAM_ROWS}}`、`{{INITIAL_TEAM_COUNT}}`、`{{CHOICE_*}}`、`{{COMPLETION_*}}`、`{{INFO_*}}`、`{{CANCEL_HREF}}`、`{{SUBMIT_LABEL}}`、`{{BUILD_VERSION}}` |
| [competition_detail.html](file:///e:/Responder-main/assets/templates/competition_detail.html) | `/main/competition/detail` 比赛详情与操作模态框 | `{{COMP_NAME}}`、`{{COMP_DESC}}`、`{{STATUS_BADGE}}`、`{{TEAM_ROWS}}`、`{{PROBLEMS_TABLE}}`、`{{PRIMARY_ACTIONS}}`、`{{RESULT_SECTION}}`、`{{DRAWN_*}}`、`{{DETAIL_GUID_JSON}}`、`{{DETAIL_NAME_JSON}}`、`{{BUILD_VERSION}}` |
| [competition_display.html](file:///e:/Responder-main/assets/templates/competition_display.html) | `/main/competition/display` 比赛大屏（独立全屏页，加载 `sweetalert2.js`） | `{{COMP_NAME}}`、`{{BUILD_VERSION}}`、`{{TEAM_SCORE_ROWS}}`、`{{COMP_GUID_JSON}}`、`{{TEAMS_JSON}}`、`{{SCORES_JSON}}`、`{{TEAM_KEYS_JSON}}`、`{{HAS_INITIAL_SESSION}}`、`{{INITIAL_SESSION_JSON}}`、`{{SERVER_NOW}}`、`{{INITIAL_PROBLEM_HTML_JSON}}`、`{{LAST_PROBLEM_TYPE}}`、`{{LAST_PROBLEM_ID}}` |

#### 3) 抽离的页面脚本与 SweetAlert2 统一
- 新增 4 个外置页面脚本：
  - [assets/js/start_page.js](file:///e:/Responder-main/assets/js/start_page.js)（登录表单 Bootstrap 验证与 `PIN` 码提交）
  - [assets/js/problem_manage.js](file:///e:/Responder-main/assets/js/problem_manage.js)（题库操作切换与文件上传验证）
  - [assets/js/competition_form.js](file:///e:/Responder-main/assets/js/competition_form.js)（新建/编辑比赛动态增减队伍与提交校验）
  - [assets/js/competition_detail.js](file:///e:/Responder-main/assets/js/competition_detail.js)（开始/暂停/恢复/结束/复制/删除比赛操作，使用 `Swal.fire` 与 `{ ok, error, data }` JSON API）
- 删除旧版 `assets/js/sweetalert.min.js`（SweetAlert v1），全站全面使用 [assets/js/sweetalert2.js](file:///e:/Responder-main/assets/js/sweetalert2.js)。
- [publish.ps1](file:///e:/Responder-main/publish.ps1) 已扩展为同时扫描 `assets/templates/*.html` 中的 `/assets/...` 引用。

#### 4) 统一 JSON API 响应契约（10 个业务接口）
- 在 [Server/responder_request.h](file:///e:/Responder-main/Server/responder_request.h) 与 [Server/responder_request.cpp](file:///e:/Responder-main/Server/responder_request.cpp) 扩展：
  - `struct http_response_data { int status; std::string content_type; std::string body; };`
  - `make_json_ok(data, status = 200)` → `{"ok":true,"error":"","data":<data>}`
  - `make_json_error(error, status = 400, data = {})` → `{"ok":false,"error":"<error>","data":<data>}`
  - `responder_request::is_json_api` 与虚函数 `generate_http_response(ctx)`；当 `is_json_api == true` 且未登录/Token 失效时，`responder_post_request::set_handler` 统一返回 **HTTP 401** `{"ok":false,"error":"unauthorized","data":{}}`。
- 在 [Server/responder_pages.h](file:///e:/Responder-main/Server/responder_pages.h) 与 [Server/competition_pages.cpp](file:///e:/Responder-main/Server/competition_pages.cpp) 中，抽取 `ApiCompetitionContext` + `acquire_competition_for_api` 统一完成 GUID 格式验证、锁定（严格保持 `problem_bank_mutex` 先于 `comp_mutex`）与存在性检查，并将以下 10 个 POST 处理器全部切换为标准 JSON 响应：

| 路由（POST） | 成功（HTTP 200）`data` 载荷 | 失败状态码与典型 `error` |
|---|---|---|
| `/main/competition/delete` | `{"restored_count": <n>}` | `400` 参数错误；`404` `guid not existed`；`409` `competition is ongoing`；`500` `failed to return problems` / `failed to delete competition directory` / `failed to update competition list` |
| `/main/competition/copy` | `{"guid": "<new_guid>"}` | `400` / `404`；`500` `failed to save competition` / `failed to update competition list` |
| `/main/competition/display/start` | `{"status": "ONGOING"}` | `400` / `404`；`409` `competition already started`；`500` `failed to save competition` |
| `/main/competition/display/pause` | `{"status": "PAUSED"}`（真暂停：保留 `session.json` 并冻结计时器） | `400` / `404`；`409` `competition isn't ongoing`；`500` `failed to save competition` |
| `/main/competition/display/resume` | `{"status": "ONGOING"\|"PAUSED"}` | `400`（含 `invalid target`）/ `404`；`409` `competition cannot be resumed from current status`；`500` `failed to save competition` |
| `/main/competition/display/finish` | `{"status": "FINISHED"}`（清空 `session.json`） | `400` / `404`；`409` `competition cannot be finished from current status`；`500` `failed to save competition` |
| `/main/competition/display/enddisplay` | `{"status": "PAUSED"\|"FINISHED"}`（`action=0` 真暂停保进度；`action=1` 结束清 `session.json`） | `400`（`action` 仅允许 `0\|1`）/ `404`；`409` `competition isn't ongoing`；`500` `failed to save competition` |
| `/main/competition/display/scores` | `{"team": <idx>, "score": <val>}`（仅允许 `-1` 或 `0..10000`） | `400`（拒绝 `-2..-10000` 等非法分数）/ `404` / `409`；`500` `can't write scores.json` |
| `/main/competition/display/session` | `{}` | `400` / `404` / `409`；`500` `can't write session.json` |
| `/main/competition/display/problem` | `requestcomplexity=1`：`{"complexity": <0..3>}`<br>抽题/重显：`{"type": <0..2>, "id": <n>, "html": "..."}` | `400` / `403` `problem not in competition` / `404`（`no previous problem`）；`409` `no unused <type> problems`；`500` `problem_save_failed` / `session_save_failed`（附 `data: {"type": t, "id": id}`） |

> 表单提交类 POST 路由（`/start`、`/main/problems`、`/main/competition/new`、`/main/competition/edit`）仍保留浏览器表单 HTML 重定向或结果页语义，`is_json_api = false`。

#### 5) 测试与大屏前端同步改造
- [assets/js/competition_display.js](file:///e:/Responder-main/assets/js/competition_display.js)：薄入口与生命周期装配模块（仅 52 行），完成全局函数重导出、`onkeydown`/`DOMContentLoaded`/`pagehide` 绑定。
- 响应契约与错误处理统一升级为 `dataType: 'json'` 与 `{ ok, error, data }` 解析（`parseApiResponse` / `parseSessionSaveFailure` 分散于 `display_state.js`、`display_sync.js`、`display_flow.js`、`display_scoring.js`）。
- [tests/regression_tests.cpp](file:///e:/Responder-main/tests/regression_tests.cpp)：升级 API 断言校验状态码、`Content-Type: application/json` 与 JSON 字段，并新增 `TestTemplateEngineAndJsonApiContract`（校验单遍模板替换、`layout_frame.html` 无 `sweetalert.min.js` 及未登录 JSON 401）。
- [tests/display_flow_test.js](file:///e:/Responder-main/tests/display_flow_test.js)：升级 `$.ajax` mock 返回 `{ ok, error, data }` 及 HTTP 500 `opts.error(xhr)` 仿真。
- [tests/smoke_test.ps1](file:///e:/Responder-main/tests/smoke_test.ps1)：新增基于 `System.Net.Http.HttpClient` 的 `Invoke-JsonPost` 辅助（兼容 PowerShell 5.1 与 `pwsh` 7 读取 4xx/5xx 响应体），并为已登录请求补充 `-WebSession $webSession`。

---

### 2.4 Issue #33：`competition_display.js` 模块化拆分与集中式状态机

#### 1) 6 + 1 原生 IIFE 模块架构（零构建、挂载 `window.ResponderDisplay`）

| 加载顺序 | 模块文件 | 行数 | 核心职责 |
|---:|---|---:|---|
| 1 | [assets/js/display_state.js](file:///e:/Responder-main/assets/js/display_state.js) | 325 | 初始化 `window.ResponderDisplay`、`window.DisplayState`、`createInitialState()`，建立双向代理；提供 `applyTeamPermutation`（同步重映射 `SelectedTeam` 与活动 `Round_Team`）、`collectSessionState`、`parseApiResponse`、`parseSessionSaveFailure` 与 `flowEpoch`/`draw_token` 状态字段 |
| 2 | [assets/js/display_ui.js](file:///e:/Responder-main/assets/js/display_ui.js) | 539 | 管理 `Notyf`（HTML 安全转义）、`Audio`、5 组 Bootstrap Toasts（含确认计分同步队列回调）、自动关闭警告弹窗、全屏 `aria-pressed` 与状态切换、抽题忙态按钮控制及实时比分表行无障碍属性刷新 |
| 3 | [assets/js/display_sync.js](file:///e:/Responder-main/assets/js/display_sync.js) | 507 | 实现 `syncSession`（含 `hasShownSessionSyncError` 恢复清零与 `401/403/409` 分级提示）、`applyTeamOrder`、`server_now` 时钟偏移校准、F5 恢复（按展示顺序恢复 `early_warning_counts`）、真暂停弹窗提示、`handleBeforeUnload` 与 `sendUnloadBeacon` |
| 4 | [assets/js/display_timer.js](file:///e:/Responder-main/assets/js/display_timer.js) | 346 | 实现倒计时引擎、`timerDeadlineMs` 主导与无 deadline 步进回退、`visibilitychange`/`pageshow` 校准（避免恢复后叠加减秒）、`<= 0` 自动解锁延迟按钮并终止、数字输入校验与重置 |
| 5 | [assets/js/display_scoring.js](file:///e:/Responder-main/assets/js/display_scoring.js) | 370 | 实现 FIFO 串行化分数更新队列与失败自动回滚、`score_edit` 非负整数（`0..10000`）与 `-1` 淘汰开关严格校验、`10000` 上限禁用加分按钮、`401/403/409` 处理、`autoScoring_*` 及队伍排序 |
| 6 | [assets/js/display_flow.js](file:///e:/Responder-main/assets/js/display_flow.js) | 1475 | 实现轮答/抢答流转、待确认自动计分切模式提示、轮答↔抢答延迟/题数状态复位、`flowEpoch` + XHR `.abort()` + `timeout: 10000` 与幂等 `draw_token` 抽题、全员淘汰独立检查、全局快捷键过滤、信息题自动播放控制与弃题回退 |
| 7 | [assets/js/competition_display.js](file:///e:/Responder-main/assets/js/competition_display.js) | 52 | 薄入口：校验 6 个模块就绪，显式导出全局函数，绑定 `onbeforeunload`、`document.onkeydown`、`DOMContentLoaded` 与 `pagehide` 生命周期 |

---

### 2.5 Issue #39 – #49：安全、并发持久性、赛制状态机与工程测试加固

| 编号 | 模块与核心改动 |
|---|---|
| **#39** | **认证与会话安全**：[Server/responder_request.h](file:///e:/Responder-main/Server/responder_request.h) / [Server/responder_request.cpp](file:///e:/Responder-main/Server/responder_request.cpp) 引入 `BCryptGenRandom` 生成 CSPRNG PIN 与 48 字符独立每登录会话令牌（12h 滑动 TTL + 24h 绝对上限、`HttpOnly; SameSite=Lax`），支持按 IP 指数退避（900s 衰减且不再因全局锁定拒绝合法 IP 正确 PIN）、`POST /logout` 与 `POST /logout_all` 注销、`Sec-Fetch-Site`/`Origin`/`Referer` 同源 CSRF 校验；`logging::write_console_only` 确保初始明文 PIN 不写入 `server.log` 或桌面日志窗格。 |
| **#40** | **载荷上限与异常处理**：`responder_http::configure_server_defaults` 配置 8 MB payload 上限、128 队列上限（`CPPHTTPLIB_THREAD_POOL_COUNT` worker 线程，超每 IP 24 并发连接返回 `503` + `Retry-After: 1`）、`4s` 读超时/`10s` 写超时/`5s` Keep-Alive、`set_pre_routing_handler` 在读取大包/chunked/非法方法前拦截未认证请求（401/413 + `Connection: close`），以及统一脱敏异常与错误处理器（JSON 接口返回 `{ok:false}`）。 |
| **#41** | **网络绑定恢复与退出码**：[Server/Server.cpp](file:///e:/Responder-main/Server/Server.cpp) 与 [Server/main.cpp](file:///e:/Responder-main/Server/main.cpp) 显式设置 `SO_EXCLUSIVEADDRUSE=1`，端口绑定失败后自动清理 `httplib` 的 `is_decommissioned` 状态支持再次上线；`--console` 模式启动失败返回非零退出码。 |
| **#42** | **桌面窗口与线程管理**：[Server/gui_main.cpp](file:///e:/Responder-main/Server/gui_main.cpp)、[Server/question_dialog.cpp](file:///e:/Responder-main/Server/question_dialog.cpp)、[Server/functions.cpp](file:///e:/Responder-main/Server/functions.cpp) 用受管 `g_server_thread`/`g_stop_thread`、`WM_APP_SERVER_STATE`、5s LAN IP 缓存（`GetAdaptersAddresses` 非阻塞替代 `gethostbyname`）、2000 行有界日志与 `DestroyIcon` 修复退出悬空线程、界面卡顿与 GDI 句柄泄漏。 |
| **#43** | **题库批处理与文件一致性**：[Server/problem_bank_service.cpp](file:///e:/Responder-main/Server/problem_bank_service.cpp)、[Server/responder_problem.cpp](file:///e:/Responder-main/Server/responder_problem.cpp)、[Server/problem_pages.cpp](file:///e:/Responder-main/Server/problem_pages.cpp) 在存在 `ONGOING`/`PAUSED` 或已抽题比赛时拦截 `convert`/`dedup`；`return_problems_unlocked` 按 `is_duplicate_problem` 校验内容一致才归还；Web/GUI 上传使用唯一暂存文件名并统一使用 Wide 文件 API；解析剥离 UTF-8 BOM 并拒绝空文件覆盖或 `id <= 0` 损坏写入。 |
| **#44** | **比赛并发列表、GUID 与持久性**：[Server/responder_competition.cpp](file:///e:/Responder-main/Server/responder_competition.cpp)、[Server/competition_pages.cpp](file:///e:/Responder-main/Server/competition_pages.cpp)、[Server/main_pages.cpp](file:///e:/Responder-main/Server/main_pages.cpp) 新增单锁 `update_competition_list` 原子读写 `list.json`；`competition::save()` 改为返回 `bool`；请求参数验证合法 UTF-8 与连续 `teamName1..N`；GUID 规范化大写键取锁并在不存在/删除时剪枝互斥量映射；主页与桌面列表跳过 `teams.empty()` 损坏记录并提示。 |
| **#45** | **真暂停、分数哨兵与 `reshow` 归属**：新增 `competition_session::pause_if_present` 在暂停时保留 `session.json` 并冻结倒计时；`/main/competition/display/scores` 与 `score_edit` 严格限制分数为 `-1`（仅淘汰）或 `0..10000`；`reshow=1` 校验目标题目属于本场 `c.problems`。 |
| **#46 / #47** | **大屏与表单前端修复**：见上方第 2.4 节模块说明，并同步在 [assets/templates/competition_form.html](file:///e:/Responder-main/assets/templates/competition_form.html) 与 [assets/js/competition_form.js](file:///e:/Responder-main/assets/js/competition_form.js) 补齐删除队伍按钮与行号快捷键自动重排。 |
| **#48 / #49** | **测试与工程同步**：[Server/template_engine.cpp](file:///e:/Responder-main/Server/template_engine.cpp) 支持 exe 路径归一化与 6 级祖先目录/编译期资产回退；[tests/regression_tests.cpp](file:///e:/Responder-main/tests/regression_tests.cpp) 增加 `#ifdef NDEBUG #error` 守卫、`TempTestDir` RAII 清理与 `REQUIRE`/`assert` 断言（含 10 路由 401/Issue 43–45/复审修复回归测试）；[tests/display_flow_test.js](file:///e:/Responder-main/tests/display_flow_test.js) 增加模板 DOM ID 校验与 `setTimeout` 执行；[Server/Server.vcxproj](file:///e:/Responder-main/Server/Server.vcxproj) 修复 `$(ProjectDir)build_updater.exe`；[Server/build_updater.cpp](file:///e:/Responder-main/Server/build_updater.cpp) 增加 Wide 路径、`--dir` 参数与原子错误处理；[.github/workflows/windows-ci.yml](file:///e:/Responder-main/.github/workflows/windows-ci.yml) 接入 6 模块 `/W4 /WX` 检查与完整 CMake/CTest（含 `build_updater_tests`）。 |

#### 2) 模板、会话持久化、静态缓存控制与测试同步更新
- [assets/templates/competition_display.html](file:///e:/Responder-main/assets/templates/competition_display.html)：第 308–314 行按上述依赖顺序加载 7 个 JS 模块并附带 `?{{BUILD_VERSION}}`；「题目设置」弹窗新增「信息题自动显示下一信息」开关与间隔秒数配置（默认开启、`10` 秒）。
- [Server/Server.cpp](file:///e:/Responder-main/Server/Server.cpp) & [Server/build.h](file:///e:/Responder-main/Server/build.h)：`/assets` 静态资源挂载点添加 `Cache-Control: no-cache`，`Server/build.h` 保持 `PROGRAM_BUILD 528`。
- [assets/css/competition_display.css](file:///e:/Responder-main/assets/css/competition_display.css)：修复 `@media (max-width: 991.98px)` 窄屏单列堆叠布局下 `.display-stage` 与 `.quiz-question-card` 高度受限导致题目区内容溢出被轮答卡遮挡的问题。
- [Server/responder_competition.h](file:///e:/Responder-main/Server/responder_competition.h) / [Server/responder_competition.cpp](file:///e:/Responder-main/Server/responder_competition.cpp) / [Server/competition_pages.cpp](file:///e:/Responder-main/Server/competition_pages.cpp)：`competition_session` 扩展 `auto_next_info`、`auto_next_info_interval`（下限夹紧为 `1` 秒）、`time_responding`（默认 `15` 秒、`0` 为不限，下限夹紧为 `0`）、`timer_mode`（夹紧 `0..3`，`3` 表示抢答窗口倒计时）及 `last_draw_token` 幂等持久化支持。
- [tests/display_flow_test.js](file:///e:/Responder-main/tests/display_flow_test.js)：升级 `createHarness` 在 Node `vm` 中按序加载全部 7 个模块（支持按 `Teams.length` 动态构建队伍单元格与模拟时钟注入），共 **18 组单测全绿**（含原有流程集成测试、6 组模块单测、`#46/#47` 回归、`testCodeReviewFixesPart5`、`testAuditFixesH4M1ToM8L9` 与 `testTimerDeadlineResyncInterleavingWithFixedClock`）：
  - `testDisplayStateCollectionAndDefaults`
  - `testTimerPauseResumeStopAndUrgentState`
  - `testEarlyResponderWarningAndAutoDeduction`
  - `testScoringSortDescAndAsc`
  - `testInfoAutoNextInRoundResponderAndRestore`
  - `testResponderWindowCountdownAndTimeout`
  - `testAuditFixesH4M1ToM8L9`
  - `testTimerDeadlineResyncInterleavingWithFixedClock`

---

### 2.6 Build 528 独立复审问题全量修复（对照 `review/01-独立复审报告.md`）

1. **P0 高危（H1–H4、M18–M20）**
   - **H1（题库解析与原子发布/多代恢复）**：收紧 `.txt`（选择题须单字符 `A–D` 答案、不允许空题干/空选项/空线索，解析异常整批拒绝；`.json` 亦全字段校验）并强制 `convert/merge/dedup` 先写入暂存目录并通过 `problem_list::load` 校验 `integrity_ok` 后，再更新备份与切换现役目录；当 `problems_backup` 缺失/无效时由现役有效库自动补种，另在 `data/problems_backups/` 保存最多 10 份历史快照，提供 Web `action=restore` 与桌面端「从备份恢复」。
   - **H2（登录可用性）**：移除全局硬锁（不再拒绝其他合法 IP 使用正确 PIN 登录），保留按 IP 指数退避与 900s 无活动衰减、IP 失败追踪上限（4096）及全局异常告警日志；每次启动 `Server` 与桌面端「重置 PIN」均自动清空限流记录。
   - **H3（全方法/chunked Pre-Routing 门禁与连接过载保护）**：`set_pre_routing_handler` 在读取 body 前拦截所有非 `/start` 的未认证非 POST、未注册路径、chunked 或超 `64 KB`（`401`/`413` + `Connection: close`），`/start` 非 POST 返回 `405` 且 chunked/超 64 KB 返回 `413`；补充读超时 `4s`、写超时 `10s`、Keep-Alive `5s`、单 IP 最多 24 并发连接及过载返回 `503` + `Retry-After: 1`（[Server/httplib.h](file:///e:/Responder-main/Server/httplib.h) 中对 `503` 响应采用半关闭 + 有界非阻塞排空关闭，避免 Windows TCP 立即 `closesocket` 产生 `RST` 擦除客户端尚未读取的 `503` 响应）。
   - **H4（前端 401/403 恢复）**：`display_sync.js`、`display_scoring.js`、`display_flow.js`、`competition_detail.js` 统一识别 HTTP `401`（提示会话失效并跳转 `/start`）与 `403`（拒绝访问告警）。
   - **M18–M20（测试可信度与端口 CLI）**：`Server` 新增 `--port <N>` / `-p <N>` 命令行端口覆盖；`TestServerCoreStartStopRace` 改用空闲端口且对 `start()`/`is_running()` 执行无条件强断言；`smoke_test.ps1` 全程透传 `--port $Port` 并按确定性最终积分断言 100 并发计分；`RESPONDER_REQUIRE_NODE_TESTS` 在 CMake 中默认开启 `ON`。
2. **P1 重要改进（M1–M17、M21、CI）**
   - **M1–M7（前端状态机）**：切模式有待确认计分时先弹窗确认（`buttonSwitchTimerMode` + `isConfirmPending`）；计时归零延迟期禁用后在倒计时归零自动复原；轮答↔抢答切换复位 `IsRoundDelayed`/`Team_Problems_Count`；抽题引入单调递增 `flowEpoch`、XHR `.abort()` 与 `timeout: 10000`；详情页单飞锁与损坏比赛清理按钮；`409`（含已暂停）切换为只读暂停界面与明确提示。
   - **M8–M17（后端业务、生命周期与日志）**：抽题支持 `draw_token` 幂等重放与 `expected_last_type`/`expected_last_id` `409 stale_display_state` 乐观锁；题库处于 `!pl.integrity_ok` 维护模式或目标比赛 `problems.json` 损坏时返回 HTTP `500` 拒绝抽题/单题编辑（避免覆盖引用）；`competition_session::clear` 返回 `bool` 且 `pause`/`finish`/`enddisplay`/`resume` 在落盘/清除失败时回滚内存与磁盘状态；新增 `allow_corrupt=1&return_problems=0` 允许删清损坏 `competition.json` 比赛，并在启动恢复中断的 `.deleting_*` 目录并记录归还回滚错误；会话增设 24h 绝对寿命、`stop()`/`POST /logout_all`/桌面「重置 PIN」全量吊销会话；缩小 `problem_bank_mutex` 持锁范围（主页渲染与 `RemoveDir` 移出全局锁）；提供孤立 `used` 题标记释放（`action=release_orphaned` + GUI 编辑提示）；`server.log` 增加 `[YYYY-MM-DD HH:MM:SS]` 时间戳、CR/LF 注入过滤与 10 MB × 3 轮转。
   - **M21 & CI**：`CMakeLists.txt` 编译 `/W4 /WX` 版本的 `build_updater` 并注册 `build_updater_tests`；`.github/workflows/windows-ci.yml` 扩大 `/W4 /WX` 检查至 6 个核心源模块（含 `build_updater.cpp`）。
3. **P2 清理与低风险项（L2、L4–L11）**
   - `main_page` 与列表读取增加大小写无关 GUID 去重及损坏 `list.json`/题库维护横幅；`reshow` 同步写入 `last_problem_*` 且大屏加载支持 `c.load(guid, true)` 与 `competition_owns_problem` 校验；`generate_guid` 增加 `BCryptGenRandom` 回退与目录查重；[Server/functions.cpp](file:///e:/Responder-main/Server/functions.cpp) 及比赛读写统一 Wide UTF-8 文件/目录 API；启动自动清理 `data/upload_tmp` 残留；`competition_form.html` 新建页预置 2 行队伍；修复 Notyf HTML 转义、`btn1` 满万禁用、`hasShownSessionSyncError` 复原与侧栏/顶栏导航高亮；全站响应补全 `X-Content-Type-Options: nosniff`、`X-Frame-Options: SAMEORIGIN`、`Referrer-Policy: same-origin` 与 `Content-Security-Policy`。
   - **局域网传输边界说明**：当前服务端面向局域网现场直连提供纯 HTTP 服务，`Set-Cookie` 使用 `HttpOnly; SameSite=Lax`（不设置 `; Secure` 以确保纯 HTTP 浏览器可保存会话）；若需在不可信网络或跨公网部署，应在前端部署反向代理（如 IIS / Nginx / Caddy）终止 TLS。

---

### 2.7 Issue #2「AI 重复考点审查」与独立审查 P0/P1 全量修复

1. **核心模块与桌面/网页协同**
   - [Server/ai_client.h](file:///e:/Responder-main/Server/ai_client.h) / [Server/ai_client.cpp](file:///e:/Responder-main/Server/ai_client.cpp)：采用 `WINHTTP_FLAG_ASYNC` 实现 ~50ms 级可取消外部调用（支持环境变量 `RESPONDER_AI_KEY`、任意自定义 `provider`）；设置 `WINHTTP_OPTION_REDIRECT_POLICY_NEVER` 严格拒绝 3xx 跨主机重定向（绝不转发 `Authorization` 或重放请求体）；默认拒绝非回环 `http://`（需显式 `allow_insecure_http=true`）；提供 `compute_endpoint_cache_digest` 对规范化端点计算不可逆 SHA-256 摘要（`endpoint_hash`，使用 WinHTTP URL 拆解与 Windows CNG `BCrypt`，排除 `api_key`、磁盘绝不落盘任何明文端点 URL 或密钥）；错误响应体白名单摘要抽取与 `Bearer`/`sk-` 密钥脱敏（`redact_secrets`）。
   - [Server/problem_review.h](file:///e:/Responder-main/Server/problem_review.h) / [Server/problem_review.cpp](file:///e:/Responder-main/Server/problem_review.cpp)：P0 本地确定性预筛（保留数学/代码运算符、$O(N)$ 精确去重 + 3-gram 前缀倒排索引 + SimHash 四段 16-bit 鸽笼索引，8,000 题毫秒级完成）与 P1 AI 语义标注/簇内判重；进程级 `try_begin_process_review`/`end_process_review` 实现桌面端与 Web 端及题库变更操作完全互斥；先判定 `report.ok` 再落盘 `review_YYYYMMDD_HHMMSS_mmm_seq.json`（保留最近 20 份）；`kPromptVersion=2` 双层缓存（同时绑定规范化 `provider`、不可逆 `endpoint_hash`、`model`、`send_content` 与题目内容摘要，不写入任何明文端点 URL 或密钥）及 `bank_signature` 过期告警与重叠组合并；通过 `ProblemBankService::update_tags_unlocked` 原子回写 `tags`。
   - [Server/problem_pages.cpp](file:///e:/Responder-main/Server/problem_pages.cpp) / [Server/review_dialog.h](file:///e:/Responder-main/Server/review_dialog.h) / [Server/review_dialog.cpp](file:///e:/Responder-main/Server/review_dialog.cpp) / [assets/js/problem_manage.js](file:///e:/Responder-main/assets/js/problem_manage.js)：新增 `POST /main/problems/review/cancel` 与桌面后台删题线程；删题接口强制要求非空 `hash` 且必须命中最近审查报告；修复 [assets/js/main.js](file:///e:/Responder-main/assets/js/main.js) 与 [assets/js/problem_manage.js](file:///e:/Responder-main/assets/js/problem_manage.js) 中 SweetAlert2 位置参数 `html` XSS，区分 `!report.ok` 与空结果并恢复按钮与进度条状态。
2. **题库容错、发布打包与工作区修复**
   - [Server/responder_problem.cpp](file:///e:/Responder-main/Server/responder_problem.cpp)：可选字段 `tags` 采用宽松容错解析（`null`/非字符串/空串警告跳过而不触发整库维护模式），`publish_problem_bank` 检查回滚 `MoveFileExW` 返回值并记录 `[ERROR]`。
   - [Server/problem_bank_service.cpp](file:///e:/Responder-main/Server/problem_bank_service.cpp)：`delete_problems_unlocked` 与 `run_*_unlocked` 统一检查 `is_review_active()`；`delete_problems_unlocked` 提交落盘后立即写入含转义与 `old_id->new_id` 映射的 `[AUDIT]` 日志、使用唯一 `.tmp` 文件并原子交换 `analysis/` 缓存；`run_restore_unlocked` 恢复前备份当前有效库并保留历史审查报告。
   - [publish.ps1](file:///e:/Responder-main/publish.ps1) / [.github/workflows/windows-ci.yml](file:///e:/Responder-main/.github/workflows/windows-ci.yml) / [tests/smoke_test.ps1](file:///e:/Responder-main/tests/smoke_test.ps1) / [README.md](file:///e:/Responder-main/README.md)：发布包默认附带 [data/ai.example.json](file:///e:/Responder-main/data/ai.example.json)（不包含 `data/ai.json`）；`/W4 /WX` 扩展至全部 15 个核心与 Win32 GUI 源文件；冒烟测试增加 AI 禁用/启用/401/CSRF 校验；修复工作区损坏文件 `data/problems/info_12.json` 与 `data/problems_backup/info_12.json` 并新增 `.gitignore`。

---

## 3. 实测验证记录（Build 528，Issue #2 与独立复审全量修复后实测）

| 验证项 | 执行命令 / 范围 | 实测结果 |
|---|---|---|
| MSBuild 全量清理重建 `Debug\|x64` | `msbuild "Responder by STA.slnx" /t:Rebuild /p:Configuration=Debug /p:Platform=x64 /p:PreBuildEventUseInBuild=false /m` | **通过**（`0 个警告，0 个错误`，`47.89s`） |
| MSBuild 全量清理重建 `Release\|x64` | `msbuild "Responder by STA.slnx" /t:Rebuild /p:Configuration=Release /p:Platform=x64 /p:PreBuildEventUseInBuild=false /m` | **通过**（`0 个警告，0 个错误`，`47.51s`，同步至根 `Server.exe`） |
| `/W4 /WX` 核心与 GUI 全模块检查 | 10 核心服务端（`ai_client.cpp`、`encoding.cpp`、`logging.cpp`、`template_engine.cpp`、`competition_scoring.cpp`、`problem_bank_service.cpp`、`problem_review.cpp`、`problem_pages.cpp`、`Server.cpp`、`build_updater.cpp`）+ 5 GUI 模块（`gui_controls.cpp`、`gui_theme.cpp`、`question_dialog.cpp`、`review_dialog.cpp`、`gui_main.cpp`） | **通过**（15 模块全部 0 警告 0 错误） |
| CMake + CTest 全量套件 | `cmake -B build_cmake -S . -DRESPONDER_REQUIRE_NODE_TESTS=ON && cmake --build build_cmake --config Release && ctest --test-dir build_cmake --output-on-failure -C Release` | **100% 通过（3 / 3，14.07s）**：`cpp_regression_tests`（**40** 组函数，`13.77 sec`）、`js_display_flow_tests`（`0.16 sec`）、`build_updater_tests`（`0.13 sec`） |
| JS 流程单测 | `node .\tests\display_flow_test.js` | **通过**：`All JS display flow tests passed.` |
| 产物与资产校验打包 | `powershell -ExecutionPolicy Bypass -File .\publish.ps1` | **通过**：`Responder-x64.zip` `3,036,586` bytes，解包 `4,924,893` bytes（含 `data/ai.example.json`、不含 `data/ai.json`），ZIP SHA256 `BC7C79E09E88343D65D35EC1B5BFB2BF0CF79C864E23DA711C4925B18E5E496F` |
| PE 头检验 | `.\tests\smoke_test.ps1 -ExePath .\x64\Release\Server.exe -VerifyPeOnly` | **通过**：`machine=0x8664 (x64)`, `magic=0x020B (PE32+)`, `subsystem=2 (Windows GUI)` |
| 解包 HTTP 冒烟校验 | `.\tests\smoke_test.ps1 -ExePath .\build_publish\Server.exe -AssetsDir .\build_publish\assets` | **通过**：20 个页面资产与 HTTP 全链路冒烟通过（`http://127.0.0.1:8087`） |
| 根目录发布产物 | 根目录 `Server.exe`（与 `x64\Release\Server.exe` 一致） | `1,557,504` bytes，SHA256：`3426291009B37FF58DDF8CA96E23C1B286E5A005DC4B49972FF90C0BC1EF075C` |

> 构建测试完成后，临时目录（`build_cmake`、`build_publish`、`build_ci`、`Responder-x64.zip`、`x64`、`Server\x64`、`Server\Server` 以及 `%TEMP%\responder_*`）已清理，保留根目录 `Server.exe` 与 [Server/build_updater.exe](file:///e:/Responder-main/Server/build_updater.exe) 使工作区保持可发布状态；工作区不存在 `data/ai.json` 或测试残留 `server.log`。

---

## 2.8 Issues #54–#59 落地核查与审查修复（2026-12-20）

对照 GitHub OPEN Issues `#54`–`#59` 完成全量复核与问题修复：
- **构建与工程**：修复 `Server/gui_main.cpp` `C4457`/`C2220`（`/W4 /WX` 阴影变量）；`Server/Server.vcxproj` 与 `.filters` 补齐 `problem_upload.h`、`question_editor_ids.h`；版本自增已由 `scripts/update_build.ps1` 替代原 `build_updater.cpp/.exe`；`scripts/publish.ps1` 改用 POSIX `/` 路径写入 ZIP 并校验 `assets/editor/*.html`；`.github/workflows/windows-ci.yml` 兼容 `/` 与 `\` 泄漏检测正则。
- **后端核心与安全**：
  - `Server/problem_bank_service.cpp`：孤立媒体 GC 新增 `!live_bank.integrity_ok` 保护，改为扫描主库/主备份/历史备份（走 `resolve_backup_history_dir`）内的真实单题 JSON（并归一化 `.jpeg`→`.jpg`）；`save_question_group` 锁内校验 `is_review_active()`、新增时拒绝重复 `uid`、保存前在锁内校验新增/变更媒体存在。
  - `Server/question_dialog.cpp`：编辑保存时从 `form->original` 保留 `uid`/`status`/`author`/`updated_by`/`notes`/媒体字段，允许纯图/纯音题干与纯图选项。
  - `Server/media_service.h/.cpp` & `Server/bank_package.h/.cpp`：统一 `.jpeg`→`.jpg` 归一化；`MediaUploadManager` / `PackageUploadManager` 改为每会话 `io_mutex` + `FSCTL_SET_SPARSE`、限制 `staged_` 上限、纯计数过期过滤、`total_limit_exceeded` 精确报 `413 zip_bomb_total_too_large`、导出核对真实 SHA-256、拒绝裸 `"zip"` 文件名；导出支持 `level`/`has_media`/`q` 筛选。
  - `Server/ai_client.cpp`：WinHTTP 异步回调改用堆托管 `shared_ptr<AsyncRequestContext>` 并在 `HANDLE_CLOSING` 释放（消除 2s 超时 UAF），并过滤请求头中的 CR/LF。
  - `Server/problem_pages.cpp` & `Server/problem_review.cpp` & `Server/responder_request.h/.cpp` & `Server/Server.cpp`：消除未校验类型的 `json::value()`；UTF-8 安全截断 `notes` 并校验导出参数 UTF-8；GET-only 路由不再写入 `g_registered_post_routes`；保留并适配 PR #61 `problem_authoring_handler` / `cancel_web_ai_authoring_jobs()`（`server_core::stop()` 联动取消）；`problem_list::_remove_used` 改用 `!is_drawable(entry)` 隔离草稿与 `pending_media`；`review_delete_handler` 释锁后保留运行中的审查状态；`review_dialog.cpp` 移除无效 `DWLP_MSGRESULT`、保留 `WM_QUIT`、补全 `hIcon` 与过期行提示。
- **前端与编辑器**：
  - `assets/js/editor_core.js`：`empty_media_file` 可达、解压前增加条目数/大小/总体积/重复条目防护、`.jpeg`→`.jpg` 归一化。
  - `assets/js/editor_stores.js`：`ServerApiStore` 支持分页、安全 JSON 解析与 401/403 恢复、`uploadPackageZip` 分片 `slice()`、`downloadExport`；`ZipStore` 事务 `oncomplete`/`onabort` 完整闭环并暴露内存回退提示。
  - `assets/js/editor_app.js` & `assets/css/editor.css`：新增分页 UI、难度 `0`、UTF-8 64 字节昵称截断、离线重复 UID/失败拦截与筛选导出不误清 `dirty`、离线合并检查 `saveMedia` 结果、服务端合并弹窗关闭/ESC/遮罩自动 `abortPackage` 与阻断诊断、草稿丢失确认与异步竞态序号、`paste` 作用域隔离、`clipTimer` 清理、全局弹窗灯箱代理与未引用 `blob:` 回收。
  - `assets/js/problem_manage.js` & `display_flow.js` & `display_ui.js` & `display_sync.js`：补齐 GC/AI 接口 401/403 恢复、审核音频 `#t=start,end` 片段、大屏 `.quiz-audio-bar` 放行队伍抢答键、`loadedmetadata` 后再按 `audio_start` 自动播、只读暂停禁用 `#nextinfo`/`#problemsettings`、`sendUnloadBeacon` 守卫。
- **当前测试规模**：CMake/CTest 共 **7** 组（`cpp_regression_tests` 含 `TestDraftAndMediaReview` 与 `TestIssue54To59AuditFixes`、`js_display_flow_tests` **19** 组、`js_authoring_tests`、`js_editor_core_tests`、`build_updater_tests`、`publish_tests`、`authoring_schema_tests`）；`kPromptVersion = 3`；`tests/smoke_test.ps1` 修复 `$g` 并补充新 API/GC/导出路由校验。

---

## 4. 环境、命令速查与关键避坑清单

1. **Git 同步特别提醒（无 `.git` 目录）**
   - `e:\Responder-main` 为导出目录。将变更合入你的 Git 仓库时，除新增和修改文件外，请**务必删除**仓库中已废弃的两份旧文件：
     - `Server/gui.cpp`
     - `assets/js/sweetalert.min.js`
2. **保护构建号不被意外自增**
   - `Server/Server.vcxproj` 默认开启 PreBuildEvent 更新 `Server/build.h`。手工或 CI 命令行编译时**必须传入** `/p:PreBuildEventUseInBuild=false`。
3. **CMake 与 CTest 配置要点**
   - CMake Release 模式默认会带 `/DNDEBUG`，而 Debug 模式可能匹配 Debug 运行库；为保证测试与线上一致链接 `/MD`（`MultiThreadedDLL`）并保留 `REQUIRE`/`assert` 断言检查，[CMakeLists.txt](file:///e:/Responder-main/CMakeLists.txt) 显式强制 `MultiThreadedDLL` 并从所有配置标志移除 `/DNDEBUG`；[tests/regression_tests.cpp](file:///e:/Responder-main/tests/regression_tests.cpp) 顶部配有 `#ifdef NDEBUG #error ... #endif` 编译期守卫。
   - **构建提示**：通过 MSBuild 执行全量编译时请以干净重建（`/t:Rebuild` 或首次全量编译）为准，避免误读空增量耗时；`Server\Server.vcxproj` 已改用 `"$(ProjectDir)build_updater.exe"` 以支持独立编译 `.vcxproj`。`RESPONDER_REQUIRE_NODE_TESTS` 默认为 `ON`，缺少 Node.js 会在 configure 阶段直接报错。
4. **PowerShell 5.1 与 PowerShell 7（`pwsh`）差异**
   - CI 环境使用的是 `pwsh` 7，本地 Windows 默认是 PowerShell 5.1。Windows PowerShell 5.1 中 `Invoke-WebRequest -Headers @{ Cookie = ... }` 会忽略 Cookie 且报错时吞掉响应流，已在 [tests/smoke_test.ps1](file:///e:/Responder-main/tests/smoke_test.ps1) 中通过 `-WebSession` 与 `HttpClient` 实现 `Invoke-JsonPost`，切勿回退为裸 `-Headers @{ Cookie = ... }`。
5. **一键验证命令速查（在 `VsDevCmd.bat -arch=amd64` 或 PowerShell 中运行）**

```cmd
:: 1. 编译 Debug|x64 与 Release|x64（不触发 build.h 自增）并同步根目录 Server.exe
call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\Tools\VsDevCmd.bat" -arch=amd64 -no_logo
msbuild "Responder by STA.slnx" /p:Configuration=Debug /p:Platform=x64 /p:PreBuildEventUseInBuild=false /m
msbuild "Responder by STA.slnx" /p:Configuration=Release /p:Platform=x64 /p:PreBuildEventUseInBuild=false /m
copy /Y x64\Release\Server.exe Server.exe

:: 2. CMake + CTest（包含 C++ 回归测试、Node JS 大屏流程测试与 build_updater 测试；Node 默认强制开启）
cmake -B build_cmake -S .
cmake --build build_cmake --config Release
ctest --test-dir build_cmake --output-on-failure -C Release

:: 3. 单独运行 JS 测试
node .\tests\display_flow_test.js

:: 4. 资源完整性检查与 12 MB 发布包体积校验
powershell -ExecutionPolicy Bypass -File .\publish.ps1

:: 5. PE 子系统及全量 HTTP + 自定义端口并发冒烟测试
powershell -ExecutionPolicy Bypass -File .\tests\smoke_test.ps1 -ExePath .\Server.exe -AssetsDir .\assets
powershell -ExecutionPolicy Bypass -File .\tests\smoke_test.ps1 -ExePath .\Server.exe -AssetsDir .\assets -Port 18087
```
