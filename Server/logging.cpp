// logging.cpp : 全局日志的实现。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "logging.h"
#include <Windows.h>
#include <cstdio>
#include <deque>
#include <iostream>
#include <fstream>
#include <ctime>

namespace
{
	constexpr size_t kMaxRetainedLogLines = 2000;
	constexpr unsigned long long kDefaultMaxLogFileBytes = 10ULL * 1024ULL * 1024ULL;
	constexpr int kMaxRotatedLogFiles = 3;
	unsigned long long g_max_log_file_bytes = kDefaultMaxLogFileBytes;
	unsigned long long g_current_log_bytes = 0;

	std::string sanitize_log_line(const std::string& line)
	{
		std::string out;
		out.reserve(line.size());
		for (size_t i = 0; i < line.size(); ++i)
		{
			const char ch = line[i];
			if (ch == '\r')
			{
				if (i + 1 < line.size() && line[i + 1] == '\n')
					++i;
				out.push_back(' ');
			}
			else if (ch == '\n')
			{
				out.push_back(' ');
			}
			else
			{
				out.push_back(ch);
			}
		}
		return out;
	}

	std::string format_log_timestamp()
	{
		const std::time_t now = std::time(nullptr);
		std::tm local_tm{};
		char buf[32] = {};
		if (localtime_s(&local_tm, &now) == 0 &&
			std::snprintf(buf, sizeof(buf), "[%04d-%02d-%02d %02d:%02d:%02d] ",
				local_tm.tm_year + 1900,
				local_tm.tm_mon + 1,
				local_tm.tm_mday,
				local_tm.tm_hour,
				local_tm.tm_min,
				local_tm.tm_sec) > 0)
		{
			return std::string(buf);
		}
		return "[0000-00-00 00:00:00] ";
	}

	unsigned long long query_file_size_w(const wchar_t* path)
	{
		WIN32_FILE_ATTRIBUTE_DATA fad{};
		if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fad))
			return 0;
		LARGE_INTEGER li{};
		li.HighPart = static_cast<LONG>(fad.nFileSizeHigh);
		li.LowPart = fad.nFileSizeLow;
		return li.QuadPart >= 0 ? static_cast<unsigned long long>(li.QuadPart) : 0;
	}

	std::mutex g_mutex;
	std::deque<std::string> g_lines;
	size_t g_read_pos = 0;
	std::ofstream g_file;
	bool g_console_echo = false;
	std::streambuf* g_prev_cout = nullptr;
	std::streambuf* g_prev_cerr = nullptr;
	bool g_redirected = false;

	void rotate_logs_unlocked()
	{
		if (g_file.is_open())
		{
			g_file.flush();
			g_file.close();
		}
		const std::wstring oldest = L"server.log." + std::to_wstring(kMaxRotatedLogFiles);
		DeleteFileW(oldest.c_str());
		for (int i = kMaxRotatedLogFiles - 1; i >= 1; --i)
		{
			const std::wstring src = L"server.log." + std::to_wstring(i);
			const std::wstring dst = L"server.log." + std::to_wstring(i + 1);
			MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING);
		}
		MoveFileExW(L"server.log", L"server.log.1", MOVEFILE_REPLACE_EXISTING);
		g_current_log_bytes = 0;
	}

	// 接管 std::cout / std::cerr 的静态缓冲实例
	LogStreamBuf g_cout_buf(false);
	LogStreamBuf g_cerr_buf(true);
}

namespace logging
{

void append(const std::string& line, bool to_stderr)
{
	const std::string clean_line = sanitize_log_line(line);
	std::lock_guard<std::mutex> lock(g_mutex);
	g_lines.push_back(clean_line);
	while (g_lines.size() > kMaxRetainedLogLines)
	{
		g_lines.pop_front();
		if (g_read_pos > 0)
			--g_read_pos;
	}
	if (g_file.is_open())
	{
		const std::string disk_line = format_log_timestamp() + clean_line;
		const unsigned long long disk_write_bytes = static_cast<unsigned long long>(disk_line.size()) + 2ULL;
		if (g_current_log_bytes > 0 && g_current_log_bytes + disk_write_bytes > g_max_log_file_bytes)
		{
			rotate_logs_unlocked();
			g_file.open(L"server.log", std::ios::out | std::ios::app);
			if (g_file.is_open())
				g_current_log_bytes = query_file_size_w(L"server.log");
		}
		if (g_file.is_open())
		{
			g_file << disk_line << std::endl;
			g_current_log_bytes += disk_write_bytes;
		}
	}
	if (g_console_echo)
	{
		FILE* out = to_stderr ? stderr : stdout;
		std::fwrite(clean_line.data(), 1, clean_line.size(), out);
		std::fputc('\n', out);
		std::fflush(out);
	}
}

void write_console_only(const std::string& line)
{
	std::lock_guard<std::mutex> lock(g_mutex);
	if (g_console_echo)
	{
		std::fwrite(line.data(), 1, line.size(), stdout);
		std::fputc('\n', stdout);
		std::fflush(stdout);
	}
}

std::vector<std::string> drain()
{
	std::lock_guard<std::mutex> lock(g_mutex);
	std::vector<std::string> out;
	for (; g_read_pos < g_lines.size(); ++g_read_pos)
		out.push_back(g_lines[g_read_pos]);
	return out;
}

std::vector<std::string> snapshot()
{
	std::lock_guard<std::mutex> lock(g_mutex);
	return std::vector<std::string>(g_lines.begin(), g_lines.end());
}

void clear()
{
	std::lock_guard<std::mutex> lock(g_mutex);
	g_lines.clear();
	g_read_pos = 0;
}

void set_max_log_file_bytes_for_test(unsigned long long bytes)
{
	std::lock_guard<std::mutex> lock(g_mutex);
	g_max_log_file_bytes = (bytes == 0) ? kDefaultMaxLogFileBytes : bytes;
}

void setup(int hide_console)
{
	std::lock_guard<std::mutex> lock(g_mutex);
	g_console_echo = (hide_console == 0);

	if (hide_console)
	{
		HWND console = GetConsoleWindow();
		if (console)
			ShowWindow(console, SW_HIDE);
	}

	if (!g_file.is_open())
	{
		g_current_log_bytes = query_file_size_w(L"server.log");
		if (g_current_log_bytes >= g_max_log_file_bytes)
			rotate_logs_unlocked();
		g_file.open(L"server.log", std::ios::out | std::ios::app);
		if (g_file.is_open())
			g_current_log_bytes = query_file_size_w(L"server.log");
	}

	if (!g_redirected)
	{
		g_prev_cout = std::cout.rdbuf(&g_cout_buf);
		g_prev_cerr = std::cerr.rdbuf(&g_cerr_buf);
		g_redirected = true;
	}
	else
	{
		std::cout.rdbuf(&g_cout_buf);
		std::cerr.rdbuf(&g_cerr_buf);
	}
	std::cerr.unsetf(std::ios::unitbuf);
}

void shutdown()
{
	if (g_redirected)
	{
		std::cout.flush();
		std::cerr.flush();
		std::cout.rdbuf(g_prev_cout);
		std::cerr.rdbuf(g_prev_cerr);
		g_redirected = false;
	}
	std::lock_guard<std::mutex> lock(g_mutex);
	if (g_file.is_open())
	{
		g_file.flush();
		g_file.close();
	}
	g_current_log_bytes = 0;
}

} // namespace logging
