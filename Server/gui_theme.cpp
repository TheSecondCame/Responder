// gui_theme.cpp : 桌面管理程序 DPI 缩放、字体、编码与 GDI+ 绘图辅助实现。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "gui_theme.h"
#include <dwmapi.h>
#include <cstring>

namespace gui
{
	namespace
	{
		double g_scale = 1.0;
		GuiFonts g_fonts;
	}

	GuiFonts& Fonts()
	{
		return g_fonts;
	}

	double GetDpiScale()
	{
		return g_scale;
	}

	void SetDpiScale(double scale)
	{
		g_scale = scale > 0.0 ? scale : 1.0;
	}

	int S(int v)
	{
		return static_cast<int>(v * g_scale + 0.5);
	}

	UINT GetWindowDpi(HWND hwnd)
	{
		if (hwnd)
		{
			if (HMODULE u32 = GetModuleHandleW(L"user32.dll"))
			{
				typedef UINT(WINAPI* GetDpiFn)(HWND);
				auto fn = reinterpret_cast<GetDpiFn>(GetProcAddress(u32, "GetDpiForWindow"));
				if (fn)
				{
					UINT dpi = fn(hwnd);
					if (dpi > 0) return dpi;
				}
			}
		}
		HDC dc = GetDC(nullptr);
		int dpi = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
		if (dc) ReleaseDC(nullptr, dc);
		return dpi > 0 ? static_cast<UINT>(dpi) : 96;
	}

	int GetMetricForDpi(int index, UINT dpi)
	{
		if (HMODULE u32 = GetModuleHandleW(L"user32.dll"))
		{
			typedef int(WINAPI* GetMetFn)(int, UINT);
			auto fn = reinterpret_cast<GetMetFn>(GetProcAddress(u32, "GetSystemMetricsForDpi"));
			if (fn) return fn(index, dpi);
		}
		return GetSystemMetrics(index);
	}

	void InitDpiScale()
	{
		g_scale = GetWindowDpi(nullptr) / 96.0;
	}

	void CreateFonts()
	{
		LOGFONTW lf = { 0 };
		lf.lfCharSet = DEFAULT_CHARSET;
		lf.lfQuality = CLEARTYPE_QUALITY;

		auto make = [&](int h, int weight, const wchar_t* face) -> HFONT {
			lf.lfHeight = -S(-h);
			lf.lfWeight = weight;
			wcscpy_s(lf.lfFaceName, face);
			return CreateFontIndirectW(&lf);
		};

		g_fonts.icon      = make(-17, FW_NORMAL,   L"Segoe MDL2 Assets");
		g_fonts.ui        = make(-14, FW_NORMAL,   L"Microsoft YaHei UI");
		g_fonts.smallFont = make(-12, FW_NORMAL,   L"Microsoft YaHei UI");
		g_fonts.sect      = make(-16, FW_SEMIBOLD, L"Microsoft YaHei UI");
		g_fonts.title     = make(-22, FW_BOLD,     L"Microsoft YaHei UI");
		g_fonts.stat      = make(-14, FW_SEMIBOLD, L"Microsoft YaHei UI");
		g_fonts.pin       = make(-24, FW_BOLD,     L"Consolas");
		g_fonts.mono      = make(-13, FW_NORMAL,   L"Consolas");
	}

	void DestroyFontSet(GuiFonts& fonts)
	{
		auto del = [](HFONT& f) {
			if (f)
			{
				DeleteObject(f);
				f = nullptr;
			}
		};
		del(fonts.icon);
		del(fonts.ui);
		del(fonts.smallFont);
		del(fonts.sect);
		del(fonts.title);
		del(fonts.pin);
		del(fonts.stat);
		del(fonts.mono);
	}

	void DestroyFonts()
	{
		DestroyFontSet(g_fonts);
	}

	namespace
	{
		HICON g_bigWindowIcon = nullptr;
		HICON g_smWindowIcon = nullptr;
	}

	void UpdateWindowIcons(HWND hwnd, UINT dpi)
	{
		HINSTANCE hInst = GetModuleHandleW(nullptr);
		HICON bigIc = reinterpret_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(IDI_RESPONDER), IMAGE_ICON,
			GetMetricForDpi(SM_CXICON, dpi), GetMetricForDpi(SM_CYICON, dpi), LR_DEFAULTCOLOR));
		HICON smIc = reinterpret_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(IDI_RESPONDER), IMAGE_ICON,
			GetMetricForDpi(SM_CXSMICON, dpi), GetMetricForDpi(SM_CYSMICON, dpi), LR_DEFAULTCOLOR));
		if (bigIc)
		{
			SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(bigIc));
			if (g_bigWindowIcon && g_bigWindowIcon != bigIc) DestroyIcon(g_bigWindowIcon);
			g_bigWindowIcon = bigIc;
		}
		if (smIc)
		{
			SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smIc));
			if (g_smWindowIcon && g_smWindowIcon != smIc) DestroyIcon(g_smWindowIcon);
			g_smWindowIcon = smIc;
		}
	}

	void DestroyWindowIcons()
	{
		if (g_bigWindowIcon)
		{
			DestroyIcon(g_bigWindowIcon);
			g_bigWindowIcon = nullptr;
		}
		if (g_smWindowIcon)
		{
			DestroyIcon(g_smWindowIcon);
			g_smWindowIcon = nullptr;
		}
	}

	void SetText(HWND h, const std::wstring& s)
	{
		if (h) SetWindowTextW(h, s.c_str());
	}

	std::wstring GetText(HWND h)
	{
		if (!h) return L"";
		int len = GetWindowTextLengthW(h);
		if (len <= 0) return L"";
		std::wstring out(static_cast<size_t>(len) + 1, L'\0');
		int n = GetWindowTextW(h, out.data(), len + 1);
		out.resize(static_cast<size_t>(n));
		return out;
	}

	std::wstring ToWide(const std::string& s)
	{
		if (s.empty()) return L"";
		int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
		std::wstring out(static_cast<size_t>(n), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &out[0], n);
		return out;
	}

	std::string ToUtf8(const std::wstring& s)
	{
		if (s.empty()) return "";
		int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
		std::string out(static_cast<size_t>(n), '\0');
		WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &out[0], n, nullptr, nullptr);
		return out;
	}

	void ApplyDwmTheme(HWND hwnd)
	{
		BOOL dark = FALSE;
		DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
		COLORREF cap = theme::BG;
		COLORREF txt = theme::TEXT;
		COLORREF brd = theme::BORDER;
		DwmSetWindowAttribute(hwnd, 35 /* DWMWA_CAPTION_COLOR */, &cap, sizeof(cap));
		DwmSetWindowAttribute(hwnd, 36 /* DWMWA_TEXT_COLOR */, &txt, sizeof(txt));
		DwmSetWindowAttribute(hwnd, 34 /* DWMWA_BORDER_COLOR */, &brd, sizeof(brd));
	}

	Gdiplus::Color ToGpColor(COLORREF c, BYTE alpha)
	{
		return Gdiplus::Color(alpha, GetRValue(c), GetGValue(c), GetBValue(c));
	}

	void BuildRoundedPath(Gdiplus::GraphicsPath& path, Gdiplus::REAL x, Gdiplus::REAL y,
		Gdiplus::REAL w, Gdiplus::REAL h, Gdiplus::REAL radius)
	{
		path.Reset();
		if (w <= 0 || h <= 0) return;
		Gdiplus::REAL d = (std::min)(radius * 2.0f, (std::min)(w, h));
		if (d <= 0.5f)
		{
			path.AddRectangle(Gdiplus::RectF(x, y, w, h));
			return;
		}
		path.AddArc(x, y, d, d, 180.0f, 90.0f);
		path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
		path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
		path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
		path.CloseFigure();
	}

	void FillRoundRectAA(Gdiplus::Graphics& g, const RECT& r, float radius,
		COLORREF fill, COLORREF border, float borderWidth, bool shadow)
	{
		Gdiplus::REAL x = static_cast<Gdiplus::REAL>(r.left);
		Gdiplus::REAL y = static_cast<Gdiplus::REAL>(r.top);
		Gdiplus::REAL w = static_cast<Gdiplus::REAL>(r.right - r.left) - 1.0f;
		Gdiplus::REAL h = static_cast<Gdiplus::REAL>(r.bottom - r.top) - 1.0f;
		if (w <= 1.0f || h <= 1.0f) return;

		if (shadow)
		{
			for (int i = 2; i >= 1; --i)
			{
				Gdiplus::GraphicsPath sp;
				BuildRoundedPath(sp, x, y + static_cast<Gdiplus::REAL>(i), w, h, radius);
				Gdiplus::Pen spPen(Gdiplus::Color(i == 2 ? 9 : 14, 19, 35, 58), static_cast<Gdiplus::REAL>(i * 2));
				spPen.SetLineJoin(Gdiplus::LineJoinRound);
				g.DrawPath(&spPen, &sp);
			}
		}

		Gdiplus::GraphicsPath path;
		BuildRoundedPath(path, x, y, w, h, radius);
		Gdiplus::SolidBrush br(ToGpColor(fill));
		g.FillPath(&br, &path);
		if (borderWidth > 0.0f)
		{
			Gdiplus::Pen pen(ToGpColor(border), borderWidth);
			g.DrawPath(&pen, &path);
		}
	}

	COLORREF Blend(COLORREF from, COLORREF to, float weight)
	{
		auto mix = [weight](int a, int b) { return static_cast<int>(a + (b - a) * weight + 0.5f); };
		return RGB(mix(GetRValue(from), GetRValue(to)),
			mix(GetGValue(from), GetGValue(to)),
			mix(GetBValue(from), GetBValue(to)));
	}

	float EaseOutCubic(float t)
	{
		float u = 1.0f - std::clamp(t, 0.0f, 1.0f);
		return 1.0f - u * u * u;
	}

	void DrawFocusRingAA(Gdiplus::Graphics& g, const RECT& r, float radius, COLORREF color)
	{
		RECT fr = r;
		InflateRect(&fr, -S(2), -S(2));
		Gdiplus::REAL x = static_cast<Gdiplus::REAL>(fr.left);
		Gdiplus::REAL y = static_cast<Gdiplus::REAL>(fr.top);
		Gdiplus::REAL w = static_cast<Gdiplus::REAL>(fr.right - fr.left) - 1.0f;
		Gdiplus::REAL h = static_cast<Gdiplus::REAL>(fr.bottom - fr.top) - 1.0f;
		if (w <= 2.0f || h <= 2.0f) return;
		Gdiplus::GraphicsPath path;
		BuildRoundedPath(path, x, y, w, h, (std::max)(1.0f, radius - static_cast<float>(S(2))));
		Gdiplus::Pen pen(ToGpColor(color, 180), 1.5f);
		g.DrawPath(&pen, &path);
	}

	void DrawDropdownChevron(Gdiplus::Graphics& g, const RECT& r, COLORREF color)
	{
		Gdiplus::REAL cx = static_cast<Gdiplus::REAL>(r.right - S(14));
		Gdiplus::REAL cy = static_cast<Gdiplus::REAL>(r.top + r.bottom) * 0.5f;
		Gdiplus::REAL dx = static_cast<Gdiplus::REAL>(S(4));
		Gdiplus::REAL dy = static_cast<Gdiplus::REAL>(S(2));
		Gdiplus::PointF pts[3] = {
			{ cx - dx, cy - dy },
			{ cx,      cy + dy },
			{ cx + dx, cy - dy }
		};
		Gdiplus::Pen pen(ToGpColor(color), (std::max)(1.4f, static_cast<float>(S(15)) * 0.1f));
		pen.SetStartCap(Gdiplus::LineCapRound);
		pen.SetEndCap(Gdiplus::LineCapRound);
		pen.SetLineJoin(Gdiplus::LineJoinRound);
		g.DrawLines(&pen, pts, 3);
	}
}
