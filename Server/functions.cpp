// functions.cpp : Responder 复用函数的实现。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "functions.h"
#include <iostream>
#include <vector>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

// get_ip_list 使用 Winsock 与 IP Helper API，这里显式链接
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")

namespace
{
	bool remove_dir_w(const std::wstring& dir)
	{
		if (dir.empty())
			return false;
		std::wstring norm_dir = dir;
		if (norm_dir.back() != L'\\' && norm_dir.back() != L'/')
			norm_dir += L'\\';
		WIN32_FIND_DATAW wfd{};
		HANDLE hFind = FindFirstFileW((norm_dir + L"*").c_str(), &wfd);
		if (hFind == INVALID_HANDLE_VALUE)
			return false;
		bool all_ok = true;
		do
		{
			if (wfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			{
				if (wcscmp(wfd.cFileName, L".") != 0 && wcscmp(wfd.cFileName, L"..") != 0)
				{
					if (!remove_dir_w(norm_dir + wfd.cFileName))
						all_ok = false;
				}
			}
			else
			{
				const std::wstring child = norm_dir + wfd.cFileName;
				if (!DeleteFileW(child.c_str()))
					all_ok = false;
			}
		} while (FindNextFileW(hFind, &wfd));
		FindClose(hFind);
		if (!RemoveDirectoryW(dir.c_str()))
			all_ok = false;
		return all_ok;
	}

	bool copy_dir_w(const std::wstring& src, const std::wstring& dst)
	{
		if (src.empty() || dst.empty())
			return false;
		std::wstring norm_src = src;
		std::wstring norm_dst = dst;
		if (norm_src.back() != L'\\' && norm_src.back() != L'/')
			norm_src += L'\\';
		if (norm_dst.back() != L'\\' && norm_dst.back() != L'/')
			norm_dst += L'\\';
		if (!CreateDirectoryW(dst.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
			return false;
		WIN32_FIND_DATAW wfd{};
		HANDLE hFind = FindFirstFileW((norm_src + L"*").c_str(), &wfd);
		if (hFind == INVALID_HANDLE_VALUE)
			return false;
		bool ok = true;
		do
		{
			if (wfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			{
				if (wcscmp(wfd.cFileName, L".") != 0 && wcscmp(wfd.cFileName, L"..") != 0)
				{
					const std::wstring subDst = norm_dst + wfd.cFileName;
					if (!CreateDirectoryW(subDst.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
					{
						ok = false;
						continue;
					}
					if (!copy_dir_w(norm_src + wfd.cFileName, subDst))
						ok = false;
				}
			}
			else
			{
				if (!CopyFileW((norm_src + wfd.cFileName).c_str(), (norm_dst + wfd.cFileName).c_str(), FALSE))
					ok = false;
			}
		} while (FindNextFileW(hFind, &wfd));
		FindClose(hFind);
		return ok;
	}
} // namespace

std::wstring utf8_to_wide(const std::string& utf8)
{
	if (utf8.empty())
		return {};
	const int len = MultiByteToWideChar(
		CP_UTF8,
		MB_ERR_INVALID_CHARS,
		utf8.data(),
		static_cast<int>(utf8.size()),
		nullptr,
		0);
	if (len <= 0)
		return {};
	std::wstring wide(static_cast<size_t>(len), L'\0');
	if (MultiByteToWideChar(
		CP_UTF8,
		MB_ERR_INVALID_CHARS,
		utf8.data(),
		static_cast<int>(utf8.size()),
		wide.data(),
		len) <= 0)
		return {};
	return wide;
}

bool path_exists_utf8(const std::string& path)
{
	const std::wstring wide = utf8_to_wide(path);
	if (wide.empty())
		return false;
	return GetFileAttributesW(wide.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool file_exists_utf8(const std::string& path)
{
	const std::wstring wide = utf8_to_wide(path);
	if (wide.empty())
		return false;
	const DWORD attr = GetFileAttributesW(wide.c_str());
	return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool dir_exists_utf8(const std::string& path)
{
	const std::wstring wide = utf8_to_wide(path);
	if (wide.empty())
		return false;
	const DWORD attr = GetFileAttributesW(wide.c_str());
	return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool create_dir_utf8(const std::string& path)
{
	const std::wstring wide = utf8_to_wide(path);
	if (wide.empty())
		return false;
	return CreateDirectoryW(wide.c_str(), nullptr) != 0 || GetLastError() == ERROR_ALREADY_EXISTS;
}

bool delete_file_utf8(const std::string& path)
{
	const std::wstring wide = utf8_to_wide(path);
	if (wide.empty())
		return false;
	return DeleteFileW(wide.c_str()) != 0;
}

bool move_file_replace_utf8(const std::string& src, const std::string& dst, DWORD flags)
{
	const std::wstring wsrc = utf8_to_wide(src);
	const std::wstring wdst = utf8_to_wide(dst);
	if (wsrc.empty() || wdst.empty())
		return false;
	return MoveFileExW(wsrc.c_str(), wdst.c_str(), flags) != 0;
}

bool RemoveDir(const char* szFileDir)
{
	if (!szFileDir || szFileDir[0] == '\0')
		return false;
	return remove_dir_w(utf8_to_wide(szFileDir));
}

bool CopyDir(const char* szSrcDir, const char* szDstDir)
{
	if (!szSrcDir || szSrcDir[0] == '\0' || !szDstDir || szDstDir[0] == '\0')
		return false;
	return copy_dir_w(utf8_to_wide(szSrcDir), utf8_to_wide(szDstDir));
}

std::string get_ip_list()
{
	ULONG buf_len = 16384;
	std::vector<unsigned char> buffer(buf_len);
	ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;

	ULONG ret = ERROR_BUFFER_OVERFLOW;
	for (int attempt = 0; attempt < 3; ++attempt)
	{
		buffer.resize(buf_len);
		ret = GetAdaptersAddresses(
			AF_INET,
			flags,
			nullptr,
			reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data()),
			&buf_len);
		if (ret != ERROR_BUFFER_OVERFLOW)
			break;
	}
	if (ret != NO_ERROR)
		return "";

	std::string preferred;
	std::string fallback;
	const PIP_ADAPTER_ADDRESSES head = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data());
	for (PIP_ADAPTER_ADDRESSES adapter = head; adapter != nullptr; adapter = adapter->Next)
	{
		if (adapter->OperStatus != IfOperStatusUp || adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
			continue;

		for (PIP_ADAPTER_UNICAST_ADDRESS ua = adapter->FirstUnicastAddress; ua != nullptr; ua = ua->Next)
		{
			if (!ua->Address.lpSockaddr || ua->Address.lpSockaddr->sa_family != AF_INET)
				continue;

			const auto* sa = reinterpret_cast<const sockaddr_in*>(ua->Address.lpSockaddr);
			const uint32_t host_ip = ntohl(sa->sin_addr.s_addr);
			if ((host_ip >> 24) == 127 || host_ip == 0)
				continue;

			char ip_str[INET_ADDRSTRLEN] = { 0 };
			if (!inet_ntop(AF_INET, &sa->sin_addr, ip_str, sizeof(ip_str)))
				continue;

			if ((host_ip & 0xFFFF0000u) == 0xA9FE0000u)
			{
				fallback += ip_str;
				fallback += "\n";
			}
			else
			{
				preferred += ip_str;
				preferred += "\n";
			}
		}
	}

	return !preferred.empty() ? preferred : fallback;
}