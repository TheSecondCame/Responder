// media_service.cpp : 内容哈希媒体存储、魔数校验、分片上传、硬链接复制与 HTTP Range 解析实现。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "media_service.h"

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
#include <cctype>
#include <chrono>
#include <cstring>
#include <fstream>
#include <limits>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

namespace media
{
	namespace
	{
		std::string to_lower_ascii(std::string s)
		{
			for (char& ch : s)
			{
				if (ch >= 'A' && ch <= 'Z')
					ch = static_cast<char>(ch - 'A' + 'a');
			}
			return s;
		}

		bool is_lower_hex(char ch)
		{
			return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
		}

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

		int64_t now_unix_seconds()
		{
			const auto now = std::chrono::system_clock::now();
			return std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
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

		std::string generate_upload_id_hex()
		{
			std::array<uint8_t, 16> raw{};
			if (BCryptGenRandom(nullptr, raw.data(), static_cast<ULONG>(raw.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
				return "";
			return bytes_to_lower_hex(raw.data(), raw.size());
		}

		bool starts_with_bytes(const uint8_t* data, size_t size, const char* sig, size_t sig_len)
		{
			return size >= sig_len && std::memcmp(data, sig, sig_len) == 0;
		}

		bool is_valid_mp3_frame_header(const uint8_t* data, size_t size)
		{
			if (size < 4)
				return false;
			if (data[0] != 0xFFu || (data[1] & 0xE0u) != 0xE0u)
				return false;
			const uint8_t version = (data[1] >> 3) & 0x03u; // 01 reserved
			const uint8_t layer = (data[1] >> 1) & 0x03u;   // 00 reserved
			const uint8_t bitrate = (data[2] >> 4) & 0x0Fu; // 1111 bad
			const uint8_t sample = (data[2] >> 2) & 0x03u;  // 11 reserved
			if (version == 0x01u || layer == 0x00u || bitrate == 0x0Fu || bitrate == 0x00u || sample == 0x03u)
				return false;
			return true;
		}

		bool is_allowed_mime_for_ext(const std::string& declared_mime, const std::string& ext)
		{
			std::string mime = to_lower_ascii(declared_mime);
			const size_t semi = mime.find(';');
			if (semi != std::string::npos)
				mime.resize(semi);
			while (!mime.empty() && std::isspace(static_cast<unsigned char>(mime.front())))
				mime.erase(mime.begin());
			while (!mime.empty() && std::isspace(static_cast<unsigned char>(mime.back())))
				mime.pop_back();
			if (mime.empty() || mime == "application/octet-stream")
				return true;
			if (mime.find("svg") != std::string::npos || mime.find("html") != std::string::npos || mime.find("xml") != std::string::npos)
				return false;

			if (ext == "png") return mime == "image/png";
			if (ext == "jpg") return mime == "image/jpeg" || mime == "image/jpg" || mime == "image/pjpeg";
			if (ext == "webp") return mime == "image/webp";
			if (ext == "gif") return mime == "image/gif";
			if (ext == "mp3") return mime == "audio/mpeg" || mime == "audio/mp3" || mime == "audio/x-mpeg";
			if (ext == "wav") return mime == "audio/wav" || mime == "audio/x-wav" || mime == "audio/wave" || mime == "audio/vnd.wave";
			if (ext == "ogg") return mime == "audio/ogg" || mime == "application/ogg";
			if (ext == "m4a") return mime == "audio/mp4" || mime == "audio/x-m4a" || mime == "audio/m4a" || mime == "audio/aac" || mime == "video/mp4";
			return false;
		}

		std::string make_unique_sibling_name(const std::string& base_name)
		{
			const std::string nonce = generate_upload_id_hex();
			return "." + base_name + "." + (nonce.empty() ? std::to_string(GetCurrentThreadId()) : nonce) + ".tmp";
		}

		bool parse_strict_uint64(const std::string& s, uint64_t& out)
		{
			if (s.empty())
				return false;
			uint64_t val = 0;
			for (char ch : s)
			{
				if (ch < '0' || ch > '9')
					return false;
				const uint64_t digit = static_cast<uint64_t>(ch - '0');
				if (val > ((std::numeric_limits<uint64_t>::max)() - digit) / 10u)
					return false;
				val = val * 10u + digit;
			}
			out = val;
			return true;
		}
	}

	std::string normalize_extension(const std::string& filename_or_ext)
	{
		std::string s = filename_or_ext;
		const size_t slash = s.find_last_of("/\\");
		if (slash != std::string::npos)
			s = s.substr(slash + 1);
		const size_t dot = s.find_last_of('.');
		if (dot != std::string::npos)
			s = s.substr(dot + 1);
		s = to_lower_ascii(s);
		if (s == "jpeg")
			return "jpg";
		return s;
	}

	bool is_image_extension(const std::string& ext)
	{
		const std::string n = normalize_extension(ext);
		return n == "png" || n == "jpg" || n == "webp" || n == "gif";
	}

	bool is_audio_extension(const std::string& ext)
	{
		const std::string n = normalize_extension(ext);
		return n == "mp3" || n == "wav" || n == "ogg" || n == "m4a";
	}

	bool is_allowed_media_extension(const std::string& ext)
	{
		return is_image_extension(ext) || is_audio_extension(ext);
	}

	size_t max_bytes_for_extension(const std::string& ext)
	{
		if (is_image_extension(ext))
			return kMaxImageBytes;
		if (is_audio_extension(ext))
			return kMaxAudioBytes;
		return 0;
	}

	std::string mime_type_for_extension(const std::string& ext)
	{
		const std::string n = normalize_extension(ext);
		if (n == "png") return "image/png";
		if (n == "jpg") return "image/jpeg";
		if (n == "webp") return "image/webp";
		if (n == "gif") return "image/gif";
		if (n == "mp3") return "audio/mpeg";
		if (n == "wav") return "audio/wav";
		if (n == "ogg") return "audio/ogg";
		if (n == "m4a") return "audio/mp4";
		return "application/octet-stream";
	}

	bool is_valid_sha256_hex(const std::string& hex)
	{
		if (hex.size() != 64)
			return false;
		for (char ch : hex)
		{
			if (!is_lower_hex(ch))
				return false;
		}
		return true;
	}

	bool is_valid_upload_id(const std::string& id)
	{
		if (id.size() != 32)
			return false;
		for (char ch : id)
		{
			if (!is_lower_hex(ch))
				return false;
		}
		return true;
	}

	bool is_valid_media_filename(const std::string& name)
	{
		if (name.size() < 68 || name.size() > 69)
			return false;
		if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos || name.find("..") != std::string::npos)
			return false;
		if (name[64] != '.')
			return false;
		if (!is_valid_sha256_hex(name.substr(0, 64)))
			return false;
		const std::string raw_ext = name.substr(65);
		return raw_ext == "png" || raw_ext == "jpg" || raw_ext == "jpeg" || raw_ext == "webp" || raw_ext == "gif"
			|| raw_ext == "mp3" || raw_ext == "wav" || raw_ext == "ogg" || raw_ext == "m4a";
	}

	bool sniff_media_extension(const uint8_t* data, size_t size, std::string& out_ext)
	{
		out_ext.clear();
		if (!data || size < 4)
			return false;

		// PNG: 89 50 4E 47 0D 0A 1A 0A
		static constexpr uint8_t kPngSig[] = { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A };
		if (size >= sizeof(kPngSig) && std::memcmp(data, kPngSig, sizeof(kPngSig)) == 0)
		{
			out_ext = "png";
			return true;
		}

		// JPEG: FF D8 FF
		if (data[0] == 0xFFu && data[1] == 0xD8u && data[2] == 0xFFu)
		{
			out_ext = "jpg";
			return true;
		}

		// GIF: GIF87a / GIF89a
		if (starts_with_bytes(data, size, "GIF87a", 6) || starts_with_bytes(data, size, "GIF89a", 6))
		{
			out_ext = "gif";
			return true;
		}

		// RIFF containers: WebP / WAV
		if (size >= 12 && starts_with_bytes(data, size, "RIFF", 4))
		{
			if (std::memcmp(data + 8, "WEBP", 4) == 0)
			{
				out_ext = "webp";
				return true;
			}
			if (std::memcmp(data + 8, "WAVE", 4) == 0)
			{
				out_ext = "wav";
				return true;
			}
			return false;
		}

		// OGG: OggS
		if (starts_with_bytes(data, size, "OggS", 4))
		{
			out_ext = "ogg";
			return true;
		}

		// M4A (ISO BMFF): ....ftyp<brand>
		if (size >= 12 && std::memcmp(data + 4, "ftyp", 4) == 0)
		{
			static constexpr const char* kBrands[] = { "M4A ", "M4B ", "M4P ", "mp42", "mp41", "isom", "iso2" };
			for (const char* brand : kBrands)
			{
				if (std::memcmp(data + 8, brand, 4) == 0)
				{
					out_ext = "m4a";
					return true;
				}
			}
			return false;
		}

		// MP3: ID3v2 header or MPEG audio frame sync
		if (size >= 10 && starts_with_bytes(data, size, "ID3", 3) && data[3] >= 2 && data[3] <= 4 && data[4] != 0xFFu)
		{
			out_ext = "mp3";
			return true;
		}
		if (is_valid_mp3_frame_header(data, size))
		{
			out_ext = "mp3";
			return true;
		}

		return false;
	}

	bool validate_media_upload_meta(
		const std::string& filename_or_ext,
		const std::string& declared_mime,
		uint64_t total_size,
		std::string& out_ext,
		std::string& out_error,
		int& out_http_status)
	{
		out_ext.clear();
		out_error.clear();
		out_http_status = 400;

		if (filename_or_ext.empty()
			|| filename_or_ext.find("..") != std::string::npos
			|| filename_or_ext.find('\0') != std::string::npos)
		{
			out_error = "invalid_media_filename";
			return false;
		}

		const std::string ext = normalize_extension(filename_or_ext);
		if (ext == "svg" || ext == "svgz" || ext == "html" || ext == "htm" || ext == "xml")
		{
			out_error = "unsupported_media_type";
			out_http_status = 415;
			return false;
		}
		if (!is_allowed_media_extension(ext))
		{
			out_error = "unsupported_media_extension";
			out_http_status = 415;
			return false;
		}
		if (!is_allowed_mime_for_ext(declared_mime, ext))
		{
			out_error = "unsupported_media_mime";
			out_http_status = 415;
			return false;
		}
		const size_t max_bytes = max_bytes_for_extension(ext);
		if (total_size == 0)
		{
			out_error = "empty_media_file";
			out_http_status = 400;
			return false;
		}
		if (total_size > max_bytes)
		{
			out_error = is_image_extension(ext) ? "image_too_large" : "audio_too_large";
			out_http_status = 413;
			return false;
		}

		out_ext = ext;
		out_http_status = 200;
		return true;
	}

	namespace
	{
		struct BcryptHashHandle
		{
			BCRYPT_ALG_HANDLE alg = nullptr;
			BCRYPT_HASH_HANDLE hash = nullptr;
			std::vector<uint8_t> object_buf;

			~BcryptHashHandle()
			{
				if (hash)
					BCryptDestroyHash(hash);
				if (alg)
					BCryptCloseAlgorithmProvider(alg, 0);
			}

			bool init()
			{
				if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0)
					return false;
				DWORD obj_len = 0;
				DWORD cb_res = 0;
				if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_len), sizeof(obj_len), &cb_res, 0) != 0)
					return false;
				object_buf.resize(obj_len);
				return BCryptCreateHash(alg, &hash, object_buf.data(), obj_len, nullptr, 0, 0) == 0;
			}

			bool update(const uint8_t* data, size_t size)
			{
				constexpr size_t kStep = 1024u * 1024u * 16u;
				size_t off = 0;
				while (off < size)
				{
					const ULONG chunk = static_cast<ULONG>((std::min)(size - off, kStep));
					if (BCryptHashData(hash, const_cast<PUCHAR>(data + off), chunk, 0) != 0)
						return false;
					off += chunk;
				}
				return true;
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
	}

	bool sha256_bytes_hex(const uint8_t* data, size_t size, std::string& out_hex)
	{
		out_hex.clear();
		BcryptHashHandle h;
		if (!h.init())
			return false;
		if (size > 0 && (!data || !h.update(data, size)))
			return false;
		return h.finalize(out_hex);
	}

	bool sha256_file_hex(const std::filesystem::path& path, std::string& out_hex, uint64_t* out_size)
	{
		out_hex.clear();
		if (out_size)
			*out_size = 0;

		std::ifstream in(path, std::ios::binary);
		if (!in.is_open())
			return false;

		BcryptHashHandle h;
		if (!h.init())
			return false;

		std::vector<uint8_t> buf(64u * 1024u);
		uint64_t total = 0;
		while (in)
		{
			in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
			const std::streamsize got = in.gcount();
			if (got > 0)
			{
				if (!h.update(buf.data(), static_cast<size_t>(got)))
					return false;
				total += static_cast<uint64_t>(got);
			}
		}
		if (!in.eof() && in.fail())
			return false;
		if (!h.finalize(out_hex))
			return false;
		if (out_size)
			*out_size = total;
		return true;
	}

	bool hardlink_or_copy_file(
		const std::filesystem::path& src,
		const std::filesystem::path& dst,
		std::string& out_error,
		bool* out_used_hardlink)
	{
		out_error.clear();
		if (out_used_hardlink)
			*out_used_hardlink = false;

		std::error_code ec;
		const auto parent = dst.parent_path();
		if (!parent.empty())
		{
			std::filesystem::create_directories(parent, ec);
			if (ec)
			{
				out_error = ec.message();
				return false;
			}
		}

		// CreateHardLinkW requires dst not to exist already.
		if (std::filesystem::exists(dst, ec))
		{
			DeleteFileW(dst.c_str());
		}

		if (CreateHardLinkW(dst.c_str(), src.c_str(), nullptr))
		{
			if (out_used_hardlink)
				*out_used_hardlink = true;
			return true;
		}

		// Fall back to regular file copy (e.g., cross-volume, FAT/exFAT, or link limit reached).
		if (CopyFileW(src.c_str(), dst.c_str(), FALSE))
			return true;

		out_error = "CopyFileW failed (err=" + std::to_string(GetLastError()) + ")";
		return false;
	}

	std::string normalize_media_filename(const std::string& filename)
	{
		if (!is_valid_media_filename(filename))
			return filename;
		if (filename.size() == 69 && filename.compare(64, 5, ".jpeg") == 0)
			return filename.substr(0, 64) + ".jpg";
		return filename;
	}

	std::filesystem::path media_dir_for_bank(const std::string& problem_dir)
	{
		const std::filesystem::path base = utf8_to_fs_path(strip_trailing_separators(problem_dir));
		if (base.empty())
			return std::filesystem::path(L"media");
		return base / L"media";
	}

	std::filesystem::path resolve_media_path(const std::string& problem_dir, const std::string& filename)
	{
		if (!is_valid_media_filename(filename))
			return std::filesystem::path();
		const std::filesystem::path dir = media_dir_for_bank(problem_dir);
		return dir / utf8_to_fs_path(normalize_media_filename(filename));
	}

	bool media_file_exists(const std::string& problem_dir, const std::string& filename)
	{
		const std::filesystem::path full = resolve_media_path(problem_dir, filename);
		if (full.empty())
			return false;
		std::error_code ec;
		return std::filesystem::is_regular_file(full, ec) && !ec;
	}

	MediaStoreResult store_media_bytes(
		const std::string& problem_dir,
		const uint8_t* data,
		size_t size,
		const std::string& original_filename,
		const std::string& declared_mime,
		const std::string& expected_sha256)
	{
		MediaStoreResult res;
		if (!validate_media_upload_meta(original_filename, declared_mime, size, res.ext, res.error, res.http_status))
			return res;

		std::string sniffed_ext;
		if (!sniff_media_extension(data, size, sniffed_ext) || sniffed_ext != res.ext)
		{
			res.ok = false;
			res.http_status = 415;
			res.error = "media_magic_mismatch";
			return res;
		}

		if (!sha256_bytes_hex(data, size, res.sha256))
		{
			res.ok = false;
			res.http_status = 500;
			res.error = "sha256_failed";
			return res;
		}

		if (!expected_sha256.empty() && to_lower_ascii(expected_sha256) != res.sha256)
		{
			res.ok = false;
			res.http_status = 400;
			res.error = "media_sha256_mismatch";
			return res;
		}

		res.filename = res.sha256 + "." + res.ext;
		res.mime_type = mime_type_for_extension(res.ext);
		res.size = size;

		const std::filesystem::path dir = media_dir_for_bank(problem_dir);
		std::error_code ec;
		std::filesystem::create_directories(dir, ec);
		if (ec)
		{
			res.ok = false;
			res.http_status = 500;
			res.error = "media_dir_create_failed";
			return res;
		}

		const std::filesystem::path target = dir / utf8_to_fs_path(res.filename);
		if (std::filesystem::is_regular_file(target, ec) && !ec)
		{
			const uint64_t existing_size = std::filesystem::file_size(target, ec);
			if (!ec && existing_size == res.size)
			{
				res.ok = true;
				res.deduplicated = true;
				res.http_status = 200;
				return res;
			}
		}

		const std::filesystem::path tmp = dir / utf8_to_fs_path(make_unique_sibling_name(res.filename));
		try
		{
			std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
			if (!out.is_open())
			{
				res.ok = false;
				res.http_status = 500;
				res.error = "media_write_failed";
				return res;
			}
			out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
			out.flush();
			const bool good = out.good();
			out.close();
			if (!good)
			{
				DeleteFileW(tmp.c_str());
				res.ok = false;
				res.http_status = 500;
				res.error = "media_write_failed";
				return res;
			}
		}
		catch (...)
		{
			DeleteFileW(tmp.c_str());
			res.ok = false;
			res.http_status = 500;
			res.error = "media_write_failed";
			return res;
		}

		if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
		{
			DeleteFileW(tmp.c_str());
			// If a concurrent upload finished writing the exact same content-addressed file, treat as deduplicated.
			std::error_code re_ec;
			if (std::filesystem::is_regular_file(target, re_ec) && !re_ec && std::filesystem::file_size(target, re_ec) == res.size)
			{
				res.ok = true;
				res.deduplicated = true;
				res.http_status = 200;
				return res;
			}
			res.ok = false;
			res.http_status = 500;
			res.error = "media_commit_failed";
			return res;
		}

		res.ok = true;
		res.http_status = 200;
		return res;
	}

	MediaStoreResult store_media_file(
		const std::string& problem_dir,
		const std::filesystem::path& source_file,
		const std::string& original_filename,
		const std::string& declared_mime,
		const std::string& expected_sha256)
	{
		MediaStoreResult res;
		std::error_code ec;
		if (!std::filesystem::is_regular_file(source_file, ec) || ec)
		{
			res.http_status = 400;
			res.error = "source_file_missing";
			return res;
		}
		const uint64_t fsize = std::filesystem::file_size(source_file, ec);
		if (ec)
		{
			res.http_status = 400;
			res.error = "source_file_stat_failed";
			return res;
		}
		if (!validate_media_upload_meta(original_filename, declared_mime, fsize, res.ext, res.error, res.http_status))
			return res;

		std::array<uint8_t, 32> header{};
		size_t header_len = 0;
		{
			std::ifstream in(source_file, std::ios::binary);
			if (!in.is_open())
			{
				res.http_status = 400;
				res.error = "source_file_open_failed";
				return res;
			}
			in.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
			header_len = static_cast<size_t>(in.gcount());
		}

		std::string sniffed_ext;
		if (!sniff_media_extension(header.data(), header_len, sniffed_ext) || sniffed_ext != res.ext)
		{
			res.ok = false;
			res.http_status = 415;
			res.error = "media_magic_mismatch";
			return res;
		}

		uint64_t hashed_size = 0;
		if (!sha256_file_hex(source_file, res.sha256, &hashed_size) || hashed_size != fsize)
		{
			res.ok = false;
			res.http_status = 500;
			res.error = "sha256_failed";
			return res;
		}

		if (!expected_sha256.empty() && to_lower_ascii(expected_sha256) != res.sha256)
		{
			res.ok = false;
			res.http_status = 400;
			res.error = "media_sha256_mismatch";
			return res;
		}

		res.filename = res.sha256 + "." + res.ext;
		res.mime_type = mime_type_for_extension(res.ext);
		res.size = fsize;

		const std::filesystem::path dir = media_dir_for_bank(problem_dir);
		std::filesystem::create_directories(dir, ec);
		if (ec)
		{
			res.ok = false;
			res.http_status = 500;
			res.error = "media_dir_create_failed";
			return res;
		}

		const std::filesystem::path target = dir / utf8_to_fs_path(res.filename);
		if (std::filesystem::is_regular_file(target, ec) && !ec)
		{
			const uint64_t existing_size = std::filesystem::file_size(target, ec);
			if (!ec && existing_size == res.size)
			{
				res.ok = true;
				res.deduplicated = true;
				res.http_status = 200;
				return res;
			}
		}

		const std::filesystem::path tmp = dir / utf8_to_fs_path(make_unique_sibling_name(res.filename));
		std::string copy_err;
		if (!hardlink_or_copy_file(source_file, tmp, copy_err, nullptr))
		{
			DeleteFileW(tmp.c_str());
			res.ok = false;
			res.http_status = 500;
			res.error = "media_write_failed";
			return res;
		}

		if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
		{
			DeleteFileW(tmp.c_str());
			std::error_code re_ec;
			if (std::filesystem::is_regular_file(target, re_ec) && !re_ec && std::filesystem::file_size(target, re_ec) == res.size)
			{
				res.ok = true;
				res.deduplicated = true;
				res.http_status = 200;
				return res;
			}
			res.ok = false;
			res.http_status = 500;
			res.error = "media_commit_failed";
			return res;
		}

		res.ok = true;
		res.http_status = 200;
		return res;
	}

	ByteRangeResult parse_single_byte_range(const std::string& range_header, uint64_t file_size)
	{
		ByteRangeResult res;
		if (range_header.empty())
		{
			res.status = RangeStatus::NoRange;
			return res;
		}

		std::string s = range_header;
		while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
			s.erase(s.begin());
		while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
			s.pop_back();

		if (s.size() < 7 || to_lower_ascii(s.substr(0, 6)) != "bytes=")
		{
			res.status = RangeStatus::InvalidIgnored;
			return res;
		}
		std::string spec = s.substr(6);
		if (spec.find(',') != std::string::npos)
		{
			res.status = RangeStatus::InvalidIgnored;
			return res;
		}
		const size_t dash = spec.find('-');
		if (dash == std::string::npos)
		{
			res.status = RangeStatus::InvalidIgnored;
			return res;
		}
		const std::string start_str = spec.substr(0, dash);
		const std::string end_str = spec.substr(dash + 1);
		if (start_str.empty() && end_str.empty())
		{
			res.status = RangeStatus::InvalidIgnored;
			return res;
		}

		if (start_str.empty())
		{
			uint64_t suffix = 0;
			if (!parse_strict_uint64(end_str, suffix))
			{
				res.status = RangeStatus::InvalidIgnored;
				return res;
			}
			if (file_size == 0 || suffix == 0)
			{
				res.status = RangeStatus::Unsatisfiable;
				return res;
			}
			res.status = RangeStatus::Satisfiable;
			res.length = (std::min)(suffix, file_size);
			res.start = file_size - res.length;
			return res;
		}

		uint64_t start = 0;
		if (!parse_strict_uint64(start_str, start))
		{
			res.status = RangeStatus::InvalidIgnored;
			return res;
		}
		if (start >= file_size)
		{
			res.status = RangeStatus::Unsatisfiable;
			return res;
		}

		if (end_str.empty())
		{
			res.status = RangeStatus::Satisfiable;
			res.start = start;
			res.length = file_size - start;
			return res;
		}

		uint64_t end = 0;
		if (!parse_strict_uint64(end_str, end))
		{
			res.status = RangeStatus::InvalidIgnored;
			return res;
		}
		if (end < start)
		{
			res.status = RangeStatus::InvalidIgnored;
			return res;
		}
		if (end >= file_size)
			end = file_size - 1;
		res.status = RangeStatus::Satisfiable;
		res.start = start;
		res.length = (end - start) + 1;
		return res;
	}

	MediaUploadManager::MediaUploadManager(std::string temp_root)
		: temp_root_(std::move(temp_root))
	{
	}

	void MediaUploadManager::set_temp_root(std::string temp_root)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		temp_root_ = std::move(temp_root);
	}

	std::string MediaUploadManager::temp_root() const
	{
		std::lock_guard<std::mutex> lock(mutex_);
		return temp_root_;
	}

	void MediaUploadManager::cleanup_expired_locked(int64_t now_epoch)
	{
		for (auto it = sessions_.begin(); it != sessions_.end();)
		{
			auto s = it->second;
			if (!s || now_epoch - s->last_activity_epoch >= kUploadSessionTtlSeconds)
			{
				if (s)
				{
					std::lock_guard<std::mutex> io_lock(s->io_mutex);
					s->closed = true;
					DeleteFileW(s->part_path.c_str());
				}
				it = sessions_.erase(it);
			}
			else
			{
				++it;
			}
		}
	}

	size_t MediaUploadManager::cleanup_expired_sessions()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		const size_t before = sessions_.size();
		cleanup_expired_locked(now_unix_seconds());
		return before - sessions_.size();
	}

	size_t MediaUploadManager::active_session_count() const
	{
		std::lock_guard<std::mutex> lock(mutex_);
		const int64_t now_epoch = now_unix_seconds();
		size_t active = 0;
		for (const auto& kv : sessions_)
		{
			if (kv.second && now_epoch - kv.second->last_activity_epoch < kUploadSessionTtlSeconds)
				++active;
		}
		return active;
	}

	bool MediaUploadManager::init_session(
		const std::string& original_filename,
		const std::string& declared_mime,
		uint64_t total_size,
		const std::string& expected_sha256,
		std::string& out_upload_id,
		size_t& out_chunk_size,
		size_t& out_total_chunks,
		std::string& out_error,
		int& out_http_status)
	{
		out_upload_id.clear();
		out_chunk_size = kMaxUploadChunkBytes;
		out_total_chunks = 0;

		std::string canonical_ext;
		if (!validate_media_upload_meta(original_filename, declared_mime, total_size, canonical_ext, out_error, out_http_status))
			return false;

		std::string sha_lower;
		if (!expected_sha256.empty())
		{
			sha_lower = to_lower_ascii(expected_sha256);
			if (!is_valid_sha256_hex(sha_lower))
			{
				out_error = "invalid_expected_sha256";
				out_http_status = 400;
				return false;
			}
		}

		std::lock_guard<std::mutex> lock(mutex_);
		const int64_t now_epoch = now_unix_seconds();
		cleanup_expired_locked(now_epoch);
		if (sessions_.size() >= kMaxActiveUploadSessions)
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

		std::string id = generate_upload_id_hex();
		if (!is_valid_upload_id(id))
		{
			out_error = "upload_id_generation_failed";
			out_http_status = 500;
			return false;
		}

		auto s = std::make_shared<Session>();
		s->id = id;
		s->original_filename = original_filename;
		s->canonical_ext = canonical_ext;
		s->declared_mime = declared_mime;
		s->expected_sha256 = sha_lower;
		s->total_size = total_size;
		s->chunk_size = kMaxUploadChunkBytes;
		s->total_chunks = static_cast<size_t>((total_size + s->chunk_size - 1) / s->chunk_size);
		s->received.assign(s->total_chunks, false);
		s->part_path = root / utf8_to_fs_path(id + ".part");
		s->last_activity_epoch = now_epoch;

		// Create empty temp file eagerly and request sparse attribute so out-of-order chunks avoid NTFS zero-fill stalls.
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
		sessions_.emplace(s->id, std::move(s));
		out_http_status = 200;
		return true;
	}

	bool MediaUploadManager::write_chunk(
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

		if (!is_valid_upload_id(upload_id))
		{
			out_error = "invalid_upload_id";
			out_http_status = 400;
			return false;
		}
		if (size == 0 || size > kMaxUploadChunkBytes || !data)
		{
			out_error = "invalid_chunk_size";
			out_http_status = (size > kMaxUploadChunkBytes) ? 413 : 400;
			return false;
		}

		std::shared_ptr<Session> s;
		int64_t now_epoch = 0;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			now_epoch = now_unix_seconds();
			cleanup_expired_locked(now_epoch);

			auto it = sessions_.find(upload_id);
			if (it == sessions_.end() || !it->second)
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

		// Perform blocking file I/O under per-session io_mutex so other uploads and aborts stay responsive.
		const uint64_t offset = static_cast<uint64_t>(chunk_index) * static_cast<uint64_t>(s->chunk_size);
		bool write_ok = false;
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
			write_ok = (SetFilePointerEx(hFile, pos, nullptr, FILE_BEGIN) != 0);
			if (write_ok)
			{
				DWORD written = 0;
				write_ok = (WriteFile(hFile, data, static_cast<DWORD>(size), &written, nullptr) != 0 && written == static_cast<DWORD>(size));
			}
			CloseHandle(hFile);
		}

		if (!write_ok)
		{
			out_error = "upload_chunk_write_failed";
			out_http_status = 500;
			return false;
		}

		std::lock_guard<std::mutex> lock(mutex_);
		if (sessions_.find(upload_id) == sessions_.end() || s->closed)
		{
			out_error = "upload_session_not_found";
			out_http_status = 404;
			return false;
		}
		s->received[chunk_index] = true;
		s->last_activity_epoch = now_unix_seconds();

		uint64_t total_rx = 0;
		size_t chunks_rx = 0;
		for (size_t i = 0; i < s->total_chunks; ++i)
		{
			if (s->received[i])
			{
				const uint64_t c_off = static_cast<uint64_t>(i) * static_cast<uint64_t>(s->chunk_size);
				total_rx += (std::min)(static_cast<uint64_t>(s->chunk_size), s->total_size - c_off);
				++chunks_rx;
			}
		}
		out_received_bytes = total_rx;
		out_received_chunks = chunks_rx;
		out_total_chunks = s->total_chunks;
		out_http_status = 200;
		return true;
	}

	MediaStoreResult MediaUploadManager::commit_session(
		const std::string& upload_id,
		const std::string& problem_dir)
	{
		MediaStoreResult res;
		if (!is_valid_upload_id(upload_id))
		{
			res.http_status = 400;
			res.error = "invalid_upload_id";
			return res;
		}

		std::shared_ptr<Session> s;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			cleanup_expired_locked(now_unix_seconds());
			auto it = sessions_.find(upload_id);
			if (it == sessions_.end() || !it->second)
			{
				res.http_status = 404;
				res.error = "upload_session_not_found";
				return res;
			}
			for (bool got : it->second->received)
			{
				if (!got)
				{
					res.http_status = 409;
					res.error = "upload_incomplete";
					return res;
				}
			}
			s = it->second;
			sessions_.erase(it);
		}

		std::lock_guard<std::mutex> io_lock(s->io_mutex);
		s->closed = true;
		res = store_media_file(problem_dir, s->part_path, s->original_filename, s->declared_mime, s->expected_sha256);
		DeleteFileW(s->part_path.c_str());
		return res;
	}

	bool MediaUploadManager::abort_session(const std::string& upload_id)
	{
		if (!is_valid_upload_id(upload_id))
			return false;
		std::shared_ptr<Session> s;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			auto it = sessions_.find(upload_id);
			if (it == sessions_.end() || !it->second)
				return false;
			s = it->second;
			sessions_.erase(it);
		}
		std::lock_guard<std::mutex> io_lock(s->io_mutex);
		s->closed = true;
		DeleteFileW(s->part_path.c_str());
		return true;
	}
}
