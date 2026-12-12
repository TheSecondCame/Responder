// main.cpp : 程序入口。默认启动桌面管理窗口；带 --console 参数时按原命令行模式运行。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include <Windows.h>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>
#include "server_core.h"
#include "functions.h"
#include "logging.h"
#include "version.h"

// 定义在 gui_main.cpp
int RunGui();

// 把工作目录切到 exe 所在目录，使 assets\ 与 data\ 相对于 exe 定位。
static void SetupWorkingDirectory()
{
	std::wstring buf(32768, L'\0');
	const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
	if (len == 0 || len >= buf.size())
		return;
	buf.resize(len);
	const std::filesystem::path exe_dir = std::filesystem::path(buf).parent_path();
	if (!exe_dir.empty())
		SetCurrentDirectoryW(exe_dir.c_str());
}

// 优先声明「Per-Monitor v2 DPI 感知」，以便跨屏拖动或系统调整缩放后接收 WM_DPICHANGED；
// 旧系统不支持时逐级回退到 Per-Monitor / System DPI 感知。
static void EnableDpiAwareness()
{
	HMODULE user32 = GetModuleHandleW(L"user32.dll");
	if (!user32)
		return;
	typedef BOOL(WINAPI* SetCtxFn)(void*);
	auto setCtx = (SetCtxFn)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
	if (setCtx)
	{
		if (setCtx(reinterpret_cast<void*>(static_cast<INT_PTR>(-4)))) return; // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
		if (setCtx(reinterpret_cast<void*>(static_cast<INT_PTR>(-3)))) return; // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE
		setCtx(reinterpret_cast<void*>(static_cast<INT_PTR>(-2)));             // DPI_AWARENESS_CONTEXT_SYSTEM_AWARE
	}
}

static BOOL WINAPI ConsoleCtrlHandler(DWORD ctrl_type)
{
	switch (ctrl_type)
	{
	case CTRL_C_EVENT:
	case CTRL_BREAK_EVENT:
		if (!server_core::is_running())
			return FALSE;
		server_core::stop();
		return TRUE;
	case CTRL_CLOSE_EVENT:
		server_core::stop();
		return FALSE;
	default:
		return FALSE;
	}
}

// Windows 子系统进程在 --console 模式下优先附着父控制台，失败时再新建控制台并绑定未重定向的标准流。
static void SetupConsole()
{
	HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
	DWORD outType = (hOut && hOut != INVALID_HANDLE_VALUE) ? GetFileType(hOut) : FILE_TYPE_UNKNOWN;
	bool outRedirected = (outType == FILE_TYPE_DISK || outType == FILE_TYPE_PIPE);

	HANDLE hErr = GetStdHandle(STD_ERROR_HANDLE);
	DWORD errType = (hErr && hErr != INVALID_HANDLE_VALUE) ? GetFileType(hErr) : FILE_TYPE_UNKNOWN;
	bool errRedirected = (errType == FILE_TYPE_DISK || errType == FILE_TYPE_PIPE);

	HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
	DWORD inType = (hIn && hIn != INVALID_HANDLE_VALUE) ? GetFileType(hIn) : FILE_TYPE_UNKNOWN;
	bool inRedirected = (inType == FILE_TYPE_DISK || inType == FILE_TYPE_PIPE);

	if ((!outRedirected || !errRedirected || !inRedirected) && !GetConsoleWindow())
	{
		if (!AttachConsole(ATTACH_PARENT_PROCESS))
			AllocConsole();
	}

	if (outRedirected)
		SetStdHandle(STD_OUTPUT_HANDLE, hOut);
	if (errRedirected)
		SetStdHandle(STD_ERROR_HANDLE, hErr);
	if (inRedirected)
		SetStdHandle(STD_INPUT_HANDLE, hIn);

	FILE* fp = nullptr;
	if (!outRedirected)
		freopen_s(&fp, "CONOUT$", "w", stdout);
	if (!errRedirected)
		freopen_s(&fp, "CONOUT$", "w", stderr);
	if (!inRedirected)
		freopen_s(&fp, "CONIN$", "r", stdin);

	if (GetConsoleWindow())
	{
		SetConsoleOutputCP(CP_UTF8);
		SetConsoleCP(CP_UTF8);
		SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);
	}
}

static void PrintVersion()
{
	const std::string version_text = PROGRAM_FULL_VERSION_STR;
	HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
	const DWORD outType = (hOut && hOut != INVALID_HANDLE_VALUE) ? GetFileType(hOut) : FILE_TYPE_UNKNOWN;
	const bool outRedirected = (outType == FILE_TYPE_DISK || outType == FILE_TYPE_PIPE);
	const bool hasConsole = (GetConsoleWindow() != nullptr);

	if (outRedirected || outType == FILE_TYPE_CHAR || hasConsole)
	{
		if (hasConsole && !outRedirected)
			SetConsoleOutputCP(CP_UTF8);
		std::cout << version_text << std::endl;
		std::cout.flush();
		return;
	}

	if (AttachConsole(ATTACH_PARENT_PROCESS))
	{
		FILE* fp = nullptr;
		freopen_s(&fp, "CONOUT$", "w", stdout);
		SetConsoleOutputCP(CP_UTF8);
		std::cout << version_text << std::endl;
		std::cout.flush();
		return;
	}

	MessageBoxW(nullptr, utf8_to_wide(version_text).c_str(), L"Responder", MB_ICONINFORMATION | MB_OK);
}

int main(int argc, char** argv)
{
	EnableDpiAwareness();

	for (int i = 1; i < argc; ++i)
	{
		if (std::string(argv[i]) == "--version")
		{
			PrintVersion();
			return 0;
		}
	}

	SetupWorkingDirectory();

	bool console_mode = false;
	for (int i = 1; i < argc; ++i)
	{
		std::string a = argv[i];
		if (a == "--console" || a == "-c")
			console_mode = true;
	}

	auto parse_port_str = [](const std::string& val, int& out_port) -> bool {
		if (val.empty())
			return false;
		for (unsigned char ch : val)
		{
			if (ch < '0' || ch > '9')
				return false;
		}
		try
		{
			size_t pos = 0;
			const int p = std::stoi(val, &pos, 10);
			if (pos != val.size() || p <= 0 || p > 65535)
				return false;
			out_port = p;
			return true;
		}
		catch (...)
		{
			return false;
		}
	};

	int requested_port = server_core::PORT;
	bool has_requested_port = false;
	std::string cli_error;
	for (int i = 1; i < argc; ++i)
	{
		const std::string a = argv[i];
		if (a == "--console" || a == "-c")
			continue;
		if (a == "--port" || a == "-p")
		{
			if (i + 1 >= argc || !parse_port_str(argv[i + 1], requested_port))
			{
				cli_error = "Invalid value for " + a + ". Expected integer port 1..65535.";
				break;
			}
			has_requested_port = true;
			++i;
		}
		else if (a.rfind("--port=", 0) == 0 || a.rfind("-p=", 0) == 0)
		{
			const size_t eq = a.find('=');
			if (!parse_port_str(a.substr(eq + 1), requested_port))
			{
				cli_error = "Invalid port specification: " + a + ". Expected integer port 1..65535.";
				break;
			}
			has_requested_port = true;
		}
	}

	if (console_mode)
		SetupConsole();

	if (!cli_error.empty())
	{
		if (console_mode)
			std::cerr << "ERROR: " << cli_error << std::endl;
		else
			MessageBoxW(nullptr, utf8_to_wide(cli_error).c_str(), L"Responder", MB_ICONERROR | MB_OK);
		return 1;
	}

	if (has_requested_port && !server_core::set_port(requested_port))
	{
		const std::string msg = "Failed to set port: " + std::to_string(requested_port);
		if (console_mode)
			std::cerr << "ERROR: " << msg << std::endl;
		else
			MessageBoxW(nullptr, utf8_to_wide(msg).c_str(), L"Responder", MB_ICONERROR | MB_OK);
		return 1;
	}

	// 接管 std::cout / std::cerr：写入 server.log，并供窗口或控制台显示。
	logging::setup(console_mode ? 0 : 1);

	server_core::initialize();

	int exit_code = 0;
	if (console_mode)
	{
		// 原命令行模式：前台运行，Ctrl+C 退出；启动失败返回非 0 退出码
		exit_code = server_core::start() ? 0 : 1;
	}
	else
	{
		// 默认：桌面管理窗口
		exit_code = RunGui();
	}

	logging::shutdown();
	return exit_code;
}
