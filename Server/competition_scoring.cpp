// competition_scoring.cpp : 比赛计分解析与排名计算实现。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "competition_scoring.h"
#include <algorithm>

namespace
{
	bool try_parse_score_line(const std::string& raw, int& out)
	{
		size_t start = 0;
		size_t end = raw.size();
		while (start < end && (raw[start] == ' ' || raw[start] == '\t' || raw[start] == '\r'))
			++start;
		while (end > start && (raw[end - 1] == ' ' || raw[end - 1] == '\t' || raw[end - 1] == '\r'))
			--end;
		if (start == end)
			return false;
		const std::string trimmed = raw.substr(start, end - start);
		try
		{
			size_t idx = 0;
			int val = std::stoi(trimmed, &idx);
			if (idx != trimmed.size())
				return false;
			out = val;
			return true;
		}
		catch (...)
		{
			return false;
		}
	}

	bool compare_competition_result(
		const competition_result_info::competition_result& a,
		const competition_result_info::competition_result& b)
	{
		const bool a_elim = (a.score == -1);
		const bool b_elim = (b.score == -1);
		if (a_elim != b_elim)
			return !a_elim;
		if (a.score != b.score)
			return a.score > b.score;
		return a.team_name < b.team_name;
	}
}

namespace competition_result_info
{
	void get_ranking(const competition& c, teamlist& result)
	{
		result.clear();
		result.reserve(c.teams.size());
		for (size_t i = 0; i < c.teams.size(); ++i)
		{
			const int score = (i < c.team_scores.size()) ? c.team_scores[i] : 0;
			result.push_back({ c.teams[i].first, score, -1 });
		}
		std::sort(result.begin(), result.end(), compare_competition_result);
		for (size_t i = 0; i < result.size(); ++i)
		{
			if (result[i].score == -1)
			{
				result[i].ranking = -1;
				continue;
			}
			if (i == 0 || result[i].score != result[i - 1].score)
				result[i].ranking = static_cast<int>(i + 1);
			else
				result[i].ranking = result[i - 1].ranking;
		}
	}
}

bool parse_scores_stream(std::istream& in, size_t team_count, std::vector<int>& out_scores,
	std::ostream& log, const std::string& source_label)
{
	out_scores.clear();
	out_scores.reserve(team_count);
	bool all_ok = true;
	std::string line;
	for (size_t i = 0; i < team_count; ++i)
	{
		if (!std::getline(in, line))
		{
			log << "[WARN] Truncated " << source_label
				<< " at team index " << i << "; defaulting remaining scores to 0." << std::endl;
			while (out_scores.size() < team_count)
				out_scores.push_back(0);
			return false;
		}
		int parsed_score = 0;
		if (!try_parse_score_line(line, parsed_score))
		{
			log << "[WARN] Invalid score entry in " << source_label
				<< " at line " << (i + 1) << ": \"" << line << "\"; defaulting to 0." << std::endl;
			parsed_score = 0;
			all_ok = false;
		}
		out_scores.push_back(parsed_score);
	}
	return all_ok;
}
