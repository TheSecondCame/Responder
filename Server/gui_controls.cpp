// gui_controls.cpp : 自绘按钮动画、列表表头绘制、弹出菜单与剪贴板辅助实现。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "gui_controls.h"
#include <cstring>
#include <cwchar>
#include <map>

namespace gui
{
	namespace
	{
		struct ButtonMotion
		{
			float hover = 0.0f;
			float press = 0.0f;
			bool inside = false;
			bool down = false;
			ULONGLONG lastFrame = 0;
		};

		std::map<HWND, ButtonMotion> g_motions;
		constexpr UINT_PTR kMotionTimer = 0x5354;

		void AnimateButton(HWND button, ButtonMotion& motion, bool inside, bool down)
		{
			if (motion.inside == inside && motion.down == down) return;
			motion.inside = inside;
			motion.down = down;
			BOOL animate = TRUE;
			SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animate, 0);
			if (animate && SetTimer(button, kMotionTimer, 10, nullptr))
			{
				// 即使两次输入落在同一帧内，轻点也有可见的按压反馈。
				if (down) motion.press = (std::max)(motion.press, 0.55f);
				motion.lastFrame = GetTickCount64();
			}
			else
			{
				motion.hover = inside ? 1.0f : 0.0f;
				motion.press = down ? 1.0f : 0.0f;
			}
			RedrawWindow(button, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
		}

		LRESULT CALLBACK ButtonInput(HWND button, UINT msg, WPARAM wp, LPARAM lp,
			UINT_PTR subclass, DWORD_PTR data)
		{
			auto& motion = *reinterpret_cast<ButtonMotion*>(data);
			switch (msg)
			{
			case WM_MOUSEMOVE:
			{
				RECT bounds{};
				GetClientRect(button, &bounds);
				POINT pt = { static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp)) };
				bool inside = IsWindowEnabled(button) && PtInRect(&bounds, pt);
				if (inside && !motion.inside)
				{
					TRACKMOUSEEVENT track = { sizeof(track), TME_LEAVE, button, 0 };
					TrackMouseEvent(&track);
				}
				AnimateButton(button, motion, inside, motion.down);
				break;
			}
			case WM_MOUSELEAVE:
				AnimateButton(button, motion, false, motion.down);
				break;
			case WM_LBUTTONDOWN:
			case WM_LBUTTONDBLCLK:
				if (IsWindowEnabled(button)) AnimateButton(button, motion, true, true);
				break;
			case WM_KEYDOWN:
				if (wp == VK_SPACE && IsWindowEnabled(button)) AnimateButton(button, motion, motion.inside, true);
				break;
			case WM_KEYUP:
				if (wp != VK_SPACE) break;
				[[fallthrough]];
			case WM_LBUTTONUP:
			case WM_CAPTURECHANGED:
			case WM_CANCELMODE:
			case WM_KILLFOCUS:
				AnimateButton(button, motion, motion.inside, false);
				break;
			case BM_SETSTATE:
				AnimateButton(button, motion, motion.inside, wp != 0 && IsWindowEnabled(button));
				break;
			case WM_SHOWWINDOW:
			case WM_ENABLE:
				if (!wp)
				{
					KillTimer(button, kMotionTimer);
					motion = {};
				}
				break;
			case WM_TIMER:
				if (wp == kMotionTimer)
				{
					const auto now = GetTickCount64();
					const float elapsed = (std::min)(40.0f, static_cast<float>(now - motion.lastFrame));
					motion.lastFrame = now;
					auto advance = [elapsed](float value, bool towardsOne, float duration) {
						return towardsOne
							? (std::min)(1.0f, value + elapsed / duration)
							: (std::max)(0.0f, value - elapsed / duration);
					};
					motion.hover = advance(motion.hover, motion.inside, 160.0f);
					motion.press = advance(motion.press, motion.down, motion.down ? 70.0f : 130.0f);
					if (motion.hover == static_cast<float>(motion.inside) && motion.press == static_cast<float>(motion.down))
						KillTimer(button, kMotionTimer);
					RedrawWindow(button, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
					return 0;
				}
				break;
			case WM_NCDESTROY:
				KillTimer(button, kMotionTimer);
				RemoveWindowSubclass(button, ButtonInput, subclass);
				g_motions.erase(button);
				break;
			}
			return DefSubclassProc(button, msg, wp, lp);
		}

		LRESULT DrawListHeader(NMCUSTOMDRAW* cd)
		{
			switch (cd->dwDrawStage)
			{
			case CDDS_PREPAINT:
			{
				HBRUSH bg = CreateSolidBrush(theme::FIELD);
				FillRect(cd->hdc, &cd->rc, bg);
				DeleteObject(bg);
				HPEN pen = CreatePen(PS_SOLID, 1, theme::BORDER);
				HGDIOBJ oldPen = SelectObject(cd->hdc, pen);
				MoveToEx(cd->hdc, cd->rc.left, cd->rc.bottom - 1, nullptr);
				LineTo(cd->hdc, cd->rc.right, cd->rc.bottom - 1);
				SelectObject(cd->hdc, oldPen);
				DeleteObject(pen);
				return CDRF_NOTIFYITEMDRAW;
			}
			case CDDS_ITEMPREPAINT:
			{
				wchar_t text[128] = L"";
				HDITEMW item{};
				item.mask = HDI_TEXT;
				item.pszText = text;
				item.cchTextMax = 128;
				HWND header = cd->hdr.hwndFrom;
				SendMessageW(header, HDM_GETITEMW, static_cast<WPARAM>(cd->dwItemSpec), reinterpret_cast<LPARAM>(&item));

				RECT rc = cd->rc;
				HBRUSH itemBg = CreateSolidBrush(theme::FIELD);
				FillRect(cd->hdc, &rc, itemBg);
				DeleteObject(itemBg);
				HPEN btm = CreatePen(PS_SOLID, 1, theme::BORDER);
				HGDIOBJ oldBtmPen = SelectObject(cd->hdc, btm);
				MoveToEx(cd->hdc, rc.left, rc.bottom - 1, nullptr);
				LineTo(cd->hdc, rc.right, rc.bottom - 1);
				SelectObject(cd->hdc, oldBtmPen);
				DeleteObject(btm);

				if (cd->dwItemSpec > 0)
				{
					HPEN sep = CreatePen(PS_SOLID, 1, theme::BORDER);
					HGDIOBJ oldPen = SelectObject(cd->hdc, sep);
					MoveToEx(cd->hdc, rc.left, rc.top + S(8), nullptr);
					LineTo(cd->hdc, rc.left, rc.bottom - S(8));
					SelectObject(cd->hdc, oldPen);
					DeleteObject(sep);
				}

				rc.left += S(12);
				rc.right -= S(8);
				SetBkMode(cd->hdc, TRANSPARENT);
				SetTextColor(cd->hdc, theme::TEXT_SUB);
				const auto& fonts = Fonts();
				HGDIOBJ oldFont = SelectObject(cd->hdc, fonts.smallFont ? fonts.smallFont : fonts.ui);
				DrawTextW(cd->hdc, text, -1, &rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
				SelectObject(cd->hdc, oldFont);
				return CDRF_SKIPDEFAULT;
			}
			}
			return CDRF_DODEFAULT;
		}
	}

	void TrackOwnerButton(HWND button)
	{
		if (!button) return;
		auto& motion = g_motions[button];
		if (!SetWindowSubclass(button, ButtonInput, 1, reinterpret_cast<DWORD_PTR>(&motion)))
			g_motions.erase(button);
	}

	void ReadButtonMotion(HWND button, float& hover, float& press)
	{
		auto it = g_motions.find(button);
		if (it == g_motions.end())
		{
			hover = 0.0f;
			press = 0.0f;
			return;
		}
		hover = it->second.hover;
		press = it->second.press;
	}

	HWND Mk(HWND parent, const wchar_t* cls, const wchar_t* text, DWORD style,
		int x, int y, int w, int h, int id, HFONT f, DWORD exStyle)
	{
		HWND c = CreateWindowExW(exStyle, cls, text,
			WS_CHILD | WS_VISIBLE | style | (_wcsicmp(cls, L"BUTTON") == 0 ? WS_TABSTOP : 0),
			x, y, w, h, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
		SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
		if (c && _wcsicmp(cls, L"BUTTON") == 0 && (style & BS_TYPEMASK) == BS_OWNERDRAW)
			TrackOwnerButton(c);
		return c;
	}

	int ShowDropdownMenu(HWND owner, HWND btn, const wchar_t* const* items, int count, int current)
	{
		HMENU menu = CreatePopupMenu();
		if (!menu) return -1;
		for (int i = 0; i < count; ++i)
		{
			UINT flags = MF_STRING | (i == current ? MF_CHECKED : 0);
			AppendMenuW(menu, flags, static_cast<UINT_PTR>(i + 1), items[i]);
		}
		RECT wr{};
		GetWindowRect(btn, &wr);
		SetForegroundWindow(owner);
		int cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_LEFTBUTTON,
			wr.left, wr.bottom + S(3), owner, nullptr);
		PostMessageW(owner, WM_NULL, 0, 0);
		DestroyMenu(menu);
		return cmd > 0 ? cmd - 1 : -1;
	}

	bool CopyTextToClipboard(HWND hwnd, const std::wstring& text)
	{
		if (text.empty() || text == L"—") return false;
		size_t bytes = (text.size() + 1) * sizeof(wchar_t);
		HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
		if (!hMem) return false;
		void* ptr = GlobalLock(hMem);
		if (!ptr)
		{
			GlobalFree(hMem);
			return false;
		}
		std::memcpy(ptr, text.c_str(), bytes);
		GlobalUnlock(hMem);

		bool copied = false;
		if (OpenClipboard(hwnd))
		{
			copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, hMem) != nullptr;
			CloseClipboard();
		}
		if (!copied) GlobalFree(hMem);
		return copied;
	}

	void DrawStatusBadge(HDC dc, const RECT& r, int statusKind, const std::wstring& statusText)
	{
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

		COLORREF bg = theme::OFF_SOFT, border = theme::BORDER, dot = theme::OFF, fg = theme::TEXT_SUB;
		if (statusKind == 1)
		{
			bg = theme::ON_SOFT; border = theme::ON_BORDER; dot = theme::ON; fg = theme::ON;
		}
		else if (statusKind == 2)
		{
			bg = theme::AMBER_SOFT; border = theme::AMBER_BORDER; dot = theme::AMBER; fg = theme::AMBER;
		}
		else if (statusKind == 3)
		{
			bg = theme::WARN_SOFT; border = theme::WARN_BORDER; dot = theme::WARN; fg = theme::WARN;
		}

		const wchar_t* label = statusText.empty() ? L"服务未启动" : statusText.c_str();
		const auto& fonts = Fonts();
		HFONT oldF = static_cast<HFONT>(SelectObject(memDC, fonts.smallFont ? fonts.smallFont : fonts.ui));
		SIZE ts{};
		GetTextExtentPoint32W(memDC, label, static_cast<int>(wcslen(label)), &ts);
		int pillW = (std::min)(w - 2, static_cast<int>(ts.cx) + S(36));
		int pillH = (std::min)(h - 2, S(28));
		RECT pill = { w - pillW - 1, (h - pillH) / 2, w - 1, (h + pillH) / 2 };

		{
			Gdiplus::Graphics g(memDC);
			g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
			g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
			FillRoundRectAA(g, pill, static_cast<float>(pillH) * 0.5f, bg, border, 1.0f, false);

			float dotSize = static_cast<float>(S(8));
			float dotX = static_cast<float>(pill.left) + static_cast<float>(S(12));
			float dotY = static_cast<float>(pill.top) + (static_cast<float>(pillH) - dotSize) * 0.5f;
			Gdiplus::SolidBrush dotBr(ToGpColor(dot));
			g.FillEllipse(&dotBr, dotX, dotY, dotSize, dotSize);
		}

		SetBkMode(memDC, TRANSPARENT);
		SetTextColor(memDC, fg);
		RECT textBox = pill;
		textBox.left += S(25);
		textBox.right -= S(10);
		DrawTextW(memDC, label, -1, &textBox, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
		SelectObject(memDC, oldF);

		BitBlt(dc, r.left, r.top, w, h, memDC, 0, 0, SRCCOPY);
		SelectObject(memDC, oldBmp);
		DeleteObject(memBmp);
		DeleteDC(memDC);
	}

	void DrawButton(LPDRAWITEMSTRUCT dis, int currentPage, const ULONGLONG copyFeedbackUntil[3],
		int statusKind, const std::wstring& statusText)
	{
		if (dis->CtlID == IDC_STATUS)
		{
			DrawStatusBadge(dis->hDC, dis->rcItem, statusKind, statusText);
			return;
		}

		HDC dc = dis->hDC;
		RECT r = dis->rcItem;
		int w = r.right - r.left;
		int h = r.bottom - r.top;
		if (w <= 0 || h <= 0) return;

		HDC memDC = CreateCompatibleDC(dc);
		HBITMAP memBmp = CreateCompatibleBitmap(dc, w, h);
		HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

		RECT local = { 0, 0, w, h };
		bool disabled = (dis->itemState & ODS_DISABLED) != 0;
		bool keyboardFocus = (dis->itemState & ODS_FOCUS) != 0 && (dis->itemState & ODS_NOFOCUSRECT) == 0;
		float rawHot = 0.0f;
		float rawPress = 0.0f;
		ReadButtonMotion(dis->hwndItem, rawHot, rawPress);
		if (disabled)
		{
			rawHot = 0.0f;
			rawPress = 0.0f;
		}
		else if ((dis->itemState & ODS_SELECTED) != 0 && g_motions.find(dis->hwndItem) == g_motions.end())
		{
			rawPress = 1.0f;
		}
		float hot = EaseOutCubic(rawHot);
		float press = EaseOutCubic(rawPress);
		int id = static_cast<int>(dis->CtlID);
		const float radius = static_cast<float>(S(8));
		const auto& fonts = Fonts();

		if (id >= NavService && id <= NavSettings)
		{
			bool active = currentPage == id;
			FillRect(memDC, &local, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
			COLORREF surface = active ? theme::ACCENT_SOFT : theme::CARD;
			surface = Blend(Blend(surface, active ? RGB(221, 234, 255) : theme::FIELD, hot),
				RGB(205, 224, 255), press);
			RECT pill = local;
			{
				Gdiplus::Graphics g(memDC);
				g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
				g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
				FillRoundRectAA(g, pill, radius, surface, active ? theme::ACCENT_BORDER : surface, 1.0f, false);
				if (active)
				{
					RECT bar = { pill.left + S(2), pill.top + S(9), pill.left + S(5), pill.bottom - S(9) };
					FillRoundRectAA(g, bar, static_cast<float>(S(2)), theme::ACCENT, theme::ACCENT, 0.0f, false);
				}
				if (keyboardFocus)
					DrawFocusRingAA(g, pill, radius, theme::ACCENT);
			}
			SetBkMode(memDC, TRANSPARENT);
			SetTextColor(memDC, active ? theme::ACCENT_DN : Blend(theme::TEXT_SUB, theme::ACCENT, hot));
			HGDIOBJ prev = SelectObject(memDC, fonts.icon);
			const wchar_t glyphs[] = { 0xE968, 0xE8F1, 0xE9D9, 0xE713 };
			RECT textBox = pill;
			textBox.left += S(16);
			DrawTextW(memDC, &glyphs[id - NavService], 1, &textBox, DT_SINGLELINE | DT_VCENTER);
			textBox.left += S(30);
			SelectObject(memDC, active ? fonts.sect : fonts.ui);
			DrawTextW(memDC, pageNames[id - NavService], -1, &textBox, DT_SINGLELINE | DT_VCENTER);
			SelectObject(memDC, prev);
			BitBlt(dc, r.left, r.top, w, h, memDC, 0, 0, SRCCOPY);
			SelectObject(memDC, oldBmp);
			DeleteObject(memBmp);
			DeleteDC(memDC);
			return;
		}

		bool dropdown = (id == BankFilter);
		bool primary = (id == IDC_BTN_START || id == BankAdd || id == MatchOpen);
		bool copied = (id == IDC_BTN_COPY_LOCAL && copyFeedbackUntil[0])
			|| (id == IDC_BTN_COPY_LAN && copyFeedbackUntil[1])
			|| (id == IDC_BTN_COPY_PIN && copyFeedbackUntil[2]);
		bool dangerOutline = (id == IDC_BTN_STOP);
		bool accentOutline = (id == IDC_BTN_AI_REVIEW);

		COLORREF bg, fg, border;
		if (disabled)
		{
			bg = theme::OFF_SOFT;
			fg = theme::TEXT_MUTED;
			border = theme::BORDER;
		}
		else if (dropdown)
		{
			bg = Blend(Blend(theme::FIELD, theme::ACCENT_SOFT, hot * 0.55f), RGB(219, 232, 252), press);
			fg = theme::TEXT;
			border = Blend(theme::BORDER, theme::ACCENT, (std::max)(hot * 0.65f, keyboardFocus ? 1.0f : 0.0f));
		}
		else if (copied)
		{
			bg = theme::ON_SOFT;
			fg = theme::ON;
			border = theme::ON_BORDER;
		}
		else if (primary)
		{
			bg = Blend(Blend(theme::ACCENT, theme::ACCENT_HOT, hot), theme::ACCENT_DN, press);
			fg = RGB(255, 255, 255);
			border = bg;
		}
		else if (dangerOutline)
		{
			bg = Blend(Blend(theme::CARD, theme::WARN_SOFT, hot), RGB(254, 202, 202), press);
			fg = Blend(theme::WARN, RGB(185, 28, 28), hot);
			border = Blend(theme::BORDER, theme::WARN_BORDER, (std::max)(hot, press));
		}
		else if (accentOutline)
		{
			bg = Blend(Blend(theme::ACCENT_SOFT, RGB(219, 234, 254), hot), RGB(199, 221, 252), press);
			fg = theme::ACCENT_DN;
			border = Blend(theme::ACCENT_BORDER, theme::ACCENT, (std::max)(hot, press));
		}
		else
		{
			bg = Blend(Blend(theme::CARD, theme::ACCENT_SOFT, hot), RGB(212, 227, 252), press);
			fg = Blend(theme::TEXT, theme::ACCENT_DN, hot);
			border = Blend(theme::BORDER, theme::ACCENT_BORDER, (std::max)(hot, press));
		}

		HBRUSH bgBr = CreateSolidBrush(theme::CARD);
		FillRect(memDC, &local, bgBr);
		DeleteObject(bgBr);

		RECT rr = local;
		InflateRect(&rr, -1, -1);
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

		wchar_t text[128] = { 0 };
		GetWindowTextW(dis->hwndItem, text, 128);

		SetBkMode(memDC, TRANSPARENT);
		SetTextColor(memDC, fg);
		bool smallBtn = (id == IDC_BTN_COPY_LOCAL || id == IDC_BTN_COPY_LAN || id == IDC_BTN_COPY_PIN || id == IDC_BTN_RESET_AUTH || id == BankClearSearch);
		HFONT old = static_cast<HFONT>(SelectObject(memDC, smallBtn && fonts.smallFont ? fonts.smallFont : fonts.ui));
		if (dropdown)
		{
			RECT textBox = rr;
			textBox.left += S(12);
			textBox.right -= S(24);
			DrawTextW(memDC, text, -1, &textBox, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
		}
		else
		{
			DrawTextW(memDC, text, -1, &rr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		}
		SelectObject(memDC, old);

		BitBlt(dc, r.left, r.top, w, h, memDC, 0, 0, SRCCOPY);
		SelectObject(memDC, oldBmp);
		DeleteObject(memBmp);
		DeleteDC(memDC);
	}

	LRESULT CALLBACK ListHeaderSubclass(HWND list, UINT msg, WPARAM wp, LPARAM lp,
		UINT_PTR subclass, DWORD_PTR)
	{
		if (msg == WM_NOTIFY)
		{
			auto* note = reinterpret_cast<NMHDR*>(lp);
			if (note && note->code == NM_CUSTOMDRAW && note->hwndFrom == ListView_GetHeader(list))
				return DrawListHeader(reinterpret_cast<NMCUSTOMDRAW*>(lp));
		}
		else if (msg == WM_NCDESTROY)
		{
			RemoveWindowSubclass(list, ListHeaderSubclass, subclass);
		}
		return DefSubclassProc(list, msg, wp, lp);
	}
}
