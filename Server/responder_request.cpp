// responder_request.cpp : Responder 代码输出和页面注册基类的实现。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "responder_request.h"
#include "responder_template.h"
#include "template_engine.h"
#include "encoding.h"
#include <bcrypt.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#pragma comment(lib, "bcrypt.lib")

namespace
{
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

	bool contains_case_insensitive(const std::string& haystack, const std::string& needle)
	{
		auto it = std::search(
			haystack.begin(), haystack.end(),
			needle.begin(), needle.end(),
			[](unsigned char a, unsigned char b) {
				return std::tolower(a) == std::tolower(b);
			});
		return it != haystack.end();
	}

	struct ParsedAuthority
	{
		std::string host;
		int port = 0;
		bool valid = false;
	};

	bool parse_port_number(const std::string& s, int& out_port)
	{
		if (s.empty() || s.size() > 5)
			return false;
		int val = 0;
		for (char ch : s)
		{
			if (ch < '0' || ch > '9')
				return false;
			val = val * 10 + (ch - '0');
		}
		if (val < 1 || val > 65535)
			return false;
		out_port = val;
		return true;
	}

	ParsedAuthority parse_authority(const std::string& raw, int default_port)
	{
		ParsedAuthority res;
		const std::string s = to_lower_ascii(trim_ascii(raw));
		if (s.empty())
			return res;
		for (unsigned char ch : s)
		{
			if (ch <= 0x20 || ch == '/' || ch == '?' || ch == '#' || ch == '@')
				return res;
		}
		if (s.front() == '[')
		{
			const size_t close = s.find(']');
			if (close == std::string::npos || close <= 1)
				return res;
			res.host = s.substr(1, close - 1);
			if (close + 1 == s.size())
			{
				res.port = default_port;
				res.valid = true;
				return res;
			}
			if (s[close + 1] != ':')
				return res;
			if (!parse_port_number(s.substr(close + 2), res.port))
				return res;
			res.valid = true;
			return res;
		}

		const size_t colon = s.find(':');
		if (colon == std::string::npos)
		{
			res.host = s;
			res.port = default_port;
			res.valid = true;
			return res;
		}
		if (s.find(':', colon + 1) != std::string::npos)
			return res;
		if (colon == 0)
			return res;
		res.host = s.substr(0, colon);
		if (!parse_port_number(s.substr(colon + 1), res.port))
			return res;
		res.valid = true;
		return res;
	}

	bool extract_url_authority(const std::string& raw_url, bool origin_only, ParsedAuthority& out_auth, int& out_default_port)
	{
		const std::string s = trim_ascii(raw_url);
		const std::string lower = to_lower_ascii(s);
		size_t scheme_len = 0;
		int default_port = 0;
		if (lower.rfind("http://", 0) == 0)
		{
			scheme_len = 7;
			default_port = 80;
		}
		else if (lower.rfind("https://", 0) == 0)
		{
			scheme_len = 8;
			default_port = 443;
		}
		else
		{
			return false;
		}

		std::string rest = s.substr(scheme_len);
		if (origin_only)
		{
			if (rest.find_first_of("/?#") != std::string::npos)
				return false;
		}
		else
		{
			const size_t cut = rest.find_first_of("/?#");
			if (cut != std::string::npos)
				rest = rest.substr(0, cut);
		}

		out_default_port = default_port;
		out_auth = parse_authority(rest, default_port);
		return out_auth.valid;
	}

	struct SessionEntry
	{
		std::chrono::steady_clock::time_point created_at;
		std::chrono::steady_clock::time_point last_active_at;
		std::string client_ip;
	};

	struct IpFailureEntry
	{
		int consecutive_failures = 0;
		std::chrono::steady_clock::time_point last_failure_at{};
		std::chrono::steady_clock::time_point locked_until{};
	};

	constexpr size_t kMaxActiveSessions = 1024;
	constexpr size_t kMaxTrackedFailureIps = 4096;
	constexpr int kDefaultSessionTtlSeconds = 12 * 3600;
	constexpr int kDefaultSessionMaxAgeSeconds = 24 * 3600;
	constexpr int kIpFreeFailures = 3;
	constexpr int kIpBaseLockSeconds = 5;
	constexpr int kIpMaxLockSeconds = 900;
	constexpr int kIpFailureDecaySeconds = 900;
	constexpr int kGlobalFailureWindowSeconds = 600;
	constexpr int kGlobalWarnThreshold = 15;

	std::mutex g_auth_mutex;
	std::unordered_map<std::string, SessionEntry> g_sessions;
	int g_session_ttl_seconds = kDefaultSessionTtlSeconds;
	int g_session_max_age_seconds = kDefaultSessionMaxAgeSeconds;

	std::unordered_map<std::string, IpFailureEntry> g_ip_failures;
	int g_global_failures = 0;
	std::chrono::steady_clock::time_point g_global_window_start{};

	std::string normalize_ip(const std::string& client_ip)
	{
		const std::string trimmed = trim_ascii(client_ip);
		return trimmed.empty() ? "unknown" : trimmed;
	}

	void purge_expired_sessions_locked(std::chrono::steady_clock::time_point now)
	{
		const auto ttl = std::chrono::seconds(g_session_ttl_seconds);
		const auto max_age = std::chrono::seconds(g_session_max_age_seconds);
		for (auto it = g_sessions.begin(); it != g_sessions.end(); )
		{
			if ((now - it->second.last_active_at >= ttl) || (now - it->second.created_at >= max_age))
				it = g_sessions.erase(it);
			else
				++it;
		}
	}

	void decay_rate_limit_state_locked(std::chrono::steady_clock::time_point now)
	{
		if (g_global_failures > 0 && g_global_window_start != std::chrono::steady_clock::time_point{}
			&& (now - g_global_window_start >= std::chrono::seconds(kGlobalFailureWindowSeconds)))
		{
			g_global_failures = 0;
			g_global_window_start = now;
		}
		for (auto it = g_ip_failures.begin(); it != g_ip_failures.end(); )
		{
			if (now >= it->second.locked_until
				&& (now - it->second.last_failure_at >= std::chrono::seconds(kIpFailureDecaySeconds)))
			{
				it = g_ip_failures.erase(it);
			}
			else
			{
				++it;
			}
		}
	}

	int remaining_seconds_ceil(std::chrono::steady_clock::time_point now, std::chrono::steady_clock::time_point until)
	{
		if (until <= now)
			return 0;
		const auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(until - now).count();
		return static_cast<int>((diff + 999) / 1000);
	}

	// 解析 application/x-www-form-urlencoded 请求体，填充到 params。
	// 原实现只从查询字符串取参数，导致浏览器提交的表单（POST body）取不到值，
	// 这里补齐表单体解析，使 params 同时覆盖查询串与表单体两种来源。
	void parse_form_urlencoded(const httplib::Request& req, std::map<std::string, std::string>& params)
	{
		auto content_type = req.get_header_value("Content-Type");
		if (!contains_case_insensitive(content_type, "application/x-www-form-urlencoded"))
			return;

		const std::string& data = req.body;
		std::string::size_type pos = 0;
		while (pos < data.size())
		{
			std::string::size_type amp = data.find('&', pos);
			if (amp == std::string::npos)
				amp = data.size();

			std::string pair = data.substr(pos, amp - pos);
			if (!pair.empty())
			{
				std::string::size_type eq = pair.find('=');
				std::string key, value;
				if (eq == std::string::npos)
				{
					key = pair;
				}
				else
				{
					key = pair.substr(0, eq);
					value = pair.substr(eq + 1);
				}
				key = decode_uri(key, true);
				value = decode_uri(value, true);
				params[key] = value; // 覆盖同名查询串参数，表单体优先
			}
			pos = amp + 1;
		}
	}
}

request_context build_request_context(const httplib::Request& req, bool parse_urlencoded_body)
{
	request_context ctx;
	for (const auto& kv : req.params)
		ctx.params.insert(kv);
	ctx.req_form = req.form; // multipart 表单（含上传文件）；非 multipart 请求时为空
	ctx.headers = req.headers;
	ctx.remote_addr = req.remote_addr;
	ctx.session_token = get_token(req);
	if (parse_urlencoded_body)
		parse_form_urlencoded(req, ctx.params);
	return ctx;
}

http_response_data make_json_ok(const nlohmann::json& data, int status)
{
	nlohmann::json payload = {
		{ "ok", true },
		{ "error", "" },
		{ "data", data }
	};
	return { status, "application/json;charset=utf-8", payload.dump() };
}

http_response_data make_json_error(const std::string& error, int status, const nlohmann::json& data)
{
	nlohmann::json payload = {
		{ "ok", false },
		{ "error", error },
		{ "data", data }
	};
	return { status, "application/json;charset=utf-8", payload.dump() };
}

std::string generate_random_token(size_t length, std::string charset)
{
	if (length == 0 || charset.empty())
		return "";

	std::string token;
	token.reserve(length);

	const size_t charset_len = charset.size();
	if (charset_len == 1)
	{
		token.assign(length, charset[0]);
		return token;
	}

	if (charset_len <= 256)
	{
		const uint32_t limit = static_cast<uint32_t>(256 - (256 % charset_len));
		uint8_t buf[64]{};
		while (token.size() < length)
		{
			if (BCryptGenRandom(nullptr, buf, sizeof(buf), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
				throw std::runtime_error("BCryptGenRandom failed");
			for (size_t i = 0; i < sizeof(buf) && token.size() < length; ++i)
			{
				if (static_cast<uint32_t>(buf[i]) < limit)
					token += charset[buf[i] % charset_len];
			}
		}
		return token;
	}

	const uint64_t limit = (UINT64_C(1) << 32) - ((UINT64_C(1) << 32) % charset_len);
	uint32_t buf[16]{};
	while (token.size() < length)
	{
		if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(buf), sizeof(buf), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
			throw std::runtime_error("BCryptGenRandom failed");
		for (size_t i = 0; i < 16 && token.size() < length; ++i)
		{
			if (static_cast<uint64_t>(buf[i]) < limit)
				token += charset[buf[i] % charset_len];
		}
	}
	return token;
}

std::string get_cookie_value(const std::string& cookie_header, const std::string& cookie_name)
{
	if (cookie_name.empty())
		return "";

	size_t pos = 0;
	while (pos < cookie_header.size())
	{
		size_t semi = cookie_header.find(';', pos);
		if (semi == std::string::npos)
			semi = cookie_header.size();

		std::string segment = trim_ascii(cookie_header.substr(pos, semi - pos));
		if (!segment.empty())
		{
			const size_t eq = segment.find('=');
			if (eq != std::string::npos)
			{
				const std::string name = trim_ascii(segment.substr(0, eq));
				if (name == cookie_name)
				{
					const std::string value = trim_ascii(segment.substr(eq + 1));
					if (!value.empty())
						return value;
				}
			}
		}
		pos = semi + 1;
	}
	return "";
}

std::string get_token(const httplib::Request& req)
{
	const auto range = req.headers.equal_range("Cookie");
	for (auto it = range.first; it != range.second; ++it)
	{
		const std::string value = get_cookie_value(it->second, "token");
		if (!value.empty())
			return value;
	}
	return "";
}

namespace auth
{

std::string create_session(const std::string& client_ip)
{
	const std::string token = generate_random_token(48, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789");
	const auto now = std::chrono::steady_clock::now();
	std::lock_guard<std::mutex> lock(g_auth_mutex);
	purge_expired_sessions_locked(now);

	while (g_sessions.size() >= kMaxActiveSessions)
	{
		auto oldest = g_sessions.begin();
		for (auto it = g_sessions.begin(); it != g_sessions.end(); ++it)
		{
			if (it->second.last_active_at < oldest->second.last_active_at)
				oldest = it;
		}
		g_sessions.erase(oldest);
	}

	g_sessions[token] = SessionEntry{ now, now, normalize_ip(client_ip) };
	return token;
}

bool validate_session(const std::string& token)
{
	if (token.empty())
		return false;
	const auto now = std::chrono::steady_clock::now();
	std::lock_guard<std::mutex> lock(g_auth_mutex);
	purge_expired_sessions_locked(now);
	auto it = g_sessions.find(token);
	if (it == g_sessions.end())
		return false;
	it->second.last_active_at = now;
	return true;
}

bool revoke_session(const std::string& token)
{
	if (token.empty())
		return false;
	std::lock_guard<std::mutex> lock(g_auth_mutex);
	return g_sessions.erase(token) > 0;
}

void revoke_all_sessions()
{
	std::lock_guard<std::mutex> lock(g_auth_mutex);
	g_sessions.clear();
}

size_t active_session_count()
{
	const auto now = std::chrono::steady_clock::now();
	std::lock_guard<std::mutex> lock(g_auth_mutex);
	purge_expired_sessions_locked(now);
	return g_sessions.size();
}

void set_session_ttl_seconds_for_test(int seconds)
{
	std::lock_guard<std::mutex> lock(g_auth_mutex);
	g_session_ttl_seconds = (seconds > 0) ? seconds : kDefaultSessionTtlSeconds;
}

void set_session_max_age_seconds_for_test(int seconds)
{
	std::lock_guard<std::mutex> lock(g_auth_mutex);
	g_session_max_age_seconds = (seconds > 0) ? seconds : kDefaultSessionMaxAgeSeconds;
}

LoginRateLimitResult check_login_rate_limit(const std::string& client_ip)
{
	const std::string ip = normalize_ip(client_ip);
	const auto now = std::chrono::steady_clock::now();
	std::lock_guard<std::mutex> lock(g_auth_mutex);
	decay_rate_limit_state_locked(now);

	int ip_wait = 0;
	int ip_fails = 0;
	auto it = g_ip_failures.find(ip);
	if (it != g_ip_failures.end())
	{
		ip_fails = it->second.consecutive_failures;
		ip_wait = remaining_seconds_ceil(now, it->second.locked_until);
	}

	return LoginRateLimitResult{ ip_wait == 0, ip_wait, ip_fails, g_global_failures };
}

LoginRateLimitResult record_login_failure(const std::string& client_ip)
{
	const std::string ip = normalize_ip(client_ip);
	const auto now = std::chrono::steady_clock::now();
	std::lock_guard<std::mutex> lock(g_auth_mutex);
	decay_rate_limit_state_locked(now);

	if (g_ip_failures.find(ip) == g_ip_failures.end() && g_ip_failures.size() >= kMaxTrackedFailureIps)
	{
		auto oldest = g_ip_failures.begin();
		for (auto it = g_ip_failures.begin(); it != g_ip_failures.end(); ++it)
		{
			if (it->second.last_failure_at < oldest->second.last_failure_at)
				oldest = it;
		}
		g_ip_failures.erase(oldest);
	}

	auto& entry = g_ip_failures[ip];
	++entry.consecutive_failures;
	entry.last_failure_at = now;
	if (g_global_failures == 0 || g_global_window_start == std::chrono::steady_clock::time_point{})
		g_global_window_start = now;
	++g_global_failures;

	if (entry.consecutive_failures > kIpFreeFailures)
	{
		const int shift = (std::min)(entry.consecutive_failures - kIpFreeFailures - 1, 10);
		const int lock_secs = (std::min)(kIpMaxLockSeconds, kIpBaseLockSeconds * (1 << shift));
		const auto candidate = now + std::chrono::seconds(lock_secs);
		if (candidate > entry.locked_until)
			entry.locked_until = candidate;
	}

	const int wait_secs = remaining_seconds_ceil(now, entry.locked_until);
	if (g_global_failures >= kGlobalWarnThreshold && (g_global_failures == kGlobalWarnThreshold || g_global_failures % 10 == 0))
	{
		std::cout << "[Auth] [WARN] High login failure volume in 10m window ("
			<< g_global_failures << " failures; per-IP backoff active)" << std::endl;
	}

	return LoginRateLimitResult{ wait_secs == 0, wait_secs, entry.consecutive_failures, g_global_failures };
}

void record_login_success(const std::string& client_ip)
{
	const std::string ip = normalize_ip(client_ip);
	std::lock_guard<std::mutex> lock(g_auth_mutex);
	g_ip_failures.erase(ip);
}

void reset_login_rate_limit()
{
	std::lock_guard<std::mutex> lock(g_auth_mutex);
	g_ip_failures.clear();
	g_global_failures = 0;
	g_global_window_start = std::chrono::steady_clock::time_point{};
}

bool is_same_origin_post_request(const httplib::Request& req)
{
	if (req.has_header("Sec-Fetch-Site"))
	{
		const std::string fetch_site = to_lower_ascii(trim_ascii(req.get_header_value("Sec-Fetch-Site")));
		if (fetch_site == "cross-site")
			return false;
	}

	const bool has_origin = req.has_header("Origin");
	const bool has_referer = req.has_header("Referer");
	if (!has_origin && !has_referer)
		return true;

	const std::string host_header = req.get_header_value("Host");
	if (host_header.empty())
		return false;

	if (has_origin)
	{
		const std::string origin_raw = trim_ascii(req.get_header_value("Origin"));
		if (origin_raw.empty() || to_lower_ascii(origin_raw) == "null")
			return false;
		ParsedAuthority origin_auth;
		int default_port = 0;
		if (!extract_url_authority(origin_raw, true, origin_auth, default_port))
			return false;
		const ParsedAuthority host_auth = parse_authority(host_header, default_port);
		if (!host_auth.valid)
			return false;
		return origin_auth.host == host_auth.host && origin_auth.port == host_auth.port;
	}

	const std::string referer_raw = trim_ascii(req.get_header_value("Referer"));
	if (referer_raw.empty())
		return false;
	ParsedAuthority referer_auth;
	int default_port = 0;
	if (!extract_url_authority(referer_raw, false, referer_auth, default_port))
		return false;
	const ParsedAuthority host_auth = parse_authority(host_header, default_port);
	if (!host_auth.valid)
		return false;
	return referer_auth.host == host_auth.host && referer_auth.port == host_auth.port;
}

std::string build_set_token_cookie_header(const std::string& token)
{
	return "token=" + token + "; Path=/; HttpOnly; SameSite=Lax";
}

std::string build_clear_token_cookie_header()
{
	return "token=; Path=/; Max-Age=0; Expires=Thu, 01 Jan 1970 00:00:00 GMT; HttpOnly; SameSite=Lax";
}

} // namespace auth

namespace
{
	std::mutex g_json_api_routes_mutex;
	std::unordered_set<std::string> g_json_api_routes;
	std::unordered_set<std::string> g_registered_post_routes;

	bool parse_uint64_strict(const std::string& raw, uint64_t& out)
	{
		const std::string s = trim_ascii(raw);
		if (s.empty())
			return false;
		uint64_t val = 0;
		for (char ch : s)
		{
			if (ch < '0' || ch > '9')
				return false;
			const uint64_t digit = static_cast<uint64_t>(ch - '0');
			if (val > ((std::numeric_limits<uint64_t>::max)() - digit) / 10)
				return false;
			val = val * 10 + digit;
		}
		out = val;
		return true;
	}

	bool is_protected_post_path(const std::string& path)
	{
		return path == "/logout" || path == "/logout_all" || path == "/main" || path.rfind("/main/", 0) == 0;
	}

	std::string render_error_page_safe(const std::string& title, const std::string& detail,
		const std::string& back_href, const std::string& back_label)
	{
		try
		{
			const std::string inner = render_template("error.html", {
				{ "TITLE", html_escape(title) },
				{ "DETAIL", html_escape(detail) },
				{ "BACK_HREF", html_escape(back_href) },
				{ "BACK_LABEL", html_escape(back_label) }
			});
			return output_html_code(title + " - Responder", "", title, inner, false, false);
		}
		catch (...)
		{
			return "<!DOCTYPE html><html lang=\"zh-CN\"><head><meta charset=\"utf-8\">"
				"<title>" + html_escape(title) + " - Responder</title></head>"
				"<body style=\"font-family:sans-serif;padding:40px;color:#1e293b;\">"
				"<h2>" + html_escape(title) + "</h2>"
				"<p>" + html_escape(detail) + "</p>"
				"<p><a href=\"" + html_escape(back_href) + "\">" + html_escape(back_label) + "</a></p>"
				"</body></html>";
		}
	}
}

namespace responder_http
{

void register_json_api_route(const std::string& path, bool allow_post)
{
	if (path.empty())
		return;
	std::lock_guard<std::mutex> lock(g_json_api_routes_mutex);
	g_json_api_routes.insert(path);
	if (allow_post)
		g_registered_post_routes.insert(path);
}

bool is_json_api_route(const std::string& path)
{
	std::lock_guard<std::mutex> lock(g_json_api_routes_mutex);
	return g_json_api_routes.find(path) != g_json_api_routes.end();
}

void register_post_route(const std::string& path)
{
	if (path.empty())
		return;
	std::lock_guard<std::mutex> lock(g_json_api_routes_mutex);
	g_registered_post_routes.insert(path);
}

bool is_registered_post_route(const std::string& path)
{
	std::lock_guard<std::mutex> lock(g_json_api_routes_mutex);
	return g_registered_post_routes.find(path) != g_registered_post_routes.end();
}

void configure_server_defaults(httplib::Server& svr)
{
	svr.set_payload_max_length(kMaxPayloadBytes);
	svr.new_task_queue = []() {
		return new httplib::ThreadPool(CPPHTTPLIB_THREAD_POOL_COUNT, kMaxQueuedRequests);
	};
	svr.set_max_connections_per_ip(24, 0);
	svr.set_reject_on_overload_503(true);
	svr.set_read_timeout(4, 0);
	svr.set_write_timeout(10, 0);
	svr.set_keep_alive_timeout(5);

	svr.set_post_routing_handler([](const httplib::Request&, httplib::Response& res) {
		if (!res.has_header("X-Content-Type-Options"))
			res.set_header("X-Content-Type-Options", "nosniff");
		if (!res.has_header("X-Frame-Options"))
			res.set_header("X-Frame-Options", "SAMEORIGIN");
		if (!res.has_header("Referrer-Policy"))
			res.set_header("Referrer-Policy", "same-origin");
		if (!res.has_header("Content-Security-Policy"))
		{
			res.set_header("Content-Security-Policy",
				"default-src 'self'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; "
				"img-src 'self' data: blob:; media-src 'self' blob:; font-src 'self' data:; connect-src 'self'; frame-ancestors 'self'");
		}
	});

	svr.set_expect_100_continue_handler([](const httplib::Request& req, httplib::Response& res) -> int {
		if (req.has_header("Content-Length"))
		{
			uint64_t content_length = 0;
			if (!parse_uint64_strict(req.get_header_value("Content-Length"), content_length))
			{
				res.status = 400;
				return 400;
			}
			if (req.path == "/start" && content_length > kMaxAuthPreflightBytes)
			{
				res.status = 413;
				return 413;
			}
			if (content_length > kMaxPayloadBytes)
			{
				res.status = 413;
				return 413;
			}
		}
		const bool is_chunked = contains_case_insensitive(req.get_header_value("Transfer-Encoding"), "chunked");
		if (req.path == "/start" && is_chunked)
		{
			res.status = 413;
			return 413;
		}
		if (req.path != "/start" && !auth::validate_session(get_token(req)))
		{
			if (is_json_api_route(req.path))
			{
				const auto unauth = make_json_error("unauthorized", 401);
				res.status = unauth.status;
				res.set_content(unauth.body, unauth.content_type);
			}
			else
			{
				res.status = 401;
				res.set_content("fail : unauthorized", "text/html;charset=utf-8");
			}
			return 401;
		}
		return httplib::StatusCode::Continue_100;
	});

	svr.set_pre_routing_handler([](const httplib::Request& req, httplib::Response& res) {
		if (req.method == "GET" || req.method == "HEAD")
			return httplib::Server::HandlerResponse::Unhandled;

		bool has_content_length = false;
		uint64_t content_length = 0;
		if (req.has_header("Content-Length"))
		{
			has_content_length = true;
			if (!parse_uint64_strict(req.get_header_value("Content-Length"), content_length))
			{
				if (is_json_api_route(req.path))
				{
					const auto err = make_json_error("invalid_content_length", 400);
					res.status = err.status;
					res.set_content(err.body, err.content_type);
				}
				else
				{
					res.status = 400;
					res.set_content(render_error_page_safe("请求无效", "请求头 Content-Length 格式非法。", "/", "返回首页"),
						"text/html;charset=utf-8");
				}
				res.set_header("Connection", "close");
				return httplib::Server::HandlerResponse::Handled;
			}
		}

		const bool is_chunked = contains_case_insensitive(req.get_header_value("Transfer-Encoding"), "chunked");

		if (req.path == "/start")
		{
			if (req.method != "POST")
			{
				res.status = 405;
				res.set_header("Allow", "GET, POST");
				res.set_content("Method Not Allowed", "text/plain;charset=utf-8");
				res.set_header("Connection", "close");
				return httplib::Server::HandlerResponse::Handled;
			}
			if (is_chunked || (has_content_length && content_length > kMaxAuthPreflightBytes))
			{
				res.status = 413;
				res.set_content(render_error_page_safe("请求体过大", "登录请求大小超出限制。", "/start", "返回登录页"),
					"text/html;charset=utf-8");
				res.set_header("Connection", "close");
				return httplib::Server::HandlerResponse::Handled;
			}
			return httplib::Server::HandlerResponse::Unhandled;
		}

		const bool authed = auth::validate_session(get_token(req));
		const bool known_post = is_registered_post_route(req.path) || is_protected_post_path(req.path);
		const bool oversized_or_chunked = is_chunked || (has_content_length && content_length > kMaxAuthPreflightBytes);

		// Reject ALL unauthenticated non-GET/HEAD requests that are not /start when they carry a large/chunked body,
		// use an unsupported method (PUT/PATCH/DELETE), or target an unknown path, BEFORE httplib reads req.body.
		if (!authed && (req.method != "POST" || !known_post || oversized_or_chunked))
		{
			if (is_json_api_route(req.path))
			{
				const auto unauth = make_json_error("unauthorized", 401);
				res.status = unauth.status;
				res.set_content(unauth.body, unauth.content_type);
			}
			else
			{
				res.status = 401;
				res.set_content("fail : unauthorized", "text/html;charset=utf-8");
			}
			res.set_header("Connection", "close");
			return httplib::Server::HandlerResponse::Handled;
		}

		// Authenticated requests with unsupported methods (e.g. PUT/PATCH/DELETE) or unregistered POST paths
		// carrying oversized/chunked payloads are also rejected before draining body.
		if (req.method != "POST")
		{
			res.status = 405;
			res.set_content("Method Not Allowed", "text/plain;charset=utf-8");
			res.set_header("Connection", "close");
			return httplib::Server::HandlerResponse::Handled;
		}
		if (!known_post && (oversized_or_chunked || has_content_length))
		{
			res.status = 404;
			res.set_content(render_error_page_safe("页面不存在", "请求的接口路径不存在。", "/main", "返回主页"),
				"text/html;charset=utf-8");
			res.set_header("Connection", "close");
			return httplib::Server::HandlerResponse::Handled;
		}

		// Extreme Content-Length values are rejected immediately without draining socket;
		// moderately oversized payloads (8MB..64MB) fall through to httplib's read_content
		// which skips bytes using a fixed 16KB stack buffer (zero heap allocation) and returns 413.
		if (has_content_length && content_length > 64ULL * 1024ULL * 1024ULL)
		{
			if (is_json_api_route(req.path))
			{
				const auto err = make_json_error("payload_too_large", 413);
				res.status = err.status;
				res.set_content(err.body, err.content_type);
			}
			else
			{
				res.status = 413;
				res.set_content(render_error_page_safe("请求体过大", "上传或提交的数据超过 8 MB 限制。", "/main", "返回主页"),
					"text/html;charset=utf-8");
			}
			res.set_header("Connection", "close");
			return httplib::Server::HandlerResponse::Handled;
		}

		return httplib::Server::HandlerResponse::Unhandled;
	});

	svr.set_exception_handler([](const httplib::Request& req, httplib::Response& res, std::exception_ptr ep) {
		std::string detail = "unknown exception";
		try
		{
			if (ep)
				std::rethrow_exception(ep);
		}
		catch (const std::exception& e)
		{
			detail = e.what();
		}
		catch (...)
		{
			detail = "non-std exception";
		}

		std::cout << "[ERROR] Unhandled exception on " << req.method << " " << req.path
			<< ": " << detail << std::endl;

		res.headers.erase("EXCEPTION_WHAT");
		if (is_json_api_route(req.path))
		{
			const auto err = make_json_error("internal_server_error", 500);
			res.status = err.status;
			res.set_content(err.body, err.content_type);
		}
		else
		{
			res.status = 500;
			res.set_content(render_error_page_safe(
				"服务器内部错误",
				"处理请求时发生异常，请查看服务端日志或稍后重试。",
				"/main",
				"返回主页"),
				"text/html;charset=utf-8");
		}
	});

	svr.set_error_handler([](const httplib::Request& req, httplib::Response& res) {
		res.headers.erase("EXCEPTION_WHAT");
		if (!res.body.empty())
			return;
		if (res.status == 413)
		{
			if (is_json_api_route(req.path))
			{
				const auto err = make_json_error("payload_too_large", 413);
				res.set_content(err.body, err.content_type);
			}
			else
			{
				res.set_content(render_error_page_safe("请求体过大", "上传或提交的数据超过 8 MB 限制。", "/main", "返回主页"),
					"text/html;charset=utf-8");
			}
		}
		else if (res.status >= 500)
		{
			if (is_json_api_route(req.path))
			{
				const auto err = make_json_error("internal_server_error", res.status);
				res.set_content(err.body, err.content_type);
			}
			else
			{
				res.set_content(render_error_page_safe(
					"服务器内部错误",
					"处理请求时发生异常，请查看服务端日志或稍后重试。",
					"/main",
					"返回主页"),
					"text/html;charset=utf-8");
			}
		}
	});
}

} // namespace responder_http

http_response_data responder_page::render_page_http_response(const request_context& ctx)
{
	page_context page;
	page.browser_title = browser_title;
	page.page_title = page_title;
	page.breadcrumb = breadcrumb;
	page.is_index_page = is_index_page;
	page.is_full_custom = is_full_custom;
	page.status_code = 200;

	generate_page(ctx, page);

	http_response_data resp;
	resp.status = page.status_code;
	resp.content_type = "text/html;charset=utf-8";
	resp.headers = std::move(page.headers);

	if (!page.redirect_location.empty())
	{
		if (resp.status == 200)
			resp.status = 302;
		resp.headers.emplace_back("Location", page.redirect_location);
		resp.body = page.content;
		return resp;
	}

	if (page.is_full_custom)
		resp.body = page.content;
	else
		resp.body = output_html_code(page.browser_title, page.breadcrumb, page.page_title, page.content,
			page.is_index_page, is_request_login);

	return resp;
}

std::string responder_page::render_page_with_status(const request_context& ctx, int& out_status)
{
	const http_response_data resp = render_page_http_response(ctx);
	out_status = resp.status;
	return resp.body;
}

std::string responder_page::generate_response(const request_context& ctx)
{
	int status = 200;
	return render_page_with_status(ctx, status);
}

void responder_page::set_handler(httplib::Server& svr)
{
	init();
	std::cout << "Set Handler: " << address << std::endl;
	svr.Get(address, [this](const httplib::Request& req, httplib::Response& res) {
		std::cout << "Received GET request : " << address << std::endl;

		if (is_request_login)
		{
			const std::string token = get_token(req);
			if (!auth::validate_session(token))
			{
				res.set_header("Set-Cookie", auth::build_clear_token_cookie_header());
				res.set_header("Cache-Control", "no-store");
				res.set_content(R"(
<script>
    window.location.href = "/";
</script>
)", "text/html;charset=utf-8");
				return;
			}
			res.set_header("Cache-Control", "no-store");
		}

		const request_context ctx = build_request_context(req, false);
		const http_response_data resp = render_page_http_response(ctx);
		for (const auto& h : resp.headers)
			res.set_header(h.first, h.second);
		res.status = resp.status;
		if (!resp.body.empty() || !res.has_header("Location"))
			res.set_content(resp.body, resp.content_type);
	});

	if (!address.empty() && address.back() != '/')
	{
		std::string address_slash = address + "/";
		svr.Get(address_slash, [target = address](const httplib::Request&, httplib::Response& res) {
			res.set_redirect(target);
		});
	}
}

void responder_post_request::set_handler(httplib::Server& svr)
{
	init();
	responder_http::register_post_route(address);
	if (is_json_api)
		responder_http::register_json_api_route(address);
	std::cout << "Set Handler: " << address << std::endl;
	svr.Post(address, [this](const httplib::Request& req, httplib::Response& res) {
		std::cout << "Received POST request : " << address << std::endl;

		if (!auth::is_same_origin_post_request(req))
		{
			std::cout << "[Auth] Blocked cross-origin POST to " << address << " from " << req.remote_addr << std::endl;
			if (is_json_api)
			{
				const auto forbidden = make_json_error("csrf_forbidden", 403);
				res.status = forbidden.status;
				res.set_content(forbidden.body, forbidden.content_type);
			}
			else
			{
				res.status = 403;
				res.set_content("fail : forbidden", "text/html;charset=utf-8");
			}
			return;
		}

		if (is_request_login)
		{
			const std::string token = get_token(req);
			if (!auth::validate_session(token))
			{
				if (is_json_api)
				{
					const auto unauth = make_json_error("unauthorized", 401);
					res.status = unauth.status;
					res.set_content(unauth.body, unauth.content_type);
				}
				else
				{
					res.status = 401;
					res.set_content("fail : unauthorized", "text/html;charset=utf-8");
				}
				return;
			}
		}

		const request_context ctx = build_request_context(req, true);
		const http_response_data resp = generate_http_response(ctx);
		for (const auto& h : resp.headers)
			res.set_header(h.first, h.second);
		res.status = resp.status;
		res.set_content(resp.body, resp.content_type);
	});
}

void responder_post_page::set_handler(httplib::Server& svr)
{
	init();
	responder_http::register_post_route(address);
	std::cout << "Set Handler: " << address << " (POST)" << std::endl;
	svr.Post(address, [this](const httplib::Request& req, httplib::Response& res) {
		std::cout << "Received POST request : " << address << std::endl;

		if (!auth::is_same_origin_post_request(req))
		{
			std::cout << "[Auth] Blocked cross-origin POST to " << address << " from " << req.remote_addr << std::endl;
			res.status = 403;
			res.set_content("fail : forbidden", "text/html;charset=utf-8");
			return;
		}

		if (is_request_login)
		{
			const std::string token = get_token(req);
			if (!auth::validate_session(token))
			{
				res.status = 401;
				res.set_content("fail : unauthorized", "text/html;charset=utf-8");
				return;
			}
			res.set_header("Cache-Control", "no-store");
		}

		const request_context ctx = build_request_context(req, true);
		const http_response_data resp = render_page_http_response(ctx);
		for (const auto& h : resp.headers)
			res.set_header(h.first, h.second);
		res.status = resp.status;
		res.set_content(resp.body, resp.content_type);
	});
}
