// problem_review.cpp : 题库重复考点审查引擎实现（P0 本地预筛 + P1 AI 语义标注、缓存与二次聚簇判重）。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "problem_review.h"
#include "encoding.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <mutex>
#include <numeric>
#include <set>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace review
{
	namespace
	{
		namespace fs = std::filesystem;

		constexpr int kPromptVersion = 3;
		constexpr size_t kMaxSavedReports = 20;

		std::mutex g_process_review_mutex;
		bool g_process_review_busy = false;
		std::string g_process_review_owner;
		std::atomic<bool> g_process_review_cancel{ false };
		std::atomic<unsigned long long> g_review_tmp_seq{ 0 };
		std::atomic<unsigned long long> g_report_seq{ 0 };
		std::mutex g_clusters_cache_mutex;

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

		fs::path strip_trailing_seps(const fs::path& p)
		{
			std::wstring s = p.wstring();
			while (s.size() > 1 && (s.back() == L'/' || s.back() == L'\\'))
			{
				if (s.size() == 3 && s[1] == L':')
					break;
				s.pop_back();
			}
			return fs::path(std::move(s));
		}

		bool write_json_atomic(const fs::path& target, const json& data)
		{
			std::error_code ec;
			if (!target.parent_path().empty())
			{
				fs::create_directories(target.parent_path(), ec);
				if (ec)
					return false;
			}
			const unsigned long long seq = g_review_tmp_seq.fetch_add(1, std::memory_order_relaxed) + 1;
			const fs::path tmp(target.wstring() + L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(seq) + L".tmp");
			{
				std::ofstream fout(tmp, std::ios::binary | std::ios::trunc);
				if (!fout)
					return false;
				const std::string serialized = data.dump(2);
				fout.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
				fout.flush();
				if (!fout.good())
				{
					fout.close();
					DeleteFileW(tmp.c_str());
					return false;
				}
			}
			if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
			{
				DeleteFileW(tmp.c_str());
				return false;
			}
			return true;
		}

		const char* type_label_zh(int type)
		{
			switch (type)
			{
			case 0: return "选择题";
			case 1: return "填空题";
			case 2: return "信息题";
			default: return "未知题型";
			}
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

		std::vector<std::uint32_t> decode_utf8_codepoints(const std::string& utf8)
		{
			std::vector<std::uint32_t> out;
			const unsigned char* bytes = reinterpret_cast<const unsigned char*>(utf8.data());
			const size_t n = utf8.size();
			size_t i = 0;
			while (i < n)
			{
				const unsigned char b0 = bytes[i];
				if (b0 <= 0x7Fu)
				{
					out.push_back(b0);
					++i;
				}
				else if ((b0 & 0xE0u) == 0xC0u && i + 1 < n && (bytes[i + 1] & 0xC0u) == 0x80u)
				{
					out.push_back(((b0 & 0x1Fu) << 6u) | (bytes[i + 1] & 0x3Fu));
					i += 2;
				}
				else if ((b0 & 0xF0u) == 0xE0u && i + 2 < n && (bytes[i + 1] & 0xC0u) == 0x80u && (bytes[i + 2] & 0xC0u) == 0x80u)
				{
					out.push_back(((b0 & 0x0Fu) << 12u) | ((bytes[i + 1] & 0x3Fu) << 6u) | (bytes[i + 2] & 0x3Fu));
					i += 3;
				}
				else if ((b0 & 0xF8u) == 0xF0u && i + 3 < n && (bytes[i + 1] & 0xC0u) == 0x80u
					&& (bytes[i + 2] & 0xC0u) == 0x80u && (bytes[i + 3] & 0xC0u) == 0x80u)
				{
					out.push_back(((b0 & 0x07u) << 18u) | ((bytes[i + 1] & 0x3Fu) << 12u)
						| ((bytes[i + 2] & 0x3Fu) << 6u) | (bytes[i + 3] & 0x3Fu));
					i += 4;
				}
				else
				{
					++i;
				}
			}
			return out;
		}

		void append_utf8(std::string& out, std::uint32_t cp)
		{
			if (cp <= 0x7Fu)
			{
				out.push_back(static_cast<char>(cp));
			}
			else if (cp <= 0x7FFu)
			{
				out.push_back(static_cast<char>(0xC0u | (cp >> 6u)));
				out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
			}
			else if (cp <= 0xFFFFu)
			{
				out.push_back(static_cast<char>(0xE0u | (cp >> 12u)));
				out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
				out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
			}
			else if (cp <= 0x10FFFFu)
			{
				out.push_back(static_cast<char>(0xF0u | (cp >> 18u)));
				out.push_back(static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu)));
				out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
				out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
			}
		}

		bool is_whitespace_cp(std::uint32_t cp)
		{
			return cp == ' ' || cp == '\t' || cp == '\r' || cp == '\n' || cp == '\v' || cp == '\f'
				|| cp == 0x00A0u || cp == 0x3000u || cp == 0xFEFFu
				|| (cp >= 0x200Bu && cp <= 0x200Du);
		}

		bool is_preserved_operator_cp(std::uint32_t cp)
		{
			return cp == '+' || cp == '-' || cp == '=' || cp == '<' || cp == '>'
				|| cp == '*' || cp == '/' || cp == '%' || cp == '^'
				|| cp == 0x00D7u || cp == 0x00F7u
				|| cp == 0x2260u || cp == 0x2264u || cp == 0x2265u;
		}

		bool is_punctuation_cp(std::uint32_t cp)
		{
			if (is_preserved_operator_cp(cp))
				return false;
			if ((cp >= 0x21u && cp <= 0x2Fu)
				|| (cp >= 0x3Au && cp <= 0x40u)
				|| (cp >= 0x5Bu && cp <= 0x60u)
				|| (cp >= 0x7Bu && cp <= 0x7Eu))
			{
				return true;
			}
			if (cp == 0x00B7u || (cp >= 0x2000u && cp <= 0x206Fu)
				|| (cp >= 0x3001u && cp <= 0x303Fu)
				|| (cp >= 0xFF01u && cp <= 0xFF0Fu)
				|| (cp >= 0xFF1Au && cp <= 0xFF20u)
				|| (cp >= 0xFF3Bu && cp <= 0xFF40u)
				|| (cp >= 0xFF5Bu && cp <= 0xFF65u))
			{
				return true;
			}
			return false;
		}

		std::uint64_t fnv1a_64_codepoints(const std::uint32_t* cps, size_t count)
		{
			std::uint64_t h = 14695981039346656037ULL;
			for (size_t i = 0; i < count; ++i)
			{
				const std::uint32_t cp = cps[i];
				for (int shift = 0; shift < 32; shift += 8)
				{
					h ^= static_cast<std::uint64_t>((cp >> shift) & 0xFFu);
					h *= 1099511628211ULL;
				}
			}
			return h;
		}

		std::string resolve_choice_answer(const std::string& answer, const std::vector<std::string>& options)
		{
			const std::string trimmed = trim_ascii(answer);
			if (trimmed.size() == 1 && options.size() == 4)
			{
				const char ch = static_cast<char>(std::toupper(static_cast<unsigned char>(trimmed[0])));
				if (ch >= 'A' && ch <= 'D')
					return options[static_cast<size_t>(ch - 'A')];
			}
			return trimmed;
		}

		std::string short_media_hash(const std::string& filename)
		{
			return filename.size() > 12 ? filename.substr(0, 12) : filename;
		}

		std::string build_media_markers(const ReviewQuestionSnapshot& q)
		{
			std::string m;
			if (!q.image.empty())
				m += " [img:" + short_media_hash(q.image) + "]";
			if (!q.audio.empty())
			{
				m += " [aud:" + short_media_hash(q.audio);
				if (q.audio_start > 0.0 || q.audio_end > 0.0)
				{
					char range_buf[64]{};
					std::snprintf(range_buf, sizeof(range_buf), ":%.2f-%.2f", q.audio_start, q.audio_end);
					m += range_buf;
				}
				m += "]";
			}
			for (size_t i = 0; i < 4; ++i)
			{
				if (!q.option_images[i].empty())
				{
					m += " [optimg";
					m.push_back(static_cast<char>('A' + i));
					m += ":" + short_media_hash(q.option_images[i]) + "]";
				}
			}
			return m;
		}

		std::string canonical_prescreen_text(const ReviewQuestionSnapshot& q)
		{
			std::string base;
			if (q.type == 2)
			{
				base = q.content;
				for (const auto& clue : q.extras)
				{
					base.push_back(' ');
					base += clue;
				}
				base.push_back(' ');
				base += q.resolved_answer;
			}
			else
			{
				base = q.content;
			}
			base += build_media_markers(q);
			return base;
		}

		std::string format_iso8601_now(std::string* out_filename_stamp = nullptr)
		{
			SYSTEMTIME local_st{};
			GetLocalTime(&local_st);
			if (out_filename_stamp)
			{
				const unsigned long long seq = g_report_seq.fetch_add(1, std::memory_order_relaxed) % 10000ULL;
				char fname[48]{};
				std::snprintf(fname, sizeof(fname), "%04u%02u%02u_%02u%02u%02u_%03u_%04llu",
					static_cast<unsigned>(local_st.wYear),
					static_cast<unsigned>(local_st.wMonth),
					static_cast<unsigned>(local_st.wDay),
					static_cast<unsigned>(local_st.wHour),
					static_cast<unsigned>(local_st.wMinute),
					static_cast<unsigned>(local_st.wSecond),
					static_cast<unsigned>(local_st.wMilliseconds),
					seq);
				*out_filename_stamp = fname;
			}
			TIME_ZONE_INFORMATION tzi{};
			const DWORD tz_state = GetTimeZoneInformation(&tzi);
			LONG bias_min = tzi.Bias;
			if (tz_state == TIME_ZONE_ID_DAYLIGHT)
				bias_min += tzi.DaylightBias;
			else if (tz_state == TIME_ZONE_ID_STANDARD)
				bias_min += tzi.StandardBias;
			const long offset_min = -static_cast<long>(bias_min);
			const char sign = (offset_min >= 0) ? '+' : '-';
			const long abs_min = (offset_min >= 0) ? offset_min : -offset_min;
			char iso[48]{};
			std::snprintf(iso, sizeof(iso), "%04u-%02u-%02uT%02u:%02u:%02u%c%02ld:%02ld",
				static_cast<unsigned>(local_st.wYear),
				static_cast<unsigned>(local_st.wMonth),
				static_cast<unsigned>(local_st.wDay),
				static_cast<unsigned>(local_st.wHour),
				static_cast<unsigned>(local_st.wMinute),
				static_cast<unsigned>(local_st.wSecond),
				sign,
				abs_min / 60,
				abs_min % 60);
			return std::string(iso);
		}

		void rotate_old_reports(const fs::path& problem_dir_w)
		{
			std::error_code ec;
			if (problem_dir_w.empty() || !fs::exists(problem_dir_w, ec) || ec)
				return;
			std::vector<fs::path> reports;
			for (fs::directory_iterator it(problem_dir_w, ec), end; !ec && it != end; it.increment(ec))
			{
				std::error_code f_ec;
				if (!it->is_regular_file(f_ec) || f_ec)
					continue;
				const std::wstring fname = it->path().filename().wstring();
				if (fname.rfind(L"review_", 0) == 0 && it->path().extension() == L".json")
					reports.push_back(it->path());
			}
			if (reports.size() <= kMaxSavedReports)
				return;
			std::sort(reports.rbegin(), reports.rend());
			for (size_t i = kMaxSavedReports; i < reports.size(); ++i)
				DeleteFileW(reports[i].c_str());
		}

		struct TaggedAnalysis
		{
			std::vector<std::string> knowledge_points;
			double confidence = 0.0;
			bool has_data = false;
			bool from_cache = false;
		};

		std::vector<std::string> clean_knowledge_points(const json& arr)
		{
			std::vector<std::string> out;
			if (!arr.is_array())
				return out;
			std::unordered_set<std::string> seen;
			for (const auto& v : arr)
			{
				if (!v.is_string())
					continue;
				std::string s = trim_ascii(v.get<std::string>());
				if (s.empty() || !is_valid_utf8(s))
					continue;
				const std::string key = normalize_review_text(s);
				if (key.empty() || !seen.insert(key).second)
					continue;
				out.push_back(std::move(s));
				if (out.size() >= 5)
					break;
			}
			return out;
		}

		std::string canonical_provider_for_cache(const ai::AiConfig& cfg)
		{
			std::string p = trim_ascii(cfg.provider);
			for (char& ch : p)
				ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			return p;
		}

		std::string endpoint_hash_for_cache(const ai::AiConfig& cfg)
		{
			return ai::compute_endpoint_cache_digest(cfg.endpoint);
		}

		bool load_cached_analysis(
			const fs::path& analysis_dir,
			const ReviewQuestionSnapshot& q,
			const ai::AiConfig& cfg,
			TaggedAnalysis& out)
		{
			const fs::path cache_file = analysis_dir / (std::to_string(q.type) + "_" + std::to_string(q.id) + ".json");
			std::error_code ec;
			if (!fs::exists(cache_file, ec) || ec || !fs::is_regular_file(cache_file, ec) || ec)
				return false;
			std::ifstream fin(cache_file, std::ios::binary);
			if (!fin)
				return false;
			json j = json::parse(fin, nullptr, false);
			fin.close();
			if (!j.is_object())
				return false;
			const std::string want_provider = canonical_provider_for_cache(cfg);
			const std::string want_endpoint_hash = endpoint_hash_for_cache(cfg);
			if (!j.contains("prompt_version") || !j["prompt_version"].is_number_integer() || j["prompt_version"].get<int>() != kPromptVersion)
				return false;
			if (!j.contains("provider") || !j["provider"].is_string() || trim_ascii(j["provider"].get<std::string>()) != want_provider)
				return false;
			if (!j.contains("endpoint_hash") || !j["endpoint_hash"].is_string() || j["endpoint_hash"].get<std::string>() != want_endpoint_hash)
				return false;
			if (!j.contains("model") || !j["model"].is_string() || j["model"].get<std::string>() != cfg.model)
				return false;
			if (!j.contains("send_content") || !j["send_content"].is_boolean() || j["send_content"].get<bool>() != cfg.send_content)
				return false;
			if (!j.contains("type") || !j["type"].is_number_integer() || j["type"].get<int>() != q.type)
				return false;
			if (!j.contains("id") || !j["id"].is_number_integer() || j["id"].get<int>() != q.id)
				return false;
			if (!j.contains("hash") || !j["hash"].is_string() || j["hash"].get<std::string>() != q.hash)
				return false;
			if (!j.contains("knowledge_points") || !j["knowledge_points"].is_array())
				return false;
			std::vector<std::string> kps = clean_knowledge_points(j["knowledge_points"]);
			if (kps.empty())
				return false;
			double conf = 0.85;
			if (j.contains("confidence") && j["confidence"].is_number())
				conf = std::clamp(j["confidence"].get<double>(), 0.0, 1.0);
			out.knowledge_points = std::move(kps);
			out.confidence = conf;
			out.has_data = true;
			out.from_cache = true;
			return true;
		}

		void save_cached_analysis(
			const fs::path& analysis_dir,
			const ReviewQuestionSnapshot& q,
			const TaggedAnalysis& item,
			const ai::AiConfig& cfg,
			const std::string& updated_at)
		{
			if (!item.has_data || item.knowledge_points.empty())
				return;
			const fs::path cache_file = analysis_dir / (std::to_string(q.type) + "_" + std::to_string(q.id) + ".json");
			json j = {
				{ "prompt_version", kPromptVersion },
				{ "type", q.type },
				{ "id", q.id },
				{ "hash", q.hash },
				{ "knowledge_points", item.knowledge_points },
				{ "confidence", item.confidence },
				{ "provider", canonical_provider_for_cache(cfg) },
				{ "endpoint_hash", endpoint_hash_for_cache(cfg) },
				{ "model", cfg.model },
				{ "send_content", cfg.send_content },
				{ "updated_at", updated_at }
			};
			write_json_atomic(cache_file, j);
		}

		json build_ai_question_payload(const ReviewQuestionSnapshot& q, bool send_content)
		{
			json obj = {
				{ "type", q.type },
				{ "id", q.id },
				{ "content", q.content },
				{ "answer", q.resolved_answer }
			};
			if (q.has_media())
			{
				json media_meta = json::object();
				if (!q.image.empty())
					media_meta["image_hash"] = short_media_hash(q.image);
				if (!q.audio.empty())
				{
					media_meta["audio_hash"] = short_media_hash(q.audio);
					if (q.audio_start > 0.0 || q.audio_end > 0.0)
					{
						media_meta["audio_start"] = q.audio_start;
						media_meta["audio_end"] = q.audio_end;
					}
				}
				json opt_hashes = json::array();
				bool any_opt_img = false;
				for (size_t i = 0; i < 4; ++i)
				{
					opt_hashes.push_back(q.option_images[i].empty() ? "" : short_media_hash(q.option_images[i]));
					if (!q.option_images[i].empty())
						any_opt_img = true;
				}
				if (any_opt_img)
					media_meta["option_image_hashes"] = std::move(opt_hashes);
				obj["media"] = std::move(media_meta);
			}
			if (send_content)
			{
				obj["complexity"] = q.complexity;
				if (q.type == 0 && !q.extras.empty())
					obj["options"] = q.extras;
				else if (q.type == 2 && !q.extras.empty())
					obj["info"] = q.extras;
			}
			return obj;
		}

		ReviewItemEntry make_entry_from_snapshot(const ReviewQuestionSnapshot& q, double confidence)
		{
			ReviewItemEntry e;
			e.type = q.type;
			e.id = q.id;
			e.complexity = q.complexity;
			e.used = q.used;
			e.type_name = type_label_zh(q.type);
			e.content = q.content;
			e.answer = q.resolved_answer;
			e.extras = q.extras;
			e.image = q.image;
			e.audio = q.audio;
			e.audio_start = q.audio_start;
			e.audio_end = q.audio_end;
			e.option_images = q.option_images;
			e.media = q.media;
			e.hash = q.hash;
			e.confidence = confidence;
			e.stale = false;
			e.status = q.used ? "已用" : "未用";
			return e;
		}

		bool is_trivial_answer(const std::string& norm_ans)
		{
			if (norm_ans.empty())
				return true;
			const auto cps = decode_utf8_codepoints(norm_ans);
			if (cps.size() < 2)
				return true;
			return norm_ans == "true" || norm_ans == "false" || norm_ans == "yes" || norm_ans == "no"
				|| norm_ans == "正确" || norm_ans == "错误" || norm_ans == "不是";
		}

		std::string make_pair_key(int type, int id)
		{
			return std::to_string(type) + ":" + std::to_string(id);
		}

		std::string make_group_signature(const std::vector<ReviewItemEntry>& items)
		{
			std::vector<std::string> keys;
			keys.reserve(items.size());
			for (const auto& it : items)
				keys.push_back(make_pair_key(it.type, it.id));
			std::sort(keys.begin(), keys.end());
			std::string sig;
			for (size_t i = 0; i < keys.size(); ++i)
			{
				if (i > 0) sig.push_back(',');
				sig += keys[i];
			}
			return sig;
		}

		int severity_rank(const std::string& sev)
		{
			if (sev == "high") return 3;
			if (sev == "medium") return 2;
			return 1;
		}

		std::string normalize_severity(const std::string& raw, double conf)
		{
			if (raw == "high" || raw == "medium" || raw == "low")
				return raw;
			if (conf >= 0.85) return "high";
			if (conf >= 0.65) return "medium";
			return "low";
		}

		bool same_problem_id_set(const std::vector<ReviewItemEntry>& a, const std::vector<ReviewItemEntry>& b)
		{
			return make_group_signature(a) == make_group_signature(b);
		}

		bool is_subset_of(const std::vector<ReviewItemEntry>& small_g, const std::vector<ReviewItemEntry>& big_g)
		{
			if (small_g.size() > big_g.size())
				return false;
			std::unordered_set<std::string> big_keys;
			big_keys.reserve(big_g.size());
			for (const auto& it : big_g)
				big_keys.insert(make_pair_key(it.type, it.id));
			for (const auto& it : small_g)
			{
				if (big_keys.find(make_pair_key(it.type, it.id)) == big_keys.end())
					return false;
			}
			return true;
		}
	} // namespace

	std::string normalize_review_text(const std::string& utf8)
	{
		const auto cps = decode_utf8_codepoints(utf8);
		std::string out;
		out.reserve(utf8.size());
		for (std::uint32_t cp : cps)
		{
			if (cp >= 0xFF01u && cp <= 0xFF5Eu)
				cp -= 0xFEE0u;
			if (is_whitespace_cp(cp) || is_punctuation_cp(cp))
				continue;
			if (cp >= 'A' && cp <= 'Z')
				cp += 32u;
			append_utf8(out, cp);
		}
		return out;
	}

	std::uint64_t compute_simhash64(const std::string& normalized_utf8)
	{
		const auto cps = decode_utf8_codepoints(normalized_utf8);
		if (cps.empty())
			return 0;

		int weights[64]{};
		auto add_token = [&](const std::uint32_t* ptr, size_t len) {
			const std::uint64_t h = fnv1a_64_codepoints(ptr, len);
			for (int bit = 0; bit < 64; ++bit)
			{
				if ((h >> bit) & 1ULL)
					++weights[bit];
				else
					--weights[bit];
			}
		};

		if (cps.size() < 3)
		{
			add_token(cps.data(), cps.size());
		}
		else
		{
			for (size_t i = 0; i + 3 <= cps.size(); ++i)
				add_token(cps.data() + i, 3);
		}

		std::uint64_t fp = 0;
		for (int bit = 0; bit < 64; ++bit)
		{
			if (weights[bit] > 0)
				fp |= (1ULL << bit);
		}
		return fp;
	}

	int hamming_distance64(std::uint64_t a, std::uint64_t b)
	{
		return std::popcount(a ^ b);
	}

	std::vector<std::uint64_t> compute_3gram_hashes(const std::string& normalized_utf8)
	{
		const auto cps = decode_utf8_codepoints(normalized_utf8);
		std::vector<std::uint64_t> hashes;
		if (cps.empty())
			return hashes;

		if (cps.size() < 3)
		{
			hashes.push_back(fnv1a_64_codepoints(cps.data(), cps.size()));
			return hashes;
		}
		hashes.reserve(cps.size() - 2);
		for (size_t i = 0; i + 3 <= cps.size(); ++i)
			hashes.push_back(fnv1a_64_codepoints(cps.data() + i, 3));
		std::sort(hashes.begin(), hashes.end());
		hashes.erase(std::unique(hashes.begin(), hashes.end()), hashes.end());
		return hashes;
	}

	double jaccard_similarity(const std::vector<std::uint64_t>& a, const std::vector<std::uint64_t>& b)
	{
		if (a.empty() || b.empty())
			return 0.0;
		size_t i = 0, j = 0, inter = 0;
		while (i < a.size() && j < b.size())
		{
			if (a[i] < b[j])
			{
				++i;
			}
			else if (b[j] < a[i])
			{
				++j;
			}
			else
			{
				++inter;
				++i;
				++j;
			}
		}
		const size_t uni = a.size() + b.size() - inter;
		return (uni > 0) ? (static_cast<double>(inter) / static_cast<double>(uni)) : 0.0;
	}

	std::vector<ReviewQuestionSnapshot> build_bank_snapshot(const problem_list& bank)
	{
		std::vector<ReviewQuestionSnapshot> out;
		out.reserve(bank.choice_problems.size() + bank.completion_problems.size() + bank.info_problems.size());

		for (const auto& [p, flag] : bank.choice_problems)
		{
			ReviewQuestionSnapshot s;
			s.type = 0;
			s.id = p.id;
			s.complexity = p.complexity;
			s.used = (flag != 0);
			s.content = p.content;
			s.answer = p.answer;
			s.resolved_answer = resolve_choice_answer(p.answer, p.options);
			s.extras = p.options;
			s.tags = p.tags;
			s.image = p.image;
			s.audio = p.audio;
			s.audio_start = p.audio_start;
			s.audio_end = p.audio_end;
			s.option_images = p.option_images;
			s.media.image = p.image;
			s.media.audio = p.audio;
			s.media.images = p.option_images;
			s.hash = bank_ops::compute_problem_content_hash(bank_ops::to_record(0, p));
			out.push_back(std::move(s));
		}
		for (const auto& [p, flag] : bank.completion_problems)
		{
			ReviewQuestionSnapshot s;
			s.type = 1;
			s.id = p.id;
			s.complexity = p.complexity;
			s.used = (flag != 0);
			s.content = p.content;
			s.answer = p.answer;
			s.resolved_answer = trim_ascii(p.answer);
			s.tags = p.tags;
			s.image = p.image;
			s.audio = p.audio;
			s.audio_start = p.audio_start;
			s.audio_end = p.audio_end;
			s.media.image = p.image;
			s.media.audio = p.audio;
			s.hash = bank_ops::compute_problem_content_hash(bank_ops::to_record(1, p));
			out.push_back(std::move(s));
		}
		for (const auto& [p, flag] : bank.info_problems)
		{
			ReviewQuestionSnapshot s;
			s.type = 2;
			s.id = p.id;
			s.complexity = p.complexity;
			s.used = (flag != 0);
			s.content = p.content;
			s.answer = p.answer;
			s.resolved_answer = trim_ascii(p.answer);
			s.extras = p.info;
			s.tags = p.tags;
			s.image = p.image;
			s.audio = p.audio;
			s.audio_start = p.audio_start;
			s.audio_end = p.audio_end;
			s.media.image = p.image;
			s.media.audio = p.audio;
			s.hash = bank_ops::compute_problem_content_hash(bank_ops::to_record(2, p));
			out.push_back(std::move(s));
		}
		return out;
	}

	std::vector<ReviewGroup> run_local_prescreen(
		const std::vector<ReviewQuestionSnapshot>& snapshot,
		const std::atomic<bool>* cancel_flag)
	{
		const size_t n = snapshot.size();
		if (n < 2)
			return {};

		struct LocalFeatures
		{
			std::string norm_text;
			size_t cp_count = 0;
			std::uint64_t simhash = 0;
			std::vector<std::uint64_t> grams;
		};
		std::vector<LocalFeatures> feats(n);
		for (size_t i = 0; i < n; ++i)
		{
			if ((i & 63u) == 0 && cancel_flag && cancel_flag->load(std::memory_order_acquire))
				return {};
			feats[i].norm_text = normalize_review_text(canonical_prescreen_text(snapshot[i]));
			feats[i].cp_count = decode_utf8_codepoints(feats[i].norm_text).size();
			feats[i].simhash = compute_simhash64(feats[i].norm_text);
			feats[i].grams = compute_3gram_hashes(feats[i].norm_text);
		}

		std::vector<size_t> parent(n);
		std::iota(parent.begin(), parent.end(), 0);
		auto find_root = [&](size_t x) {
			while (parent[x] != x)
			{
				parent[x] = parent[parent[x]];
				x = parent[x];
			}
			return x;
		};
		auto unite = [&](size_t a, size_t b) {
			const size_t ra = find_root(a);
			const size_t rb = find_root(b);
			if (ra != rb)
				parent[(std::min)(ra, rb)] = (std::max)(ra, rb);
		};

		struct EdgeInfo
		{
			size_t a = 0;
			size_t b = 0;
			double score = 0.0;
			std::string reason_tag;
		};
		std::vector<EdgeInfo> edges;

		// Pass 1: O(N) hash grouping for exact raw and exact normalized duplicates
		std::unordered_map<std::string, size_t> raw_first;
		std::unordered_map<std::string, size_t> norm_first;
		raw_first.reserve(n);
		norm_first.reserve(n);
		std::vector<size_t> unique_norm_reps;
		unique_norm_reps.reserve(n);

		for (size_t i = 0; i < n; ++i)
		{
			if (!snapshot[i].hash.empty())
			{
				auto [rit, r_inserted] = raw_first.emplace(snapshot[i].hash, i);
				if (!r_inserted)
				{
					unite(rit->second, i);
					edges.push_back({ rit->second, i, 1.0, "精确重复" });
					continue;
				}
			}
			if (!feats[i].norm_text.empty())
			{
				auto [nit, n_inserted] = norm_first.emplace(feats[i].norm_text, i);
				if (!n_inserted)
				{
					unite(nit->second, i);
					edges.push_back({ nit->second, i, 1.0, "归一化完全一致" });
					continue;
				}
			}
			unique_norm_reps.push_back(i);
		}

		// Pass 2: Exact prefix-filtered inverted index for 3-gram Jaccard >= 0.8 (zero false negatives)
		std::vector<size_t> sorted_reps = unique_norm_reps;
		std::sort(sorted_reps.begin(), sorted_reps.end(), [&](size_t a, size_t b) {
			if (feats[a].grams.size() != feats[b].grams.size())
				return feats[a].grams.size() < feats[b].grams.size();
			return a < b;
		});

		std::unordered_map<std::uint64_t, std::vector<size_t>> gram_postings;
		gram_postings.reserve(n * 8);
		std::vector<std::uint32_t> seen_mark(n, 0);
		std::uint32_t mark_stamp = 0;

		for (size_t idx : sorted_reps)
		{
			if ((++mark_stamp & 63u) == 0 && cancel_flag && cancel_flag->load(std::memory_order_acquire))
				return {};
			const auto& grams_i = feats[idx].grams;
			const size_t len_i = grams_i.size();
			if (len_i == 0)
				continue;

			const size_t ri = find_root(idx);
			const size_t required_overlap = (4 * len_i + 4) / 5;
			const size_t prefix_len = (len_i >= required_overlap) ? (len_i - required_overlap + 1) : 1;

			for (size_t p = 0; p < prefix_len; ++p)
			{
				auto pit = gram_postings.find(grams_i[p]);
				if (pit == gram_postings.end())
					continue;
				const auto& bucket = pit->second;
				for (size_t bk = bucket.size(); bk-- > 0;)
				{
					const size_t other = bucket[bk];
					const size_t len_j = feats[other].grams.size();
					if (len_j * 5 < len_i * 4)
						break;
					if (seen_mark[other] == mark_stamp)
						continue;
					seen_mark[other] = mark_stamp;
					if (find_root(other) == ri)
						continue;
					const double jac = jaccard_similarity(grams_i, feats[other].grams);
					if (jac >= 0.8)
					{
						unite(other, idx);
						edges.push_back({ other, idx, jac, "3-gram 相似度高" });
					}
				}
			}

			for (const std::uint64_t g : grams_i)
				gram_postings[g].push_back(idx);
		}

		// Pass 3: Pigeonhole 4-band 16-bit index for SimHash Hamming distance <= 3 (zero false negatives)
		std::array<std::unordered_map<std::uint16_t, std::vector<size_t>>, 4> simhash_bands;
		for (auto& tbl : simhash_bands)
			tbl.reserve(unique_norm_reps.size());

		for (size_t idx : unique_norm_reps)
		{
			if (feats[idx].cp_count < 6)
				continue;
			if ((++mark_stamp & 63u) == 0 && cancel_flag && cancel_flag->load(std::memory_order_acquire))
				return {};
			const size_t ri = find_root(idx);
			const std::uint64_t sh_i = feats[idx].simhash;

			for (size_t band = 0; band < 4; ++band)
			{
				const std::uint16_t bkey = static_cast<std::uint16_t>((sh_i >> (band * 16u)) & 0xFFFFu);
				auto& bucket = simhash_bands[band][bkey];
				for (const size_t other : bucket)
				{
					if (seen_mark[other] == mark_stamp)
						continue;
					seen_mark[other] = mark_stamp;
					if (find_root(other) == ri)
						continue;
					const int dist = hamming_distance64(sh_i, feats[other].simhash);
					if (dist <= 3)
					{
						unite(other, idx);
						const double sim = 1.0 - static_cast<double>(dist) / 64.0;
						edges.push_back({ other, idx, sim, "SimHash 汉明距离=" + std::to_string(dist) });
					}
				}
				bucket.push_back(idx);
			}
		}

		std::map<size_t, std::vector<size_t>> comp_members;
		for (size_t i = 0; i < n; ++i)
			comp_members[find_root(i)].push_back(i);

		std::vector<ReviewGroup> groups;
		for (const auto& [root, members] : comp_members)
		{
			(void)root;
			if (members.size() < 2)
				continue;

			std::unordered_set<size_t> member_set(members.begin(), members.end());
			double max_score = 0.0;
			std::vector<std::string> reasons;
			std::unordered_set<std::string> seen_reasons;
			for (const auto& e : edges)
			{
				if (member_set.count(e.a) && member_set.count(e.b))
				{
					if (e.score > max_score)
						max_score = e.score;
					if (seen_reasons.insert(e.reason_tag).second)
						reasons.push_back(e.reason_tag);
				}
			}

			ReviewGroup g;
			std::string kp = snapshot[members[0]].resolved_answer;
			if (kp.empty() || kp.size() > 40)
				kp = "本地文本高度相似";
			g.knowledge_point = kp;
			g.severity = "high";
			g.source = "local";
			g.confidence = max_score > 0.0 ? max_score : 0.90;

			std::string reason_str = "本地确定性预筛命中（";
			for (size_t r = 0; r < reasons.size(); ++r)
			{
				if (r > 0) reason_str += " / ";
				reason_str += reasons[r];
			}
			reason_str += "）";
			g.reason = reason_str;

			for (size_t idx : members)
				g.items.push_back(make_entry_from_snapshot(snapshot[idx], g.confidence));
			groups.push_back(std::move(g));
		}

		return groups;
	}

	bool try_begin_process_review(const std::string& owner, std::string& out_active_owner)
	{
		std::lock_guard<std::mutex> lk(g_process_review_mutex);
		if (g_process_review_busy)
		{
			out_active_owner = g_process_review_owner;
			return false;
		}
		g_process_review_busy = true;
		g_process_review_owner = owner;
		g_process_review_cancel.store(false, std::memory_order_release);
		ProblemBankService::set_review_active(true);
		out_active_owner.clear();
		return true;
	}

	void end_process_review()
	{
		std::lock_guard<std::mutex> lk(g_process_review_mutex);
		g_process_review_busy = false;
		g_process_review_owner.clear();
		ProblemBankService::set_review_active(false);
	}

	bool is_process_review_running()
	{
		std::lock_guard<std::mutex> lk(g_process_review_mutex);
		return g_process_review_busy;
	}

	std::string get_process_review_owner()
	{
		std::lock_guard<std::mutex> lk(g_process_review_mutex);
		return g_process_review_owner;
	}

	std::atomic<bool>& process_review_cancel_token()
	{
		return g_process_review_cancel;
	}

	void request_cancel_process_review()
	{
		g_process_review_cancel.store(true, std::memory_order_release);
	}

	bool ScopedProcessReviewGuard::acquire(const std::string& owner, std::string& out_active_owner)
	{
		if (locked_)
			return true;
		locked_ = try_begin_process_review(owner, out_active_owner);
		return locked_;
	}

	ScopedProcessReviewGuard::~ScopedProcessReviewGuard()
	{
		if (locked_)
			end_process_review();
	}

	std::string compute_bank_signature(const std::vector<ReviewQuestionSnapshot>& snapshot)
	{
		std::vector<std::string> parts;
		parts.reserve(snapshot.size());
		for (const auto& q : snapshot)
		{
			parts.push_back(std::to_string(q.type) + ":" + std::to_string(q.id) + ":" + q.hash);
		}
		std::sort(parts.begin(), parts.end());
		std::string joined;
		joined.reserve(parts.size() * 72);
		for (const auto& p : parts)
		{
			joined += p;
			joined.push_back('\n');
		}
		return bank_ops::sha256_hex(joined);
	}

	void refresh_report_staleness(ProblemReviewReport& report, const problem_list& live_bank)
	{
		if (!live_bank.integrity_ok)
		{
			report.stale_bank = true;
			return;
		}
		const auto live_snapshot = build_bank_snapshot(live_bank);
		const std::string cur_sig = compute_bank_signature(live_snapshot);
		std::map<std::pair<int, int>, ReviewQuestionSnapshot> live_map;
		for (const auto& ls : live_snapshot)
			live_map[std::make_pair(ls.type, ls.id)] = ls;

		bool any_item_stale = false;
		for (auto& g : report.groups)
		{
			for (auto& item : g.items)
			{
				auto it = live_map.find(std::make_pair(item.type, item.id));
				if (it == live_map.end() || (!item.hash.empty() && it->second.hash != item.hash))
				{
					item.stale = true;
					item.status = "已变更，跳过";
					any_item_stale = true;
				}
				else
				{
					item.stale = false;
					item.used = it->second.used;
					item.status = item.used ? "已用" : "未用";
				}
			}
		}
		report.stale_bank = any_item_stale || (!report.bank_signature.empty() && report.bank_signature != cur_sig);
	}

	ProblemReviewReport run_problem_review(
		const ai::AiConfig& cfg,
		const ProblemBankPaths& paths,
		problem_list& live_bank,
		problem_list* unused_bank,
		const std::atomic<bool>* cancel_flag,
		const std::function<void(const ReviewProgress&)>& on_progress,
		std::ostream* log_out)
	{
		ProblemReviewReport report;
		report.model = cfg.model;
		std::string file_stamp;
		report.generated_at = format_iso8601_now(&file_stamp);

		auto emit_log = [&](const std::string& line) {
			if (log_out)
				*log_out << line << std::endl;
			if (log_out != &std::cout)
				std::cout << line << std::endl;
		};

		auto notify = [&](const std::string& phase, const std::string& msg, int proc, int tot,
			int cached, int newly, int failed) {
			if (on_progress)
				on_progress({ phase, msg, proc, tot, cached, newly, failed });
		};

		if (!cfg.enabled)
		{
			report.ai_error = "AI 审查功能未启用（请在 data/ai.json 中将 enabled 设为 true）。";
			emit_log("[AI Review] Aborted: feature disabled.");
			return report;
		}
		if (!cfg.config_error.empty())
		{
			report.ai_error = cfg.config_error;
			emit_log("[AI Review] Config error: " + cfg.config_error);
			return report;
		}

		// Step 0: Snapshot under brief lock ONLY
		std::vector<ReviewQuestionSnapshot> snapshot;
		bool bank_healthy = true;
		{
			std::lock_guard<std::mutex> lock(problem_bank_mutex);
			bank_healthy = live_bank.integrity_ok;
			if (bank_healthy)
				snapshot = build_bank_snapshot(live_bank);
		}
		if (!bank_healthy)
		{
			report.ai_error = "当前题库存在完整性异常（维护模式），请先从备份恢复或重新转换题库后再进行审查。";
			emit_log("[AI Review] Aborted: bank integrity_ok=false.");
			return report;
		}

		report.scanned = static_cast<int>(snapshot.size());
		if (snapshot.empty())
		{
			report.ok = true;
			notify("completed", "当前题库为空，无需审查。", 0, 0, 0, 0, 0);
			emit_log("[AI Review] Problem bank is empty; nothing to review.");
			return report;
		}

		emit_log("[AI Review] Snapshot captured: " + std::to_string(snapshot.size())
			+ " problems (lock released). Model=" + cfg.model
			+ ", send_content=" + (cfg.send_content ? "true" : "false"));

		// Step 1: P0 local deterministic pre-screen
		notify("local_prescreen", "正在执行本地确定性预筛（文本归一化 / SimHash / 3-gram）…",
			0, report.scanned, 0, 0, 0);
		std::vector<ReviewGroup> local_groups = run_local_prescreen(snapshot, cancel_flag);
		if (cancel_flag && cancel_flag->load(std::memory_order_acquire))
		{
			report.cancelled = true;
			report.ok = false;
			report.ai_error = "审查已取消。";
			emit_log("[AI Review] Cancelled during local prescreen.");
			return report;
		}
		report.local_candidates = static_cast<int>(local_groups.size());
		emit_log("[AI Review] P0 local pre-screen complete: " + std::to_string(local_groups.size()) + " candidate groups.");

		// Map (type, id) -> snapshot index
		std::map<std::pair<int, int>, size_t> id_to_idx;
		for (size_t i = 0; i < snapshot.size(); ++i)
			id_to_idx[std::make_pair(snapshot[i].type, snapshot[i].id)] = i;

		const fs::path problem_dir_w = strip_trailing_seps(utf8_to_wide_local(paths.problem_dir));
		const fs::path analysis_dir = problem_dir_w / L"analysis";
		{
			std::error_code ec;
			fs::create_directories(analysis_dir, ec);
		}

		// Step 2: Check analysis cache (keyed by prompt_version, model, send_content, type, id, hash)
		std::vector<TaggedAnalysis> analyses(snapshot.size());
		std::vector<size_t> uncached_indices;
		for (size_t i = 0; i < snapshot.size(); ++i)
		{
			if (load_cached_analysis(analysis_dir, snapshot[i], cfg, analyses[i]))
				++report.skipped_cached;
			else
				uncached_indices.push_back(i);
		}

		emit_log("[AI Review] Analysis cache check: hits=" + std::to_string(report.skipped_cached)
			+ ", uncached=" + std::to_string(uncached_indices.size()));

		const bool ai_remote_mode = (cfg.provider != "local-only" && cfg.provider != "local" && cfg.provider != "none");
		std::string first_ai_error;
		std::mutex state_mutex;

		// Step 3: Batch AI Tagging for uncached problems
		if (ai_remote_mode && !uncached_indices.empty())
		{
			std::vector<std::vector<size_t>> batches;
			const size_t bsz = static_cast<size_t>((std::max)(1, cfg.batch_size));
			for (size_t pos = 0; pos < uncached_indices.size(); pos += bsz)
			{
				const size_t end = (std::min)(uncached_indices.size(), pos + bsz);
				batches.emplace_back(uncached_indices.begin() + static_cast<std::ptrdiff_t>(pos),
					uncached_indices.begin() + static_cast<std::ptrdiff_t>(end));
			}

			const size_t total_uncached = uncached_indices.size();
			std::atomic<size_t> next_batch{ 0 };
			std::atomic<int> processed_items{ 0 };
			std::atomic<int> newly_done{ 0 };
			std::atomic<int> failed_batches{ 0 };

			const std::string tag_system_prompt =
				"你是竞赛题库考点标注助手。请为每道题目提炼 1~3 个精准、标准化的中文核心考点标签"
				"（例如 \"HTTP 状态码 404\"、\"阿拉伯半岛\"、\"二分查找\"），避免仅写泛学科词（如 \"地理\"、\"历史\"、\"计算机\"）。"
				"请严格输出合法 JSON 对象，格式如下（禁止输出额外解释）："
				"{\"items\":[{\"type\":0,\"id\":12,\"knowledge_points\":[\"考点1\",\"考点2\"],\"confidence\":0.90}]}。"
				"必须原样保留输入中每道题的 type 和 id。";

			notify("tagging", "正在进行 AI 考点标注…",
				0, static_cast<int>(total_uncached), report.skipped_cached, 0, 0);

			const size_t worker_count = (std::min)(static_cast<size_t>((std::max)(1, cfg.concurrency)), batches.size());
			std::vector<std::thread> workers;
			workers.reserve(worker_count);

			for (size_t w = 0; w < worker_count; ++w)
			{
				workers.emplace_back([&]() {
					for (;;)
					{
						if (cancel_flag && cancel_flag->load(std::memory_order_acquire))
							return;
						const size_t bi = next_batch.fetch_add(1, std::memory_order_relaxed);
						if (bi >= batches.size())
							return;

						const auto& batch = batches[bi];
						json items_arr = json::array();
						std::unordered_set<std::string> batch_keys;
						for (size_t idx : batch)
						{
							items_arr.push_back(build_ai_question_payload(snapshot[idx], cfg.send_content));
							batch_keys.insert(make_pair_key(snapshot[idx].type, snapshot[idx].id));
						}
						const std::string user_prompt = json({ { "items", items_arr } }).dump();

						const ai::AiChatResult chat = ai::call_openai_compatible_chat(
							cfg, tag_system_prompt, user_prompt, cancel_flag);

						if (cancel_flag && cancel_flag->load(std::memory_order_acquire))
							return;

						bool batch_ok = false;
						std::string batch_err = chat.error;
						int batch_tagged = 0;

						if (chat.ok)
						{
							const std::string json_text = ai::extract_json_from_llm_text(chat.content);
							json parsed = json::parse(json_text, nullptr, false);
							if (parsed.is_object() && parsed.contains("items") && parsed["items"].is_array())
							{
								for (const auto& entry : parsed["items"])
								{
									if (!entry.is_object()
										|| !entry.contains("type") || !entry["type"].is_number_integer()
										|| !entry.contains("id") || !entry["id"].is_number_integer()
										|| !entry.contains("knowledge_points"))
									{
										continue;
									}
									const int t = entry["type"].get<int>();
									const int id = entry["id"].get<int>();
									const std::string key = make_pair_key(t, id);
									if (batch_keys.find(key) == batch_keys.end())
										continue;
									auto map_it = id_to_idx.find(std::make_pair(t, id));
									if (map_it == id_to_idx.end())
										continue;
									std::vector<std::string> kps = clean_knowledge_points(entry["knowledge_points"]);
									if (kps.empty())
										continue;
									double conf = 0.85;
									if (entry.contains("confidence") && entry["confidence"].is_number())
										conf = std::clamp(entry["confidence"].get<double>(), 0.0, 1.0);

									const size_t qidx = map_it->second;
									TaggedAnalysis ta;
									ta.knowledge_points = std::move(kps);
									ta.confidence = conf;
									ta.has_data = true;
									ta.from_cache = false;

									save_cached_analysis(analysis_dir, snapshot[qidx], ta, cfg, report.generated_at);
									{
										std::lock_guard<std::mutex> lk(state_mutex);
										analyses[qidx] = std::move(ta);
									}
									++batch_tagged;
								}
								batch_ok = (batch_tagged > 0);
								if (!batch_ok)
									batch_err = "模型返回 items 均缺少有效考点标签";
							}
							else
							{
								batch_err = "模型返回的标注 JSON 缺少 items 数组";
							}
						}

						if (!batch_ok)
						{
							const int fb = failed_batches.fetch_add(1, std::memory_order_relaxed) + 1;
							std::lock_guard<std::mutex> lk(state_mutex);
							if (first_ai_error.empty() && !batch_err.empty())
								first_ai_error = batch_err;
							emit_log("[AI Review] [WARN] Tagging batch " + std::to_string(bi + 1) + "/"
								+ std::to_string(batches.size()) + " failed (total failed=" + std::to_string(fb)
								+ "): " + batch_err);
						}
						else
						{
							newly_done.fetch_add(batch_tagged, std::memory_order_relaxed);
						}

						const int proc = processed_items.fetch_add(static_cast<int>(batch.size()), std::memory_order_relaxed)
							+ static_cast<int>(batch.size());
						notify("tagging",
							"AI 考点标注中（已完成 " + std::to_string(proc) + "/" + std::to_string(total_uncached) + "）…",
							proc, static_cast<int>(total_uncached),
							report.skipped_cached,
							newly_done.load(std::memory_order_relaxed),
							failed_batches.load(std::memory_order_relaxed));
					}
				});
			}
			for (auto& t : workers)
				t.join();

			report.newly_analyzed = newly_done.load(std::memory_order_relaxed);
			report.failed_batches = failed_batches.load(std::memory_order_relaxed);
			if (cancel_flag && cancel_flag->load(std::memory_order_acquire))
			{
				report.cancelled = true;
				report.ai_error = "审查已取消。";
				emit_log("[AI Review] Cancelled during tagging.");
				return report;
			}
			emit_log("[AI Review] Tagging phase done: newly_analyzed=" + std::to_string(report.newly_analyzed)
				+ ", failed_batches=" + std::to_string(report.failed_batches));
		}

		// Step 4: Build candidate clusters from normalized knowledge points & normalized answers
		notify("clustering", "正在对考点标签归一化并聚类…",
			report.scanned, report.scanned, report.skipped_cached, report.newly_analyzed, report.failed_batches);

		std::vector<ReviewGroup> ai_groups;
		int verified_clusters_ok = 0;
		int cluster_failed_total = 0;
		int cached_cluster_hits = 0;
		size_t pending_cluster_count = 0;
		if (ai_remote_mode)
		{
			for (size_t i = 0; i < snapshot.size(); ++i)
			{
				if (!analyses[i].has_data || analyses[i].knowledge_points.empty())
					++report.untagged_count;
			}

			std::unordered_map<std::string, std::vector<size_t>> tag_buckets;
			std::unordered_map<std::string, std::vector<size_t>> ans_buckets;

			for (size_t i = 0; i < snapshot.size(); ++i)
			{
				const std::string norm_ans = normalize_review_text(snapshot[i].resolved_answer);
				if (!is_trivial_answer(norm_ans))
					ans_buckets[norm_ans].push_back(i);

				if (analyses[i].has_data)
				{
					for (const auto& kp : analyses[i].knowledge_points)
					{
						const std::string nk = normalize_review_text(kp);
						if (!nk.empty())
							tag_buckets[nk].push_back(i);
					}
				}
			}

			auto dedup_sort = [](std::vector<size_t>& vec) {
				std::sort(vec.begin(), vec.end());
				vec.erase(std::unique(vec.begin(), vec.end()), vec.end());
			};

			std::vector<std::vector<size_t>> raw_clusters;
			for (auto& [k, vec] : ans_buckets)
			{
				(void)k;
				dedup_sort(vec);
				if (vec.size() >= 2 && vec.size() <= 20)
					raw_clusters.push_back(std::move(vec));
				else if (vec.size() > 20)
				{
					for (size_t p = 0; p < vec.size(); p += 20)
					{
						const size_t end = (std::min)(vec.size(), p + 20);
						if (end - p >= 2)
							raw_clusters.emplace_back(vec.begin() + static_cast<std::ptrdiff_t>(p), vec.begin() + static_cast<std::ptrdiff_t>(end));
					}
				}
			}

			for (auto& [k, vec] : tag_buckets)
			{
				dedup_sort(vec);
				if (vec.size() >= 2 && vec.size() <= 20)
				{
					raw_clusters.push_back(std::move(vec));
				}
				else if (vec.size() > 20 && vec.size() <= 60)
				{
					for (size_t p = 0; p < vec.size(); p += 20)
					{
						const size_t end = (std::min)(vec.size(), p + 20);
						if (end - p >= 2)
							raw_clusters.emplace_back(vec.begin() + static_cast<std::ptrdiff_t>(p), vec.begin() + static_cast<std::ptrdiff_t>(end));
					}
				}
				else if (vec.size() > 60)
				{
					++report.skipped_broad_tags;
					emit_log("[AI Review] [INFO] Skipping overly broad tag bucket '" + k
						+ "' (items=" + std::to_string(vec.size()) + ")");
				}
			}

			// Deduplicate identical clusters
			std::unordered_set<std::string> seen_cluster_sigs;
			std::vector<std::vector<size_t>> unique_clusters;
			for (auto& c : raw_clusters)
			{
				std::string sig;
				for (size_t k = 0; k < c.size(); ++k)
				{
					if (k > 0) sig.push_back(',');
					sig += std::to_string(c[k]);
				}
				if (seen_cluster_sigs.insert(sig).second)
					unique_clusters.push_back(std::move(c));
			}

			// Load cluster verification cache under process mutex
			const fs::path clusters_cache_path = analysis_dir / L"clusters_cache.json";
			json clusters_cache = json::object();
			{
				std::lock_guard<std::mutex> clk(g_clusters_cache_mutex);
				std::ifstream cfin(clusters_cache_path, std::ios::binary);
				if (cfin)
				{
					json parsed = json::parse(cfin, nullptr, false);
					if (parsed.is_object())
						clusters_cache = std::move(parsed);
				}
			}

			const std::string norm_provider = canonical_provider_for_cache(cfg);
			const std::string norm_endpoint_hash = endpoint_hash_for_cache(cfg);
			auto compute_cluster_sig = [&](const std::vector<size_t>& c) -> std::string {
				std::string s = "v" + std::to_string(kPromptVersion)
					+ "|" + norm_provider
					+ "|" + norm_endpoint_hash
					+ "|" + cfg.model
					+ "|" + (cfg.send_content ? "1" : "0");
				for (size_t idx : c)
				{
					s += "|" + std::to_string(snapshot[idx].type)
						+ ":" + std::to_string(snapshot[idx].id)
						+ ":" + snapshot[idx].hash;
				}
				return bank_ops::sha256_hex(s);
			};

			struct PendingCluster
			{
				std::string sig;
				std::vector<size_t> members;
			};
			std::vector<PendingCluster> pending_clusters;

			auto parse_verified_groups_json = [&](const json& groups_arr,
				const std::unordered_set<size_t>& allowed_indices,
				std::vector<ReviewGroup>& out_groups) {
				if (!groups_arr.is_array())
					return;
				for (const auto& gjson : groups_arr)
				{
					if (!gjson.is_object() || !gjson.contains("items") || !gjson["items"].is_array())
						continue;
					ReviewGroup rg;
					rg.source = "ai";
					rg.knowledge_point = (gjson.contains("knowledge_point") && gjson["knowledge_point"].is_string())
						? trim_ascii(gjson["knowledge_point"].get<std::string>())
						: "相似考点";
					if (rg.knowledge_point.empty())
						rg.knowledge_point = "相似考点";
					rg.reason = (gjson.contains("reason") && gjson["reason"].is_string())
						? trim_ascii(gjson["reason"].get<std::string>())
						: "AI 判定两题考查同一核心知识点";
					double gconf = 0.85;
					if (gjson.contains("confidence") && gjson["confidence"].is_number())
						gconf = std::clamp(gjson["confidence"].get<double>(), 0.0, 1.0);
					rg.confidence = gconf;
					const std::string raw_sev = (gjson.contains("severity") && gjson["severity"].is_string())
						? trim_ascii(gjson["severity"].get<std::string>())
						: "";
					rg.severity = normalize_severity(raw_sev, gconf);

					std::unordered_set<std::string> item_seen;
					for (const auto& itjson : gjson["items"])
					{
						if (!itjson.is_object()
							|| !itjson.contains("type") || !itjson["type"].is_number_integer()
							|| !itjson.contains("id") || !itjson["id"].is_number_integer())
						{
							continue;
						}
						const int t = itjson["type"].get<int>();
						const int id = itjson["id"].get<int>();
						auto map_it = id_to_idx.find(std::make_pair(t, id));
						if (map_it == id_to_idx.end())
							continue;
						if (!allowed_indices.empty() && allowed_indices.find(map_it->second) == allowed_indices.end())
							continue;
						const std::string key = make_pair_key(t, id);
						if (!item_seen.insert(key).second)
							continue;
						double iconf = gconf;
						if (itjson.contains("confidence") && itjson["confidence"].is_number())
							iconf = std::clamp(itjson["confidence"].get<double>(), 0.0, 1.0);
						rg.items.push_back(make_entry_from_snapshot(snapshot[map_it->second], iconf));
					}
					if (rg.items.size() >= 2 && rg.confidence >= 0.5)
						out_groups.push_back(std::move(rg));
				}
			};

			for (const auto& c : unique_clusters)
			{
				const std::string sig = compute_cluster_sig(c);
				bool cluster_cache_hit = false;
				if (clusters_cache.contains(sig) && clusters_cache[sig].is_object())
				{
					const auto& centry = clusters_cache[sig];
					const bool meta_ok =
						centry.contains("prompt_version") && centry["prompt_version"].is_number_integer()
						&& centry["prompt_version"].get<int>() == kPromptVersion
						&& centry.contains("provider") && centry["provider"].is_string()
						&& trim_ascii(centry["provider"].get<std::string>()) == norm_provider
						&& centry.contains("endpoint_hash") && centry["endpoint_hash"].is_string()
						&& centry["endpoint_hash"].get<std::string>() == norm_endpoint_hash
						&& centry.contains("model") && centry["model"].is_string()
						&& centry["model"].get<std::string>() == cfg.model
						&& centry.contains("send_content") && centry["send_content"].is_boolean()
						&& centry["send_content"].get<bool>() == cfg.send_content
						&& centry.contains("groups") && centry["groups"].is_array();
					if (meta_ok)
					{
						std::unordered_set<size_t> allowed(c.begin(), c.end());
						parse_verified_groups_json(centry["groups"], allowed, ai_groups);
						++cached_cluster_hits;
						cluster_cache_hit = true;
					}
				}
				if (!cluster_cache_hit)
				{
					pending_clusters.push_back({ sig, c });
				}
			}

			pending_cluster_count = pending_clusters.size();
			if (!pending_clusters.empty())
			{
				const std::string verify_system_prompt =
					"你是竞赛题库重复考点审查助手。下面给出一个候选题目组（每题含 type、id、题干、答案等）。"
					"请判断组内哪些题目确实考查“同一核心考点/同一知识点”（即同一考点不同问法，比赛中不宜同时出现），"
					"并将它们归为重复组；若只是同大类主题但考点不同（如分别考 HTTP 404 与 502），请勿归入。"
					"请严格输出合法 JSON 对象："
					"{\"groups\":[{\"knowledge_point\":\"核心考点名\",\"severity\":\"high\",\"reason\":\"简要说明重复原因\",\"confidence\":0.92,\"items\":[{\"type\":0,\"id\":12,\"confidence\":0.92},{\"type\":1,\"id\":35,\"confidence\":0.90}]}]}。"
					"severity 仅限 \"high\"、\"medium\"、\"low\"；每组至少 2 题；无重复则返回 {\"groups\":[]}。";

				std::atomic<size_t> next_cluster{ 0 };
				std::atomic<int> verified_count{ 0 };
				std::atomic<int> cluster_ok{ 0 };
				std::atomic<int> cluster_failed{ 0 };
				const size_t total_clusters = pending_clusters.size();
				notify("verifying",
					"正在进行 AI 簇内二次判重（共 " + std::to_string(total_clusters) + " 个候选簇）…",
					0, static_cast<int>(total_clusters),
					report.skipped_cached, report.newly_analyzed, report.failed_batches);

				const size_t worker_count = (std::min)(static_cast<size_t>((std::max)(1, cfg.concurrency)), pending_clusters.size());
				std::vector<std::thread> workers;
				workers.reserve(worker_count);

				for (size_t w = 0; w < worker_count; ++w)
				{
					workers.emplace_back([&]() {
						for (;;)
						{
							if (cancel_flag && cancel_flag->load(std::memory_order_acquire))
								return;
							const size_t ci = next_cluster.fetch_add(1, std::memory_order_relaxed);
							if (ci >= pending_clusters.size())
								return;

							const auto& pc = pending_clusters[ci];
							json items_arr = json::array();
							for (size_t idx : pc.members)
								items_arr.push_back(build_ai_question_payload(snapshot[idx], cfg.send_content));
							const std::string user_prompt = json({ { "candidates", items_arr } }).dump();

							const ai::AiChatResult chat = ai::call_openai_compatible_chat(
								cfg, verify_system_prompt, user_prompt, cancel_flag);

							if (cancel_flag && cancel_flag->load(std::memory_order_acquire))
								return;

							if (chat.ok)
							{
								const std::string json_text = ai::extract_json_from_llm_text(chat.content);
								json parsed = json::parse(json_text, nullptr, false);
								if (parsed.is_object() && parsed.contains("groups") && parsed["groups"].is_array())
								{
									cluster_ok.fetch_add(1, std::memory_order_relaxed);
									std::unordered_set<size_t> allowed(pc.members.begin(), pc.members.end());
									std::vector<ReviewGroup> local_parsed;
									parse_verified_groups_json(parsed["groups"], allowed, local_parsed);

									std::lock_guard<std::mutex> lk(state_mutex);
									for (auto& g : local_parsed)
										ai_groups.push_back(std::move(g));
									clusters_cache[pc.sig] = {
										{ "prompt_version", kPromptVersion },
										{ "provider", norm_provider },
										{ "endpoint_hash", norm_endpoint_hash },
										{ "model", cfg.model },
										{ "send_content", cfg.send_content },
										{ "groups", parsed["groups"] }
									};
								}
								else
								{
									cluster_failed.fetch_add(1, std::memory_order_relaxed);
									std::lock_guard<std::mutex> lk(state_mutex);
									if (first_ai_error.empty())
										first_ai_error = "二次判重返回的 JSON 缺少 groups 数组";
								}
							}
							else
							{
								cluster_failed.fetch_add(1, std::memory_order_relaxed);
								std::lock_guard<std::mutex> lk(state_mutex);
								if (first_ai_error.empty() && !chat.error.empty())
									first_ai_error = chat.error;
								emit_log("[AI Review] [WARN] Cluster verify failed: " + chat.error);
							}

							const int vc = verified_count.fetch_add(1, std::memory_order_relaxed) + 1;
							notify("verifying",
								"AI 簇内二次判重中（" + std::to_string(vc) + "/" + std::to_string(total_clusters) + "）…",
								vc, static_cast<int>(total_clusters),
								report.skipped_cached, report.newly_analyzed,
								report.failed_batches + cluster_failed.load(std::memory_order_relaxed));
						}
					});
				}
				for (auto& t : workers)
					t.join();
				verified_clusters_ok = cluster_ok.load(std::memory_order_relaxed);
				cluster_failed_total = cluster_failed.load(std::memory_order_relaxed);
				report.failed_batches += cluster_failed_total;

				if (cancel_flag && cancel_flag->load(std::memory_order_acquire))
				{
					report.cancelled = true;
					report.ok = false;
					report.ai_error = "审查已取消。";
					emit_log("[AI Review] Cancelled during cluster verification.");
					return report;
				}
				{
					std::lock_guard<std::mutex> clk(g_clusters_cache_mutex);
					json disk_cache = json::object();
					{
						std::ifstream cfin(clusters_cache_path, std::ios::binary);
						if (cfin)
						{
							json parsed = json::parse(cfin, nullptr, false);
							if (parsed.is_object())
								disk_cache = std::move(parsed);
						}
					}
					for (auto it = clusters_cache.begin(); it != clusters_cache.end(); ++it)
						disk_cache[it.key()] = it.value();
					write_json_atomic(clusters_cache_path, disk_cache);
				}
			}
		}

		// Step 5: Merge local P0 groups and AI P1 groups, deduplicating subsets and >=50% overlaps
		std::vector<ReviewGroup> merged_groups;
		for (auto& lg : local_groups)
			merged_groups.push_back(std::move(lg));
		for (auto& ag : ai_groups)
			merged_groups.push_back(std::move(ag));

		auto count_shared_items = [](const std::vector<ReviewItemEntry>& a, const std::vector<ReviewItemEntry>& b) -> size_t {
			std::unordered_set<std::string> a_keys;
			a_keys.reserve(a.size());
			for (const auto& it : a)
				a_keys.insert(make_pair_key(it.type, it.id));
			size_t shared = 0;
			for (const auto& it : b)
			{
				if (a_keys.count(make_pair_key(it.type, it.id)))
					++shared;
			}
			return shared;
		};

		auto combine_sources = [](const std::string& s1, const std::string& s2) -> std::string {
			if (s1 == s2)
				return s1;
			return "local+ai";
		};

		std::vector<ReviewGroup> final_groups;
		for (auto& cand : merged_groups)
		{
			bool absorbed = false;
			for (auto& dst : final_groups)
			{
				if (same_problem_id_set(cand.items, dst.items) || is_subset_of(cand.items, dst.items))
				{
					dst.source = combine_sources(dst.source, cand.source);
					if (severity_rank(cand.severity) > severity_rank(dst.severity))
						dst.severity = cand.severity;
					dst.confidence = (std::max)(dst.confidence, cand.confidence);
					absorbed = true;
					break;
				}
				if (is_subset_of(dst.items, cand.items))
				{
					const std::string merged_src = combine_sources(dst.source, cand.source);
					const std::string merged_sev = (severity_rank(dst.severity) > severity_rank(cand.severity))
						? dst.severity : cand.severity;
					const double merged_conf = (std::max)(dst.confidence, cand.confidence);
					dst = std::move(cand);
					dst.source = merged_src;
					dst.severity = merged_sev;
					dst.confidence = merged_conf;
					absorbed = true;
					break;
				}
				const size_t shared = count_shared_items(cand.items, dst.items);
				const size_t min_sz = (std::min)(cand.items.size(), dst.items.size());
				if (shared > 0 && shared * 2 >= min_sz && (dst.items.size() + cand.items.size() - shared) <= 20)
				{
					std::map<std::string, ReviewItemEntry> by_key;
					for (const auto& it : dst.items)
						by_key[make_pair_key(it.type, it.id)] = it;
					for (const auto& it : cand.items)
					{
						const std::string k = make_pair_key(it.type, it.id);
						auto exist = by_key.find(k);
						if (exist == by_key.end() || it.confidence > exist->second.confidence)
							by_key[k] = it;
					}
					dst.items.clear();
					for (auto& [k, it] : by_key)
						dst.items.push_back(std::move(it));
					dst.source = combine_sources(dst.source, cand.source);
					if (severity_rank(cand.severity) > severity_rank(dst.severity))
						dst.severity = cand.severity;
					dst.confidence = (std::max)(dst.confidence, cand.confidence);
					if (!cand.reason.empty() && dst.reason.find(cand.reason) == std::string::npos)
						dst.reason += "；" + cand.reason;
					absorbed = true;
					break;
				}
			}
			if (!absorbed)
				final_groups.push_back(std::move(cand));
		}

		for (auto& fg : final_groups)
		{
			std::sort(fg.items.begin(), fg.items.end(),
				[](const ReviewItemEntry& a, const ReviewItemEntry& b) {
					if (a.type != b.type) return a.type < b.type;
					return a.id < b.id;
				});
		}

		std::sort(final_groups.begin(), final_groups.end(), [](const ReviewGroup& a, const ReviewGroup& b) {
			const int sa = severity_rank(a.severity);
			const int sb = severity_rank(b.severity);
			if (sa != sb) return sa > sb;
			if (a.confidence != b.confidence) return a.confidence > b.confidence;
			return a.knowledge_point < b.knowledge_point;
		});

		// Step 6: Re-acquire problem_bank_mutex briefly to verify snapshot hashes & persist new tags via ProblemBankService
		std::vector<ProblemTagsUpdate> tag_updates;
		for (size_t i = 0; i < snapshot.size(); ++i)
		{
			if (analyses[i].has_data && !analyses[i].knowledge_points.empty() && snapshot[i].tags != analyses[i].knowledge_points)
			{
				tag_updates.push_back({ snapshot[i].type, snapshot[i].id, snapshot[i].hash, analyses[i].knowledge_points });
			}
		}

		int stale_items = 0;
		int tags_updated = 0;
		{
			std::lock_guard<std::mutex> lock(problem_bank_mutex);
			const auto live_snapshot = build_bank_snapshot(live_bank);
			report.bank_signature = compute_bank_signature(live_snapshot);
			std::map<std::pair<int, int>, ReviewQuestionSnapshot> live_map;
			for (const auto& ls : live_snapshot)
				live_map[std::make_pair(ls.type, ls.id)] = ls;

			for (auto& g : final_groups)
			{
				for (auto& item : g.items)
				{
					auto it = live_map.find(std::make_pair(item.type, item.id));
					if (it == live_map.end() || it->second.hash != item.hash)
					{
						item.stale = true;
						item.status = "已变更，跳过";
						++stale_items;
					}
					else
					{
						item.stale = false;
						item.used = it->second.used;
						item.status = item.used ? "已用" : "未用";
					}
				}
			}
			report.stale_bank = (stale_items > 0);

			if (!tag_updates.empty())
			{
				const ProblemBankService bank_svc(paths);
				std::ostream& service_log = log_out ? *log_out : std::cout;
				tags_updated = static_cast<int>(bank_svc.update_tags_unlocked(tag_updates, live_bank, unused_bank, service_log));
			}
		}

		report.groups = std::move(final_groups);
		if (!first_ai_error.empty())
			report.ai_error = first_ai_error;

		// Determine overall status BEFORE serializing report to disk (fixes P0-3 ok=false bug)
		const bool stage1_all_failed = !uncached_indices.empty()
			&& report.failed_batches > 0
			&& report.skipped_cached == 0
			&& report.newly_analyzed == 0;
		const bool stage2_all_failed = (pending_cluster_count > 0)
			&& cluster_failed_total > 0
			&& verified_clusters_ok == 0
			&& cached_cluster_hits == 0;
		const bool total_ai_failure = ai_remote_mode && (stage1_all_failed || stage2_all_failed);
		report.ok = !total_ai_failure;

		// Step 7: Save report JSON
		notify("saving", "正在保存审查报告…",
			report.scanned, report.scanned, report.skipped_cached, report.newly_analyzed, report.failed_batches);

		const std::string report_filename = "review_" + file_stamp + ".json";
		const fs::path report_path = problem_dir_w / utf8_to_wide_local(report_filename);
		report.report_file = wide_to_utf8_local(report_path.wstring());

		const bool saved_ok = write_json_atomic(report_path, report_to_json(report));
		if (!saved_ok)
			emit_log("[AI Review] [WARN] Failed to write review report to " + report.report_file);
		else
			rotate_old_reports(problem_dir_w);

		emit_log("[AI Review] Completed: ok=" + std::string(report.ok ? "true" : "false")
			+ ", scanned=" + std::to_string(report.scanned)
			+ ", cached_hits=" + std::to_string(report.skipped_cached)
			+ ", newly_analyzed=" + std::to_string(report.newly_analyzed)
			+ ", untagged=" + std::to_string(report.untagged_count)
			+ ", failed_batches=" + std::to_string(report.failed_batches)
			+ ", skipped_broad_tags=" + std::to_string(report.skipped_broad_tags)
			+ ", local_groups=" + std::to_string(report.local_candidates)
			+ ", final_groups=" + std::to_string(report.groups.size())
			+ ", stale_items=" + std::to_string(stale_items)
			+ ", tags_updated=" + std::to_string(tags_updated)
			+ ", report=" + report.report_file);

		notify("completed",
			total_ai_failure ? ("AI 调用失败：" + report.ai_error) : "重复考点审查完成。",
			report.scanned, report.scanned, report.skipped_cached, report.newly_analyzed, report.failed_batches);
		return report;
	}

	nlohmann::json report_to_json(const ProblemReviewReport& report)
	{
		json groups_arr = json::array();
		for (const auto& g : report.groups)
		{
			json items_arr = json::array();
			for (const auto& it : g.items)
			{
				json item_j = {
					{ "type", it.type },
					{ "id", it.id },
					{ "complexity", it.complexity },
					{ "used", it.used },
					{ "type_name", it.type_name },
					{ "content", it.content },
					{ "answer", it.answer },
					{ "extras", it.extras },
					{ "hash", it.hash },
					{ "confidence", it.confidence },
					{ "stale", it.stale },
					{ "status", it.status }
				};
				if (!it.image.empty()) item_j["image"] = it.image;
				if (!it.audio.empty())
				{
					item_j["audio"] = it.audio;
					if (it.audio_start > 0.0) item_j["audio_start"] = it.audio_start;
					if (it.audio_end > 0.0) item_j["audio_end"] = it.audio_end;
				}
				bool any_oi = false;
				for (const auto& oi : it.option_images)
				{
					if (!oi.empty()) { any_oi = true; break; }
				}
				if (any_oi) item_j["option_images"] = it.option_images;
				ProblemMedia media_out = it.media;
				if (media_out.image.empty()) media_out.image = it.image;
				if (media_out.audio.empty()) media_out.audio = it.audio;
				if (media_out.images == std::array<std::string, 4>{} && any_oi) media_out.images = it.option_images;
				if (!media_out.empty()) item_j["media"] = media_out.fields();
				items_arr.push_back(std::move(item_j));
			}
			groups_arr.push_back({
				{ "knowledge_point", g.knowledge_point },
				{ "severity", g.severity },
				{ "source", g.source },
				{ "reason", g.reason },
				{ "confidence", g.confidence },
				{ "items", std::move(items_arr) }
			});
		}

		return json{
			{ "ok", report.ok },
			{ "cancelled", report.cancelled },
			{ "scanned", report.scanned },
			{ "skipped_cached", report.skipped_cached },
			{ "newly_analyzed", report.newly_analyzed },
			{ "failed_batches", report.failed_batches },
			{ "untagged_count", report.untagged_count },
			{ "skipped_broad_tags", report.skipped_broad_tags },
			{ "local_candidates", report.local_candidates },
			{ "model", report.model },
			{ "generated_at", report.generated_at },
			{ "ai_error", report.ai_error },
			{ "report_file", report.report_file },
			{ "bank_signature", report.bank_signature },
			{ "stale_bank", report.stale_bank },
			{ "groups", std::move(groups_arr) }
		};
	}

	std::optional<ProblemReviewReport> report_from_json(const nlohmann::json& j, const std::string& report_file)
	{
		if (!j.is_object() || !j.contains("groups") || !j["groups"].is_array())
			return std::nullopt;
		auto get_bool = [](const nlohmann::json& obj, const char* key, bool def) -> bool {
			auto it = obj.find(key);
			return (it != obj.end() && it->is_boolean()) ? it->get<bool>() : def;
		};
		auto get_int = [](const nlohmann::json& obj, const char* key, int def) -> int {
			auto it = obj.find(key);
			if (it == obj.end() || !it->is_number_integer() || it->is_boolean()) return def;
			const int64_t v = it->get<int64_t>();
			if (v < (std::numeric_limits<int>::min)() || v > (std::numeric_limits<int>::max)()) return def;
			return static_cast<int>(v);
		};
		auto get_double = [](const nlohmann::json& obj, const char* key, double def) -> double {
			auto it = obj.find(key);
			if (it == obj.end() || !it->is_number() || it->is_boolean()) return def;
			const double v = it->get<double>();
			return std::isfinite(v) ? v : def;
		};
		auto get_str = [](const nlohmann::json& obj, const char* key, const std::string& def = std::string{}) -> std::string {
			auto it = obj.find(key);
			return (it != obj.end() && it->is_string()) ? it->get<std::string>() : def;
		};

		ProblemReviewReport r;
		r.ok = get_bool(j, "ok", true);
		r.cancelled = get_bool(j, "cancelled", false);
		r.scanned = get_int(j, "scanned", 0);
		r.skipped_cached = get_int(j, "skipped_cached", 0);
		r.newly_analyzed = get_int(j, "newly_analyzed", 0);
		r.failed_batches = get_int(j, "failed_batches", 0);
		r.untagged_count = get_int(j, "untagged_count", 0);
		r.skipped_broad_tags = get_int(j, "skipped_broad_tags", 0);
		r.local_candidates = get_int(j, "local_candidates", 0);
		r.model = get_str(j, "model");
		r.generated_at = get_str(j, "generated_at");
		r.ai_error = get_str(j, "ai_error");
		r.report_file = !report_file.empty() ? report_file : get_str(j, "report_file");
		r.bank_signature = get_str(j, "bank_signature");
		r.stale_bank = get_bool(j, "stale_bank", false);

		for (const auto& gj : j["groups"])
		{
			if (!gj.is_object() || !gj.contains("items") || !gj["items"].is_array())
				continue;
			ReviewGroup rg;
			rg.knowledge_point = get_str(gj, "knowledge_point");
			rg.severity = get_str(gj, "severity", "medium");
			rg.source = get_str(gj, "source", "ai");
			rg.reason = get_str(gj, "reason");
			rg.confidence = get_double(gj, "confidence", 0.0);

			for (const auto& ij : gj["items"])
			{
				if (!ij.is_object())
					continue;
				ReviewItemEntry e;
				e.type = get_int(ij, "type", 0);
				e.id = get_int(ij, "id", 0);
				e.complexity = get_int(ij, "complexity", 0);
				e.used = get_bool(ij, "used", false);
				e.type_name = get_str(ij, "type_name", std::string(type_label_zh(e.type)));
				e.content = get_str(ij, "content");
				e.answer = get_str(ij, "answer");
				if (ij.contains("extras") && ij["extras"].is_array())
				{
					for (const auto& ex : ij["extras"])
					{
						if (ex.is_string())
							e.extras.push_back(ex.get<std::string>());
					}
				}
				e.image = get_str(ij, "image");
				e.audio = get_str(ij, "audio");
				e.audio_start = get_double(ij, "audio_start", 0.0);
				e.audio_end = get_double(ij, "audio_end", 0.0);
				if (ij.contains("option_images") && ij["option_images"].is_array() && ij["option_images"].size() == 4)
				{
					for (size_t oi = 0; oi < 4; ++oi)
					{
						if (ij["option_images"][oi].is_string())
							e.option_images[oi] = ij["option_images"][oi].get<std::string>();
					}
				}
				e.media.load(ij.contains("media") && ij["media"].is_object() ? ij["media"] : ij, e.type == 0);
				if (e.image.empty()) e.image = e.media.image;
				if (e.audio.empty()) e.audio = e.media.audio;
				if (e.option_images == std::array<std::string, 4>{}) e.option_images = e.media.images;
				if (e.media.image.empty()) e.media.image = e.image;
				if (e.media.audio.empty()) e.media.audio = e.audio;
				if (e.media.images == std::array<std::string, 4>{}) e.media.images = e.option_images;
				e.hash = get_str(ij, "hash");
				e.confidence = get_double(ij, "confidence", rg.confidence);
				e.stale = get_bool(ij, "stale", false);
				e.status = get_str(ij, "status", e.used ? std::string("已用") : std::string("未用"));
				rg.items.push_back(std::move(e));
			}
			r.groups.push_back(std::move(rg));
		}
		return r;
	}

	std::optional<ProblemReviewReport> load_latest_review_report(const ProblemBankPaths& paths, const problem_list* live_bank)
	{
		const fs::path dir = strip_trailing_seps(utf8_to_wide_local(paths.problem_dir));
		std::error_code ec;
		if (dir.empty() || !fs::exists(dir, ec) || ec || !fs::is_directory(dir, ec) || ec)
			return std::nullopt;

		std::vector<fs::path> reports;
		for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
		{
			std::error_code f_ec;
			if (!it->is_regular_file(f_ec) || f_ec)
				continue;
			const std::wstring fname = it->path().filename().wstring();
			if (fname.rfind(L"review_", 0) == 0 && it->path().extension() == L".json")
				reports.push_back(it->path());
		}
		if (reports.empty())
			return std::nullopt;
		std::sort(reports.rbegin(), reports.rend());

		for (const auto& p : reports)
		{
			std::ifstream fin(p, std::ios::binary);
			if (!fin)
				continue;
			json parsed = json::parse(fin, nullptr, false);
			fin.close();
			auto r = report_from_json(parsed, wide_to_utf8_local(p.wstring()));
			if (r.has_value())
			{
				if (live_bank)
					refresh_report_staleness(*r, *live_bank);
				return r;
			}
		}
		return std::nullopt;
	}
}
