// build_updater.cpp : 预构建工具，递增并原子更新 build.h 中的构建号。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include <Windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace
{
	std::filesystem::path get_exe_dir()
	{
		std::wstring buf(32768, L'\0');
		const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
		if (len == 0 || len >= buf.size())
			return {};
		buf.resize(len);
		std::error_code ec;
		const std::filesystem::path canonical = std::filesystem::weakly_canonical(std::filesystem::path(buf), ec);
		return (ec ? std::filesystem::path(buf) : canonical).parent_path();
	}
}

int main(int argc, char** argv)
{
	std::filesystem::path target_dir = get_exe_dir();
	for (int i = 1; i + 1 < argc; ++i)
	{
		if (std::string(argv[i]) == "--dir")
		{
			target_dir = std::filesystem::path(argv[i + 1]);
			break;
		}
	}
	if (target_dir.empty())
	{
		std::cerr << "[build_updater] Failed to locate target directory." << std::endl;
		return 1;
	}

	const std::filesystem::path build_header = target_dir / L"build.h";
	const std::filesystem::path temp_header = target_dir / L"build.h.tmp";

	std::ifstream fin(build_header, std::ios::binary);
	if (!fin.is_open())
	{
		std::cerr << "[build_updater] Failed to open build.h for reading." << std::endl;
		return 1;
	}

	std::string directive;
	std::string macro_name;
	int build = 0;
	while (fin >> directive)
	{
		if (directive == "#define" && (fin >> macro_name))
		{
			if (macro_name == "PROGRAM_BUILD" && (fin >> build))
				break;
		}
	}
	fin.close();

	if (macro_name != "PROGRAM_BUILD" || build <= 0)
	{
		std::cerr << "[build_updater] Failed to parse PROGRAM_BUILD in build.h; leaving file unchanged." << std::endl;
		return 1;
	}

	const int next_build = build + 1;
	try
	{
		std::ofstream fout;
		fout.exceptions(std::ios::badbit | std::ios::failbit);
		fout.open(temp_header, std::ios::binary | std::ios::trunc);
		fout << "// Build " << next_build << "\n"
			<< "// build.h : 定义程序Build信息\n\n"
			<< "// 版权声明：\n"
			<< "// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.\n\n"
			<< "#ifndef _RES_BUILD_\n"
			<< "#define _RES_BUILD_\n\n"
			<< "#define PROGRAM_BUILD " << next_build << "\n"
			<< "#define PROGRAM_BUILD_S \"" << next_build << "\"\n\n"
			<< "#endif\n";
		fout.close();

		if (!MoveFileExW(temp_header.c_str(), build_header.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
		{
			DeleteFileW(temp_header.c_str());
			std::cerr << "[build_updater] Failed to replace build.h (err=" << GetLastError() << ")." << std::endl;
			return 1;
		}
	}
	catch (const std::exception& e)
	{
		DeleteFileW(temp_header.c_str());
		std::cerr << "[build_updater] Write error: " << e.what() << std::endl;
		return 1;
	}

	return 0;
}
