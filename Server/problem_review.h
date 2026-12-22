// problem_review.h : 题库重复考点审查引擎（P0 本地确定性预筛 + P1 AI 语义标注、缓存与二次聚簇判重）。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#ifndef RES_PROBLEM_REVIEW_H
#define RES_PROBLEM_REVIEW_H

#include "ai_client.h"
#include "problem_bank_service.h"
#include "responder_problem.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace review
{
	struct ReviewQuestionSnapshot
	{
		int type = 0; // 0=选择, 1=填空, 2=信息
		int id = 0;
		int complexity = 0;
		bool used = false;
		std::string content;
		std::string answer;
		std::string resolved_answer;
		std::vector<std::string> extras;
		std::vector<std::string> tags;
		std::string image;
		std::string audio;
		double audio_start = 0.0;
		double audio_end = 0.0;
		std::array<std::string, 4> option_images{};
		ProblemMedia media;
		std::string hash;

		bool has_media() const
		{
			if (!image.empty() || !audio.empty() || !media.empty())
				return true;
			for (const auto& oi : option_images)
			{
				if (!oi.empty())
					return true;
			}
			return false;
		}
	};

	struct ReviewItemEntry
	{
		int type = 0;
		int id = 0;
		int complexity = 0;
		bool used = false;
		std::string type_name;
		std::string content;
		std::string answer;
		std::vector<std::string> extras;
		std::string image;
		std::string audio;
		double audio_start = 0.0;
		double audio_end = 0.0;
		std::array<std::string, 4> option_images{};
		ProblemMedia media;
		std::string hash;
		double confidence = 0.0;
		bool stale = false;
		std::string status = "未用";

		bool has_media() const
		{
			if (!image.empty() || !audio.empty() || !media.empty())
				return true;
			for (const auto& oi : option_images)
			{
				if (!oi.empty())
					return true;
			}
			return false;
		}
	};

	struct ReviewGroup
	{
		std::string knowledge_point;
		std::string severity = "medium"; // high | medium | low
		std::string source = "ai";       // local | ai | local+ai
		std::string reason;
		double confidence = 0.0;
		std::vector<ReviewItemEntry> items;
	};

	struct ReviewProgress
	{
		std::string phase = "init"; // snapshot | local_prescreen | tagging | clustering | verifying | saving | completed
		std::string message;
		int processed = 0;
		int total = 0;
		int cached_hits = 0;
		int newly_analyzed = 0;
		int failed_batches = 0;
	};

	struct ProblemReviewReport
	{
		bool ok = false;
		bool cancelled = false;
		int scanned = 0;
		int skipped_cached = 0;
		int newly_analyzed = 0;
		int failed_batches = 0;
		int untagged_count = 0;
		int skipped_broad_tags = 0;
		int local_candidates = 0;
		std::string model;
		std::string generated_at;
		std::string ai_error;
		std::string report_file;
		std::string bank_signature;
		bool stale_bank = false;
		std::vector<ReviewGroup> groups;
	};

	// ===== P0 本地确定性预筛工具（不依赖任何外部网络） =====

	std::string normalize_review_text(const std::string& utf8);
	std::uint64_t compute_simhash64(const std::string& normalized_utf8);
	int hamming_distance64(std::uint64_t a, std::uint64_t b);
	std::vector<std::uint64_t> compute_3gram_hashes(const std::string& normalized_utf8);
	double jaccard_similarity(const std::vector<std::uint64_t>& a, const std::vector<std::uint64_t>& b);

	std::vector<ReviewQuestionSnapshot> build_bank_snapshot(const problem_list& bank);
	std::vector<ReviewGroup> run_local_prescreen(
		const std::vector<ReviewQuestionSnapshot>& snapshot,
		const std::atomic<bool>* cancel_flag = nullptr);

	// ===== 进程级审查互斥与取消协调（Web 与桌面端共用） =====
	bool try_begin_process_review(const std::string& owner, std::string& out_active_owner);
	void end_process_review();
	bool is_process_review_running();
	std::string get_process_review_owner();
	std::atomic<bool>& process_review_cancel_token();
	void request_cancel_process_review();

	class ScopedProcessReviewGuard
	{
	public:
		ScopedProcessReviewGuard() = default;
		bool acquire(const std::string& owner, std::string& out_active_owner);
		~ScopedProcessReviewGuard();
		ScopedProcessReviewGuard(const ScopedProcessReviewGuard&) = delete;
		ScopedProcessReviewGuard& operator=(const ScopedProcessReviewGuard&) = delete;
	private:
		bool locked_ = false;
	};

	std::string compute_bank_signature(const std::vector<ReviewQuestionSnapshot>& snapshot);
	void refresh_report_staleness(ProblemReviewReport& report, const problem_list& live_bank);

	// ===== 完整审查主流程（P0 + P1） =====
	// 注意：内部仅在开头取快照与结尾校验/写回 tags 时短暂持有 problem_bank_mutex，
	// 整个 AI 调用期间绝不持锁，不阻塞比赛抽题与网页访问。
	ProblemReviewReport run_problem_review(
		const ai::AiConfig& cfg,
		const ProblemBankPaths& paths,
		problem_list& live_bank,
		problem_list* unused_bank = nullptr,
		const std::atomic<bool>* cancel_flag = nullptr,
		const std::function<void(const ReviewProgress&)>& on_progress = {},
		std::ostream* log_out = nullptr);

	nlohmann::json report_to_json(const ProblemReviewReport& report);
	std::optional<ProblemReviewReport> report_from_json(const nlohmann::json& j, const std::string& report_file = "");
	std::optional<ProblemReviewReport> load_latest_review_report(const ProblemBankPaths& paths, const problem_list* live_bank = nullptr);
}

#endif // RES_PROBLEM_REVIEW_H
