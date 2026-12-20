// ai_client.cpp : AI 配置加载与 WinHTTP OpenAI-Compatible 客户端实现。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "ai_client.h"
#include "encoding.h"
#include "json.hpp"

#include <Windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

#ifndef NT_SUCCESS
#define NT_SUCCESS(Status) ((static_cast<NTSTATUS>(Status)) >= 0)
#endif

namespace ai
{
	namespace
	{
		using json = nlohmann::json;

		constexpr size_t kMaxResponseBytes = 8u * 1024u * 1024u;
		constexpr size_t kMaxErrorSnippetBytes = 160u;
		constexpr int kMaxRetries = 2;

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

		std::string to_lower_ascii(std::string s)
		{
			for (char& ch : s)
				ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			return s;
		}

		std::string truncate_utf8_safe(const std::string& s, size_t max_bytes)
		{
			if (s.size() <= max_bytes)
				return s;
			size_t cut = max_bytes;
			while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0u) == 0x80u)
				--cut;
			return s.substr(0, cut) + "...";
		}

		std::string sanitize_single_line(const std::string& s)
		{
			std::string out;
			out.reserve(s.size());
			for (unsigned char ch : s)
			{
				if (ch == '\r' || ch == '\n' || ch == '\t')
					out.push_back(' ');
				else if (ch >= 0x20u || ch >= 0x80u)
					out.push_back(static_cast<char>(ch));
			}
			return trim_ascii(out);
		}

		std::wstring utf8_to_wide_local(const std::string& utf8)
		{
			if (utf8.empty())
				return {};
			const int len = MultiByteToWideChar(
				CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
			if (len <= 0)
				return std::wstring(utf8.begin(), utf8.end());
			std::wstring wide(static_cast<size_t>(len), L'\0');
			MultiByteToWideChar(
				CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), wide.data(), len);
			return wide;
		}

		std::string wide_to_utf8_local(const std::wstring& wide)
		{
			if (wide.empty())
				return {};
			const int len = WideCharToMultiByte(
				CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
			if (len <= 0)
				return {};
			std::string utf8(static_cast<size_t>(len), '\0');
			WideCharToMultiByte(
				CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), len, nullptr, nullptr);
			return utf8;
		}

		std::string read_env_utf8(const wchar_t* name)
		{
			const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
			if (needed == 0)
				return {};
			std::wstring buf(needed, L'\0');
			const DWORD written = GetEnvironmentVariableW(name, buf.data(), needed);
			if (written == 0 || written >= needed)
				return {};
			buf.resize(written);
			return trim_ascii(wide_to_utf8_local(buf));
		}

		struct ScopedWinHttpHandle
		{
			HINTERNET handle = nullptr;
			ScopedWinHttpHandle() = default;
			explicit ScopedWinHttpHandle(HINTERNET h) : handle(h) {}
			~ScopedWinHttpHandle()
			{
				if (handle)
					WinHttpCloseHandle(handle);
			}
			void close()
			{
				if (handle)
				{
					WinHttpCloseHandle(handle);
					handle = nullptr;
				}
			}
			ScopedWinHttpHandle(const ScopedWinHttpHandle&) = delete;
			ScopedWinHttpHandle& operator=(const ScopedWinHttpHandle&) = delete;
			explicit operator bool() const { return handle != nullptr; }
		};

		struct AsyncRequestContext
		{
			HANDLE step_event = nullptr;
			HANDLE closed_event = nullptr;
			std::mutex mtx;
			DWORD async_error = 0;
			DWORD data_bytes = 0;
			bool step_done = false;
			bool closing = false;

			AsyncRequestContext()
			{
				step_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
				closed_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
			}
			~AsyncRequestContext()
			{
				if (step_event) CloseHandle(step_event);
				if (closed_event) CloseHandle(closed_event);
			}
			AsyncRequestContext(const AsyncRequestContext&) = delete;
			AsyncRequestContext& operator=(const AsyncRequestContext&) = delete;

			void reset_step()
			{
				std::lock_guard<std::mutex> lk(mtx);
				async_error = 0;
				data_bytes = 0;
				step_done = false;
				if (step_event)
					ResetEvent(step_event);
			}
		};

		void CALLBACK WinHttpAsyncCallback(
			HINTERNET,
			DWORD_PTR dwContext,
			DWORD dwInternetStatus,
			LPVOID lpvStatusInformation,
			DWORD dwStatusInformationLength)
		{
			auto* holder = reinterpret_cast<std::shared_ptr<AsyncRequestContext>*>(dwContext);
			if (!holder || !(*holder))
				return;
			std::shared_ptr<AsyncRequestContext> ctx = *holder;

			if (dwInternetStatus == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING)
			{
				if (ctx->closed_event)
					SetEvent(ctx->closed_event);
				delete holder;
				return;
			}

			bool signal = false;
			DWORD err = 0;
			DWORD bytes = 0;
			switch (dwInternetStatus)
			{
			case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
			case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
				signal = true;
				break;
			case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE:
				signal = true;
				if (lpvStatusInformation && dwStatusInformationLength >= sizeof(DWORD))
					bytes = *static_cast<const DWORD*>(lpvStatusInformation);
				break;
			case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
				signal = true;
				bytes = dwStatusInformationLength;
				break;
			case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
				signal = true;
				if (lpvStatusInformation && dwStatusInformationLength >= sizeof(WINHTTP_ASYNC_RESULT))
					err = static_cast<const WINHTTP_ASYNC_RESULT*>(lpvStatusInformation)->dwError;
				else
					err = ERROR_WINHTTP_OPERATION_CANCELLED;
				break;
			default:
				break;
			}

			if (signal)
			{
				std::lock_guard<std::mutex> lk(ctx->mtx);
				ctx->async_error = err;
				ctx->data_bytes = bytes;
				ctx->step_done = true;
				if (ctx->step_event)
					SetEvent(ctx->step_event);
			}
		}

		bool sleep_cancellable(
			int total_ms,
			const std::atomic<bool>* cancel_flag,
			std::chrono::steady_clock::time_point deadline)
		{
			int remaining = total_ms;
			while (remaining > 0)
			{
				if (cancel_flag && cancel_flag->load(std::memory_order_acquire))
					return false;
				if (std::chrono::steady_clock::now() >= deadline)
					return false;
				const int step = (std::min)(remaining, 50);
				std::this_thread::sleep_for(std::chrono::milliseconds(step));
				remaining -= step;
			}
			return !(cancel_flag && cancel_flag->load(std::memory_order_acquire))
				&& std::chrono::steady_clock::now() < deadline;
		}

		bool is_retryable_winhttp_error(DWORD err)
		{
			switch (err)
			{
			case ERROR_WINHTTP_TIMEOUT:
			case ERROR_WINHTTP_CANNOT_CONNECT:
			case ERROR_WINHTTP_CONNECTION_ERROR:
			case ERROR_WINHTTP_RESEND_REQUEST:
				return true;
			default:
				return false;
			}
		}

		bool is_retryable_http_status(int status)
		{
			return status == 429 || status == 500 || status == 502 || status == 503 || status == 504;
		}

		std::string format_winhttp_error_message(DWORD err, int timeout_ms)
		{
			if (err == ERROR_WINHTTP_TIMEOUT)
				return "请求超时（timeout_ms=" + std::to_string(timeout_ms) + "）";
			if (err == ERROR_WINHTTP_OPERATION_CANCELLED)
				return "请求已取消";
			if (err == ERROR_WINHTTP_NAME_NOT_RESOLVED)
				return "无法解析 AI 服务域名，请检查网络连接或 endpoint 配置";
			if (err == ERROR_WINHTTP_CANNOT_CONNECT || err == ERROR_WINHTTP_CONNECTION_ERROR)
				return "无法连接到 AI 服务（错误码 " + std::to_string(err) + "），请检查网络或服务地址";
			if (err == ERROR_WINHTTP_SECURE_FAILURE)
				return "HTTPS TLS 握手或证书校验失败（错误码 " + std::to_string(err) + "）";
			return "网络请求失败（WinHTTP 错误码 " + std::to_string(err) + "）";
		}

		std::string extract_error_snippet(const std::string& body)
		{
			json j = json::parse(body, nullptr, false);
			if (!j.is_object())
				return {};

			std::string msg;
			if (j.contains("error"))
			{
				if (j["error"].is_object())
				{
					const auto& err_obj = j["error"];
					if (err_obj.contains("code") && err_obj["code"].is_string())
						msg = err_obj["code"].get<std::string>();
					else if (err_obj.contains("type") && err_obj["type"].is_string())
						msg = err_obj["type"].get<std::string>();
					if (err_obj.contains("message") && err_obj["message"].is_string())
					{
						const std::string m = err_obj["message"].get<std::string>();
						if (!m.empty())
							msg = msg.empty() ? m : (msg + ": " + m);
					}
				}
				else if (j["error"].is_string())
				{
					msg = j["error"].get<std::string>();
				}
			}
			else if (j.contains("message") && j["message"].is_string())
			{
				msg = j["message"].get<std::string>();
			}

			msg = redact_secrets(sanitize_single_line(msg));
			return truncate_utf8_safe(msg, kMaxErrorSnippetBytes);
		}

		AiChatResult perform_single_request(
			const AiConfig& cfg,
			const std::string& endpoint_url,
			const std::string& payload_json,
			bool loopback,
			const std::atomic<bool>* cancel_flag,
			std::chrono::steady_clock::time_point deadline)
		{
			AiChatResult res;
			if (cancel_flag && cancel_flag->load(std::memory_order_acquire))
			{
				res.cancelled = true;
				res.error = "操作已取消";
				return res;
			}
			const auto now = std::chrono::steady_clock::now();
			if (now >= deadline)
			{
				res.timed_out = true;
				res.error = "请求超时（已达到总超时上限）";
				return res;
			}

			const std::wstring wurl = utf8_to_wide_local(endpoint_url);
			URL_COMPONENTSW uc{};
			uc.dwStructSize = sizeof(uc);
			uc.dwHostNameLength = static_cast<DWORD>(-1);
			uc.dwUrlPathLength = static_cast<DWORD>(-1);
			uc.dwExtraInfoLength = static_cast<DWORD>(-1);

			if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)
				|| !uc.lpszHostName || uc.dwHostNameLength == 0)
			{
				res.error = "无效的 AI endpoint 地址";
				return res;
			}
			if (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS)
			{
				res.error = "不支持的 AI endpoint 协议（仅支持 http:// 与 https://）";
				return res;
			}

			const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
			std::wstring path_and_query;
			if (uc.lpszUrlPath && uc.dwUrlPathLength > 0)
				path_and_query.assign(uc.lpszUrlPath, uc.dwUrlPathLength);
			else
				path_and_query = L"/";
			if (uc.lpszExtraInfo && uc.dwExtraInfoLength > 0)
				path_and_query.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);

			const DWORD access_type = loopback ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
			ScopedWinHttpHandle session(WinHttpOpen(
				L"Responder-AI-Review/1.0",
				access_type,
				WINHTTP_NO_PROXY_NAME,
				WINHTTP_NO_PROXY_BYPASS,
				WINHTTP_FLAG_ASYNC));
			if (!session && !loopback && GetLastError() == ERROR_INVALID_PARAMETER)
			{
				session.handle = WinHttpOpen(
					L"Responder-AI-Review/1.0",
					WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
					WINHTTP_NO_PROXY_NAME,
					WINHTTP_NO_PROXY_BYPASS,
					WINHTTP_FLAG_ASYNC);
			}
			if (!session)
			{
				res.error = format_winhttp_error_message(GetLastError(), cfg.timeout_ms);
				return res;
			}

			ScopedWinHttpHandle connect(WinHttpConnect(session.handle, host.c_str(), uc.nPort, 0));
			if (!connect)
			{
				res.error = format_winhttp_error_message(GetLastError(), cfg.timeout_ms);
				return res;
			}

			const DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
			ScopedWinHttpHandle request(WinHttpOpenRequest(
				connect.handle,
				L"POST",
				path_and_query.c_str(),
				nullptr,
				WINHTTP_NO_REFERER,
				WINHTTP_DEFAULT_ACCEPT_TYPES,
				flags));
			if (!request)
			{
				res.error = format_winhttp_error_message(GetLastError(), cfg.timeout_ms);
				return res;
			}

			// 严禁跟随 HTTP 重定向，防止把 Authorization Bearer Key 与题目正文转发到第三方 Host
			DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
			if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_REDIRECT_POLICY, &redirect_policy, sizeof(redirect_policy)))
			{
				res.error = "无法配置 HTTP 禁止重定向策略（WinHTTP 错误码 " + std::to_string(GetLastError()) + "）";
				return res;
			}

			const auto remaining_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
			const int step_timeout_ms = static_cast<int>((std::min<long long>)(cfg.timeout_ms, (std::max<long long>)(1000, remaining_ms)));
			const int resolve_ms = (std::min)(step_timeout_ms, 15000);
			const int connect_ms = (std::min)(step_timeout_ms, 15000);
			WinHttpSetTimeouts(request.handle, resolve_ms, connect_ms, step_timeout_ms, step_timeout_ms);

			auto ctx = std::make_shared<AsyncRequestContext>();
			if (!ctx->step_event || !ctx->closed_event)
			{
				res.error = "创建异步请求事件失败";
				return res;
			}

			// Heap-held shared_ptr keeps AsyncRequestContext alive until HANDLE_CLOSING fires,
			// eliminating any UAF even if WaitForSingleObject(closed_event, 2000) times out.
			auto* callback_holder = new std::shared_ptr<AsyncRequestContext>(ctx);
			DWORD_PTR ctx_ptr = reinterpret_cast<DWORD_PTR>(callback_holder);
			if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_CONTEXT_VALUE, &ctx_ptr, sizeof(ctx_ptr)))
			{
				delete callback_holder;
				res.error = "无法绑定 WinHTTP 异步上下文";
				return res;
			}

			if (WinHttpSetStatusCallback(
				request.handle,
				WinHttpAsyncCallback,
				WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES,
				0) == WINHTTP_INVALID_STATUS_CALLBACK)
			{
				delete callback_holder;
				res.error = "无法注册 WinHTTP 异步回调";
				return res;
			}

			struct RequestCleanupGuard
			{
				ScopedWinHttpHandle& req;
				std::shared_ptr<AsyncRequestContext>& ctx_ref;
				bool callback_attached = true;
				~RequestCleanupGuard()
				{
					if (req.handle)
					{
						req.close();
						if (callback_attached && ctx_ref && ctx_ref->closed_event)
							WaitForSingleObject(ctx_ref->closed_event, 2000);
					}
				}
			} req_guard{ request, ctx, true };

			auto wait_for_async_step = [&](DWORD& out_bytes, DWORD& out_err) -> bool {
				for (;;)
				{
					if (cancel_flag && cancel_flag->load(std::memory_order_acquire))
					{
						res.cancelled = true;
						res.error = "操作已取消";
						request.close();
						WaitForSingleObject(ctx->closed_event, 2000);
						req_guard.callback_attached = false;
						return false;
					}
					if (std::chrono::steady_clock::now() >= deadline)
					{
						res.timed_out = true;
						res.error = "请求超时（timeout_ms=" + std::to_string(cfg.timeout_ms) + "）";
						request.close();
						WaitForSingleObject(ctx->closed_event, 2000);
						req_guard.callback_attached = false;
						return false;
					}
					const DWORD wait_rc = WaitForSingleObject(ctx->step_event, 50);
					if (wait_rc == WAIT_OBJECT_0)
					{
						std::lock_guard<std::mutex> lk(ctx->mtx);
						out_bytes = ctx->data_bytes;
						out_err = ctx->async_error;
						return true;
					}
					if (wait_rc != WAIT_TIMEOUT)
					{
						res.error = "等待异步网络事件失败";
						return false;
					}
				}
			};

			std::wstring headers = L"Content-Type: application/json; charset=utf-8\r\nAccept: application/json\r\n";
			if (!cfg.api_key.empty())
			{
				std::string clean_key;
				clean_key.reserve(cfg.api_key.size());
				for (char ch : cfg.api_key)
				{
					if (ch != '\r' && ch != '\n')
						clean_key.push_back(ch);
				}
				if (!clean_key.empty())
					headers += L"Authorization: Bearer " + utf8_to_wide_local(clean_key) + L"\r\n";
			}

			if (payload_json.size() > static_cast<size_t>((std::numeric_limits<DWORD>::max)()))
			{
				res.error = "请求体过大，无法发送";
				return res;
			}

			const DWORD body_len = static_cast<DWORD>(payload_json.size());
			ctx->reset_step();
			if (!WinHttpSendRequest(
				request.handle,
				headers.c_str(),
				static_cast<DWORD>(headers.size()),
				const_cast<char*>(payload_json.data()),
				body_len,
				body_len,
				ctx_ptr))
			{
				const DWORD err = GetLastError();
				res.timed_out = (err == ERROR_WINHTTP_TIMEOUT);
				res.error = format_winhttp_error_message(err, cfg.timeout_ms);
				return res;
			}

			DWORD step_bytes = 0, step_err = 0;
			if (!wait_for_async_step(step_bytes, step_err))
				return res;
			if (step_err != 0)
			{
				res.timed_out = (step_err == ERROR_WINHTTP_TIMEOUT);
				res.error = format_winhttp_error_message(step_err, cfg.timeout_ms);
				return res;
			}

			ctx->reset_step();
			if (!WinHttpReceiveResponse(request.handle, nullptr))
			{
				const DWORD err = GetLastError();
				res.timed_out = (err == ERROR_WINHTTP_TIMEOUT);
				res.error = format_winhttp_error_message(err, cfg.timeout_ms);
				return res;
			}
			if (!wait_for_async_step(step_bytes, step_err))
				return res;
			if (step_err != 0)
			{
				res.timed_out = (step_err == ERROR_WINHTTP_TIMEOUT);
				res.error = format_winhttp_error_message(step_err, cfg.timeout_ms);
				return res;
			}

			DWORD status_code = 0;
			DWORD status_size = sizeof(status_code);
			if (WinHttpQueryHeaders(
				request.handle,
				WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
				WINHTTP_HEADER_NAME_BY_INDEX,
				&status_code,
				&status_size,
				WINHTTP_NO_HEADER_INDEX))
			{
				res.http_status = static_cast<int>(status_code);
			}

			if (res.http_status >= 300 && res.http_status < 400)
			{
				res.error = "AI 接口返回重定向（HTTP " + std::to_string(res.http_status) + "），为防止 API Key 与题库内容泄漏已拒绝跟随重定向";
				return res;
			}

			std::string raw_body;
			for (;;)
			{
				ctx->reset_step();
				if (!WinHttpQueryDataAvailable(request.handle, nullptr))
				{
					const DWORD err = GetLastError();
					res.timed_out = (err == ERROR_WINHTTP_TIMEOUT);
					res.error = format_winhttp_error_message(err, cfg.timeout_ms);
					return res;
				}
				DWORD avail = 0;
				if (!wait_for_async_step(avail, step_err))
					return res;
				if (step_err != 0)
				{
					res.timed_out = (step_err == ERROR_WINHTTP_TIMEOUT);
					res.error = format_winhttp_error_message(step_err, cfg.timeout_ms);
					return res;
				}
				if (avail == 0)
					break;
				if (raw_body.size() + static_cast<size_t>(avail) > kMaxResponseBytes)
				{
					res.error = "AI 接口响应体积超过限制（8 MB）";
					return res;
				}

				const size_t prev_size = raw_body.size();
				raw_body.resize(prev_size + static_cast<size_t>(avail));
				ctx->reset_step();
				if (!WinHttpReadData(request.handle, raw_body.data() + prev_size, avail, nullptr))
				{
					const DWORD err = GetLastError();
					res.timed_out = (err == ERROR_WINHTTP_TIMEOUT);
					res.error = format_winhttp_error_message(err, cfg.timeout_ms);
					return res;
				}
				DWORD read_bytes = 0;
				if (!wait_for_async_step(read_bytes, step_err))
					return res;
				if (step_err != 0)
				{
					res.timed_out = (step_err == ERROR_WINHTTP_TIMEOUT);
					res.error = format_winhttp_error_message(step_err, cfg.timeout_ms);
					return res;
				}
				raw_body.resize(prev_size + static_cast<size_t>(read_bytes));
			}

			if (res.http_status < 200 || res.http_status >= 300)
			{
				const std::string snippet = extract_error_snippet(raw_body);
				if (res.http_status == 401 || res.http_status == 403)
				{
					res.error = "接口鉴权失败（HTTP " + std::to_string(res.http_status) + "），请检查 API Key 或环境变量 RESPONDER_AI_KEY";
				}
				else if (res.http_status == 429)
				{
					res.error = "接口触发限流（HTTP 429）" + (snippet.empty() ? std::string() : (": " + snippet));
				}
				else
				{
					res.error = "接口返回错误 HTTP " + std::to_string(res.http_status)
						+ (snippet.empty() ? std::string() : (": " + snippet));
				}
				return res;
			}

			json parsed = json::parse(raw_body, nullptr, false);
			if (!parsed.is_object()
				|| !parsed.contains("choices") || !parsed["choices"].is_array() || parsed["choices"].empty()
				|| !parsed["choices"][0].is_object()
				|| !parsed["choices"][0].contains("message") || !parsed["choices"][0]["message"].is_object()
				|| !parsed["choices"][0]["message"].contains("content") || !parsed["choices"][0]["message"]["content"].is_string())
			{
				res.error = "AI 返回格式异常，缺少 choices[0].message.content";
				return res;
			}

			res.ok = true;
			res.content = parsed["choices"][0]["message"]["content"].get<std::string>();
			return res;
		}
	} // namespace

	std::string redact_secrets(const std::string& text)
	{
		std::string out = text;
		auto mask_prefix = [&](const std::string& prefix, bool keep_prefix) {
			size_t pos = 0;
			while (pos < out.size())
			{
				size_t hit = std::string::npos;
				for (size_t i = pos; i + prefix.size() <= out.size(); ++i)
				{
					bool eq = true;
					for (size_t k = 0; k < prefix.size(); ++k)
					{
						if (std::tolower(static_cast<unsigned char>(out[i + k])) !=
							std::tolower(static_cast<unsigned char>(prefix[k])))
						{
							eq = false;
							break;
						}
					}
					if (eq)
					{
						hit = i;
						break;
					}
				}
				if (hit == std::string::npos)
					break;
				size_t tok_start = hit + prefix.size();
				size_t tok_end = tok_start;
				while (tok_end < out.size())
				{
					const unsigned char ch = static_cast<unsigned char>(out[tok_end]);
					if (ch <= 0x20u || ch == '"' || ch == '\'' || ch == ',' || ch == ';' || ch == ')')
						break;
					++tok_end;
				}
				if (tok_end > tok_start + 3)
				{
					const std::string repl = (keep_prefix ? out.substr(hit, prefix.size()) : std::string()) + "***";
					out.replace(hit, tok_end - hit, repl);
					pos = hit + repl.size();
				}
				else
				{
					pos = tok_end + 1;
				}
			}
		};
		mask_prefix("Bearer ", true);
		mask_prefix("sk-", true);
		return out;
	}

	std::string normalize_chat_completions_endpoint(const std::string& raw)
	{
		std::string url = trim_ascii(raw);
		if (url.empty())
			return {};

		std::string query_part;
		const size_t qpos = url.find_first_of("?#");
		if (qpos != std::string::npos)
		{
			query_part = url.substr(qpos);
			url = url.substr(0, qpos);
		}

		while (url.size() > 1 && url.back() == '/')
			url.pop_back();

		const std::string lower = to_lower_ascii(url);
		const std::string chat_suffix = "/chat/completions";
		const std::string comp_suffix = "/completions";
		if ((lower.size() >= chat_suffix.size()
				&& lower.compare(lower.size() - chat_suffix.size(), chat_suffix.size(), chat_suffix) == 0)
			|| (lower.size() >= comp_suffix.size()
				&& lower.compare(lower.size() - comp_suffix.size(), comp_suffix.size(), comp_suffix) == 0))
		{
			return url + query_part;
		}
		return url + chat_suffix + query_part;
	}

	std::string compute_endpoint_cache_digest(const std::string& raw)
	{
		std::string norm = normalize_chat_completions_endpoint(raw);
		if (norm.empty())
			return {};

		std::string canonical;
		const std::wstring wurl = utf8_to_wide_local(norm);
		URL_COMPONENTSW uc{};
		uc.dwStructSize = sizeof(uc);
		uc.dwSchemeLength = static_cast<DWORD>(-1);
		uc.dwUserNameLength = static_cast<DWORD>(-1);
		uc.dwPasswordLength = static_cast<DWORD>(-1);
		uc.dwHostNameLength = static_cast<DWORD>(-1);
		uc.dwUrlPathLength = static_cast<DWORD>(-1);
		uc.dwExtraInfoLength = static_cast<DWORD>(-1);

		if (WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)
			&& uc.lpszHostName && uc.dwHostNameLength > 0)
		{
			const std::string scheme = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? "https"
				: (uc.nScheme == INTERNET_SCHEME_HTTP ? "http"
				: to_lower_ascii(wide_to_utf8_local(std::wstring(uc.lpszScheme, uc.dwSchemeLength))));
			std::string userinfo;
			if ((uc.lpszUserName && uc.dwUserNameLength > 0) || (uc.lpszPassword && uc.dwPasswordLength > 0))
			{
				const std::string u = (uc.lpszUserName && uc.dwUserNameLength > 0)
					? wide_to_utf8_local(std::wstring(uc.lpszUserName, uc.dwUserNameLength))
					: "";
				const std::string p = (uc.lpszPassword && uc.dwPasswordLength > 0)
					? wide_to_utf8_local(std::wstring(uc.lpszPassword, uc.dwPasswordLength))
					: "";
				userinfo = u + ":" + p + "@";
			}
			std::string host = to_lower_ascii(wide_to_utf8_local(std::wstring(uc.lpszHostName, uc.dwHostNameLength)));
			if (host.find(':') != std::string::npos && host.front() != '[')
				host = "[" + host + "]";

			std::string port_part;
			const bool is_default_port =
				(scheme == "https" && uc.nPort == INTERNET_DEFAULT_HTTPS_PORT)
				|| (scheme == "http" && uc.nPort == INTERNET_DEFAULT_HTTP_PORT)
				|| uc.nPort == 0;
			if (!is_default_port)
				port_part = ":" + std::to_string(static_cast<unsigned>(uc.nPort));

			std::string path = (uc.lpszUrlPath && uc.dwUrlPathLength > 0)
				? wide_to_utf8_local(std::wstring(uc.lpszUrlPath, uc.dwUrlPathLength))
				: "/";
			if (path.empty())
				path = "/";

			std::string query;
			if (uc.lpszExtraInfo && uc.dwExtraInfoLength > 0)
			{
				query = wide_to_utf8_local(std::wstring(uc.lpszExtraInfo, uc.dwExtraInfoLength));
				const size_t hash_pos = query.find('#');
				if (hash_pos != std::string::npos)
					query.resize(hash_pos);
			}
			canonical = scheme + "://" + userinfo + host + port_part + path + query;
		}
		else
		{
			const size_t frag_pos = norm.find('#');
			if (frag_pos != std::string::npos)
				norm.resize(frag_pos);
			canonical = std::move(norm);
		}

		const std::string preimage = "ep_v1|" + canonical;
		BCRYPT_ALG_HANDLE hAlg = nullptr;
		BCRYPT_HASH_HANDLE hHash = nullptr;
		std::array<unsigned char, 32> digest{};
		bool ok = false;

		if (NT_SUCCESS(BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0))
			&& NT_SUCCESS(BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0))
			&& NT_SUCCESS(BCryptHashData(
				hHash,
				reinterpret_cast<PUCHAR>(const_cast<char*>(preimage.data())),
				static_cast<ULONG>(preimage.size()),
				0))
			&& NT_SUCCESS(BCryptFinishHash(hHash, digest.data(), static_cast<ULONG>(digest.size()), 0)))
		{
			ok = true;
		}
		if (hHash)
			BCryptDestroyHash(hHash);
		if (hAlg)
			BCryptCloseAlgorithmProvider(hAlg, 0);
		if (!ok)
			throw std::runtime_error("BCrypt SHA-256 failed while computing endpoint cache digest");

		static constexpr char kHex[] = "0123456789abcdef";
		std::string hex;
		hex.reserve(64);
		for (unsigned char b : digest)
		{
			hex.push_back(kHex[(b >> 4) & 0x0Fu]);
			hex.push_back(kHex[b & 0x0Fu]);
		}
		return hex;
	}

	bool is_loopback_endpoint(const std::string& url)
	{
		const std::wstring wurl = utf8_to_wide_local(trim_ascii(url));
		if (wurl.empty())
			return false;
		URL_COMPONENTSW uc{};
		uc.dwStructSize = sizeof(uc);
		uc.dwHostNameLength = static_cast<DWORD>(-1);
		if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)
			|| !uc.lpszHostName || uc.dwHostNameLength == 0)
		{
			return false;
		}
		const std::string host = to_lower_ascii(wide_to_utf8_local(std::wstring(uc.lpszHostName, uc.dwHostNameLength)));
		return host == "127.0.0.1" || host == "localhost" || host == "::1" || host == "[::1]";
	}

	std::string extract_json_from_llm_text(const std::string& raw)
	{
		std::string s = trim_ascii(raw);
		if (s.empty())
			return {};

		if (s.rfind("```", 0) == 0)
		{
			const size_t first_nl = s.find('\n');
			if (first_nl != std::string::npos)
			{
				s = s.substr(first_nl + 1);
				const size_t close_fence = s.rfind("```");
				if (close_fence != std::string::npos)
					s = s.substr(0, close_fence);
				s = trim_ascii(s);
			}
		}

		if (json::accept(s))
			return s;

		const size_t obj_start = s.find('{');
		const size_t obj_end = s.rfind('}');
		if (obj_start != std::string::npos && obj_end != std::string::npos && obj_end > obj_start)
		{
			const std::string candidate = s.substr(obj_start, obj_end - obj_start + 1);
			if (json::accept(candidate))
				return candidate;
		}
		return s;
	}

	AiConfig load_ai_config(const std::string& path)
	{
		AiConfig cfg;
		namespace fs = std::filesystem;
		std::error_code ec;
		const fs::path cfg_path(utf8_to_wide_local(path));
		if (!fs::exists(cfg_path, ec) || ec || !fs::is_regular_file(cfg_path, ec) || ec)
			return cfg;

		cfg.loaded_from_file = true;
		std::ifstream fin(cfg_path, std::ios::binary);
		if (!fin)
		{
			cfg.enabled = false;
			cfg.config_error = "无法读取 AI 配置文件：" + path;
			return cfg;
		}

		json j = json::parse(fin, nullptr, false);
		fin.close();
		if (!j.is_object())
		{
			cfg.enabled = false;
			cfg.config_error = "AI 配置文件格式错误（非合法 JSON 对象）：" + path;
			std::cout << "[WARN] " << cfg.config_error << std::endl;
			return cfg;
		}

		if (j.contains("enabled"))
		{
			if (!j["enabled"].is_boolean())
			{
				cfg.enabled = false;
				cfg.config_error = "AI 配置字段 enabled 必须为布尔值。";
				std::cout << "[WARN] " << cfg.config_error << std::endl;
				return cfg;
			}
			cfg.enabled = j["enabled"].get<bool>();
		}

		if (j.contains("provider") && j["provider"].is_string())
		{
			const std::string p = trim_ascii(j["provider"].get<std::string>());
			if (!p.empty())
				cfg.provider = to_lower_ascii(p);
		}
		if (j.contains("endpoint") && j["endpoint"].is_string())
		{
			const std::string ep = trim_ascii(j["endpoint"].get<std::string>());
			if (!ep.empty())
				cfg.endpoint = ep;
		}
		if (j.contains("model") && j["model"].is_string())
		{
			const std::string m = trim_ascii(j["model"].get<std::string>());
			if (!m.empty())
				cfg.model = m;
		}
		if (j.contains("api_key") && j["api_key"].is_string())
			cfg.api_key = trim_ascii(j["api_key"].get<std::string>());

		const std::string env_key = read_env_utf8(L"RESPONDER_AI_KEY");
		if (!env_key.empty())
			cfg.api_key = env_key;

		if (j.contains("batch_size") && j["batch_size"].is_number_integer())
			cfg.batch_size = std::clamp(j["batch_size"].get<int>(), 1, 100);
		if (j.contains("concurrency") && j["concurrency"].is_number_integer())
			cfg.concurrency = std::clamp(j["concurrency"].get<int>(), 1, 16);
		if (j.contains("timeout_ms") && j["timeout_ms"].is_number_integer())
			cfg.timeout_ms = std::clamp(j["timeout_ms"].get<int>(), 1000, 600000);
		cfg.exact_endpoint = j.contains("exact_endpoint") && j["exact_endpoint"] == true;
		if (j.contains("send_content") && j["send_content"].is_boolean())
			cfg.send_content = j["send_content"].get<bool>();
		if (j.contains("allow_insecure_http") && j["allow_insecure_http"].is_boolean())
			cfg.allow_insecure_http = j["allow_insecure_http"].get<bool>();

		const bool remote_mode = cfg.enabled
			&& cfg.provider != "local-only" && cfg.provider != "local" && cfg.provider != "none";
		if (remote_mode && !cfg.endpoint.empty())
		{
			const std::string norm_ep = normalize_chat_completions_endpoint(cfg.endpoint);
			const std::string lower_ep = to_lower_ascii(norm_ep);
			if (lower_ep.rfind("http://", 0) == 0 && !is_loopback_endpoint(norm_ep) && !cfg.allow_insecure_http)
			{
				cfg.config_error = "出于安全考虑，禁止向非本机明文 http:// 端点发送 API Key 与题库内容；请改用 https://，或在确认网络环境可信后设置 allow_insecure_http=true";
			}
		}

		return cfg;
	}

	AiChatResult call_openai_compatible_chat(
		const AiConfig& cfg,
		const std::string& system_prompt,
		const std::string& user_prompt,
		const std::atomic<bool>* cancel_flag)
	{
		AiChatResult result;
		if (!cfg.enabled)
		{
			result.error = "AI 审查功能未启用";
			return result;
		}
		if (cfg.provider == "local-only" || cfg.provider == "local" || cfg.provider == "none")
		{
			result.error = "当前配置为仅本地预筛模式（provider=" + cfg.provider + "）";
			return result;
		}
		const std::string endpoint_url = cfg.exact_endpoint ? cfg.endpoint : normalize_chat_completions_endpoint(cfg.endpoint);
		if (endpoint_url.empty())
		{
			result.error = "未配置 AI endpoint";
			return result;
		}
		if (cfg.model.empty())
		{
			result.error = "未配置 AI model";
			return result;
		}

		const bool loopback = is_loopback_endpoint(endpoint_url);
		const std::string lower_ep = to_lower_ascii(endpoint_url);
		const bool is_http = lower_ep.rfind("http://", 0) == 0;
		const bool is_https = lower_ep.rfind("https://", 0) == 0;
		if (is_http && !loopback && !cfg.allow_insecure_http)
		{
			result.error = "出于安全考虑，禁止向非本机明文 http:// 端点发送 API Key 与题库内容；请改用 https://，或在确认网络环境可信后设置 allow_insecure_http=true";
			return result;
		}
		if (cfg.api_key.empty() && !loopback && is_https)
		{
			result.error = "未配置 API Key（请在 data/ai.json 设置 api_key 或设置环境变量 RESPONDER_AI_KEY）";
			return result;
		}

		auto build_payload = [&](bool with_response_format) -> std::string {
			json req_json = {
				{ "model", cfg.model },
				{ "temperature", 0.1 },
				{ "messages", json::array({
					{ { "role", "system" }, { "content", system_prompt } },
					{ { "role", "user" }, { "content", user_prompt } }
				}) }
			};
			if (with_response_format)
				req_json["response_format"] = { { "type", "json_object" } };
			return req_json.dump();
		};

		const long long total_budget_ms = (std::min<long long>)(
			static_cast<long long>(cfg.timeout_ms) * 2LL + 5000LL, 600000LL);
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(total_budget_ms);

		bool use_response_format = true;
		for (int attempt = 0; attempt <= kMaxRetries; ++attempt)
		{
			if (attempt > 0)
			{
				const int backoff_ms = (attempt == 1) ? 500 : 1500;
				if (!sleep_cancellable(backoff_ms, cancel_flag, deadline))
				{
					result.cancelled = (cancel_flag && cancel_flag->load(std::memory_order_acquire));
					result.timed_out = !result.cancelled;
					result.error = result.cancelled ? "操作已取消" : ("请求超时（已达到总超时上限）");
					return result;
				}
			}

			result = perform_single_request(
				cfg, endpoint_url, build_payload(use_response_format), loopback, cancel_flag, deadline);
			if (result.ok || result.cancelled)
				return result;

			// Never retry 3xx redirects or auth errors
			if (result.http_status >= 300 && result.http_status < 400)
				return result;

			if (result.http_status == 400 && use_response_format
				&& to_lower_ascii(result.error).find("response_format") != std::string::npos)
			{
				use_response_format = false;
				result = perform_single_request(
					cfg, endpoint_url, build_payload(false), loopback, cancel_flag, deadline);
				if (result.ok || result.cancelled)
					return result;
			}

			const bool should_retry = (result.http_status > 0)
				? is_retryable_http_status(result.http_status)
				: (result.timed_out || result.error.find("错误码 12002") != std::string::npos
					|| result.error.find("错误码 12029") != std::string::npos
					|| result.error.find("错误码 12030") != std::string::npos);
			if (!should_retry || std::chrono::steady_clock::now() >= deadline)
				return result;
		}

		return result;
	}
}
