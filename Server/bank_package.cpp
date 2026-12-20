// bank_package.cpp : 题库包（.zip，schema_version=1）安全读写、预校验、按 UID 合并导入与导出实现。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "bank_package.h"
#include "media_service.h"
#include "encoding.h"
#include "miniz.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <bcrypt.h>
#include <winioctl.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#pragma comment(lib, "bcrypt.lib")

namespace bank_pkg
{
	namespace
	{
		std::filesystem::path utf8_to_fs_path(const std::string& utf8)
		{
			if (utf8.empty())
				return std::filesystem::path();
			const int wide_len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
			if (wide_len <= 0)
				return std::filesystem::path();
			std::wstring wide(static_cast<size_t>(wide_len), L'\0');
			MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), wide.data(), wide_len);
			return std::filesystem::path(std::move(wide));
		}

		std::string fs_path_to_utf8(const std::filesystem::path& p)
		{
			const std::wstring& w = p.native();
			if (w.empty())
				return "";
			const int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
			if (len <= 0)
				return "";
			std::string out(static_cast<size_t>(len), '\0');
			WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
			return out;
		}

		std::string to_lower_ascii(std::string s)
		{
			for (char& ch : s)
			{
				if (ch >= 'A' && ch <= 'Z')
					ch = static_cast<char>(ch - 'A' + 'a');
			}
			return s;
		}

		std::string trim_copy(const std::string& s)
		{
			size_t start = 0;
			while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n'))
				++start;
			size_t end = s.size();
			while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n'))
				--end;
			return s.substr(start, end - start);
		}

		bool has_non_ws(const std::string& s)
		{
			for (unsigned char ch : s)
			{
				if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n')
					return true;
			}
			return false;
		}

		int64_t now_unix_seconds()
		{
			return std::chrono::duration_cast<std::chrono::seconds>(
				std::chrono::system_clock::now().time_since_epoch()).count();
		}

		std::string current_iso8601_utc()
		{
			const std::time_t now = std::time(nullptr);
			std::tm utc{};
			gmtime_s(&utc, &now);
			char buf[32]{};
			std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &utc);
			return std::string(buf);
		}

		std::string bytes_to_lower_hex(const uint8_t* data, size_t len)
		{
			static constexpr char kHex[] = "0123456789abcdef";
			std::string out;
			out.reserve(len * 2);
			for (size_t i = 0; i < len; ++i)
			{
				out.push_back(kHex[(data[i] >> 4) & 0x0Fu]);
				out.push_back(kHex[data[i] & 0x0Fu]);
			}
			return out;
		}

		std::string generate_hex_id()
		{
			std::array<uint8_t, 16> raw{};
			if (BCryptGenRandom(nullptr, raw.data(), static_cast<ULONG>(raw.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
				return "";
			return bytes_to_lower_hex(raw.data(), raw.size());
		}

		std::string generate_uuid_v4()
		{
			std::array<uint8_t, 16> bytes{};
			if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
				return "";
			bytes[6] = static_cast<uint8_t>((bytes[6] & 0x0Fu) | 0x40u);
			bytes[8] = static_cast<uint8_t>((bytes[8] & 0x3Fu) | 0x80u);
			static constexpr char kHex[] = "0123456789abcdef";
			std::string out;
			out.reserve(36);
			for (size_t i = 0; i < bytes.size(); ++i)
			{
				if (i == 4 || i == 6 || i == 8 || i == 10)
					out.push_back('-');
				out.push_back(kHex[(bytes[i] >> 4) & 0x0Fu]);
				out.push_back(kHex[bytes[i] & 0x0Fu]);
			}
			return out;
		}

		std::string deterministic_uid_from_hash(const std::string& hex64)
		{
			if (hex64.size() < 32)
				return generate_uuid_v4();
			std::string h = to_lower_ascii(hex64.substr(0, 32));
			h[12] = '5';
			const char v = h[16];
			int nib = (v >= '0' && v <= '9') ? (v - '0') : ((v >= 'a' && v <= 'f') ? (v - 'a' + 10) : 0);
			nib = (nib & 0x03) | 0x08;
			static constexpr char kHex[] = "0123456789abcdef";
			h[16] = kHex[nib];
			return h.substr(0, 8) + "-" + h.substr(8, 4) + "-" + h.substr(12, 4) + "-" + h.substr(16, 4) + "-" + h.substr(20, 12);
		}

		bool is_safe_entry_name(const std::string& name)
		{
			if (name.empty() || name.size() > 256)
				return false;
			if (name.front() == '/' || name.front() == '\\')
				return false;
			if (name.find('\\') != std::string::npos || name.find(':') != std::string::npos || name.find('\0') != std::string::npos)
				return false;
			for (unsigned char ch : name)
			{
				if (ch < 0x20 || ch == 0x7F)
					return false;
			}
			size_t pos = 0;
			while (pos < name.size())
			{
				const size_t slash = name.find('/', pos);
				const std::string seg = (slash == std::string::npos) ? name.substr(pos) : name.substr(pos, slash - pos);
				if (seg == ".." || seg == ".")
					return false;
				if (slash == std::string::npos)
					break;
				pos = slash + 1;
			}
			return true;
		}

		bool is_unix_symlink_attr(const mz_zip_archive_file_stat& st)
		{
			const uint8_t made_by_os = static_cast<uint8_t>((st.m_version_made_by >> 8) & 0xFFu);
			if (made_by_os == 3u) // UNIX
			{
				const uint32_t mode = (st.m_external_attr >> 16) & 0xF000u;
				if (mode == 0xA000u) // S_IFLNK
					return true;
			}
			return false;
		}

		void collect_referenced_media(const ProblemRecord& rec, std::set<std::string>& out)
		{
			if (!rec.image.empty()) out.insert(rec.image);
			if (!rec.audio.empty()) out.insert(rec.audio);
			if (rec.type == 0)
			{
				for (const auto& img : rec.option_images)
				{
					if (!img.empty()) out.insert(img);
				}
			}
		}

		nlohmann::json problem_record_to_manifest_json(const ProblemRecord& rec)
		{
			nlohmann::json item;
			item["uid"] = rec.uid.empty()
				? deterministic_uid_from_hash(bank_ops::compute_problem_content_hash(rec))
				: rec.uid;
			item["type"] = rec.type;
			item["level"] = rec.level;
			item["status"] = effective_problem_status(rec.status);
			item["content"] = rec.stem;
			item["answer"] = rec.answer;
			if (rec.type == 0)
			{
				item["options"] = rec.lines;
				if (has_any_option_image(rec.option_images))
					item["option_images"] = rec.option_images;
			}
			else if (rec.type == 2)
			{
				item["info"] = rec.lines;
			}
			if (!rec.tags.empty()) item["tags"] = rec.tags;
			if (!rec.author.empty()) item["author"] = rec.author;
			if (!rec.updated_by.empty()) item["updated_by"] = rec.updated_by;
			if (!rec.notes.empty()) item["notes"] = rec.notes;
			if (!rec.image.empty()) item["image"] = rec.image;
			if (!rec.audio.empty()) item["audio"] = rec.audio;
			if (rec.audio_start > 0.0) item["audio_start"] = rec.audio_start;
			if (rec.audio_end > 0.0) item["audio_end"] = rec.audio_end;
			return item;
		}

		bool record_has_media_local(const ProblemRecord& rec)
		{
			if (!rec.image.empty() || !rec.audio.empty())
				return true;
			for (const auto& oi : rec.option_images)
			{
				if (!oi.empty())
					return true;
			}
			return false;
		}

		bool matches_search_query_local(const ProblemRecord& rec, const std::string& q_lower)
		{
			if (q_lower.empty())
				return true;
			auto contains_ci = [&](const std::string& s) {
				return to_lower_ascii(s).find(q_lower) != std::string::npos;
			};
			if (std::to_string(rec.id).find(q_lower) != std::string::npos) return true;
			if (!rec.uid.empty() && contains_ci(rec.uid)) return true;
			if (contains_ci(rec.stem) || contains_ci(rec.answer)) return true;
			if (contains_ci(rec.author) || contains_ci(rec.updated_by) || contains_ci(rec.notes)) return true;
			for (const auto& line : rec.lines)
			{
				if (contains_ci(line)) return true;
			}
			for (const auto& tag : rec.tags)
			{
				if (contains_ci(tag)) return true;
			}
			return false;
		}

		std::string json_string_or_empty(const nlohmann::json& j, const char* key)
		{
			if (!j.is_object()) return {};
			auto it = j.find(key);
			if (it == j.end() || !it->is_string()) return {};
			return it->get<std::string>();
		}

		bool matches_export_filter(const ProblemRecord& rec, const PackageFilter& filter)
		{
			if (filter.type >= 0 && rec.type != filter.type)
				return false;
			if (filter.level >= 0 && rec.level != filter.level)
				return false;
			if (!filter.status.empty() && effective_problem_status(rec.status) != filter.status)
				return false;
			const bool has_m = record_has_media_local(rec);
			if (filter.has_media == "1" && !has_m)
				return false;
			if (filter.has_media == "0" && has_m)
				return false;
			if (!filter.tag.empty() && std::find(rec.tags.begin(), rec.tags.end(), filter.tag) == rec.tags.end())
				return false;
			if (!filter.author.empty())
			{
				const std::string needle = to_lower_ascii(filter.author);
				if (to_lower_ascii(rec.author).find(needle) == std::string::npos
					&& to_lower_ascii(rec.updated_by).find(needle) == std::string::npos)
					return false;
			}
			if (!filter.q.empty() && !matches_search_query_local(rec, to_lower_ascii(filter.q)))
				return false;
			return true;
		}

		bool parse_bounded_string(const nlohmann::json& j, const char* key, size_t max_bytes, bool allow_newlines, std::string& out, std::string& err)
		{
			out.clear();
			if (!j.contains(key) || j[key].is_null())
				return true;
			if (!j[key].is_string())
			{
				err = std::string("invalid_") + key;
				return false;
			}
			std::string val = j[key].get<std::string>();
			if (!is_valid_utf8(val))
			{
				err = std::string("invalid_utf8_") + key;
				return false;
			}
			if (!allow_newlines)
			{
				std::string cleaned;
				cleaned.reserve(val.size());
				for (unsigned char ch : val)
				{
					if (ch < 0x20 || ch == 0x7F)
						continue;
					cleaned.push_back(static_cast<char>(ch));
				}
				val = trim_copy(cleaned);
			}
			if (val.size() > max_bytes)
			{
				err = std::string("field_too_long_") + key;
				return false;
			}
			out = std::move(val);
			return true;
		}

		bool parse_manifest_question(const nlohmann::json& j, ProblemRecord& out, std::string& err)
		{
			out = ProblemRecord{};
			if (!j.is_object())
			{
				err = "question_not_object";
				return false;
			}
			if (!j.contains("type") || !j["type"].is_number_integer() || j["type"].is_boolean())
			{
				err = "invalid_type";
				return false;
			}
			out.type = j["type"].get<int>();
			if (out.type < 0 || out.type > 2)
			{
				err = "invalid_type";
				return false;
			}
			out.level = 1;
			if (j.contains("level") && !j["level"].is_null())
			{
				if (!j["level"].is_number_integer() || j["level"].is_boolean())
				{
					err = "invalid_level";
					return false;
				}
				out.level = j["level"].get<int>();
			}
			else if (j.contains("complexity") && !j["complexity"].is_null())
			{
				if (!j["complexity"].is_number_integer() || j["complexity"].is_boolean())
				{
					err = "invalid_level";
					return false;
				}
				out.level = j["complexity"].get<int>();
			}
			if (out.level < 0 || out.level > 3)
			{
				err = "invalid_level";
				return false;
			}
			if (!parse_bounded_string(j, "uid", 64, false, out.uid, err)) return false;
			std::string raw_status;
			if (!parse_bounded_string(j, "status", 16, false, raw_status, err)) return false;
			if (!is_problem_status_valid(raw_status))
			{
				err = "invalid_status";
				return false;
			}
			out.status = effective_problem_status(raw_status);
			if (!parse_bounded_string(j, "content", 16384, true, out.stem, err)) return false;
			if (!parse_bounded_string(j, "answer", 4096, true, out.answer, err)) return false;
			if (!has_non_ws(out.answer))
			{
				err = "empty_answer";
				return false;
			}
			if (!parse_bounded_string(j, "author", 64, false, out.author, err)) return false;
			if (!parse_bounded_string(j, "updated_by", 64, false, out.updated_by, err)) return false;
			if (!parse_bounded_string(j, "notes", 8192, true, out.notes, err)) return false;
			if (!parse_bounded_string(j, "image", 128, false, out.image, err)) return false;
			if (!out.image.empty())
			{
				if (!media::is_valid_media_filename(out.image) || !media::is_image_extension(out.image))
				{
					err = "invalid_image_filename";
					return false;
				}
				out.image = media::normalize_media_filename(out.image);
			}
			if (!parse_bounded_string(j, "audio", 128, false, out.audio, err)) return false;
			if (!out.audio.empty())
			{
				if (!media::is_valid_media_filename(out.audio) || !media::is_audio_extension(out.audio))
				{
					err = "invalid_audio_filename";
					return false;
				}
				out.audio = media::normalize_media_filename(out.audio);
			}
			auto parse_time = [&](const char* key, double& dst) -> bool {
				dst = 0.0;
				if (!j.contains(key) || j[key].is_null()) return true;
				if (!j[key].is_number() || j[key].is_boolean()) { err = std::string("invalid_") + key; return false; }
				const double v = j[key].get<double>();
				if (!std::isfinite(v) || v < 0.0 || v > 86400.0) { err = std::string("invalid_") + key; return false; }
				dst = v;
				return true;
			};
			if (!parse_time("audio_start", out.audio_start) || !parse_time("audio_end", out.audio_end))
				return false;
			if (out.audio_end > 0.0 && out.audio_end <= out.audio_start)
			{
				err = "invalid_audio_clip_range";
				return false;
			}
			if (j.contains("tags") && !j["tags"].is_null())
			{
				if (!j["tags"].is_array() || j["tags"].size() > 16)
				{
					err = "invalid_tags";
					return false;
				}
				for (const auto& t : j["tags"])
				{
					if (!t.is_string()) { err = "invalid_tags"; return false; }
					const std::string s = trim_copy(t.get<std::string>());
					if (!is_valid_utf8(s) || s.empty() || s.size() > 64) { err = "invalid_tags"; return false; }
					if (std::find(out.tags.begin(), out.tags.end(), s) == out.tags.end())
						out.tags.push_back(s);
				}
			}
			if (!has_non_ws(out.stem) && out.image.empty() && out.audio.empty())
			{
				err = "empty_content";
				return false;
			}
			if (out.type == 0)
			{
				if (j.contains("option_images") && !j["option_images"].is_null())
				{
					const auto& arr = j["option_images"];
					if (!arr.is_array() || arr.size() != 4) { err = "invalid_option_images"; return false; }
					for (size_t i = 0; i < 4; ++i)
					{
						if (arr[i].is_null()) continue;
						if (!arr[i].is_string()) { err = "invalid_option_images"; return false; }
						const std::string val = arr[i].get<std::string>();
						if (val.empty()) continue;
						if (!media::is_valid_media_filename(val) || !media::is_image_extension(val))
						{
							err = "invalid_option_image_filename";
							return false;
						}
						out.option_images[i] = media::normalize_media_filename(val);
					}
				}
				if (!j.contains("options") || !j["options"].is_array() || j["options"].size() != 4)
				{
					err = "invalid_options";
					return false;
				}
				out.lines.reserve(4);
				for (size_t i = 0; i < 4; ++i)
				{
					if (!j["options"][i].is_string()) { err = "invalid_options"; return false; }
					const std::string val = j["options"][i].get<std::string>();
					if (!is_valid_utf8(val) || val.size() > 4096) { err = "invalid_options"; return false; }
					if (!has_non_ws(val) && out.option_images[i].empty()) { err = "empty_option"; return false; }
					out.lines.push_back(val);
				}
			}
			else if (out.type == 2)
			{
				if (!j.contains("info") || !j["info"].is_array() || j["info"].size() != 4)
				{
					err = "invalid_info";
					return false;
				}
				out.lines.reserve(4);
				for (size_t i = 0; i < 4; ++i)
				{
					if (!j["info"][i].is_string()) { err = "invalid_info"; return false; }
					const std::string val = j["info"][i].get<std::string>();
					if (!is_valid_utf8(val) || val.size() > 4096 || !has_non_ws(val)) { err = "invalid_info"; return false; }
					out.lines.push_back(val);
				}
			}
			return true;
		}

		// Compare all conflict-relevant fields (ignoring author/updated_by attribution-only drift).
		bool records_semantically_equal_for_merge(const ProblemRecord& a, const ProblemRecord& b)
		{
			if (a.type != b.type) return false;
			if (bank_ops::compute_problem_content_hash(a) != bank_ops::compute_problem_content_hash(b))
				return false;
			if (a.level != b.level) return false;
			if (effective_problem_status(a.status) != effective_problem_status(b.status)) return false;
			if (a.tags != b.tags) return false;
			if (a.notes != b.notes) return false;
			return true;
		}

		nlohmann::json record_summary_json(const ProblemRecord& rec, int used)
		{
			nlohmann::json obj;
			obj["type"] = rec.type;
			obj["id"] = rec.id;
			obj["uid"] = rec.uid;
			obj["status"] = effective_problem_status(rec.status);
			obj["level"] = rec.level;
			obj["content"] = rec.stem;
			obj["answer"] = rec.answer;
			if (rec.type == 0)
			{
				obj["options"] = rec.lines;
				obj["option_images"] = rec.option_images;
			}
			else if (rec.type == 2)
			{
				obj["info"] = rec.lines;
			}
			obj["tags"] = rec.tags;
			obj["author"] = rec.author;
			obj["updated_by"] = rec.updated_by;
			obj["notes"] = rec.notes;
			obj["image"] = rec.image;
			obj["audio"] = rec.audio;
			obj["audio_start"] = rec.audio_start;
			obj["audio_end"] = rec.audio_end;
			obj["used"] = (used != 0);
			return obj;
		}

		struct StreamToStringCtx
		{
			std::string buf;
			uint64_t limit = 0;
			bool exceeded = false;
		};

		size_t stream_to_string_cb(void* opaque, mz_uint64, const void* data, size_t n)
		{
			auto* ctx = static_cast<StreamToStringCtx*>(opaque);
			if (ctx->buf.size() + n > ctx->limit)
			{
				ctx->exceeded = true;
				return 0;
			}
			ctx->buf.append(static_cast<const char*>(data), n);
			return n;
		}

		struct StreamToHashCtx
		{
			BCRYPT_ALG_HANDLE alg = nullptr;
			BCRYPT_HASH_HANDLE hash = nullptr;
			std::vector<uint8_t> obj_buf;
			std::array<uint8_t, 32> header{};
			size_t header_len = 0;
			uint64_t written = 0;
			uint64_t entry_limit = 0;
			uint64_t comp_size = 0;
			uint64_t* total_written = nullptr;
			uint64_t total_limit = 0;
			std::ofstream* file_out = nullptr;
			bool check_ratio = true;
			bool limit_exceeded = false;
			bool total_limit_exceeded = false;
			bool ratio_exceeded = false;
			bool io_failed = false;

			~StreamToHashCtx()
			{
				if (hash) BCryptDestroyHash(hash);
				if (alg) BCryptCloseAlgorithmProvider(alg, 0);
			}

			bool init()
			{
				if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0)
					return false;
				DWORD obj_len = 0, cb_res = 0;
				if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_len), sizeof(obj_len), &cb_res, 0) != 0)
					return false;
				obj_buf.resize(obj_len);
				return BCryptCreateHash(alg, &hash, obj_buf.data(), obj_len, nullptr, 0, 0) == 0;
			}

			bool finalize(std::string& out_hex)
			{
				std::array<uint8_t, 32> digest{};
				if (BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) != 0)
					return false;
				out_hex = bytes_to_lower_hex(digest.data(), digest.size());
				return true;
			}
		};

		size_t stream_to_hash_cb(void* opaque, mz_uint64, const void* data, size_t n)
		{
			auto* ctx = static_cast<StreamToHashCtx*>(opaque);
			if (n == 0)
				return 0;
			if (ctx->written + n > ctx->entry_limit)
			{
				ctx->limit_exceeded = true;
				return 0;
			}
			if (ctx->total_written && (*ctx->total_written + n > ctx->total_limit))
			{
				ctx->total_limit_exceeded = true;
				ctx->limit_exceeded = true;
				return 0;
			}
			const uint64_t next_written = ctx->written + n;
			if (ctx->check_ratio && next_written > 1024ULL * 1024ULL)
			{
				const double denom = static_cast<double>((std::max)(ctx->comp_size, static_cast<uint64_t>(1)));
				if (static_cast<double>(next_written) / denom > kMaxCompressionRatio)
				{
					ctx->ratio_exceeded = true;
					return 0;
				}
			}
			const auto* bytes = static_cast<const uint8_t*>(data);
			if (ctx->header_len < ctx->header.size())
			{
				const size_t copy_n = (std::min)(n, ctx->header.size() - ctx->header_len);
				std::memcpy(ctx->header.data() + ctx->header_len, bytes, copy_n);
				ctx->header_len += copy_n;
			}
			if (BCryptHashData(ctx->hash, const_cast<PUCHAR>(bytes), static_cast<ULONG>(n), 0) != 0)
			{
				ctx->io_failed = true;
				return 0;
			}
			if (ctx->file_out)
			{
				ctx->file_out->write(reinterpret_cast<const char*>(bytes), static_cast<std::streamsize>(n));
				if (!ctx->file_out->good())
				{
					ctx->io_failed = true;
					return 0;
				}
			}
			ctx->written = next_written;
			if (ctx->total_written)
				*ctx->total_written += n;
			return n;
		}

		struct ZipReaderGuard
		{
			mz_zip_archive zip{};
			FILE* fp = nullptr;
			bool initialized = false;
			~ZipReaderGuard()
			{
				if (initialized)
					mz_zip_reader_end(&zip);
				if (fp)
					std::fclose(fp);
			}
		};

		struct ZipWriterGuard
		{
			mz_zip_archive zip{};
			FILE* fp = nullptr;
			bool initialized = false;
			~ZipWriterGuard()
			{
				if (initialized)
					mz_zip_writer_end(&zip);
				if (fp)
					std::fclose(fp);
			}
		};

		bool open_zip_reader_wide(const std::filesystem::path& path, ZipReaderGuard& guard, std::string& out_error, int& out_status)
		{
			std::error_code ec;
			if (!std::filesystem::is_regular_file(path, ec) || ec)
			{
				out_error = "package_file_missing";
				out_status = 404;
				return false;
			}
			const uint64_t fsize = std::filesystem::file_size(path, ec);
			if (ec || fsize == 0)
			{
				out_error = "package_file_empty";
				out_status = 400;
				return false;
			}
			if (fsize > kMaxPackageBytes)
			{
				out_error = "package_too_large";
				out_status = 413;
				return false;
			}
			if (_wfopen_s(&guard.fp, path.c_str(), L"rb") != 0 || !guard.fp)
			{
				guard.fp = nullptr;
				out_error = "package_open_failed";
				out_status = 400;
				return false;
			}
			mz_zip_zero_struct(&guard.zip);
			if (!mz_zip_reader_init_cfile(&guard.zip, guard.fp, fsize, 0))
			{
				out_error = "invalid_zip_archive";
				out_status = 400;
				return false;
			}
			guard.initialized = true;
			return true;
		}

		struct ParsedPackageInternal
		{
			std::vector<ProblemRecord> questions;
			std::unordered_map<std::string, mz_uint> media_entries; // filename -> zip index
			std::set<std::string> referenced_media;
		};

		void inspect_package_zip_impl(
			const std::filesystem::path& zip_path,
			const problem_list& live_bank,
			ZipReaderGuard& reader,
			PackageInspectReport& out_report,
			ParsedPackageInternal& out_internal)
		{
			out_report = PackageInspectReport{};
			out_internal = ParsedPackageInternal{};

			if (!open_zip_reader_wide(zip_path, reader, out_report.error, out_report.http_status))
				return;

			const mz_uint num_files = mz_zip_reader_get_num_files(&reader.zip);
			if (num_files > kMaxArchiveEntries)
			{
				out_report.error = "zip_bomb_too_many_entries";
				out_report.http_status = 413;
				return;
			}

			bool has_manifest = false;
			mz_uint manifest_idx = 0;
			mz_zip_archive_file_stat manifest_stat{};
			std::unordered_set<std::string> seen_entries;
			uint64_t declared_total = 0;

			for (mz_uint i = 0; i < num_files; ++i)
			{
				mz_zip_archive_file_stat st{};
				if (!mz_zip_reader_file_stat(&reader.zip, i, &st))
				{
					out_report.error = "invalid_zip_entry";
					out_report.http_status = 400;
					return;
				}
				const std::string entry_name(st.m_filename);
				if (!is_safe_entry_name(entry_name))
				{
					out_report.error = "zip_slip_detected";
					out_report.http_status = 400;
					return;
				}
				if (is_unix_symlink_attr(st))
				{
					out_report.error = "zip_symlink_rejected";
					out_report.http_status = 400;
					return;
				}
				if (st.m_is_encrypted)
				{
					out_report.error = "zip_encrypted_unsupported";
					out_report.http_status = 400;
					return;
				}
				if (!seen_entries.insert(entry_name).second)
				{
					out_report.error = "zip_duplicate_entry";
					out_report.http_status = 400;
					return;
				}
				if (st.m_is_directory)
				{
					if (entry_name != "media/")
					{
						out_report.bad_media.push_back({ entry_name, "unexpected_directory" });
					}
					continue;
				}
				if (!st.m_is_supported)
				{
					out_report.error = "zip_unsupported_method";
					out_report.http_status = 400;
					return;
				}
				if (st.m_uncomp_size > kMaxSingleUncompressedBytes)
				{
					out_report.error = "zip_bomb_entry_too_large";
					out_report.http_status = 413;
					return;
				}
				const bool is_media_entry = (entry_name.rfind("media/", 0) == 0);
				if (!is_media_entry && st.m_uncomp_size > 1024ULL * 1024ULL)
				{
					const double denom = static_cast<double>((std::max)(st.m_comp_size, static_cast<mz_uint64>(1)));
					if (static_cast<double>(st.m_uncomp_size) / denom > kMaxCompressionRatio)
					{
						out_report.error = "zip_bomb_compression_ratio";
						out_report.http_status = 413;
						return;
					}
				}
				if (declared_total + st.m_uncomp_size > kMaxTotalUncompressedBytes)
				{
					out_report.error = "zip_bomb_total_too_large";
					out_report.http_status = 413;
					return;
				}
				declared_total += st.m_uncomp_size;

				if (entry_name == "manifest.json")
				{
					if (st.m_uncomp_size > kMaxManifestBytes)
					{
						out_report.error = "manifest_too_large";
						out_report.http_status = 413;
						return;
					}
					has_manifest = true;
					manifest_idx = i;
					manifest_stat = st;
				}
				else if (entry_name.rfind("media/", 0) == 0)
				{
					const std::string fname = entry_name.substr(6);
					if (fname.find('/') != std::string::npos || !media::is_valid_media_filename(fname))
					{
						out_report.bad_media.push_back({ entry_name, "invalid_media_filename" });
						continue;
					}
					const std::string canon_fname = media::normalize_media_filename(fname);
					if (!out_internal.media_entries.emplace(canon_fname, i).second)
					{
						out_report.error = "zip_duplicate_entry";
						out_report.http_status = 400;
						return;
					}
				}
				else
				{
					out_report.bad_media.push_back({ entry_name, "unexpected_entry" });
				}
			}

			out_report.archive_media_count = out_internal.media_entries.size();
			if (!has_manifest)
			{
				out_report.error = "missing_manifest";
				out_report.http_status = 400;
				return;
			}

			// Extract manifest.json strictly bounded
			StreamToStringCtx mctx;
			mctx.limit = kMaxManifestBytes;
			if (!mz_zip_reader_extract_to_callback(&reader.zip, manifest_idx, stream_to_string_cb, &mctx, 0))
			{
				out_report.error = mctx.exceeded ? "manifest_too_large" : "manifest_extract_failed";
				out_report.http_status = mctx.exceeded ? 413 : 400;
				return;
			}
			if (mctx.buf.size() > 1024u * 1024u)
			{
				const double denom = static_cast<double>((std::max)(manifest_stat.m_comp_size, static_cast<mz_uint64>(1)));
				if (static_cast<double>(mctx.buf.size()) / denom > kMaxCompressionRatio)
				{
					out_report.error = "zip_bomb_compression_ratio";
					out_report.http_status = 413;
					return;
				}
			}

			const nlohmann::json manifest = nlohmann::json::parse(mctx.buf, nullptr, false);
			if (!manifest.is_object())
			{
				out_report.error = "invalid_manifest_json";
				out_report.http_status = 400;
				return;
			}
			if (!manifest.contains("schema_version") || !manifest["schema_version"].is_number_integer() || manifest["schema_version"].is_boolean())
			{
				out_report.error = "invalid_schema_version";
				out_report.http_status = 400;
				return;
			}
			out_report.schema_version = manifest["schema_version"].get<int>();
			if (out_report.schema_version != kSchemaVersion)
			{
				out_report.error = "unsupported_schema_version";
				out_report.http_status = 400;
				return;
			}
			if (manifest.contains("exported_at") && manifest["exported_at"].is_string())
				out_report.exported_at = manifest["exported_at"].get<std::string>();
			if (manifest.contains("exporter") && manifest["exporter"].is_string())
				out_report.exporter = manifest["exporter"].get<std::string>();
			if (manifest.contains("notes") && manifest["notes"].is_string())
				out_report.notes = manifest["notes"].get<std::string>();

			if (!manifest.contains("questions") || !manifest["questions"].is_array())
			{
				out_report.error = "invalid_manifest_questions";
				out_report.http_status = 400;
				return;
			}

			std::unordered_map<std::string, std::pair<uint64_t, std::string>> manifest_media_meta;
			if (manifest.contains("media") && manifest["media"].is_array())
			{
				for (const auto& m : manifest["media"])
				{
					if (!m.is_object()) continue;
					const std::string fn = json_string_or_empty(m, "filename");
					const std::string sha = to_lower_ascii(json_string_or_empty(m, "sha256"));
					const uint64_t sz = (m.contains("size") && m["size"].is_number_unsigned() && !m["size"].is_boolean())
						? m["size"].get<uint64_t>() : 0;
					if (!fn.empty())
						manifest_media_meta[media::normalize_media_filename(fn)] = { sz, sha };
				}
			}

			std::unordered_set<std::string> pkg_uids;
			const auto& qarr = manifest["questions"];
			for (size_t i = 0; i < qarr.size(); ++i)
			{
				ProblemRecord rec;
				std::string qerr;
				if (!parse_manifest_question(qarr[i], rec, qerr))
				{
					const std::string uid = (qarr[i].is_object() && qarr[i].contains("uid") && qarr[i]["uid"].is_string())
						? qarr[i]["uid"].get<std::string>() : "";
					out_report.invalid_questions.push_back({ i, uid, qerr });
					continue;
				}
				if (!rec.uid.empty() && !pkg_uids.insert(rec.uid).second)
					out_report.duplicate_uids.push_back(rec.uid);
				if (effective_problem_status(rec.status) == "draft")
					++out_report.draft_count;
				collect_referenced_media(rec, out_internal.referenced_media);
				out_internal.questions.push_back(std::move(rec));
			}
			out_report.question_count = qarr.size();
			out_report.referenced_media_count = out_internal.referenced_media.size();

			// Check missing and unreferenced media
			for (const auto& ref : out_internal.referenced_media)
			{
				if (out_internal.media_entries.find(ref) == out_internal.media_entries.end())
					out_report.missing_media.push_back(ref);
			}
			for (const auto& kv : out_internal.media_entries)
			{
				if (out_internal.referenced_media.find(kv.first) == out_internal.referenced_media.end())
					out_report.unreferenced_media.push_back(kv.first);
			}
			std::sort(out_report.unreferenced_media.begin(), out_report.unreferenced_media.end());

			// Stream-verify every media file in archive (size, magic, real SHA-256, compression ratio)
			uint64_t total_streamed = mctx.buf.size();
			for (const auto& kv : out_internal.media_entries)
			{
				const std::string& fname = kv.first;
				const mz_uint entry_idx = kv.second;
				mz_zip_archive_file_stat st{};
				if (!mz_zip_reader_file_stat(&reader.zip, entry_idx, &st))
				{
					out_report.bad_media.push_back({ "media/" + fname, "stat_failed" });
					continue;
				}
				const std::string canonical_ext = media::normalize_extension(fname);
				const uint64_t max_allowed = media::max_bytes_for_extension(canonical_ext);
				StreamToHashCtx hctx;
				if (!hctx.init())
				{
					out_report.error = "sha256_init_failed";
					out_report.http_status = 500;
					return;
				}
				hctx.entry_limit = (std::min)(max_allowed, kMaxSingleUncompressedBytes);
				hctx.comp_size = st.m_comp_size;
				hctx.total_written = &total_streamed;
				hctx.total_limit = kMaxTotalUncompressedBytes;
				hctx.check_ratio = false; // Bounded by strict per-media-type & total byte limits + SHA-256; quiet WAVs legitimately exceed 100:1.

				if (!mz_zip_reader_extract_to_callback(&reader.zip, entry_idx, stream_to_hash_cb, &hctx, 0))
				{
					if (hctx.ratio_exceeded || hctx.limit_exceeded || hctx.total_limit_exceeded)
					{
						if (hctx.total_limit_exceeded || total_streamed >= kMaxTotalUncompressedBytes)
						{
							out_report.error = "zip_bomb_total_too_large";
							out_report.http_status = 413;
							return;
						}
						if (hctx.ratio_exceeded)
						{
							out_report.error = "zip_bomb_compression_ratio";
							out_report.http_status = 413;
							return;
						}
						out_report.bad_media.push_back({ "media/" + fname, media::is_image_extension(canonical_ext) ? "image_too_large" : "audio_too_large" });
					}
					else
					{
						out_report.bad_media.push_back({ "media/" + fname, "extract_failed" });
					}
					continue;
				}
				if (hctx.written == 0)
				{
					out_report.bad_media.push_back({ "media/" + fname, "empty_media_file" });
					continue;
				}
				std::string sniffed_ext;
				if (!media::sniff_media_extension(hctx.header.data(), hctx.header_len, sniffed_ext) || sniffed_ext != canonical_ext)
				{
					out_report.bad_media.push_back({ "media/" + fname, "media_magic_mismatch" });
					continue;
				}
				std::string actual_sha;
				if (!hctx.finalize(actual_sha))
				{
					out_report.bad_media.push_back({ "media/" + fname, "sha256_failed" });
					continue;
				}
				const std::string expected_sha = fname.substr(0, 64);
				if (actual_sha != expected_sha)
				{
					out_report.bad_media.push_back({ "media/" + fname, "media_sha256_mismatch" });
					continue;
				}
				auto meta_it = manifest_media_meta.find(fname);
				if (meta_it != manifest_media_meta.end())
				{
					if (!meta_it->second.second.empty() && meta_it->second.second != actual_sha)
					{
						out_report.bad_media.push_back({ "media/" + fname, "manifest_sha256_mismatch" });
						continue;
					}
					if (meta_it->second.first > 0 && meta_it->second.first != hctx.written)
					{
						out_report.bad_media.push_back({ "media/" + fname, "manifest_size_mismatch" });
						continue;
					}
				}
			}

			// Diff against live_bank by uid & content_hash
			std::unordered_map<std::string, std::pair<ProblemRecord, int>> local_by_uid;
			std::unordered_set<std::string> local_content_hashes;
			auto index_local = [&](int type, const auto& list) {
				for (const auto& [p, used] : list)
				{
					const ProblemRecord rec = bank_ops::to_record(type, p);
					local_content_hashes.insert(bank_ops::compute_problem_content_hash(rec));
					if (!rec.uid.empty())
						local_by_uid[rec.uid] = { rec, used };
				}
			};
			index_local(0, live_bank.choice_problems);
			index_local(1, live_bank.completion_problems);
			index_local(2, live_bank.info_problems);

			std::unordered_set<std::string> seen_incoming_content;
			for (const auto& inc : out_internal.questions)
			{
				const std::string inc_chash = bank_ops::compute_problem_content_hash(inc);
				if (!inc.uid.empty())
				{
					auto uit = local_by_uid.find(inc.uid);
					if (uit != local_by_uid.end())
					{
						const ProblemRecord& local_rec = uit->second.first;
						const int local_used = uit->second.second;
						if (records_semantically_equal_for_merge(local_rec, inc))
						{
							++out_report.unchanged_count;
						}
						else
						{
							PackageConflict c;
							c.uid = inc.uid;
							c.local_type = local_rec.type;
							c.local_id = local_rec.id;
							c.local_used = (local_used != 0);
							c.local_record = local_rec;
							c.incoming_record = inc;
							c.local_content_hash = bank_ops::compute_problem_content_hash(local_rec);
							c.local_revision_hash = bank_ops::compute_problem_revision_hash(local_rec);
							c.incoming_content_hash = inc_chash;
							if (local_used != 0)
							{
								c.overwrite_allowed = false;
								c.overwrite_block_reason = "problem_in_use";
							}
							else if (local_rec.type != inc.type)
							{
								c.overwrite_allowed = false;
								c.overwrite_block_reason = "type_mismatch";
							}
							else
							{
								c.overwrite_allowed = true;
							}
							out_report.conflicts.push_back(std::move(c));
							++out_report.conflict_count;
						}
						continue;
					}
				}
				// No matching local uid -> fall back to content_hash dedup
				if (local_content_hashes.count(inc_chash) > 0 || !seen_incoming_content.insert(inc_chash).second)
					++out_report.unchanged_count;
				else
					++out_report.new_count;
			}

			out_report.ok = true;
			out_report.http_status = 200;
			out_report.can_merge = out_report.missing_media.empty()
				&& out_report.bad_media.empty()
				&& out_report.invalid_questions.empty()
				&& out_report.duplicate_uids.empty();
		}

		template <typename T>
		void assign_record_to_problem(const ProblemRecord& rec, int id, T& p)
		{
			p = T{};
			p.id = id;
			p.content = rec.stem;
			p.answer = rec.answer;
			p.complexity = rec.level;
			p.tags = rec.tags;
			p.uid = rec.uid;
			p.status = effective_problem_status(rec.status);
			p.author = rec.author;
			p.updated_by = rec.updated_by;
			p.notes = rec.notes;
			p.image = rec.image;
			p.audio = rec.audio;
			p.audio_start = rec.audio_start;
			p.audio_end = rec.audio_end;
			if constexpr (std::is_same_v<T, problem_choice>)
			{
				p.options = rec.lines;
				p.option_images = rec.option_images;
			}
			else if constexpr (std::is_same_v<T, problem_info>)
			{
				p.info = rec.lines;
			}
		}

		template <typename T>
		int next_problem_id(const std::vector<std::pair<T, int>>& list)
		{
			int max_id = 0;
			for (const auto& [p, u] : list)
			{
				(void)u;
				if (p.id > max_id)
					max_id = p.id;
			}
			return max_id + 1;
		}
	}

	nlohmann::json inspect_report_to_json(const PackageInspectReport& r)
	{
		nlohmann::json j;
		j["ok"] = r.ok;
		j["can_merge"] = r.can_merge;
		j["error"] = r.error;
		j["schema_version"] = r.schema_version;
		j["exported_at"] = r.exported_at;
		j["exporter"] = r.exporter;
		j["notes"] = r.notes;
		j["question_count"] = r.question_count;
		j["draft_count"] = r.draft_count;
		j["new_count"] = r.new_count;
		j["unchanged_count"] = r.unchanged_count;
		j["conflict_count"] = r.conflict_count;
		j["referenced_media_count"] = r.referenced_media_count;
		j["archive_media_count"] = r.archive_media_count;
		j["missing_media"] = r.missing_media;
		j["unreferenced_media"] = r.unreferenced_media;
		j["duplicate_uids"] = r.duplicate_uids;

		nlohmann::json bad = nlohmann::json::array();
		for (const auto& b : r.bad_media)
			bad.push_back({ { "entry", b.entry }, { "error", b.error } });
		j["bad_media"] = bad;

		nlohmann::json inv = nlohmann::json::array();
		for (const auto& q : r.invalid_questions)
			inv.push_back({ { "index", q.index }, { "uid", q.uid }, { "error", q.error } });
		j["invalid_questions"] = inv;

		nlohmann::json confs = nlohmann::json::array();
		for (const auto& c : r.conflicts)
		{
			confs.push_back({
				{ "uid", c.uid },
				{ "local_type", c.local_type },
				{ "local_id", c.local_id },
				{ "local_used", c.local_used },
				{ "overwrite_allowed", c.overwrite_allowed },
				{ "overwrite_block_reason", c.overwrite_block_reason },
				{ "local_content_hash", c.local_content_hash },
				{ "local_revision_hash", c.local_revision_hash },
				{ "incoming_content_hash", c.incoming_content_hash },
				{ "local", record_summary_json(c.local_record, c.local_used ? 1 : 0) },
				{ "incoming", record_summary_json(c.incoming_record, 0) }
			});
		}
		j["conflicts"] = confs;
		return j;
	}

	ExportResult export_bank_package(
		const problem_list& bank,
		const std::string& problem_dir,
		const PackageFilter& filter,
		const std::filesystem::path& output_zip,
		std::ostream& log)
	{
		ExportResult res;
		nlohmann::json questions_json = nlohmann::json::array();
		std::set<std::string> media_set;

		auto collect = [&](int type, const auto& list) {
			for (const auto& [p, used] : list)
			{
				(void)used;
				const ProblemRecord rec = bank_ops::to_record(type, p);
				if (!matches_export_filter(rec, filter))
					continue;
				collect_referenced_media(rec, media_set);
				questions_json.push_back(problem_record_to_manifest_json(rec));
			}
		};
		collect(0, bank.choice_problems);
		collect(1, bank.completion_problems);
		collect(2, bank.info_problems);

		// Verify every referenced media file exists before creating the archive
		struct MediaFileEntry
		{
			std::string filename;
			std::filesystem::path path;
			std::string ext;
			uint64_t size = 0;
			std::string sha256;
		};
		std::vector<MediaFileEntry> media_files;
		media_files.reserve(media_set.size());
		nlohmann::json media_json = nlohmann::json::array();

		for (const auto& fname : media_set)
		{
			const std::filesystem::path full = media::resolve_media_path(problem_dir, fname);
			std::error_code ec;
			if (full.empty() || !std::filesystem::is_regular_file(full, ec) || ec)
			{
				res.http_status = 500;
				res.error = "missing_media_for_export:" + fname;
				return res;
			}
			MediaFileEntry mf;
			mf.filename = fname;
			mf.path = full;
			mf.ext = media::normalize_extension(fname);
			if (!media::sha256_file_hex(full, mf.sha256, &mf.size))
			{
				res.http_status = 500;
				res.error = "media_read_failed:" + fname;
				return res;
			}
			const std::string expected_sha = media::normalize_media_filename(fname).substr(0, 64);
			if (mf.sha256 != expected_sha)
			{
				res.http_status = 500;
				res.error = "media_hash_mismatch:" + fname;
				return res;
			}
			mf.filename = media::normalize_media_filename(fname);
			media_json.push_back({
				{ "filename", mf.filename },
				{ "sha256", mf.sha256 },
				{ "size", mf.size },
				{ "ext", mf.ext },
				{ "mime_type", media::mime_type_for_extension(mf.ext) }
			});
			media_files.push_back(std::move(mf));
		}

		nlohmann::json manifest;
		manifest["schema_version"] = kSchemaVersion;
		manifest["exported_at"] = current_iso8601_utc();
		if (!filter.exporter.empty()) manifest["exporter"] = filter.exporter;
		if (!filter.notes.empty()) manifest["notes"] = filter.notes;
		manifest["media"] = media_json;
		manifest["questions"] = questions_json;
		const std::string manifest_text = manifest.dump(2);

		std::error_code ec;
		const auto parent = output_zip.parent_path();
		if (!parent.empty())
		{
			std::filesystem::create_directories(parent, ec);
			if (ec)
			{
				res.http_status = 500;
				res.error = "export_dir_create_failed";
				return res;
			}
		}

		const std::string nonce = generate_hex_id();
		const std::filesystem::path tmp_zip = output_zip.wstring() + L"." + utf8_to_fs_path(nonce).wstring() + L".tmp";
		{
			ZipWriterGuard writer;
			if (_wfopen_s(&writer.fp, tmp_zip.c_str(), L"wb") != 0 || !writer.fp)
			{
				writer.fp = nullptr;
				res.http_status = 500;
				res.error = "export_open_failed";
				return res;
			}
			mz_zip_zero_struct(&writer.zip);
			if (!mz_zip_writer_init_cfile(&writer.zip, writer.fp, 0))
			{
				DeleteFileW(tmp_zip.c_str());
				res.http_status = 500;
				res.error = "zip_writer_init_failed";
				return res;
			}
			writer.initialized = true;

			if (!mz_zip_writer_add_mem_ex(&writer.zip, "manifest.json",
				manifest_text.data(), manifest_text.size(),
				nullptr, 0, static_cast<mz_uint>(MZ_DEFAULT_LEVEL), 0, 0))
			{
				DeleteFileW(tmp_zip.c_str());
				res.http_status = 500;
				res.error = "zip_write_manifest_failed";
				return res;
			}

			for (const auto& mf : media_files)
			{
				FILE* mfp = nullptr;
				if (_wfopen_s(&mfp, mf.path.c_str(), L"rb") != 0 || !mfp)
				{
					DeleteFileW(tmp_zip.c_str());
					res.http_status = 500;
					res.error = "media_open_failed:" + mf.filename;
					return res;
				}
				const mz_uint comp_level = static_cast<mz_uint>((mf.ext == "wav") ? MZ_DEFAULT_LEVEL : MZ_NO_COMPRESSION);
				const std::string archive_path = "media/" + mf.filename;
				const mz_bool added = mz_zip_writer_add_cfile(
					&writer.zip, archive_path.c_str(), mfp, mf.size,
					nullptr, nullptr, 0, comp_level, nullptr, 0, nullptr, 0);
				std::fclose(mfp);
				if (!added)
				{
					DeleteFileW(tmp_zip.c_str());
					res.http_status = 500;
					res.error = "zip_write_media_failed:" + mf.filename;
					return res;
				}
			}

			if (!mz_zip_writer_finalize_archive(&writer.zip))
			{
				DeleteFileW(tmp_zip.c_str());
				res.http_status = 500;
				res.error = "zip_finalize_failed";
				return res;
			}
		}

		if (!MoveFileExW(tmp_zip.c_str(), output_zip.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
		{
			DeleteFileW(tmp_zip.c_str());
			res.http_status = 500;
			res.error = "export_commit_failed";
			return res;
		}

		if (!media::sha256_file_hex(output_zip, res.sha256, &res.zip_size))
		{
			res.http_status = 500;
			res.error = "export_hash_failed";
			return res;
		}

		res.ok = true;
		res.question_count = questions_json.size();
		res.media_count = media_files.size();
		res.http_status = 200;
		log << "[EXPORT] Exported package: " << res.question_count << " questions, "
			<< res.media_count << " media files, " << res.zip_size << " bytes" << std::endl;
		return res;
	}

	void inspect_package_zip(
		const std::filesystem::path& zip_path,
		const problem_list& live_bank,
		const std::string& problem_dir,
		PackageInspectReport& out_report)
	{
		(void)problem_dir;
		ZipReaderGuard reader;
		ParsedPackageInternal internal;
		inspect_package_zip_impl(zip_path, live_bank, reader, out_report, internal);
	}

	PackageMergeResult merge_package_zip(
		const std::filesystem::path& zip_path,
		const std::map<std::string, std::string>& resolutions,
		const std::string& actor,
		const ProblemBankService& svc,
		problem_list& live_bank,
		problem_list& unused_bank,
		std::ostream& log)
	{
		PackageMergeResult res;
		if (ProblemBankService::is_review_active())
		{
			res.http_status = 409;
			res.error = "review_active";
			return res;
		}
		if (!live_bank.integrity_ok)
		{
			res.http_status = 500;
			res.error = "bank_corrupted";
			return res;
		}

		ZipReaderGuard reader;
		PackageInspectReport report;
		ParsedPackageInternal internal;
		inspect_package_zip_impl(zip_path, live_bank, reader, report, internal);
		if (!report.ok)
		{
			res.http_status = report.http_status;
			res.error = report.error;
			return res;
		}
		if (!report.can_merge)
		{
			res.http_status = 400;
			res.error = "package_validation_failed";
			return res;
		}

		// Validate all requested conflict resolutions before touching disk.
		std::unordered_map<std::string, const PackageConflict*> conflict_map;
		for (const auto& c : report.conflicts)
		{
			conflict_map[c.uid] = &c;
			auto rit = resolutions.find(c.uid);
			const std::string choice = (rit != resolutions.end() && !rit->second.empty()) ? rit->second : "keep";
			if (choice != "keep" && choice != "overwrite" && choice != "save_as_new")
			{
				res.http_status = 400;
				res.error = "invalid_conflict_resolution";
				return res;
			}
			if (choice == "overwrite" && !c.overwrite_allowed)
			{
				res.http_status = 409;
				res.error = c.overwrite_block_reason.empty() ? "overwrite_not_allowed" : c.overwrite_block_reason;
				return res;
			}
		}

		// Build candidate next problem bank in memory
		problem_list next_bank = live_bank;
		std::unordered_map<std::string, std::pair<int, size_t>> uid_index;
		std::unordered_set<std::string> known_content_hashes;
		auto index_next = [&](int type, const auto& list) {
			for (size_t i = 0; i < list.size(); ++i)
			{
				const ProblemRecord rec = bank_ops::to_record(type, list[i].first);
				known_content_hashes.insert(bank_ops::compute_problem_content_hash(rec));
				if (!rec.uid.empty())
					uid_index[rec.uid] = { type, i };
			}
		};
		index_next(0, next_bank.choice_problems);
		index_next(1, next_bank.completion_problems);
		index_next(2, next_bank.info_problems);

		auto append_rec = [&](ProblemRecord rec) {
			if (rec.uid.empty())
				rec.uid = generate_uuid_v4();
			if (rec.updated_by.empty())
				rec.updated_by = actor.empty() ? rec.author : actor;
			if (rec.author.empty() && !actor.empty())
				rec.author = actor;
			known_content_hashes.insert(bank_ops::compute_problem_content_hash(rec));
			if (rec.type == 0)
			{
				problem_choice p;
				assign_record_to_problem(rec, next_problem_id(next_bank.choice_problems), p);
				uid_index[p.uid] = { 0, next_bank.choice_problems.size() };
				next_bank.choice_problems.emplace_back(std::move(p), 0);
			}
			else if (rec.type == 1)
			{
				problem_completion p;
				assign_record_to_problem(rec, next_problem_id(next_bank.completion_problems), p);
				uid_index[p.uid] = { 1, next_bank.completion_problems.size() };
				next_bank.completion_problems.emplace_back(std::move(p), 0);
			}
			else
			{
				problem_info p;
				assign_record_to_problem(rec, next_problem_id(next_bank.info_problems), p);
				uid_index[p.uid] = { 2, next_bank.info_problems.size() };
				next_bank.info_problems.emplace_back(std::move(p), 0);
			}
		};

		std::set<std::string> media_needed;
		for (const auto& inc : internal.questions)
		{
			const std::string inc_chash = bank_ops::compute_problem_content_hash(inc);
			if (!inc.uid.empty())
			{
				auto cit = conflict_map.find(inc.uid);
				if (cit != conflict_map.end())
				{
					auto rit = resolutions.find(inc.uid);
					const std::string choice = (rit != resolutions.end() && !rit->second.empty()) ? rit->second : "keep";
					if (choice == "keep")
					{
						++res.skipped_count;
						continue;
					}
					if (choice == "save_as_new")
					{
						ProblemRecord copy = inc;
						copy.uid = generate_uuid_v4();
						if (!actor.empty())
							copy.updated_by = actor;
						collect_referenced_media(copy, media_needed);
						append_rec(std::move(copy));
						++res.saved_as_new_count;
						continue;
					}
					// overwrite (already verified overwrite_allowed: unused and same type)
					const auto& loc = uid_index[inc.uid];
					ProblemRecord upd = inc;
					if (upd.author.empty())
						upd.author = cit->second->local_record.author;
					if (!actor.empty())
						upd.updated_by = actor;
					collect_referenced_media(upd, media_needed);
					if (loc.first == 0)
					{
						const int id = next_bank.choice_problems[loc.second].first.id;
						assign_record_to_problem(upd, id, next_bank.choice_problems[loc.second].first);
					}
					else if (loc.first == 1)
					{
						const int id = next_bank.completion_problems[loc.second].first.id;
						assign_record_to_problem(upd, id, next_bank.completion_problems[loc.second].first);
					}
					else
					{
						const int id = next_bank.info_problems[loc.second].first.id;
						assign_record_to_problem(upd, id, next_bank.info_problems[loc.second].first);
					}
					known_content_hashes.insert(inc_chash);
					++res.overwritten_count;
					continue;
				}
				if (uid_index.find(inc.uid) != uid_index.end())
				{
					++res.skipped_count;
					continue;
				}
			}

			if (known_content_hashes.count(inc_chash) > 0)
			{
				++res.skipped_count;
				continue;
			}
			collect_referenced_media(inc, media_needed);
			append_rec(inc);
			++res.added_count;
		}

		// If nothing changed, finish cleanly without touching disk or backup.
		if (res.added_count == 0 && res.overwritten_count == 0 && res.saved_as_new_count == 0)
		{
			res.ok = true;
			res.http_status = 200;
			res.summary = "无新增或变更题目，已跳过 " + std::to_string(res.skipped_count) + " 题。";
			return res;
		}

		// Extract and commit only needed media files (content-addressed, atomic, deduped).
		const std::string extract_nonce = generate_hex_id();
		const std::filesystem::path extract_dir = utf8_to_fs_path(svc.paths().upload_dir)
			/ utf8_to_fs_path("pkg_extract_" + extract_nonce);
		struct ExtractCleanup
		{
			std::filesystem::path dir;
			~ExtractCleanup()
			{
				std::error_code ec;
				if (!dir.empty())
					std::filesystem::remove_all(dir, ec);
			}
		} cleanup{ extract_dir };

		std::error_code ec;
		std::filesystem::create_directories(extract_dir, ec);
		if (ec)
		{
			res.http_status = 500;
			res.error = "extract_dir_create_failed";
			return res;
		}

		uint64_t total_extracted = 0;
		for (const auto& fname : media_needed)
		{
			if (media::media_file_exists(svc.paths().problem_dir, fname))
			{
				++res.media_deduplicated_count;
				continue;
			}
			auto mit = internal.media_entries.find(fname);
			if (mit == internal.media_entries.end())
			{
				res.http_status = 400;
				res.error = "missing_media:" + fname;
				return res;
			}
			mz_zip_archive_file_stat st{};
			if (!mz_zip_reader_file_stat(&reader.zip, mit->second, &st))
			{
				res.http_status = 400;
				res.error = "media_stat_failed:" + fname;
				return res;
			}
			const std::string canonical_ext = media::normalize_extension(fname);
			const std::filesystem::path staged_file = extract_dir / utf8_to_fs_path(fname);
			std::ofstream fout(staged_file, std::ios::binary | std::ios::trunc);
			if (!fout.is_open())
			{
				res.http_status = 500;
				res.error = "media_stage_open_failed";
				return res;
			}
			StreamToHashCtx hctx;
			if (!hctx.init())
			{
				res.http_status = 500;
				res.error = "sha256_init_failed";
				return res;
			}
			hctx.entry_limit = (std::min)(static_cast<uint64_t>(media::max_bytes_for_extension(canonical_ext)), kMaxSingleUncompressedBytes);
			hctx.comp_size = st.m_comp_size;
			hctx.total_written = &total_extracted;
			hctx.total_limit = kMaxTotalUncompressedBytes;
			hctx.file_out = &fout;
			hctx.check_ratio = false;

			const mz_bool ok_ex = mz_zip_reader_extract_to_callback(&reader.zip, mit->second, stream_to_hash_cb, &hctx, 0);
			fout.flush();
			fout.close();
			if (!ok_ex || hctx.io_failed || hctx.limit_exceeded || hctx.total_limit_exceeded || hctx.ratio_exceeded)
			{
				res.http_status = (hctx.limit_exceeded || hctx.total_limit_exceeded || hctx.ratio_exceeded) ? 413 : 500;
				res.error = hctx.total_limit_exceeded ? "zip_bomb_total_too_large" : ("media_extract_failed:" + fname);
				return res;
			}
			const media::MediaStoreResult stored = media::store_media_file(
				svc.paths().problem_dir, staged_file, fname, "", fname.substr(0, 64));
			if (!stored.ok)
			{
				res.http_status = stored.http_status;
				res.error = stored.error;
				return res;
			}
			if (stored.deduplicated)
				++res.media_deduplicated_count;
			else
				++res.media_imported_count;
		}

		// Backup existing bank (if present/valid) then atomically publish updated bank preserving media & review artifacts.
		auto pre_swap_backup = [&]() -> bool {
			const std::filesystem::path idx = utf8_to_fs_path(svc.paths().problem_list_file);
			std::error_code bec;
			if (!std::filesystem::exists(idx, bec) || bec)
				return true;
			if (!svc.backup_unlocked(log))
			{
				log << "[ERROR] Package merge aborted: backup failed." << std::endl;
				return false;
			}
			return true;
		};

		responder_problem_output_handler pub_handler;
		pub_handler.choice_problems = next_bank.choice_problems;
		pub_handler.completion_problems = next_bank.completion_problems;
		pub_handler.info_problems = next_bank.info_problems;
		pub_handler.integrity_ok = true;

		if (!publish_problem_bank(pub_handler, svc.paths().problem_dir, log, pre_swap_backup, true, true))
		{
			res.http_status = 500;
			res.error = "publish_failed";
			return res;
		}

		if (!svc.reload_unlocked(live_bank, unused_bank, log))
		{
			res.http_status = 500;
			res.error = "reload_failed";
			return res;
		}

		res.ok = true;
		res.http_status = 200;
		std::ostringstream ss;
		ss << "合并导入完成：新增 " << res.added_count
			<< "，覆盖 " << res.overwritten_count
			<< "，另存为新题 " << res.saved_as_new_count
			<< "，跳过 " << res.skipped_count
			<< "；媒体导入 " << res.media_imported_count
			<< "，去重复用 " << res.media_deduplicated_count << "。";
		res.summary = ss.str();
		log << "[AUDIT] Package merge by " << (actor.empty() ? "unknown" : actor) << ": " << res.summary << std::endl;
		return res;
	}

	PackageUploadManager::PackageUploadManager(std::string temp_root)
		: temp_root_(std::move(temp_root))
	{
	}

	void PackageUploadManager::set_temp_root(std::string temp_root)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		temp_root_ = std::move(temp_root);
	}

	std::string PackageUploadManager::temp_root() const
	{
		std::lock_guard<std::mutex> lock(mutex_);
		return temp_root_;
	}

	void PackageUploadManager::cleanup_expired_locked(int64_t now_epoch)
	{
		for (auto it = uploads_.begin(); it != uploads_.end();)
		{
			auto s = it->second;
			if (!s || now_epoch - s->last_activity_epoch >= kPackageSessionTtlSeconds)
			{
				if (s)
				{
					std::lock_guard<std::mutex> io_lock(s->io_mutex);
					s->closed = true;
					DeleteFileW(s->part_path.c_str());
				}
				it = uploads_.erase(it);
			}
			else
			{
				++it;
			}
		}
		for (auto it = staged_.begin(); it != staged_.end();)
		{
			if (now_epoch - it->second.last_activity_epoch >= kPackageSessionTtlSeconds)
			{
				DeleteFileW(it->second.zip_path.c_str());
				it = staged_.erase(it);
			}
			else
			{
				++it;
			}
		}
	}

	size_t PackageUploadManager::cleanup_expired()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		const size_t before = uploads_.size() + staged_.size();
		cleanup_expired_locked(now_unix_seconds());
		return before - (uploads_.size() + staged_.size());
	}

	size_t PackageUploadManager::active_upload_count() const
	{
		std::lock_guard<std::mutex> lock(mutex_);
		const int64_t now_epoch = now_unix_seconds();
		size_t active = 0;
		for (const auto& kv : uploads_)
		{
			if (kv.second && now_epoch - kv.second->last_activity_epoch < kPackageSessionTtlSeconds)
				++active;
		}
		return active;
	}

	size_t PackageUploadManager::staged_package_count() const
	{
		std::lock_guard<std::mutex> lock(mutex_);
		const int64_t now_epoch = now_unix_seconds();
		size_t active = 0;
		for (const auto& kv : staged_)
		{
			if (now_epoch - kv.second.last_activity_epoch < kPackageSessionTtlSeconds)
				++active;
		}
		return active;
	}

	bool PackageUploadManager::init_upload(
		const std::string& filename,
		uint64_t total_size,
		const std::string& expected_sha256,
		std::string& out_upload_id,
		size_t& out_chunk_size,
		size_t& out_total_chunks,
		std::string& out_error,
		int& out_http_status)
	{
		out_upload_id.clear();
		out_chunk_size = static_cast<size_t>(kMaxChunkBytes);
		out_total_chunks = 0;

		const size_t base_slash = filename.find_last_of("/\\");
		const std::string base_name = (base_slash == std::string::npos) ? filename : filename.substr(base_slash + 1);
		const size_t dot_pos = base_name.find_last_of('.');
		const bool has_zip_ext = (dot_pos != std::string::npos && dot_pos > 0 && to_lower_ascii(base_name.substr(dot_pos)) == ".zip");
		if (filename.empty() || filename.find("..") != std::string::npos || !has_zip_ext)
		{
			out_error = "invalid_package_filename";
			out_http_status = 400;
			return false;
		}
		if (total_size == 0)
		{
			out_error = "empty_package_file";
			out_http_status = 400;
			return false;
		}
		if (total_size > kMaxPackageBytes)
		{
			out_error = "package_too_large";
			out_http_status = 413;
			return false;
		}
		std::string sha_lower;
		if (!expected_sha256.empty())
		{
			sha_lower = to_lower_ascii(expected_sha256);
			if (!media::is_valid_sha256_hex(sha_lower))
			{
				out_error = "invalid_expected_sha256";
				out_http_status = 400;
				return false;
			}
		}

		std::lock_guard<std::mutex> lock(mutex_);
		const int64_t now_epoch = now_unix_seconds();
		cleanup_expired_locked(now_epoch);
		if (uploads_.size() >= kMaxActivePackageSessions)
		{
			out_error = "too_many_upload_sessions";
			out_http_status = 429;
			return false;
		}

		const std::filesystem::path root = utf8_to_fs_path(temp_root_);
		std::error_code ec;
		std::filesystem::create_directories(root, ec);
		if (ec)
		{
			out_error = "upload_temp_dir_failed";
			out_http_status = 500;
			return false;
		}

		const std::string id = generate_hex_id();
		if (!media::is_valid_upload_id(id))
		{
			out_error = "upload_id_generation_failed";
			out_http_status = 500;
			return false;
		}

		auto s = std::make_shared<UploadSession>();
		s->id = id;
		s->expected_sha256 = sha_lower;
		s->total_size = total_size;
		s->chunk_size = static_cast<size_t>(kMaxChunkBytes);
		s->total_chunks = static_cast<size_t>((total_size + kMaxChunkBytes - 1) / kMaxChunkBytes);
		s->received.assign(s->total_chunks, false);
		s->part_path = root / utf8_to_fs_path("up_" + id + ".part");
		s->last_activity_epoch = now_epoch;

		HANDLE hFile = CreateFileW(s->part_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
		{
			out_error = "upload_temp_file_failed";
			out_http_status = 500;
			return false;
		}
		DWORD dummy_bytes = 0;
		DeviceIoControl(hFile, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &dummy_bytes, nullptr);
		CloseHandle(hFile);

		out_upload_id = s->id;
		out_chunk_size = s->chunk_size;
		out_total_chunks = s->total_chunks;
		uploads_.emplace(s->id, std::move(s));
		out_http_status = 200;
		return true;
	}

	bool PackageUploadManager::write_chunk(
		const std::string& upload_id,
		size_t chunk_index,
		const uint8_t* data,
		size_t size,
		uint64_t& out_received_bytes,
		size_t& out_received_chunks,
		size_t& out_total_chunks,
		std::string& out_error,
		int& out_http_status)
	{
		out_received_bytes = 0;
		out_received_chunks = 0;
		out_total_chunks = 0;

		if (!media::is_valid_upload_id(upload_id))
		{
			out_error = "invalid_upload_id";
			out_http_status = 400;
			return false;
		}
		if (size == 0 || size > kMaxChunkBytes || !data)
		{
			out_error = "invalid_chunk_size";
			out_http_status = (size > kMaxChunkBytes) ? 413 : 400;
			return false;
		}

		std::shared_ptr<UploadSession> s;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			const int64_t now_epoch = now_unix_seconds();
			cleanup_expired_locked(now_epoch);
			auto it = uploads_.find(upload_id);
			if (it == uploads_.end() || !it->second)
			{
				out_error = "upload_session_not_found";
				out_http_status = 404;
				return false;
			}
			s = it->second;
			if (chunk_index >= s->total_chunks)
			{
				out_error = "invalid_chunk_index";
				out_http_status = 400;
				return false;
			}
			const uint64_t offset = static_cast<uint64_t>(chunk_index) * static_cast<uint64_t>(s->chunk_size);
			const uint64_t remaining = s->total_size - offset;
			const size_t expected_size = static_cast<size_t>((std::min)(static_cast<uint64_t>(s->chunk_size), remaining));
			if (size != expected_size)
			{
				out_error = "chunk_size_mismatch";
				out_http_status = 400;
				return false;
			}
			s->last_activity_epoch = now_epoch;
		}

		const uint64_t offset = static_cast<uint64_t>(chunk_index) * static_cast<uint64_t>(s->chunk_size);
		bool ok = false;
		{
			std::lock_guard<std::mutex> io_lock(s->io_mutex);
			if (s->closed)
			{
				out_error = "upload_session_not_found";
				out_http_status = 404;
				return false;
			}
			HANDLE hFile = CreateFileW(s->part_path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (hFile == INVALID_HANDLE_VALUE)
			{
				out_error = "upload_temp_file_missing";
				out_http_status = 500;
				return false;
			}
			LARGE_INTEGER pos{};
			pos.QuadPart = static_cast<LONGLONG>(offset);
			ok = (SetFilePointerEx(hFile, pos, nullptr, FILE_BEGIN) != 0);
			if (ok)
			{
				DWORD written = 0;
				ok = (WriteFile(hFile, data, static_cast<DWORD>(size), &written, nullptr) != 0 && written == static_cast<DWORD>(size));
			}
			CloseHandle(hFile);
		}
		if (!ok)
		{
			out_error = "upload_chunk_write_failed";
			out_http_status = 500;
			return false;
		}

		std::lock_guard<std::mutex> lock(mutex_);
		if (uploads_.find(upload_id) == uploads_.end() || s->closed)
		{
			out_error = "upload_session_not_found";
			out_http_status = 404;
			return false;
		}
		s->received[chunk_index] = true;
		s->last_activity_epoch = now_unix_seconds();
		uint64_t rx_bytes = 0;
		size_t rx_chunks = 0;
		for (size_t i = 0; i < s->total_chunks; ++i)
		{
			if (s->received[i])
			{
				const uint64_t off = static_cast<uint64_t>(i) * static_cast<uint64_t>(s->chunk_size);
				rx_bytes += (std::min)(static_cast<uint64_t>(s->chunk_size), s->total_size - off);
				++rx_chunks;
			}
		}
		out_received_bytes = rx_bytes;
		out_received_chunks = rx_chunks;
		out_total_chunks = s->total_chunks;
		out_http_status = 200;
		return true;
	}

	bool PackageUploadManager::finalize_upload(
		const std::string& upload_id,
		std::string& out_package_id,
		std::filesystem::path& out_zip_path,
		uint64_t& out_size,
		std::string& out_sha256,
		std::string& out_error,
		int& out_http_status)
	{
		out_package_id.clear();
		out_zip_path.clear();
		out_size = 0;
		out_sha256.clear();

		if (!media::is_valid_upload_id(upload_id))
		{
			out_error = "invalid_upload_id";
			out_http_status = 400;
			return false;
		}

		std::shared_ptr<UploadSession> s;
		std::string root_copy;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			cleanup_expired_locked(now_unix_seconds());
			if (staged_.size() >= kMaxActivePackageSessions)
			{
				out_error = "too_many_staged_packages";
				out_http_status = 429;
				return false;
			}
			auto it = uploads_.find(upload_id);
			if (it == uploads_.end() || !it->second)
			{
				out_error = "upload_session_not_found";
				out_http_status = 404;
				return false;
			}
			for (bool got : it->second->received)
			{
				if (!got)
				{
					out_error = "upload_incomplete";
					out_http_status = 409;
					return false;
				}
			}
			s = it->second;
			root_copy = temp_root_;
			uploads_.erase(it);
		}

		std::lock_guard<std::mutex> io_lock(s->io_mutex);
		s->closed = true;
		if (!media::sha256_file_hex(s->part_path, out_sha256, &out_size) || out_size != s->total_size)
		{
			DeleteFileW(s->part_path.c_str());
			out_error = "package_integrity_failed";
			out_http_status = 400;
			return false;
		}
		if (!s->expected_sha256.empty() && out_sha256 != s->expected_sha256)
		{
			DeleteFileW(s->part_path.c_str());
			out_error = "package_sha256_mismatch";
			out_http_status = 400;
			return false;
		}

		const std::string pkg_id = generate_hex_id();
		const std::filesystem::path zip_dst = utf8_to_fs_path(root_copy) / utf8_to_fs_path("pkg_" + pkg_id + ".zip");
		if (!MoveFileExW(s->part_path.c_str(), zip_dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
		{
			DeleteFileW(s->part_path.c_str());
			out_error = "package_finalize_move_failed";
			out_http_status = 500;
			return false;
		}

		{
			std::lock_guard<std::mutex> lock(mutex_);
			cleanup_expired_locked(now_unix_seconds());
			if (staged_.size() >= kMaxActivePackageSessions)
			{
				DeleteFileW(zip_dst.c_str());
				out_error = "too_many_staged_packages";
				out_http_status = 429;
				return false;
			}
			staged_[pkg_id] = StagedPackage{ pkg_id, zip_dst, now_unix_seconds() };
		}
		out_package_id = pkg_id;
		out_zip_path = zip_dst;
		out_http_status = 200;
		return true;
	}

	bool PackageUploadManager::get_staged_package(const std::string& package_id, std::filesystem::path& out_zip_path)
	{
		out_zip_path.clear();
		if (!media::is_valid_upload_id(package_id))
			return false;
		std::lock_guard<std::mutex> lock(mutex_);
		const int64_t now_epoch = now_unix_seconds();
		cleanup_expired_locked(now_epoch);
		auto it = staged_.find(package_id);
		if (it == staged_.end())
			return false;
		it->second.last_activity_epoch = now_epoch;
		out_zip_path = it->second.zip_path;
		return true;
	}

	bool PackageUploadManager::remove_staged_package(const std::string& package_id)
	{
		if (!media::is_valid_upload_id(package_id))
			return false;
		std::filesystem::path p;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			auto it = staged_.find(package_id);
			if (it == staged_.end())
				return false;
			p = std::move(it->second.zip_path);
			staged_.erase(it);
		}
		DeleteFileW(p.c_str());
		return true;
	}

	bool PackageUploadManager::abort_upload(const std::string& upload_id)
	{
		if (!media::is_valid_upload_id(upload_id))
			return false;
		std::shared_ptr<UploadSession> s;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			auto it = uploads_.find(upload_id);
			if (it == uploads_.end() || !it->second)
				return false;
			s = it->second;
			uploads_.erase(it);
		}
		std::lock_guard<std::mutex> io_lock(s->io_mutex);
		s->closed = true;
		DeleteFileW(s->part_path.c_str());
		return true;
	}
}
