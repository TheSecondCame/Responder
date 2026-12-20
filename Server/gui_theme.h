// gui_theme.h : 桌面管理程序常量、主题配色、DPI 缩放、字体与 GDI+ 绘图辅助。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#ifndef RES_GUI_THEME_H
#define RES_GUI_THEME_H

#include <winsock2.h>
#include <Windows.h>
#include <objidl.h>
#include <algorithm>
#include <string>

namespace Gdiplus {
	using std::min;
	using std::max;
}
#include <gdiplus.h>

#include "question_editor_ids.h"

// ===== 控件 ID =====
#define IDC_STATUS         1001
#define IDC_URL_LOCAL      1002
#define IDC_URL_LAN        1003
#define IDC_LOGIN_PIN      1004
#define IDC_BTN_START      1010
#define IDC_BTN_STOP       1011
#define IDC_BTN_BROWSER    1012
#define IDC_BTN_COPY_LOCAL 1013
#define IDC_BTN_COPY_LAN   1014
#define IDC_BTN_COPY_PIN   1015
#define IDC_BTN_RESET_AUTH 1016
#define IDC_STATS          1020
#define IDC_BTN_CONVERT    1021
#define IDC_BTN_MERGE      1022
#define IDC_BTN_DEDUP      1023
#define IDC_BTN_BACKUP     1024
#define IDC_BTN_RESTORE    1025
#define IDC_BTN_AI_REVIEW  1026
#define IDC_BTN_IMPORT_ZIP 1027
#define IDC_BTN_EXPORT_ZIP 1028
#define IDC_BTN_OPEN_WEB_EDITOR 1029
#define IDC_LOG            1030
#define IDC_HINT           1040

#define IDC_TITLE          1049
#define IDC_SUBTITLE       1050
#define IDC_STATIC_SVC     1051
#define IDC_STATIC_URL1    1061
#define IDC_STATIC_URL2    1062
#define IDC_STATIC_PIN     1063
#define IDC_STATIC_PB1     1064
#define IDC_STATIC_PB2     1065
#define IDC_STATIC_LOG     1066

namespace gui
{
	enum ControlId : int
	{
		NavService = 1100, NavProblems, NavMatches, NavSettings,
		Brand, BrandCaption, MatchTitle, MatchList, MatchRefresh, MatchOpen, MatchHint,
		SettingsTitle, AutoScroll, SettingsHint, BankList, BankFilter, BankAdd, BankEdit,
		BankSearchLabel, BankSearch, BankClearSearch
	};

	constexpr UINT WM_APP_OP_FINISHED = WM_APP + 1;
	constexpr UINT WM_APP_SERVER_STATE = WM_APP + 2;
	constexpr UINT_PTR kUiRefreshTimerId = 1;
	constexpr UINT_PTR kSearchDebounceTimerId = 2;

	inline const wchar_t* const pageNames[] = { L"服务管理", L"题库管理", L"比赛管理", L"设置" };
	inline const wchar_t* const typeNames[] = { L"选择题", L"填空题", L"信息题" };
	inline const wchar_t* const filterNames[] = { L"全部题型", L"选择题", L"填空题", L"信息题" };
	inline const wchar_t* const levelNames[] = { L"未指定", L"1 · 简单", L"2 · 中等", L"3 · 困难" };

	namespace theme
	{
		inline constexpr COLORREF BG            = RGB(243, 246, 251);
		inline constexpr COLORREF CARD          = RGB(255, 255, 255);
		inline constexpr COLORREF BORDER        = RGB(220, 230, 242);
		inline constexpr COLORREF TEXT          = RGB(19,  35,  58);
		inline constexpr COLORREF TEXT_SUB      = RGB(81,  100, 125);
		inline constexpr COLORREF TEXT_MUTED    = RGB(95, 112, 137);
		inline constexpr COLORREF ACCENT        = RGB(29,  99,  220);
		inline constexpr COLORREF ACCENT_HOT    = RGB(23,  82,  184);
		inline constexpr COLORREF ACCENT_DN     = RGB(18,  67,  153);
		inline constexpr COLORREF ACCENT_SOFT   = RGB(235, 242, 255);
		inline constexpr COLORREF ACCENT_BORDER = RGB(191, 219, 254);
		inline constexpr COLORREF ON            = RGB(21,  128, 61);
		inline constexpr COLORREF ON_SOFT       = RGB(220, 252, 231);
		inline constexpr COLORREF ON_BORDER     = RGB(134, 239, 172);
		inline constexpr COLORREF OFF           = RGB(100, 116, 139);
		inline constexpr COLORREF OFF_SOFT      = RGB(241, 245, 249);
		inline constexpr COLORREF WARN          = RGB(220, 38,  38);
		inline constexpr COLORREF WARN_SOFT     = RGB(254, 226, 226);
		inline constexpr COLORREF WARN_BORDER   = RGB(252, 165, 165);
		inline constexpr COLORREF AMBER         = RGB(180, 83,  9);
		inline constexpr COLORREF AMBER_SOFT    = RGB(254, 243, 199);
		inline constexpr COLORREF AMBER_BORDER  = RGB(252, 211, 77);
		inline constexpr COLORREF FIELD         = RGB(248, 250, 252);
	}

	struct GuiFonts
	{
		HFONT ui = nullptr;
		HFONT smallFont = nullptr;
		HFONT sect = nullptr;
		HFONT title = nullptr;
		HFONT pin = nullptr;
		HFONT stat = nullptr;
		HFONT mono = nullptr;
		HFONT icon = nullptr;
	};

	GuiFonts& Fonts();

	double GetDpiScale();
	void SetDpiScale(double scale);
	int S(int v);
	UINT GetWindowDpi(HWND hwnd);
	int GetMetricForDpi(int index, UINT dpi);
	void InitDpiScale();

	void CreateFonts();
	void DestroyFonts();
	void DestroyFontSet(GuiFonts& fonts);
	void UpdateWindowIcons(HWND hwnd, UINT dpi);
	void DestroyWindowIcons();

	void SetText(HWND h, const std::wstring& s);
	std::wstring GetText(HWND h);
	std::wstring ToWide(const std::string& s);
	std::string ToUtf8(const std::wstring& s);
	void ApplyDwmTheme(HWND hwnd);

	Gdiplus::Color ToGpColor(COLORREF c, BYTE alpha = 255);
	void BuildRoundedPath(Gdiplus::GraphicsPath& path, Gdiplus::REAL x, Gdiplus::REAL y,
		Gdiplus::REAL w, Gdiplus::REAL h, Gdiplus::REAL radius);
	void FillRoundRectAA(Gdiplus::Graphics& g, const RECT& r, float radius,
		COLORREF fill, COLORREF border, float borderWidth = 1.0f, bool shadow = false);
	COLORREF Blend(COLORREF from, COLORREF to, float weight);
	float EaseOutCubic(float t);
	void DrawFocusRingAA(Gdiplus::Graphics& g, const RECT& r, float radius, COLORREF color);
	void DrawDropdownChevron(Gdiplus::Graphics& g, const RECT& r, COLORREF color);
}

#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif

#endif // RES_GUI_THEME_H
