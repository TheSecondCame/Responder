// media_service.h : 内容哈希媒体存储、魔数校验、分片上传、硬链接复制与 HTTP Range 解析。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#ifndef RESPONDER_MEDIA_SERVICE_H
#define RESPONDER_MEDIA_SERVICE_H

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace media
{
	inline constexpr size_t kMaxImageBytes = 10u * 1024u * 1024u;
	inline constexpr size_t kMaxAudioBytes = 50u * 1024u * 1024u;
	inline constexpr size_t kMaxUploadChunkBytes = 4u * 1024u * 1024u;
	inline constexpr size_t kMaxActiveUploadSessions = 64u;
	inline constexpr int64_t kUploadSessionTtlSeconds = 900;

	struct MediaStoreResult
	{
		bool ok = false;
		bool deduplicated = false;
		std::string filename;   // <sha256>.<ext>
		std::string sha256;     // lowercase 64-hex
		std::string ext;        // canonical lowercase (jpeg -> jpg)
		std::string mime_type;
		uint64_t size = 0;
		int http_status = 200;
		std::string error;
	};

	enum class RangeStatus
	{
		NoRange,
		Satisfiable,
		Unsatisfiable,
		InvalidIgnored
	};

	struct ByteRangeResult
	{
		RangeStatus status = RangeStatus::NoRange;
		uint64_t start = 0;
		uint64_t length = 0;
	};

	std::string normalize_extension(const std::string& filename_or_ext);
	bool is_allowed_media_extension(const std::string& ext);
	bool is_image_extension(const std::string& ext);
	bool is_audio_extension(const std::string& ext);
	size_t max_bytes_for_extension(const std::string& ext);
	std::string mime_type_for_extension(const std::string& ext);

	// 严格校验媒体文件名：<64位小写hex>.<允许的扩展名>（拒绝路径穿越与多余字符）
	bool is_valid_media_filename(const std::string& name);
	bool is_valid_sha256_hex(const std::string& hex);
	bool is_valid_upload_id(const std::string& id);

	// 依据文件魔数识别真实格式（显式拒绝 SVG/HTML/XML/脚本等格式）
	bool sniff_media_extension(const uint8_t* data, size_t size, std::string& out_ext);

	// 校验上传文件元数据（扩展名白名单、可选 MIME 家族、大小上限）
	bool validate_media_upload_meta(
		const std::string& filename_or_ext,
		const std::string& declared_mime,
		uint64_t total_size,
		std::string& out_ext,
		std::string& out_error,
		int& out_http_status);

	bool sha256_bytes_hex(const uint8_t* data, size_t size, std::string& out_hex);
	bool sha256_file_hex(const std::filesystem::path& path, std::string& out_hex, uint64_t* out_size = nullptr);

	// 同卷优先硬链接（CreateHardLinkW），失败时自动回退文件拷贝
	bool hardlink_or_copy_file(
		const std::filesystem::path& src,
		const std::filesystem::path& dst,
		std::string& out_error,
		bool* out_used_hardlink = nullptr);

	std::string normalize_media_filename(const std::string& filename);
	std::filesystem::path media_dir_for_bank(const std::string& problem_dir);
	std::filesystem::path resolve_media_path(const std::string& problem_dir, const std::string& filename);
	bool media_file_exists(const std::string& problem_dir, const std::string& filename);

	MediaStoreResult store_media_bytes(
		const std::string& problem_dir,
		const uint8_t* data,
		size_t size,
		const std::string& original_filename,
		const std::string& declared_mime = "",
		const std::string& expected_sha256 = "");

	MediaStoreResult store_media_file(
		const std::string& problem_dir,
		const std::filesystem::path& source_file,
		const std::string& original_filename,
		const std::string& declared_mime = "",
		const std::string& expected_sha256 = "");

	ByteRangeResult parse_single_byte_range(const std::string& range_header, uint64_t file_size);

	class MediaUploadManager
	{
	public:
		explicit MediaUploadManager(std::string temp_root = "data/upload_tmp/media_uploads");

		void set_temp_root(std::string temp_root);
		std::string temp_root() const;

		bool init_session(
			const std::string& original_filename,
			const std::string& declared_mime,
			uint64_t total_size,
			const std::string& expected_sha256,
			std::string& out_upload_id,
			size_t& out_chunk_size,
			size_t& out_total_chunks,
			std::string& out_error,
			int& out_http_status);

		bool write_chunk(
			const std::string& upload_id,
			size_t chunk_index,
			const uint8_t* data,
			size_t size,
			uint64_t& out_received_bytes,
			size_t& out_received_chunks,
			size_t& out_total_chunks,
			std::string& out_error,
			int& out_http_status);

		MediaStoreResult commit_session(
			const std::string& upload_id,
			const std::string& problem_dir);

		bool abort_session(const std::string& upload_id);
		size_t cleanup_expired_sessions();
		size_t active_session_count() const;

	private:
		struct Session
		{
			std::string id;
			std::string original_filename;
			std::string canonical_ext;
			std::string declared_mime;
			std::string expected_sha256;
			uint64_t total_size = 0;
			size_t chunk_size = kMaxUploadChunkBytes;
			size_t total_chunks = 0;
			std::vector<bool> received;
			std::filesystem::path part_path;
			int64_t last_activity_epoch = 0;
			std::mutex io_mutex;
			bool closed = false;
		};

		void cleanup_expired_locked(int64_t now_epoch);

		mutable std::mutex mutex_;
		std::string temp_root_;
		std::map<std::string, std::shared_ptr<Session>> sessions_;
	};
}

#endif // RESPONDER_MEDIA_SERVICE_H
