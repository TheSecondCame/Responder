// problem_pages.cpp : 题库管理页面与处理器的实现。
// 本文件把原 Problems Generator 命令行工具的功能（转换 / 合并 / 查重 / 备份）
// 合并进 Server，以网页形式提供操作界面。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "responder_pages.h"
#include "responder_problem.h"
#include "problem_bank_service.h"
#include "functions.h"
#include "encoding.h"
#include "template_engine.h"
#include "build.h"
#include <filesystem>
#include <sstream>
#include <fstream>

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
			int used = r.total - r.unused;
			int percent = (r.total > 0) ? static_cast<int>(100.0 * r.unused / r.total) : 0;

			html += "<tr><td>" + std::string(r.name) + "</td>";
			html += "<td>" + std::to_string(r.unused) + " / " + std::to_string(r.total) + "</td>";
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
            <tbody>
              )" + problem_stats_rows() + R"(
            </tbody>
          </table>)";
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
	std::lock_guard bank_lock(problem_bank_mutex);
	std::string integrity_alert;
	if (!pl.integrity_ok)
	{
		integrity_alert = R"(<div class="alert alert-danger mb-4" role="alert"><strong><i class="bi bi-exclamation-octagon-fill"></i> 题库完整性异常（维护模式）</strong>：启动或最近一次加载 <code>data/problems/problem_list.json</code> 时检测到损坏或缺失题目。为防止题库丢失，当前已禁止抽题与单题写入；请点击右侧「从备份恢复」或重新「转换题库」。</div>)";
	}
	page.content = render_template("problems.html", {
		{ "STATS_TABLE", problem_stats_table() },
		{ "BANK_INTEGRITY_ALERT", integrity_alert },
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
