// problem_pages.cpp : 题库管理页面与处理器的实现。
// 本文件把原 Problems Generator 命令行工具的功能（转换 / 合并 / 查重 / 备份）
// 合并进 Server，以网页形式提供操作界面。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "responder_pages.h"
#include "responder_problem.h"
#include "problem_bank_service.h"
#include "media_service.h"
#include "bank_package.h"
#include "problem_review.h"
#include "ai_client.h"
#include "functions.h"
#include "encoding.h"
#include "template_engine.h"
#include "build.h"
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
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

	json collect_bank_stats_json(const problem_list& bank)
	{
		json stats_json = json::array();
		for (const auto& s : bank_ops::collect_bank_stats(bank))
		{
			stats_json.push_back({
				{ "name", s.name },
				{ "total", s.total },
				{ "unused", s.unused },
				{ "draft", s.draft },
				{ "missing_media", s.missing_media },
				{ "unused_missing_media", s.unused_missing_media }
			});
		}
		return stats_json;
	}

	std::string problem_stats_rows()
	{
		std::string html;
		for (const auto& r : bank_ops::collect_bank_stats(pl))
		{
			int used = r.total - r.unused - r.draft - r.unused_missing_media;
			if (used < 0) used = 0;
			int percent = (r.total > 0) ? static_cast<int>(100.0 * r.unused / r.total) : 0;

			html += "<tr><td>" + std::string(r.name) + "</td>";
			html += "<td>" + std::to_string(r.unused) + " / " + std::to_string(r.total);
			if (r.draft > 0)
				html += " <span class=\"badge bg-secondary-subtle text-secondary ms-1\">草稿 " + std::to_string(r.draft) + "</span>";
			if (r.missing_media > 0)
				html += " <span class=\"badge bg-danger-subtle text-danger ms-1\">缺媒体 " + std::to_string(r.missing_media) + "</span>";
			html += "</td>";
			html += "<td>" + std::to_string(used) + "</td>";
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
                <th>已使用</th>
                <th>比例</th>
              </tr>
            </thead>
            <tbody id="problemStatsTableBody">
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
	bool has_media = false;
	{
		std::lock_guard bank_lock(problem_bank_mutex);
		if (!pl.integrity_ok)
		{
			integrity_alert = R"(<div class="alert alert-danger mb-4" role="alert"><strong><i class="bi bi-exclamation-octagon-fill"></i> 题库完整性异常（维护模式）</strong>：启动或最近一次加载 <code>data/problems/problem_list.json</code> 时检测到损坏或缺失题目。为防止题库丢失，当前已禁止抽题与单题写入；请点击右侧「从备份恢复」或重新「转换题库」。</div>)";
		}
		int total_missing_media = 0;
		for (const auto& s : bank_ops::collect_bank_stats(pl))
			total_missing_media += s.missing_media;
		if (total_missing_media > 0)
		{
			integrity_alert += R"(<div class="alert alert-warning mb-4" role="alert"><strong><i class="bi bi-exclamation-triangle-fill"></i> 检测到 )"
				+ std::to_string(total_missing_media)
				+ R"( 道题目引用了缺失的媒体文件</strong>：相关题目已从可用题量与比赛抽题池中排除，不会消耗空白题位。请检查 <code>data/problems/media/</code>、从备份恢复，或在下方工作台重新上传/替换对应媒体。</div>)";
		}
		stats_html = problem_stats_table();
		has_media = bank_ops::has_media_questions(pl);
	}
	const ai::AiConfig ai_cfg = ai::load_ai_config("data/ai.json");
	page.content = render_template("problems.html", {
		{ "STATS_TABLE", stats_html },
		{ "BANK_INTEGRITY_ALERT", integrity_alert },
		{ "BANK_HAS_MEDIA", has_media ? "1" : "0" },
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
		stats_json = collect_bank_stats_json(pl);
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
		if (g_review_state.status != "running")
		{
			g_review_state.status = "idle";
			g_review_state.report.reset();
		}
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

namespace
{
	media::MediaUploadManager g_media_upload_manager;

	void send_http_response_data(httplib::Response& res, const http_response_data& resp)
	{
		for (const auto& h : resp.headers)
			res.set_header(h.first, h.second);
		res.status = resp.status;
		res.set_content(resp.body, resp.content_type);
	}

	bool require_json_api_auth_post(const httplib::Request& req, httplib::Response& res, const char* route_label)
	{
		if (!auth::is_same_origin_post_request(req))
		{
			std::cout << "[Auth] Blocked cross-origin POST to " << route_label << " from " << req.remote_addr << std::endl;
			send_http_response_data(res, make_json_error("csrf_forbidden", 403));
			return false;
		}
		if (!auth::validate_session(get_token(req)))
		{
			send_http_response_data(res, make_json_error("unauthorized", 401));
			return false;
		}
		return true;
	}

	std::string generate_uuid_v4_lower()
	{
		std::array<unsigned char, 16> bytes{};
		if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
			return "";
		bytes[6] = static_cast<unsigned char>((bytes[6] & 0x0Fu) | 0x40u);
		bytes[8] = static_cast<unsigned char>((bytes[8] & 0x3Fu) | 0x80u);
		static constexpr char kHex[] = "0123456789abcdef";
		std::string out;
		out.reserve(36);
		for (size_t i = 0; i < bytes.size(); ++i)
		{
			if (i == 4 || i == 6 || i == 8 || i == 10)
				out.push_back('-');
			out.push_back(kHex[(bytes[i] >> 4) & 0x0Fu]);
			out.push_back(kHex[bytes[i] & 0x0Fu]);
		}
		return out;
	}

	std::string trim_copy_utf8(const std::string& s)
	{
		size_t start = 0;
		while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n'))
			++start;
		size_t end = s.size();
		while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n'))
			--end;
		return s.substr(start, end - start);
	}

	std::string ascii_lower_copy(std::string s)
	{
		for (char& ch : s)
		{
			if (ch >= 'A' && ch <= 'Z')
				ch = static_cast<char>(ch - 'A' + 'a');
		}
		return s;
	}

	bool has_non_ws_text(const std::string& s)
	{
		for (unsigned char ch : s)
		{
			if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n')
				return true;
		}
		return false;
	}

	bool parse_strict_int_param(const std::string& raw, int& out)
	{
		if (raw.empty())
			return false;
		size_t idx = 0;
		if (raw[0] == '-')
			return false;
		long long v = 0;
		for (; idx < raw.size(); ++idx)
		{
			if (raw[idx] < '0' || raw[idx] > '9')
				return false;
			v = v * 10 + (raw[idx] - '0');
			if (v > (std::numeric_limits<int>::max)())
				return false;
		}
		out = static_cast<int>(v);
		return true;
	}

	std::string json_string_or_empty(const json& obj, const char* key, const std::string& def = std::string())
	{
		if (!obj.is_object()) return def;
		auto it = obj.find(key);
		if (it == obj.end() || !it->is_string()) return def;
		return it->get<std::string>();
	}

	bool json_bool_or(const json& obj, const char* key, bool def)
	{
		if (!obj.is_object()) return def;
		auto it = obj.find(key);
		if (it == obj.end() || !it->is_boolean()) return def;
		return it->get<bool>();
	}

	bool json_try_int(const json& obj, const char* key, int def, int& out_val)
	{
		out_val = def;
		if (!obj.is_object()) return false;
		auto it = obj.find(key);
		if (it == obj.end() || it->is_null()) return true;
		if (!it->is_number_integer() || it->is_boolean()) return false;
		const int64_t v = it->get<int64_t>();
		if (v < (std::numeric_limits<int>::min)() || v > (std::numeric_limits<int>::max)()) return false;
		out_val = static_cast<int>(v);
		return true;
	}

	std::string truncate_utf8_safe(std::string s, size_t max_bytes)
	{
		if (s.size() <= max_bytes)
			return s;
		size_t cut = max_bytes;
		while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0u) == 0x80u)
			--cut;
		s.resize(cut);
		return s;
	}

	bool record_has_media(const ProblemRecord& rec)
	{
		return !rec.image.empty() || !rec.audio.empty() || has_any_option_image(rec.option_images);
	}

	json make_media_store_json(const media::MediaStoreResult& r)
	{
		return {
			{ "filename", r.filename },
			{ "sha256", r.sha256 },
			{ "ext", r.ext },
			{ "mime_type", r.mime_type },
			{ "size", r.size },
			{ "deduplicated", r.deduplicated },
			{ "url", "/main/problems/media/" + r.filename }
		};
	}

	json problem_record_to_json(const ProblemRecord& rec, int used)
	{
		json obj;
		obj["type"] = rec.type;
		obj["id"] = rec.id;
		obj["uid"] = rec.uid;
		obj["status"] = effective_problem_status(rec.status);
		if (!rec.meta.source.empty())
			obj["source"] = rec.meta.source;
		if (!rec.meta.pending_media.empty())
			obj["pending_media"] = rec.meta.pending_media;
		obj["level"] = rec.level;
		obj["content"] = rec.stem;
		obj["answer"] = rec.answer;
		obj["lines"] = rec.lines;
		if (rec.type == 0)
		{
			obj["options"] = rec.lines;
			obj["option_images"] = rec.option_images;
		}
		else if (rec.type == 2)
		{
			obj["info"] = rec.lines;
		}
		obj["tags"] = rec.tags;
		obj["author"] = rec.author;
		obj["updated_by"] = rec.updated_by;
		obj["notes"] = rec.notes;
		obj["image"] = rec.image;
		obj["audio"] = rec.audio;
		obj["audio_start"] = rec.audio_start;
		obj["audio_end"] = rec.audio_end;
		obj["used"] = (used != 0);
		obj["has_media"] = record_has_media(rec);
		json missing_media_json = json::array();
		{
			const std::string& pdir = g_bank_service.paths().problem_dir;
			std::vector<std::string> checked;
			auto check_ref = [&](const std::string& ref) {
				if (ref.empty()) return;
				const std::string norm = media::normalize_media_filename(ref);
				if (std::find(checked.begin(), checked.end(), norm) != checked.end()) return;
				checked.push_back(norm);
				if (!media::media_file_exists(pdir, ref))
					missing_media_json.push_back(norm);
			};
			check_ref(rec.image);
			check_ref(rec.audio);
			if (rec.type == 0)
			{
				for (const auto& oi : rec.option_images)
					check_ref(oi);
			}
		}
		obj["media_missing"] = !missing_media_json.empty();
		obj["missing_media"] = missing_media_json;
		obj["content_hash"] = bank_ops::compute_problem_content_hash(rec);
		obj["revision_hash"] = bank_ops::compute_problem_revision_hash(rec);
		return obj;
	}

	bool find_problem_record_unlocked(const problem_list& bank, int type, int id, ProblemRecord& out_rec, int& out_used)
	{
		if (id <= 0)
			return false;
		if (type == 0)
		{
			const size_t idx = bank_ops::find_problem_entry_index(bank.choice_problems, id);
			if (idx == std::string::npos) return false;
			out_rec = bank_ops::to_record(0, bank.choice_problems[idx].first);
			out_used = bank.choice_problems[idx].second;
			return true;
		}
		if (type == 1)
		{
			const size_t idx = bank_ops::find_problem_entry_index(bank.completion_problems, id);
			if (idx == std::string::npos) return false;
			out_rec = bank_ops::to_record(1, bank.completion_problems[idx].first);
			out_used = bank.completion_problems[idx].second;
			return true;
		}
		if (type == 2)
		{
			const size_t idx = bank_ops::find_problem_entry_index(bank.info_problems, id);
			if (idx == std::string::npos) return false;
			out_rec = bank_ops::to_record(2, bank.info_problems[idx].first);
			out_used = bank.info_problems[idx].second;
			return true;
		}
		return false;
	}

	bool parse_string_field_checked(const json& body, const char* key, size_t max_bytes, bool allow_newlines, std::string& out, std::string& out_error)
	{
		out.clear();
		if (!body.contains(key) || body[key].is_null())
			return true;
		if (!body[key].is_string())
		{
			out_error = std::string("invalid_") + key;
			return false;
		}
		std::string val = body[key].get<std::string>();
		if (!is_valid_utf8(val))
		{
			out_error = std::string("invalid_utf8_") + key;
			return false;
		}
		if (!allow_newlines)
		{
			std::string cleaned;
			cleaned.reserve(val.size());
			for (unsigned char ch : val)
			{
				if (ch < 0x20 || ch == 0x7F)
					continue;
				cleaned.push_back(static_cast<char>(ch));
			}
			val = trim_copy_utf8(cleaned);
		}
		if (val.size() > max_bytes)
		{
			out_error = std::string("field_too_long_") + key;
			return false;
		}
		out = std::move(val);
		return true;
	}

	bool parse_problem_draft_json(
		const json& body,
		bool require_id,
		const std::string& problem_dir,
		ProblemRecord& out,
		std::string& out_error)
	{
		out = ProblemRecord{};
		if (!body.is_object())
		{
			out_error = "invalid_json";
			return false;
		}
		if (!body.contains("type") || !body["type"].is_number_integer() || body["type"].is_boolean())
		{
			out_error = "invalid_type";
			return false;
		}
		out.type = body["type"].get<int>();
		if (out.type < 0 || out.type > 2)
		{
			out_error = "invalid_type";
			return false;
		}
		if (require_id)
		{
			if (!body.contains("id") || !body["id"].is_number_integer() || body["id"].is_boolean())
			{
				out_error = "invalid_id";
				return false;
			}
			out.id = body["id"].get<int>();
			if (out.id <= 0)
			{
				out_error = "invalid_id";
				return false;
			}
		}

		out.level = 1;
		if (body.contains("level") && !body["level"].is_null())
		{
			if (!body["level"].is_number_integer() || body["level"].is_boolean())
			{
				out_error = "invalid_level";
				return false;
			}
			out.level = body["level"].get<int>();
		}
		else if (body.contains("complexity") && !body["complexity"].is_null())
		{
			if (!body["complexity"].is_number_integer() || body["complexity"].is_boolean())
			{
				out_error = "invalid_level";
				return false;
			}
			out.level = body["complexity"].get<int>();
		}
		if (out.level < 0 || out.level > 3)
		{
			out_error = "invalid_level";
			return false;
		}

		if (!parse_string_field_checked(body, "content", 16384, true, out.stem, out_error))
			return false;
		if (!parse_string_field_checked(body, "answer", 4096, true, out.answer, out_error))
			return false;
		if (!has_non_ws_text(out.answer))
		{
			out_error = "empty_answer";
			return false;
		}

		std::string raw_status;
		if (!parse_string_field_checked(body, "status", 16, false, raw_status, out_error))
			return false;
		if (!is_problem_status_valid(raw_status))
		{
			out_error = "invalid_status";
			return false;
		}
		out.status = effective_problem_status(raw_status);

		if (!parse_string_field_checked(body, "uid", 64, false, out.uid, out_error))
			return false;
		if (!parse_string_field_checked(body, "author", 64, false, out.author, out_error))
			return false;
		if (!parse_string_field_checked(body, "updated_by", 64, false, out.updated_by, out_error))
			return false;
		if (!parse_string_field_checked(body, "notes", 8192, true, out.notes, out_error))
			return false;

		if (!parse_string_field_checked(body, "image", 128, false, out.image, out_error))
			return false;
		if (!out.image.empty())
		{
			if (!media::is_valid_media_filename(out.image) || !media::is_image_extension(out.image))
			{
				out_error = "invalid_image_filename";
				return false;
			}
			out.image = media::normalize_media_filename(out.image);
			if (!media::media_file_exists(problem_dir, out.image))
			{
				out_error = "media_file_not_found";
				return false;
			}
		}

		if (!parse_string_field_checked(body, "audio", 128, false, out.audio, out_error))
			return false;
		if (!out.audio.empty())
		{
			if (!media::is_valid_media_filename(out.audio) || !media::is_audio_extension(out.audio))
			{
				out_error = "invalid_audio_filename";
				return false;
			}
			if (!media::media_file_exists(problem_dir, out.audio))
			{
				out_error = "media_file_not_found";
				return false;
			}
		}

		auto parse_time_field = [&](const char* key, double& dst) -> bool {
			dst = 0.0;
			if (!body.contains(key) || body[key].is_null())
				return true;
			if (!body[key].is_number() || body[key].is_boolean())
			{
				out_error = std::string("invalid_") + key;
				return false;
			}
			const double v = body[key].get<double>();
			if (!std::isfinite(v) || v < 0.0 || v > 86400.0)
			{
				out_error = std::string("invalid_") + key;
				return false;
			}
			dst = v;
			return true;
		};
		if (!parse_time_field("audio_start", out.audio_start) || !parse_time_field("audio_end", out.audio_end))
			return false;
		if (out.audio_end > 0.0 && out.audio_end <= out.audio_start)
		{
			out_error = "invalid_audio_clip_range";
			return false;
		}

		if (body.contains("tags") && !body["tags"].is_null())
		{
			if (!body["tags"].is_array() || body["tags"].size() > 16)
			{
				out_error = "invalid_tags";
				return false;
			}
			for (const auto& t : body["tags"])
			{
				if (!t.is_string())
				{
					out_error = "invalid_tags";
					return false;
				}
				std::string cleaned = trim_copy_utf8(t.get<std::string>());
				if (!is_valid_utf8(cleaned) || cleaned.empty() || cleaned.size() > 64)
				{
					out_error = "invalid_tags";
					return false;
				}
				if (std::find(out.tags.begin(), out.tags.end(), cleaned) == out.tags.end())
					out.tags.push_back(std::move(cleaned));
			}
		}

		if (!has_non_ws_text(out.stem) && out.image.empty() && out.audio.empty())
		{
			out_error = "empty_content";
			return false;
		}

		if (out.type == 0)
		{
			if (body.contains("option_images") && !body["option_images"].is_null())
			{
				const json& imgs = body["option_images"];
				if (!imgs.is_array() || imgs.size() != 4)
				{
					out_error = "invalid_option_images";
					return false;
				}
				for (size_t i = 0; i < 4; ++i)
				{
					if (imgs[i].is_null())
						continue;
					if (!imgs[i].is_string())
					{
						out_error = "invalid_option_images";
						return false;
					}
					const std::string val = imgs[i].get<std::string>();
					if (val.empty())
						continue;
					if (!media::is_valid_media_filename(val) || !media::is_image_extension(val))
					{
						out_error = "invalid_option_image_filename";
						return false;
					}
					const std::string canon_opt = media::normalize_media_filename(val);
					if (!media::media_file_exists(problem_dir, canon_opt))
					{
						out_error = "media_file_not_found";
						return false;
					}
					out.option_images[i] = canon_opt;
				}
			}
			const char* opts_key = body.contains("options") ? "options" : (body.contains("lines") ? "lines" : nullptr);
			if (!opts_key || !body[opts_key].is_array() || body[opts_key].size() != 4)
			{
				out_error = "invalid_options";
				return false;
			}
			out.lines.reserve(4);
			for (size_t i = 0; i < 4; ++i)
			{
				if (!body[opts_key][i].is_string())
				{
					out_error = "invalid_options";
					return false;
				}
				const std::string val = body[opts_key][i].get<std::string>();
				if (!is_valid_utf8(val) || val.size() > 4096)
				{
					out_error = "invalid_options";
					return false;
				}
				if (!has_non_ws_text(val) && out.option_images[i].empty())
				{
					out_error = "empty_option";
					return false;
				}
				out.lines.push_back(val);
			}
		}
		else if (out.type == 2)
		{
			const char* info_key = body.contains("info") ? "info" : (body.contains("lines") ? "lines" : nullptr);
			if (!info_key || !body[info_key].is_array() || body[info_key].size() != 4)
			{
				out_error = "invalid_info";
				return false;
			}
			out.lines.reserve(4);
			for (size_t i = 0; i < 4; ++i)
			{
				if (!body[info_key][i].is_string())
				{
					out_error = "invalid_info";
					return false;
				}
				const std::string val = body[info_key][i].get<std::string>();
				if (!is_valid_utf8(val) || val.size() > 4096 || !has_non_ws_text(val))
				{
					out_error = "invalid_info";
					return false;
				}
				out.lines.push_back(val);
			}
		}

		return true;
	}

	bool matches_search_query(const ProblemRecord& rec, const std::string& q_lower)
	{
		if (q_lower.empty())
			return true;
		auto contains_ci = [&](const std::string& s) {
			return ascii_lower_copy(s).find(q_lower) != std::string::npos;
		};
		if (std::to_string(rec.id).find(q_lower) != std::string::npos) return true;
		if (!rec.uid.empty() && contains_ci(rec.uid)) return true;
		if (contains_ci(rec.stem) || contains_ci(rec.answer)) return true;
		if (contains_ci(rec.author) || contains_ci(rec.updated_by) || contains_ci(rec.notes)) return true;
		for (const auto& line : rec.lines)
		{
			if (contains_ci(line)) return true;
		}
		for (const auto& tag : rec.tags)
		{
			if (contains_ci(tag)) return true;
		}
		return false;
	}
}

void problem_media_get_handler::set_handler(httplib::Server& svr)
{
	svr.Get(R"(/main/problems/media/([^/]+))", [](const httplib::Request& req, httplib::Response& res) {
		if (!auth::validate_session(get_token(req)))
		{
			res.set_header("Cache-Control", "no-store");
			send_http_response_data(res, make_json_error("unauthorized", 401));
			return;
		}
		if (req.matches.size() < 2)
		{
			send_http_response_data(res, make_json_error("invalid_media_filename", 400));
			return;
		}
		const std::string filename = req.matches[1].str();
		if (!media::is_valid_media_filename(filename))
		{
			send_http_response_data(res, make_json_error("invalid_media_filename", 400));
			return;
		}
		const std::filesystem::path full_path = media::resolve_media_path(g_bank_service.paths().problem_dir, filename);
		std::error_code ec;
		if (full_path.empty() || !std::filesystem::is_regular_file(full_path, ec) || ec)
		{
			send_http_response_data(res, make_json_error("media_not_found", 404));
			return;
		}
		const uint64_t fsize = std::filesystem::file_size(full_path, ec);
		if (ec)
		{
			send_http_response_data(res, make_json_error("media_stat_failed", 500));
			return;
		}

		const std::string mime = media::mime_type_for_extension(filename);
		res.set_header("Accept-Ranges", "bytes");
		res.set_header("X-Content-Type-Options", "nosniff");
		res.set_header("Cache-Control", "private, max-age=31536000, immutable");
		res.set_content_provider(
			static_cast<size_t>(fsize),
			mime,
			[full_path](size_t offset, size_t length, httplib::DataSink& sink) -> bool {
				std::ifstream in(full_path, std::ios::binary);
				if (!in.is_open())
					return false;
				in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
				if (!in.good())
					return false;
				std::vector<char> buf(64u * 1024u);
				size_t remaining = length;
				while (remaining > 0)
				{
					const size_t to_read = (std::min)(remaining, buf.size());
					in.read(buf.data(), static_cast<std::streamsize>(to_read));
					const std::streamsize got = in.gcount();
					if (got <= 0)
						return false;
					if (!sink.write(buf.data(), static_cast<size_t>(got)))
						return false;
					remaining -= static_cast<size_t>(got);
				}
				return true;
			});
	});
}

void problem_media_upload_handler::set_handler(httplib::Server& svr)
{
	const std::string address = "/main/problems/media/upload";
	responder_http::register_json_api_route(address);
	svr.Post(address, [address](const httplib::Request& req, httplib::Response& res) {
		if (!require_json_api_auth_post(req, res, address.c_str()))
			return;
		if (!req.is_multipart_form_data() || !req.form.has_file("file"))
		{
			send_http_response_data(res, make_json_error("missing_file", 400));
			return;
		}
		const auto file = req.form.get_file("file");
		std::string expected_sha256;
		if (req.form.has_field("sha256"))
			expected_sha256 = trim_copy_utf8(req.form.get_field("sha256"));

		const media::MediaStoreResult stored = media::store_media_bytes(
			g_bank_service.paths().problem_dir,
			reinterpret_cast<const uint8_t*>(file.content.data()),
			file.content.size(),
			file.filename,
			file.content_type,
			expected_sha256);
		if (!stored.ok)
		{
			send_http_response_data(res, make_json_error(stored.error, stored.http_status));
			return;
		}
		send_http_response_data(res, make_json_ok(make_media_store_json(stored), 200));
	});
}

void problem_media_upload_init_handler::set_handler(httplib::Server& svr)
{
	const std::string address = "/main/problems/media/upload/init";
	responder_http::register_json_api_route(address);
	svr.Post(address, [address](const httplib::Request& req, httplib::Response& res) {
		if (!require_json_api_auth_post(req, res, address.c_str()))
			return;
		json body = json::parse(req.body, nullptr, false);
		if (!body.is_object())
		{
			send_http_response_data(res, make_json_error("invalid_json", 400));
			return;
		}
		const std::string filename = json_string_or_empty(body, "filename");
		const std::string mime = json_string_or_empty(body, "mime_type");
		const std::string expected_sha256 = json_string_or_empty(body, "sha256");
		if (!body.contains("size") || !body["size"].is_number_unsigned() || body["size"].is_boolean())
		{
			send_http_response_data(res, make_json_error("invalid_size", 400));
			return;
		}
		const uint64_t total_size = body["size"].get<uint64_t>();

		std::string upload_id;
		size_t chunk_size = 0;
		size_t total_chunks = 0;
		std::string err;
		int status = 400;
		if (!g_media_upload_manager.init_session(
			filename, mime, total_size, expected_sha256,
			upload_id, chunk_size, total_chunks, err, status))
		{
			send_http_response_data(res, make_json_error(err, status));
			return;
		}
		send_http_response_data(res, make_json_ok({
			{ "upload_id", upload_id },
			{ "chunk_size", chunk_size },
			{ "total_chunks", total_chunks }
		}, 200));
	});
}

void problem_media_upload_chunk_handler::set_handler(httplib::Server& svr)
{
	const std::string address = "/main/problems/media/upload/chunk";
	responder_http::register_json_api_route(address);
	svr.Post(address, [address](const httplib::Request& req, httplib::Response& res) {
		if (!require_json_api_auth_post(req, res, address.c_str()))
			return;
		const std::string upload_id = req.get_param_value("upload_id");
		int chunk_index_int = -1;
		if (!parse_strict_int_param(req.get_param_value("index"), chunk_index_int) || chunk_index_int < 0)
		{
			send_http_response_data(res, make_json_error("invalid_chunk_index", 400));
			return;
		}

		uint64_t rx_bytes = 0;
		size_t rx_chunks = 0;
		size_t total_chunks = 0;
		std::string err;
		int status = 400;
		if (!g_media_upload_manager.write_chunk(
			upload_id,
			static_cast<size_t>(chunk_index_int),
			reinterpret_cast<const uint8_t*>(req.body.data()),
			req.body.size(),
			rx_bytes, rx_chunks, total_chunks, err, status))
		{
			send_http_response_data(res, make_json_error(err, status));
			return;
		}
		send_http_response_data(res, make_json_ok({
			{ "upload_id", upload_id },
			{ "index", chunk_index_int },
			{ "received_bytes", rx_bytes },
			{ "received_chunks", rx_chunks },
			{ "total_chunks", total_chunks }
		}, 200));
	});
}

void problem_media_upload_commit_handler::set_handler(httplib::Server& svr)
{
	const std::string address = "/main/problems/media/upload/commit";
	responder_http::register_json_api_route(address);
	svr.Post(address, [address](const httplib::Request& req, httplib::Response& res) {
		if (!require_json_api_auth_post(req, res, address.c_str()))
			return;
		json body = json::parse(req.body, nullptr, false);
		if (!body.is_object())
		{
			send_http_response_data(res, make_json_error("invalid_json", 400));
			return;
		}
		const std::string upload_id = json_string_or_empty(body, "upload_id");
		const media::MediaStoreResult stored = g_media_upload_manager.commit_session(
			upload_id, g_bank_service.paths().problem_dir);
		if (!stored.ok)
		{
			send_http_response_data(res, make_json_error(stored.error, stored.http_status));
			return;
		}
		send_http_response_data(res, make_json_ok(make_media_store_json(stored), 200));
	});
}

void problem_media_upload_abort_handler::set_handler(httplib::Server& svr)
{
	const std::string address = "/main/problems/media/upload/abort";
	responder_http::register_json_api_route(address);
	svr.Post(address, [address](const httplib::Request& req, httplib::Response& res) {
		if (!require_json_api_auth_post(req, res, address.c_str()))
			return;
		json body = json::parse(req.body, nullptr, false);
		if (!body.is_object())
		{
			send_http_response_data(res, make_json_error("invalid_json", 400));
			return;
		}
		const bool aborted = g_media_upload_manager.abort_session(json_string_or_empty(body, "upload_id"));
		send_http_response_data(res, make_json_ok({ { "aborted", aborted } }, 200));
	});
}

void problem_api_list_handler::set_handler(httplib::Server& svr)
{
	const std::string address = "/main/problems/api/list";
	responder_http::register_json_api_route(address, false);
	svr.Get(address, [](const httplib::Request& req, httplib::Response& res) {
		if (!auth::validate_session(get_token(req)))
		{
			res.set_header("Cache-Control", "no-store");
			send_http_response_data(res, make_json_error("unauthorized", 401));
			return;
		}
		res.set_header("Cache-Control", "no-store");

		int filter_type = -1;
		if (req.has_param("type") && !req.get_param_value("type").empty())
		{
			if (!parse_strict_int_param(req.get_param_value("type"), filter_type) || filter_type < 0 || filter_type > 2)
			{
				send_http_response_data(res, make_json_error("invalid_type", 400));
				return;
			}
		}
		int filter_level = -1;
		if (req.has_param("level") && !req.get_param_value("level").empty())
		{
			if (!parse_strict_int_param(req.get_param_value("level"), filter_level) || filter_level < 0 || filter_level > 3)
			{
				send_http_response_data(res, make_json_error("invalid_level", 400));
				return;
			}
		}
		const std::string filter_status = req.get_param_value("status");
		if (!filter_status.empty() && filter_status != "ready" && filter_status != "draft")
		{
			send_http_response_data(res, make_json_error("invalid_status", 400));
			return;
		}
		const std::string filter_has_media = req.get_param_value("has_media");
		const std::string filter_used = req.get_param_value("used");
		const std::string filter_author = ascii_lower_copy(trim_copy_utf8(req.get_param_value("author")));
		const std::string filter_tag = trim_copy_utf8(req.get_param_value("tag"));
		const std::string q_lower = ascii_lower_copy(trim_copy_utf8(req.get_param_value("q")));

		int page = 1;
		int page_size = 20;
		if (req.has_param("page") && !req.get_param_value("page").empty())
			parse_strict_int_param(req.get_param_value("page"), page);
		if (req.has_param("page_size") && !req.get_param_value("page_size").empty())
			parse_strict_int_param(req.get_param_value("page_size"), page_size);
		if (page < 1) page = 1;
		if (page_size < 1) page_size = 1;
		if (page_size > 200) page_size = 200;

		std::vector<std::pair<ProblemRecord, int>> matched;
		json stats_json = json::array();
		{
			std::lock_guard<std::mutex> lock(problem_bank_mutex);
			auto consider = [&](int type, const auto& p, int used) {
				if (filter_type >= 0 && type != filter_type) return;
				if (filter_level >= 0 && p.complexity != filter_level) return;
				const std::string eff_status = effective_problem_status(p.status);
				if (!filter_status.empty() && eff_status != filter_status) return;
				if (filter_used == "1" && used == 0) return;
				if (filter_used == "0" && used != 0) return;
				const ProblemRecord rec = bank_ops::to_record(type, p);
				const bool has_m = record_has_media(rec);
				if (filter_has_media == "1" && !has_m) return;
				if (filter_has_media == "0" && has_m) return;
				if (!filter_author.empty())
				{
					const bool a_match = ascii_lower_copy(rec.author).find(filter_author) != std::string::npos
						|| ascii_lower_copy(rec.updated_by).find(filter_author) != std::string::npos;
					if (!a_match) return;
				}
				if (!filter_tag.empty() && std::find(rec.tags.begin(), rec.tags.end(), filter_tag) == rec.tags.end())
					return;
				if (!matches_search_query(rec, q_lower)) return;
				matched.emplace_back(rec, used);
			};

			for (const auto& [p, u] : pl.choice_problems) consider(0, p, u);
			for (const auto& [p, u] : pl.completion_problems) consider(1, p, u);
			for (const auto& [p, u] : pl.info_problems) consider(2, p, u);

			stats_json = collect_bank_stats_json(pl);
		}

		const size_t total = matched.size();
		const size_t start = (static_cast<size_t>(page - 1) >= total) ? total : static_cast<size_t>(page - 1) * static_cast<size_t>(page_size);
		const size_t end = (std::min)(total, start + static_cast<size_t>(page_size));
		json items_json = json::array();
		for (size_t i = start; i < end; ++i)
			items_json.push_back(problem_record_to_json(matched[i].first, matched[i].second));

		send_http_response_data(res, make_json_ok({
			{ "items", items_json },
			{ "total", total },
			{ "page", page },
			{ "page_size", page_size },
			{ "stats", stats_json }
		}, 200));
	});
}

void problem_api_item_handler::set_handler(httplib::Server& svr)
{
	const std::string address = "/main/problems/api/item";
	responder_http::register_json_api_route(address, false);
	svr.Get(address, [](const httplib::Request& req, httplib::Response& res) {
		if (!auth::validate_session(get_token(req)))
		{
			res.set_header("Cache-Control", "no-store");
			send_http_response_data(res, make_json_error("unauthorized", 401));
			return;
		}
		res.set_header("Cache-Control", "no-store");
		int type = -1;
		int id = 0;
		if (!parse_strict_int_param(req.get_param_value("type"), type) || type < 0 || type > 2
			|| !parse_strict_int_param(req.get_param_value("id"), id) || id <= 0)
		{
			send_http_response_data(res, make_json_error("invalid_target", 400));
			return;
		}
		ProblemRecord rec;
		int used = 0;
		bool found = false;
		{
			std::lock_guard<std::mutex> lock(problem_bank_mutex);
			found = find_problem_record_unlocked(pl, type, id, rec, used);
		}
		if (!found)
		{
			send_http_response_data(res, make_json_error("problem_not_found", 404));
			return;
		}
		send_http_response_data(res, make_json_ok(problem_record_to_json(rec, used), 200));
	});
}

void problem_api_create_handler::set_handler(httplib::Server& svr)
{
	const std::string address = "/main/problems/api/create";
	responder_http::register_json_api_route(address);
	svr.Post(address, [address](const httplib::Request& req, httplib::Response& res) {
		if (!require_json_api_auth_post(req, res, address.c_str()))
			return;
		if (ProblemBankService::is_review_active())
		{
			send_http_response_data(res, make_json_error("review_active", 409));
			return;
		}
		json body = json::parse(req.body, nullptr, false);
		ProblemRecord draft;
		std::string err;
		if (!parse_problem_draft_json(body, false, g_bank_service.paths().problem_dir, draft, err))
		{
			send_http_response_data(res, make_json_error(err, 400));
			return;
		}
		if (draft.uid.empty())
			draft.uid = generate_uuid_v4_lower();
		if (draft.updated_by.empty())
			draft.updated_by = draft.author;

		ProblemRecord orig;
		orig.type = draft.type;
		orig.id = 0;
		std::ostringstream log;
		int new_id = 0;
		try
		{
			new_id = g_bank_service.save_question(draft, orig, pl, pl_unused, log);
		}
		catch (const std::exception& e)
		{
			const std::string msg = e.what();
			const int status = (msg.find("维护模式") != std::string::npos) ? 500 : 409;
			send_http_response_data(res, make_json_error(msg, status, { { "log", log.str() } }));
			return;
		}
		draft.id = new_id;
		send_http_response_data(res, make_json_ok(problem_record_to_json(draft, 0), 200));
	});
}

void problem_api_update_handler::set_handler(httplib::Server& svr)
{
	const std::string address = "/main/problems/api/update";
	responder_http::register_json_api_route(address);
	svr.Post(address, [address](const httplib::Request& req, httplib::Response& res) {
		if (!require_json_api_auth_post(req, res, address.c_str()))
			return;
		if (ProblemBankService::is_review_active())
		{
			send_http_response_data(res, make_json_error("review_active", 409));
			return;
		}
		json body = json::parse(req.body, nullptr, false);
		if (!body.is_object())
		{
			send_http_response_data(res, make_json_error("invalid_json", 400));
			return;
		}
		const std::string expected_hash = trim_copy_utf8(json_string_or_empty(body, "expected_hash"));
		if (expected_hash.empty())
		{
			send_http_response_data(res, make_json_error("missing_expected_hash", 400));
			return;
		}

		ProblemRecord draft;
		std::string err;
		if (!parse_problem_draft_json(body, true, g_bank_service.paths().problem_dir, draft, err))
		{
			send_http_response_data(res, make_json_error(err, 400));
			return;
		}

		ProblemRecord orig_rec;
		int used = 0;
		bool found = false;
		bool bank_ok = true;
		{
			std::lock_guard<std::mutex> lock(problem_bank_mutex);
			bank_ok = pl.integrity_ok;
			found = find_problem_record_unlocked(pl, draft.type, draft.id, orig_rec, used);
		}
		if (!bank_ok)
		{
			send_http_response_data(res, make_json_error("bank_corrupted", 500));
			return;
		}
		if (!found)
		{
			send_http_response_data(res, make_json_error("problem_not_found", 404));
			return;
		}
		if (used != 0)
		{
			send_http_response_data(res, make_json_error("problem_in_use", 409));
			return;
		}
		const std::string current_rev_hash = bank_ops::compute_problem_revision_hash(orig_rec);
		if (current_rev_hash != expected_hash)
		{
			send_http_response_data(res, make_json_error("conflict", 409, {
				{ "current_revision_hash", current_rev_hash }
			}));
			return;
		}
		if (!orig_rec.uid.empty())
		{
			if (!draft.uid.empty() && draft.uid != orig_rec.uid)
			{
				send_http_response_data(res, make_json_error("uid_immutable", 400));
				return;
			}
			draft.uid = orig_rec.uid;
		}
		else if (draft.uid.empty())
		{
			draft.uid = generate_uuid_v4_lower();
		}
		if (draft.author.empty() && !orig_rec.author.empty())
			draft.author = orig_rec.author;
		draft.meta = orig_rec.meta;
		draft.meta.status = effective_problem_status(draft.status);
		draft.meta.media.image = draft.image;
		draft.meta.media.audio = draft.audio;
		draft.meta.media.images = (draft.type == 0) ? draft.option_images : std::array<std::string, 4>{};
		if (draft.meta.pending_media == "image" && (!draft.image.empty() || has_any_option_image(draft.option_images)))
			draft.meta.pending_media.clear();
		else if (draft.meta.pending_media == "audio" && !draft.audio.empty())
			draft.meta.pending_media.clear();
		if (draft.meta.status == "ready" && !draft.meta.pending_media.empty())
		{
			send_http_response_data(res, make_json_error("pending_media_not_ready", 409));
			return;
		}

		std::ostringstream log;
		try
		{
			g_bank_service.save_question(draft, orig_rec, pl, pl_unused, log);
		}
		catch (const std::exception& e)
		{
			send_http_response_data(res, make_json_error(e.what(), 409, { { "log", log.str() } }));
			return;
		}
		send_http_response_data(res, make_json_ok(problem_record_to_json(draft, 0), 200));
	});
}

void problem_api_delete_handler::set_handler(httplib::Server& svr)
{
	const std::string address = "/main/problems/api/delete";
	responder_http::register_json_api_route(address);
	svr.Post(address, [address](const httplib::Request& req, httplib::Response& res) {
		if (!require_json_api_auth_post(req, res, address.c_str()))
			return;
		if (ProblemBankService::is_review_active())
		{
			send_http_response_data(res, make_json_error("review_active", 409));
			return;
		}
		json body = json::parse(req.body, nullptr, false);
		if (!body.is_object())
		{
			send_http_response_data(res, make_json_error("invalid_json", 400));
			return;
		}

		struct RevTarget
		{
			int type = -1;
			int id = 0;
			std::string expected_rev_hash;
		};
		std::vector<RevTarget> req_targets;
		auto push_item = [&](const json& it) -> bool {
			if (!it.is_object()) return false;
			if (!it.contains("type") || !it["type"].is_number_integer() || it["type"].is_boolean()) return false;
			if (!it.contains("id") || !it["id"].is_number_integer() || it["id"].is_boolean()) return false;
			const int type = it["type"].get<int>();
			const int id = it["id"].get<int>();
			const std::string hash = trim_copy_utf8(json_string_or_empty(it, "expected_hash"));
			if (type < 0 || type > 2 || id <= 0 || hash.empty()) return false;
			req_targets.push_back({ type, id, hash });
			return true;
		};

		if (body.contains("items") && body["items"].is_array())
		{
			for (const auto& it : body["items"])
			{
				if (!push_item(it))
				{
					send_http_response_data(res, make_json_error("invalid_delete_target", 400));
					return;
				}
			}
		}
		else
		{
			if (!push_item(body))
			{
				send_http_response_data(res, make_json_error("invalid_delete_target", 400));
				return;
			}
		}
		if (req_targets.empty())
		{
			send_http_response_data(res, make_json_error("no_targets", 400));
			return;
		}

		std::string actor_nick;
		std::string actor_err;
		if (!parse_string_field_checked(body, "actor", 64, false, actor_nick, actor_err))
		{
			send_http_response_data(res, make_json_error(actor_err, 400));
			return;
		}
		const std::string actor = actor_nick.empty()
			? (std::string("web-api (ip=") + (req.remote_addr.empty() ? "unknown" : req.remote_addr) + ")")
			: (actor_nick + " (ip=" + (req.remote_addr.empty() ? "unknown" : req.remote_addr) + ")");

		std::ostringstream log;
		ProblemBankService::OperationResult op_res;
		json stats_json = json::array();
		{
			std::lock_guard<std::mutex> lock(problem_bank_mutex);
			std::vector<ProblemDeleteTarget> resolved_targets;
			resolved_targets.reserve(req_targets.size());
			for (const auto& rt : req_targets)
			{
				ProblemRecord rec;
				int used = 0;
				if (!find_problem_record_unlocked(pl, rt.type, rt.id, rec, used))
				{
					send_http_response_data(res, make_json_error("problem_not_found", 404));
					return;
				}
				if (bank_ops::compute_problem_revision_hash(rec) != rt.expected_rev_hash)
				{
					send_http_response_data(res, make_json_error("conflict", 409));
					return;
				}
				resolved_targets.push_back({ rt.type, rt.id, bank_ops::compute_problem_content_hash(rec) });
			}
			op_res = g_bank_service.delete_problems_unlocked(resolved_targets, actor, pl, pl_unused, log, true);
			stats_json = collect_bank_stats_json(pl);
		}

		if (!op_res.ok)
		{
			const int status = (op_res.title == "禁止执行" || op_res.title == "执行取消") ? 409 : 500;
			send_http_response_data(res, make_json_error(op_res.summary, status, {
				{ "title", op_res.title },
				{ "log", log.str() }
			}));
			return;
		}
		send_http_response_data(res, make_json_ok({
			{ "summary", op_res.summary },
			{ "deleted_count", op_res.before_count - op_res.after_count },
			{ "before_count", op_res.before_count },
			{ "after_count", op_res.after_count },
			{ "stats", stats_json }
		}, 200));
	});
}

namespace
{
	bank_pkg::PackageUploadManager g_package_upload_manager;
}

void problem_package_upload_init_handler::set_handler(httplib::Server& svr)
{
	const std::string address = "/main/problems/package/upload/init";
	responder_http::register_json_api_route(address);
	svr.Post(address, [address](const httplib::Request& req, httplib::Response& res) {
		if (!require_json_api_auth_post(req, res, address.c_str()))
			return;
		json body = json::parse(req.body, nullptr, false);
		if (!body.is_object())
		{
			send_http_response_data(res, make_json_error("invalid_json", 400));
			return;
		}
		const std::string filename = json_string_or_empty(body, "filename");
		const std::string expected_sha256 = json_string_or_empty(body, "sha256");
		if (!body.contains("size") || !body["size"].is_number_unsigned() || body["size"].is_boolean())
		{
			send_http_response_data(res, make_json_error("invalid_size", 400));
			return;
		}
		const uint64_t total_size = body["size"].get<uint64_t>();

		std::string upload_id;
		size_t chunk_size = 0;
		size_t total_chunks = 0;
		std::string err;
		int status = 400;
		if (!g_package_upload_manager.init_upload(
			filename, total_size, expected_sha256,
			upload_id, chunk_size, total_chunks, err, status))
		{
			send_http_response_data(res, make_json_error(err, status));
			return;
		}
		send_http_response_data(res, make_json_ok({
			{ "upload_id", upload_id },
			{ "chunk_size", chunk_size },
			{ "total_chunks", total_chunks }
		}, 200));
	});
}

void problem_package_upload_chunk_handler::set_handler(httplib::Server& svr)
{
	const std::string address = "/main/problems/package/upload/chunk";
	responder_http::register_json_api_route(address);
	svr.Post(address, [address](const httplib::Request& req, httplib::Response& res) {
		if (!require_json_api_auth_post(req, res, address.c_str()))
			return;
		const std::string upload_id = req.get_param_value("upload_id");
		int chunk_index_int = -1;
		if (!parse_strict_int_param(req.get_param_value("index"), chunk_index_int) || chunk_index_int < 0)
		{
			send_http_response_data(res, make_json_error("invalid_chunk_index", 400));
			return;
		}
		uint64_t rx_bytes = 0;
		size_t rx_chunks = 0;
		size_t total_chunks = 0;
		std::string err;
		int status = 400;
		if (!g_package_upload_manager.write_chunk(
			upload_id,
			static_cast<size_t>(chunk_index_int),
			reinterpret_cast<const uint8_t*>(req.body.data()),
			req.body.size(),
			rx_bytes, rx_chunks, total_chunks, err, status))
		{
			send_http_response_data(res, make_json_error(err, status));
			return;
		}
		send_http_response_data(res, make_json_ok({
			{ "upload_id", upload_id },
			{ "index", chunk_index_int },
			{ "received_bytes", rx_bytes },
			{ "received_chunks", rx_chunks },
			{ "total_chunks", total_chunks }
		}, 200));
	});
}

void problem_package_upload_finalize_handler::set_handler(httplib::Server& svr)
{
	const std::string address = "/main/problems/package/upload/finalize";
	responder_http::register_json_api_route(address);
	svr.Post(address, [address](const httplib::Request& req, httplib::Response& res) {
		if (!require_json_api_auth_post(req, res, address.c_str()))
			return;
		json body = json::parse(req.body, nullptr, false);
		if (!body.is_object())
		{
			send_http_response_data(res, make_json_error("invalid_json", 400));
			return;
		}
		const std::string upload_id = json_string_or_empty(body, "upload_id");
		std::string pkg_id;
		std::filesystem::path zip_path;
		uint64_t zip_size = 0;
		std::string sha256;
		std::string err;
		int status = 400;
		if (!g_package_upload_manager.finalize_upload(upload_id, pkg_id, zip_path, zip_size, sha256, err, status))
		{
			send_http_response_data(res, make_json_error(err, status));
			return;
		}

		problem_list bank_snapshot;
		{
			std::lock_guard<std::mutex> lock(problem_bank_mutex);
			bank_snapshot = pl;
		}
		bank_pkg::PackageInspectReport report;
		bank_pkg::inspect_package_zip(zip_path, bank_snapshot, g_bank_service.paths().problem_dir, report);
		if (!report.ok)
		{
			g_package_upload_manager.remove_staged_package(pkg_id);
			send_http_response_data(res, make_json_error(report.error, report.http_status, {
				{ "report", bank_pkg::inspect_report_to_json(report) }
			}));
			return;
		}
		send_http_response_data(res, make_json_ok({
			{ "package_id", pkg_id },
			{ "size", zip_size },
			{ "sha256", sha256 },
			{ "report", bank_pkg::inspect_report_to_json(report) }
		}, 200));
	});
}

void problem_package_inspect_handler::set_handler(httplib::Server& svr)
{
	const std::string address = "/main/problems/package/inspect";
	responder_http::register_json_api_route(address);
	svr.Post(address, [address](const httplib::Request& req, httplib::Response& res) {
		if (!require_json_api_auth_post(req, res, address.c_str()))
			return;
		json body = json::parse(req.body, nullptr, false);
		if (!body.is_object())
		{
			send_http_response_data(res, make_json_error("invalid_json", 400));
			return;
		}
		const std::string pkg_id = json_string_or_empty(body, "package_id");
		std::filesystem::path zip_path;
		if (!g_package_upload_manager.get_staged_package(pkg_id, zip_path))
		{
			send_http_response_data(res, make_json_error("package_not_found", 404));
			return;
		}
		problem_list bank_snapshot;
		{
			std::lock_guard<std::mutex> lock(problem_bank_mutex);
			bank_snapshot = pl;
		}
		bank_pkg::PackageInspectReport report;
		bank_pkg::inspect_package_zip(zip_path, bank_snapshot, g_bank_service.paths().problem_dir, report);
		if (!report.ok)
		{
			send_http_response_data(res, make_json_error(report.error, report.http_status, {
				{ "report", bank_pkg::inspect_report_to_json(report) }
			}));
			return;
		}
		send_http_response_data(res, make_json_ok({
			{ "package_id", pkg_id },
			{ "report", bank_pkg::inspect_report_to_json(report) }
		}, 200));
	});
}

void problem_package_merge_handler::set_handler(httplib::Server& svr)
{
	const std::string address = "/main/problems/package/merge";
	responder_http::register_json_api_route(address);
	svr.Post(address, [address](const httplib::Request& req, httplib::Response& res) {
		if (!require_json_api_auth_post(req, res, address.c_str()))
			return;
		json body = json::parse(req.body, nullptr, false);
		if (!body.is_object())
		{
			send_http_response_data(res, make_json_error("invalid_json", 400));
			return;
		}
		const std::string pkg_id = json_string_or_empty(body, "package_id");
		std::filesystem::path zip_path;
		if (!g_package_upload_manager.get_staged_package(pkg_id, zip_path))
		{
			send_http_response_data(res, make_json_error("package_not_found", 404));
			return;
		}

		std::map<std::string, std::string> resolutions;
		if (body.contains("resolutions") && !body["resolutions"].is_null())
		{
			if (!body["resolutions"].is_object())
			{
				send_http_response_data(res, make_json_error("invalid_resolutions", 400));
				return;
			}
			for (auto it = body["resolutions"].begin(); it != body["resolutions"].end(); ++it)
			{
				if (!it.value().is_string())
				{
					send_http_response_data(res, make_json_error("invalid_resolutions", 400));
					return;
				}
				resolutions[it.key()] = it.value().get<std::string>();
			}
		}

		std::string actor_nick;
		std::string actor_err;
		if (!parse_string_field_checked(body, "actor", 64, false, actor_nick, actor_err))
		{
			send_http_response_data(res, make_json_error(actor_err, 400));
			return;
		}
		const std::string actor = actor_nick.empty()
			? (std::string("web-pkg (ip=") + (req.remote_addr.empty() ? "unknown" : req.remote_addr) + ")")
			: actor_nick;

		std::ostringstream log;
		bank_pkg::PackageMergeResult mres;
		json stats_json = json::array();
		{
			std::lock_guard<std::mutex> lock(problem_bank_mutex);
			mres = bank_pkg::merge_package_zip(zip_path, resolutions, actor, g_bank_service, pl, pl_unused, log);
			stats_json = collect_bank_stats_json(pl);
		}

		if (!mres.ok)
		{
			send_http_response_data(res, make_json_error(mres.error, mres.http_status, { { "log", log.str() } }));
			return;
		}
		g_package_upload_manager.remove_staged_package(pkg_id);
		send_http_response_data(res, make_json_ok({
			{ "summary", mres.summary },
			{ "added_count", mres.added_count },
			{ "overwritten_count", mres.overwritten_count },
			{ "saved_as_new_count", mres.saved_as_new_count },
			{ "skipped_count", mres.skipped_count },
			{ "media_imported_count", mres.media_imported_count },
			{ "media_deduplicated_count", mres.media_deduplicated_count },
			{ "stats", stats_json },
			{ "log", log.str() }
		}, 200));
	});
}

void problem_package_abort_handler::set_handler(httplib::Server& svr)
{
	const std::string address = "/main/problems/package/abort";
	responder_http::register_json_api_route(address);
	svr.Post(address, [address](const httplib::Request& req, httplib::Response& res) {
		if (!require_json_api_auth_post(req, res, address.c_str()))
			return;
		json body = json::parse(req.body, nullptr, false);
		if (!body.is_object())
		{
			send_http_response_data(res, make_json_error("invalid_json", 400));
			return;
		}
		bool aborted_upload = false;
		bool removed_pkg = false;
		if (body.contains("upload_id") && body["upload_id"].is_string())
			aborted_upload = g_package_upload_manager.abort_upload(body["upload_id"].get<std::string>());
		if (body.contains("package_id") && body["package_id"].is_string())
			removed_pkg = g_package_upload_manager.remove_staged_package(body["package_id"].get<std::string>());
		send_http_response_data(res, make_json_ok({
			{ "aborted_upload", aborted_upload },
			{ "removed_package", removed_pkg }
		}, 200));
	});
}

void problem_package_export_handler::set_handler(httplib::Server& svr)
{
	const std::string address = "/main/problems/package/export";
	responder_http::register_json_api_route(address, false);
	svr.Get(address, [](const httplib::Request& req, httplib::Response& res) {
		if (!auth::validate_session(get_token(req)))
		{
			res.set_header("Cache-Control", "no-store");
			send_http_response_data(res, make_json_error("unauthorized", 401));
			return;
		}
		res.set_header("Cache-Control", "no-store");

		bank_pkg::PackageFilter filter;
		if (req.has_param("type") && !req.get_param_value("type").empty())
		{
			int t = -1;
			if (!parse_strict_int_param(req.get_param_value("type"), t) || t < 0 || t > 2)
			{
				send_http_response_data(res, make_json_error("invalid_type", 400));
				return;
			}
			filter.type = t;
		}
		if (req.has_param("level") && !req.get_param_value("level").empty())
		{
			int lvl = -1;
			if (!parse_strict_int_param(req.get_param_value("level"), lvl) || lvl < 0 || lvl > 3)
			{
				send_http_response_data(res, make_json_error("invalid_level", 400));
				return;
			}
			filter.level = lvl;
		}
		filter.status = req.get_param_value("status");
		if (!filter.status.empty() && filter.status != "ready" && filter.status != "draft")
		{
			send_http_response_data(res, make_json_error("invalid_status", 400));
			return;
		}
		filter.has_media = req.get_param_value("has_media");
		if (!filter.has_media.empty() && filter.has_media != "0" && filter.has_media != "1")
		{
			send_http_response_data(res, make_json_error("invalid_has_media", 400));
			return;
		}
		filter.tag = trim_copy_utf8(req.get_param_value("tag"));
		filter.author = trim_copy_utf8(req.get_param_value("author"));
		filter.q = trim_copy_utf8(req.get_param_value("q"));
		filter.exporter = trim_copy_utf8(req.get_param_value("exporter"));
		filter.notes = trim_copy_utf8(req.get_param_value("notes"));
		if (!is_valid_utf8(filter.tag) || filter.tag.size() > 64
			|| !is_valid_utf8(filter.author) || filter.author.size() > 64
			|| !is_valid_utf8(filter.q) || filter.q.size() > 512
			|| !is_valid_utf8(filter.exporter) || filter.exporter.size() > 64
			|| !is_valid_utf8(filter.notes) || filter.notes.size() > 8192)
		{
			send_http_response_data(res, make_json_error("invalid_export_param", 400));
			return;
		}

		problem_list bank_snapshot;
		{
			std::lock_guard<std::mutex> lock(problem_bank_mutex);
			bank_snapshot = pl;
		}

		const std::string tmp_name = g_bank_service.make_unique_upload_path("export") + ".zip";
		const std::filesystem::path tmp_zip = utf8_to_fs_path(tmp_name);
		std::ostringstream log;
		const bank_pkg::ExportResult eres = bank_pkg::export_bank_package(
			bank_snapshot, g_bank_service.paths().problem_dir, filter, tmp_zip, log);
		if (!eres.ok)
		{
			DeleteFileW(tmp_zip.c_str());
			send_http_response_data(res, make_json_error(eres.error, eres.http_status));
			return;
		}

		res.set_header("Content-Disposition", "attachment; filename=\"responder-bank.zip\"");
		res.set_header("X-Content-Type-Options", "nosniff");
		res.set_header("X-Package-Sha256", eres.sha256);
		res.set_header("X-Package-Questions", std::to_string(eres.question_count));
		res.set_header("X-Package-Media", std::to_string(eres.media_count));
		res.set_content_provider(
			static_cast<size_t>(eres.zip_size),
			"application/zip",
			[tmp_zip](size_t offset, size_t length, httplib::DataSink& sink) -> bool {
				std::ifstream in(tmp_zip, std::ios::binary);
				if (!in.is_open())
					return false;
				in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
				if (!in.good())
					return false;
				std::vector<char> buf(64u * 1024u);
				size_t remaining = length;
				while (remaining > 0)
				{
					const size_t to_read = (std::min)(remaining, buf.size());
					in.read(buf.data(), static_cast<std::streamsize>(to_read));
					const std::streamsize got = in.gcount();
					if (got <= 0)
						return false;
					if (!sink.write(buf.data(), static_cast<size_t>(got)))
						return false;
					remaining -= static_cast<size_t>(got);
				}
				return true;
			},
			[tmp_zip](bool) {
				DeleteFileW(tmp_zip.c_str());
			});
	});
}

void problem_media_gc_handler::set_handler(httplib::Server& svr)
{
	const std::string address = "/main/problems/media/gc";
	responder_http::register_json_api_route(address);

	auto report_to_json = [](const MediaGcReport& r) {
		json cands = json::array();
		for (const auto& c : r.candidates)
			cands.push_back({ { "filename", c.filename }, { "size", c.size } });
		return json{
			{ "scanned_files", r.scanned_files },
			{ "referenced_count", r.referenced_count },
			{ "skipped_recent_count", r.skipped_recent_count },
			{ "deleted_count", r.deleted_count },
			{ "reclaimable_bytes", r.reclaimable_bytes },
			{ "reclaimed_bytes", r.reclaimed_bytes },
			{ "candidates", std::move(cands) },
			{ "warnings", r.warnings }
		};
	};

	svr.Get(address, [report_to_json](const httplib::Request& req, httplib::Response& res) {
		if (!auth::validate_session(get_token(req)))
		{
			res.set_header("Cache-Control", "no-store");
			send_http_response_data(res, make_json_error("unauthorized", 401));
			return;
		}
		res.set_header("Cache-Control", "no-store");
		g_media_upload_manager.cleanup_expired_sessions();
		g_package_upload_manager.cleanup_expired();
		const size_t active_uploads = g_media_upload_manager.active_session_count()
			+ g_package_upload_manager.active_upload_count()
			+ g_package_upload_manager.staged_package_count();
		MediaGcReport rep;
		std::ostringstream log;
		{
			std::lock_guard<std::mutex> lock(problem_bank_mutex);
			g_bank_service.run_media_gc_unlocked(true, 3600, active_uploads, pl, rep, log);
		}
		if (!rep.ok)
		{
			send_http_response_data(res, make_json_error(rep.error, rep.http_status, report_to_json(rep)));
			return;
		}
		send_http_response_data(res, make_json_ok(report_to_json(rep), 200));
	});

	svr.Post(address, [address, report_to_json](const httplib::Request& req, httplib::Response& res) {
		if (!require_json_api_auth_post(req, res, address.c_str()))
			return;
		json body = json::parse(req.body, nullptr, false);
		if (!body.is_object() || !json_bool_or(body, "confirmed", false))
		{
			send_http_response_data(res, make_json_error("confirmation_required", 400));
			return;
		}
		g_media_upload_manager.cleanup_expired_sessions();
		g_package_upload_manager.cleanup_expired();
		const size_t active_uploads = g_media_upload_manager.active_session_count()
			+ g_package_upload_manager.active_upload_count()
			+ g_package_upload_manager.staged_package_count();
		MediaGcReport rep;
		std::ostringstream log;
		{
			std::lock_guard<std::mutex> lock(problem_bank_mutex);
			g_bank_service.run_media_gc_unlocked(false, 3600, active_uploads, pl, rep, log);
		}
		if (!log.str().empty())
			std::cout << log.str();
		if (!rep.ok)
		{
			send_http_response_data(res, make_json_error(rep.error, rep.http_status, report_to_json(rep)));
			return;
		}
		send_http_response_data(res, make_json_ok(report_to_json(rep), 200));
	});
}
