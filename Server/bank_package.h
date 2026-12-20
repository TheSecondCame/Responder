// bank_package.h : 题库包（.zip，schema_version=1）安全读写、预校验、按 UID 合并导入与导出。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#ifndef RESPONDER_BANK_PACKAGE_H
#define RESPONDER_BANK_PACKAGE_H

#include "problem_bank_service.h"
#include "json.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace bank_pkg
{
	inline constexpr int kSchemaVersion = 1;
	inline constexpr uint64_t kMaxPackageBytes = 1024ULL * 1024ULL * 1024ULL; // 1 GB
	inline constexpr uint64_t kMaxChunkBytes = 4ULL * 1024ULL * 1024ULL;      // 4 MB
	inline constexpr uint64_t kMaxManifestBytes = 32ULL * 1024ULL * 1024ULL;  // 32 MB
	inline constexpr size_t kMaxArchiveEntries = 50000u;
	inline constexpr uint64_t kMaxSingleUncompressedBytes = 64ULL * 1024ULL * 1024ULL; // 64 MB
	inline constexpr uint64_t kMaxTotalUncompressedBytes = 2ULL * 1024ULL * 1024ULL * 1024ULL; // 2 GB
	inline constexpr double kMaxCompressionRatio = 100.0;
	inline constexpr size_t kMaxActivePackageSessions = 16u;
	inline constexpr int64_t kPackageSessionTtlSeconds = 900; // 15 min

	struct PackageFilter
	{
		int type = -1; // -1=all, 0=choice, 1=completion, 2=info
		int level = -1; // -1=all, 0..3
		std::string status; // ""=all, "ready", "draft"
		std::string has_media; // ""=all, "1"=only media, "0"=text only
		std::string tag;
		std::string author;
		std::string q;
		std::string exporter;
		std::string notes;
	};

	struct ExportResult
	{
		bool ok = false;
		size_t question_count = 0;
		size_t media_count = 0;
		uint64_t zip_size = 0;
		std::string sha256;
		int http_status = 200;
		std::string error;
	};

	struct PackageInvalidQuestion
	{
		size_t index = 0;
		std::string uid;
		std::string error;
	};

	struct PackageBadMedia
	{
		std::string entry;
		std::string error;
	};

	struct PackageConflict
	{
		std::string uid;
		int local_type = -1;
		int local_id = 0;
		bool local_used = false;
		bool overwrite_allowed = false;
		std::string overwrite_block_reason;
		ProblemRecord local_record;
		ProblemRecord incoming_record;
		std::string local_content_hash;
		std::string local_revision_hash;
		std::string incoming_content_hash;
	};

	struct PackageInspectReport
	{
		bool ok = false;          // 结构安全且可解析（允许提交时必须无 fatal/missing/bad/invalid）
		bool can_merge = false;   // 无阻断性错误，可直接执行 merge
		int http_status = 200;
		std::string error;        // 致命错误码（如 zip_slip, zip_bomb, invalid_manifest）
		int schema_version = 0;
		std::string exported_at;
		std::string exporter;
		std::string notes;
		size_t question_count = 0;
		size_t draft_count = 0;
		size_t new_count = 0;
		size_t unchanged_count = 0;
		size_t conflict_count = 0;
		size_t referenced_media_count = 0;
		size_t archive_media_count = 0;
		std::vector<std::string> missing_media;
		std::vector<std::string> unreferenced_media;
		std::vector<std::string> duplicate_uids;
		std::vector<PackageBadMedia> bad_media;
		std::vector<PackageInvalidQuestion> invalid_questions;
		std::vector<PackageConflict> conflicts;
	};

	struct PackageMergeResult
	{
		bool ok = false;
		int http_status = 200;
		std::string error;
		std::string summary;
		size_t added_count = 0;
		size_t overwritten_count = 0;
		size_t saved_as_new_count = 0;
		size_t skipped_count = 0;
		size_t media_imported_count = 0;
		size_t media_deduplicated_count = 0;
	};

	nlohmann::json inspect_report_to_json(const PackageInspectReport& report);

	// 导出当前题库（或筛选子集）为 schema_version=1 的 .zip 题库包
	ExportResult export_bank_package(
		const problem_list& bank,
		const std::string& problem_dir,
		const PackageFilter& filter,
		const std::filesystem::path& output_zip,
		std::ostream& log = std::cout);

	// 只读安全校验与 Dry-run 预校验（不修改现有题库与媒体目录）
	void inspect_package_zip(
		const std::filesystem::path& zip_path,
		const problem_list& live_bank,
		const std::string& problem_dir,
		PackageInspectReport& out_report);

	// 原子合并导入：resolutions 将 conflict uid 映射至 "keep" | "overwrite" | "save_as_new"
	PackageMergeResult merge_package_zip(
		const std::filesystem::path& zip_path,
		const std::map<std::string, std::string>& resolutions,
		const std::string& actor,
		const ProblemBankService& svc,
		problem_list& live_bank,
		problem_list& unused_bank,
		std::ostream& log = std::cout);

	class PackageUploadManager
	{
	public:
		explicit PackageUploadManager(std::string temp_root = "data/upload_tmp/packages");

		void set_temp_root(std::string temp_root);
		std::string temp_root() const;

		bool init_upload(
			const std::string& filename,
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

		bool finalize_upload(
			const std::string& upload_id,
			std::string& out_package_id,
			std::filesystem::path& out_zip_path,
			uint64_t& out_size,
			std::string& out_sha256,
			std::string& out_error,
			int& out_http_status);

		bool get_staged_package(const std::string& package_id, std::filesystem::path& out_zip_path);
		bool remove_staged_package(const std::string& package_id);
		bool abort_upload(const std::string& upload_id);
		size_t cleanup_expired();
		size_t active_upload_count() const;
		size_t staged_package_count() const;

	private:
		struct UploadSession
		{
			std::string id;
			std::string expected_sha256;
			uint64_t total_size = 0;
			size_t chunk_size = static_cast<size_t>(kMaxChunkBytes);
			size_t total_chunks = 0;
			std::vector<bool> received;
			std::filesystem::path part_path;
			int64_t last_activity_epoch = 0;
			std::mutex io_mutex;
			bool closed = false;
		};

		struct StagedPackage
		{
			std::string id;
			std::filesystem::path zip_path;
			int64_t last_activity_epoch = 0;
		};

		void cleanup_expired_locked(int64_t now_epoch);

		mutable std::mutex mutex_;
		std::string temp_root_;
		std::map<std::string, std::shared_ptr<UploadSession>> uploads_;
		std::map<std::string, StagedPackage> staged_;
	};
}

#endif // RESPONDER_BANK_PACKAGE_H
