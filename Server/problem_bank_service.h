// problem_bank_service.h : 纯内存题库操作（bank_ops）与统一题库服务（ProblemBankService）。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#ifndef RESPONDER_PROBLEM_BANK_SERVICE_H
#define RESPONDER_PROBLEM_BANK_SERVICE_H

#include "responder_problem.h"
#include <array>
#include <cstddef>
#include <functional>
#include <iostream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

struct ProblemBankPaths
{
	std::string problem_dir = "data/problems/";
	std::string problem_list_file = "data/problems/problem_list.json";
	std::string backup_dir = "data/problems_backup/";
	std::string backup_history_dir = "data/problems_backups/";
	std::string upload_dir = "data/upload_tmp/";
	std::string upload_file = "data/upload_tmp/upload.txt";
	std::string competitions_dir = "data/competitions/";
};

struct ProblemRecord
{
	int type = 0; // 0=选择, 1=填空, 2=信息
	int id = 0;
	int level = 1;
	std::string stem;
	std::string answer;
	std::vector<std::string> lines;
	std::vector<std::string> tags;
	std::string uid;
	std::string status = "ready"; // "ready" | "draft"
	std::string author;
	std::string updated_by;
	std::string notes;
	std::string image;
	std::string audio;
	double audio_start = 0.0;
	double audio_end = 0.0;
	std::array<std::string, 4> option_images{};
	ProblemMetadata meta;

	bool operator==(const ProblemRecord&) const = default;
};

struct ProblemDeleteTarget
{
	int type = -1;
	int id = 0;
	std::string expected_hash;
};

struct ProblemTagsUpdate
{
	int type = -1;
	int id = 0;
	std::string expected_hash;
	std::vector<std::string> tags;
};

struct ProblemTypeStat
{
	const char* name = "";
	int total = 0;
	int unused = 0;
	int draft = 0;
	int missing_media = 0;
	int unused_missing_media = 0;
};

struct DrawnProblem
{
	int type = -1;
	int id = 0;
	std::string content;
	std::string answer;
	std::string extras[4];
	std::string uid;
	std::string status = "ready";
	std::string image;
	std::string audio;
	double audio_start = 0.0;
	double audio_end = 0.0;
	std::string option_images[4];
};

enum class DrawStatus
{
	Ok,
	InvalidType,
	NoUnused,
	BankCorrupted
};

struct MediaGcItem
{
	std::string filename;
	uint64_t size = 0;
};

struct MediaGcReport
{
	bool ok = false;
	int http_status = 200;
	std::string error;
	size_t scanned_files = 0;
	size_t referenced_count = 0;
	size_t skipped_recent_count = 0;
	size_t deleted_count = 0;
	uint64_t reclaimable_bytes = 0;
	uint64_t reclaimed_bytes = 0;
	std::vector<MediaGcItem> candidates;
	std::vector<std::string> warnings;
};

namespace bank_ops
{
	template <typename T>
	ProblemRecord to_record(int type, const T& p)
	{
		ProblemRecord rec;
		rec.type = type;
		rec.id = p.id;
		rec.level = p.complexity;
		rec.stem = p.content;
		rec.answer = p.answer;
		rec.tags = p.tags;
		rec.uid = p.uid;
		rec.status = effective_problem_status(p.status);
		rec.author = p.author;
		rec.updated_by = p.updated_by;
		rec.notes = p.notes;
		rec.image = p.image;
		rec.audio = p.audio;
		rec.audio_start = p.audio_start;
		rec.audio_end = p.audio_end;
		rec.meta = p.meta;
		rec.meta.status = rec.status;
		rec.meta.media.image = rec.image;
		rec.meta.media.audio = rec.audio;
		if constexpr (std::is_same_v<T, problem_choice>)
		{
			rec.lines = p.options;
			rec.option_images = p.option_images;
			rec.meta.media.images = p.option_images;
		}
		else if constexpr (std::is_same_v<T, problem_info>)
		{
			rec.lines = p.info;
			rec.meta.media.images = {};
		}
		else
		{
			rec.meta.media.images = {};
		}
		return rec;
	}

	std::string sha256_hex(const std::string& input);
	std::string compute_problem_content_hash(
		int type,
		const std::string& content,
		const std::string& answer,
		const std::vector<std::string>& extras);
	std::string compute_problem_content_hash(
		int type,
		const std::string& content,
		const std::string& answer,
		const std::vector<std::string>& extras,
		const std::string& image,
		const std::string& audio,
		const std::array<std::string, 4>& option_images,
		double audio_start = 0.0,
		double audio_end = 0.0);
	std::string compute_problem_content_hash(const ProblemRecord& rec);
	// 全字段修订哈希（含 uid/status/level/tags/author/updated_by/notes/媒体与音频片段），用于 CRUD 乐观锁
	std::string compute_problem_revision_hash(const ProblemRecord& rec);

	template <typename T>
	size_t find_problem_entry_index(const std::vector<std::pair<T, int>>& list, int id)
	{
		if (id >= 1 && static_cast<size_t>(id) <= list.size() && list[static_cast<size_t>(id - 1)].first.id == id)
			return static_cast<size_t>(id - 1);
		for (size_t i = 0; i < list.size(); ++i)
		{
			if (list[i].first.id == id)
				return i;
		}
		return std::string::npos;
	}

	template <typename T>
	const T* find_problem_by_id(const std::vector<std::pair<T, int>>& list, int id)
	{
		const size_t idx = find_problem_entry_index(list, id);
		return (idx != std::string::npos) ? &list[idx].first : nullptr;
	}

	template <typename T>
	bool is_duplicate_problem(const T& a, const T& b)
	{
		if (a.content != b.content || a.answer != b.answer
			|| a.image != b.image || a.audio != b.audio
			|| a.audio_start != b.audio_start || a.audio_end != b.audio_end
			|| effective_problem_status(a.status) != effective_problem_status(b.status)
			|| a.meta.pending_media != b.meta.pending_media)
			return false;
		if constexpr (std::is_same_v<T, problem_choice>)
			return a.options == b.options && a.option_images == b.option_images;
		else if constexpr (std::is_same_v<T, problem_info>)
			return a.info == b.info;
		else
			return true;
	}

	// 从文本流解析题目列表（convert 与 merge 共用同一套解析规则）
	bool parse_problems_stream(std::istream& in, problem_list& out, std::ostream& log = std::cout, bool log_parsed = true);

	// 在内存中去重并聚合「已使用」标记，随后从 1 起连续重排 ID
	void deduplicate_problem_list(problem_list& bank);

	// 将 incoming 中的非重复题目追加到 target，并按各自类型续接 ID
	void merge_problem_lists(problem_list& target, const problem_list& incoming, std::ostream& log = std::cout);

	// 将某场比赛抽走并标记为已使用的题目归还到题库
	size_t restore_used_problems(problem_list& bank, const problem_list& used_problems);

	// 汇总三类题型的总量、未用、草稿与缺媒体数量
	std::vector<ProblemTypeStat> collect_bank_stats(const problem_list& bank, const std::string& problem_dir = {});

	// 统计题库总题数
	int total_problem_count(const problem_list& bank);

	// 判断题库中是否存在任一含图片或音频的多媒体题目
	bool has_media_questions(const problem_list& bank);

	// 按题型与 ID 查找题目内容（供首次抽取或刷新/重新显示）
	bool lookup_problem(const problem_list& bank, int type, int id, DrawnProblem& out);

	// 轮答时随机选择可用数量 >= team_count 的难度（1-3）；无满足条件者返回 0
	int choose_round_complexity(const problem_list& bank, int type, size_t team_count, const std::string& problem_dir = {});

	// 从未使用题池抽取一道指定类型与难度的题目，并同步标记 live_bank 与 comp_problems
	DrawStatus draw_problem(
		problem_list& live_bank,
		problem_list& unused_bank,
		problem_list& comp_problems,
		int type,
		int requested_complexity,
		DrawnProblem& out,
		std::ostream& log = std::cout,
		const std::string& problem_dir = {});
}

class ProblemBankService
{
public:
	struct OperationResult
	{
		bool ok = false;
		std::string title;
		std::string summary;
		int before_count = 0;
		int after_count = 0;
	};

	explicit ProblemBankService(ProblemBankPaths paths = {})
		: paths_(std::move(paths)) {}

	const ProblemBankPaths& paths() const { return paths_; }
	std::string make_unique_upload_path(const std::string& tag = "upload") const;

	// 以下 *_unlocked 方法要求调用方已持有 problem_bank_mutex
	bool reload_unlocked(problem_list& live, problem_list& unused, std::ostream& log = std::cout) const;
	bool backup_unlocked(std::ostream& log = std::cout) const;
	OperationResult run_backup_unlocked(std::ostream& log = std::cout) const;
	OperationResult run_convert_unlocked(const std::string& input_file, problem_list& live, problem_list& unused, std::ostream& log = std::cout) const;
	OperationResult run_merge_unlocked(const std::string& input_file, problem_list& live, problem_list& unused, std::ostream& log = std::cout) const;
	OperationResult run_dedup_unlocked(problem_list& live, problem_list& unused, std::ostream& log = std::cout) const;
	OperationResult run_restore_unlocked(problem_list& live, problem_list& unused, std::ostream& log = std::cout) const;
	OperationResult run_release_orphaned_used_unlocked(problem_list& live, problem_list& unused, std::ostream& log = std::cout) const;
	OperationResult delete_problems_unlocked(
		const std::vector<ProblemDeleteTarget>& targets,
		const std::string& actor,
		problem_list& live,
		problem_list& unused,
		std::ostream& log = std::cout,
		bool require_expected_hash = true) const;

	size_t update_tags_unlocked(
		const std::vector<ProblemTagsUpdate>& updates,
		problem_list& live,
		problem_list* unused,
		std::ostream& log = std::cout) const;

	static bool is_review_active();
	static void set_review_active(bool active);
	bool is_problem_owned_by_any_competition_unlocked(int type, int id, std::string* out_comp_name = nullptr) const;
	bool release_single_used_unlocked(int type, int id, problem_list& live, problem_list& unused, std::ostream& log = std::cout) const;
	size_t return_problems_unlocked(const problem_list& used_problems, problem_list& live, problem_list& unused) const;

	// 在副本上抽题并完成比赛/全局题库落盘后再原子发布，任一步保存失败均保持原状态
	DrawStatus draw_for_competition_unlocked(
		problem_list& live,
		problem_list& unused,
		problem_list& comp_problems,
		const std::string& comp_problems_file,
		int type,
		int requested_complexity,
		DrawnProblem& out,
		std::ostream& log = std::cout,
		const std::function<bool(int, int)>& persist_metadata = {}) const;

	// 内部加锁并执行备份 + 原子写盘，用于桌面端单题新增/编辑
	int save_question(const ProblemRecord& draft, const ProblemRecord& original,
		problem_list& live, problem_list& unused, std::ostream& log = std::cout) const;

	// 孤立媒体文件预览/清理（扫描 live_bank、live/backup/历史快照目录内的题目 JSON 与比赛快照；拒绝在 !integrity_ok 下执行；跳过 grace_seconds 内文件）
	void run_media_gc_unlocked(
		bool dry_run,
		int64_t grace_seconds,
		size_t active_uploads,
		const problem_list& live_bank,
		MediaGcReport& out,
		std::ostream& log = std::cout) const;

private:
	ProblemBankPaths paths_;
};

#endif // RESPONDER_PROBLEM_BANK_SERVICE_H
