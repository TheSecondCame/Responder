// Authenticated Web authoring. Only the local administrator controls the upstream.
#include "responder_pages.h"
#include "ai_authoring.h"
#include "ai_client.h"
#include <chrono>
#include <mutex>

extern problem_list pl;
extern problem_list pl_unused;

namespace
{
	using Clock = std::chrono::steady_clock;
	const ProblemBankService bank;
	struct Generation
	{
		std::mutex mutex;
		std::string owner, id;
		std::atomic<bool> cancelled{false};
		Clock::time_point next{};
	} job;

	struct ReleaseJob
	{
		~ReleaseJob()
		{
			std::lock_guard lock(job.mutex);
			job.owner.clear();
			job.id.clear();
		}
	};

	json parse_object(const std::string& s)
	{
		auto j = json::parse(s, [](int depth, json::parse_event_t, json&) {
			authoring::require(depth <= 8);
			return true;
		});
		authoring::require(j.is_object());
		return j;
	}

	http_response_data generate(const request_context& ctx, const json& input)
	{
		const auto cfg = ai::load_ai_config();
		if (!cfg.enabled || cfg.provider == "local-only" || cfg.provider == "local" || cfg.provider == "none")
			return make_json_error("请先在服务端启用远程 AI 接口。", 403);
		const auto system = authoring::prompt(input);
		const auto id = ctx.get_param("job");
		authoring::require(!id.empty() && id.size() <= 64);
		{
			std::lock_guard lock(job.mutex);
			const auto now = Clock::now();
			if (!job.id.empty() || now < job.next)
				return make_json_error("有请求正在生成或提交过快，请稍后再试。", 429);
			job.id = id;
			job.owner = ctx.session_token;
			job.next = now + std::chrono::seconds(3);
			job.cancelled = false;
		}
		ReleaseJob release;
		// No bank or state lock while waiting for WinHTTP.
		const auto result = ai::call_openai_compatible_chat(cfg, system, input.dump(), &job.cancelled);
		if (result.cancelled || job.cancelled.load()) return make_json_error("已取消生成。", 409);
		if (result.timed_out) return make_json_error("模型响应超时。", 504);
		if (!result.ok)
		{
			// Never forward provider messages, URLs, response bodies or exception text.
			const auto code = "HTTP " + std::to_string(result.http_status);
			return make_json_error(result.http_status ? "模型接口请求失败，" + code : "模型连接失败，请检查服务端配置。", 502);
		}
		try
		{
			authoring::require(result.content.size() <= 96 * 1024);
			auto parsed = parse_object(ai::extract_json_from_llm_text(result.content));
			auto data = authoring::validate_reply(input, parsed);
			const auto output = data.dump();
			if (ai::redact_secrets(output) != output ||
				(!cfg.api_key.empty() && output.find(cfg.api_key) != std::string::npos))
				return make_json_error("模型输出含敏感信息，已丢弃。", 502);
			return make_json_ok(data);
		}
		catch (const std::exception&) { return make_json_error("模型输出不符合题目格式，整批已丢弃。", 502); }
	}

	std::string revision(const ProblemRecord& r)
	{
		auto j = authoring::fields(r);
		r.meta.write(j);
		return bank_ops::sha256_hex(j.dump());
	}

	http_response_data list_drafts()
	{
		json items = json::array();
		std::lock_guard lock(problem_bank_mutex);
		auto append = [&](int type, const auto& entries) {
			for (const auto& [q, used] : entries)
			{
				if (used || q.meta.source != "ai" || q.meta.status != "draft") continue;
				auto r = bank_ops::to_record(type, q);
				auto item = authoring::fields(r);
				r.meta.write(item);
				item["id"] = r.id;
				item["revision"] = revision(r);
				items.push_back(std::move(item));
			}
		};
		append(0, pl.choice_problems);
		append(1, pl.completion_problems);
		append(2, pl.info_problems);
		return make_json_ok({{"items",items}});
	}

	ProblemRecord current_draft(const json& input)
	{
		const int type = authoring::number(input.at("type"), 0, 2);
		const int id = authoring::number(input.at("id"), 1, 2147483647);
		std::lock_guard lock(problem_bank_mutex);
		auto lookup = [&](const auto& entries) {
			const auto* q = bank_ops::find_problem_by_id(entries, id);
			if (!q || q->meta.source != "ai" || q->meta.status != "draft") return ProblemRecord{};
			auto r = bank_ops::to_record(type, *q);
			if (input.at("revision") != revision(r)) return ProblemRecord{};
			return r;
		};
		if (type == 0) return lookup(pl.choice_problems);
		if (type == 1) return lookup(pl.completion_problems);
		return lookup(pl.info_problems);
	}

	http_response_data save(const std::string& action, const json& input)
	{
		ProblemRecord original, record;
		if (action != "add")
		{
			original = current_draft(input);
			if (!original.id) return make_json_error("草稿已变更，请刷新后重试。", 409);
		}
		if (action == "approve")
		{
			authoring::keys(input, {"id","type","revision","confirmed"});
			authoring::require(input.at("confirmed") == true);
			if (!original.meta.pending_media.empty())
				return make_json_error("请先补齐待配媒体文件后再加入比赛。", 409);
			record = original;
			record.meta.status = "ready";
		}
		else
		{
			record = authoring::question(input.at("question"));
			if (action == "add")
			{
				authoring::keys(input, {"question","media"});
				record.meta.pending_media = authoring::media_kind(input.at("media"));
			}
			else
			{
				authoring::keys(input, {"id","type","revision","question"});
				authoring::require(record.type == original.type);
				record.meta = original.meta;
			}
		}
		record.status = record.meta.status;
		record.image = record.meta.media.image;
		record.audio = record.meta.media.audio;
		record.option_images = record.meta.media.images;
		try
		{
			const int id = bank.save_question(record, original, pl, pl_unused);
			return make_json_ok({{"id",id},{"status",record.meta.status}});
		}
		catch (const std::exception&)
		{
			return make_json_error("保存失败，请检查题库、备份目录或版本冲突。当前输入已保留。", 409);
		}
	}
}

void problem_authoring_handler::init()
{
	address = "/main/problems/ai_generate";
	is_request_login = true;
	is_json_api = true;
}

http_response_data problem_authoring_handler::generate_http_response(const request_context& ctx)
{
	try
	{
		const auto action = ctx.get_param("action");
		if (action == "cancel")
		{
			std::lock_guard lock(job.mutex);
			if (job.id.empty() || job.owner != ctx.session_token || job.id != ctx.get_param("job"))
				return make_json_error("未找到正在生成的任务。", 404);
			job.cancelled = true;
			return make_json_ok();
		}
		if (action == "list") return list_drafts();
		const auto payload = ctx.get_param("payload");
		authoring::require(payload.size() <= 16384);
		const auto input = parse_object(payload);
		if (action == "generate") return generate(ctx, input);
		if (action == "add" || action == "edit" || action == "approve") return save(action, input);
	}
	catch (const std::exception&) {}
	return make_json_error("题目参数无效，请检查题型、选项、标签与长度。", 400);
}

void cancel_web_ai_authoring_jobs()
{
	job.cancelled.store(true, std::memory_order_release);
}
