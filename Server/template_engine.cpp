// template_engine.cpp : 轻量 HTML 模板加载与单遍占位符渲染实现。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "template_engine.h"
#include <Windows.h>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace
{
	std::mutex g_template_dir_mutex;
	std::filesystem::path g_explicit_template_dir;

	bool is_safe_template_name(const std::string& name)
	{
		if (name.empty())
			return false;
		if (name.find("..") != std::string::npos ||
			name.find('/') != std::string::npos ||
			name.find('\\') != std::string::npos)
			return false;
		return true;
	}

	std::filesystem::path get_executable_dir()
	{
		std::wstring buf(32768, L'\0');
		DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
		if (len == 0 || len >= buf.size())
			return {};
		buf.resize(len);
		std::error_code ec;
		std::filesystem::path exe_path = std::filesystem::weakly_canonical(std::filesystem::path(buf), ec);
		if (ec)
			exe_path = std::filesystem::path(buf);
		return exe_path.parent_path();
	}

	void append_ancestor_template_dirs(std::vector<std::filesystem::path>& candidates, std::filesystem::path base_dir)
	{
		namespace fs = std::filesystem;
		std::error_code ec;
		if (base_dir.empty())
			return;
		fs::path cur = fs::weakly_canonical(base_dir, ec);
		if (ec)
			cur = base_dir;
		for (int depth = 0; depth < 6 && !cur.empty(); ++depth)
		{
			candidates.push_back(cur / "assets" / "templates");
			const fs::path parent = cur.parent_path();
			if (parent == cur)
				break;
			cur = parent;
		}
	}

	std::filesystem::path resolve_template_path(const std::string& name)
	{
		namespace fs = std::filesystem;
		if (!is_safe_template_name(name))
			throw std::runtime_error("Invalid template name: " + name);

		std::vector<fs::path> candidates;
		{
			std::lock_guard<std::mutex> lock(g_template_dir_mutex);
			if (!g_explicit_template_dir.empty())
				candidates.push_back(g_explicit_template_dir);
		}

		std::error_code ec;
		append_ancestor_template_dirs(candidates, fs::current_path(ec));
		append_ancestor_template_dirs(candidates, get_executable_dir());
#ifdef RESPONDER_ASSETS_DIR
		candidates.push_back(fs::path(RESPONDER_ASSETS_DIR) / "templates");
#endif

		for (const auto& dir : candidates)
		{
			if (dir.empty())
				continue;
			const fs::path p = dir / name;
			if (fs::is_regular_file(p, ec) && !ec)
				return p;
		}
		throw std::runtime_error("Template not found: " + name);
	}

	std::string read_file_text(const std::filesystem::path& path)
	{
		std::ifstream fin(path, std::ios::binary);
		if (!fin.is_open())
			throw std::runtime_error("Failed to open template: " + path.string());
		std::ostringstream ss;
		ss << fin.rdbuf();
		return ss.str();
	}
}

void set_template_dir(const std::filesystem::path& dir)
{
	std::lock_guard<std::mutex> lock(g_template_dir_mutex);
	g_explicit_template_dir = dir;
}

std::string render_template(const std::string& name, const std::unordered_map<std::string, std::string>& vars)
{
	const std::string raw = read_file_text(resolve_template_path(name));
	if (vars.empty())
		return raw;

	std::string out;
	out.reserve(raw.size() + 256);

	size_t pos = 0;
	while (pos < raw.size())
	{
		const size_t open = raw.find("{{", pos);
		if (open == std::string::npos)
		{
			out.append(raw, pos, raw.size() - pos);
			break;
		}

		out.append(raw, pos, open - pos);
		const size_t close = raw.find("}}", open + 2);
		if (close == std::string::npos)
		{
			out.append(raw, open, raw.size() - open);
			break;
		}

		const std::string key = raw.substr(open + 2, close - (open + 2));
		const auto it = vars.find(key);
		if (it != vars.end())
		{
			out.append(it->second);
			pos = close + 2;
		}
		else
		{
			out.append("{{", 2);
			pos = open + 2;
		}
	}
	return out;
}
