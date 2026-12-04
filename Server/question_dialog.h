// question_dialog.h : 桌面端单题新增/编辑模态弹窗。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#ifndef RES_QUESTION_DIALOG_H
#define RES_QUESTION_DIALOG_H

#include "gui_theme.h"
#include "problem_bank_service.h"

namespace gui
{
	struct QuestionDialogResult
	{
		bool opened = false;
		bool saved = false;
		int type = -1;
		int id = 0;
	};

	QuestionDialogResult ShowQuestionDialog(
		HWND owner,
		bool adding,
		const ProblemRecord& original,
		const ProblemBankService& bankService,
		problem_list& liveBank,
		problem_list& unusedBank);
}

#endif // RES_QUESTION_DIALOG_H
