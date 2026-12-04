// competition_scoring.h : 比赛计分解析与排名计算（纯逻辑，不依赖 HTTP/UI）。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#ifndef RESPONDER_COMPETITION_SCORING_H
#define RESPONDER_COMPETITION_SCORING_H

#include "responder_competition.h"
#include <iostream>
#include <string>
#include <vector>

namespace competition_result_info
{
	struct competition_result
	{
		std::string team_name;
		int score = 0;
		int ranking = -1;
	};

	using teamlist = std::vector<competition_result>;

	// 按分数降序排序并计算名次（同分并列；score == -1 视为淘汰，排在最后且 ranking = -1）
	void get_ranking(const competition& c, teamlist& result);
}

// 从流中逐行解析各队比分（返回 true 表示全部队伍均成功解析，缺失或异常条目按 0 处理并记警告）
bool parse_scores_stream(std::istream& in, size_t team_count, std::vector<int>& out_scores,
	std::ostream& log = std::cout, const std::string& source_label = "scores.json");

#endif // RESPONDER_COMPETITION_SCORING_H
