// question_dialog.cpp : 桌面端单题新增/编辑模态弹窗实现。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "question_dialog.h"
#include "gui_controls.h"
#include <stdexcept>

namespace gui
{
	namespace
	{
		struct QuestionForm
		{
			ProblemRecord original;
			const ProblemBankService* bankService = nullptr;
			problem_list* liveBank = nullptr;
			problem_list* unusedBank = nullptr;

			int type = 0;
			int level = 1;
			int savedType = -1;
			int savedId = 0;
			int focusedEdit = 0;
			HICON smallIcon = nullptr;
			bool layoutCaptured = false;
			int fullHeight = 0;
			int compactDelta = 0;
			RECT rcAnsLabel{};
			RECT rcAnswer{};
			RECT rcFeedback{};
			RECT rcOk{};
			RECT rcCancel{};
			RECT rcBoxStem{};
			RECT rcBoxLine[4]{};
			RECT rcBoxAnswer{};
		};

		void ApplyQuestionLayout(HWND dlg, QuestionForm& form, int type)
		{
			bool compact = (type == 1);
			SetDlgItemTextW(dlg, QE_EXTRA_LABEL, type == 0 ? L"四个选项（依次为 A、B、C、D）" : L"四条线索（按展示顺序）");
			const wchar_t* prefixes[4] = {
				type == 0 ? L"A." : L"线索 1",
				type == 0 ? L"B." : L"线索 2",
				type == 0 ? L"C." : L"线索 3",
				type == 0 ? L"D." : L"线索 4"
			};
			for (int i = 0; i < 4; ++i)
				SetDlgItemTextW(dlg, QE_PREFIX1 + i, prefixes[i]);

			for (int id : { QE_EXTRA_LABEL, QE_PREFIX1, QE_PREFIX2, QE_PREFIX3, QE_PREFIX4,
				QE_LINE1, QE_LINE2, QE_LINE3, QE_LINE4 })
				ShowWindow(GetDlgItem(dlg, id), compact ? SW_HIDE : SW_SHOWNA);

			if (form.layoutCaptured && form.compactDelta > 0)
			{
				int shift = compact ? -form.compactDelta : 0;
				auto moveRel = [&](int id, const RECT& base) {
					HWND c = GetDlgItem(dlg, id);
					if (c) MoveWindow(c, base.left, base.top + shift, base.right - base.left, base.bottom - base.top, TRUE);
				};
				moveRel(QE_ANS_LABEL, form.rcAnsLabel);
				moveRel(QE_ANSWER, form.rcAnswer);
				moveRel(QE_FEEDBACK, form.rcFeedback);
				moveRel(IDOK, form.rcOk);
				moveRel(IDCANCEL, form.rcCancel);

				RECT wr{};
				GetWindowRect(dlg, &wr);
				SetWindowPos(dlg, nullptr, 0, 0, wr.right - wr.left, form.fullHeight + shift,
					SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
			}
			RedrawWindow(dlg, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
		}

		void DrawDialogButton(LPDRAWITEMSTRUCT dis)
		{
			HDC dc = dis->hDC;
			RECT r = dis->rcItem;
			int w = r.right - r.left;
			int h = r.bottom - r.top;
			if (w <= 0 || h <= 0) return;

			HDC memDC = CreateCompatibleDC(dc);
			HBITMAP memBmp = CreateCompatibleBitmap(dc, w, h);
			HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

			HBRUSH bgBr = CreateSolidBrush(theme::BG);
			RECT local = { 0, 0, w, h };
			FillRect(memDC, &local, bgBr);
			DeleteObject(bgBr);

			bool dropdown = (dis->CtlID == QE_TYPE || dis->CtlID == QE_LEVEL);
			bool primary = (dis->CtlID == IDOK);
			bool disabled = (dis->itemState & ODS_DISABLED) != 0;
			bool keyboardFocus = (dis->itemState & ODS_FOCUS) != 0 && (dis->itemState & ODS_NOFOCUSRECT) == 0;
			float rawHot = 0.0f;
			float rawPress = 0.0f;
			ReadButtonMotion(dis->hwndItem, rawHot, rawPress);
			float hot = disabled ? 0.0f : EaseOutCubic(rawHot);
			float press = disabled ? 0.0f : EaseOutCubic(rawPress);
			if (!disabled && (dis->itemState & ODS_SELECTED)) press = (std::max)(press, 0.85f);

			COLORREF bg, fg, border;
			if (dropdown)
			{
				bg = disabled ? theme::FIELD
					: Blend(Blend(theme::CARD, theme::ACCENT_SOFT, hot * 0.55f), RGB(219, 232, 252), press);
				fg = disabled ? theme::TEXT_SUB : theme::TEXT;
				border = disabled ? theme::BORDER
					: Blend(theme::BORDER, theme::ACCENT, (std::max)(hot * 0.65f, keyboardFocus ? 1.0f : 0.0f));
			}
			else if (primary)
			{
				bg = Blend(Blend(theme::ACCENT, theme::ACCENT_HOT, hot), theme::ACCENT_DN, press);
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
			const float radius = static_cast<float>(S(8));
			{
				Gdiplus::Graphics g(memDC);
				g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
				g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
				FillRoundRectAA(g, rr, radius, bg, border, 1.0f, false);
				if (dropdown)
				{
					COLORREF chev = disabled ? theme::TEXT_MUTED : Blend(theme::TEXT_SUB, theme::ACCENT, hot);
					DrawDropdownChevron(g, rr, chev);
				}
				if (keyboardFocus)
					DrawFocusRingAA(g, rr, radius, primary ? RGB(255, 255, 255) : theme::ACCENT);
			}

			wchar_t text[64] = { 0 };
			GetWindowTextW(dis->hwndItem, text, 64);
			SetBkMode(memDC, TRANSPARENT);
			SetTextColor(memDC, fg);
			const auto& fonts = Fonts();
			HFONT oldF = static_cast<HFONT>(SelectObject(memDC, fonts.ui ? fonts.ui : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT))));
			if (dropdown)
			{
				RECT textBox = rr;
				textBox.left += S(10);
				textBox.right -= S(24);
				DrawTextW(memDC, text, -1, &textBox, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
			}
			else
			{
				DrawTextW(memDC, text, -1, &rr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
			}
			SelectObject(memDC, oldF);

			BitBlt(dc, r.left, r.top, w, h, memDC, 0, 0, SRCCOPY);
			SelectObject(memDC, oldBmp);
			DeleteObject(memBmp);
			DeleteDC(memDC);
		}

		INT_PTR CALLBACK QuestionDialogProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
		{
			switch (msg)
			{
			case WM_INITDIALOG:
			{
				auto* form = reinterpret_cast<QuestionForm*>(lp);
				SetWindowLongPtrW(dlg, DWLP_USER, lp);
				ApplyDwmTheme(dlg);
				UINT dlgDpi = GetWindowDpi(dlg);
				HICON hSm = reinterpret_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_RESPONDER), IMAGE_ICON,
					GetMetricForDpi(SM_CXSMICON, dlgDpi), GetMetricForDpi(SM_CYSMICON, dlgDpi), LR_DEFAULTCOLOR));
				form->smallIcon = hSm;
				if (hSm) SendMessageW(dlg, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(hSm));

				const auto& q = form->original;
				form->type = std::clamp(q.type, 0, 2);
				form->level = std::clamp(q.level, 0, 3);
				std::wstring title = q.id
					? std::wstring(L"编辑") + typeNames[form->type] + L" · #" + std::to_wstring(q.id)
					: L"新增题目";
				SetWindowTextW(dlg, title.c_str());
				SetDlgItemTextW(dlg, QE_BADGE,
					q.id ? (std::wstring(typeNames[form->type]) + L" · #" + std::to_wstring(q.id)).c_str() : L"新题录入");

				SetDlgItemTextW(dlg, QE_TYPE, typeNames[form->type]);
				SetDlgItemTextW(dlg, QE_LEVEL, levelNames[form->level]);
				EnableWindow(GetDlgItem(dlg, QE_TYPE), !q.id);
				for (int cid : { QE_TYPE, QE_LEVEL, IDOK, IDCANCEL })
					TrackOwnerButton(GetDlgItem(dlg, cid));

				SetDlgItemTextW(dlg, QE_STEM, ToWide(q.stem).c_str());
				SetDlgItemTextW(dlg, QE_ANSWER, ToWide(q.answer).c_str());
				for (size_t i = 0; i < (std::min)(static_cast<size_t>(4), q.lines.size()); ++i)
					SetDlgItemTextW(dlg, QE_LINE1 + static_cast<int>(i), ToWide(q.lines[i]).c_str());

				auto childRect = [&](int id) {
					RECT rc{};
					GetWindowRect(GetDlgItem(dlg, id), &rc);
					MapWindowPoints(nullptr, dlg, reinterpret_cast<LPPOINT>(&rc), 2);
					return rc;
				};
				auto inflateBox = [&](int id, int padX, int padY) {
					RECT rc = childRect(id);
					InflateRect(&rc, S(padX), S(padY));
					return rc;
				};

				RECT wr{};
				GetWindowRect(dlg, &wr);
				form->fullHeight = wr.bottom - wr.top;
				RECT extraRc = childRect(QE_EXTRA_LABEL);
				form->rcAnsLabel = childRect(QE_ANS_LABEL);
				form->rcAnswer = childRect(QE_ANSWER);
				form->rcFeedback = childRect(QE_FEEDBACK);
				form->rcOk = childRect(IDOK);
				form->rcCancel = childRect(IDCANCEL);
				form->rcBoxStem = inflateBox(QE_STEM, 6, 4);
				for (int i = 0; i < 4; ++i)
					form->rcBoxLine[i] = inflateBox(QE_LINE1 + i, 6, 5);
				form->rcBoxAnswer = inflateBox(QE_ANSWER, 6, 4);
				form->compactDelta = form->rcAnsLabel.top - extraRc.top;
				form->layoutCaptured = (form->compactDelta > 0);

				ApplyQuestionLayout(dlg, *form, form->type);
				SetFocus(GetDlgItem(dlg, q.id ? QE_STEM : QE_TYPE));
				return FALSE;
			}
			case WM_ERASEBKGND:
				return TRUE;
			case WM_PAINT:
			{
				auto* form = reinterpret_cast<QuestionForm*>(GetWindowLongPtrW(dlg, DWLP_USER));
				PAINTSTRUCT ps{};
				HDC dc = BeginPaint(dlg, &ps);
				RECT rc{};
				GetClientRect(dlg, &rc);
				int w = rc.right - rc.left;
				int h = rc.bottom - rc.top;
				if (w > 0 && h > 0)
				{
					HDC memDC = CreateCompatibleDC(dc);
					HBITMAP memBmp = CreateCompatibleBitmap(dc, w, h);
					HGDIOBJ oldBmp = SelectObject(memDC, memBmp);
					HBRUSH bgBr = CreateSolidBrush(theme::BG);
					FillRect(memDC, &rc, bgBr);
					DeleteObject(bgBr);

					if (form)
					{
						Gdiplus::Graphics g(memDC);
						g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
						g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
						auto paintBox = [&](int id, const RECT& box) {
							bool focused = (form->focusedEdit == id);
							FillRoundRectAA(g, box, static_cast<float>(S(8)), theme::CARD,
								focused ? theme::ACCENT : theme::BORDER, focused ? 1.5f : 1.0f, false);
						};
						paintBox(QE_STEM, form->rcBoxStem);
						bool compact = (form->type == 1);
						if (!compact)
						{
							for (int i = 0; i < 4; ++i)
								paintBox(QE_LINE1 + i, form->rcBoxLine[i]);
						}
						RECT ansBox = form->rcBoxAnswer;
						if (compact && form->layoutCaptured && form->compactDelta > 0)
							OffsetRect(&ansBox, 0, -form->compactDelta);
						paintBox(QE_ANSWER, ansBox);
					}

					BitBlt(dc, 0, 0, w, h, memDC, 0, 0, SRCCOPY);
					SelectObject(memDC, oldBmp);
					DeleteObject(memBmp);
					DeleteDC(memDC);
				}
				EndPaint(dlg, &ps);
				return TRUE;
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
						SetWindowLongPtrW(dlg, DWLP_MSGRESULT, TRUE);
						return TRUE;
					}
				}
				break;
			}
			case WM_CTLCOLORDLG:
			{
				static HBRUSH dlgBg = CreateSolidBrush(theme::BG);
				return reinterpret_cast<INT_PTR>(dlgBg);
			}
			case WM_CTLCOLORSTATIC:
			{
				HDC dc = reinterpret_cast<HDC>(wp);
				HWND ctl = reinterpret_cast<HWND>(lp);
				int cid = GetDlgCtrlID(ctl);
				SetBkMode(dc, TRANSPARENT);
				if (cid == QE_FEEDBACK) SetTextColor(dc, theme::WARN);
				else if (cid == QE_BADGE) SetTextColor(dc, theme::ACCENT);
				else if (cid >= QE_PREFIX1 && cid <= QE_PREFIX4) SetTextColor(dc, theme::ACCENT_DN);
				else if (cid == QE_STEM_LABEL || cid == QE_EXTRA_LABEL || cid == QE_ANS_LABEL) SetTextColor(dc, theme::TEXT);
				else SetTextColor(dc, theme::TEXT_SUB);
				static HBRUSH dlgStaticBg = CreateSolidBrush(theme::BG);
				return reinterpret_cast<INT_PTR>(dlgStaticBg);
			}
			case WM_CTLCOLOREDIT:
			{
				HDC dc = reinterpret_cast<HDC>(wp);
				SetBkMode(dc, OPAQUE);
				SetBkColor(dc, theme::CARD);
				SetTextColor(dc, theme::TEXT);
				static HBRUSH dlgEditBg = CreateSolidBrush(theme::CARD);
				return reinterpret_cast<INT_PTR>(dlgEditBg);
			}
			case WM_DRAWITEM:
				DrawDialogButton(reinterpret_cast<LPDRAWITEMSTRUCT>(lp));
				return TRUE;
			case WM_COMMAND:
			{
				auto* form = reinterpret_cast<QuestionForm*>(GetWindowLongPtrW(dlg, DWLP_USER));
				if (!form) return FALSE;
				int cid = LOWORD(wp);
				if ((cid == QE_STEM || cid == QE_ANSWER || (cid >= QE_LINE1 && cid <= QE_LINE4))
					&& (HIWORD(wp) == EN_SETFOCUS || HIWORD(wp) == EN_KILLFOCUS))
				{
					form->focusedEdit = (HIWORD(wp) == EN_SETFOCUS) ? cid : 0;
					InvalidateRect(dlg, nullptr, FALSE);
					return TRUE;
				}
				switch (cid)
				{
				case QE_TYPE:
					if (HIWORD(wp) == BN_CLICKED && !form->original.id)
					{
						int picked = ShowDropdownMenu(dlg, reinterpret_cast<HWND>(lp), typeNames, 3, form->type);
						if (picked >= 0 && picked != form->type)
						{
							form->type = picked;
							SetDlgItemTextW(dlg, QE_TYPE, typeNames[form->type]);
							ApplyQuestionLayout(dlg, *form, form->type);
						}
					}
					return TRUE;
				case QE_LEVEL:
					if (HIWORD(wp) == BN_CLICKED)
					{
						int picked = ShowDropdownMenu(dlg, reinterpret_cast<HWND>(lp), levelNames, 4, form->level);
						if (picked >= 0 && picked != form->level)
						{
							form->level = picked;
							SetDlgItemTextW(dlg, QE_LEVEL, levelNames[form->level]);
							InvalidateRect(reinterpret_cast<HWND>(lp), nullptr, FALSE);
						}
					}
					return TRUE;
				case IDCANCEL:
					EndDialog(dlg, IDCANCEL);
					return TRUE;
				case IDOK:
					try
					{
						auto text = [&](int id) {
							HWND field = GetDlgItem(dlg, id);
							std::wstring s(static_cast<size_t>(GetWindowTextLengthW(field)) + 1, L'\0');
							auto n = GetWindowTextW(field, s.data(), static_cast<int>(s.size()));
							s.resize(static_cast<size_t>(n));
							return ToUtf8(s);
						};
						auto required = [&](int id, const char* error) {
							auto s = text(id);
							if (s.find_first_not_of(" \t\r\n") == std::string::npos)
							{
								SetFocus(GetDlgItem(dlg, id));
								throw std::runtime_error(error);
							}
							return s;
						};
						int type = form->type;
						ProblemRecord q = form->original;
						q.type = type;
						q.level = form->level;
						q.lines.clear();
						if (form->original.id > 0)
							q.updated_by = "desktop";
						if (q.level < 0) throw std::runtime_error("请选择难度。");
						const bool stemHasMedia = (!q.image.empty() || !q.audio.empty());
						q.stem = stemHasMedia ? text(QE_STEM) : required(QE_STEM, "请输入题干。");
						if (type != 1)
						{
							for (int i = 0; i < 4; ++i)
							{
								const bool optHasImage = (type == 0 && !q.option_images[static_cast<size_t>(i)].empty());
								q.lines.push_back(optHasImage
									? text(QE_LINE1 + i)
									: required(QE_LINE1 + i, type == 0 ? "请填写全部四个选项。" : "请填写全部四条线索。"));
							}
						}
						q.answer = required(QE_ANSWER, "请输入答案。");
						const size_t ansFirst = q.answer.find_first_not_of(" \t\r\n");
						const size_t ansLast = q.answer.find_last_not_of(" \t\r\n");
						if (ansFirst != std::string::npos && ansLast != std::string::npos)
							q.answer = q.answer.substr(ansFirst, ansLast - ansFirst + 1);
						// Imported choice banks may use the answer text rather than a letter.
						if (type == 0 && q.answer.size() == 1 && q.answer[0] >= 'a' && q.answer[0] <= 'd')
							q.answer[0] -= 'a' - 'A';
						EnableWindow(GetDlgItem(dlg, IDOK), FALSE);
						EnableWindow(GetDlgItem(dlg, IDCANCEL), FALSE);
						HCURSOR prevCursor = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
						try
						{
							form->savedId = form->bankService->save_question(q, form->original, *form->liveBank, *form->unusedBank);
						}
						catch (...)
						{
							SetCursor(prevCursor);
							EnableWindow(GetDlgItem(dlg, IDOK), TRUE);
							EnableWindow(GetDlgItem(dlg, IDCANCEL), TRUE);
							throw;
						}
						SetCursor(prevCursor);
						form->savedType = type;
						EndDialog(dlg, IDOK);
					}
					catch (const std::exception& ex)
					{
						SetDlgItemTextW(dlg, QE_FEEDBACK, ToWide(ex.what()).c_str());
					}
					return TRUE;
				}
				break;
			}
			case WM_NCDESTROY:
			{
				auto* form = reinterpret_cast<QuestionForm*>(GetWindowLongPtrW(dlg, DWLP_USER));
				if (form && form->smallIcon)
				{
					DestroyIcon(form->smallIcon);
					form->smallIcon = nullptr;
				}
				break;
			}
			}
			return FALSE;
		}
	}

	QuestionDialogResult ShowQuestionDialog(
		HWND owner,
		bool adding,
		const ProblemRecord& original,
		const ProblemBankService& bankService,
		problem_list& liveBank,
		problem_list& unusedBank)
	{
		QuestionForm form;
		form.bankService = &bankService;
		form.liveBank = &liveBank;
		form.unusedBank = &unusedBank;
		form.original = original;
		if (adding)
			form.original.id = 0;

		INT_PTR res = DialogBoxParamW(
			GetModuleHandleW(nullptr),
			MAKEINTRESOURCEW(IDD_QUESTION),
			owner,
			QuestionDialogProc,
			reinterpret_cast<LPARAM>(&form));

		QuestionDialogResult out;
		if (res == -1)
			return out;
		out.opened = true;
		out.saved = (res == IDOK);
		out.type = out.saved ? form.savedType : form.original.type;
		out.id = out.saved ? form.savedId : form.original.id;
		return out;
	}
}
