// gui_main.cpp : Responder 桌面管理主窗口（消息循环、四栏导航与服务/题库状态绑定）。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

// 注意：httplib.h 会引入 winsock2.h，必须先于 Windows.h 包含。
#include "server_core.h"

#include "gui_theme.h"
#include "gui_controls.h"
#include "question_dialog.h"

#include <commdlg.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <atomic>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "responder_problem.h"
#include "problem_bank_service.h"
#include "problem_upload.h"
#include "responder_pages.h"
#include "functions.h"
#include "logging.h"
#include "responder_competition.h"

#pragma comment(lib, "comctl32.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "dwmapi.lib")

extern problem_list pl;
extern problem_list pl_unused;

namespace
{
	using namespace gui;

	const ProblemBankService g_bank_service;
	const wchar_t* const prefsFile = L".\\data\\desktop.ini";

	int currentPage = NavService;
	bool followLog = true;

	HWND g_status = nullptr;
	HWND g_url_local = nullptr;
	HWND g_url_lan = nullptr;
	HWND g_pin = nullptr;
	HWND g_stats = nullptr;
	HWND g_log = nullptr;
	HWND g_hint = nullptr;
	HWND g_btn_start = nullptr;
	HWND g_btn_stop = nullptr;
	HWND g_btn_copy_local = nullptr;
	HWND g_btn_copy_lan = nullptr;
	HWND g_btn_copy_pin = nullptr;
	HWND g_btn_convert = nullptr;
	HWND g_btn_merge = nullptr;
	HWND g_btn_dedup = nullptr;
	HWND g_btn_backup = nullptr;
	HWND g_btn_browser = nullptr;

	std::thread g_op_thread;
	bool g_close_pending = false;
	std::atomic<bool> g_op_running{ false };
	std::atomic<bool> g_stopping{ false };
	std::atomic<bool> g_starting{ false };
	std::string g_last_shown_pin;
	int g_status_kind = -1; // 0=离线 1=在线 2=过渡 3=错误
	std::wstring g_status_text;
	ULONGLONG g_copy_feedback_until[3] = { 0, 0, 0 };
	bool g_search_focused = false;
	int g_bank_filter = 0; // 0=全部题型 1=选择题 2=填空题 3=信息题

	RECT g_panel{};
	RECT g_card_log = { 0, 0, 0, 0 };
	RECT g_box_url_local = { 0, 0, 0, 0 };
	RECT g_box_url_lan = { 0, 0, 0, 0 };
	RECT g_box_pin = { 0, 0, 0, 0 };
	RECT g_box_log = { 0, 0, 0, 0 };
	RECT g_box_search = { 0, 0, 0, 0 };
	RECT g_box_bank_list = { 0, 0, 0, 0 };
	RECT g_box_match_list = { 0, 0, 0, 0 };

	std::vector<ProblemRecord> visibleQuestions;

	void TriggerCopyFeedback(HWND hwnd, int index, int btnId)
	{
		g_copy_feedback_until[index] = GetTickCount64() + 1500;
		SetText(GetDlgItem(hwnd, btnId), L"✓ 已复制");
		InvalidateRect(GetDlgItem(hwnd, btnId), nullptr, FALSE);
	}

	void AppendLog(const std::wstring& line)
	{
		if (!g_log) return;
		DWORD start = 0, end = 0;
		const int firstLine = static_cast<int>(SendMessageW(g_log, EM_GETFIRSTVISIBLELINE, 0, 0));
		if (!followLog) SendMessageW(g_log, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
		int len = GetWindowTextLengthW(g_log);
		SendMessageW(g_log, EM_SETSEL, static_cast<WPARAM>(len), static_cast<LPARAM>(len));
		std::wstring text = line + L"\r\n";
		SendMessageW(g_log, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(text.c_str()));
		if (followLog)
		{
			SendMessageW(g_log, EM_SCROLLCARET, 0, 0);
		}
		else
		{
			SendMessageW(g_log, EM_SETSEL, start, end);
			SendMessageW(g_log, EM_LINESCROLL, 0, firstLine - SendMessageW(g_log, EM_GETFIRSTVISIBLELINE, 0, 0));
		}
	}

	void DrainLogToWindow()
	{
		std::vector<std::string> lines = logging::drain();
		for (const auto& l : lines)
			AppendLog(ToWide(l));
	}

	std::wstring SearchText(HWND hwnd)
	{
		HWND edit = GetDlgItem(hwnd, BankSearch);
		std::wstring text(static_cast<size_t>(GetWindowTextLengthW(edit)) + 1, L'\0');
		int length = GetWindowTextW(edit, text.data(), static_cast<int>(text.size()));
		text.resize(static_cast<size_t>(length));
		const auto first = text.find_first_not_of(L" \t\r\n　");
		if (first == std::wstring::npos) return {};
		return text.substr(first, text.find_last_not_of(L" \t\r\n　") - first + 1);
	}

	void FitBankColumns(HWND list)
	{
		if (!list) return;
		RECT lrc{};
		GetClientRect(list, &lrc);
		if (lrc.right <= 0) return;
		int avail = (std::max)(S(280), static_cast<int>(lrc.right));
		int c0 = S(50), c1 = S(72), c3 = S(50), c4 = S(66);
		int c2 = (std::max)(S(100), avail - c0 - c1 - c3 - c4);
		c4 = (std::max)(c4, avail - c0 - c1 - c2 - c3);
		const int widths[] = { c0, c1, c2, c3, c4 };
		for (int i = 0; i < 5; ++i) ListView_SetColumnWidth(list, i, widths[i]);
	}

	void FitMatchColumns(HWND list)
	{
		if (!list) return;
		RECT lrc{};
		GetClientRect(list, &lrc);
		if (lrc.right <= 0) return;
		int avail = (std::max)(S(280), static_cast<int>(lrc.right));
		int c1 = S(112), c2 = S(84);
		int c0 = (std::max)(S(120), avail - c1 - c2);
		c2 = (std::max)(c2, avail - c0 - c1);
		ListView_SetColumnWidth(list, 0, c0);
		ListView_SetColumnWidth(list, 1, c1);
		ListView_SetColumnWidth(list, 2, c2);
	}

	void RefreshBank(HWND hwnd, int selectType = -1, int selectId = 0)
	{
		HWND list = GetDlgItem(hwnd, BankList);
		int filter = g_bank_filter - 1;
		auto query = SearchText(hwnd);
		auto contains = [&](const std::wstring& field) {
			return !field.empty() && FindStringOrdinal(FIND_FROMSTART, field.data(), static_cast<int>(field.size()),
				query.data(), static_cast<int>(query.size()), TRUE) >= 0;
		};
		int selected = ListView_GetNextItem(list, -1, LVNI_SELECTED);
		if (selectType < 0 && selected >= 0 && static_cast<size_t>(selected) < visibleQuestions.size())
		{
			selectType = visibleQuestions[static_cast<size_t>(selected)].type;
			selectId = visibleQuestions[static_cast<size_t>(selected)].id;
		}
		int used = 0;
		bool redraw = IsWindowVisible(list) != FALSE;
		if (redraw) SendMessageW(list, WM_SETREDRAW, FALSE, 0);
		ListView_DeleteAllItems(list);
		visibleQuestions.clear();

		auto append = [&](int type, const auto& items) {
			if (filter >= 0 && type != filter) return;
			for (const auto& [p, flag] : items)
			{
				auto id = std::to_wstring(p.id);
				auto stem = ToWide(p.content);
				auto question = bank_ops::to_record(type, p);
				if (!query.empty() && id != query && !contains(stem) && !contains(ToWide(p.answer))
					&& std::none_of(question.lines.begin(), question.lines.end(),
						[&](const auto& line) { return contains(ToWide(line)); }))
					continue;
				LVITEMW item{};
				item.mask = LVIF_TEXT;
				item.pszText = id.data();
				item.iItem = static_cast<int>(visibleQuestions.size());
				int row = ListView_InsertItem(list, &item);
				auto level = std::to_wstring(p.complexity);
				ListView_SetItemText(list, row, 1, const_cast<wchar_t*>(typeNames[type]));
				ListView_SetItemText(list, row, 2, stem.data());
				ListView_SetItemText(list, row, 3, level.data());
				ListView_SetItemText(list, row, 4, const_cast<wchar_t*>(flag ? L"已用" : L"未用"));
				visibleQuestions.push_back(std::move(question));
				if (flag) ++used;
				if (type == selectType && p.id == selectId)
				{
					ListView_SetItemState(list, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
					ListView_EnsureVisible(list, row, FALSE);
				}
			}
		};
		{
			std::lock_guard lock(problem_bank_mutex);
			append(0, pl.choice_problems);
			append(1, pl.completion_problems);
			append(2, pl.info_problems);
		}
		if (redraw)
		{
			FitBankColumns(list);
			SendMessageW(list, WM_SETREDRAW, TRUE, 0);
			RedrawWindow(list, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
		}
		if (!query.empty() && visibleQuestions.empty())
		{
			SetText(g_stats, L"没有匹配的题目，请更换关键词或题型。");
			return;
		}
		SetText(g_stats, (query.empty() ? L"共 " : L"找到 ") + std::to_wstring(visibleQuestions.size()) + L" 题    ·    未用 "
			+ std::to_wstring(visibleQuestions.size() - static_cast<size_t>(used)) + L"    ·    已用 " + std::to_wstring(used));
	}

	void OpenQuestion(HWND hwnd, bool adding)
	{
		if (g_op_running || g_close_pending) return;
		ProblemRecord original;
		if (adding)
		{
			original.type = (std::max)(0, g_bank_filter - 1);
		}
		else
		{
			int row = ListView_GetNextItem(GetDlgItem(hwnd, BankList), -1, LVNI_SELECTED);
			if (row < 0 || static_cast<size_t>(row) >= visibleQuestions.size()) return;
			original = visibleQuestions[static_cast<size_t>(row)];
		}

		QuestionDialogResult res = ShowQuestionDialog(hwnd, adding, original, g_bank_service, pl, pl_unused);
		if (!res.opened)
		{
			MessageBoxW(hwnd, L"无法打开题目编辑窗口。", L"题库管理", MB_ICONERROR);
		}
		if (res.saved)
		{
			if (g_bank_filter > 0 && g_bank_filter != res.type + 1)
			{
				g_bank_filter = res.type + 1;
				SetDlgItemTextW(hwnd, BankFilter, filterNames[g_bank_filter]);
			}
			AppendLog(adding ? L"已新增题目。" : L"已保存题目修改。");
		}
		RefreshBank(hwnd, res.type, res.id);
	}

	void SetOperationButtonsEnabled(BOOL enabled)
	{
		EnableWindow(g_btn_convert, enabled);
		EnableWindow(g_btn_merge, enabled);
		EnableWindow(g_btn_dedup, enabled);
		EnableWindow(g_btn_backup, enabled);
		HWND hwnd = GetParent(g_btn_backup);
		EnableWindow(GetDlgItem(hwnd, BankAdd), enabled);
		EnableWindow(GetDlgItem(hwnd, BankFilter), enabled);
		EnableWindow(GetDlgItem(hwnd, BankSearch), enabled);
		EnableWindow(GetDlgItem(hwnd, BankClearSearch), enabled);
		EnableWindow(GetDlgItem(hwnd, BankEdit), enabled &&
			ListView_GetNextItem(GetDlgItem(hwnd, BankList), -1, LVNI_SELECTED) >= 0);
	}

	std::string PickTextFile(HWND owner)
	{
		wchar_t buf[MAX_PATH] = { 0 };
		OPENFILENAMEW ofn = { 0 };
		ofn.lStructSize = sizeof(ofn);
		ofn.hwndOwner = owner;
		ofn.lpstrFile = buf;
		ofn.nMaxFile = MAX_PATH;
		ofn.lpstrFilter = L"题库文本文件 (*.txt)\0*.txt\0所有文件 (*.*)\0*.*\0";
		ofn.nFilterIndex = 1;
		ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;

		if (!GetOpenFileNameW(&ofn))
			return "";
		return ToUtf8(buf);
	}

	bool StageUploadFile(const std::string& src)
	{
		CreateDirectoryA("data", NULL);
		CreateDirectoryA(g_bank_service.paths().upload_dir.c_str(), NULL);
		return StageProblemUpload(std::filesystem::path(ToWide(src)), g_bank_service.paths().upload_file);
	}

	void RunProblemOperation(int op, HWND hwnd)
	{
		struct OpDoneNotifier
		{
			HWND target;
			~OpDoneNotifier()
			{
				g_op_running = false;
				if (target) PostMessageW(target, WM_APP_OP_FINISHED, 0, 0);
			}
		} done{ hwnd };

		std::lock_guard bank_lock(problem_bank_mutex);

		try
		{
			ProblemBankService::OperationResult res;
			if (op == IDC_BTN_BACKUP)
				res = g_bank_service.run_backup_unlocked(std::cout);
			else if (op == IDC_BTN_DEDUP)
				res = g_bank_service.run_dedup_unlocked(pl, pl_unused, std::cout);
			else if (op == IDC_BTN_CONVERT)
				res = g_bank_service.run_convert_unlocked(g_bank_service.paths().upload_file, pl, pl_unused, std::cout);
			else if (op == IDC_BTN_MERGE)
				res = g_bank_service.run_merge_unlocked(g_bank_service.paths().upload_file, pl, pl_unused, std::cout);

			if (!res.ok)
				std::cout << res.summary << std::endl;
			else if (op == IDC_BTN_DEDUP)
				std::cout << res.summary << std::endl;
		}
		catch (const std::exception& e)
		{
			std::cout << "发生异常：" << e.what() << std::endl;
		}
		catch (...)
		{
			std::cout << "发生未知异常。" << std::endl;
		}

		const std::string& upload_file = g_bank_service.paths().upload_file;
		if ((op == IDC_BTN_CONVERT || op == IDC_BTN_MERGE) && remove(upload_file.c_str()) != 0)
			std::cout << "警告：无法删除题库暂存文件 " << upload_file << std::endl;
		std::cout << "=== 操作结束 ===" << std::endl;
	}

	void ApplyServerState(HWND hwnd)
	{
		bool running = server_core::is_running();
		EnableWindow(GetDlgItem(hwnd, MatchOpen), running);

		int nextKind = 0;
		std::wstring nextStatusText = L"服务未启动";
		if (running)
		{
			nextKind = 1;
			nextStatusText = L"服务运行中";
			EnableWindow(g_btn_start, FALSE);
			EnableWindow(g_btn_stop, TRUE);
			EnableWindow(g_btn_browser, TRUE);

			std::string ip = get_first_ip();
			std::wstring localUrl = L"http://127.0.0.1:" + std::to_wstring(server_core::PORT);
			std::wstring lanUrl = ip.empty()
				? L"未检测到局域网地址"
				: L"http://" + ToWide(ip) + L":" + std::to_wstring(server_core::PORT);
			if (GetText(g_url_local) != localUrl) SetText(g_url_local, localUrl);
			if (GetText(g_url_lan) != lanUrl) SetText(g_url_lan, lanUrl);
			SetText(g_hint, L"前端电脑可通过局域网地址和登录 PIN 进入比赛。");

			std::string currentPin;
			{
				std::lock_guard<std::mutex> pin_lock(authentic_pin_mutex);
				currentPin = authentic_pin;
			}

			EnableWindow(g_btn_copy_local, TRUE);
			EnableWindow(g_btn_copy_lan, !ip.empty());
			EnableWindow(g_btn_copy_pin, !currentPin.empty());

			if (g_last_shown_pin != currentPin)
			{
				g_last_shown_pin = currentPin;
				SetText(g_pin, ToWide(g_last_shown_pin));
			}
		}
		else
		{
			EnableWindow(g_btn_start, g_close_pending ? FALSE : TRUE);
			EnableWindow(g_btn_stop, FALSE);
			EnableWindow(g_btn_browser, FALSE);
			EnableWindow(g_btn_copy_local, FALSE);
			EnableWindow(g_btn_copy_lan, FALSE);
			EnableWindow(g_btn_copy_pin, FALSE);
			if (GetText(g_url_local) != L"—") SetText(g_url_local, L"—");
			if (GetText(g_url_lan) != L"—") SetText(g_url_lan, L"—");
			if (GetText(g_pin) != L"—") SetText(g_pin, L"—");
			g_last_shown_pin.clear();

			std::string err = server_core::last_error();
			if (g_close_pending)
			{
				nextKind = 2;
				nextStatusText = L"正在退出…";
				SetText(g_hint, L"正在等待当前题库操作完成后退出…");
			}
			else if (!err.empty())
			{
				nextKind = 3;
				nextStatusText = L"启动失败";
				SetText(g_hint, ToWide(err));
			}
			else if (g_stopping)
			{
				nextKind = 2;
				nextStatusText = L"正在下线…";
				SetText(g_hint, L"正在下线…");
			}
			else if (g_starting)
			{
				nextKind = 2;
				nextStatusText = L"正在上线…";
				SetText(g_hint, L"正在上线…");
			}
			else
			{
				nextKind = 0;
				nextStatusText = L"服务未启动";
				SetText(g_hint, L"点击「上线」后，前端电脑即可连接。");
			}
		}

		if (g_status_kind != nextKind || g_status_text != nextStatusText)
		{
			g_status_kind = nextKind;
			g_status_text = nextStatusText;
			SetText(g_status, nextStatusText);
			InvalidateRect(g_status, nullptr, FALSE);
		}

		const ULONGLONG now = GetTickCount64();
		const int copyIds[3] = { IDC_BTN_COPY_LOCAL, IDC_BTN_COPY_LAN, IDC_BTN_COPY_PIN };
		const wchar_t* copyLabels[3] = { L"复制", L"复制地址", L"复制 PIN" };
		for (int i = 0; i < 3; ++i)
		{
			if (g_copy_feedback_until[i] && now >= g_copy_feedback_until[i])
			{
				g_copy_feedback_until[i] = 0;
				HWND btn = GetDlgItem(hwnd, copyIds[i]);
				SetText(btn, copyLabels[i]);
				InvalidateRect(btn, nullptr, FALSE);
			}
		}
	}

	void DoStart(HWND)
	{
		if (server_core::is_running() || g_starting)
			return;

		g_starting = true;
		g_stopping = false;
		SetText(g_hint, L"正在上线…");
		AppendLog(L"=== 正在启动服务 ===");

		std::thread([]() {
			server_core::start();
			g_starting = false;
		}).detach();
	}

	void DoStop()
	{
		if (g_stopping) return;
		g_stopping = true;
		AppendLog(L"=== 正在停止服务 ===");
		std::thread([]() {
			server_core::stop();
			g_stopping = false;
		}).detach();
	}

	void RefreshMatches(HWND hwnd)
	{
		HWND list = GetDlgItem(hwnd, MatchList);
		ListView_DeleteAllItems(list);
		int count = 0, failed = 0;
		try
		{
			for (const auto& guid : load_competition_list("data/competitions/list.json"))
			{
				if (!is_valid_competition_guid(guid))
				{
					++failed;
					continue;
				}
				std::ifstream input("data/competitions/" + guid + "/competition.json");
				auto record = json::parse(input, nullptr, false);
				if (!record.is_object() || !record.contains("name") || !record["name"].is_string())
				{
					++failed;
					continue;
				}
				auto name = ToWide(record["name"].get<std::string>());
				LVITEMW item{};
				item.mask = LVIF_TEXT;
				item.iItem = count;
				item.pszText = name.data();
				int row = ListView_InsertItem(list, &item);
				const wchar_t* states[] = { L"未开始", L"进行中", L"已暂停", L"已结束" };
				int state = record["competition_status"].is_number_integer() ? record["competition_status"].get<int>() : -1;
				auto teams = record["teams"].is_array() ? std::to_wstring(record["teams"].size()) : L"—";
				ListView_SetItemText(list, row, 1, const_cast<wchar_t*>(state >= 0 && state < 4 ? states[state] : L"未知"));
				ListView_SetItemText(list, row, 2, teams.data());
				++count;
			}
		}
		catch (const json::exception&)
		{
			++failed;
		}
		std::wstring summary = count ? L"共 " + std::to_wstring(count) + L" 场比赛" : L"暂无比赛记录";
		if (failed) summary += L"   ·   部分比赛数据无法读取";
		SetText(GetDlgItem(hwnd, MatchHint), summary);
		if (IsWindowVisible(list)) FitMatchColumns(list);
	}

	void LayoutControls(HWND hwnd)
	{
		RECT rc{};
		GetClientRect(hwnd, &rc);
		const int w = MulDiv(rc.right, 96, S(96));
		const int h = MulDiv(rc.bottom, 96, S(96));
		const int left = 198, panelW = w - left - 24, inner = panelW - 40;
		const int x = left + 20, rightEdge = x + inner;
		auto place = [&](int id, int px, int py, int width, int height, bool visible = true) {
			HWND ctl = GetDlgItem(hwnd, id);
			if (visible) MoveWindow(ctl, S(px), S(py), S(width), S(height), TRUE);
			ShowWindow(ctl, visible ? SW_SHOWNA : SW_HIDE);
		};
		place(Brand, 22, 22, 134, 34);
		place(BrandCaption, 23, 58, 134, 22);
		for (int i = 0; i < 4; ++i) place(NavService + i, 12, 108 + 50 * i, 150, 42);
		place(IDC_TITLE, left, 18, 220, 38);
		place(IDC_STATUS, w - 168, 22, 144, 32);

		const bool service = currentPage == NavService;
		const bool problems = currentPage == NavProblems;
		const bool matches = currentPage == NavMatches;
		const bool settings = currentPage == NavSettings;
		int panelBottom = matches || problems ? h - 24 : service ? 324 : 216;
		g_panel = { S(left), S(74), S(w - 24), S(panelBottom) };

		// 服务管理卡片
		place(IDC_STATIC_SVC, x, 96, 120, 26, service);
		place(IDC_BTN_BROWSER, rightEdge - 114, 90, 114, 34, service);
		place(IDC_BTN_STOP, rightEdge - 196, 90, 74, 34, service);
		place(IDC_BTN_START, rightEdge - 278, 90, 74, 34, service);

		place(IDC_STATIC_URL1, x, 145, 84, 24, service);
		g_box_url_local = { S(x + 90), S(141), S(rightEdge - 98), S(173) };
		place(IDC_URL_LOCAL, x + 100, 147, (std::max)(60, inner - 90 - 98 - 18), 20, service);
		place(IDC_BTN_COPY_LOCAL, rightEdge - 90, 141, 90, 32, service);

		place(IDC_STATIC_URL2, x, 185, 84, 24, service);
		g_box_url_lan = { S(x + 90), S(181), S(rightEdge - 98), S(213) };
		place(IDC_URL_LAN, x + 100, 187, (std::max)(60, inner - 90 - 98 - 18), 20, service);
		place(IDC_BTN_COPY_LAN, rightEdge - 90, 181, 90, 32, service);

		place(IDC_STATIC_PIN, x, 231, 84, 28, service);
		g_box_pin = { S(x + 90), S(224), S(rightEdge - 98), S(266) };
		place(IDC_LOGIN_PIN, x + 100, 230, (std::max)(60, inner - 90 - 98 - 20), 29, service);
		place(IDC_BTN_COPY_PIN, rightEdge - 90, 229, 90, 32, service);
		place(IDC_HINT, x, 282, inner, 24, service);

		// 题库管理卡片
		place(IDC_STATIC_PB1, x, 96, 110, 26, problems);
		place(BankSearchLabel, x, 143, 0, 0, false);
		g_box_search = { S(x), S(138), S(x + inner - 184), S(170) };
		place(BankSearch, x + 32, 144, (std::max)(60, inner - 184 - 40), 20, problems);
		place(BankClearSearch, x + inner - 176, 138, 58, 32, problems);
		place(BankFilter, x + inner - 110, 138, 110, 32, problems);
		place(BankEdit, rightEdge - 208, 90, 96, 34, problems);
		place(BankAdd, rightEdge - 104, 90, 104, 34, problems);
		g_box_bank_list = { S(x), S(180), S(x + inner), S(180 + (std::max)(46, h - 338)) };
		place(BankList, x + 3, 183, (std::max)(60, inner - 6), (std::max)(40, h - 344), problems);
		if (problems) FitBankColumns(GetDlgItem(hwnd, BankList));
		place(IDC_STATS, x, h - 150, inner, 24, problems);
		for (int i = 0; i < 4; ++i)
			place(IDC_BTN_CONVERT + i, x + i * (inner + 8) / 4, h - 114, (inner - 24) / 4, 34, problems);
		place(IDC_STATIC_PB2, x, h - 71, inner, 38, problems);

		// 日志卡片
		const int logY = panelBottom + 14;
		g_card_log = { S(left), S(logY), S(w - 24), S(h - 18) };
		g_box_log = { S(x), S(logY + 42), S(rightEdge), S(h - 32) };
		place(IDC_STATIC_LOG, x, logY + 12, inner, 24, service);
		place(IDC_LOG, x + 10, logY + 49, (std::max)(40, inner - 20), (std::max)(16, h - logY - 88), service);

		// 比赛管理卡片
		place(MatchTitle, x, 96, 150, 26, matches);
		place(MatchOpen, rightEdge - 216, 90, 122, 34, matches);
		place(MatchRefresh, rightEdge - 86, 90, 86, 34, matches);
		g_box_match_list = { S(x), S(142), S(x + inner), S(142 + (std::max)(46, h - 228)) };
		place(MatchList, x + 3, 145, (std::max)(60, inner - 6), (std::max)(40, h - 234), matches);
		if (matches) FitMatchColumns(GetDlgItem(hwnd, MatchList));
		place(MatchHint, x, h - 65, inner, 24, matches);

		// 设置卡片
		place(SettingsTitle, x, 96, inner, 26, settings);
		place(AutoScroll, x, 138, inner, 28, settings);
		place(SettingsHint, x, 178, inner, 24, settings);
	}

	void ApplyFonts(HWND hwnd)
	{
		const auto& fonts = Fonts();
		auto setMany = [&](const int* ids, size_t n, HFONT f) {
			for (size_t i = 0; i < n; ++i)
			{
				if (HWND c = GetDlgItem(hwnd, ids[i]))
					SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(f), FALSE);
			}
		};
		static const int titleIds[] = { Brand, IDC_TITLE };
		static const int sectIds[]  = { MatchTitle, SettingsTitle, IDC_STATIC_SVC, IDC_STATIC_PB1, IDC_STATIC_LOG };
		static const int smallIds[] = { BrandCaption, MatchHint, SettingsHint, IDC_STATUS, IDC_BTN_COPY_LOCAL,
			IDC_BTN_COPY_LAN, IDC_BTN_COPY_PIN, IDC_HINT, BankClearSearch, IDC_STATIC_PB2 };
		static const int uiIds[]    = { NavService, NavProblems, NavMatches, NavSettings, MatchOpen, MatchRefresh,
			MatchList, AutoScroll, IDC_STATIC_URL1, IDC_STATIC_URL2, IDC_STATIC_PIN, IDC_BTN_START, IDC_BTN_STOP,
			IDC_BTN_BROWSER, BankSearchLabel, BankSearch, BankFilter, BankEdit, BankAdd, BankList,
			IDC_BTN_CONVERT, IDC_BTN_MERGE, IDC_BTN_DEDUP, IDC_BTN_BACKUP };
		static const int monoIds[]  = { IDC_URL_LOCAL, IDC_URL_LAN, IDC_LOG };
		static const int statIds[]  = { IDC_STATS };
		static const int pinIds[]   = { IDC_LOGIN_PIN };

		setMany(titleIds, _countof(titleIds), fonts.title);
		setMany(sectIds,  _countof(sectIds),  fonts.sect);
		setMany(smallIds, _countof(smallIds), fonts.smallFont);
		setMany(uiIds,    _countof(uiIds),    fonts.ui);
		setMany(monoIds,  _countof(monoIds),  fonts.mono);
		setMany(statIds,  _countof(statIds),  fonts.stat);
		setMany(pinIds,   _countof(pinIds),   fonts.pin);
	}

	void DrawCard(HWND hwnd)
	{
		PAINTSTRUCT ps{};
		HDC dc = BeginPaint(hwnd, &ps);

		RECT rc{};
		GetClientRect(hwnd, &rc);
		int w = rc.right - rc.left;
		int h = rc.bottom - rc.top;
		if (w <= 0 || h <= 0)
		{
			EndPaint(hwnd, &ps);
			return;
		}

		HDC memDC = CreateCompatibleDC(dc);
		HBITMAP memBmp = CreateCompatibleBitmap(dc, w, h);
		HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

		HBRUSH bg = CreateSolidBrush(theme::BG);
		FillRect(memDC, &rc, bg);
		DeleteObject(bg);

		RECT sidebar = { 0, 0, S(174), rc.bottom };
		FillRect(memDC, &sidebar, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
		HBRUSH line = CreateSolidBrush(theme::BORDER);
		RECT divider = { sidebar.right - 1, 0, sidebar.right, rc.bottom };
		FillRect(memDC, &divider, line);
		DeleteObject(line);

		{
			Gdiplus::Graphics g(memDC);
			g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
			g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);

			FillRoundRectAA(g, g_panel, static_cast<float>(S(12)), theme::CARD, theme::BORDER, 1.0f, true);

			if (currentPage == NavService)
			{
				FillRoundRectAA(g, g_card_log, static_cast<float>(S(12)), theme::CARD, theme::BORDER, 1.0f, true);
				FillRoundRectAA(g, g_box_url_local, static_cast<float>(S(8)), theme::FIELD, theme::BORDER, 1.0f, false);
				FillRoundRectAA(g, g_box_url_lan, static_cast<float>(S(8)), theme::FIELD, theme::BORDER, 1.0f, false);
				FillRoundRectAA(g, g_box_pin, static_cast<float>(S(8)), theme::ACCENT_SOFT, theme::ACCENT_BORDER, 1.0f, false);
				FillRoundRectAA(g, g_box_log, static_cast<float>(S(8)), theme::FIELD, theme::BORDER, 1.0f, false);
			}
			else if (currentPage == NavProblems)
			{
				COLORREF sBorder = g_search_focused ? theme::ACCENT : theme::BORDER;
				FillRoundRectAA(g, g_box_search, static_cast<float>(S(8)), theme::FIELD, sBorder, g_search_focused ? 1.5f : 1.0f, false);
				FillRoundRectAA(g, g_box_bank_list, static_cast<float>(S(8)), theme::CARD, theme::BORDER, 1.0f, false);
			}
			else if (currentPage == NavMatches)
			{
				FillRoundRectAA(g, g_box_match_list, static_cast<float>(S(8)), theme::CARD, theme::BORDER, 1.0f, false);
			}
		}

		const auto& fonts = Fonts();
		if (currentPage == NavProblems && fonts.icon)
		{
			SetBkMode(memDC, TRANSPARENT);
			SetTextColor(memDC, g_search_focused ? theme::ACCENT : theme::TEXT_MUTED);
			HGDIOBJ prev = SelectObject(memDC, fonts.icon);
			RECT iconRc = { g_box_search.left + S(10), g_box_search.top, g_box_search.left + S(30), g_box_search.bottom };
			const wchar_t searchGlyph = 0xE721;
			DrawTextW(memDC, &searchGlyph, 1, &iconRc, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
			SelectObject(memDC, prev);
		}

		BitBlt(dc, 0, 0, w, h, memDC, 0, 0, SRCCOPY);
		SelectObject(memDC, oldBmp);
		DeleteObject(memBmp);
		DeleteDC(memDC);

		EndPaint(hwnd, &ps);
	}

	LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
	{
		switch (msg)
		{
		case WM_CREATE:
		{
			SetDpiScale(GetWindowDpi(hwnd) / 96.0);
			ApplyDwmTheme(hwnd);
			CreateFonts();
			const auto& fonts = Fonts();

			Mk(hwnd, L"STATIC", L"Responder", SS_LEFT, 0, 0, 0, 0, Brand, fonts.title);
			Mk(hwnd, L"STATIC", L"STA  /  竞赛控制台", SS_LEFT, 0, 0, 0, 0, BrandCaption, fonts.smallFont);
			for (int i = 0; i < 4; ++i)
				Mk(hwnd, L"BUTTON", pageNames[i], BS_OWNERDRAW, 0, 0, 0, 0, NavService + i, fonts.ui);
			Mk(hwnd, L"STATIC", pageNames[0], SS_LEFT | SS_CENTERIMAGE, 0, 0, 0, 0, IDC_TITLE, fonts.title);
			Mk(hwnd, L"STATIC", L"本机比赛记录", SS_LEFT, 0, 0, 0, 0, MatchTitle, fonts.sect);
			Mk(hwnd, L"BUTTON", L"打开比赛管理", BS_OWNERDRAW, 0, 0, 0, 0, MatchOpen, fonts.ui);
			Mk(hwnd, L"BUTTON", L"刷新", BS_OWNERDRAW, 0, 0, 0, 0, MatchRefresh, fonts.ui);
			Mk(hwnd, L"STATIC", L"", SS_LEFT, 0, 0, 0, 0, MatchHint, fonts.smallFont);

			HWND list = Mk(hwnd, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER | WS_TABSTOP,
				0, 0, 0, 0, MatchList, fonts.ui);
			ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
			SetWindowTheme(list, L"Explorer", nullptr);
			ListView_SetBkColor(list, theme::CARD);
			ListView_SetTextBkColor(list, theme::CARD);
			ListView_SetTextColor(list, theme::TEXT);
			SetWindowSubclass(list, ListHeaderSubclass, 1, 0);
			const wchar_t* columns[] = { L"比赛名称", L"比赛状态", L"队伍数" };
			for (int i = 0; i < 3; ++i)
			{
				LVCOLUMNW col{};
				col.mask = LVCF_TEXT | LVCF_WIDTH;
				col.cx = S(100);
				col.pszText = const_cast<wchar_t*>(columns[i]);
				ListView_InsertColumn(list, i, &col);
			}

			Mk(hwnd, L"STATIC", L"日志显示", SS_LEFT, 0, 0, 0, 0, SettingsTitle, fonts.sect);
			Mk(hwnd, L"BUTTON", L"自动滚动到最新日志", BS_AUTOCHECKBOX, 0, 0, 0, 0, AutoScroll, fonts.ui);
			Mk(hwnd, L"STATIC", L"关闭后，可在服务管理中停留在当前日志位置。", SS_LEFT, 0, 0, 0, 0, SettingsHint, fonts.smallFont);
			followLog = GetPrivateProfileIntW(L"Window", L"FollowLog", 1, prefsFile) != 0;
			CheckDlgButton(hwnd, AutoScroll, followLog ? BST_CHECKED : BST_UNCHECKED);
			g_status = Mk(hwnd, L"STATIC", L"服务未启动", SS_OWNERDRAW, 0, 0, 0, 0, IDC_STATUS, fonts.smallFont);

			// ---- 服务状态卡片 ----
			Mk(hwnd, L"STATIC", L"服务状态", SS_LEFT, 0, 0, 0, 0, IDC_STATIC_SVC, fonts.sect);
			Mk(hwnd, L"STATIC", L"本机地址", SS_LEFT | SS_CENTERIMAGE, 0, 0, 0, 0, IDC_STATIC_URL1, fonts.ui);
			Mk(hwnd, L"STATIC", L"局域网地址", SS_LEFT | SS_CENTERIMAGE, 0, 0, 0, 0, IDC_STATIC_URL2, fonts.ui);
			Mk(hwnd, L"STATIC", L"登录 PIN", SS_LEFT | SS_CENTERIMAGE, 0, 0, 0, 0, IDC_STATIC_PIN, fonts.ui);

			g_url_local = Mk(hwnd, L"EDIT", L"—", ES_READONLY | ES_AUTOHSCROLL, 0, 0, 0, 0, IDC_URL_LOCAL, fonts.mono);
			g_url_lan = Mk(hwnd, L"EDIT", L"—", ES_READONLY | ES_AUTOHSCROLL, 0, 0, 0, 0, IDC_URL_LAN, fonts.mono);
			g_pin = Mk(hwnd, L"EDIT", L"—", ES_READONLY | ES_CENTER, 0, 0, 0, 0, IDC_LOGIN_PIN, fonts.pin);

			g_btn_start = Mk(hwnd, L"BUTTON", L"上线", BS_OWNERDRAW, 0, 0, 0, 0, IDC_BTN_START, fonts.ui);
			g_btn_stop = Mk(hwnd, L"BUTTON", L"下线", BS_OWNERDRAW, 0, 0, 0, 0, IDC_BTN_STOP, fonts.ui);
			g_btn_browser = Mk(hwnd, L"BUTTON", L"打开浏览器", BS_OWNERDRAW, 0, 0, 0, 0, IDC_BTN_BROWSER, fonts.ui);
			g_btn_copy_local = Mk(hwnd, L"BUTTON", L"复制", BS_OWNERDRAW, 0, 0, 0, 0, IDC_BTN_COPY_LOCAL, fonts.smallFont);
			g_btn_copy_lan = Mk(hwnd, L"BUTTON", L"复制地址", BS_OWNERDRAW, 0, 0, 0, 0, IDC_BTN_COPY_LAN, fonts.smallFont);
			g_btn_copy_pin = Mk(hwnd, L"BUTTON", L"复制 PIN", BS_OWNERDRAW, 0, 0, 0, 0, IDC_BTN_COPY_PIN, fonts.smallFont);

			g_hint = Mk(hwnd, L"STATIC", L"点击「上线」后，前端电脑即可连接。", SS_LEFT, 0, 0, 0, 0, IDC_HINT, fonts.smallFont);

			// ---- 题库管理卡片 ----
			Mk(hwnd, L"STATIC", L"题目列表", SS_LEFT, 0, 0, 0, 0, IDC_STATIC_PB1, fonts.sect);
			Mk(hwnd, L"STATIC", L"搜索", SS_LEFT, 0, 0, 0, 0, BankSearchLabel, fonts.ui);
			HWND search = Mk(hwnd, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 0, 0, BankSearch, fonts.ui);
			SendMessageW(search, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(L"搜索题号、题干、答案、选项或线索"));
			Mk(hwnd, L"BUTTON", L"清空", BS_OWNERDRAW, 0, 0, 0, 0, BankClearSearch, fonts.smallFont);
			Mk(hwnd, L"BUTTON", filterNames[g_bank_filter], BS_OWNERDRAW, 0, 0, 0, 0, BankFilter, fonts.ui);
			Mk(hwnd, L"BUTTON", L"编辑选中题", BS_OWNERDRAW, 0, 0, 0, 0, BankEdit, fonts.ui);
			EnableWindow(GetDlgItem(hwnd, BankEdit), FALSE);
			Mk(hwnd, L"BUTTON", L"新增题目", BS_OWNERDRAW, 0, 0, 0, 0, BankAdd, fonts.ui);
			HWND bank = Mk(hwnd, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER | WS_TABSTOP,
				0, 0, 0, 0, BankList, fonts.ui);
			ListView_SetExtendedListViewStyle(bank, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
			SetWindowTheme(bank, L"Explorer", nullptr);
			ListView_SetBkColor(bank, theme::CARD);
			ListView_SetTextBkColor(bank, theme::CARD);
			ListView_SetTextColor(bank, theme::TEXT);
			SetWindowSubclass(bank, ListHeaderSubclass, 1, 0);
			const wchar_t* bankColumns[] = { L"题号", L"题型", L"题干", L"难度", L"状态" };
			for (int i = 0; i < 5; ++i)
			{
				LVCOLUMNW col{};
				col.mask = LVCF_TEXT | LVCF_WIDTH;
				col.cx = S(80);
				col.pszText = const_cast<wchar_t*>(bankColumns[i]);
				ListView_InsertColumn(bank, i, &col);
			}
			g_stats = Mk(hwnd, L"STATIC", L"", SS_LEFT, 0, 0, 0, 0, IDC_STATS, fonts.stat);
			Mk(hwnd, L"STATIC",
				L"转换会替换整库，合并仅追加新题。修改前自动备份至 data\\problems_backup\\。",
				SS_LEFT, 0, 0, 0, 0, IDC_STATIC_PB2, fonts.smallFont);

			g_btn_convert = Mk(hwnd, L"BUTTON", L"转换题库…", BS_OWNERDRAW, 0, 0, 0, 0, IDC_BTN_CONVERT, fonts.ui);
			g_btn_merge = Mk(hwnd, L"BUTTON", L"合并题库…", BS_OWNERDRAW, 0, 0, 0, 0, IDC_BTN_MERGE, fonts.ui);
			g_btn_dedup = Mk(hwnd, L"BUTTON", L"去除重复题", BS_OWNERDRAW, 0, 0, 0, 0, IDC_BTN_DEDUP, fonts.ui);
			g_btn_backup = Mk(hwnd, L"BUTTON", L"立即备份", BS_OWNERDRAW, 0, 0, 0, 0, IDC_BTN_BACKUP, fonts.ui);

			// ---- 日志卡片 ----
			Mk(hwnd, L"STATIC", L"运行日志", SS_LEFT, 0, 0, 0, 0, IDC_STATIC_LOG, fonts.sect);
			g_log = Mk(hwnd, L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | ES_LEFT,
				0, 0, 0, 0, IDC_LOG, fonts.mono);

			LayoutControls(hwnd);
			ApplyServerState(hwnd);
			AppendLog(L"Responder 管理程序已启动。");
			return 0;
		}

		case WM_SIZE:
			if (wp != SIZE_MINIMIZED)
			{
				LayoutControls(hwnd);
				InvalidateRect(hwnd, nullptr, TRUE);
			}
			return 0;

		case WM_DPICHANGED:
		{
			UINT dpi = HIWORD(wp);
			if (dpi == 0) dpi = GetWindowDpi(hwnd);
			SetDpiScale(dpi / 96.0);
			DestroyFonts();
			CreateFonts();
			ApplyFonts(hwnd);
			UpdateWindowIcons(hwnd, dpi);
			if (const RECT* rc = reinterpret_cast<const RECT*>(lp))
			{
				SetWindowPos(hwnd, nullptr, rc->left, rc->top,
					rc->right - rc->left, rc->bottom - rc->top,
					SWP_NOZORDER | SWP_NOACTIVATE);
			}
			LayoutControls(hwnd);
			InvalidateRect(hwnd, nullptr, TRUE);
			return 0;
		}

		case WM_GETMINMAXINFO:
		{
			auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
			mmi->ptMinTrackSize.x = S(760);
			mmi->ptMinTrackSize.y = S(560);
			return 0;
		}

		case WM_ERASEBKGND:
			return 1;

		case WM_PAINT:
			DrawCard(hwnd);
			return 0;

		case WM_DRAWITEM:
			DrawButton(reinterpret_cast<LPDRAWITEMSTRUCT>(lp), currentPage, g_copy_feedback_until, g_status_kind, g_status_text);
			return TRUE;

		case WM_CTLCOLORBTN:
		case WM_CTLCOLORSTATIC:
		{
			HDC dc = reinterpret_cast<HDC>(wp);
			HWND ctl = reinterpret_cast<HWND>(lp);
			SetBkMode(dc, TRANSPARENT);

			int ctlId = GetDlgCtrlID(ctl);
			if (ctlId == Brand || ctl == g_pin) SetTextColor(dc, theme::ACCENT);
			else if (ctlId == IDC_TITLE || ctlId == IDC_STATIC_SVC || ctlId == IDC_STATIC_PB1 || ctlId == MatchTitle || ctlId == SettingsTitle || ctlId == IDC_STATIC_LOG || ctl == g_log) SetTextColor(dc, theme::TEXT);
			else if (ctl == g_hint) SetTextColor(dc, server_core::last_error().empty() ? theme::TEXT_SUB : theme::WARN);
			else if (ctl == g_stats) SetTextColor(dc, theme::TEXT);
			else SetTextColor(dc, theme::TEXT_SUB);

			if (ctlId == IDC_TITLE)
			{
				static HBRUSH header = CreateSolidBrush(theme::BG);
				return reinterpret_cast<LRESULT>(header);
			}
			if (ctl == g_url_local || ctl == g_url_lan)
			{
				SetBkMode(dc, OPAQUE);
				SetBkColor(dc, theme::FIELD);
				SetTextColor(dc, theme::TEXT);
				static HBRUSH roFieldBr = CreateSolidBrush(theme::FIELD);
				return reinterpret_cast<LRESULT>(roFieldBr);
			}
			if (ctl == g_pin)
			{
				SetBkMode(dc, OPAQUE);
				SetBkColor(dc, theme::ACCENT_SOFT);
				SetTextColor(dc, theme::ACCENT_DN);
				static HBRUSH roPinBr = CreateSolidBrush(theme::ACCENT_SOFT);
				return reinterpret_cast<LRESULT>(roPinBr);
			}
			if (ctl == g_log)
			{
				SetBkMode(dc, OPAQUE);
				SetBkColor(dc, theme::FIELD);
				SetTextColor(dc, theme::TEXT);
				static HBRUSH roLogBr = CreateSolidBrush(theme::FIELD);
				return reinterpret_cast<LRESULT>(roLogBr);
			}
			static HBRUSH cardBr = CreateSolidBrush(theme::CARD);
			return reinterpret_cast<LRESULT>(cardBr);
		}

		case WM_SETCURSOR:
		{
			HWND target = reinterpret_cast<HWND>(wp);
			if (target && IsWindowEnabled(target))
			{
				wchar_t cls[32] = { 0 };
				GetClassNameW(target, cls, 32);
				if (_wcsicmp(cls, L"Button") == 0)
				{
					SetCursor(LoadCursorW(nullptr, IDC_HAND));
					return TRUE;
				}
			}
			break;
		}

		case WM_CTLCOLOREDIT:
		{
			HDC dc = reinterpret_cast<HDC>(wp);
			HWND ctl = reinterpret_cast<HWND>(lp);
			SetBkMode(dc, OPAQUE);
			if (ctl == g_log)
			{
				SetBkColor(dc, theme::FIELD);
				SetTextColor(dc, theme::TEXT);
				static HBRUSH logBr = CreateSolidBrush(theme::FIELD);
				return reinterpret_cast<LRESULT>(logBr);
			}
			if (ctl == g_pin)
			{
				SetBkColor(dc, theme::ACCENT_SOFT);
				SetTextColor(dc, theme::ACCENT_DN);
				static HBRUSH pinBr = CreateSolidBrush(theme::ACCENT_SOFT);
				return reinterpret_cast<LRESULT>(pinBr);
			}
			SetBkColor(dc, theme::FIELD);
			SetTextColor(dc, theme::TEXT);
			static HBRUSH fieldBr = CreateSolidBrush(theme::FIELD);
			return reinterpret_cast<LRESULT>(fieldBr);
		}

		case WM_NOTIFY:
		{
			auto* note = reinterpret_cast<NMHDR*>(lp);
			if (note->idFrom == BankList)
			{
				if (note->code == LVN_ITEMCHANGED)
					EnableWindow(GetDlgItem(hwnd, BankEdit), !g_op_running && !g_close_pending && ListView_GetNextItem(note->hwndFrom, -1, LVNI_SELECTED) >= 0);
				if (note->code == NM_DBLCLK || note->code == NM_RETURN) OpenQuestion(hwnd, false);
			}
			break;
		}

		case WM_COMMAND:
		{
			int id = LOWORD(wp);
			if (id >= NavService && id <= NavSettings && HIWORD(wp) == BN_CLICKED)
			{
				currentPage = id;
				SetText(GetDlgItem(hwnd, IDC_TITLE), pageNames[id - NavService]);
				if (id == NavMatches) RefreshMatches(hwnd);
				if (id == NavProblems && !g_op_running) RefreshBank(hwnd);
				LayoutControls(hwnd);
				RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
				return 0;
			}
			switch (id)
			{
			case BankAdd:
			case BankEdit:
				OpenQuestion(hwnd, id == BankAdd);
				return 0;
			case BankFilter:
				if (HIWORD(wp) == BN_CLICKED && !g_op_running && !g_close_pending)
				{
					int picked = ShowDropdownMenu(hwnd, reinterpret_cast<HWND>(lp), filterNames, 4, g_bank_filter);
					if (picked >= 0 && picked != g_bank_filter)
					{
						g_bank_filter = picked;
						SetDlgItemTextW(hwnd, BankFilter, filterNames[g_bank_filter]);
						InvalidateRect(reinterpret_cast<HWND>(lp), nullptr, FALSE);
						RefreshBank(hwnd);
					}
				}
				return 0;
			case BankSearch:
				if (HIWORD(wp) == EN_SETFOCUS || HIWORD(wp) == EN_KILLFOCUS)
				{
					g_search_focused = (HIWORD(wp) == EN_SETFOCUS);
					InvalidateRect(hwnd, &g_box_search, FALSE);
				}
				if (HIWORD(wp) == EN_CHANGE && currentPage == NavProblems && !g_op_running && !g_close_pending)
					RefreshBank(hwnd);
				return 0;
			case BankClearSearch:
				SetDlgItemTextW(hwnd, BankSearch, L"");
				SetFocus(GetDlgItem(hwnd, BankSearch));
				return 0;
			case MatchRefresh:
				RefreshMatches(hwnd);
				return 0;
			case AutoScroll:
				if (HIWORD(wp) == BN_CLICKED)
				{
					followLog = IsDlgButtonChecked(hwnd, AutoScroll) == BST_CHECKED;
					if (!WritePrivateProfileStringW(L"Window", L"FollowLog", followLog ? L"1" : L"0", prefsFile))
						MessageBoxW(hwnd, L"设置已在本次运行中生效，但无法保存到 data 目录。", L"设置", MB_ICONINFORMATION);
				}
				return 0;
			case IDC_BTN_START:
				if (!g_close_pending) DoStart(hwnd);
				return 0;
			case IDC_BTN_STOP:
				if (!g_close_pending) DoStop();
				return 0;
			case IDC_BTN_COPY_LOCAL:
				if (CopyTextToClipboard(hwnd, GetText(g_url_local)))
					TriggerCopyFeedback(hwnd, 0, IDC_BTN_COPY_LOCAL);
				return 0;
			case IDC_BTN_COPY_LAN:
				if (CopyTextToClipboard(hwnd, GetText(g_url_lan)))
					TriggerCopyFeedback(hwnd, 1, IDC_BTN_COPY_LAN);
				return 0;
			case IDC_BTN_COPY_PIN:
				if (CopyTextToClipboard(hwnd, GetText(g_pin)))
					TriggerCopyFeedback(hwnd, 2, IDC_BTN_COPY_PIN);
				return 0;
			case MatchOpen:
			case IDC_BTN_BROWSER:
			{
				std::wstring url = L"http://127.0.0.1:" + std::to_wstring(server_core::PORT);
				if (id == MatchOpen) url += L"/main";
				ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
				return 0;
			}
			case IDC_BTN_CONVERT:
			case IDC_BTN_MERGE:
			{
				if (g_op_running || g_close_pending) return 0;
				std::string file = PickTextFile(hwnd);
				if (file.empty()) return 0;
				if (!StageUploadFile(file))
				{
					MessageBoxW(hwnd, L"无法复制题库文件。请选择可读取的源文件，并避开程序的 upload.txt 暂存文件。", L"错误", MB_ICONERROR);
					return 0;
				}
				if (g_op_thread.joinable()) g_op_thread.join();
				g_op_running = true;
				SetOperationButtonsEnabled(FALSE);
				AppendLog(L"已载入文件：" + ToWide(file));
				g_op_thread = std::thread(RunProblemOperation, id, hwnd);
				return 0;
			}
			case IDC_BTN_DEDUP:
			case IDC_BTN_BACKUP:
			{
				if (g_op_running || g_close_pending) return 0;
				if (id == IDC_BTN_DEDUP)
				{
					if (MessageBoxW(hwnd,
						L"将对当前题库去除重复题并重新编号。\n操作前会自动备份到 data\\problems_backup\\。\n\n确定继续？",
						L"确认", MB_ICONQUESTION | MB_YESNO) != IDYES)
						return 0;
				}
				if (g_op_running || g_close_pending) return 0;
				if (g_op_thread.joinable()) g_op_thread.join();
				g_op_running = true;
				SetOperationButtonsEnabled(FALSE);
				g_op_thread = std::thread(RunProblemOperation, id, hwnd);
				return 0;
			}
			}
			return 0;
		}

		case WM_APP_OP_FINISHED:
		{
			if (!g_op_running)
			{
				if (g_op_thread.joinable())
					g_op_thread.join();
				DrainLogToWindow();
				if (g_close_pending)
				{
					DestroyWindow(hwnd);
					return 0;
				}
				if (!IsWindowEnabled(g_btn_backup))
				{
					SetOperationButtonsEnabled(TRUE);
					if (currentPage == NavProblems) RefreshBank(hwnd);
				}
			}
			return 0;
		}

		case WM_CLOSE:
		{
			if (g_close_pending)
				return 0;
			if (server_core::is_running())
			{
				if (MessageBoxW(hwnd, L"服务正在运行，退出将自动下线。确定退出？",
					L"确认退出", MB_ICONQUESTION | MB_YESNO) != IDYES)
					return 0;
				server_core::stop();
			}
			if (g_op_running)
			{
				g_close_pending = true;
				SetOperationButtonsEnabled(FALSE);
				EnableWindow(g_btn_start, FALSE);
				EnableWindow(g_btn_stop, FALSE);
				EnableWindow(g_btn_browser, FALSE);
				EnableWindow(GetDlgItem(hwnd, MatchOpen), FALSE);
				SetText(g_hint, L"正在等待当前题库操作完成后退出…");
				AppendLog(L"正在等待当前题库操作完成后再退出…");
				return 0;
			}
			if (g_op_thread.joinable())
				g_op_thread.join();
			DestroyWindow(hwnd);
			return 0;
		}

		case WM_DESTROY:
			if (g_op_thread.joinable())
				g_op_thread.join();
			DestroyFonts();
			PostQuitMessage(0);
			return 0;
		}
		return DefWindowProcW(hwnd, msg, wp, lp);
	}
}

int RunGui()
{
	using namespace gui;
	InitDpiScale();

	Gdiplus::GdiplusStartupInput gdipInput;
	ULONG_PTR gdipToken = 0;
	Gdiplus::GdiplusStartup(&gdipToken, &gdipInput, nullptr);

	INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES };
	InitCommonControlsEx(&icc);

	HINSTANCE hInst = GetModuleHandleW(nullptr);
	HICON hBigIcon = reinterpret_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(IDI_RESPONDER), IMAGE_ICON,
		GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
	HICON hSmIcon = reinterpret_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(IDI_RESPONDER), IMAGE_ICON,
		GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
	if (!hBigIcon) hBigIcon = reinterpret_cast<HICON>(LoadImageW(nullptr, IDI_APPLICATION, IMAGE_ICON, 0, 0, LR_SHARED));
	if (!hSmIcon) hSmIcon = hBigIcon;

	WNDCLASSEXW wc = { 0 };
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW;
	wc.lpfnWndProc = WndProc;
	wc.hInstance = hInst;
	wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
	wc.hbrBackground = CreateSolidBrush(theme::BG);
	wc.lpszClassName = L"ResponderManagerWnd";
	wc.hIcon = hBigIcon;
	wc.hIconSm = hSmIcon;
	if (!RegisterClassExW(&wc))
	{
		if (gdipToken) Gdiplus::GdiplusShutdown(gdipToken);
		MessageBoxW(nullptr, L"窗口类注册失败。", L"错误", MB_ICONERROR);
		return 1;
	}

	const int clientW = S(960), clientH = S(640);
	RECT want = { 0, 0, clientW, clientH };
	AdjustWindowRectEx(&want, WS_OVERLAPPEDWINDOW, FALSE, 0);
	int ww = want.right - want.left, wh = want.bottom - want.top;
	int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
	if (ww > sw - S(20))
	{
		double k = static_cast<double>(sw - S(20)) / ww;
		ww = sw - S(20);
		wh = static_cast<int>(wh * k);
	}
	if (wh > sh - S(40))
		wh = sh - S(40);
	int x = (sw - ww) / 2, y = (sh - wh) / 2;
	if (x < 0) x = 0;
	if (y < 0) y = 0;

	HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Responder 管理程序  by STA",
		WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, ww, wh, nullptr, nullptr, wc.hInstance, nullptr);
	if (!hwnd)
	{
		if (gdipToken) Gdiplus::GdiplusShutdown(gdipToken);
		MessageBoxW(nullptr, L"窗口创建失败。", L"错误", MB_ICONERROR);
		return 1;
	}
	if (hBigIcon) SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(hBigIcon));
	if (hSmIcon) SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(hSmIcon));

	ShowWindow(hwnd, SW_SHOW);
	UpdateWindow(hwnd);

	MSG msg;
	int exitCode = 0;
	for (;;)
	{
		DWORD r = MsgWaitForMultipleObjectsEx(0, nullptr, 100, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
		if (r == WAIT_TIMEOUT)
		{
			DrainLogToWindow();
			ApplyServerState(hwnd);
			if (!g_op_running)
			{
				if (g_op_thread.joinable())
					g_op_thread.join();
				if (g_close_pending)
				{
					DestroyWindow(hwnd);
					continue;
				}
				if (!IsWindowEnabled(g_btn_backup))
				{
					SetOperationButtonsEnabled(TRUE);
					if (currentPage == NavProblems) RefreshBank(hwnd);
				}
			}
			continue;
		}
		while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
		{
			if (msg.message == WM_QUIT)
			{
				exitCode = static_cast<int>(msg.wParam);
				if (gdipToken) Gdiplus::GdiplusShutdown(gdipToken);
				return exitCode;
			}
			if (msg.message == WM_KEYDOWN && (msg.wParam == VK_TAB || msg.wParam == VK_RETURN) && IsDialogMessageW(hwnd, &msg))
				continue;
			TranslateMessage(&msg);
			DispatchMessageW(&msg);
		}
	}
}
