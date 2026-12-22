// problem_bank_service.cpp : 纯内存题库操作与统一题库服务实现。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "problem_bank_service.h"
#include "media_service.h"
#include "responder_competition.h"
#include "functions.h"
#include "encoding.h"
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <sstream>
#include <stdexcept>
#include <unordered_set>

namespace
{
	std::string wide_to_utf8(const std::wstring& w)
	{
		if (w.empty())
			return {};
		const int len = WideCharToMultiByte(
			CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
		if (len <= 0)
			return {};
		std::string out(static_cast<size_t>(len), '\0');
		WideCharToMultiByte(
			CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
		return out;
	}

	bool has_non_whitespace(const std::string& s)
	{
		for (unsigned char ch : s)
		{
			if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n')
				return true;
		}
		return false;
	}

	std::atomic<bool> g_problem_review_active{ false };
	std::atomic<unsigned long long> g_temp_file_seq{ 0 };

	std::string unique_temp_sibling(const std::string& target)
	{
		const unsigned long long seq = g_temp_file_seq.fetch_add(1, std::memory_order_relaxed) + 1;
		return target + "." + std::to_string(GetCurrentProcessId()) + "." + std::to_string(seq) + ".tmp";
	}

	std::string truncate_utf8_safe(const std::string& s, size_t max_bytes)
	{
		if (s.size() <= max_bytes)
			return s;
		size_t cut = max_bytes;
		while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80)
			--cut;
		return s.substr(0, cut) + "...";
	}

	std::string format_audit_json_str(const std::string& s, size_t max_bytes)
	{
		return json(truncate_utf8_safe(s, max_bytes)).dump();
	}

	std::string trim_ascii(const std::string& s)
	{
		size_t start = 0;
		while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n'))
			++start;
		size_t end = s.size();
		while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n'))
			--end;
		return s.substr(start, end - start);
	}

	bool read_clean_line(std::istream& in, std::string& out)
	{
		if (!std::getline(in, out))
			return false;
		if (!out.empty() && out.back() == '\r')
			out.pop_back();
		if (!is_valid_utf8(out))
			return false;
		return true;
	}

	bool read_nonempty_line(std::istream& in, std::string& out)
	{
		if (!read_clean_line(in, out))
			return false;
		return has_non_whitespace(out);
	}

	bool parse_header_line(const std::string& line, int& out_complexity, int& out_type)
	{
		std::istringstream hss(line);
		if (!(hss >> out_complexity >> out_type))
			return false;
		std::string trailing;
		if (hss >> trailing)
			return false;
		return true;
	}

	bool normalize_choice_answer(std::string& answer)
	{
		answer = trim_ascii(answer);
		if (answer.size() != 1)
			return false;
		const char ch = static_cast<char>(std::toupper(static_cast<unsigned char>(answer[0])));
		if (ch < 'A' || ch > 'D')
			return false;
		answer.assign(1, ch);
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
		int max_id = 0;
		for (const auto& existing : target)
		{
			if (existing.first.id > max_id)
				max_id = existing.first.id;
		}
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
			added.id = ++max_id;
			const int new_id = added.id;
			target.emplace_back(std::move(added), 0);
			log << " - converted: type=" << type_label << ", id=" << new_id << std::endl;
		}
	}

	template <typename T>
	size_t restore_group(std::vector<std::pair<T, int>>& bank_list, const std::vector<std::pair<T, int>>& used_list)
	{
		size_t restored = 0;
		for (const auto& used : used_list)
		{
			const size_t idx = bank_ops::find_problem_entry_index(bank_list, used.first.id);
			if (idx != std::string::npos && bank_list[idx].second != 0
				&& bank_ops::is_duplicate_problem(bank_list[idx].first, used.first))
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
	void fill_drawn_problem(const T& chosen, int type, DrawnProblem& out)
	{
		out = DrawnProblem{};
		out.type = type;
		out.id = chosen.id;
		out.content = chosen.content;
		out.answer = chosen.answer;
		out.uid = chosen.uid;
		out.status = effective_problem_status(chosen.status);
		out.image = chosen.image;
		out.audio = chosen.audio;
		out.audio_start = chosen.audio_start;
		out.audio_end = chosen.audio_end;
		fill_drawn_extras(chosen, out.extras);
		if constexpr (std::is_same_v<T, problem_choice>)
		{
			for (size_t i = 0; i < 4; ++i)
				out.option_images[i] = chosen.option_images[i];
		}
	}

	template <typename T>
	int choose_round_complexity_group(const std::vector<std::pair<T, int>>& list, size_t team_count, const std::string& problem_dir)
	{
		int spare_count[4] = { 0, 0, 0, 0 };
		for (int level = 1; level <= 3; ++level)
			spare_count[level] = problem_list::count_unused(list, level, problem_dir);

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
		std::ostream& log,
		const std::string& problem_dir)
	{
		if (unused_group.empty())
		{
			log << "[WARN] No unused " << type_label << " problems left" << std::endl;
			return DrawStatus::NoUnused;
		}

		std::vector<size_t> valid_indices;
		size_t skipped_missing_media = 0;
		valid_indices.reserve(unused_group.size());
		for (size_t i = 0; i < unused_group.size(); ++i)
		{
			if (unused_group[i].first.id <= 0
				|| !problem_list::is_drawable(unused_group[i])
				|| !unused_group[i].first.meta.drawable())
			{
				continue;
			}
			if (has_missing_media(unused_group[i].first, problem_dir))
			{
				++skipped_missing_media;
				continue;
			}
			valid_indices.push_back(i);
		}
		if (skipped_missing_media > 0)
		{
			log << "[WARN] Skipped " << skipped_missing_media << " unused " << type_label
				<< " problem(s) due to missing media file(s) in " << problem_dir << std::endl;
		}
		if (valid_indices.empty())
		{
			log << "[WARN] No valid unused " << type_label << " problems left (no eligible entries)" << std::endl;
			return DrawStatus::NoUnused;
		}

		size_t pick_idx = 0;
		bool picked = false;
		if (requested_complexity != 0)
		{
			std::vector<size_t> matching_indices;
			for (size_t idx : valid_indices)
			{
				if (unused_group[idx].first.complexity == requested_complexity)
					matching_indices.push_back(idx);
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
			const int r = RandomGenerator::getInstance().getInt(0, static_cast<int>(valid_indices.size()) - 1);
			pick_idx = valid_indices[static_cast<size_t>(r)];
		}

		const T chosen = unused_group[pick_idx].first;
		fill_drawn_problem(chosen, type, out);

		comp_group.emplace_back(chosen, 1);
		unused_group.erase(unused_group.begin() + static_cast<std::ptrdiff_t>(pick_idx));

		const size_t bank_idx = bank_ops::find_problem_entry_index(live_group, chosen.id);
		if (bank_idx != std::string::npos)
			live_group[bank_idx].second = 1;

		return DrawStatus::Ok;
	}

	std::filesystem::path utf8_to_wide_path(const std::string& utf8)
	{
		if (utf8.empty())
			return std::filesystem::path();
		int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
		if (len <= 0)
			return std::filesystem::path(utf8);
		std::wstring wide(static_cast<size_t>(len), L'\0');
		MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), wide.data(), len);
		return std::filesystem::path(std::move(wide));
	}

	std::string to_upper_ascii(std::string s)
	{
		for (char& ch : s)
			ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
		return s;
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

	std::filesystem::path strip_trailing_path_seps(const std::filesystem::path& p)
	{
		std::wstring s = p.wstring();
		while (s.size() > 1 && (s.back() == L'/' || s.back() == L'\\'))
		{
			if (s.size() == 3 && s[1] == L':')
				break;
			s.pop_back();
		}
		return std::filesystem::path(std::move(s));
	}

	std::filesystem::path resolve_backup_history_dir(const ProblemBankPaths& paths)
	{
		namespace fs = std::filesystem;
		if (!paths.backup_history_dir.empty() && paths.backup_history_dir != "data/problems_backups/")
			return strip_trailing_path_seps(utf8_to_wide_path(paths.backup_history_dir));
		const fs::path backup_p = strip_trailing_path_seps(utf8_to_wide_path(paths.backup_dir));
		const fs::path parent = backup_p.parent_path();
		return parent.empty() ? fs::path(L"problems_backups") : (parent / L"problems_backups");
	}

	bool is_valid_bank_on_disk(const std::filesystem::path& dir, problem_list* out_bank = nullptr)
	{
		namespace fs = std::filesystem;
		std::error_code ec;
		const fs::path clean_dir = strip_trailing_path_seps(dir);
		const fs::path idx = clean_dir / L"problem_list.json";
		if (!fs::exists(idx, ec) || ec || !fs::is_regular_file(idx, ec) || ec)
			return false;
		problem_list tmp;
		std::ostringstream sink;
		if (!tmp.load(wide_to_utf8(idx.wstring()), sink, wide_to_utf8(clean_dir.wstring())))
			return false;
		if (out_bank)
			*out_bank = std::move(tmp);
		return true;
	}

	void archive_backup_snapshot(const std::filesystem::path& src_backup_dir, const std::filesystem::path& history_dir, std::ostream& log)
	{
		namespace fs = std::filesystem;
		constexpr size_t kMaxBackupGenerations = 10;
		static std::atomic<unsigned long long> next_seq{ 0 };

		const fs::path clean_src = strip_trailing_path_seps(src_backup_dir);
		if (!is_valid_bank_on_disk(clean_src))
			return;

		std::error_code ec;
		fs::create_directories(history_dir, ec);
		if (ec)
			return;

		SYSTEMTIME st{};
		GetLocalTime(&st);
		const unsigned long long seq = next_seq.fetch_add(1, std::memory_order_relaxed) + 1;
		std::ostringstream name_ss;
		name_ss << std::setfill('0')
			<< std::setw(4) << st.wYear
			<< std::setw(2) << st.wMonth
			<< std::setw(2) << st.wDay << "_"
			<< std::setw(2) << st.wHour
			<< std::setw(2) << st.wMinute
			<< std::setw(2) << st.wSecond << "_"
			<< std::setw(3) << st.wMilliseconds << "_"
			<< std::setw(4) << (seq % 10000);
		const fs::path snap_dir = history_dir / name_ss.str();

		std::ostringstream sink;
		if (!backup_problem_bank(wide_to_utf8(clean_src.wstring()), wide_to_utf8(snap_dir.wstring()), sink))
		{
			log << "[WARN] Failed to archive historical backup snapshot in " << wide_to_utf8(snap_dir.wstring()) << std::endl;
			return;
		}

		std::vector<fs::path> entries;
		for (fs::directory_iterator it(history_dir, ec), end; !ec && it != end; it.increment(ec))
		{
			std::error_code d_ec;
			if (it->is_directory(d_ec) && !d_ec)
			{
				const std::wstring fname = it->path().filename().wstring();
				if (fname.rfind(L"_tmp") == std::wstring::npos && fname.rfind(L"_old") == std::wstring::npos)
					entries.push_back(it->path());
			}
		}
		if (entries.size() > kMaxBackupGenerations)
		{
			std::sort(entries.begin(), entries.end());
			const size_t remove_count = entries.size() - kMaxBackupGenerations;
			for (size_t i = 0; i < remove_count; ++i)
			{
				std::error_code rm_ec;
				fs::remove_all(entries[i], rm_ec);
			}
		}
	}

	bool has_blocking_competitions_unlocked(const std::string& competitions_dir, std::string& out_reason)
	{
		namespace fs = std::filesystem;
		std::error_code ec;
		const fs::path base = utf8_to_wide_path(competitions_dir);
		if (base.empty())
			return false;
		const bool base_exists = fs::exists(base, ec);
		if (ec)
		{
			out_reason = "无法检查比赛目录状态，为防止题库编号错位，已阻止修改题库。";
			return true;
		}
		if (!base_exists)
			return false;
		const bool base_is_dir = fs::is_directory(base, ec);
		if (ec || !base_is_dir)
		{
			out_reason = "比赛目录异常，为防止题库编号错位，已阻止修改题库。";
			return true;
		}

		std::vector<std::string> candidate_guids;
		std::unordered_set<std::string> seen_upper;

		const fs::path list_path = base / "list.json";
		const bool list_exists = fs::exists(list_path, ec);
		if (ec)
		{
			out_reason = "无法读取比赛列表状态，为防止题库编号错位，已阻止修改题库。";
			return true;
		}
		const bool has_list_file = list_exists && fs::is_regular_file(list_path, ec);
		if (ec)
		{
			out_reason = "无法读取比赛列表状态，为防止题库编号错位，已阻止修改题库。";
			return true;
		}
		if (has_list_file)
		{
			for (const auto& g : load_competition_list(join_bank_file(competitions_dir, "list.json")))
			{
				if (is_valid_competition_guid(g) && seen_upper.insert(to_upper_ascii(g)).second)
					candidate_guids.push_back(g);
			}
		}

		for (fs::directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec))
		{
			std::error_code dir_ec;
			if (!it->is_directory(dir_ec))
			{
				if (dir_ec)
				{
					out_reason = "检查比赛子目录失败，为防止题库编号错位，已阻止修改题库。";
					return true;
				}
				continue;
			}
			const std::string name = wide_to_utf8(it->path().filename().wstring());
			if (is_valid_competition_guid(name) && seen_upper.insert(to_upper_ascii(name)).second)
				candidate_guids.push_back(name);
		}
		if (ec)
		{
			out_reason = "遍历比赛目录失败，为防止题库编号错位，已阻止修改题库。";
			return true;
		}

		for (const auto& guid : candidate_guids)
		{
			auto comp_mutex = get_competition_mutex(guid);
			std::lock_guard<std::mutex> comp_lock(*comp_mutex);

			const fs::path comp_dir = base / utf8_to_wide_path(guid);
			const fs::path comp_json_path = comp_dir / "competition.json";
			const fs::path probs_json_path = comp_dir / "problems.json";

			bool active_status = false;
			std::string comp_name = guid;
			std::error_code file_ec;
			const bool comp_exists = fs::exists(comp_json_path, file_ec);
			if (file_ec)
			{
				out_reason = "无法检查比赛数据（「" + comp_name + "」），已阻止修改题库。";
				return true;
			}
			const bool has_comp_json = comp_exists && fs::is_regular_file(comp_json_path, file_ec);
			if (file_ec)
			{
				out_reason = "无法检查比赛数据（「" + comp_name + "」），已阻止修改题库。";
				return true;
			}
			if (has_comp_json)
			{
				std::ifstream fin(comp_json_path, std::ios::binary);
				if (fin.fail())
				{
					out_reason = "无法读取比赛配置（「" + comp_name + "」），已阻止修改题库。";
					return true;
				}
				json j = json::parse(fin, nullptr, false);
				if (!j.is_object())
				{
					out_reason = "比赛配置格式损坏（「" + comp_name + "」），已阻止修改题库。";
					return true;
				}
				if (j.contains("name") && j["name"].is_string() && !j["name"].get<std::string>().empty())
					comp_name = j["name"].get<std::string>();
				if (j.contains("competition_status") && j["competition_status"].is_number_integer())
				{
					const int st = j["competition_status"].get<int>();
					if (st == static_cast<int>(competition::ONGOING) || st == static_cast<int>(competition::PAUSED))
						active_status = true;
				}
			}

			bool has_drawn_problems = false;
			file_ec.clear();
			const bool probs_exists = fs::exists(probs_json_path, file_ec);
			if (file_ec)
			{
				out_reason = "无法检查比赛已抽题记录（「" + comp_name + "」），已阻止修改题库。";
				return true;
			}
			const bool has_probs_json = probs_exists && fs::is_regular_file(probs_json_path, file_ec);
			if (file_ec)
			{
				out_reason = "无法检查比赛已抽题记录（「" + comp_name + "」），已阻止修改题库。";
				return true;
			}
			if (has_probs_json)
			{
				std::ifstream fin(probs_json_path, std::ios::binary);
				if (fin.fail())
				{
					out_reason = "无法读取比赛已抽题记录（「" + comp_name + "」），已阻止修改题库。";
					return true;
				}
				json j = json::parse(fin, nullptr, false);
				if (!j.is_object())
				{
					out_reason = "比赛已抽题记录损坏（「" + comp_name + "」），已阻止修改题库。";
					return true;
				}
				auto has_entries = [&](const char* k) {
					return j.contains(k) && j[k].is_array() && !j[k].empty();
				};
				if (has_entries("choice_problems") || has_entries("completion_problems") || has_entries("info_problems"))
					has_drawn_problems = true;
			}

			if (active_status || has_drawn_problems)
			{
				out_reason = "当前存在未结束或已抽题的比赛（「" + comp_name + "」），为防止题库编号错位或归还错乱，禁止执行此操作。请先结束并删除相关比赛后再试。";
				return true;
			}
		}

		return false;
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
		if (ProblemBankService::is_review_active())
			throw std::runtime_error("AI 审查正在运行，请等待完成后再编辑题目。");
		if (!live.integrity_ok)
			throw std::runtime_error("当前题库存在完整性异常（维护模式），请先执行「转换题库」或「从备份恢复」修复后再试。");
		ProblemRecord eff = draft;
		// Reconcile flat fields and ProblemMetadata so callers using either representation stay in sync.
		if (eff.status != original.status)
			eff.meta.status = effective_problem_status(eff.status);
		else if (eff.meta.status != original.meta.status)
			eff.status = effective_problem_status(eff.meta.status);
		else
		{
			const std::string unified = (eff.status == "draft" || eff.meta.status == "draft") ? "draft" : "ready";
			eff.status = unified;
			eff.meta.status = unified;
		}
		if (eff.image != original.image)
			eff.meta.media.image = eff.image;
		else if (eff.meta.media.image != original.meta.media.image)
			eff.image = eff.meta.media.image;
		else if (eff.image.empty() && !eff.meta.media.image.empty())
			eff.image = eff.meta.media.image;
		else
			eff.meta.media.image = eff.image;
		if (eff.audio != original.audio)
			eff.meta.media.audio = eff.audio;
		else if (eff.meta.media.audio != original.meta.media.audio)
			eff.audio = eff.meta.media.audio;
		else if (eff.audio.empty() && !eff.meta.media.audio.empty())
			eff.audio = eff.meta.media.audio;
		else
			eff.meta.media.audio = eff.audio;
		if (eff.type == 0)
		{
			if (eff.option_images != original.option_images)
				eff.meta.media.images = eff.option_images;
			else if (eff.meta.media.images != original.meta.media.images)
				eff.option_images = eff.meta.media.images;
			else if (!has_any_option_image(eff.option_images) && has_any_option_image(eff.meta.media.images))
				eff.option_images = eff.meta.media.images;
			else
				eff.meta.media.images = eff.option_images;
		}
		else
		{
			eff.option_images = {};
			eff.meta.media.images = {};
		}
		eff.image = media::normalize_media_filename(eff.image);
		eff.meta.media.image = eff.image;
		for (auto& oi : eff.option_images)
			oi = media::normalize_media_filename(oi);
		eff.meta.media.images = eff.option_images;
		if (eff.meta.pending_media == "image" && (!eff.image.empty() || has_any_option_image(eff.option_images)))
			eff.meta.pending_media.clear();
		else if (eff.meta.pending_media == "audio" && !eff.audio.empty())
			eff.meta.pending_media.clear();

		if (eff.level < 0 || eff.level > 3)
			throw std::runtime_error("无效的题目难度等级（允许范围 0~3）。");
		if (!is_problem_status_valid(eff.status))
			throw std::runtime_error("无效的题目状态（仅允许 ready 或 draft）。");
		if (!eff.meta.pending_media.empty()
			&& (eff.meta.status != "draft" || (eff.meta.pending_media != "image" && eff.meta.pending_media != "audio")))
		{
			throw std::runtime_error("待配媒体未补齐的题目必须保持草稿状态且仅允许 image/audio。");
		}
		if (!eff.image.empty() && (!media::is_valid_media_filename(eff.image) || !media::is_image_extension(eff.image)))
			throw std::runtime_error("无效的题干图片文件名。");
		if (!eff.audio.empty() && (!media::is_valid_media_filename(eff.audio) || !media::is_audio_extension(eff.audio)))
			throw std::runtime_error("无效的题干音频文件名。");
		if (!std::isfinite(eff.audio_start) || eff.audio_start < 0.0 || eff.audio_start > 86400.0
			|| !std::isfinite(eff.audio_end) || eff.audio_end < 0.0 || eff.audio_end > 86400.0
			|| (eff.audio_end > 0.0 && eff.audio_end <= eff.audio_start))
		{
			throw std::runtime_error("无效的音频播放起止时间。");
		}
		if (eff.type == 0)
		{
			for (size_t i = 0; i < 4; ++i)
			{
				if (!eff.option_images[i].empty()
					&& (!media::is_valid_media_filename(eff.option_images[i]) || !media::is_image_extension(eff.option_images[i])))
				{
					throw std::runtime_error("无效的选择题选项图片文件名。");
				}
			}
		}

		const bool adding = (original.id == 0);
		if (!eff.image.empty() && (adding || eff.image != original.image) && !media::media_file_exists(paths.problem_dir, eff.image))
			throw std::runtime_error("题干图片文件不存在，可能已被清理，请重新上传。");
		if (!eff.audio.empty() && (adding || eff.audio != original.audio) && !media::media_file_exists(paths.problem_dir, eff.audio))
			throw std::runtime_error("题干音频文件不存在，可能已被清理，请重新上传。");
		if (eff.type == 0)
		{
			for (size_t i = 0; i < 4; ++i)
			{
				const bool changed = adding || eff.option_images[i] != original.option_images[i];
				if (!eff.option_images[i].empty() && changed && !media::media_file_exists(paths.problem_dir, eff.option_images[i]))
					throw std::runtime_error("选项图片文件不存在，可能已被清理，请重新上传。");
			}
		}

		problem_list next = live;
		auto& items = next.*member;
		int id = original.id;
		size_t target_idx = items.size();
		if (adding)
		{
			if (!eff.uid.empty())
			{
				auto uid_exists = [&](const auto& vec) {
					for (const auto& entry : vec)
					{
						if (entry.first.uid == eff.uid)
							return true;
					}
					return false;
				};
				if (uid_exists(next.choice_problems) || uid_exists(next.completion_problems) || uid_exists(next.info_problems))
					throw std::runtime_error("题目 UID 已存在，请勿重复创建。");
			}
			for (size_t i = 0; i < items.size(); ++i)
			{
				if (items[i].first.id != static_cast<int>(i + 1))
					throw std::runtime_error("当前题库编号不连续，请先检查题库。");
			}
			id = static_cast<int>(items.size()) + 1;
			target_idx = items.size();
			items.emplace_back(T{}, 0);
		}
		else
		{
			for (size_t i = 0; i < items.size(); ++i)
			{
				if (items[i].first.id == id)
				{
					target_idx = i;
					break;
				}
			}
			if (target_idx == items.size()
				|| bank_ops::to_record(eff.type, items[target_idx].first) != original)
			{
				throw std::runtime_error("这道题已被其他操作更改。请取消并重新打开题目。");
			}
			if (items[target_idx].second != 0)
			{
				throw std::runtime_error("这道题当前处于「已用」状态，直接编辑会导致比赛归还核验失败。请先删除对应比赛并归还题目，或释放未关联占用后再编辑。");
			}
		}

		T& p = items[target_idx].first;
		p.id = id;
		p.content = eff.stem;
		p.answer = eff.answer;
		p.complexity = eff.level;
		p.tags = eff.tags;
		p.uid = eff.uid;
		p.status = effective_problem_status(eff.status);
		p.author = eff.author;
		p.updated_by = eff.updated_by;
		p.notes = eff.notes;
		p.image = eff.image;
		p.audio = eff.audio;
		p.audio_start = eff.audio_start;
		p.audio_end = eff.audio_end;
		p.meta = eff.meta;
		p.meta.status = p.status;
		p.meta.media.image = p.image;
		p.meta.media.audio = p.audio;
		if constexpr (std::is_same_v<T, problem_choice>)
		{
			p.options = eff.lines;
			p.option_images = eff.option_images;
			p.meta.media.images = p.option_images;
		}
		else
		{
			p.meta.media.images = {};
		}
		if constexpr (std::is_same_v<T, problem_info>)
			p.info = eff.lines;

		problem_list next_unused = next;
		next_unused.remove_used();

		const std::string file = join_bank_file(paths.problem_dir, std::string(prefix) + std::to_string(id) + ".json");
		const std::string temp = unique_temp_sibling(file);
		const std::string index_temp = unique_temp_sibling(paths.problem_list_file);
		const std::filesystem::path dir_w = utf8_to_wide_path(paths.problem_dir);
		const std::filesystem::path file_w = utf8_to_wide_path(file);
		const std::filesystem::path temp_w = utf8_to_wide_path(temp);
		const std::filesystem::path index_w = utf8_to_wide_path(paths.problem_list_file);
		const std::filesystem::path index_temp_w = utf8_to_wide_path(index_temp);

		std::error_code fs_ec;
		const bool has_existing_index = std::filesystem::exists(index_w, fs_ec);
		if (fs_ec)
			throw std::runtime_error("无法检查题库索引状态，请检查目录权限。");
		const bool bank_is_empty = live.choice_problems.empty()
			&& live.completion_problems.empty()
			&& live.info_problems.empty();
		std::filesystem::create_directories(dir_w, fs_ec);
		if (fs_ec)
			throw std::runtime_error("无法创建题库目录，请检查目录权限。");
		if (!(adding && bank_is_empty && !has_existing_index) && !svc.backup_unlocked(log))
			throw std::runtime_error("备份题库失败，已保留原有备份。");

		bool published = false;
		try
		{
			p.save(temp);
			if (adding)
				next.save(index_temp);
			if (!MoveFileExW(temp_w.c_str(), file_w.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
				throw std::runtime_error("无法写入题目文件，请检查题库目录权限。");
			published = true;
			if (adding && !MoveFileExW(index_temp_w.c_str(), index_w.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
				throw std::runtime_error("无法更新题目索引，请检查目录权限后重试。");
		}
		catch (...)
		{
			DeleteFileW(temp_w.c_str());
			DeleteFileW(index_temp_w.c_str());
			if (adding && published)
				DeleteFileW(file_w.c_str());
			throw;
		}

		live = std::move(next);
		unused = std::move(next_unused);
		return id;
	}
}

namespace bank_ops
{
	std::string sha256_hex(const std::string& input)
	{
		static constexpr std::array<uint32_t, 64> k = {
			0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
			0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
			0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
			0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
			0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
			0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
			0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
			0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
		};
		auto rotr = [](uint32_t x, uint32_t n) -> uint32_t {
			return (x >> n) | (x << (32u - n));
		};

		std::array<uint32_t, 8> h = {
			0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
			0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
		};

		const uint64_t bit_len = static_cast<uint64_t>(input.size()) * 8ULL;
		std::vector<unsigned char> msg(input.begin(), input.end());
		msg.push_back(0x80u);
		while ((msg.size() % 64u) != 56u)
			msg.push_back(0x00u);
		for (int i = 7; i >= 0; --i)
			msg.push_back(static_cast<unsigned char>((bit_len >> (i * 8)) & 0xFFu));

		for (size_t offset = 0; offset < msg.size(); offset += 64u)
		{
			std::array<uint32_t, 64> w{};
			for (size_t i = 0; i < 16u; ++i)
			{
				const size_t idx = offset + i * 4u;
				w[i] = (static_cast<uint32_t>(msg[idx]) << 24u)
					| (static_cast<uint32_t>(msg[idx + 1u]) << 16u)
					| (static_cast<uint32_t>(msg[idx + 2u]) << 8u)
					| static_cast<uint32_t>(msg[idx + 3u]);
			}
			for (size_t i = 16u; i < 64u; ++i)
			{
				const uint32_t s0 = rotr(w[i - 15u], 7u) ^ rotr(w[i - 15u], 18u) ^ (w[i - 15u] >> 3u);
				const uint32_t s1 = rotr(w[i - 2u], 17u) ^ rotr(w[i - 2u], 19u) ^ (w[i - 2u] >> 10u);
				w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
			}

			uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
			uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
			for (size_t i = 0; i < 64u; ++i)
			{
				const uint32_t S1 = rotr(e, 6u) ^ rotr(e, 11u) ^ rotr(e, 25u);
				const uint32_t ch = (e & f) ^ ((~e) & g);
				const uint32_t temp1 = hh + S1 + ch + k[i] + w[i];
				const uint32_t S0 = rotr(a, 2u) ^ rotr(a, 13u) ^ rotr(a, 22u);
				const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
				const uint32_t temp2 = S0 + maj;

				hh = g;
				g = f;
				f = e;
				e = d + temp1;
				d = c;
				c = b;
				b = a;
				a = temp1 + temp2;
			}
			h[0] += a; h[1] += b; h[2] += c; h[3] += d;
			h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
		}

		static constexpr char kHex[] = "0123456789abcdef";
		std::string out;
		out.reserve(64);
		for (uint32_t word : h)
		{
			for (int shift = 28; shift >= 0; shift -= 4)
				out.push_back(kHex[(word >> shift) & 0xFu]);
		}
		return out;
	}

	static std::string format_clip_time_canonical(double v)
	{
		if (v <= 0.0 || !std::isfinite(v))
			return "";
		std::ostringstream ss;
		ss << std::setprecision(10) << v;
		return ss.str();
	}

	std::string compute_problem_content_hash(
		int type,
		const std::string& content,
		const std::string& answer,
		const std::vector<std::string>& extras)
	{
		return compute_problem_content_hash(type, content, answer, extras, "", "", {}, 0.0, 0.0);
	}

	std::string compute_problem_content_hash(
		int type,
		const std::string& content,
		const std::string& answer,
		const std::vector<std::string>& extras,
		const std::string& image,
		const std::string& audio,
		const std::array<std::string, 4>& option_images,
		double audio_start,
		double audio_end)
	{
		std::string payload = std::to_string(type);
		payload.push_back('\x1E');
		payload += content;
		payload.push_back('\x1E');
		payload += answer;
		for (const auto& ex : extras)
		{
			payload.push_back('\x1F');
			payload += ex;
		}
		const bool has_media_or_clip = !image.empty() || !audio.empty()
			|| has_any_option_image(option_images)
			|| audio_start > 0.0 || audio_end > 0.0;
		if (has_media_or_clip)
		{
			payload.push_back('\x1D');
			payload += image;
			payload.push_back('\x1F');
			payload += audio;
			payload.push_back('\x1F');
			payload += format_clip_time_canonical(audio_start);
			payload.push_back('\x1F');
			payload += format_clip_time_canonical(audio_end);
			for (const auto& img : option_images)
			{
				payload.push_back('\x1F');
				payload += img;
			}
		}
		return sha256_hex(payload);
	}

	std::string compute_problem_content_hash(const ProblemRecord& rec)
	{
		return compute_problem_content_hash(
			rec.type, rec.stem, rec.answer, rec.lines,
			rec.image, rec.audio, rec.option_images,
			rec.audio_start, rec.audio_end);
	}

	std::string compute_problem_revision_hash(const ProblemRecord& rec)
	{
		std::string payload;
		auto append = [&](const std::string& field) {
			payload += std::to_string(field.size());
			payload.push_back(':');
			payload += field;
			payload.push_back('\x1E');
		};
		append(std::to_string(rec.type));
		append(std::to_string(rec.id));
		append(std::to_string(rec.level));
		append(rec.uid);
		append(effective_problem_status(rec.status));
		append(rec.meta.source);
		append(rec.meta.pending_media);
		append(rec.stem);
		append(rec.answer);
		append(std::to_string(rec.lines.size()));
		for (const auto& line : rec.lines)
			append(line);
		append(std::to_string(rec.tags.size()));
		for (const auto& tag : rec.tags)
			append(tag);
		append(rec.author);
		append(rec.updated_by);
		append(rec.notes);
		append(rec.image);
		append(rec.audio);
		append(format_clip_time_canonical(rec.audio_start));
		append(format_clip_time_canonical(rec.audio_end));
		for (const auto& img : rec.option_images)
			append(img);
		return sha256_hex(payload);
	}

	bool parse_problems_stream(std::istream& in, problem_list& out, std::ostream& log, bool log_parsed)
	{
		out.choice_problems.clear();
		out.completion_problems.clear();
		out.info_problems.clear();
		out.integrity_ok = true;

		// 兼容带 UTF-8 BOM (EF BB BF) 的题库文本文件
		const std::streampos start_pos = in.tellg();
		if (in.peek() == 0xEF)
		{
			unsigned char bom[3] = { 0, 0, 0 };
			if (in.read(reinterpret_cast<char*>(bom), 3) &&
				bom[0] == 0xEF && bom[1] == 0xBB && bom[2] == 0xBF)
			{
				// 已跳过 UTF-8 BOM
			}
			else if (start_pos != std::streampos(-1))
			{
				in.clear();
				in.seekg(start_pos);
			}
		}

		int complexity = 0;
		int type = 0;
		std::string header_line;
		while (true)
		{
			if (!std::getline(in, header_line))
				return true;
			if (!header_line.empty() && header_line.back() == '\r')
				header_line.pop_back();
			if (!is_valid_utf8(header_line))
			{
				log << "Non-UTF-8 byte sequence encountered in header line." << std::endl;
				return false;
			}
			if (!has_non_whitespace(header_line))
				continue;

			if (!parse_header_line(header_line, complexity, type))
			{
				log << "Invalid problem header line (expected '<complexity> <type>'): " << header_line << std::endl;
				return false;
			}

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
				if (!read_nonempty_line(in, item.content))
				{
					log << "Incomplete or empty choice problem block (missing or blank content)." << std::endl;
					return false;
				}
				for (int i = 0; i < 4; ++i)
				{
					if (!read_nonempty_line(in, temp))
					{
						log << "Incomplete or empty choice problem block (missing or blank option)." << std::endl;
						return false;
					}
					item.options.push_back(temp);
				}
				if (!read_nonempty_line(in, item.answer))
				{
					log << "Incomplete or empty choice problem block (missing or blank answer)." << std::endl;
					return false;
				}
				if (!normalize_choice_answer(item.answer))
				{
					log << "Invalid choice problem answer (expected A-D): " << item.answer << std::endl;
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
				if (!read_nonempty_line(in, item.content) || !read_nonempty_line(in, item.answer))
				{
					log << "Incomplete or empty completion problem block." << std::endl;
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
				if (!read_nonempty_line(in, item.content))
				{
					log << "Incomplete or empty info problem block (missing or blank content)." << std::endl;
					return false;
				}
				for (int i = 0; i < 4; ++i)
				{
					if (!read_nonempty_line(in, temp))
					{
						log << "Incomplete or empty info problem block (missing or blank clue)." << std::endl;
						return false;
					}
					item.info.push_back(temp);
				}
				if (!read_nonempty_line(in, item.answer))
				{
					log << "Incomplete or empty info problem block (missing or blank answer)." << std::endl;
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

	std::vector<ProblemTypeStat> collect_bank_stats(const problem_list& bank, const std::string& problem_dir)
	{
		const std::string eff_dir = problem_dir.empty() ? bank.problem_dir : problem_dir;
		return {
			{ "选择题", static_cast<int>(bank.choice_problems.size()),     problem_list::count_unused(bank.choice_problems, eff_dir),     problem_list::count_draft(bank.choice_problems),     problem_list::count_missing_media(bank.choice_problems, eff_dir),     problem_list::count_unused_missing_media(bank.choice_problems, eff_dir) },
			{ "填空题", static_cast<int>(bank.completion_problems.size()), problem_list::count_unused(bank.completion_problems, eff_dir), problem_list::count_draft(bank.completion_problems), problem_list::count_missing_media(bank.completion_problems, eff_dir), problem_list::count_unused_missing_media(bank.completion_problems, eff_dir) },
			{ "信息题", static_cast<int>(bank.info_problems.size()),       problem_list::count_unused(bank.info_problems, eff_dir),       problem_list::count_draft(bank.info_problems),       problem_list::count_missing_media(bank.info_problems, eff_dir),       problem_list::count_unused_missing_media(bank.info_problems, eff_dir) }
		};
	}

	int total_problem_count(const problem_list& bank)
	{
		return static_cast<int>(
			bank.choice_problems.size() +
			bank.completion_problems.size() +
			bank.info_problems.size());
	}

	bool has_media_questions(const problem_list& bank)
	{
		for (const auto& [p, u] : bank.choice_problems)
		{
			(void)u;
			if (!p.image.empty() || !p.audio.empty())
				return true;
			for (const auto& oi : p.option_images)
			{
				if (!oi.empty())
					return true;
			}
		}
		for (const auto& [p, u] : bank.completion_problems)
		{
			(void)u;
			if (!p.image.empty() || !p.audio.empty())
				return true;
		}
		for (const auto& [p, u] : bank.info_problems)
		{
			(void)u;
			if (!p.image.empty() || !p.audio.empty())
				return true;
		}
		return false;
	}

	bool lookup_problem(const problem_list& bank, int type, int id, DrawnProblem& out)
	{
		if (id <= 0)
			return false;

		if (type == 0)
		{
			const problem_choice* p = find_problem_by_id(bank.choice_problems, id);
			if (!p) return false;
			fill_drawn_problem(*p, type, out);
			return true;
		}
		if (type == 1)
		{
			const problem_completion* p = find_problem_by_id(bank.completion_problems, id);
			if (!p) return false;
			fill_drawn_problem(*p, type, out);
			return true;
		}
		if (type == 2)
		{
			const problem_info* p = find_problem_by_id(bank.info_problems, id);
			if (!p) return false;
			fill_drawn_problem(*p, type, out);
			return true;
		}
		return false;
	}

	int choose_round_complexity(const problem_list& bank, int type, size_t team_count, const std::string& problem_dir)
	{
		const std::string eff_dir = problem_dir.empty() ? bank.problem_dir : problem_dir;
		switch (type)
		{
		case 0: return choose_round_complexity_group(bank.choice_problems, team_count, eff_dir);
		case 1: return choose_round_complexity_group(bank.completion_problems, team_count, eff_dir);
		case 2: return choose_round_complexity_group(bank.info_problems, team_count, eff_dir);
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
		std::ostream& log,
		const std::string& problem_dir)
	{
		const std::string eff_dir = !problem_dir.empty()
			? problem_dir
			: (!live_bank.problem_dir.empty() ? live_bank.problem_dir : unused_bank.problem_dir);
		switch (type)
		{
		case 0:
			return draw_problem_group(live_bank.choice_problems, unused_bank.choice_problems,
				comp_problems.choice_problems, 0, requested_complexity, "choice", out, log, eff_dir);
		case 1:
			return draw_problem_group(live_bank.completion_problems, unused_bank.completion_problems,
				comp_problems.completion_problems, 1, requested_complexity, "completion", out, log, eff_dir);
		case 2:
			return draw_problem_group(live_bank.info_problems, unused_bank.info_problems,
				comp_problems.info_problems, 2, requested_complexity, "info", out, log, eff_dir);
		default:
			return DrawStatus::InvalidType;
		}
	}
}

std::string ProblemBankService::make_unique_upload_path(const std::string& tag) const
{
	static std::atomic<unsigned long long> next_upload_seq{ 0 };
	std::string safe_tag;
	for (unsigned char ch : tag)
	{
		if (std::isalnum(ch) || ch == '-' || ch == '_')
			safe_tag.push_back(static_cast<char>(ch));
	}
	if (safe_tag.empty())
		safe_tag = "upload";
	const unsigned long long seq = next_upload_seq.fetch_add(1, std::memory_order_relaxed) + 1;
	const std::string filename = safe_tag + "_" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(seq) + ".txt";
	return join_bank_file(paths_.upload_dir, filename);
}

bool ProblemBankService::reload_unlocked(problem_list& live, problem_list& unused, std::ostream& log) const
{
	live.choice_problems.clear();
	live.completion_problems.clear();
	live.info_problems.clear();
	const bool loaded = live.load(paths_.problem_list_file, log, paths_.problem_dir);
	unused = live;
	unused.remove_used();
	if (!loaded)
		log << "[WARN] Reloaded problem bank with warnings/errors from " << paths_.problem_list_file << std::endl;
	return loaded;
}

bool ProblemBankService::backup_unlocked(std::ostream& log) const
{
	if (!backup_problem_bank(paths_.problem_dir, paths_.backup_dir, log))
		return false;
	archive_backup_snapshot(utf8_to_wide_path(paths_.backup_dir), resolve_backup_history_dir(paths_), log);
	return true;
}

ProblemBankService::OperationResult ProblemBankService::run_backup_unlocked(std::ostream& log) const
{
	OperationResult res;
	log << "=== 操作：备份当前题库 ===" << std::endl;
	namespace fs = std::filesystem;
	std::error_code ec;
	const fs::path src_idx = utf8_to_wide_path(paths_.problem_list_file);
	const fs::path backup_p = strip_trailing_path_seps(utf8_to_wide_path(paths_.backup_dir));
	const bool src_idx_exists = fs::exists(src_idx, ec) && !ec;
	if (src_idx_exists && !is_valid_bank_on_disk(utf8_to_wide_path(paths_.problem_dir)) && is_valid_bank_on_disk(backup_p))
	{
		res.ok = false;
		res.title = "执行失败";
		res.summary = "当前题库损坏，为保护现有有效备份，已拒绝使用损坏题库覆盖备份目录。请先尝试从备份恢复。";
		log << res.summary << std::endl;
		return res;
	}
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

bool ProblemBankService::is_review_active()
{
	return g_problem_review_active.load(std::memory_order_acquire);
}

void ProblemBankService::set_review_active(bool active)
{
	g_problem_review_active.store(active, std::memory_order_release);
}

ProblemBankService::OperationResult ProblemBankService::run_convert_unlocked(
	const std::string& input_file, problem_list& live, problem_list& unused, std::ostream& log) const
{
	OperationResult res;
	log << "=== 操作：转换题库（覆盖现有题库） ===" << std::endl;
	if (is_review_active())
	{
		res.ok = false;
		res.title = "禁止执行";
		res.summary = "AI 审查正在进行中，请等待审查完成或取消后再执行题库变更操作。";
		log << res.summary << std::endl;
		return res;
	}
	std::string blocking_reason;
	if (has_blocking_competitions_unlocked(paths_.competitions_dir, blocking_reason))
	{
		res.ok = false;
		res.title = "禁止执行";
		res.summary = blocking_reason;
		log << res.summary << std::endl;
		return res;
	}

	size_t existing_media_questions = 0;
	auto count_media_q = [&](const auto& list) {
		for (const auto& [p, u] : list)
		{
			(void)u;
			if (!p.image.empty() || !p.audio.empty())
				++existing_media_questions;
		}
	};
	for (const auto& [p, u] : live.choice_problems)
	{
		(void)u;
		if (!p.image.empty() || !p.audio.empty() || has_any_option_image(p.option_images))
			++existing_media_questions;
	}
	count_media_q(live.completion_problems);
	count_media_q(live.info_problems);
	if (existing_media_questions > 0)
	{
		log << "[WARN] 当前题库包含 " << existing_media_questions
			<< " 道多媒体题目；旧版 .txt 格式不支持图片/音频，本次转换前将强制备份现有题库并保留 media/ 目录。" << std::endl;
	}

	auto pre_swap_backup = [&]() -> bool {
		namespace fs = std::filesystem;
		std::error_code ec;
		const fs::path src_dir = strip_trailing_path_seps(utf8_to_wide_path(paths_.problem_dir));
		const fs::path src_idx = utf8_to_wide_path(paths_.problem_list_file);
		const fs::path backup_p = strip_trailing_path_seps(utf8_to_wide_path(paths_.backup_dir));
		const bool has_src_idx = fs::exists(src_idx, ec) && !ec;
		if (!has_src_idx)
			return true;
		if (!is_valid_bank_on_disk(src_dir))
		{
			if (is_valid_bank_on_disk(backup_p))
			{
				log << "[WARN] Current problem bank failed validation; keeping existing valid backup intact." << std::endl;
				return true;
			}
			return true;
		}
		if (!backup_unlocked(log))
		{
			log << "备份题库失败，已保留原有备份。" << std::endl;
			return false;
		}
		log << "已将当前题库备份到 " << paths_.backup_dir << std::endl;
		return true;
	};

	res.ok = problem_list::convert(input_file, paths_.problem_dir, log, pre_swap_backup);
	if (res.ok)
	{
		if (reload_unlocked(live, unused, log))
		{
			namespace fs = std::filesystem;
			std::error_code bec;
			const fs::path backup_p = strip_trailing_path_seps(utf8_to_wide_path(paths_.backup_dir));
			if (!fs::exists(backup_p / "problem_list.json", bec) || !is_valid_bank_on_disk(backup_p))
			{
				if (backup_unlocked(log))
					log << "已初始化题库备份到 " << paths_.backup_dir << std::endl;
			}
			res.title = "执行成功";
			res.summary = "题库已按上传文件完整替换。";
		}
		else
		{
			res.ok = false;
			res.title = "执行失败";
			res.summary = "题库写入后重新加载校验失败，请检查数据目录或从备份恢复。";
		}
	}
	else
	{
		res.title = "执行失败";
		res.summary = "操作未完成，原有题库与备份均保持不变。请查看下方执行日志。";
	}
	return res;
}

ProblemBankService::OperationResult ProblemBankService::run_merge_unlocked(
	const std::string& input_file, problem_list& live, problem_list& unused, std::ostream& log) const
{
	OperationResult res;
	log << "=== 操作：合并题库（保留现有题目） ===" << std::endl;
	if (is_review_active())
	{
		res.ok = false;
		res.title = "禁止执行";
		res.summary = "AI 审查正在进行中，请等待审查完成或取消后再执行题库合并操作。";
		log << res.summary << std::endl;
		return res;
	}

	auto pre_swap_backup = [&]() -> bool {
		namespace fs = std::filesystem;
		std::error_code ec;
		const fs::path src_dir = strip_trailing_path_seps(utf8_to_wide_path(paths_.problem_dir));
		const fs::path src_idx = utf8_to_wide_path(paths_.problem_list_file);
		const fs::path backup_p = strip_trailing_path_seps(utf8_to_wide_path(paths_.backup_dir));
		const bool has_src_idx = fs::exists(src_idx, ec) && !ec;
		if (!has_src_idx)
			return true;
		if (!is_valid_bank_on_disk(src_dir))
		{
			if (is_valid_bank_on_disk(backup_p))
			{
				log << "[WARN] Current problem bank failed validation; keeping existing valid backup intact." << std::endl;
				return true;
			}
			return true;
		}
		if (!backup_unlocked(log))
		{
			log << "备份题库失败，已保留原有备份。" << std::endl;
			return false;
		}
		log << "已将当前题库备份到 " << paths_.backup_dir << std::endl;
		return true;
	};

	res.ok = problem_list::merge(input_file, paths_.problem_dir, log, pre_swap_backup);
	if (res.ok)
	{
		if (reload_unlocked(live, unused, log))
		{
			res.title = "执行成功";
			res.summary = "上传文件中的新题已合并进题库。";
		}
		else
		{
			res.ok = false;
			res.title = "执行失败";
			res.summary = "题库写入后重新加载校验失败，请检查数据目录或从备份恢复。";
		}
	}
	else
	{
		res.title = "执行失败";
		res.summary = "操作未完成，原有题库与备份均保持不变。请查看下方执行日志。";
	}
	return res;
}

ProblemBankService::OperationResult ProblemBankService::run_dedup_unlocked(
	problem_list& live, problem_list& unused, std::ostream& log) const
{
	OperationResult res;
	log << "=== 操作：去除重复题并重排 ID ===" << std::endl;
	if (is_review_active())
	{
		res.ok = false;
		res.title = "禁止执行";
		res.summary = "AI 审查正在进行中，请等待审查完成或取消后再执行题库去重操作。";
		log << res.summary << std::endl;
		return res;
	}
	std::string blocking_reason;
	if (has_blocking_competitions_unlocked(paths_.competitions_dir, blocking_reason))
	{
		res.ok = false;
		res.title = "禁止执行";
		res.summary = blocking_reason;
		log << res.summary << std::endl;
		return res;
	}

	auto pre_swap_backup = [&]() -> bool {
		if (!backup_unlocked(log))
		{
			log << "备份题库失败，已保留原有备份。" << std::endl;
			return false;
		}
		log << "已将当前题库备份到 " << paths_.backup_dir << std::endl;
		return true;
	};

	res.ok = problem_list::deduplicate(paths_.problem_dir, log, &res.before_count, &res.after_count, pre_swap_backup);
	if (res.ok)
	{
		if (reload_unlocked(live, unused, log))
		{
			res.title = "执行成功";
			res.summary = "共删除 " + std::to_string(res.before_count - res.after_count) + " 道重复题目（操作前 "
				+ std::to_string(res.before_count) + " 道，操作后 " + std::to_string(res.after_count) + " 道）。";
		}
		else
		{
			res.ok = false;
			res.title = "执行失败";
			res.summary = "去重后重新加载校验失败，请检查数据目录或从备份恢复。";
		}
	}
	else
	{
		res.title = "执行失败";
		res.summary = "操作未完成，原有题库与备份均保持不变。请查看下方执行日志。";
	}
	return res;
}

ProblemBankService::OperationResult ProblemBankService::run_restore_unlocked(
	problem_list& live, problem_list& unused, std::ostream& log) const
{
	OperationResult res;
	log << "=== 操作：从备份恢复题库 ===" << std::endl;
	if (is_review_active())
	{
		res.ok = false;
		res.title = "禁止执行";
		res.summary = "AI 审查正在进行中，请等待审查完成或取消后再执行备份恢复操作。";
		log << res.summary << std::endl;
		return res;
	}
	std::string blocking_reason;
	if (has_blocking_competitions_unlocked(paths_.competitions_dir, blocking_reason))
	{
		res.ok = false;
		res.title = "禁止执行";
		res.summary = blocking_reason;
		log << res.summary << std::endl;
		return res;
	}

	namespace fs = std::filesystem;
	std::vector<fs::path> candidates;
	candidates.push_back(strip_trailing_path_seps(utf8_to_wide_path(paths_.backup_dir)));

	const fs::path history_dir = resolve_backup_history_dir(paths_);
	std::error_code ec;
	if (fs::exists(history_dir, ec) && !ec && fs::is_directory(history_dir, ec) && !ec)
	{
		std::vector<fs::path> snaps;
		for (fs::directory_iterator it(history_dir, ec), end; !ec && it != end; it.increment(ec))
		{
			std::error_code d_ec;
			if (it->is_directory(d_ec) && !d_ec)
				snaps.push_back(it->path());
		}
		std::sort(snaps.rbegin(), snaps.rend());
		for (const auto& s : snaps)
			candidates.push_back(s);
	}

	responder_problem_output_handler loaded_backup;
	fs::path chosen_backup;
	for (const auto& cand : candidates)
	{
		problem_list probe;
		if (is_valid_bank_on_disk(cand, &probe))
		{
			loaded_backup.choice_problems = std::move(probe.choice_problems);
			loaded_backup.completion_problems = std::move(probe.completion_problems);
			loaded_backup.info_problems = std::move(probe.info_problems);
			loaded_backup.integrity_ok = true;
			chosen_backup = cand;
			break;
		}
	}

	if (chosen_backup.empty())
	{
		res.ok = false;
		res.title = "恢复失败";
		res.summary = "未找到有效的题库备份（data/problems_backup/ 及历史快照均为空或已损坏）。";
		log << res.summary << std::endl;
		return res;
	}

	log << "已校验有效备份：" << wide_to_utf8(chosen_backup.wstring()) << std::endl;
	auto pre_swap_backup = [&]() -> bool {
		std::error_code bec;
		const fs::path src_dir = strip_trailing_path_seps(utf8_to_wide_path(paths_.problem_dir));
		const fs::path src_idx = utf8_to_wide_path(paths_.problem_list_file);
		if (!fs::exists(src_idx, bec) || bec)
			return true;
		if (!is_valid_bank_on_disk(src_dir))
		{
			log << "[WARN] Current problem bank failed validation; skipping pre-restore backup to keep existing backup intact." << std::endl;
			return true;
		}
		if (!backup_unlocked(log))
		{
			log << "恢复前备份当前题库失败，已保留原有题库与备份。" << std::endl;
			return false;
		}
		log << "恢复前已将当前有效题库备份到 " << paths_.backup_dir << std::endl;
		return true;
	};
	auto stage_backup_media = [&](const std::string& staged_dir) -> bool {
		std::error_code m_ec;
		const fs::path backup_media = chosen_backup / L"media";
		const bool bm_exists = fs::exists(backup_media, m_ec);
		if (m_ec)
		{
			log << "恢复失败：无法访问备份媒体目录：" << m_ec.message() << std::endl;
			return false;
		}
		if (!bm_exists)
			return true;
		if (!fs::is_directory(backup_media, m_ec) || m_ec)
		{
			log << "恢复失败：备份媒体路径不是有效目录。" << std::endl;
			return false;
		}

		const fs::path staged_media = utf8_to_wide_path(staged_dir) / L"media";
		fs::create_directories(staged_media, m_ec);
		if (m_ec)
		{
			log << "恢复失败：无法创建临时媒体目录：" << m_ec.message() << std::endl;
			return false;
		}

		for (fs::directory_iterator it(backup_media, m_ec), end; !m_ec && it != end; it.increment(m_ec))
		{
			std::error_code f_ec;
			if (!it->is_regular_file(f_ec))
			{
				if (f_ec)
				{
					log << "恢复失败：无法检查备份媒体文件 " << wide_to_utf8(it->path().filename().wstring()) << ": " << f_ec.message() << std::endl;
					return false;
				}
				continue;
			}
			const fs::path src_file = it->path();
			const auto expected_size = fs::file_size(src_file, f_ec);
			if (f_ec)
			{
				log << "恢复失败：无法读取备份媒体文件大小 " << wide_to_utf8(src_file.filename().wstring()) << ": " << f_ec.message() << std::endl;
				return false;
			}
			const fs::path dst_file = staged_media / src_file.filename();
			std::string link_err;
			if (!media::hardlink_or_copy_file(src_file, dst_file, link_err, nullptr))
			{
				log << "恢复失败：复制或硬链接备份媒体文件失败 " << wide_to_utf8(src_file.filename().wstring()) << ": " << link_err << std::endl;
				return false;
			}
			const bool dst_ok = fs::is_regular_file(dst_file, f_ec) && !f_ec;
			const auto actual_size = dst_ok ? fs::file_size(dst_file, f_ec) : 0;
			if (!dst_ok || f_ec || actual_size != expected_size)
			{
				log << "恢复失败：校验已暂存备份媒体文件失败 " << wide_to_utf8(src_file.filename().wstring()) << std::endl;
				return false;
			}
		}
		if (m_ec)
		{
			log << "恢复失败：遍历备份媒体目录失败：" << m_ec.message() << std::endl;
			return false;
		}
		return true;
	};
	if (!publish_problem_bank(loaded_backup, paths_.problem_dir, log, pre_swap_backup, true, true, stage_backup_media))
	{
		res.ok = false;
		res.title = "恢复失败";
		res.summary = "将备份写入当前题库或恢复备份媒体失败，原有题库与媒体未改变。请查看执行日志。";
		return res;
	}

	if (reload_unlocked(live, unused, log))
	{
		res.ok = true;
		res.title = "恢复成功";
		res.summary = "已成功从备份恢复题库（共 " + std::to_string(bank_ops::total_problem_count(live)) + " 题）。";
	}
	else
	{
		res.ok = false;
		res.title = "恢复失败";
		res.summary = "恢复后重新加载校验失败，请检查数据目录权限。";
	}
	return res;
}

bool ProblemBankService::is_problem_owned_by_any_competition_unlocked(int type, int id, std::string* out_comp_name) const
{
	if (id <= 0 || type < 0 || type > 2)
		return false;

	namespace fs = std::filesystem;
	std::error_code ec;
	const fs::path base = utf8_to_wide_path(paths_.competitions_dir);
	if (base.empty() || !fs::exists(base, ec) || ec || !fs::is_directory(base, ec) || ec)
		return false;

	std::vector<std::string> candidate_guids;
	std::unordered_set<std::string> seen_upper;
	const fs::path list_path = base / L"list.json";
	if (fs::exists(list_path, ec) && !ec && fs::is_regular_file(list_path, ec) && !ec)
	{
		for (const auto& g : load_competition_list(join_bank_file(paths_.competitions_dir, "list.json")))
		{
			if (is_valid_competition_guid(g) && seen_upper.insert(to_upper_ascii(g)).second)
				candidate_guids.push_back(g);
		}
	}
	for (fs::directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec))
	{
		std::error_code d_ec;
		if (!it->is_directory(d_ec) || d_ec)
			continue;
		const std::string name = wide_to_utf8(it->path().filename().wstring());
		if (is_valid_competition_guid(name) && seen_upper.insert(to_upper_ascii(name)).second)
			candidate_guids.push_back(name);
	}

	auto check_json_array_for_id = [&](const json& j, const char* key) -> bool {
		if (!j.contains(key) || !j[key].is_array())
			return false;
		for (const auto& entry : j[key])
		{
			if (entry.is_array() && !entry.empty() && entry[0].is_number_integer() && entry[0].get<int>() == id)
				return true;
		}
		return false;
	};

	const char* key = (type == 0) ? "choice_problems" : ((type == 1) ? "completion_problems" : "info_problems");
	for (const auto& guid : candidate_guids)
	{
		auto comp_mutex = get_competition_mutex(guid);
		std::lock_guard<std::mutex> comp_lock(*comp_mutex);

		const fs::path comp_dir = base / utf8_to_wide_path(guid);
		const fs::path probs_path = comp_dir / L"problems.json";
		if (!fs::exists(probs_path, ec) || ec || !fs::is_regular_file(probs_path, ec) || ec)
			continue;
		std::ifstream pfin(probs_path, std::ios::binary);
		if (!pfin)
		{
			if (out_comp_name) *out_comp_name = guid;
			return true; // fail closed when unreadable
		}
		json pj = json::parse(pfin, nullptr, false);
		if (!pj.is_object())
		{
			if (out_comp_name) *out_comp_name = guid;
			return true; // fail closed when corrupted
		}
		if (check_json_array_for_id(pj, key))
		{
			if (out_comp_name)
			{
				*out_comp_name = guid;
				const fs::path comp_json = comp_dir / L"competition.json";
				std::ifstream cfin(comp_json, std::ios::binary);
				if (cfin)
				{
					json cj = json::parse(cfin, nullptr, false);
					if (cj.is_object() && cj.contains("name") && cj["name"].is_string() && !cj["name"].get<std::string>().empty())
						*out_comp_name = cj["name"].get<std::string>();
				}
			}
			return true;
		}
	}
	return false;
}

bool ProblemBankService::release_single_used_unlocked(
	int type, int id, problem_list& live, problem_list& unused, std::ostream& log) const
{
	if (!live.integrity_ok || id <= 0)
		return false;
	std::string owner_name;
	if (is_problem_owned_by_any_competition_unlocked(type, id, &owner_name))
	{
		log << "无法释放占用标记：题目仍被比赛「" << owner_name << "」占用。" << std::endl;
		return false;
	}

	problem_list next_pl = live;
	bool changed = false;
	auto clear_in = [&](auto& vec) {
		const size_t idx = bank_ops::find_problem_entry_index(vec, id);
		if (idx != std::string::npos && vec[idx].second != 0)
		{
			vec[idx].second = 0;
			changed = true;
		}
	};
	if (type == 0) clear_in(next_pl.choice_problems);
	else if (type == 1) clear_in(next_pl.completion_problems);
	else if (type == 2) clear_in(next_pl.info_problems);
	else return false;

	if (!changed)
		return false;

	problem_list next_unused = next_pl;
	next_unused.remove_used();
	next_pl.save(paths_.problem_list_file);
	std::swap(live, next_pl);
	std::swap(unused, next_unused);
	log << "已释放未关联比赛的题目占用标记：type=" << type << ", id=" << id << std::endl;
	return true;
}

ProblemBankService::OperationResult ProblemBankService::run_release_orphaned_used_unlocked(
	problem_list& live, problem_list& unused, std::ostream& log) const
{
	OperationResult res;
	log << "=== 操作：清理无主已用标记 ===" << std::endl;
	if (!live.integrity_ok)
	{
		res.ok = false;
		res.title = "禁止执行";
		res.summary = "当前题库存在完整性异常（维护模式），请先从备份恢复或重新转换题库。";
		log << res.summary << std::endl;
		return res;
	}

	problem_list next_pl = live;
	int released = 0;
	auto scan_group = [&](int type, auto& vec) {
		for (auto& entry : vec)
		{
			if (entry.second != 0 && !is_problem_owned_by_any_competition_unlocked(type, entry.first.id))
			{
				entry.second = 0;
				++released;
			}
		}
	};
	scan_group(0, next_pl.choice_problems);
	scan_group(1, next_pl.completion_problems);
	scan_group(2, next_pl.info_problems);

	if (released > 0)
	{
		problem_list next_unused = next_pl;
		next_unused.remove_used();
		next_pl.save(paths_.problem_list_file);
		std::swap(live, next_pl);
		std::swap(unused, next_unused);
	}
	res.ok = true;
	res.title = "执行完成";
	res.summary = (released > 0)
		? ("已释放 " + std::to_string(released) + " 道无主已用题目的占用标记。")
		: "未发现未关联比赛的已用题目。";
	log << res.summary << std::endl;
	return res;
}

ProblemBankService::OperationResult ProblemBankService::delete_problems_unlocked(
	const std::vector<ProblemDeleteTarget>& targets,
	const std::string& actor,
	problem_list& live,
	problem_list& unused,
	std::ostream& log,
	bool require_expected_hash) const
{
	OperationResult res;
	const std::string safe_actor = actor.empty() ? "unknown" : actor;
	auto emit_audit = [&](const std::string& line) {
		log << line << std::endl;
		if (&log != &std::cout)
			std::cout << line << std::endl;
	};

	if (is_review_active())
	{
		res.ok = false;
		res.title = "禁止执行";
		res.summary = "AI 审查正在进行中，请等待审查完成或取消后再删除题目。";
		log << res.summary << std::endl;
		return res;
	}
	if (!live.integrity_ok)
	{
		res.ok = false;
		res.title = "禁止执行";
		res.summary = "当前题库存在完整性异常（维护模式），请先从备份恢复或重新转换题库。";
		log << res.summary << std::endl;
		return res;
	}
	if (targets.empty())
	{
		res.ok = false;
		res.title = "执行失败";
		res.summary = "未选择任何待删除的题目。";
		log << res.summary << std::endl;
		return res;
	}

	std::string blocking_reason;
	if (has_blocking_competitions_unlocked(paths_.competitions_dir, blocking_reason))
	{
		res.ok = false;
		res.title = "禁止执行";
		res.summary = blocking_reason;
		log << res.summary << std::endl;
		return res;
	}

	std::map<std::pair<int, int>, std::string> target_map;
	for (const auto& t : targets)
	{
		if (t.type < 0 || t.type > 2 || t.id <= 0)
		{
			res.ok = false;
			res.title = "执行失败";
			res.summary = "包含无效的题型或题号，操作已取消。";
			log << res.summary << std::endl;
			return res;
		}
		if (require_expected_hash && trim_ascii(t.expected_hash).empty())
		{
			res.ok = false;
			res.title = "执行取消";
			res.summary = "缺少题目内容摘要校验值，已拒绝直接删除，请先执行审查后再删除。";
			log << res.summary << std::endl;
			return res;
		}
		const auto key = std::make_pair(t.type, t.id);
		auto it = target_map.find(key);
		if (it == target_map.end())
		{
			target_map.emplace(key, t.expected_hash);
		}
		else if (!t.expected_hash.empty() && !it->second.empty() && it->second != t.expected_hash)
		{
			res.ok = false;
			res.title = "执行失败";
			res.summary = "同一题目的校验摘要冲突，操作已取消。";
			log << res.summary << std::endl;
			return res;
		}
		else if (it->second.empty() && !t.expected_hash.empty())
		{
			it->second = t.expected_hash;
		}
	}

	struct DeletedAuditEntry
	{
		int type = 0;
		int old_id = 0;
		std::string stem;
		std::string answer;
	};
	std::vector<DeletedAuditEntry> audit_entries;
	responder_problem_output_handler next_pl;
	next_pl.choice_problems = live.choice_problems;
	next_pl.completion_problems = live.completion_problems;
	next_pl.info_problems = live.info_problems;
	next_pl.integrity_ok = true;

	std::map<std::pair<int, int>, int> surviving_id_map;
	bool any_id_changed = false;
	bool verification_failed = false;
	std::string verification_error;

	auto process_group = [&](int type, auto& vec) {
		using VecType = std::decay_t<decltype(vec)>;
		VecType kept;
		kept.reserve(vec.size());
		for (auto& entry : vec)
		{
			const auto key = std::make_pair(type, entry.first.id);
			auto it = target_map.find(key);
			if (it != target_map.end())
			{
				const ProblemRecord rec = bank_ops::to_record(type, entry.first);
				const std::string actual_hash = bank_ops::compute_problem_content_hash(rec);
				if ((require_expected_hash && it->second.empty()) || (!it->second.empty() && it->second != actual_hash))
				{
					verification_failed = true;
					verification_error = "题目 (" + std::to_string(type) + ", #" + std::to_string(entry.first.id)
						+ ") 在审查后已被修改或摘要无效，为防止误删已中止操作。请重新审查后再试。";
					return;
				}
				audit_entries.push_back({ type, entry.first.id, entry.first.content, entry.first.answer });
				target_map.erase(it);
			}
			else
			{
				kept.push_back(std::move(entry));
			}
		}
		for (size_t i = 0; i < kept.size(); ++i)
		{
			const int old_id = kept[i].first.id;
			const int new_id = static_cast<int>(i + 1);
			if (old_id != new_id)
				any_id_changed = true;
			surviving_id_map[std::make_pair(type, old_id)] = new_id;
			kept[i].first.id = new_id;
		}
		vec = std::move(kept);
	};

	process_group(0, next_pl.choice_problems);
	if (!verification_failed) process_group(1, next_pl.completion_problems);
	if (!verification_failed) process_group(2, next_pl.info_problems);

	if (verification_failed)
	{
		res.ok = false;
		res.title = "执行取消";
		res.summary = verification_error;
		log << res.summary << std::endl;
		return res;
	}
	if (!target_map.empty())
	{
		res.ok = false;
		res.title = "执行取消";
		res.summary = "部分目标题目已不存在（可能已被其他操作删除或重排），请刷新或重新审查后再试。";
		log << res.summary << std::endl;
		return res;
	}

	res.before_count = bank_ops::total_problem_count(live);
	res.after_count = bank_ops::total_problem_count(next_pl);

	auto pre_swap_backup = [&]() -> bool {
		if (!backup_unlocked(log))
		{
			log << "备份题库失败，已保留原有备份。" << std::endl;
			return false;
		}
		log << "已将当前题库备份到 " << paths_.backup_dir << std::endl;
		return true;
	};

	if (!publish_problem_bank(next_pl, paths_.problem_dir, log, pre_swap_backup, true))
	{
		res.ok = false;
		res.title = "执行失败";
		res.summary = "写入删除后的题库失败，原有题库与备份均保持不变。";
		log << res.summary << std::endl;
		return res;
	}

	// Emit [AUDIT] immediately after committed disk publish so reload/cache errors never drop audit trail.
	static const char* const kTypeLabels[] = { "选择题", "填空题", "信息题" };
	for (const auto& entry : audit_entries)
	{
		emit_audit("[AUDIT] Problem deleted by " + safe_actor + ": type=" + std::to_string(entry.type)
			+ "(" + kTypeLabels[entry.type] + "), old_id=" + std::to_string(entry.old_id)
			+ ", new_id=-1, stem=" + format_audit_json_str(entry.stem, 160)
			+ ", answer=" + format_audit_json_str(entry.answer, 160));
	}
	if (any_id_changed)
	{
		std::string remap_batch;
		size_t batch_count = 0;
		for (const auto& [old_key, new_id] : surviving_id_map)
		{
			if (old_key.second == new_id)
				continue;
			if (!remap_batch.empty())
				remap_batch += ", ";
			remap_batch += std::to_string(old_key.first) + ":" + std::to_string(old_key.second) + "->" + std::to_string(new_id);
			++batch_count;
			if (batch_count >= 24)
			{
				emit_audit("[AUDIT] Problem IDs reindexed by " + safe_actor + ": " + remap_batch);
				remap_batch.clear();
				batch_count = 0;
			}
		}
		if (!remap_batch.empty())
			emit_audit("[AUDIT] Problem IDs reindexed by " + safe_actor + ": " + remap_batch);
	}
	emit_audit("[AUDIT] Problem bank delete completed by " + safe_actor
		+ ": deleted=" + std::to_string(audit_entries.size())
		+ ", before=" + std::to_string(res.before_count)
		+ ", after=" + std::to_string(res.after_count)
		+ ", backup=" + paths_.backup_dir);

	// Remap surviving analysis cache files atomically so ID renumbering keeps per-item cache valid
	{
		namespace fs = std::filesystem;
		std::error_code ec;
		const fs::path base_dir = strip_trailing_path_seps(utf8_to_wide_path(paths_.problem_dir));
		const fs::path analysis_dir = base_dir / L"analysis";
		if (fs::exists(analysis_dir, ec) && !ec && fs::is_directory(analysis_dir, ec) && !ec)
		{
			const unsigned long long remap_seq = g_temp_file_seq.fetch_add(1, std::memory_order_relaxed) + 1;
			const std::wstring suffix = std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(remap_seq);
			const fs::path tmp_analysis = base_dir / (L"analysis_remap_" + suffix);
			const fs::path old_analysis = base_dir / (L"analysis_old_" + suffix);
			fs::remove_all(tmp_analysis, ec);
			fs::remove_all(old_analysis, ec);
			fs::create_directories(tmp_analysis, ec);
			if (ec)
			{
				log << "[WARN] Failed to create temporary analysis remap directory: " << ec.message() << std::endl;
			}
			else
			{
				for (const auto& [old_key, new_id] : surviving_id_map)
				{
					const fs::path old_file = analysis_dir / (std::to_string(old_key.first) + "_" + std::to_string(old_key.second) + ".json");
					if (!fs::exists(old_file, ec) || ec)
						continue;
					std::ifstream fin(old_file, std::ios::binary);
					if (!fin)
					{
						log << "[WARN] Failed to open analysis cache during remap: " << wide_to_utf8(old_file.wstring()) << std::endl;
						continue;
					}
					json cached = json::parse(fin, nullptr, false);
					fin.close();
					if (!cached.is_object())
					{
						log << "[WARN] Skipping corrupt analysis cache during remap: " << wide_to_utf8(old_file.wstring()) << std::endl;
						continue;
					}
					cached["id"] = new_id;
					const fs::path new_file = tmp_analysis / (std::to_string(old_key.first) + "_" + std::to_string(new_id) + ".json");
					std::ofstream fout(new_file, std::ios::binary | std::ios::trunc);
					if (fout)
					{
						fout << cached.dump();
						fout.flush();
						if (!fout)
							log << "[WARN] Failed to write remapped analysis cache: " << wide_to_utf8(new_file.wstring()) << std::endl;
					}
				}
				if (!any_id_changed)
				{
					const fs::path clusters_cache = analysis_dir / L"clusters_cache.json";
					if (fs::exists(clusters_cache, ec) && !ec && fs::is_regular_file(clusters_cache, ec) && !ec)
						fs::copy_file(clusters_cache, tmp_analysis / L"clusters_cache.json", fs::copy_options::overwrite_existing, ec);
				}

				bool moved_old_analysis = false;
				if (!MoveFileExW(analysis_dir.c_str(), old_analysis.c_str(), 0))
				{
					log << "[WARN] Failed to stage old analysis cache directory (err=" << GetLastError() << ")" << std::endl;
					fs::remove_all(tmp_analysis, ec);
				}
				else
				{
					moved_old_analysis = true;
					if (!MoveFileExW(tmp_analysis.c_str(), analysis_dir.c_str(), 0))
					{
						const DWORD err = GetLastError();
						if (moved_old_analysis && !MoveFileExW(old_analysis.c_str(), analysis_dir.c_str(), 0))
							log << "[WARN] Failed to rollback old analysis cache directory (err=" << GetLastError() << ")" << std::endl;
						log << "[WARN] Failed to promote remapped analysis cache directory (err=" << err << ")" << std::endl;
						fs::remove_all(tmp_analysis, ec);
					}
					else
					{
						fs::remove_all(old_analysis, ec);
					}
				}
			}
		}
	}

	if (!reload_unlocked(live, unused, log))
	{
		res.ok = false;
		res.title = "执行失败";
		res.summary = "删除已写入磁盘，但重新加载题库校验失败，请检查数据目录或从备份恢复。";
		log << res.summary << std::endl;
		return res;
	}

	res.ok = true;
	res.title = "删除完成";
	res.summary = "已删除 " + std::to_string(audit_entries.size()) + " 道题目并重新编号（操作前 "
		+ std::to_string(res.before_count) + " 道，操作后 " + std::to_string(res.after_count)
		+ " 道，删除前已自动备份）。";
	return res;
}

size_t ProblemBankService::update_tags_unlocked(
	const std::vector<ProblemTagsUpdate>& updates,
	problem_list& live,
	problem_list* unused,
	std::ostream& log) const
{
	if (updates.empty())
		return 0;
	if (!live.integrity_ok)
	{
		log << "[WARN] Skipping tag writeback because live problem bank integrity_ok is false." << std::endl;
		return 0;
	}

	std::map<std::pair<int, int>, const ProblemTagsUpdate*> update_map;
	for (const auto& u : updates)
	{
		if (u.type < 0 || u.type > 2 || u.id <= 0)
			continue;
		update_map[std::make_pair(u.type, u.id)] = &u;
	}
	if (update_map.empty())
		return 0;

	std::map<std::pair<int, int>, std::vector<std::string>> applied_tags;
	size_t updated_count = 0;

	auto apply_group = [&](int type, const char* prefix, auto& vec) {
		for (auto& entry : vec)
		{
			auto it = update_map.find(std::make_pair(type, entry.first.id));
			if (it == update_map.end())
				continue;
			const ProblemTagsUpdate* upd = it->second;
			if (!upd->expected_hash.empty())
			{
				const ProblemRecord rec = bank_ops::to_record(type, entry.first);
				if (bank_ops::compute_problem_content_hash(rec) != upd->expected_hash)
				{
					log << "[WARN] Skipping tag writeback for modified problem (" << type << ", #" << entry.first.id << ")." << std::endl;
					continue;
				}
			}
			if (entry.first.tags == upd->tags)
				continue;

			auto copy = entry.first;
			copy.tags = upd->tags;
			const std::string target = join_bank_file(paths_.problem_dir, std::string(prefix) + std::to_string(entry.first.id) + ".json");
			const std::string temp = unique_temp_sibling(target);
			const std::filesystem::path target_w = utf8_to_wide_path(target);
			const std::filesystem::path temp_w = utf8_to_wide_path(temp);
			try
			{
				copy.save(temp);
				if (!MoveFileExW(temp_w.c_str(), target_w.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
					throw std::runtime_error("MoveFileExW failed with err=" + std::to_string(GetLastError()));
				entry.first.tags = upd->tags;
				applied_tags[std::make_pair(type, entry.first.id)] = upd->tags;
				++updated_count;
			}
			catch (const std::exception& ex)
			{
				DeleteFileW(temp_w.c_str());
				log << "[WARN] Failed to write tags for (" << type << ", #" << entry.first.id << "): " << ex.what() << std::endl;
			}
		}
	};

	apply_group(0, "choice_", live.choice_problems);
	apply_group(1, "completion_", live.completion_problems);
	apply_group(2, "info_", live.info_problems);

	if (unused && !applied_tags.empty())
	{
		auto sync_unused = [&](int type, auto& vec) {
			for (auto& entry : vec)
			{
				auto it = applied_tags.find(std::make_pair(type, entry.first.id));
				if (it != applied_tags.end())
					entry.first.tags = it->second;
			}
		};
		sync_unused(0, unused->choice_problems);
		sync_unused(1, unused->completion_problems);
		sync_unused(2, unused->info_problems);
	}
	return updated_count;
}

size_t ProblemBankService::return_problems_unlocked(
	const problem_list& used_problems, problem_list& live, problem_list& unused) const
{
	if (!live.integrity_ok)
		throw std::runtime_error("problem bank is corrupted; cannot safely update problem_list.json");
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
	std::ostream& log,
	const std::function<bool(int, int)>& persist_metadata) const
{
	if (!live.integrity_ok)
		return DrawStatus::BankCorrupted;

	problem_list next_pl = live;
	problem_list next_unused = unused;
	problem_list next_comp_problems = comp_problems;
	DrawnProblem candidate;

	const DrawStatus status = bank_ops::draw_problem(
		next_pl, next_unused, next_comp_problems, type, requested_complexity, candidate, log, paths_.problem_dir);
	if (status != DrawStatus::Ok)
		return status;

	bool comp_problems_written = false;
	bool live_pl_written = false;
	try
	{
		next_comp_problems.save(comp_problems_file);
		comp_problems_written = true;
		next_pl.save(paths_.problem_list_file);
		live_pl_written = true;
		if (persist_metadata && !persist_metadata(candidate.type, candidate.id))
			throw std::runtime_error("failed to persist competition metadata");
	}
	catch (...)
	{
		if (live_pl_written)
		{
			try
			{
				live.save(paths_.problem_list_file);
			}
			catch (...)
			{
			}
		}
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

namespace
{
	std::filesystem::path gc_utf8_to_path(const std::string& utf8)
	{
		if (utf8.empty())
			return std::filesystem::path();
		const int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
		if (len <= 0)
			return std::filesystem::path(utf8);
		std::wstring wide(static_cast<size_t>(len), L'\0');
		MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), wide.data(), len);
		return std::filesystem::path(std::move(wide));
	}

	void collect_media_refs_from_json(const json& node, std::unordered_set<std::string>& out_refs)
	{
		if (node.is_string())
		{
			const std::string& s = node.get_ref<const std::string&>();
			if (media::is_valid_media_filename(s))
				out_refs.insert(media::normalize_media_filename(s));
			return;
		}
		if (node.is_array())
		{
			for (const auto& el : node)
				collect_media_refs_from_json(el, out_refs);
			return;
		}
		if (node.is_object())
		{
			for (auto it = node.begin(); it != node.end(); ++it)
				collect_media_refs_from_json(it.value(), out_refs);
		}
	}

	bool is_question_json_filename(const std::string& name)
	{
		auto check_prefix = [&](const char* prefix) {
			const size_t plen = std::strlen(prefix);
			if (name.size() <= plen + 5 || name.compare(0, plen, prefix) != 0)
				return false;
			if (name.compare(name.size() - 5, 5, ".json") != 0)
				return false;
			for (size_t i = plen; i < name.size() - 5; ++i)
			{
				if (name[i] < '0' || name[i] > '9')
					return false;
			}
			return true;
		};
		return check_prefix("choice_") || check_prefix("completion_") || check_prefix("info_");
	}

	void scan_media_refs_from_bank_file(
		const std::filesystem::path& file_path,
		std::unordered_set<std::string>& out_refs,
		std::vector<std::string>& out_warnings)
	{
		std::error_code ec;
		if (!std::filesystem::exists(file_path, ec) || ec)
			return;
		if (!std::filesystem::is_regular_file(file_path, ec) || ec)
			return;
		std::ifstream fin(file_path, std::ios::binary);
		if (!fin.is_open())
		{
			out_warnings.push_back("unreadable:" + wide_to_utf8(file_path.wstring()));
			return;
		}
		json parsed = json::parse(fin, nullptr, false);
		if (parsed.is_discarded())
		{
			out_warnings.push_back("invalid_json:" + wide_to_utf8(file_path.wstring()));
			return;
		}
		collect_media_refs_from_json(parsed, out_refs);
	}

	void scan_media_refs_from_bank_dir(
		const std::filesystem::path& dir,
		std::unordered_set<std::string>& out_refs,
		std::vector<std::string>& out_warnings)
	{
		std::error_code ec;
		if (dir.empty() || !std::filesystem::exists(dir, ec) || ec || !std::filesystem::is_directory(dir, ec) || ec)
			return;
		scan_media_refs_from_bank_file(dir / L"problem_list.json", out_refs, out_warnings);
		for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
		{
			std::error_code f_ec;
			if (!it->is_regular_file(f_ec) || f_ec)
				continue;
			const std::string fname = wide_to_utf8(it->path().filename().wstring());
			if (is_question_json_filename(fname))
				scan_media_refs_from_bank_file(it->path(), out_refs, out_warnings);
		}
		if (ec)
			out_warnings.push_back("dir_scan_failed:" + wide_to_utf8(dir.wstring()));
	}

	void collect_media_refs_from_bank_memory(const problem_list& bank, std::unordered_set<std::string>& out_refs)
	{
		auto add = [&](const std::string& fn) {
			if (!fn.empty() && media::is_valid_media_filename(fn))
				out_refs.insert(media::normalize_media_filename(fn));
		};
		for (const auto& [p, u] : bank.choice_problems)
		{
			(void)u;
			add(p.image);
			add(p.audio);
			for (const auto& oi : p.option_images)
				add(oi);
		}
		for (const auto& [p, u] : bank.completion_problems)
		{
			(void)u;
			add(p.image);
			add(p.audio);
		}
		for (const auto& [p, u] : bank.info_problems)
		{
			(void)u;
			add(p.image);
			add(p.audio);
		}
	}

	bool file_modified_within_seconds(const std::filesystem::path& p, int64_t grace_seconds)
	{
		if (grace_seconds <= 0)
			return false;
		WIN32_FILE_ATTRIBUTE_DATA data{};
		if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &data))
			return true; // 保守策略：无法读取时间戳则跳过
		FILETIME now_ft{};
		GetSystemTimeAsFileTime(&now_ft);
		ULARGE_INTEGER u_now{};
		u_now.LowPart = now_ft.dwLowDateTime;
		u_now.HighPart = now_ft.dwHighDateTime;
		ULARGE_INTEGER u_mod{};
		u_mod.LowPart = data.ftLastWriteTime.dwLowDateTime;
		u_mod.HighPart = data.ftLastWriteTime.dwHighDateTime;
		if (u_mod.QuadPart >= u_now.QuadPart)
			return true;
		const uint64_t diff_100ns = u_now.QuadPart - u_mod.QuadPart;
		const uint64_t grace_100ns = static_cast<uint64_t>(grace_seconds) * 10000000ULL;
		return diff_100ns < grace_100ns;
	}
}

void ProblemBankService::run_media_gc_unlocked(
	bool dry_run,
	int64_t grace_seconds,
	size_t active_uploads,
	const problem_list& live_bank,
	MediaGcReport& out,
	std::ostream& log) const
{
	out = MediaGcReport{};
	if (ProblemBankService::is_review_active())
	{
		out.ok = false;
		out.http_status = 409;
		out.error = "review_active";
		return;
	}
	if (active_uploads > 0)
	{
		out.ok = false;
		out.http_status = 409;
		out.error = "upload_active";
		return;
	}
	if (!live_bank.integrity_ok)
	{
		out.ok = false;
		out.http_status = 409;
		out.error = "bank_integrity_error";
		return;
	}

	std::unordered_set<std::string> refs;
	collect_media_refs_from_bank_memory(live_bank, refs);
	if (!paths_.problem_dir.empty())
		scan_media_refs_from_bank_dir(gc_utf8_to_path(paths_.problem_dir), refs, out.warnings);
	else
		scan_media_refs_from_bank_file(gc_utf8_to_path(paths_.problem_list_file), refs, out.warnings);

	// 扫描主备份（含 problem_list.json 及全部单题 JSON）
	if (!paths_.backup_dir.empty())
		scan_media_refs_from_bank_dir(gc_utf8_to_path(paths_.backup_dir), refs, out.warnings);

	// 扫描全部历史备份（通常最近 10 代；与备份/恢复共用 resolve_backup_history_dir）
	const std::filesystem::path hist_dir = resolve_backup_history_dir(paths_);
	if (!hist_dir.empty())
	{
		std::error_code ec;
		if (std::filesystem::exists(hist_dir, ec) && !ec && std::filesystem::is_directory(hist_dir, ec) && !ec)
		{
			for (std::filesystem::directory_iterator it(hist_dir, ec), end; !ec && it != end; it.increment(ec))
			{
				std::error_code d_ec;
				if (it->is_directory(d_ec) && !d_ec)
					scan_media_refs_from_bank_dir(it->path(), refs, out.warnings);
			}
			if (ec)
				out.warnings.push_back("dir_scan_failed:" + wide_to_utf8(hist_dir.wstring()));
		}
	}

	// 扫描全部比赛快照
	if (!paths_.competitions_dir.empty())
	{
		std::error_code ec;
		const std::filesystem::path comp_root = gc_utf8_to_path(paths_.competitions_dir);
		if (std::filesystem::exists(comp_root, ec) && !ec && std::filesystem::is_directory(comp_root, ec) && !ec)
		{
			for (std::filesystem::directory_iterator it(comp_root, ec), end; !ec && it != end; it.increment(ec))
			{
				std::error_code d_ec;
				if (it->is_directory(d_ec) && !d_ec)
					scan_media_refs_from_bank_file(it->path() / L"problems.json", refs, out.warnings);
			}
			if (ec)
				out.warnings.push_back("dir_scan_failed:" + wide_to_utf8(comp_root.wstring()));
		}
	}

	if (!dry_run && !out.warnings.empty())
	{
		out.ok = false;
		out.http_status = 409;
		out.error = "scan_incomplete";
		return;
	}

	const std::filesystem::path media_dir = media::media_dir_for_bank(paths_.problem_dir);
	std::error_code ec;
	if (media_dir.empty() || !std::filesystem::exists(media_dir, ec) || ec || !std::filesystem::is_directory(media_dir, ec) || ec)
	{
		out.ok = true;
		out.http_status = 200;
		return;
	}

	for (std::filesystem::directory_iterator it(media_dir, ec), end; !ec && it != end; it.increment(ec))
	{
		std::error_code f_ec;
		if (!it->is_regular_file(f_ec) || f_ec)
			continue;
		const std::string fname = wide_to_utf8(it->path().filename().wstring());
		if (!media::is_valid_media_filename(fname))
			continue;
		++out.scanned_files;
		if (refs.count(fname) > 0)
		{
			++out.referenced_count;
			continue;
		}
		if (file_modified_within_seconds(it->path(), grace_seconds))
		{
			++out.skipped_recent_count;
			continue;
		}
		const uint64_t fsize = std::filesystem::file_size(it->path(), f_ec);
		if (f_ec)
			continue;
		out.candidates.push_back({ fname, fsize });
		out.reclaimable_bytes += fsize;
	}

	if (!dry_run)
	{
		for (const auto& item : out.candidates)
		{
			const std::filesystem::path target = media_dir / gc_utf8_to_path(item.filename);
			std::error_code rm_ec;
			if (std::filesystem::remove(target, rm_ec) && !rm_ec)
			{
				++out.deleted_count;
				out.reclaimed_bytes += item.size;
				log << "[Media GC] Deleted orphan media: " << item.filename << " (" << item.size << " bytes)" << std::endl;
			}
			else
			{
				out.warnings.push_back("delete_failed:" + item.filename);
			}
		}
	}

	out.ok = true;
	out.http_status = 200;
}
