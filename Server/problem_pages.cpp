// problem_pages.cpp : 题库管理页面与处理器的实现。
// 本文件把原 Problems Generator 命令行工具的功能（转换 / 合并 / 查重 / 备份）
// 合并进 Server，以网页形式提供操作界面。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "responder_pages.h"
#include "responder_problem.h"
#include "problem_bank_service.h"
#include "problem_review.h"
#include "ai_client.h"
#include "functions.h"
#include "encoding.h"
#include "template_engine.h"
#include "build.h"
#include <atomic>
#include <filesystem>
#include <sstream>
#include <fstream>
#include <mutex>
#include <optional>
#include <thread>

extern problem_list pl;
extern problem_list pl_unused;

namespace
{
	const ProblemBankService g_bank_service;

	std::filesystem::path utf8_to_fs_path(const std::string& utf8)
	{
		if (utf8.empty())
			return std::filesystem::path();
		int wide_len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
		if (wide_len <= 0)
			return std::filesystem::path(utf8);
		std::wstring wide(static_cast<size_t>(wide_len), L'\0');
		MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), wide.data(), wide_len);
		return std::filesystem::path(std::move(wide));
	}

	std::string problem_stats_rows()
	{
		std::string html;
		for (const auto& r : bank_ops::collect_bank_stats(pl))
		{
			int used = r.total - r.unused - r.excluded;
			int percent = (r.total > 0) ? static_cast<int>(100.0 * r.unused / r.total) : 0;

			html += "<tr><td>" + std::string(r.name) + "</td>";
			html += "<td>" + std::to_string(r.unused) + " / " + std::to_string(r.total) + "</td>";
			html += "<td>" + std::to_string(used) + "</td><td>" + std::to_string(r.excluded) + "</td>";
			html += R"(<td><div class="progress" role="progressbar" style="height:8px;"><div class="progress-bar" style="width:)";
			html += std::to_string(percent);
			html += R"(%"></div></div></td></tr>)";
		}
		return html;
	}

	std::string problem_stats_table()
	{
		return R"(
          <table class="table table-hover">
            <thead>
              <tr>
                <th>题型</th>
                <th>剩余 / 总数</th>
                <th>已使用</th><th>暂不可抽</th>
                <th>比例</th>
              </tr>
            </thead>
            <tbody>
              )" + problem_stats_rows() + R"(
            </tbody>
          </table>)";
	}

	struct WebReviewJobState
	{
		std::string job_id;
		std::string status = "idle"; // idle | running | completed | failed
		review::ReviewProgress progress;
		std::optional<review::ProblemReviewReport> report;
		std::string error;
	};

	std::mutex g_review_op_mutex;
	std::mutex g_review_state_mutex;
	WebReviewJobState g_review_state;
	std::thread g_review_worker;
	std::atomic<bool> g_review_running{ false };
	std::atomic<unsigned long long> g_review_job_seq{ 0 };

	void join_review_worker_unlocked()
	{
		if (g_review_worker.joinable())
			g_review_worker.join();
	}

	std::string build_ai_review_section_html(const ai::AiConfig& cfg)
	{
		if (!cfg.enabled)
			return "";

		const std::string mode_badge = cfg.send_content
			? R"(<span class="badge text-bg-warning">完整模式（发送题干/答案及选项/线索与难度至外部 AI）</span>)"
			: R"(<span class="badge text-bg-success">脱敏模式（仅发送题干与答案至外部 AI，不含选项/线索）</span>)";
		const std::string model_badge = R"(<span class="badge text-bg-primary">模型：)" + html_escape(cfg.model) + R"(</span>)";

		std::string html;
		html += R"(
    <div class="row g-4 mt-1" id="aiReviewSection" data-model=")" + html_escape(cfg.model)
			+ R"(" data-endpoint=")" + html_escape(cfg.endpoint)
			+ R"(" data-send-content=")" + (cfg.send_content ? "1" : "0") + R"(">
      <div class="col-12">
        <div class="console-card">
          <div class="d-flex flex-wrap align-items-center justify-content-between gap-2 mb-3 pb-2 border-bottom">
            <div class="d-flex flex-wrap align-items-center gap-2">
              <h3 class="mb-0 border-0 pb-0" style="font-size:16px;font-weight:700;">AI 重复考点审查</h3>
              )" + model_badge + R"(
              )" + mode_badge + R"(
            </div>
            <div class="d-flex flex-wrap gap-2">
              <button type="button" class="btn btn-outline-secondary btn-sm" id="btnLoadLastReview">
                <i class="bi bi-clock-history"></i> 加载上次报告
              </button>
              <button type="button" class="btn btn-outline-danger btn-sm d-none" id="btnCancelAiReview">
                <i class="bi bi-stop-circle"></i> 取消审查
              </button>
              <button type="button" class="btn btn-primary btn-sm" id="btnStartAiReview">
                <i class="bi bi-search"></i> 开始 AI 审查
              </button>
            </div>
          </div>

          <p class="text-secondary mb-3" style="font-size:14px;">
            先执行本地确定性预筛（文本归一化 / SimHash / 3-gram），再调用已配置的 AI 接口进行语义考点标注与簇内判重。内容未变的题目自动命中本地缓存（<code>data/problems/analysis/</code>），审查过程仅输出重复告警，<strong>不会自动删除或修改任何题目内容</strong>。
          </p>

          <div id="aiReviewProgressWrap" class="mb-3 d-none">
            <div class="d-flex justify-content-between align-items-center small mb-1">
              <span id="aiReviewProgressText" class="fw-semibold text-primary">准备审查…</span>
              <span id="aiReviewProgressMeta" class="text-secondary tabular-nums"></span>
            </div>
            <div class="progress" style="height:8px;">
              <div id="aiReviewProgressBar" class="progress-bar progress-bar-striped progress-bar-animated" style="width:0%"></div>
            </div>
          </div>

          <div id="aiReviewErrorAlert" class="alert alert-warning d-none mb-3" role="alert"></div>

          <div id="aiReviewSummary" class="row g-2 mb-3 d-none"></div>

          <div id="aiReviewResults"></div>

          <div id="aiReviewDeleteBar" class="d-none mt-3 pt-3 border-top d-flex flex-wrap align-items-center justify-content-between gap-2">
            <div class="small text-secondary">
              已勾选 <strong id="aiSelectedCount" class="text-danger">0</strong> 道题目。确认删除前将自动备份当前题库至 <code>data/problems_backup/</code>，并记录全文审计日志。
            </div>
            <button type="button" class="btn btn-danger btn-sm" id="btnDeleteSelectedDuplicates" disabled>
              <i class="bi bi-trash"></i> 删除勾选题目（自动备份）
            </button>
          </div>
        </div>
      </div>
    </div>)";
		return html;
	}
}

// ==================== 题库管理页面 ====================

void problem_manage_page::init()
{
	address = "/main/problems";
	browser_title = "题库管理 - Responder";
	breadcrumb = R"(<li><a href="/main">主页</a></li><li>题库管理</li>)";
	page_title = "题库管理";

	is_request_login = true;
	is_index_page = true;
}

void problem_manage_page::generate_page(const request_context&, page_context& page)
{
	std::string stats_html;
	std::string integrity_alert;
	{
		std::lock_guard bank_lock(problem_bank_mutex);
		if (!pl.integrity_ok)
		{
			integrity_alert = R"(<div class="alert alert-danger mb-4" role="alert"><strong><i class="bi bi-exclamation-octagon-fill"></i> 题库完整性异常（维护模式）</strong>：启动或最近一次加载 <code>data/problems/problem_list.json</code> 时检测到损坏或缺失题目。为防止题库丢失，当前已禁止抽题与单题写入；请点击右侧「从备份恢复」或重新「转换题库」。</div>)";
		}
		stats_html = problem_stats_table();
	}
	const ai::AiConfig ai_cfg = ai::load_ai_config("data/ai.json");
	page.content = render_template("problems.html", {
		{ "STATS_TABLE", stats_html },
		{ "BANK_INTEGRITY_ALERT", integrity_alert },
		{ "AI_REVIEW_SECTION", build_ai_review_section_html(ai_cfg) },
		{ "BUILD_VERSION", PROGRAM_BUILD_S }
	});
}

// ==================== 题库操作处理器 ====================

void problem_manage_handler::init()
{
	address = "/main/problems";
	browser_title = "题库管理 - Responder";
	breadcrumb = R"(<li><a href="/main">主页</a></li><li>题库管理</li>)";
	page_title = "题库管理";

	is_request_login = true;
	is_index_page = true;
}

void problem_manage_handler::generate_page(const request_context& ctx, page_context& page)
{
	std::string action;
	std::string uploaded_filename;
	std::string staged_upload_path;
	bool staged_upload_ok = false;

	struct StagedUploadCleanup
	{
		std::string* path = nullptr;
		~StagedUploadCleanup()
		{
			if (path && !path->empty())
			{
				std::error_code ec;
				std::filesystem::remove(utf8_to_fs_path(*path), ec);
			}
		}
	} upload_cleanup{ &staged_upload_path };

	// action 可能来自 multipart 表单字段，也可能来自普通表单体（params 已解析两者）
	if (ctx.req_form.has_field("action"))
		action = ctx.req_form.get_field("action");
	else if (ctx.has_param("action"))
		action = ctx.get_param("action");

	if (ctx.req_form.has_file("file"))
	{
		auto file = ctx.req_form.get_file("file");
		if (!file.filename.empty())
		{
			// 只取文件名，忽略客户端可能带上的路径
			size_t slash = file.filename.find_last_of("/\\");
			uploaded_filename = (slash == std::string::npos) ? file.filename : file.filename.substr(slash + 1);

			std::error_code dir_ec;
			std::filesystem::create_directories(utf8_to_fs_path(g_bank_service.paths().upload_dir), dir_ec);
			staged_upload_path = g_bank_service.make_unique_upload_path("web");
			std::ofstream fout(utf8_to_fs_path(staged_upload_path), std::ios::binary | std::ios::trunc);
			if (fout)
			{
				if (!file.content.empty())
					fout.write(file.content.data(), static_cast<std::streamsize>(file.content.size()));
				fout.flush();
				staged_upload_ok = fout.good();
				fout.close();
				if (fout.fail())
					staged_upload_ok = false;
			}
		}
	}

	std::lock_guard bank_lock(problem_bank_mutex);

	// 显式使用局部日志流收集当次执行日志，避免劫持全局 std::cout
	std::ostringstream log;
	ProblemBankService::OperationResult op_res;
	op_res.ok = true;

	try
	{
		if (action == "convert" || action == "merge")
		{
			if (uploaded_filename.empty())
			{
				op_res.ok = false;
				op_res.title = "执行失败";
				op_res.summary = "没有收到上传的题库文件，请重新选择后再试。";
			}
			else if (!staged_upload_ok || staged_upload_path.empty())
			{
				op_res.ok = false;
				op_res.title = "执行失败";
				op_res.summary = "上传文件写入临时目录失败，请检查磁盘空间与权限。";
			}
			else if (action == "convert")
			{
				log << "上传文件：" << uploaded_filename << std::endl;
				op_res = g_bank_service.run_convert_unlocked(staged_upload_path, pl, pl_unused, log);
			}
			else
			{
				log << "上传文件：" << uploaded_filename << std::endl;
				op_res = g_bank_service.run_merge_unlocked(staged_upload_path, pl, pl_unused, log);
			}
		}
		else if (action == "dedup")
		{
			op_res = g_bank_service.run_dedup_unlocked(pl, pl_unused, log);
		}
		else if (action == "backup")
		{
			op_res = g_bank_service.run_backup_unlocked(log);
		}
		else if (action == "restore")
		{
			op_res = g_bank_service.run_restore_unlocked(pl, pl_unused, log);
		}
		else if (action == "release_orphaned")
		{
			op_res = g_bank_service.run_release_orphaned_used_unlocked(pl, pl_unused, log);
		}
		else
		{
			op_res.ok = false;
			op_res.title = "执行失败";
			op_res.summary = "无法识别的操作类型。";
		}
	}
	catch (const std::exception& e)
	{
		op_res.ok = false;
		op_res.title = "执行出错";
		op_res.summary = std::string("发生异常：") + e.what();
		log << "发生异常：" << e.what() << std::endl;
	}
	catch (...)
	{
		op_res.ok = false;
		op_res.title = "执行出错";
		op_res.summary = "发生未知异常。";
	}

	const bool ok = op_res.ok;
	const std::string& result_title = op_res.title;
	const std::string& result_summary = op_res.summary;

	std::cout << "Web problem operation: action=" << action
		<< ", status=" << (ok ? "ok" : "fail")
		<< ", summary=" << result_summary << std::endl;

	page.content = render_template("problems_result.html", {
		{ "ALERT_CLASS", ok ? "alert-success" : "alert-danger" },
		{ "ALERT_ICON", ok ? "bi-check-circle" : "bi-x-circle" },
		{ "RESULT_TITLE", html_escape(result_title) },
		{ "RESULT_SUMMARY", html_escape(result_summary) },
		{ "STATS_TABLE", problem_stats_table() },
		{ "EXEC_LOG", html_escape(log.str()) }
	});
}

// ==================== AI 审查异步路由与确认删除处理器 ====================

void cancel_web_problem_review_jobs()
{
	if (g_review_running.load(std::memory_order_acquire) || review::get_process_review_owner() == "web")
		review::request_cancel_process_review();
	std::lock_guard<std::mutex> op_lock(g_review_op_mutex);
	join_review_worker_unlocked();
	std::lock_guard<std::mutex> st_lock(g_review_state_mutex);
	g_review_state = WebReviewJobState{};
}

problem_review_handler::~problem_review_handler()
{
	cancel_web_problem_review_jobs();
}

void problem_review_handler::init()
{
	address = "/main/problems/review";
	is_request_login = true;
	is_json_api = true;
}

void problem_review_handler::set_handler(httplib::Server& svr)
{
	responder_post_request::set_handler(svr);

	svr.Get(R"(/main/problems/media/([a-f0-9]{64}\.[a-z0-9]{3,4}))", [](const httplib::Request& req, httplib::Response& res) {
		if (!auth::validate_session(get_token(req))) { res.status = 401; return; }
		const auto name = req.matches[1].str();
		const auto mime = ProblemMedia::mime(name);
		const auto dir = g_bank_service.paths().problem_dir + "media/";
		const auto path = dir + name;
		auto safe = [](const std::string& file) {
			const DWORD attrs = GetFileAttributesW(utf8_to_fs_path(file).c_str());
			return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_REPARSE_POINT);
		};
		if (mime.empty() || !safe(dir.substr(0, dir.size() - 1)) || !safe(path))
		{
			res.status = 404;
			return;
		}
		res.set_header("Cache-Control", "private, no-cache");
		res.set_header("Accept-Ranges", "bytes");
		res.set_header("X-Content-Type-Options", "nosniff");
		res.set_file_content(path, mime);
	});

	svr.Get(address, [](const httplib::Request& req, httplib::Response& res) {
		res.set_header("Cache-Control", "no-store");
		if (!auth::validate_session(get_token(req)))
		{
			const auto unauth = make_json_error("unauthorized", 401);
			res.status = unauth.status;
			res.set_content(unauth.body, unauth.content_type);
			return;
		}

		const ai::AiConfig cfg = ai::load_ai_config("data/ai.json");
		const std::string requested_job_id = req.has_param("job_id") ? req.get_param_value("job_id") : "";
		const bool load_latest = req.has_param("latest") && req.get_param_value("latest") == "1";

		WebReviewJobState snap;
		{
			std::lock_guard<std::mutex> st_lock(g_review_state_mutex);
			snap = g_review_state;
		}

		if (!requested_job_id.empty() && snap.job_id != requested_job_id)
		{
			const auto not_found = make_json_error("job_not_found", 404);
			res.status = not_found.status;
			res.set_content(not_found.body, not_found.content_type);
			return;
		}

		if (!cfg.enabled && snap.status == "idle")
		{
			const auto disabled = make_json_error("ai_review_disabled", 403);
			res.status = disabled.status;
			res.set_content(disabled.body, disabled.content_type);
			return;
		}

		if (snap.status == "idle" && load_latest)
		{
			std::optional<review::ProblemReviewReport> latest;
			{
				std::lock_guard<std::mutex> bank_lock(problem_bank_mutex);
				latest = review::load_latest_review_report(g_bank_service.paths(), &pl);
			}
			if (latest.has_value())
			{
				snap.status = latest->cancelled ? "failed" : (latest->ok ? "completed" : "failed");
				snap.error = latest->ai_error;
				snap.report = std::move(latest);
			}
		}

		nlohmann::json payload = {
			{ "job_id", snap.job_id },
			{ "status", snap.status },
			{ "phase", snap.progress.phase },
			{ "message", snap.progress.message },
			{ "processed", snap.progress.processed },
			{ "total", snap.progress.total },
			{ "cached_hits", snap.progress.cached_hits },
			{ "newly_analyzed", snap.progress.newly_analyzed },
			{ "failed_batches", snap.progress.failed_batches },
			{ "process_busy", review::is_process_review_running() },
			{ "active_owner", review::get_process_review_owner() },
			{ "error", snap.error }
		};
		if (snap.report.has_value())
			payload["report"] = review::report_to_json(*snap.report);

		const auto ok_resp = make_json_ok(payload, 200);
		res.status = ok_resp.status;
		res.set_content(ok_resp.body, ok_resp.content_type);
	});
}

http_response_data problem_review_handler::generate_http_response(const request_context&)
{
	std::lock_guard<std::mutex> op_lock(g_review_op_mutex);

	const ai::AiConfig cfg = ai::load_ai_config("data/ai.json");
	if (!cfg.enabled)
		return make_json_error("ai_review_disabled", 403);
	if (!cfg.config_error.empty())
		return make_json_error(cfg.config_error, 400);

	if (g_review_running.load(std::memory_order_acquire))
	{
		std::lock_guard<std::mutex> st_lock(g_review_state_mutex);
		return make_json_ok({
			{ "job_id", g_review_state.job_id },
			{ "status", "running" },
			{ "already_running", true }
		}, 200);
	}

	join_review_worker_unlocked();

	int total_count = 0;
	bool integrity_ok = true;
	{
		std::lock_guard<std::mutex> bank_lock(problem_bank_mutex);
		integrity_ok = pl.integrity_ok;
		total_count = bank_ops::total_problem_count(pl);
	}
	if (!integrity_ok)
		return make_json_error("bank_corrupted", 409);

	std::string active_owner;
	if (!review::try_begin_process_review("web", active_owner))
	{
		return make_json_error("review_in_progress", 409, {
			{ "active_owner", active_owner }
		});
	}

	const unsigned long long seq = g_review_job_seq.fetch_add(1, std::memory_order_relaxed) + 1;
	const std::string job_id = "rev_" + std::to_string(seq) + "_" + generate_random_token(8, "0123456789abcdef");

	{
		std::lock_guard<std::mutex> st_lock(g_review_state_mutex);
		g_review_state.job_id = job_id;
		g_review_state.status = "running";
		g_review_state.progress = review::ReviewProgress{
			"snapshot", "正在初始化审查任务…", 0, total_count, 0, 0, 0
		};
		g_review_state.report.reset();
		g_review_state.error.clear();
	}

	g_review_running.store(true, std::memory_order_release);

	try
	{
		g_review_worker = std::thread([cfg, job_id]() {
			struct RunningReset
			{
				~RunningReset()
				{
					g_review_running.store(false, std::memory_order_release);
					review::end_process_review();
				}
			} guard;

			try
			{
				auto on_progress = [job_id](const review::ReviewProgress& p) {
					std::lock_guard<std::mutex> st_lock(g_review_state_mutex);
					if (g_review_state.job_id == job_id)
						g_review_state.progress = p;
				};
				review::ProblemReviewReport rep = review::run_problem_review(
					cfg, g_bank_service.paths(), pl, &pl_unused, &review::process_review_cancel_token(), on_progress, &std::cout);

				std::lock_guard<std::mutex> st_lock(g_review_state_mutex);
				if (g_review_state.job_id == job_id)
				{
					g_review_state.status = (!rep.cancelled && rep.ok) ? "completed" : "failed";
					g_review_state.error = rep.ai_error;
					g_review_state.report = std::move(rep);
				}
			}
			catch (const std::exception& e)
			{
				std::lock_guard<std::mutex> st_lock(g_review_state_mutex);
				if (g_review_state.job_id == job_id)
				{
					g_review_state.status = "failed";
					g_review_state.error = std::string("审查线程异常：") + e.what();
				}
			}
			catch (...)
			{
				std::lock_guard<std::mutex> st_lock(g_review_state_mutex);
				if (g_review_state.job_id == job_id)
				{
					g_review_state.status = "failed";
					g_review_state.error = "审查线程发生未知异常。";
				}
			}
		});
	}
	catch (const std::exception& e)
	{
		g_review_running.store(false, std::memory_order_release);
		review::end_process_review();
		std::lock_guard<std::mutex> st_lock(g_review_state_mutex);
		g_review_state.status = "failed";
		g_review_state.error = e.what();
		return make_json_error("failed_to_start_review", 500);
	}

	return make_json_ok({
		{ "job_id", job_id },
		{ "status", "running" },
		{ "total", total_count }
	}, 202);
}

void problem_review_cancel_handler::init()
{
	address = "/main/problems/review/cancel";
	is_request_login = true;
	is_json_api = true;
}

http_response_data problem_review_cancel_handler::generate_http_response(const request_context&)
{
	const ai::AiConfig cfg = ai::load_ai_config("data/ai.json");
	if (!cfg.enabled)
		return make_json_error("ai_review_disabled", 403);

	std::string active_job_id;
	{
		std::lock_guard<std::mutex> st_lock(g_review_state_mutex);
		active_job_id = g_review_state.job_id;
	}

	const bool web_busy = g_review_running.load(std::memory_order_acquire);
	const std::string owner = review::get_process_review_owner();
	if (!web_busy && owner == "desktop")
		return make_json_error("review_owned_by_desktop", 409);

	if (!web_busy && owner.empty())
	{
		return make_json_ok({
			{ "cancelling", false },
			{ "status", "idle" }
		}, 200);
	}

	review::request_cancel_process_review();
	return make_json_ok({
		{ "cancelling", true },
		{ "job_id", active_job_id }
	}, 200);
}

void problem_review_delete_handler::init()
{
	address = "/main/problems/review/delete";
	is_request_login = true;
	is_json_api = true;
}

http_response_data problem_review_delete_handler::generate_http_response(const request_context& ctx)
{
	const ai::AiConfig cfg = ai::load_ai_config("data/ai.json");
	if (!cfg.enabled)
		return make_json_error("ai_review_disabled", 403);

	if (g_review_running.load(std::memory_order_acquire) || review::is_process_review_running())
		return make_json_error("review_in_progress", 409);

	const std::string items_raw = ctx.get_param("items");
	if (items_raw.empty())
		return make_json_error("未提交待删除题目列表。", 400);

	json parsed = json::parse(items_raw, nullptr, false);
	if (!parsed.is_array() || parsed.empty())
		return make_json_error("待删除题目列表格式无效或为空。", 400);

	std::vector<ProblemDeleteTarget> targets;
	targets.reserve(parsed.size());
	std::map<std::pair<int, int>, std::string> dedup_targets;
	for (const auto& entry : parsed)
	{
		if (!entry.is_object()
			|| !entry.contains("type") || !entry["type"].is_number_integer()
			|| !entry.contains("id") || !entry["id"].is_number_integer())
		{
			return make_json_error("待删除题目条目缺少有效 type/id。", 400);
		}
		ProblemDeleteTarget t;
		t.type = entry["type"].get<int>();
		t.id = entry["id"].get<int>();
		if (entry.contains("hash") && entry["hash"].is_string())
			t.expected_hash = entry["hash"].get<std::string>();
		if (t.expected_hash.empty())
			return make_json_error("missing_item_hash", 400);

		const auto key = std::make_pair(t.type, t.id);
		auto it = dedup_targets.find(key);
		if (it == dedup_targets.end())
		{
			dedup_targets.emplace(key, t.expected_hash);
			targets.push_back(std::move(t));
		}
		else if (it->second != t.expected_hash)
		{
			return make_json_error("同一题目的校验摘要冲突，请重新加载审查报告。", 400);
		}
	}

	std::optional<review::ProblemReviewReport> active_report;
	{
		std::lock_guard<std::mutex> st_lock(g_review_state_mutex);
		if (g_review_state.report.has_value())
			active_report = g_review_state.report;
	}
	if (!active_report.has_value())
		active_report = review::load_latest_review_report(g_bank_service.paths());
	if (!active_report.has_value())
		return make_json_error("report_required", 409);

	std::map<std::pair<int, int>, std::vector<std::string>> report_hashes;
	for (const auto& g : active_report->groups)
	{
		for (const auto& it : g.items)
			report_hashes[std::make_pair(it.type, it.id)].push_back(it.hash);
	}
	for (const auto& t : targets)
	{
		auto it = report_hashes.find(std::make_pair(t.type, t.id));
		if (it == report_hashes.end())
			return make_json_error("item_not_in_report", 409);
		const bool hash_matched = std::find(it->second.begin(), it->second.end(), t.expected_hash) != it->second.end();
		if (!hash_matched)
			return make_json_error("item_not_in_report", 409);
	}

	std::ostringstream log;
	ProblemBankService::OperationResult op_res;
	json stats_json = json::array();
	const std::string actor = std::string("web (ip=") + (ctx.remote_addr.empty() ? "unknown" : ctx.remote_addr) + ")";

	{
		std::lock_guard<std::mutex> bank_lock(problem_bank_mutex);
		op_res = g_bank_service.delete_problems_unlocked(targets, actor, pl, pl_unused, log, true);
		for (const auto& s : bank_ops::collect_bank_stats(pl))
		{
			stats_json.push_back({
				{ "name", s.name },
				{ "total", s.total },
				{ "unused", s.unused }
			});
		}
	}

	if (!op_res.ok)
	{
		const int http_status = (op_res.title == "禁止执行" || op_res.title == "执行取消") ? 409 : 500;
		return make_json_error(op_res.summary, http_status, {
			{ "title", op_res.title },
			{ "log", log.str() }
		});
	}

	{
		std::lock_guard<std::mutex> st_lock(g_review_state_mutex);
		g_review_state.status = "idle";
		g_review_state.report.reset();
	}

	return make_json_ok({
		{ "summary", op_res.summary },
		{ "deleted_count", op_res.before_count - op_res.after_count },
		{ "before_count", op_res.before_count },
		{ "after_count", op_res.after_count },
		{ "log", log.str() },
		{ "stats", stats_json }
	}, 200);
}
