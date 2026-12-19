// responder_problem.cpp : Responder 题目类的实现。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "responder_problem.h"
#include "problem_bank_service.h"
#include "functions.h"
#include "encoding.h"
#include <Windows.h>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <unordered_set>

namespace
{
	std::string strip_trailing_separators(std::string p)
	{
		while (p.size() > 1 && (p.back() == '/' || p.back() == '\\'))
		{
			if (p.size() == 3 && p[1] == ':')
				break;
			p.pop_back();
		}
		return p;
	}

	std::filesystem::path utf8_to_fs_path(const std::string& utf8)
	{
		if (utf8.empty())
			return std::filesystem::path();
		int wide_len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
		if (wide_len <= 0)
			return std::filesystem::path(utf8);
		std::wstring wide(static_cast<size_t>(wide_len), L'\0');
		MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), wide.data(), wide_len);
		return std::filesystem::path(std::move(wide));
	}

	std::string fs_path_to_utf8(const std::filesystem::path& p)
	{
		const std::wstring& wide = p.native();
		if (wide.empty())
			return std::string();
		int utf8_len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
		if (utf8_len <= 0)
			return std::string();
		std::string utf8(static_cast<size_t>(utf8_len), '\0');
		WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), utf8_len, nullptr, nullptr);
		return utf8;
	}

	void write_json_to_path(const std::filesystem::path& target, const json& record)
	{
		const std::filesystem::path tmp(target.wstring() + L".tmp");
		try
		{
			std::ofstream out;
			out.exceptions(std::ios::badbit | std::ios::failbit);
			out.open(tmp, std::ios::binary | std::ios::trunc);
			out << record.dump();
			out.close();

			if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
			{
				DeleteFileW(tmp.c_str());
				throw std::runtime_error("Failed to atomically replace " + fs_path_to_utf8(target));
			}
		}
		catch (...)
		{
			DeleteFileW(tmp.c_str());
			throw;
		}
	}

	bool try_get_int(const json& v, int& out)
	{
		if (v.is_boolean())
			return false;
		if (v.is_number_unsigned())
		{
			const std::uint64_t u = v.get<std::uint64_t>();
			if (u > static_cast<std::uint64_t>((std::numeric_limits<int>::max)()))
				return false;
			out = static_cast<int>(u);
			return true;
		}
		if (v.is_number_integer())
		{
			const std::int64_t s = v.get<std::int64_t>();
			if (s < static_cast<std::int64_t>((std::numeric_limits<int>::min)()) ||
				s > static_cast<std::int64_t>((std::numeric_limits<int>::max)()))
				return false;
			out = static_cast<int>(s);
			return true;
		}
		return false;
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

	bool read_string_array(const json& j, const char* key, std::vector<std::string>& out, const std::string& filename, std::ostream& log, const ProblemMedia* media = nullptr)
	{
		out.clear();
		if (!j.contains(key) || !j[key].is_array())
		{
			log << "[WARN] Missing or non-array field \"" << key << "\" in " << filename << std::endl;
			return false;
		}
		bool all_ok = true;
		for (const auto& item : j[key])
		{
			if (item.is_string())
			{
				const std::string val = item.get<std::string>();
				if (!is_valid_utf8(val) || (!has_non_whitespace(val) && (!media || out.size() >= 4 || media->images[out.size()].empty())))
				{
					all_ok = false;
					log << "[WARN] Empty or invalid UTF-8 string element in \"" << key << "\" in " << filename << std::endl;
					continue;
				}
				out.push_back(val);
			}
			else
			{
				all_ok = false;
				log << "[WARN] Skipping non-string element in \"" << key << "\" in " << filename << std::endl;
			}
		}
		return all_ok;
	}

	bool read_index_entries(const json& j, const char* key, std::vector<std::pair<int, int>>& out, std::ostream& log)
	{
		out.clear();
		if (!j.contains(key) || !j[key].is_array())
		{
			log << "[WARN] Missing or non-array problem index field \"" << key << "\"" << std::endl;
			return false;
		}
		bool all_ok = true;
		std::unordered_set<int> seen_ids;
		for (const auto& item : j[key])
		{
			int pid = 0;
			int used = 0;
			if (item.is_array() && item.size() == 2 &&
				try_get_int(item[0], pid) && try_get_int(item[1], used) &&
				pid > 0 && (used == 0 || used == 1))
			{
				if (!seen_ids.insert(pid).second)
				{
					all_ok = false;
					log << "[WARN] Duplicate problem id " << pid << " in index field \"" << key << "\"" << std::endl;
					continue;
				}
				out.emplace_back(pid, used);
			}
			else
			{
				all_ok = false;
				log << "[WARN] Skipping malformed problem index entry in " << key << std::endl;
			}
		}
		return all_ok;
	}

	std::string sanitize_optional_tag(const std::string& raw, bool& truncated)
	{
		truncated = false;
		std::string cleaned;
		cleaned.reserve(raw.size());
		for (unsigned char ch : raw)
		{
			if (ch < 0x20 || ch == 0x7F)
				continue;
			cleaned.push_back(static_cast<char>(ch));
		}
		size_t start = 0;
		while (start < cleaned.size() && (cleaned[start] == ' ' || cleaned[start] == '\t' || cleaned[start] == '\r' || cleaned[start] == '\n'))
			++start;
		size_t end = cleaned.size();
		while (end > start && (cleaned[end - 1] == ' ' || cleaned[end - 1] == '\t' || cleaned[end - 1] == '\r' || cleaned[end - 1] == '\n'))
			--end;
		cleaned = cleaned.substr(start, end - start);
		constexpr size_t kMaxTagBytes = 64;
		if (cleaned.size() > kMaxTagBytes)
		{
			truncated = true;
			size_t cut = kMaxTagBytes;
			while (cut > 0 && (static_cast<unsigned char>(cleaned[cut]) & 0xC0) == 0x80)
				--cut;
			cleaned.resize(cut);
			while (!cleaned.empty() && (cleaned.back() == ' ' || cleaned.back() == '\t'))
				cleaned.pop_back();
		}
		return cleaned;
	}

	void read_optional_tags(const json& jsbuf, std::vector<std::string>& tags, const std::string& filename, std::ostream& log)
	{
		tags.clear();
		if (!jsbuf.contains("tags"))
			return;
		const json& jtags = jsbuf["tags"];
		if (jtags.is_null())
		{
			log << "[WARN] Optional field 'tags' is null in " << filename << "; ignoring tags." << std::endl;
			return;
		}
		if (!jtags.is_array())
		{
			log << "[WARN] Optional field 'tags' is not an array in " << filename << "; ignoring tags." << std::endl;
			return;
		}
		constexpr size_t kMaxTagsPerProblem = 16;
		for (size_t i = 0; i < jtags.size(); ++i)
		{
			if (!jtags[i].is_string())
			{
				log << "[WARN] Non-string element in 'tags[" << i << "]' of " << filename << "; skipping." << std::endl;
				continue;
			}
			bool truncated = false;
			std::string tag = sanitize_optional_tag(jtags[i].get<std::string>(), truncated);
			if (tag.empty())
			{
				log << "[WARN] Empty element in 'tags[" << i << "]' of " << filename << "; skipping." << std::endl;
				continue;
			}
			if (truncated)
			{
				log << "[WARN] Overlong tag in 'tags[" << i << "]' of " << filename << " was truncated." << std::endl;
			}
			if (std::find(tags.begin(), tags.end(), tag) == tags.end())
			{
				if (tags.size() >= kMaxTagsPerProblem)
				{
					log << "[WARN] Too many tags in " << filename << "; truncating at " << kMaxTagsPerProblem << "." << std::endl;
					break;
				}
				tags.push_back(std::move(tag));
			}
		}
	}

	bool read_common_problem_fields(const json& jsbuf, const std::string& filename,
		int& id, std::string& content, std::string& answer, int& complexity, std::vector<std::string>& tags, std::ostream& log, ProblemMetadata& meta)
	{
		bool all_ok = meta.load(jsbuf, jsbuf.contains("options"));
		if (!all_ok) log << "[WARN] Invalid problem metadata in " << filename << std::endl;
		if (!jsbuf.contains("id") || !try_get_int(jsbuf["id"], id) || id <= 0)
		{
			id = 0;
			all_ok = false;
			log << "[WARN] Invalid or missing \"id\" in problem file: " << filename << std::endl;
		}
		if (!jsbuf.contains("content") || !jsbuf["content"].is_string())
		{
			all_ok = false;
			log << "[WARN] Invalid or missing \"content\" in problem file: " << filename << std::endl;
		}
		else
		{
			jsbuf["content"].get_to(content);
			if (!is_valid_utf8(content) || (!has_non_whitespace(content) && meta.media.image.empty() && meta.media.audio.empty()))
			{
				all_ok = false;
				content.clear();
				log << "[WARN] Empty or invalid UTF-8 \"content\" in problem file: " << filename << std::endl;
			}
		}
		if (!jsbuf.contains("answer") || !jsbuf["answer"].is_string())
		{
			all_ok = false;
			log << "[WARN] Invalid or missing \"answer\" in problem file: " << filename << std::endl;
		}
		else
		{
			jsbuf["answer"].get_to(answer);
			if (!is_valid_utf8(answer) || !has_non_whitespace(answer))
			{
				all_ok = false;
				answer.clear();
				log << "[WARN] Empty or invalid UTF-8 \"answer\" in problem file: " << filename << std::endl;
			}
		}
		if (!jsbuf.contains("complexity") || !try_get_int(jsbuf["complexity"], complexity) || complexity < 0 || complexity > 3)
		{
			complexity = 0;
			all_ok = false;
			log << "[WARN] Invalid or missing \"complexity\" in problem file: " << filename << std::endl;
		}
		read_optional_tags(jsbuf, tags, filename, log);
		return all_ok;
	}

	void write_bank_to_path(const problem_list& bank, const std::filesystem::path& folder)
	{
		json jsbuf;
		std::vector<std::pair<int, int>> _list;

		for (const auto& choice : bank.choice_problems)
		{
			json item;
			item["id"] = choice.first.id;
			item["content"] = choice.first.content;
			item["answer"] = choice.first.answer;
			item["options"] = choice.first.options;
			item["complexity"] = choice.first.complexity;
			choice.first.meta.write(item);
			if (!choice.first.tags.empty())
				item["tags"] = choice.first.tags;
			write_json_to_path(folder / ("choice_" + std::to_string(choice.first.id) + ".json"), item);
			_list.emplace_back(choice.first.id, choice.second);
		}
		jsbuf["choice_problems"] = _list;
		_list.clear();

		for (const auto& completion : bank.completion_problems)
		{
			json item;
			item["id"] = completion.first.id;
			item["content"] = completion.first.content;
			item["answer"] = completion.first.answer;
			item["complexity"] = completion.first.complexity;
			completion.first.meta.write(item);
			if (!completion.first.tags.empty())
				item["tags"] = completion.first.tags;
			write_json_to_path(folder / ("completion_" + std::to_string(completion.first.id) + ".json"), item);
			_list.emplace_back(completion.first.id, completion.second);
		}
		jsbuf["completion_problems"] = _list;
		_list.clear();

		for (const auto& info : bank.info_problems)
		{
			json item;
			item["id"] = info.first.id;
			item["content"] = info.first.content;
			item["answer"] = info.first.answer;
			item["info"] = info.first.info;
			item["complexity"] = info.first.complexity;
			info.first.meta.write(item);
			if (!info.first.tags.empty())
				item["tags"] = info.first.tags;
			write_json_to_path(folder / ("info_" + std::to_string(info.first.id) + ".json"), item);
			_list.emplace_back(info.first.id, info.second);
		}
		jsbuf["info_problems"] = _list;

		write_json_to_path(folder / "problem_list.json", jsbuf);
	}
}

// Report write failures to callers before they publish a new index or bank.
static void write_problem_json(const std::string& filename, const json& record)
{
	write_json_to_path(utf8_to_fs_path(filename), record);
}

bool problem_completion::load(std::string filename, std::ostream& log)
{
	id = 0;
	content.clear();
	answer.clear();
	complexity = 0;
	tags.clear();

	std::ifstream fin(utf8_to_fs_path(filename));
	if (fin.fail())
	{
		log << "Failed to load problem from " << filename << std::endl;
		return false;
	}

	json jsbuf = json::parse(fin, nullptr, false);
	fin.close();
	if (!jsbuf.is_object())
	{
		log << "Invalid JSON in problem file: " << filename << std::endl;
		return false;
	}

	return read_common_problem_fields(jsbuf, filename, id, content, answer, complexity, tags, log, meta);
}
void problem_completion::save(std::string filename)
{
	json jsbuf;
	jsbuf["id"] = id;
	jsbuf["content"] = content;
	jsbuf["answer"] = answer;
	jsbuf["complexity"] = complexity;
	meta.write(jsbuf);
	if (!tags.empty())
		jsbuf["tags"] = tags;

	write_problem_json(filename, jsbuf);
}

bool problem_choice::load(std::string filename, std::ostream& log)
{
	id = 0;
	content.clear();
	answer.clear();
	options.clear();
	complexity = 0;
	tags.clear();

	std::ifstream fin(utf8_to_fs_path(filename));
	if (fin.fail())
	{
		log << "Failed to load problem from " << filename << std::endl;
		return false;
	}

	json jsbuf = json::parse(fin, nullptr, false);
	fin.close();
	if (!jsbuf.is_object())
	{
		log << "Invalid JSON in problem file: " << filename << std::endl;
		return false;
	}

	bool all_ok = read_common_problem_fields(jsbuf, filename, id, content, answer, complexity, tags, log, meta);
	if (!read_string_array(jsbuf, "options", options, filename, log, &meta.media))
		all_ok = false;
	if (options.size() != 4)
	{
		all_ok = false;
		log << "[WARN] Invalid \"options\" count (expected 4) in choice problem file: " << filename << std::endl;
	}
	return all_ok;
}
void problem_choice::save(std::string filename)
{
	json jsbuf;
	jsbuf["id"] = id;
	jsbuf["content"] = content;
	jsbuf["answer"] = answer;
	jsbuf["options"] = options;
	jsbuf["complexity"] = complexity;
	meta.write(jsbuf);
	if (!tags.empty())
		jsbuf["tags"] = tags;

	write_problem_json(filename, jsbuf);
}

bool problem_info::load(std::string filename, std::ostream& log)
{
	id = 0;
	content.clear();
	answer.clear();
	info.clear();
	complexity = 0;
	tags.clear();

	std::ifstream fin(utf8_to_fs_path(filename));
	if (fin.fail())
	{
		log << "Failed to load problem from " << filename << std::endl;
		return false;
	}

	json jsbuf = json::parse(fin, nullptr, false);
	fin.close();
	if (!jsbuf.is_object())
	{
		log << "Invalid JSON in problem file: " << filename << std::endl;
		return false;
	}

	bool all_ok = read_common_problem_fields(jsbuf, filename, id, content, answer, complexity, tags, log, meta);
	if (!read_string_array(jsbuf, "info", info, filename, log))
		all_ok = false;
	if (info.size() != 4)
	{
		all_ok = false;
		log << "[WARN] Invalid \"info\" count (expected 4) in info problem file: " << filename << std::endl;
	}
	return all_ok;
}
void problem_info::save(std::string filename)
{
	json jsbuf;
	jsbuf["id"] = id;
	jsbuf["content"] = content;
	jsbuf["answer"] = answer;
	jsbuf["info"] = info;
	jsbuf["complexity"] = complexity;
	meta.write(jsbuf);
	if (!tags.empty())
		jsbuf["tags"] = tags;

	write_problem_json(filename, jsbuf);
}

bool problem_list::load(std::string filename, std::ostream& log, std::string problem_dir)
{
	choice_problems.clear();
	completion_problems.clear();
	info_problems.clear();
	integrity_ok = false;

	std::ifstream fin(utf8_to_fs_path(filename));
	if (fin.fail())
	{
		log << "Failed to load problem list from " << filename << std::endl;
		return false;
	}

	json jsbuf = json::parse(fin, nullptr, false);
	fin.close();
	if (!jsbuf.is_object())
	{
		log << "Invalid JSON in problem list file: " << filename << std::endl;
		return false;
	}

	const std::filesystem::path base_dir = utf8_to_fs_path(strip_trailing_separators(problem_dir));
	auto make_problem_path = [&](const char* prefix, int pid) -> std::string {
		const std::string name = std::string(prefix) + std::to_string(pid) + ".json";
		return fs_path_to_utf8(base_dir.empty() ? std::filesystem::path(name) : (base_dir / name));
	};

	bool all_ok = true;
	std::vector<std::pair<int, int>> _list;

	if (!read_index_entries(jsbuf, "choice_problems", _list, log))
		all_ok = false;
	for (const auto& choice : _list)
	{
		if (choice.first <= 0)
		{
			log << "[WARN] Invalid choice problem id in index: " << choice.first << "." << std::endl;
			all_ok = false;
			continue;
		}
		problem_choice item;
		const bool item_loaded = item.load(make_problem_path("choice_", choice.first), log);
		if (!item_loaded)
			all_ok = false;
		if (!item_loaded || item.id <= 0 || item.options.size() != 4)
		{
			all_ok = false;
			continue;
		}
		if (item.id != choice.first)
		{
			log << "[WARN] Problem id mismatch in choice_" << choice.first << ".json (actual id="
				<< item.id << ")." << std::endl;
			all_ok = false;
			continue;
		}
		choice_problems.emplace_back(std::move(item), choice.second);
	}

	if (!read_index_entries(jsbuf, "completion_problems", _list, log))
		all_ok = false;
	for (const auto& completion : _list)
	{
		if (completion.first <= 0)
		{
			log << "[WARN] Invalid completion problem id in index: " << completion.first << "." << std::endl;
			all_ok = false;
			continue;
		}
		problem_completion item;
		const bool item_loaded = item.load(make_problem_path("completion_", completion.first), log);
		if (!item_loaded)
			all_ok = false;
		if (!item_loaded || item.id <= 0)
		{
			all_ok = false;
			continue;
		}
		if (item.id != completion.first)
		{
			log << "[WARN] Problem id mismatch in completion_" << completion.first << ".json (actual id="
				<< item.id << ")." << std::endl;
			all_ok = false;
			continue;
		}
		completion_problems.emplace_back(std::move(item), completion.second);
	}

	if (!read_index_entries(jsbuf, "info_problems", _list, log))
		all_ok = false;
	for (const auto& info : _list)
	{
		if (info.first <= 0)
		{
			log << "[WARN] Invalid info problem id in index: " << info.first << "." << std::endl;
			all_ok = false;
			continue;
		}
		problem_info item;
		const bool item_loaded = item.load(make_problem_path("info_", info.first), log);
		if (!item_loaded)
			all_ok = false;
		if (!item_loaded || item.id <= 0 || info.first <= 0 || item.info.size() != 4)
		{
			all_ok = false;
			continue;
		}
		if (item.id != info.first)
		{
			log << "[WARN] Problem id mismatch in info_" << info.first << ".json (actual id="
				<< item.id << ")." << std::endl;
			all_ok = false;
			continue;
		}
		info_problems.emplace_back(std::move(item), info.second);
	}

	integrity_ok = all_ok;
	return all_ok;
}
void problem_list::save(std::string filename)
{
	json jsbuf;
	std::vector<std::pair<int, int>> _list;

	for (const auto& choice : choice_problems)
	{
		if (choice.first.id <= 0)
			throw std::runtime_error("Refusing to save choice problem with invalid id <= 0.");
		_list.push_back(std::make_pair(choice.first.id, choice.second));
	}
	jsbuf["choice_problems"] = _list;
	_list.clear();

	for (const auto& completion : completion_problems)
	{
		if (completion.first.id <= 0)
			throw std::runtime_error("Refusing to save completion problem with invalid id <= 0.");
		_list.push_back(std::make_pair(completion.first.id, completion.second));
	}
	jsbuf["completion_problems"] = _list;
	_list.clear();

	for (const auto& info : info_problems)
	{
		if (info.first.id <= 0)
			throw std::runtime_error("Refusing to save info problem with invalid id <= 0.");
		_list.push_back(std::make_pair(info.first.id, info.second));
	}
	jsbuf["info_problems"] = _list;

	write_problem_json(filename, jsbuf);
}

void problem_list::delete_duplicates()
{
	bank_ops::deduplicate_problem_list(*this);
}

bool problem_list::convert(std::string filename_in, std::string folder_out, std::ostream& log, const std::function<bool()>& before_publish)
{
	log << "Converting problems from " << filename_in << " to " << folder_out << " ..." << std::endl;

	responder_problem_output_handler new_pl;

	try
	{
		std::ifstream fin(utf8_to_fs_path(filename_in));
		if (!fin) // 如果文件打开失败
			throw std::runtime_error("Failed to open input file.");

		const bool parsed_ok = bank_ops::parse_problems_stream(fin, new_pl, log, true);
		fin.close();
		if (!parsed_ok)
			return false;

		if (bank_ops::total_problem_count(new_pl) == 0)
		{
			log << "Conversion aborted: input file did not contain any valid problems." << std::endl;
			return false;
		}

		new_pl.delete_duplicates(); // 删除重复题目（根据题目内容和选项/信息判断）

		if (!publish_problem_bank(new_pl, folder_out, log, before_publish))
			return false;

		log << "Successfully converted problems and saved to " << folder_out << std::endl;
		return true;
	}
	catch (const std::ios_base::failure& e) {
		log << "I/O error: " << e.what() << std::endl;
		return false;
	}
	catch (const std::exception& e) {
		log << "An error occurred: " << e.what() << std::endl;
		return false;
	}
	catch (...) {
		log << "An unknown error occurred." << std::endl;
		return false;
	}
}

bool problem_list::merge(std::string filename_in, std::string folder_out, std::ostream& log, const std::function<bool()>& before_publish)
{
	log << "Merging problems from " << filename_in << " into " << folder_out << " ..." << std::endl;

	namespace fs = std::filesystem;
	const fs::path target_dir = utf8_to_fs_path(strip_trailing_separators(folder_out));
	if (target_dir.empty())
	{
		log << "Merge aborted: invalid destination directory path." << std::endl;
		return false;
	}
	const fs::path index_file = target_dir / "problem_list.json";

	responder_problem_output_handler new_pl;
	std::error_code ec;
	const bool index_exists = fs::exists(index_file, ec);
	if (ec)
	{
		log << "Merge aborted: cannot inspect existing index " << fs_path_to_utf8(index_file)
			<< " (" << ec.message() << ")" << std::endl;
		return false;
	}
	if (index_exists)
	{
		const bool index_is_file = fs::is_regular_file(index_file, ec);
		if (ec || !index_is_file)
		{
			log << "Merge aborted: existing index is not a regular file: " << fs_path_to_utf8(index_file) << std::endl;
			return false;
		}
		if (!new_pl.load(fs_path_to_utf8(index_file), log, fs_path_to_utf8(target_dir)))
		{
			log << "Merge aborted: existing problem bank failed integrity validation; preserving existing bank." << std::endl;
			return false;
		}
	}
	else
	{
		const bool dir_exists = fs::exists(target_dir, ec);
		if (ec)
		{
			log << "Merge aborted: cannot inspect destination directory " << folder_out
				<< " (" << ec.message() << ")" << std::endl;
			return false;
		}
		if (dir_exists)
		{
			const bool is_dir = fs::is_directory(target_dir, ec);
			const bool is_empty_dir = !ec && is_dir && fs::is_empty(target_dir, ec);
			if (ec || !is_dir || !is_empty_dir)
			{
				log << "Merge aborted: missing problem_list.json in non-empty directory " << folder_out << std::endl;
				return false;
			}
		}
	}

	try
	{
		std::ifstream fin(utf8_to_fs_path(filename_in));
		if (!fin) // 如果文件打开失败
			throw std::runtime_error("Failed to open input file.");

		problem_list incoming;
		const bool parsed_ok = bank_ops::parse_problems_stream(fin, incoming, log, false);
		fin.close();
		if (!parsed_ok)
			return false;
		if (bank_ops::total_problem_count(incoming) == 0)
		{
			log << "Merge aborted: input file did not contain any valid problems." << std::endl;
			return false;
		}

		bank_ops::merge_problem_lists(new_pl, incoming, log);

		if (!publish_problem_bank(new_pl, folder_out, log, before_publish, true))
			return false;

		log << "Successfully merged problems and saved to " << folder_out << std::endl;
		return true;
	}
	catch (const std::ios_base::failure& e) {
		log << "I/O error: " << e.what() << std::endl;
		return false;
	}
	catch (const std::exception& e) {
		log << "An error occurred: " << e.what() << std::endl;
		return false;
	}
	catch (...) {
		log << "An unknown error occurred." << std::endl;
		return false;
	}
}

bool problem_list::deduplicate(std::string folder_out, std::ostream& log, int* out_before, int* out_after, const std::function<bool()>& before_publish)
{
	namespace fs = std::filesystem;
	const fs::path target_dir = utf8_to_fs_path(strip_trailing_separators(folder_out));
	if (target_dir.empty())
	{
		log << "Dedup aborted: invalid problem directory path." << std::endl;
		return false;
	}
	const fs::path index_file = target_dir / "problem_list.json";

	responder_problem_output_handler handler;
	if (!handler.load(fs_path_to_utf8(index_file), log, fs_path_to_utf8(target_dir)))
	{
		log << "Dedup aborted: existing problem bank failed integrity validation; preserving existing bank." << std::endl;
		return false;
	}

	const int before = static_cast<int>(
		handler.choice_problems.size() +
		handler.completion_problems.size() +
		handler.info_problems.size());
	handler.delete_duplicates();
	const int after = static_cast<int>(
		handler.choice_problems.size() +
		handler.completion_problems.size() +
		handler.info_problems.size());

	if (!publish_problem_bank(handler, folder_out, log, before_publish, true))
		return false;

	if (out_before) *out_before = before;
	if (out_after) *out_after = after;
	return true;
}

void responder_problem_output_handler::output_to_folder(std::string output_folder)
{
	namespace fs = std::filesystem;
	const fs::path folder = utf8_to_fs_path(strip_trailing_separators(output_folder));
	if (folder.empty())
		throw std::runtime_error("Invalid output folder path.");
	std::error_code ec;
	fs::create_directories(folder, ec);
	if (ec)
		throw std::runtime_error("Failed to create output folder: " + ec.message());
	write_bank_to_path(*this, folder);
}

bool publish_problem_bank(const responder_problem_output_handler& bank, const std::string& dst_dir, std::ostream& log, const std::function<bool()>& before_publish, bool preserve_review_artifacts, const std::string& restore_from)
{
	namespace fs = std::filesystem;
	std::error_code ec;

	const fs::path dst = utf8_to_fs_path(strip_trailing_separators(dst_dir));
	if (dst.empty())
	{
		log << "Publish failed: invalid destination directory path." << std::endl;
		return false;
	}

	const fs::path parent = dst.parent_path();
	const std::wstring base_name = dst.filename().wstring();
	if (base_name.empty())
	{
		log << "Publish failed: invalid destination directory name: " << dst_dir << std::endl;
		return false;
	}
	const fs::path tmp = parent.empty() ? fs::path(base_name + L"_tmp") : (parent / (base_name + L"_tmp"));
	const fs::path old = parent.empty() ? fs::path(base_name + L"_old") : (parent / (base_name + L"_old"));

	auto cleanup_tmp = [&]() {
		std::error_code rm_ec;
		fs::remove_all(tmp, rm_ec);
	};

	fs::remove_all(tmp, ec);
	if (ec)
	{
		log << "Publish failed: cannot remove stale temporary directory: " << ec.message() << std::endl;
		return false;
	}

	if (!parent.empty())
	{
		fs::create_directories(parent, ec);
		if (ec)
		{
			log << "Publish failed: cannot create parent directory: " << ec.message() << std::endl;
			return false;
		}
	}

	fs::create_directories(tmp, ec);
	if (ec)
	{
		log << "Publish failed: cannot create temporary directory: " << ec.message() << std::endl;
		return false;
	}

	try
	{
		write_bank_to_path(bank, tmp);
	}
	catch (const std::exception& e)
	{
		log << "Publish failed while writing staged problem bank: " << e.what() << std::endl;
		cleanup_tmp();
		return false;
	}
	catch (...)
	{
		log << "Publish failed while writing staged problem bank: unknown error." << std::endl;
		cleanup_tmp();
		return false;
	}

	// Verify staged index JSON and every staged problem file before swapping directories.
	const fs::path tmp_index = tmp / "problem_list.json";
	std::ifstream idx_in(tmp_index);
	if (idx_in.fail())
	{
		log << "Publish verification failed: missing staged problem_list.json." << std::endl;
		cleanup_tmp();
		return false;
	}
	json parsed = json::parse(idx_in, nullptr, false);
	idx_in.close();
	if (!parsed.is_object()
		|| !parsed.contains("choice_problems") || !parsed["choice_problems"].is_array()
		|| !parsed.contains("completion_problems") || !parsed["completion_problems"].is_array()
		|| !parsed.contains("info_problems") || !parsed["info_problems"].is_array()
		|| parsed["choice_problems"].size() != bank.choice_problems.size()
		|| parsed["completion_problems"].size() != bank.completion_problems.size()
		|| parsed["info_problems"].size() != bank.info_problems.size())
	{
		log << "Publish verification failed: staged problem_list.json structure mismatch." << std::endl;
		cleanup_tmp();
		return false;
	}

	auto verify_staged_file = [&](const fs::path& file_path) -> bool {
		std::error_code f_ec;
		if (!fs::is_regular_file(file_path, f_ec) || f_ec)
			return false;
		const auto sz = fs::file_size(file_path, f_ec);
		return !f_ec && sz > 0;
	};

	for (const auto& choice : bank.choice_problems)
	{
		if (!verify_staged_file(tmp / ("choice_" + std::to_string(choice.first.id) + ".json")))
		{
			log << "Publish verification failed: missing or empty choice_" << choice.first.id << ".json." << std::endl;
			cleanup_tmp();
			return false;
		}
	}
	for (const auto& completion : bank.completion_problems)
	{
		if (!verify_staged_file(tmp / ("completion_" + std::to_string(completion.first.id) + ".json")))
		{
			log << "Publish verification failed: missing or empty completion_" << completion.first.id << ".json." << std::endl;
			cleanup_tmp();
			return false;
		}
	}
	for (const auto& info : bank.info_problems)
	{
		if (!verify_staged_file(tmp / ("info_" + std::to_string(info.first.id) + ".json")))
		{
			log << "Publish verification failed: missing or empty info_" << info.first.id << ".json." << std::endl;
			cleanup_tmp();
			return false;
		}
	}

	size_t staged_files = 0;
	for (fs::directory_iterator it(tmp, ec), end; !ec && it != end; it.increment(ec))
	{
		const fs::file_status st = it->status(ec);
		if (ec || !fs::is_regular_file(st))
		{
			log << "Publish verification failed: unexpected entry in staged directory." << std::endl;
			cleanup_tmp();
			return false;
		}
		++staged_files;
	}
	if (ec)
	{
		log << "Publish verification failed while scanning staged directory: " << ec.message() << std::endl;
		cleanup_tmp();
		return false;
	}
	const size_t expected_files = 1 + bank.choice_problems.size() + bank.completion_problems.size() + bank.info_problems.size();
	if (staged_files != expected_files)
	{
		log << "Publish verification failed: staged file count mismatch (expected=" << expected_files
			<< ", actual=" << staged_files << ")." << std::endl;
		cleanup_tmp();
		return false;
	}

	// Verify staged problem bank using the real problem_list::load integrity check BEFORE touching dst or backups.
	{
		problem_list verified_bank;
		std::ostringstream verify_log;
		const bool verified_ok = verified_bank.load(fs_path_to_utf8(tmp_index), verify_log, fs_path_to_utf8(tmp));
		if (!verified_ok
			|| verified_bank.choice_problems.size() != bank.choice_problems.size()
			|| verified_bank.completion_problems.size() != bank.completion_problems.size()
			|| verified_bank.info_problems.size() != bank.info_problems.size())
		{
			log << "Publish verification failed: staged problem bank failed full loader validation." << std::endl;
			if (!verify_log.str().empty())
				log << verify_log.str();
			cleanup_tmp();
			return false;
		}
	}

	// Stage immutable media before the directory swap, keeping the live bank intact on failure.
	if (preserve_review_artifacts)
	{
		const auto media = (restore_from.empty() ? dst : utf8_to_fs_path(restore_from)) / "media";
		if (fs::exists(media, ec) && !ec)
		{
			fs::create_directories(tmp / "media", ec);
			if (!ec)
			{
				for (fs::directory_iterator it(media, ec), end; !ec && it != end; it.increment(ec))
				{
					const auto file = it->path();
					if (!it->is_regular_file(ec) || ec || it->is_symlink(ec) || ec)
					{
						cleanup_tmp();
						return false;
					}
					const auto target = tmp / "media" / file.filename();
					fs::create_hard_link(file, target, ec);
					if (ec) fs::copy_file(file, target, ec);
					if (ec) break;
				}
			}
		}
		if (ec)
		{
			log << "Failed to stage problem media: " << ec.message() << std::endl;
			cleanup_tmp();
			return false;
		}
	}

	if (before_publish && !before_publish())
	{
		log << "Publish aborted: pre-publish backup or validation hook failed." << std::endl;
		cleanup_tmp();
		return false;
	}

	fs::remove_all(old, ec);
	if (ec)
	{
		log << "Publish failed: cannot remove stale rollback directory: " << ec.message() << std::endl;
		cleanup_tmp();
		return false;
	}

	bool moved_old = false;
	const bool dst_exists = fs::exists(dst, ec);
	if (ec)
	{
		log << "Publish failed checking destination directory: " << ec.message() << std::endl;
		cleanup_tmp();
		return false;
	}
	if (dst_exists)
	{
		if (!MoveFileExW(dst.c_str(), old.c_str(), 0))
		{
			log << "Publish failed: cannot move previous problem bank aside (err=" << GetLastError() << ")" << std::endl;
			cleanup_tmp();
			return false;
		}
		moved_old = true;
	}

	if (!MoveFileExW(tmp.c_str(), dst.c_str(), 0))
	{
		DWORD err = GetLastError();
		if (moved_old)
		{
			if (!MoveFileExW(old.c_str(), dst.c_str(), 0))
			{
				DWORD rb_err = GetLastError();
				log << "[ERROR] Publish failed (err=" << err << ") and rollback of backup bank failed (err=" << rb_err << ")" << std::endl;
			}
		}
		cleanup_tmp();
		log << "Publish failed: cannot promote staged problem bank (err=" << err << ")" << std::endl;
		return false;
	}

	if (moved_old)
	{
		if (preserve_review_artifacts)
		{
			auto move_if_exists = [&](const fs::path& src_entry, const fs::path& dst_entry) {
				std::error_code m_ec;
				if (!fs::exists(src_entry, m_ec) || m_ec)
					return;
				if (fs::exists(dst_entry, m_ec))
					return;
				if (!MoveFileExW(src_entry.c_str(), dst_entry.c_str(), 0))
				{
					log << "[WARN] Failed to preserve review artifact across bank publish: "
						<< fs_path_to_utf8(src_entry.filename()) << " (err=" << GetLastError() << ")" << std::endl;
				}
			};
			move_if_exists(old / "analysis", dst / "analysis");
			std::error_code scan_ec;
			for (fs::directory_iterator it(old, scan_ec), end; !scan_ec && it != end; it.increment(scan_ec))
			{
				const std::wstring fname = it->path().filename().wstring();
				if (fname.rfind(L"review_", 0) == 0 && it->path().extension() == L".json")
				{
					std::error_code f_ec;
					if (it->is_regular_file(f_ec) && !f_ec)
						move_if_exists(it->path(), dst / fname);
				}
			}
		}
		std::error_code rm_old_ec;
		fs::remove_all(old, rm_old_ec);
		if (rm_old_ec)
			log << "[WARN] Published new problem bank, but failed to clean up rollback directory: " << rm_old_ec.message() << std::endl;
	}

	return true;
}

bool backup_problem_bank(const std::string& src_dir, const std::string& dst_dir, std::ostream& log)
{
	namespace fs = std::filesystem;
	std::error_code ec;

	const fs::path src = utf8_to_fs_path(strip_trailing_separators(src_dir));
	const fs::path dst = utf8_to_fs_path(strip_trailing_separators(dst_dir));
	if (src.empty() || dst.empty())
	{
		log << "Backup failed: invalid directory path." << std::endl;
		return false;
	}

	const bool src_exists = fs::exists(src, ec);
	if (ec || !src_exists)
	{
		log << "Backup failed: source directory does not exist: " << src_dir << std::endl;
		return false;
	}
	const bool src_is_dir = fs::is_directory(src, ec);
	if (ec || !src_is_dir)
	{
		log << "Backup failed: source directory is not a directory: " << src_dir << std::endl;
		return false;
	}

	const fs::path parent = dst.parent_path();
	const std::wstring base_name = dst.filename().wstring();
	if (base_name.empty())
	{
		log << "Backup failed: invalid destination directory path: " << dst_dir << std::endl;
		return false;
	}
	const fs::path tmp = parent.empty() ? fs::path(base_name + L"_tmp") : (parent / (base_name + L"_tmp"));
	const fs::path old = parent.empty() ? fs::path(base_name + L"_old") : (parent / (base_name + L"_old"));

	auto cleanup_tmp = [&](fs::recursive_directory_iterator* active_it = nullptr) {
		if (active_it)
			*active_it = fs::recursive_directory_iterator();
		std::error_code rm_ec;
		fs::remove_all(tmp, rm_ec);
	};

	fs::remove_all(tmp, ec);
	if (ec)
	{
		log << "Backup failed: cannot remove stale temporary directory: " << ec.message() << std::endl;
		return false;
	}

	if (!parent.empty())
	{
		fs::create_directories(parent, ec);
		if (ec)
		{
			log << "Backup failed: cannot create parent directory: " << ec.message() << std::endl;
			return false;
		}
	}

	fs::create_directories(tmp, ec);
	if (ec)
	{
		log << "Backup failed: cannot create temporary directory: " << ec.message() << std::endl;
		return false;
	}

	size_t src_file_count = 0;
	size_t copied_file_count = 0;
	{
		fs::recursive_directory_iterator it(src, ec);
		if (ec)
		{
			log << "Backup failed while opening source directory: " << ec.message() << std::endl;
			cleanup_tmp(&it);
			return false;
		}
		for (fs::recursive_directory_iterator end; it != end; )
		{
			const fs::path entry_path = it->path();
			const fs::file_status st = it->status(ec);
			if (ec)
			{
				log << "Backup failed inspecting source entry: " << ec.message() << std::endl;
				cleanup_tmp(&it);
				return false;
			}
			if (st.type() == fs::file_type::none || st.type() == fs::file_type::not_found)
			{
				log << "Backup failed: source entry missing or inaccessible." << std::endl;
				cleanup_tmp(&it);
				return false;
			}

			fs::path rel = fs::relative(entry_path, src, ec);
			if (ec)
			{
				log << "Backup failed computing relative path: " << ec.message() << std::endl;
				cleanup_tmp(&it);
				return false;
			}
			fs::path target = tmp / rel;
			if (fs::is_directory(st))
			{
				fs::create_directories(target, ec);
				if (ec)
				{
					log << "Backup failed creating subdirectory: " << ec.message() << std::endl;
					cleanup_tmp(&it);
					return false;
				}
			}
			else if (fs::is_regular_file(st))
			{
				++src_file_count;
				// Only content-addressed media is immutable. Indexes and questions stay independent.
				bool linked = false;
				if (rel.parent_path() == L"media" && !ProblemMedia::mime(fs_path_to_utf8(rel.filename())).empty())
				{
					fs::create_hard_link(entry_path, target, ec);
					linked = !ec;
				}
				if (!linked && (!fs::copy_file(entry_path, target, fs::copy_options::overwrite_existing, ec) || ec))
				{
					log << "Backup failed copying file (" << ec.message() << ")" << std::endl;
					cleanup_tmp(&it);
					return false;
				}
				++copied_file_count;
			}
			else
			{
				log << "Backup failed: unsupported file type encountered in source directory." << std::endl;
				cleanup_tmp(&it);
				return false;
			}

			it.increment(ec);
			if (ec)
			{
				log << "Backup failed while enumerating source directory: " << ec.message() << std::endl;
				cleanup_tmp(&it);
				return false;
			}
		}
	}

	// Verify file count inside temporary backup directory
	size_t verified_file_count = 0;
	{
		fs::recursive_directory_iterator it(tmp, ec);
		if (ec)
		{
			log << "Backup verification failed opening backup directory: " << ec.message() << std::endl;
			cleanup_tmp(&it);
			return false;
		}
		for (fs::recursive_directory_iterator end; it != end; )
		{
			const fs::file_status st = it->status(ec);
			if (ec)
			{
				log << "Backup verification failed inspecting backup entry: " << ec.message() << std::endl;
				cleanup_tmp(&it);
				return false;
			}
			if (st.type() == fs::file_type::none || st.type() == fs::file_type::not_found)
			{
				log << "Backup verification failed: backup entry missing or inaccessible." << std::endl;
				cleanup_tmp(&it);
				return false;
			}
			if (fs::is_regular_file(st))
				++verified_file_count;
			else if (!fs::is_directory(st))
			{
				log << "Backup verification failed: unexpected file type in backup directory." << std::endl;
				cleanup_tmp(&it);
				return false;
			}

			it.increment(ec);
			if (ec)
			{
				log << "Backup verification failed while enumerating backup directory: " << ec.message() << std::endl;
				cleanup_tmp(&it);
				return false;
			}
		}
	}

	if (copied_file_count != src_file_count || verified_file_count != src_file_count)
	{
		log << "Backup verification failed: file count mismatch (src=" << src_file_count
			<< ", copied=" << copied_file_count << ", verified=" << verified_file_count << ")" << std::endl;
		cleanup_tmp();
		return false;
	}

	const fs::path src_index = src / "problem_list.json";
	const bool has_src_index = fs::exists(src_index, ec);
	if (ec)
	{
		log << "Backup verification failed checking source problem_list.json: " << ec.message() << std::endl;
		cleanup_tmp();
		return false;
	}
	if (has_src_index)
	{
		const fs::path tmp_index = tmp / "problem_list.json";
		std::ifstream idx_in(tmp_index);
		if (idx_in.fail())
		{
			log << "Backup verification failed: missing problem_list.json in backup." << std::endl;
			cleanup_tmp();
			return false;
		}
		json parsed = json::parse(idx_in, nullptr, false);
		idx_in.close();
		if (!parsed.is_object())
		{
			log << "Backup verification failed: invalid problem_list.json in backup." << std::endl;
			cleanup_tmp();
			return false;
		}
	}

	fs::remove_all(old, ec);
	if (ec)
	{
		log << "Backup failed: cannot remove stale previous backup directory: " << ec.message() << std::endl;
		cleanup_tmp();
		return false;
	}

	bool moved_old = false;
	const bool dst_exists = fs::exists(dst, ec);
	if (ec)
	{
		log << "Backup failed checking destination directory: " << ec.message() << std::endl;
		cleanup_tmp();
		return false;
	}
	if (dst_exists)
	{
		if (!MoveFileExW(dst.c_str(), old.c_str(), 0))
		{
			log << "Backup failed: cannot move previous backup aside (err=" << GetLastError() << ")" << std::endl;
			cleanup_tmp();
			return false;
		}
		moved_old = true;
	}

	if (!MoveFileExW(tmp.c_str(), dst.c_str(), 0))
	{
		DWORD err = GetLastError();
		if (moved_old)
			MoveFileExW(old.c_str(), dst.c_str(), 0);
		cleanup_tmp();
		log << "Backup failed: cannot promote temporary backup (err=" << err << ")" << std::endl;
		return false;
	}

	if (moved_old)
	{
		std::error_code rm_old_ec;
		fs::remove_all(old, rm_old_ec);
	}

	return true;
}
