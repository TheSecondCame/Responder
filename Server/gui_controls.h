// gui_controls.h : 自绘按钮动画、列表表头绘制、弹出菜单与剪贴板辅助。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#ifndef RES_GUI_CONTROLS_H
#define RES_GUI_CONTROLS_H

#include "gui_theme.h"
#include <CommCtrl.h>

namespace gui
{
	void TrackOwnerButton(HWND button);
	void ReadButtonMotion(HWND button, float& hover, float& press);

	HWND Mk(HWND parent, const wchar_t* cls, const wchar_t* text, DWORD style,
		int x, int y, int w, int h, int id, HFONT f, DWORD exStyle = 0);

	int ShowDropdownMenu(HWND owner, HWND btn, const wchar_t* const* items, int count, int current);
	bool CopyTextToClipboard(HWND hwnd, const std::wstring& text);

	void DrawStatusBadge(HDC dc, const RECT& r, int statusKind, const std::wstring& statusText);
	void DrawButton(LPDRAWITEMSTRUCT dis, int currentPage, const ULONGLONG copyFeedbackUntil[3],
		int statusKind, const std::wstring& statusText);

	LRESULT CALLBACK ListHeaderSubclass(HWND list, UINT msg, WPARAM wp, LPARAM lp,
		UINT_PTR subclass, DWORD_PTR);
}

#endif // RES_GUI_CONTROLS_H
