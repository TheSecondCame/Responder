// problem_bank_service.cpp : 纯内存题库操作与统一题库服务实现。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "problem_bank_service.h"
#include "functions.h"
#include <Windows.h>
#include <limits>
#include <stdexcept>

namespace
{
	bool read_clean_line(std::istream& in, std::string& out)
	{
		if (!std::getline(in, out))
			return false;
		if (!out.empty() && out.back() == '\r')
			out.pop_back();
		return true;
	}

	template <typename T>
	void deduplicate_group(std::vector<std::pair<T, int>>& problems)
	{
		for (size_t i = 0; i < problems.size(); ++i)
		{
			for (size_t j = i + 1; j < problems.size();)
			{
				if (bank_ops::is_duplicate_problem(problems[i].first, problems[j].first))
				{
					problems[i].second |= problems[j].second;
					problems.erase(problems.begin() + static_cast<std::ptrdiff_t>(j));
				}
				else
				{
					++j;
				}
			}
		}
		for (size_t i = 0; i < problems.size(); ++i)
			problems[i].first.id = static_cast<int>(i + 1);
	}

	template <typename T>
	void merge_group(std::vector<std::pair<T, int>>& target,
		const std::vector<std::pair<T, int>>& incoming,
		const char* type_label,
		std::ostream& log)
	{
		for (const auto& entry : incoming)
		{
			bool is_dup = false;
			for (const auto& existing : target)
			{
				if (bank_ops::is_duplicate_problem(existing.first, entry.first))
				{
					is_dup = true;
					log << " - skipped: duplicate " << type_label << " problem detected." << std::endl;
					break;
				}
			}
			if (is_dup)
				continue;

			T added = entry.first;
			added.id = static_cast<int>(target.size()) + 1;
			target.emplace_back(std::move(added), 0);
			log << " - converted: type=" << type_label << ", id=" << target.size() << std::endl;
		}
	}

	template <typename T>
	size_t restore_group(std::vector<std::pair<T, int>>& bank_list, const std::vector<std::pair<T, int>>& used_list)
	{
		size_t restored = 0;
		for (const auto& used : used_list)
		{
			const size_t idx = bank_ops::find_problem_entry_index(bank_list, used.first.id);
			if (idx != std::string::npos && bank_list[idx].second != 0)
			{
				bank_list[idx].second = 0;
				++restored;
			}
		}
		return restored;
	}

	template <typename T>
	void fill_drawn_extras(const T&, std::string(&extras)[4])
	{
		for (int i = 0; i < 4; ++i)
			extras[i].clear();
	}

	template <>
	void fill_drawn_extras<problem_choice>(const problem_choice& p, std::string(&extras)[4])
	{
		for (int i = 0; i < 4; ++i)
			extras[i].clear();
		for (size_t i = 0; i < 4 && i < p.options.size(); ++i)
			extras[i] = p.options[i];
	}

	template <>
	void fill_drawn_extras<problem_info>(const problem_info& p, std::string(&extras)[4])
	{
		for (int i = 0; i < 4; ++i)
			extras[i].clear();
		for (size_t i = 0; i < 4 && i < p.info.size(); ++i)
			extras[i] = p.info[i];
	}

	template <typename T>
	int choose_round_complexity_group(const std::vector<std::pair<T, int>>& list, size_t team_count)
	{
		int spare_count[4] = { 0, 0, 0, 0 };
		for (int level = 1; level <= 3; ++level)
			spare_count[level] = problem_list::count_unused(list, level);

		if (spare_count[1] < static_cast<int>(team_count)
			&& spare_count[2] < static_cast<int>(team_count)
			&& spare_count[3] < static_cast<int>(team_count))
		{
			return 0;
		}

		int target = 0;
		do
		{
			target = RandomGenerator::getInstance().getInt(1, 3);
		} while (spare_count[target] < static_cast<int>(team_count));
		return target;
	}

	template <typename T>
	DrawStatus draw_problem_group(
		std::vector<std::pair<T, int>>& live_group,
		std::vector<std::pair<T, int>>& unused_group,
		std::vector<std::pair<T, int>>& comp_group,
		int type,
		int requested_complexity,
		const char* type_label,
		DrawnProblem& out,
		std::ostream& log)
	{
		if (unused_group.empty())
		{
			log << "[WARN] No unused " << type_label << " problems left" << std::endl;
			return DrawStatus::NoUnused;
		}

		size_t pick_idx = 0;
		bool picked = false;
		if (requested_complexity != 0)
		{
			std::vector<size_t> matching_indices;
			for (size_t i = 0; i < unused_group.size(); ++i)
			{
				if (unused_group[i].first.complexity == requested_complexity)
					matching_indices.push_back(i);
			}
			if (!matching_indices.empty())
			{
				const int r = RandomGenerator::getInstance().getInt(0, static_cast<int>(matching_indices.size()) - 1);
				pick_idx = matching_indices[static_cast<size_t>(r)];
				picked = true;
			}
		}
		if (!picked)
		{
			const int r = RandomGenerator::getInstance().getInt(0, static_cast<int>(unused_group.size()) - 1);
			pick_idx = static_cast<size_t>(r);
		}

		const T chosen = unused_group[pick_idx].first;
		out.type = type;
		out.id = chosen.id;
		out.content = chosen.content;
		out.answer = chosen.answer;
		fill_drawn_extras(chosen, out.extras);

		comp_group.emplace_back(chosen, 1);
		unused_group.erase(unused_group.begin() + static_cast<std::ptrdiff_t>(pick_idx));

		const size_t bank_idx = bank_ops::find_problem_entry_index(live_group, chosen.id);
		if (bank_idx != std::string::npos)
			live_group[bank_idx].second = 1;

		return DrawStatus::Ok;
	}

	std::string join_bank_file(const std::string& dir, const std::string& filename)
	{
		if (dir.empty())
			return filename;
		const char last = dir.back();
		if (last == '/' || last == '\\')
			return dir + filename;
		return dir + "/" + filename;
	}

	template <typename T>
	int save_question_group(
		const ProblemRecord& draft,
		const ProblemRecord& original,
		std::vector<std::pair<T, int>> problem_list::* member,
		const char* prefix,
		const ProblemBankPaths& paths,
		const ProblemBankService& svc,
		problem_list& live,
		problem_list& unused,
		std::ostream& log)
	{
		std::lock_guard<std::mutex> lock(problem_bank_mutex);
		problem_list next = live;
		auto& items = next.*member;
		const bool adding = (original.id == 0);
		const int id = adding ? static_cast<int>(items.size()) + 1 : original.id;
		if (adding)
		{
			for (size_t i = 0; i < items.size(); ++i)
			{
				if (items[i].first.id != static_cast<int>(i + 1))
					throw std::runtime_error("当前题库编号不连续，请先检查题库。");
			}
			items.emplace_back(T{}, 0);
		}
		else if (id < 1 || static_cast<size_t>(id) > items.size()
			|| bank_ops::to_record(draft.type, items[static_cast<size_t>(id - 1)].first) != original)
		{
			throw std::runtime_error("这道题已被其他操作更改。请取消并重新打开题目。");
		}

		T& p = items[static_cast<size_t>(id - 1)].first;
		p.id = id;
		p.content = draft.stem;
		p.answer = draft.answer;
		p.complexity = draft.level;
		if constexpr (std::is_same_v<T, problem_choice>)
			p.options = draft.lines;
		if constexpr (std::is_same_v<T, problem_info>)
			p.info = draft.lines;

		problem_list next_unused = next;
		next_unused.remove_used();

		const std::string file = join_bank_file(paths.problem_dir, std::string(prefix) + std::to_string(id) + ".json");
		const std::string temp = file + ".tmp";
		const std::string index_temp = paths.problem_list_file + ".tmp";

		if (!svc.backup_unlocked(log))
			throw std::runtime_error("备份题库失败，已保留原有备份。");

		bool published = false;
		try
		{
			p.save(temp);
			if (adding)
				next.save(index_temp);
			if (!MoveFileExA(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
				throw std::runtime_error("无法写入题目文件，请检查题库目录权限。");
			published = true;
			if (adding && !MoveFileExA(index_temp.c_str(), paths.problem_list_file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
				throw std::runtime_error("无法更新题目索引，请检查目录权限后重试。");
		}
		catch (...)
		{
			DeleteFileA(temp.c_str());
			DeleteFileA(index_temp.c_str());
			if (adding && published)
				DeleteFileA(file.c_str());
			throw;
		}

		live = std::move(next);
		unused = std::move(next_unused);
		return id;
	}
}

namespace bank_ops
{
	bool parse_problems_stream(std::istream& in, problem_list& out, std::ostream& log, bool log_parsed)
	{
		out.choice_problems.clear();
		out.completion_problems.clear();
		out.info_problems.clear();

		int complexity = 0;
		int type = 0;
		while (true)
		{
			if (!(in >> complexity >> type))
			{
				if (in.eof())
					return true;
				log << "Error reading integers (complexity, type). Skipping line." << std::endl;
				in.clear();
				in.ignore((std::numeric_limits<std::streamsize>::max)(), '\n');
				continue;
			}

			// Consume trailing whitespace / CR / LF after "complexity type"
			std::string header_tail;
			std::getline(in, header_tail);

			if (complexity < 1 || complexity > 3)
			{
				log << "Invalid complexity value: " << complexity << ". Setting to 1." << std::endl;
				complexity = 1;
			}

			std::string temp;
			switch (type)
			{
			case 0:
			{
				problem_choice item;
				if (!read_clean_line(in, item.content))
				{
					log << "Incomplete choice problem block (missing content)." << std::endl;
					return false;
				}
				for (int i = 0; i < 4; ++i)
				{
					if (!read_clean_line(in, temp))
					{
						log << "Incomplete choice problem block (missing option)." << std::endl;
						return false;
					}
					item.options.push_back(temp);
				}
				if (!read_clean_line(in, item.answer))
				{
					log << "Incomplete choice problem block (missing answer)." << std::endl;
					return false;
				}
				item.id = static_cast<int>(out.choice_problems.size()) + 1;
				item.complexity = complexity;
				out.choice_problems.emplace_back(std::move(item), 0);
				if (log_parsed)
					log << " - converted: type=choice, id=" << out.choice_problems.size() << std::endl;
				break;
			}
			case 1:
			{
				problem_completion item;
				if (!read_clean_line(in, item.content) || !read_clean_line(in, item.answer))
				{
					log << "Incomplete completion problem block." << std::endl;
					return false;
				}
				item.id = static_cast<int>(out.completion_problems.size()) + 1;
				item.complexity = complexity;
				out.completion_problems.emplace_back(std::move(item), 0);
				if (log_parsed)
					log << " - converted: type=completion, id=" << out.completion_problems.size() << std::endl;
				break;
			}
			case 2:
			{
				problem_info item;
				if (!read_clean_line(in, item.content))
				{
					log << "Incomplete info problem block (missing content)." << std::endl;
					return false;
				}
				for (int i = 0; i < 4; ++i)
				{
					if (!read_clean_line(in, temp))
					{
						log << "Incomplete info problem block (missing clue)." << std::endl;
						return false;
					}
					item.info.push_back(temp);
				}
				if (!read_clean_line(in, item.answer))
				{
					log << "Incomplete info problem block (missing answer)." << std::endl;
					return false;
				}
				item.id = static_cast<int>(out.info_problems.size()) + 1;
				item.complexity = complexity;
				out.info_problems.emplace_back(std::move(item), 0);
				if (log_parsed)
					log << " - converted: type=info, id=" << out.info_problems.size() << std::endl;
				break;
			}
			default:
				log << "Unknown problem type encountered." << std::endl;
				return false;
			}
		}
	}

	void deduplicate_problem_list(problem_list& bank)
	{
		deduplicate_group(bank.choice_problems);
		deduplicate_group(bank.completion_problems);
		deduplicate_group(bank.info_problems);
	}

	void merge_problem_lists(problem_list& target, const problem_list& incoming, std::ostream& log)
	{
		merge_group(target.choice_problems, incoming.choice_problems, "choice", log);
		merge_group(target.completion_problems, incoming.completion_problems, "completion", log);
		merge_group(target.info_problems, incoming.info_problems, "info", log);
	}

	size_t restore_used_problems(problem_list& bank, const problem_list& used_problems)
	{
		size_t restored = 0;
		restored += restore_group(bank.choice_problems, used_problems.choice_problems);
		restored += restore_group(bank.completion_problems, used_problems.completion_problems);
		restored += restore_group(bank.info_problems, used_problems.info_problems);
		return restored;
	}

	std::vector<ProblemTypeStat> collect_bank_stats(const problem_list& bank)
	{
		return {
			{ "选择题", static_cast<int>(bank.choice_problems.size()),     problem_list::count_unused(bank.choice_problems) },
			{ "填空题", static_cast<int>(bank.completion_problems.size()), problem_list::count_unused(bank.completion_problems) },
			{ "信息题", static_cast<int>(bank.info_problems.size()),       problem_list::count_unused(bank.info_problems) }
		};
	}

	int total_problem_count(const problem_list& bank)
	{
		return static_cast<int>(
			bank.choice_problems.size() +
			bank.completion_problems.size() +
			bank.info_problems.size());
	}

	bool lookup_problem(const problem_list& bank, int type, int id, DrawnProblem& out)
	{
		if (id <= 0)
			return false;
		out = DrawnProblem{};
		out.type = type;
		out.id = id;

		if (type == 0)
		{
			const problem_choice* p = find_problem_by_id(bank.choice_problems, id);
			if (!p) return false;
			out.content = p->content;
			out.answer = p->answer;
			fill_drawn_extras(*p, out.extras);
			return true;
		}
		if (type == 1)
		{
			const problem_completion* p = find_problem_by_id(bank.completion_problems, id);
			if (!p) return false;
			out.content = p->content;
			out.answer = p->answer;
			return true;
		}
		if (type == 2)
		{
			const problem_info* p = find_problem_by_id(bank.info_problems, id);
			if (!p) return false;
			out.content = p->content;
			out.answer = p->answer;
			fill_drawn_extras(*p, out.extras);
			return true;
		}
		return false;
	}

	int choose_round_complexity(const problem_list& bank, int type, size_t team_count)
	{
		switch (type)
		{
		case 0: return choose_round_complexity_group(bank.choice_problems, team_count);
		case 1: return choose_round_complexity_group(bank.completion_problems, team_count);
		case 2: return choose_round_complexity_group(bank.info_problems, team_count);
		default: return 0;
		}
	}

	DrawStatus draw_problem(
		problem_list& live_bank,
		problem_list& unused_bank,
		problem_list& comp_problems,
		int type,
		int requested_complexity,
		DrawnProblem& out,
		std::ostream& log)
	{
		switch (type)
		{
		case 0:
			return draw_problem_group(live_bank.choice_problems, unused_bank.choice_problems,
				comp_problems.choice_problems, 0, requested_complexity, "choice", out, log);
		case 1:
			return draw_problem_group(live_bank.completion_problems, unused_bank.completion_problems,
				comp_problems.completion_problems, 1, requested_complexity, "completion", out, log);
		case 2:
			return draw_problem_group(live_bank.info_problems, unused_bank.info_problems,
				comp_problems.info_problems, 2, requested_complexity, "info", out, log);
		default:
			return DrawStatus::InvalidType;
		}
	}
}

void ProblemBankService::reload_unlocked(problem_list& live, problem_list& unused, std::ostream& log) const
{
	live.choice_problems.clear();
	live.completion_problems.clear();
	live.info_problems.clear();
	live.load(paths_.problem_list_file, log, paths_.problem_dir);
	unused = live;
	unused.remove_used();
}

bool ProblemBankService::backup_unlocked(std::ostream& log) const
{
	return backup_problem_bank(paths_.problem_dir, paths_.backup_dir, log);
}

ProblemBankService::OperationResult ProblemBankService::run_backup_unlocked(std::ostream& log) const
{
	OperationResult res;
	log << "=== 操作：备份当前题库 ===" << std::endl;
	if (!backup_unlocked(log))
	{
		res.ok = false;
		res.title = "执行失败";
		res.summary = "备份题库失败，已保留原有备份。";
		return res;
	}
	log << "已将当前题库备份到 " << paths_.backup_dir << std::endl;
	res.ok = true;
	res.title = "备份完成";
	res.summary = "当前题库已备份到 " + paths_.backup_dir + "。";
	return res;
}

ProblemBankService::OperationResult ProblemBankService::run_convert_unlocked(
	const std::string& input_file, problem_list& live, problem_list& unused, std::ostream& log) const
{
	OperationResult res;
	log << "=== 操作：转换题库（覆盖现有题库） ===" << std::endl;
	if (!backup_unlocked(log))
	{
		res.ok = false;
		res.title = "执行出错";
		res.summary = "发生异常：备份题库失败，已保留原有备份。";
		log << res.summary << std::endl;
		return res;
	}
	log << "已将当前题库备份到 " << paths_.backup_dir << std::endl;

	res.ok = problem_list::convert(input_file, paths_.problem_dir, log);
	if (res.ok)
	{
		reload_unlocked(live, unused, log);
		res.title = "执行成功";
		res.summary = "题库已按上传文件完整替换。";
	}
	else
	{
		res.title = "执行失败";
		res.summary = "操作未完成，原有题库保持不变。请查看下方执行日志。";
	}
	return res;
}

ProblemBankService::OperationResult ProblemBankService::run_merge_unlocked(
	const std::string& input_file, problem_list& live, problem_list& unused, std::ostream& log) const
{
	OperationResult res;
	log << "=== 操作：合并题库（保留现有题目） ===" << std::endl;
	if (!backup_unlocked(log))
	{
		res.ok = false;
		res.title = "执行出错";
		res.summary = "发生异常：备份题库失败，已保留原有备份。";
		log << res.summary << std::endl;
		return res;
	}
	log << "已将当前题库备份到 " << paths_.backup_dir << std::endl;

	res.ok = problem_list::merge(input_file, paths_.problem_dir, log);
	if (res.ok)
	{
		reload_unlocked(live, unused, log);
		res.title = "执行成功";
		res.summary = "上传文件中的新题已合并进题库。";
	}
	else
	{
		res.title = "执行失败";
		res.summary = "操作未完成，原有题库保持不变。请查看下方执行日志。";
	}
	return res;
}

ProblemBankService::OperationResult ProblemBankService::run_dedup_unlocked(
	problem_list& live, problem_list& unused, std::ostream& log) const
{
	OperationResult res;
	log << "=== 操作：去除重复题并重排 ID ===" << std::endl;
	if (!backup_unlocked(log))
	{
		res.ok = false;
		res.title = "执行出错";
		res.summary = "发生异常：备份题库失败，已保留原有备份。";
		log << res.summary << std::endl;
		return res;
	}
	log << "已将当前题库备份到 " << paths_.backup_dir << std::endl;

	res.ok = problem_list::deduplicate(paths_.problem_dir, log, &res.before_count, &res.after_count);
	if (res.ok)
	{
		reload_unlocked(live, unused, log);
		res.title = "执行成功";
		res.summary = "共删除 " + std::to_string(res.before_count - res.after_count) + " 道重复题目（操作前 "
			+ std::to_string(res.before_count) + " 道，操作后 " + std::to_string(res.after_count) + " 道）。";
	}
	else
	{
		res.title = "执行失败";
		res.summary = "操作未完成，原有题库保持不变。请查看下方执行日志。";
	}
	return res;
}

size_t ProblemBankService::return_problems_unlocked(
	const problem_list& used_problems, problem_list& live, problem_list& unused) const
{
	problem_list next_pl = live;
	const size_t restored = bank_ops::restore_used_problems(next_pl, used_problems);
	if (restored > 0)
	{
		problem_list next_unused = next_pl;
		next_unused.remove_used();
		next_pl.save(paths_.problem_list_file);
		std::swap(live, next_pl);
		std::swap(unused, next_unused);
	}
	return restored;
}

DrawStatus ProblemBankService::draw_for_competition_unlocked(
	problem_list& live,
	problem_list& unused,
	problem_list& comp_problems,
	const std::string& comp_problems_file,
	int type,
	int requested_complexity,
	DrawnProblem& out,
	std::ostream& log) const
{
	problem_list next_pl = live;
	problem_list next_unused = unused;
	problem_list next_comp_problems = comp_problems;
	DrawnProblem candidate;

	const DrawStatus status = bank_ops::draw_problem(
		next_pl, next_unused, next_comp_problems, type, requested_complexity, candidate, log);
	if (status != DrawStatus::Ok)
		return status;

	bool comp_problems_written = false;
	try
	{
		next_comp_problems.save(comp_problems_file);
		comp_problems_written = true;
		next_pl.save(paths_.problem_list_file);
	}
	catch (...)
	{
		if (comp_problems_written)
		{
			try
			{
				comp_problems.save(comp_problems_file);
			}
			catch (...)
			{
			}
		}
		throw;
	}

	std::swap(comp_problems, next_comp_problems);
	std::swap(live, next_pl);
	std::swap(unused, next_unused);
	out = std::move(candidate);
	return DrawStatus::Ok;
}

int ProblemBankService::save_question(const ProblemRecord& draft, const ProblemRecord& original,
	problem_list& live, problem_list& unused, std::ostream& log) const
{
	switch (draft.type)
	{
	case 0:
		return save_question_group(draft, original, &problem_list::choice_problems, "choice_", paths_, *this, live, unused, log);
	case 1:
		return save_question_group(draft, original, &problem_list::completion_problems, "completion_", paths_, *this, live, unused, log);
	case 2:
		return save_question_group(draft, original, &problem_list::info_problems, "info_", paths_, *this, live, unused, log);
	default:
		throw std::runtime_error("无效的题目类型。");
	}
}
