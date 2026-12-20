// review_dialog.cpp : 桌面端 AI 重复考点审查结果弹窗实现。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "review_dialog.h"
#include "gui_controls.h"
#include <CommCtrl.h>
#include <uxtheme.h>
#include <cmath>
#include <map>
#include <memory>
#include <set>
#include <thread>
#include <vector>

namespace gui
{
	namespace
	{
		enum ReviewDialogCtrl : int
		{
			IDC_REV_SUMMARY = 3301,
			IDC_REV_WARNING = 3302,
			IDC_REV_LIST    = 3303,
			IDC_REV_DETAIL  = 3304,
			IDC_REV_SELHINT = 3305,
			IDC_REV_UNCHECK = 3306,
			IDC_REV_DELETE  = 3307,
			IDC_REV_CLOSE   = 3308
		};

		constexpr UINT WM_APP_REV_DELETE_DONE = WM_APP + 77;

		struct RowRef
		{
			size_t group_idx = 0;
			size_t item_idx = 0;
		};

		struct ReviewDialogState
		{
			const review::ProblemReviewReport* report = nullptr;
			const ProblemBankService* bankService = nullptr;
			problem_list* liveBank = nullptr;
			problem_list* unusedBank = nullptr;
			std::vector<RowRef> rows;
			bool deleted = false;
			bool deleting = false;
			bool closed = false;
			bool populating = false;
			std::thread deleteThread;
			std::shared_ptr<ProblemBankService::OperationResult> deleteResult;
			RECT rcListBox{};
			RECT rcDetailBox{};
		};

		std::wstring FormatSourceAndSeverity(const review::ReviewGroup& g)
		{
			std::wstring src = (g.source == "local+ai") ? L"本地+AI"
				: (g.source == "local" ? L"本地预筛" : L"AI 语义");
			std::wstring sev = (g.severity == "high") ? L"高"
				: (g.severity == "low" ? L"低" : L"中");
			return sev + L" · " + src;
		}

		void FitReviewColumns(HWND list)
		{
			if (!list) return;
			RECT rc{};
			GetClientRect(list, &rc);
			if (rc.right <= 0) return;
			const int avail = (std::max)(S(360), static_cast<int>(rc.right));
			const int c0 = S(150);
			const int c1 = S(104);
			const int c2 = S(64);
			const int c3 = S(68);
			const int c4 = S(54);
			const int c5 = S(86);
			const int c6 = (std::max)(S(120), avail - c0 - c1 - c2 - c3 - c4 - c5);
			const int widths[] = { c0, c1, c2, c3, c4, c5, c6 };
			for (int i = 0; i < 7; ++i)
				ListView_SetColumnWidth(list, i, widths[i]);
		}

		void LayoutReviewDialog(HWND dlg, ReviewDialogState& st)
		{
			RECT rc{};
			GetClientRect(dlg, &rc);
			const int w = MulDiv(rc.right, 96, S(96));
			const int h = MulDiv(rc.bottom, 96, S(96));
			const int pad = 18;
			const int inner = (std::max)(300, w - pad * 2);
			const bool hasWarn = st.report && !st.report->ai_error.empty();

			auto place = [&](int id, int px, int py, int pw, int ph, bool visible = true) {
				HWND ctl = GetDlgItem(dlg, id);
				if (!ctl) return;
				if (visible) MoveWindow(ctl, S(px), S(py), S(pw), S(ph), TRUE);
				ShowWindow(ctl, visible ? SW_SHOWNA : SW_HIDE);
			};

			place(IDC_REV_SUMMARY, pad, 12, inner, 46, true);
			int listTop = 64;
			if (hasWarn)
			{
				place(IDC_REV_WARNING, pad, 62, inner, 34, true);
				listTop = 102;
			}
			else
			{
				place(IDC_REV_WARNING, pad, 62, inner, 0, false);
			}

			const int detailH = 126;
			const int footerH = 44;
			const int listH = (std::max)(140, h - listTop - detailH - footerH - 22);
			st.rcListBox = { S(pad), S(listTop), S(pad + inner), S(listTop + listH) };
			place(IDC_REV_LIST, pad + 3, listTop + 3, inner - 6, listH - 6, true);
			FitReviewColumns(GetDlgItem(dlg, IDC_REV_LIST));

			const int detailTop = listTop + listH + 10;
			st.rcDetailBox = { S(pad), S(detailTop), S(pad + inner), S(detailTop + detailH) };
			place(IDC_REV_DETAIL, pad + 8, detailTop + 8, inner - 16, detailH - 16, true);

			const int btnY = h - 44;
			place(IDC_REV_SELHINT, pad, btnY + 8, (std::max)(120, inner - 340), 22, true);
			place(IDC_REV_UNCHECK, pad + inner - 332, btnY, 96, 32, true);
			place(IDC_REV_DELETE, pad + inner - 228, btnY, 134, 32, true);
			place(IDC_REV_CLOSE, pad + inner - 86, btnY, 86, 32, true);
		}

		void UpdateSelectedHint(HWND dlg, const ReviewDialogState& st)
		{
			HWND list = GetDlgItem(dlg, IDC_REV_LIST);
			std::set<std::pair<int, int>> uniqueSelected;
			if (st.report)
			{
				for (size_t i = 0; i < st.rows.size(); ++i)
				{
					if (ListView_GetCheckState(list, static_cast<int>(i)))
					{
						const auto& ref = st.rows[i];
						const auto& item = st.report->groups[ref.group_idx].items[ref.item_idx];
						uniqueSelected.insert(std::make_pair(item.type, item.id));
					}
				}
			}
			const int checked = static_cast<int>(uniqueSelected.size());
			std::wstring hint = L"已勾选 " + std::to_wstring(checked)
				+ L" 道不重复题目（默认不勾选，删除前会自动备份至 data\\problems_backup\\）";
			SetDlgItemTextW(dlg, IDC_REV_SELHINT, hint.c_str());
			EnableWindow(GetDlgItem(dlg, IDC_REV_DELETE), !st.deleting && checked > 0);
		}

		void UpdateDetailPane(HWND dlg, const ReviewDialogState& st, int row)
		{
			if (!st.report || row < 0 || static_cast<size_t>(row) >= st.rows.size())
			{
				SetDlgItemTextW(dlg, IDC_REV_DETAIL,
					L"在上方列表选中任意条目即可查看完整题干、选项/线索、答案及重复判定理由。勾选待删除的冗余题后点击「删除勾选题…」。");
				return;
			}
			const auto& ref = st.rows[static_cast<size_t>(row)];
			const auto& grp = st.report->groups[ref.group_idx];
			const auto& item = grp.items[ref.item_idx];

			const int pct = static_cast<int>(std::lround(item.confidence * 100.0));
			std::wstring text;
			text += L"【考点分组】" + ToWide(grp.knowledge_point)
				+ L"    （" + FormatSourceAndSeverity(grp) + L" · 置信度 " + std::to_wstring(pct) + L"%）\r\n";
			if (!grp.reason.empty())
				text += L"【判定理由】" + ToWide(grp.reason) + L"\r\n";
			text += L"【题目信息】" + ToWide(item.type_name) + L" #" + std::to_wstring(item.id)
				+ L" · 难度 " + std::to_wstring(item.complexity)
				+ L" · 状态：" + ToWide(item.status)
				+ (item.stale ? L"  [题目已变更或已删除，不可勾选]" : L"") + L"\r\n";
			text += L"【题干】" + ToWide(item.content) + L"\r\n";
			if (item.has_media())
			{
				std::wstring mtags;
				if (!item.image.empty()) mtags += L"[图:" + ToWide(item.image.substr(0, (std::min)(static_cast<size_t>(10), item.image.size()))) + L"…] ";
				if (!item.audio.empty()) mtags += L"[音:" + ToWide(item.audio.substr(0, (std::min)(static_cast<size_t>(10), item.audio.size()))) + L"…] ";
				for (size_t oi = 0; oi < 4; ++oi)
				{
					if (!item.option_images[oi].empty())
						mtags += L"[选项" + std::wstring(1, static_cast<wchar_t>(L'A' + oi)) + L"图] ";
				}
				text += L"【媒体】" + mtags + L"（请在浏览器报告中预览）\r\n";
			}
			if (!item.extras.empty())
			{
				text += (item.type == 0 ? L"【选项】" : L"【线索】");
				for (size_t i = 0; i < item.extras.size(); ++i)
				{
					if (i > 0) text += L"  |  ";
					if (item.type == 0)
						text += std::wstring(1, static_cast<wchar_t>(L'A' + i)) + L". " + ToWide(item.extras[i]);
					else
						text += std::to_wstring(i + 1) + L". " + ToWide(item.extras[i]);
				}
				text += L"\r\n";
			}
			text += L"【答案】" + ToWide(item.answer);
			SetDlgItemTextW(dlg, IDC_REV_DETAIL, text.c_str());
		}

		void DrawReviewButton(LPDRAWITEMSTRUCT dis)
		{
			HDC dc = dis->hDC;
			RECT r = dis->rcItem;
			const int w = r.right - r.left;
			const int h = r.bottom - r.top;
			if (w <= 0 || h <= 0) return;

			HDC memDC = CreateCompatibleDC(dc);
			HBITMAP memBmp = CreateCompatibleBitmap(dc, w, h);
			HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

			HBRUSH bgBr = CreateSolidBrush(theme::BG);
			RECT local = { 0, 0, w, h };
			FillRect(memDC, &local, bgBr);
			DeleteObject(bgBr);

			const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
			const bool isDelete = (dis->CtlID == IDC_REV_DELETE);
			float rawHot = 0.0f, rawPress = 0.0f;
			ReadButtonMotion(dis->hwndItem, rawHot, rawPress);
			const float hot = disabled ? 0.0f : EaseOutCubic(rawHot);
			const float press = disabled ? 0.0f : EaseOutCubic(rawPress);

			COLORREF bg, fg, border;
			if (disabled)
			{
				bg = theme::OFF_SOFT;
				fg = theme::TEXT_MUTED;
				border = theme::BORDER;
			}
			else if (isDelete)
			{
				bg = Blend(Blend(theme::WARN, RGB(185, 28, 28), hot), RGB(153, 27, 27), press);
				fg = RGB(255, 255, 255);
				border = bg;
			}
			else
			{
				bg = Blend(Blend(theme::CARD, theme::ACCENT_SOFT, hot), RGB(212, 227, 252), press);
				fg = Blend(theme::TEXT, theme::ACCENT_DN, hot);
				border = Blend(theme::BORDER, theme::ACCENT_BORDER, (std::max)(hot, press));
			}

			RECT rr = local;
			InflateRect(&rr, -1, -1);
			{
				Gdiplus::Graphics g(memDC);
				g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
				g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
				FillRoundRectAA(g, rr, static_cast<float>(S(8)), bg, border, 1.0f, false);
			}

			wchar_t text[128] = { 0 };
			GetWindowTextW(dis->hwndItem, text, 128);
			SetBkMode(memDC, TRANSPARENT);
			SetTextColor(memDC, fg);
			const auto& fonts = Fonts();
			HFONT oldF = static_cast<HFONT>(SelectObject(memDC, fonts.ui));
			DrawTextW(memDC, text, -1, &rr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
			SelectObject(memDC, oldF);

			BitBlt(dc, r.left, r.top, w, h, memDC, 0, 0, SRCCOPY);
			SelectObject(memDC, oldBmp);
			DeleteObject(memBmp);
			DeleteDC(memDC);
		}

		LRESULT CALLBACK ReviewDialogProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
		{
			auto* st = reinterpret_cast<ReviewDialogState*>(GetWindowLongPtrW(dlg, GWLP_USERDATA));
			switch (msg)
			{
			case WM_CREATE:
			{
				auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
				st = reinterpret_cast<ReviewDialogState*>(cs->lpCreateParams);
				SetWindowLongPtrW(dlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
				ApplyDwmTheme(dlg);
				const auto& fonts = Fonts();

				std::wstring sumText = L"当前未加载审查结果。";
				if (st && st->report)
				{
					const auto& r = *st->report;
					sumText = L"扫描 " + std::to_wstring(r.scanned)
						+ L" 题  ·  缓存命中 " + std::to_wstring(r.skipped_cached)
						+ L"  ·  本次 AI 分析 " + std::to_wstring(r.newly_analyzed)
						+ L"  ·  失败批次 " + std::to_wstring(r.failed_batches)
						+ L"  ·  本地预筛组 " + std::to_wstring(r.local_candidates)
						+ L"  ·  告警分组 " + std::to_wstring(r.groups.size());
					if (!r.report_file.empty())
						sumText += L"\r\n报告文件：" + ToWide(r.report_file);
				}

				Mk(dlg, L"STATIC", sumText.c_str(), SS_LEFT, 0, 0, 0, 0, IDC_REV_SUMMARY, fonts.ui);
				std::wstring warnText = (st && st->report && !st->report->ai_error.empty())
					? (L"AI 调用异常提示：" + ToWide(st->report->ai_error))
					: L"";
				Mk(dlg, L"STATIC", warnText.c_str(), SS_LEFT, 0, 0, 0, 0, IDC_REV_WARNING, fonts.smallFont);

				HWND list = Mk(dlg, WC_LISTVIEWW, L"",
					LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER | WS_TABSTOP,
					0, 0, 0, 0, IDC_REV_LIST, fonts.ui);
				ListView_SetExtendedListViewStyle(list, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
				SetWindowTheme(list, L"Explorer", nullptr);
				ListView_SetBkColor(list, theme::CARD);
				ListView_SetTextBkColor(list, theme::CARD);
				ListView_SetTextColor(list, theme::TEXT);
				SetWindowSubclass(list, ListHeaderSubclass, 1, 0);

				const wchar_t* cols[] = { L"考点分组", L"风险/来源", L"置信度", L"题型", L"题号", L"状态", L"题干摘要" };
				for (int i = 0; i < 7; ++i)
				{
					LVCOLUMNW col{};
					col.mask = LVCF_TEXT | LVCF_WIDTH;
					col.cx = S(80);
					col.pszText = const_cast<wchar_t*>(cols[i]);
					ListView_InsertColumn(list, i, &col);
				}

				if (st && st->report)
				{
					st->populating = true;
					for (size_t gi = 0; gi < st->report->groups.size(); ++gi)
					{
						const auto& g = st->report->groups[gi];
						const std::wstring srcSev = FormatSourceAndSeverity(g);
						for (size_t ii = 0; ii < g.items.size(); ++ii)
						{
							const auto& item = g.items[ii];
							std::wstring kp = ToWide(g.knowledge_point);
							const int pct = static_cast<int>(std::lround(item.confidence * 100.0));
							std::wstring confStr = std::to_wstring(pct) + L"%";
							std::wstring typeStr = ToWide(item.type_name);
							std::wstring idStr = L"#" + std::to_wstring(item.id);
							std::wstring statusStr = ToWide(item.status);
							std::wstring stemStr = ToWide(item.content);

							LVITEMW lvi{};
							lvi.mask = LVIF_TEXT;
							lvi.iItem = static_cast<int>(st->rows.size());
							lvi.pszText = kp.data();
							const int row = ListView_InsertItem(list, &lvi);
							ListView_SetItemText(list, row, 1, const_cast<wchar_t*>(srcSev.c_str()));
							ListView_SetItemText(list, row, 2, const_cast<wchar_t*>(confStr.c_str()));
							ListView_SetItemText(list, row, 3, const_cast<wchar_t*>(typeStr.c_str()));
							ListView_SetItemText(list, row, 4, const_cast<wchar_t*>(idStr.c_str()));
							ListView_SetItemText(list, row, 5, const_cast<wchar_t*>(statusStr.c_str()));
							ListView_SetItemText(list, row, 6, const_cast<wchar_t*>(stemStr.c_str()));
							st->rows.push_back({ gi, ii });
						}
					}
					st->populating = false;
				}

				Mk(dlg, L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | ES_LEFT,
					0, 0, 0, 0, IDC_REV_DETAIL, fonts.ui);
				Mk(dlg, L"STATIC", L"", SS_LEFT | SS_CENTERIMAGE, 0, 0, 0, 0, IDC_REV_SELHINT, fonts.smallFont);
				Mk(dlg, L"BUTTON", L"取消全选", BS_OWNERDRAW, 0, 0, 0, 0, IDC_REV_UNCHECK, fonts.ui);
				Mk(dlg, L"BUTTON", L"删除勾选题…", BS_OWNERDRAW, 0, 0, 0, 0, IDC_REV_DELETE, fonts.ui);
				Mk(dlg, L"BUTTON", L"关闭", BS_OWNERDRAW, 0, 0, 0, 0, IDC_REV_CLOSE, fonts.ui);

				if (st)
				{
					LayoutReviewDialog(dlg, *st);
					UpdateSelectedHint(dlg, *st);
					UpdateDetailPane(dlg, *st, st->rows.empty() ? -1 : 0);
				}
				return 0;
			}
			case WM_SIZE:
				if (st && wp != SIZE_MINIMIZED)
				{
					LayoutReviewDialog(dlg, *st);
					InvalidateRect(dlg, nullptr, TRUE);
				}
				return 0;
			case WM_GETMINMAXINFO:
			{
				auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
				mmi->ptMinTrackSize.x = S(700);
				mmi->ptMinTrackSize.y = S(480);
				return 0;
			}
			case WM_ERASEBKGND:
				return 1;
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
			case WM_PAINT:
			{
				PAINTSTRUCT ps{};
				HDC dc = BeginPaint(dlg, &ps);
				RECT rc{};
				GetClientRect(dlg, &rc);
				const int w = rc.right - rc.left;
				const int h = rc.bottom - rc.top;
				if (w > 0 && h > 0)
				{
					HDC memDC = CreateCompatibleDC(dc);
					HBITMAP memBmp = CreateCompatibleBitmap(dc, w, h);
					HGDIOBJ oldBmp = SelectObject(memDC, memBmp);
					HBRUSH bgBr = CreateSolidBrush(theme::BG);
					FillRect(memDC, &rc, bgBr);
					DeleteObject(bgBr);
					if (st)
					{
						Gdiplus::Graphics g(memDC);
						g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
						g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
						FillRoundRectAA(g, st->rcListBox, static_cast<float>(S(8)), theme::CARD, theme::BORDER, 1.0f, false);
						FillRoundRectAA(g, st->rcDetailBox, static_cast<float>(S(8)), theme::CARD, theme::BORDER, 1.0f, false);
					}
					BitBlt(dc, 0, 0, w, h, memDC, 0, 0, SRCCOPY);
					SelectObject(memDC, oldBmp);
					DeleteObject(memBmp);
					DeleteDC(memDC);
				}
				EndPaint(dlg, &ps);
				return 0;
			}
			case WM_CTLCOLORSTATIC:
			{
				HDC dc = reinterpret_cast<HDC>(wp);
				HWND ctl = reinterpret_cast<HWND>(lp);
				const int cid = GetDlgCtrlID(ctl);
				SetBkMode(dc, TRANSPARENT);
				if (cid == IDC_REV_WARNING)
					SetTextColor(dc, theme::WARN);
				else if (cid == IDC_REV_SELHINT)
					SetTextColor(dc, theme::TEXT_SUB);
				else
					SetTextColor(dc, theme::TEXT);

				if (cid == IDC_REV_DETAIL)
				{
					SetBkMode(dc, OPAQUE);
					SetBkColor(dc, theme::CARD);
					static HBRUSH detailBr = CreateSolidBrush(theme::CARD);
					return reinterpret_cast<LRESULT>(detailBr);
				}
				static HBRUSH bgBr = CreateSolidBrush(theme::BG);
				return reinterpret_cast<LRESULT>(bgBr);
			}
			case WM_CTLCOLOREDIT:
			{
				HDC dc = reinterpret_cast<HDC>(wp);
				SetBkMode(dc, OPAQUE);
				SetBkColor(dc, theme::CARD);
				SetTextColor(dc, theme::TEXT);
				static HBRUSH editBr = CreateSolidBrush(theme::CARD);
				return reinterpret_cast<LRESULT>(editBr);
			}
			case WM_DRAWITEM:
				DrawReviewButton(reinterpret_cast<LPDRAWITEMSTRUCT>(lp));
				return TRUE;
			case WM_NOTIFY:
			{
				if (!st || !st->report) break;
				auto* note = reinterpret_cast<NMHDR*>(lp);
				if (note->idFrom == IDC_REV_LIST)
				{
					if (note->code == LVN_ITEMCHANGING)
					{
						auto* lv = reinterpret_cast<NMLISTVIEW*>(lp);
						if (!st->populating && (lv->uChanged & LVIF_STATE) && ((lv->uNewState & LVIS_STATEIMAGEMASK) != 0))
						{
							const UINT newCheck = (lv->uNewState & LVIS_STATEIMAGEMASK) >> 12;
							if (newCheck == 2 && lv->iItem >= 0 && static_cast<size_t>(lv->iItem) < st->rows.size())
							{
								const auto& ref = st->rows[static_cast<size_t>(lv->iItem)];
								if (st->report->groups[ref.group_idx].items[ref.item_idx].stale)
								{
									return TRUE;
								}
							}
						}
					}
					else if (note->code == LVN_ITEMCHANGED)
					{
						auto* lv = reinterpret_cast<NMLISTVIEW*>(lp);
						if (!st->populating && (lv->uChanged & LVIF_STATE))
						{
							if (lv->uNewState & LVIS_SELECTED)
								UpdateDetailPane(dlg, *st, lv->iItem);
							UpdateSelectedHint(dlg, *st);
						}
					}
				}
				break;
			}
			case WM_COMMAND:
			{
				if (!st) break;
				const int cid = LOWORD(wp);
				if (HIWORD(wp) != BN_CLICKED) break;
				if (cid == IDC_REV_CLOSE || cid == IDCANCEL)
				{
					if (!st->deleting)
						st->closed = true;
					return 0;
				}
				if (cid == IDC_REV_UNCHECK)
				{
					if (st->deleting)
						return 0;
					HWND list = GetDlgItem(dlg, IDC_REV_LIST);
					st->populating = true;
					for (size_t i = 0; i < st->rows.size(); ++i)
						ListView_SetCheckState(list, static_cast<int>(i), FALSE);
					st->populating = false;
					UpdateSelectedHint(dlg, *st);
					return 0;
				}
				if (cid == IDC_REV_DELETE && !st->deleting && st->report && st->bankService && st->liveBank && st->unusedBank)
				{
					if (review::is_process_review_running())
					{
						MessageBoxW(dlg, L"AI 审查正在进行中，请等待审查完成后再执行删除。", L"提示", MB_ICONWARNING);
						return 0;
					}
					HWND list = GetDlgItem(dlg, IDC_REV_LIST);
					std::vector<ProblemDeleteTarget> targets;
					std::map<std::pair<int, int>, std::string> dedup;
					for (size_t i = 0; i < st->rows.size(); ++i)
					{
						if (!ListView_GetCheckState(list, static_cast<int>(i)))
							continue;
						const auto& ref = st->rows[i];
						const auto& item = st->report->groups[ref.group_idx].items[ref.item_idx];
						if (item.stale)
							continue;
						const auto key = std::make_pair(item.type, item.id);
						if (dedup.find(key) == dedup.end())
						{
							dedup.emplace(key, item.hash);
							targets.push_back({ item.type, item.id, item.hash });
						}
					}
					if (targets.empty())
					{
						MessageBoxW(dlg, L"请先勾选需要删除的重复题目。", L"提示", MB_ICONINFORMATION);
						return 0;
					}
					const std::wstring confirmMsg = L"确认删除勾选的 " + std::to_wstring(targets.size())
						+ L" 项不重复记录？\n\n删除前将自动备份当前题库到 data\\problems_backup\\，随后重新编号剩余题目并写入 server.log 审计记录。";
					if (MessageBoxW(dlg, confirmMsg.c_str(), L"确认删除重复题", MB_ICONWARNING | MB_YESNO) != IDYES)
						return 0;

					if (st->deleteThread.joinable())
						st->deleteThread.join();
					st->deleting = true;
					st->deleteResult = std::make_shared<ProblemBankService::OperationResult>();
					EnableWindow(GetDlgItem(dlg, IDC_REV_DELETE), FALSE);
					EnableWindow(GetDlgItem(dlg, IDC_REV_UNCHECK), FALSE);
					EnableWindow(GetDlgItem(dlg, IDC_REV_CLOSE), FALSE);
					EnableWindow(list, FALSE);
					SetWindowTextW(GetDlgItem(dlg, IDC_REV_DELETE), L"正在备份并删除…");

					const ProblemBankService* bankSvc = st->bankService;
					problem_list* liveB = st->liveBank;
					problem_list* unusedB = st->unusedBank;
					auto resPtr = st->deleteResult;
					try
					{
						st->deleteThread = std::thread([dlg, bankSvc, liveB, unusedB, targets = std::move(targets), resPtr]() {
							try
							{
								std::lock_guard<std::mutex> bankLock(problem_bank_mutex);
								*resPtr = bankSvc->delete_problems_unlocked(
									targets, "desktop-admin", *liveB, *unusedB, std::cout, true);
							}
							catch (const std::exception& ex)
							{
								resPtr->ok = false;
								resPtr->title = "执行失败";
								resPtr->summary = std::string("删除过程发生异常：") + ex.what();
							}
							catch (...)
							{
								resPtr->ok = false;
								resPtr->title = "执行失败";
								resPtr->summary = "删除过程发生未知异常。";
							}
							PostMessageW(dlg, WM_APP_REV_DELETE_DONE, 0, 0);
						});
					}
					catch (const std::exception& ex)
					{
						st->deleting = false;
						EnableWindow(GetDlgItem(dlg, IDC_REV_UNCHECK), TRUE);
						EnableWindow(GetDlgItem(dlg, IDC_REV_CLOSE), TRUE);
						EnableWindow(list, TRUE);
						SetWindowTextW(GetDlgItem(dlg, IDC_REV_DELETE), L"删除勾选题…");
						UpdateSelectedHint(dlg, *st);
						MessageBoxW(dlg, ToWide(ex.what()).c_str(), L"启动删除失败", MB_ICONERROR);
					}
					return 0;
				}
				break;
			}
			case WM_APP_REV_DELETE_DONE:
			{
				if (!st) return 0;
				if (st->deleteThread.joinable())
					st->deleteThread.join();
				st->deleting = false;
				EnableWindow(GetDlgItem(dlg, IDC_REV_UNCHECK), TRUE);
				EnableWindow(GetDlgItem(dlg, IDC_REV_CLOSE), TRUE);
				EnableWindow(GetDlgItem(dlg, IDC_REV_LIST), TRUE);
				SetWindowTextW(GetDlgItem(dlg, IDC_REV_DELETE), L"删除勾选题…");
				UpdateSelectedHint(dlg, *st);

				if (st->deleteResult && st->deleteResult->ok)
				{
					st->deleted = true;
					MessageBoxW(dlg, ToWide(st->deleteResult->summary).c_str(), L"删除完成", MB_ICONINFORMATION);
					st->closed = true;
				}
				else if (st->deleteResult)
				{
					MessageBoxW(dlg, ToWide(st->deleteResult->summary).c_str(),
						ToWide(st->deleteResult->title.empty() ? "操作未完成" : st->deleteResult->title).c_str(),
						MB_ICONWARNING);
				}
				return 0;
			}
			case WM_CLOSE:
				if (st && !st->deleting) st->closed = true;
				return 0;
			}
			return DefWindowProcW(dlg, msg, wp, lp);
		}
	} // namespace

	ReviewDialogResult ShowReviewResultDialog(
		HWND owner,
		const review::ProblemReviewReport& report,
		const ProblemBankService& bankService,
		problem_list& liveBank,
		problem_list& unusedBank)
	{
		ReviewDialogResult result;
		static const wchar_t* const kClassName = L"ResponderReviewResultDlg";
		static bool classRegistered = false;

		HINSTANCE hInst = GetModuleHandleW(nullptr);
		if (!classRegistered)
		{
			WNDCLASSEXW wc{};
			wc.cbSize = sizeof(wc);
			wc.style = CS_HREDRAW | CS_VREDRAW;
			wc.lpfnWndProc = ReviewDialogProc;
			wc.hInstance = hInst;
			wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
			wc.hbrBackground = CreateSolidBrush(theme::BG);
			wc.lpszClassName = kClassName;
			wc.hIcon = reinterpret_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(IDI_RESPONDER), IMAGE_ICON,
				GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
			wc.hIconSm = reinterpret_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(IDI_RESPONDER), IMAGE_ICON,
				GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
			if (!RegisterClassExW(&wc))
				return result;
			classRegistered = true;
		}

		ReviewDialogState state;
		state.report = &report;
		state.bankService = &bankService;
		state.liveBank = &liveBank;
		state.unusedBank = &unusedBank;

		const int cw = S(860);
		const int ch = S(580);
		RECT want = { 0, 0, cw, ch };
		AdjustWindowRectEx(&want, WS_OVERLAPPEDWINDOW, FALSE, 0);
		const int ww = want.right - want.left;
		const int wh = want.bottom - want.top;

		RECT ownerRc{};
		GetWindowRect(owner, &ownerRc);
		const int x = ownerRc.left + ((ownerRc.right - ownerRc.left) - ww) / 2;
		const int y = ownerRc.top + ((ownerRc.bottom - ownerRc.top) - wh) / 2;

		HWND dlg = CreateWindowExW(
			WS_EX_DLGMODALFRAME,
			kClassName,
			L"AI 重复考点审查结果",
			WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
			x, y, ww, wh,
			owner, nullptr, hInst, &state);
		if (!dlg)
			return result;

		result.opened = true;
		EnableWindow(owner, FALSE);
		ShowWindow(dlg, SW_SHOW);
		UpdateWindow(dlg);

		MSG msg{};
		BOOL gm = 0;
		while (!state.closed && (gm = GetMessageW(&msg, nullptr, 0, 0)) > 0)
		{
			if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE)
			{
				if (!state.deleting)
				{
					state.closed = true;
					break;
				}
				continue;
			}
			if (IsDialogMessageW(dlg, &msg))
				continue;
			TranslateMessage(&msg);
			DispatchMessageW(&msg);
		}
		if (gm == 0)
			PostQuitMessage(static_cast<int>(msg.wParam));

		if (state.deleteThread.joinable())
			state.deleteThread.join();

		EnableWindow(owner, TRUE);
		SetForegroundWindow(owner);
		DestroyWindow(dlg);
		result.deleted = state.deleted;
		return result;
	}
}
