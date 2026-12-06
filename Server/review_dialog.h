// review_dialog.h : 桌面端 AI 重复考点审查结果弹窗（分组展示与人工确认删除）。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#ifndef RES_REVIEW_DIALOG_H
#define RES_REVIEW_DIALOG_H

#include "gui_theme.h"
#include "problem_bank_service.h"
#include "problem_review.h"

namespace gui
{
	struct ReviewDialogResult
	{
		bool opened = false;
		bool deleted = false;
	};

	ReviewDialogResult ShowReviewResultDialog(
		HWND owner,
		const review::ProblemReviewReport& report,
		const ProblemBankService& bankService,
		problem_list& liveBank,
		problem_list& unusedBank);
}

#endif // RES_REVIEW_DIALOG_H
