// Server.cpp : 服务端核心（HTTP 服务、路由注册、题库加载）。
// 本文件不再包含 main()，入口见 main.cpp。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include <iostream>
#include <filesystem>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <unordered_set>
#include <vector>
#include "httplib.h"
#include "responder_request.h"
#include "responder_problem.h"
#include "responder_competition.h"
#include "responder_pages.h"
#include "responder_template.h"
#include "functions.h"
#include "logging.h"
#include "server_core.h"

problem_list pl;
problem_list pl_unused;

std::string authentic_pin;

namespace
{
	// 全局唯一的 HTTP 服务对象；GUI 需要持有它以便随时 stop()
	httplib::Server g_server;
	bool g_initialized = false;
	std::atomic<int> g_port{ server_core::PORT };

	std::mutex g_state_mutex;
	std::mutex g_stop_mutex;
	std::condition_variable g_stop_cv;
	bool g_in_start = false;
	bool g_stop_requested = false;
	bool g_stop_dispatched = false;
	std::string g_last_error;

	// 页面与请求处理器对象。
	// 重要：httplib 保存的 lambda 以 this 捕获这些对象，它们的生命周期必须覆盖
	// 整个服务运行期。因此在这里以文件级静态对象持有，绝不能放进局部作用域，
	// 否则注册函数返回后对象析构，收到请求时会访问已释放内存（表现为连接被重置）。
	welcome_page wp;
	main_page mp;

	start_page sp;
	login_handler lh;
	logout_handler lop;
	logout_all_handler loap;

	new_competition_page ncp;
	new_competition_handler nch;

	competition_detail_page cdp;

	competition_edit_page cep;
	competition_edit_handler ceh;
	competition_delete_handler cdh;

	competition_display_page cdp2;
	competition_display_scores_handler cdsh;
	competition_display_problem_handler cdph;
	competition_display_session_handler cdssh;
	competition_enddisplay_handler cdedh;
	competition_start_handler csh;
	competition_pause_handler cph;
	competition_resume_handler crh;
	competition_finish_handler cfh;
	competition_copy_handler cch;

	// 题库管理（原 Problems Generator 的功能，现已并入服务端）
	problem_manage_page pmp;
	problem_manage_handler pmh;
	problem_review_handler prh;
	problem_review_cancel_handler prch;
	problem_review_delete_handler prdh;

	problem_media_get_handler pmgh;
	problem_media_upload_handler pmuh;
	problem_media_upload_init_handler pmuih;
	problem_media_upload_chunk_handler pmuch;
	problem_media_upload_commit_handler pmucmh;
	problem_media_upload_abort_handler pmuah;
	problem_api_list_handler palh;
	problem_api_item_handler paih;
	problem_api_create_handler pach;
	problem_api_update_handler pauh;
	problem_api_delete_handler padh;

	problem_package_upload_init_handler ppuih;
	problem_package_upload_chunk_handler ppuch;
	problem_package_upload_finalize_handler ppufh;
	problem_package_inspect_handler ppih;
	problem_package_merge_handler ppmh;
	problem_package_abort_handler ppah;
	problem_package_export_handler ppeh;
	problem_media_gc_handler pmgch;
	problem_authoring_handler authoring_handler;

	// 注册全部路由
	void register_handlers(httplib::Server& svr)
	{
		wp.set_handler(svr);
		mp.set_handler(svr);

		sp.set_handler(svr);
		lh.set_handler(svr);
		lop.set_handler(svr);
		loap.set_handler(svr);

		ncp.set_handler(svr);
		nch.set_handler(svr);

		cdp.set_handler(svr);

		cep.set_handler(svr);
		ceh.set_handler(svr);
		cdh.set_handler(svr);

		cdp2.set_handler(svr);
		cdsh.set_handler(svr);
		cdph.set_handler(svr);
		cdssh.set_handler(svr);
		cdedh.set_handler(svr);
		csh.set_handler(svr);
		cph.set_handler(svr);
		crh.set_handler(svr);
		cfh.set_handler(svr);
		cch.set_handler(svr);

		pmp.set_handler(svr);
		pmh.set_handler(svr);
		prh.set_handler(svr);
		prch.set_handler(svr);
		prdh.set_handler(svr);

		// Static /main/problems/media/gc MUST be registered before regex /main/problems/media/([^/]+)
		pmgch.set_handler(svr);
		pmgh.set_handler(svr);
		pmuh.set_handler(svr);
		pmuih.set_handler(svr);
		pmuch.set_handler(svr);
		pmucmh.set_handler(svr);
		pmuah.set_handler(svr);
		palh.set_handler(svr);
		paih.set_handler(svr);
		pach.set_handler(svr);
		pauh.set_handler(svr);
		padh.set_handler(svr);

		ppuih.set_handler(svr);
		ppuch.set_handler(svr);
		ppufh.set_handler(svr);
		ppih.set_handler(svr);
		ppmh.set_handler(svr);
		ppah.set_handler(svr);
		ppeh.set_handler(svr);
		authoring_handler.set_handler(svr);
	}
	void cleanup_upload_tmp_dir()
	{
		WIN32_FIND_DATAW wfd{};
		HANDLE hFind = FindFirstFileW(L"data\\upload_tmp\\*", &wfd);
		if (hFind == INVALID_HANDLE_VALUE)
			return;
		size_t removed = 0;
		do
		{
			if (wcscmp(wfd.cFileName, L".") == 0 || wcscmp(wfd.cFileName, L"..") == 0)
				continue;
			const std::wstring child = std::wstring(L"data\\upload_tmp\\") + wfd.cFileName;
			if (wfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			{
				const int utf8_len = WideCharToMultiByte(CP_UTF8, 0, child.c_str(), -1, nullptr, 0, nullptr, nullptr);
				if (utf8_len > 1)
				{
					std::string utf8_path(static_cast<size_t>(utf8_len - 1), '\0');
					WideCharToMultiByte(CP_UTF8, 0, child.c_str(), -1, utf8_path.data(), utf8_len, nullptr, nullptr);
					if (RemoveDir(utf8_path.c_str()))
						++removed;
				}
			}
			else if (DeleteFileW(child.c_str()))
			{
				++removed;
			}
		} while (FindNextFileW(hFind, &wfd));
		FindClose(hFind);
		if (removed > 0)
			std::cout << "[CLEANUP] Removed " << removed << " stale upload temporary entries from data/upload_tmp" << std::endl;
	}

	void recover_deleting_competitions()
	{
		const std::vector<std::string> listed = load_competition_list("data/competitions/list.json");
		std::unordered_set<std::string> listed_upper;
		for (const auto& g : listed)
			listed_upper.insert(normalize_competition_guid(g));

		WIN32_FIND_DATAW wfd{};
		HANDLE hFind = FindFirstFileW(L"data\\competitions\\.deleting_*", &wfd);
		if (hFind == INVALID_HANDLE_VALUE)
			return;
		do
		{
			if ((wfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
				continue;
			const std::wstring wname = wfd.cFileName;
			const int utf8_len = WideCharToMultiByte(CP_UTF8, 0, wname.c_str(), -1, nullptr, 0, nullptr, nullptr);
			if (utf8_len <= 1)
				continue;
			std::string name(static_cast<size_t>(utf8_len - 1), '\0');
			WideCharToMultiByte(CP_UTF8, 0, wname.c_str(), -1, name.data(), utf8_len, nullptr, nullptr);
			const std::string prefix = ".deleting_";
			if (name.rfind(prefix, 0) != 0)
				continue;
			const std::string guid = name.substr(prefix.size());
			const std::string staging_dir = "data/competitions/" + name;
			const std::string orig_dir = "data/competitions/" + guid;
			if (is_valid_competition_guid(guid) &&
				listed_upper.count(normalize_competition_guid(guid)) > 0 &&
				!path_exists_utf8(orig_dir))
			{
				if (move_file_replace_utf8(staging_dir, orig_dir, 0))
				{
					std::cout << "[RECOVERY] Restored interrupted deletion staging directory to " << orig_dir << std::endl;
					continue;
				}
			}
			if (RemoveDir(staging_dir.c_str()))
				std::cout << "[CLEANUP] Removed orphaned deletion staging directory: " << staging_dir << std::endl;
			else
				std::cout << "[WARN] Failed to clean orphaned deletion staging directory: " << staging_dir << std::endl;
		} while (FindNextFileW(hFind, &wfd));
		FindClose(hFind);
	}
}

std::string get_first_ip()
{
	std::string list = get_ip_list();
	size_t pos = list.find('\n');
	std::string first = (pos == std::string::npos) ? list : list.substr(0, pos);
	while (!first.empty() && (first.back() == '\r' || first.back() == ' '))
		first.pop_back();
	return first;
}

namespace server_core
{

int port()
{
	return g_port.load(std::memory_order_acquire);
}

bool set_port(int p)
{
	if (p <= 0 || p > 65535)
		return false;
	g_port.store(p, std::memory_order_release);
	return true;
}

void initialize()
{
	if (g_initialized)
		return;
	g_initialized = true;

	// 首次运行时自动创建数据目录，避免题库路径不存在
	auto ensure_dir = [](const char* dir) {
		if (!create_dir_utf8(dir))
			std::cout << "[WARN] Failed to ensure directory: " << dir << " (err=" << GetLastError() << ")" << std::endl;
	};
	ensure_dir("data");
	ensure_dir("data/problems");
	ensure_dir("data/competitions");

	cleanup_upload_tmp_dir();
	recover_deleting_competitions();

	// 加载题库
	if (!pl.load("data/problems/problem_list.json"))
	{
		if (file_exists_utf8("data/problems/problem_list.json"))
		{
			std::cout << "[ERROR] Existing problem bank failed integrity validation or contains corrupted entries! "
				<< "Check data/problems/ or restore from data/problems_backup/." << std::endl;
		}
		else
		{
			// Allow the first draft on clean installations. A missing index
			// alongside existing files must still enter maintenance mode.
			std::error_code ec;
			if (std::filesystem::is_empty("data/problems", ec) && !ec)
			{
				std::cout << "[INFO] No problem_list.json found yet; initialized empty problem bank." << std::endl;
				pl.integrity_ok = true;
			}
			else
			{
				std::cout << "[ERROR] problem_list.json is missing while data/problems is not empty; entering maintenance mode." << std::endl;
			}
		}
	}
	pl_unused = pl;
	pl_unused.remove_used();

	httplib::Server& svr = g_server;
	responder_http::configure_server_defaults(svr);
	if (!svr.set_mount_point("/assets", "assets", { { "Cache-Control", "no-cache" } }))
		std::cout << "[ERROR] Failed to mount static assets directory: ./assets" << std::endl;

	// 独占绑定端口。httplib 默认会设置 SO_REUSEADDR，在 Windows 上这允许
	// 两个进程同时绑定同一端口。显式设置 SO_EXCLUSIVEADDRUSE=1 确保独占绑定，
	// 避免其他进程抢占同一端口。
	svr.set_socket_options([](SOCKET sock) {
		int opt = 1;
		setsockopt(sock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
			reinterpret_cast<const char*>(&opt), sizeof(opt));
	});

	register_handlers(svr);

	auth::revoke_all_sessions();
	auth::reset_login_rate_limit();
	authentic_pin = generate_random_token(6, "0123456789");

	std::cout << "=================================================" << std::endl;
	std::cout << "Responder by STA " << VERSION << std::endl;
	std::cout << get_compile_info() << std::endl;
	std::cout << "=================================================" << std::endl;
	std::cout << "Server initialized. Check the desktop window or console for login PIN." << std::endl;
	std::cout << "=================================================" << std::endl;
	logging::write_console_only("PIN code for login: " + authentic_pin);
}

void prepare_start()
{
	auth::reset_login_rate_limit();
	std::lock_guard<std::mutex> lock(g_stop_mutex);
	g_stop_requested = false;
	g_stop_dispatched = false;
}

bool start()
{
	{
		std::lock_guard<std::mutex> lock(g_state_mutex);
		g_last_error.clear();
	}
	{
		std::lock_guard<std::mutex> lock(g_stop_mutex);
		if (g_stop_requested)
			return false;
		// 复位上次绑定/运行失败可能遗留的 is_decommissioned 标志，确保 GUI 可直接重试上线
		if (!g_server.is_running())
			g_server.stop();
		g_in_start = true;
	}

	struct StartScopeGuard
	{
		~StartScopeGuard()
		{
			std::lock_guard<std::mutex> lock(g_stop_mutex);
			g_in_start = false;
			g_stop_cv.notify_all();
		}
	} start_guard;

	const int listen_port = port();
	std::cout << "Starting server on port " << listen_port << " ..." << std::endl;

	// listen 在绑定失败（如端口已被占用）时返回 false，同时 httplib 会置 is_decommissioned=true
	bool ok = g_server.listen("0.0.0.0", listen_port);

	if (ok)
	{
		std::cout << "Server stopped." << std::endl;
		return true;
	}

	{
		std::lock_guard<std::mutex> lock(g_stop_mutex);
		if (!g_server.is_running())
			g_server.stop();
	}

	std::string msg = "Failed to start server on port " + std::to_string(listen_port) +
		". The port may already be in use or access was denied.";
	{
		std::lock_guard<std::mutex> lock(g_state_mutex);
		g_last_error = msg;
	}
	std::cout << "ERROR: " << msg << std::endl;
	return false;
}

void stop()
{
	auth::revoke_all_sessions();
	cancel_web_problem_review_jobs();
	cancel_web_ai_authoring_jobs();
	std::unique_lock<std::mutex> lock(g_stop_mutex);
	g_stop_requested = true;
	if (g_stop_dispatched && g_server.is_running())
		return;
	while (g_in_start && !g_server.is_running())
	{
		g_stop_cv.wait_for(lock, std::chrono::milliseconds(5));
	}
	if (g_server.is_running())
	{
		if (!g_stop_dispatched)
		{
			g_stop_dispatched = true;
			g_server.stop();
		}
	}
	else if (!g_in_start)
	{
		g_server.stop();
	}
}

bool is_running()
{
	return g_server.is_running();
}

std::string last_error()
{
	std::lock_guard<std::mutex> lock(g_state_mutex);
	return g_last_error;
}

} // namespace server_core
