// ai_client.h : AI 配置加载与 WinHTTP OpenAI-Compatible 客户端。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#ifndef RES_AI_CLIENT_H
#define RES_AI_CLIENT_H

#include <atomic>
#include <string>

namespace ai
{
	struct AiConfig
	{
		bool enabled = false;
		std::string provider = "openai-compatible";
		std::string endpoint = "https://api.deepseek.com/chat/completions";
		std::string model = "deepseek-chat";
		std::string api_key;
		int batch_size = 30;
		int concurrency = 4;
		int timeout_ms = 60000;
		bool send_content = false;
		bool allow_insecure_http = false;
		bool exact_endpoint = false;

		bool loaded_from_file = false;
		std::string config_error;
	};

	struct AiChatResult
	{
		bool ok = false;
		int http_status = 0;
		std::string content;
		std::string error;
		bool timed_out = false;
		bool cancelled = false;
	};

	// 从 data/ai.json（或指定路径）加载 AI 审查配置；允许通过环境变量 RESPONDER_AI_KEY 覆盖 api_key。
	AiConfig load_ai_config(const std::string& path = "data/ai.json");

	// 将类似 http://127.0.0.1:11434/v1 的基地址规范化为 .../chat/completions 端点。
	std::string normalize_chat_completions_endpoint(const std::string& raw);

	// 计算规范化端点 URL 的不可逆 SHA-256 摘要用于缓存身份比对（绝不持久化明文端点或 URL 凭据，也不混入独立配置的 api_key）。
	std::string compute_endpoint_cache_digest(const std::string& raw);

	// 判断端点是否为本机回环地址（127.0.0.1 / localhost / ::1）。
	bool is_loopback_endpoint(const std::string& url);

	// 提取模型输出中的 JSON 文本（兼容 ```json 代码块包裹）。
	std::string extract_json_from_llm_text(const std::string& raw);

	// 脱敏日志或错误中的 Bearer / sk- 密钥片段。
	std::string redact_secrets(const std::string& text);

	// 调用 OpenAI-compatible Chat Completions 接口，禁止跨站重定向与未授权明文 HTTP，支持异步取消与总超时。
	AiChatResult call_openai_compatible_chat(
		const AiConfig& cfg,
		const std::string& system_prompt,
		const std::string& user_prompt,
		const std::atomic<bool>* cancel_flag = nullptr);
}

#endif // RES_AI_CLIENT_H
