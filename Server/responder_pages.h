// responder_pages.h : Responder 主页和菜单页派生类定义。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#ifndef RESPONDER_MAIN_PAGES_H
#define RESPONDER_MAIN_PAGES_H

#include "responder_request.h"

class welcome_page : public responder_page
{
protected:
	void init() override;
	void generate_page(const request_context& ctx, page_context& page) override;
};

class start_page : public responder_page
{
protected:
	void init() override;
	void generate_page(const request_context& ctx, page_context& page) override;
};

class login_handler : public responder_post_request
{
protected:
	void init() override;
	http_response_data generate_http_response(const request_context& ctx) override;
};

class main_page : public responder_page
{
protected:
	void init() override;
	void generate_page(const request_context& ctx, page_context& page) override;
};

class logout_handler : public responder_post_request
{
public:
	void set_handler(httplib::Server& svr) override;
protected:
	void init() override;
	http_response_data generate_http_response(const request_context& ctx) override;
};

class logout_all_handler : public responder_post_request
{
public:
	void set_handler(httplib::Server& svr) override;
protected:
	void init() override;
	http_response_data generate_http_response(const request_context& ctx) override;
};

class new_competition_page : public responder_page
{
protected:
	void init() override;
	void generate_page(const request_context& ctx, page_context& page) override;
};

class new_competition_handler : public responder_post_request
{
protected:
	void init() override;
	std::string generate_response(const request_context& ctx) override;
};

class competition_edit_page : public responder_page
{
protected:
	void init() override;
	void generate_page(const request_context& ctx, page_context& page) override;
};

class competition_edit_handler : public responder_post_request
{
protected:
	void init() override;
	std::string generate_response(const request_context& ctx) override;
};

class competition_delete_handler : public responder_post_request
{
protected:
	void init() override;
	http_response_data generate_http_response(const request_context& ctx) override;
};

class competition_detail_page : public responder_page
{
protected:
	void init() override;
	void generate_page(const request_context& ctx, page_context& page) override;
};

class competition_display_page : public responder_page
{
protected:
	void init() override;
	void generate_page(const request_context& ctx, page_context& page) override;
};

class competition_display_scores_handler : public responder_post_request
{
protected:
	void init() override;
	http_response_data generate_http_response(const request_context& ctx) override;
};

class competition_display_problem_handler : public responder_post_request
{
protected:
	void init() override;
	http_response_data generate_http_response(const request_context& ctx) override;
};

class competition_display_session_handler : public responder_post_request
{
protected:
	void init() override;
	http_response_data generate_http_response(const request_context& ctx) override;
};

class competition_enddisplay_handler : public responder_post_request
{
protected:
	void init() override;
	http_response_data generate_http_response(const request_context& ctx) override;
};

class competition_start_handler : public responder_post_request
{
protected:
	void init() override;
	http_response_data generate_http_response(const request_context& ctx) override;
};

class competition_pause_handler : public responder_post_request
{
protected:
	void init() override;
	http_response_data generate_http_response(const request_context& ctx) override;
};

class competition_resume_handler : public responder_post_request
{
protected:
	void init() override;
	http_response_data generate_http_response(const request_context& ctx) override;
};

class competition_finish_handler : public responder_post_request
{
protected:
	void init() override;
	http_response_data generate_http_response(const request_context& ctx) override;
};

class competition_copy_handler : public responder_post_request
{
protected:
	void init() override;
	http_response_data generate_http_response(const request_context& ctx) override;
};

// ===== 题库管理（原 Problems Generator 的 Web 化）=====

class problem_manage_page : public responder_page
	// 题库管理主页：显示题库存量，提供转换 / 合并 / 查重 / 备份等操作入口
{
protected:
	void init() override;
	void generate_page(const request_context& ctx, page_context& page) override;
};

class problem_manage_handler : public responder_post_page
	// 处理题库操作表单：接收上传的 txt，执行 转换 / 合并 / 查重 / 备份，并渲染结果页
{
protected:
	void init() override;
	void generate_page(const request_context& ctx, page_context& page) override;
};

class problem_review_handler : public responder_post_request
	// AI 重复考点审查异步接口：POST 启动任务，GET 轮询进度与结果
{
public:
	~problem_review_handler() override;
	void set_handler(httplib::Server& svr) override;
protected:
	void init() override;
	http_response_data generate_http_response(const request_context& ctx) override;
};

class problem_review_cancel_handler : public responder_post_request
	// 请求取消当前 Web AI 审查任务
{
protected:
	void init() override;
	http_response_data generate_http_response(const request_context& ctx) override;
};

class problem_review_delete_handler : public responder_post_request
	// 人工确认后删除勾选重复题（强制自动备份 + 全文审计日志）
{
protected:
	void init() override;
	http_response_data generate_http_response(const request_context& ctx) override;
};

class problem_media_get_handler
	// 受保护的内容哈希媒体读取接口（GET/HEAD /main/problems/media/<filename>，支持 Range / 206）
{
public:
	void set_handler(httplib::Server& svr);
};

class problem_media_upload_handler
	// 直接上传接口（POST /main/problems/media/upload，multipart/form-data，受 8 MB 全局上限约束；更大文件请走分片上传）
{
public:
	void set_handler(httplib::Server& svr);
};

class problem_media_upload_init_handler
	// 分片上传初始化（POST /main/problems/media/upload/init）
{
public:
	void set_handler(httplib::Server& svr);
};

class problem_media_upload_chunk_handler
	// 分片写入（POST /main/problems/media/upload/chunk?upload_id=...&index=...，raw ≤4MB）
{
public:
	void set_handler(httplib::Server& svr);
};

class problem_media_upload_commit_handler
	// 分片提交与魔数/哈希落盘（POST /main/problems/media/upload/commit）
{
public:
	void set_handler(httplib::Server& svr);
};

class problem_media_upload_abort_handler
	// 取消分片上传（POST /main/problems/media/upload/abort）
{
public:
	void set_handler(httplib::Server& svr);
};

class problem_api_list_handler
	// 题库分页筛选查询（GET /main/problems/api/list）
{
public:
	void set_handler(httplib::Server& svr);
};

class problem_api_item_handler
	// 单题详情查询（GET /main/problems/api/item?type=&id=）
{
public:
	void set_handler(httplib::Server& svr);
};

class problem_api_create_handler
	// 单题新增（POST /main/problems/api/create）
{
public:
	void set_handler(httplib::Server& svr);
};

class problem_api_update_handler
	// 单题编辑（POST /main/problems/api/update，强制 expected_hash 乐观锁）
{
public:
	void set_handler(httplib::Server& svr);
};

class problem_api_delete_handler
	// 单题/批量删除（POST /main/problems/api/delete，强制 expected_hash 乐观锁与自动备份）
{
public:
	void set_handler(httplib::Server& svr);
};

class problem_package_upload_init_handler
	// .zip 题库包分片上传初始化（POST /main/problems/package/upload/init）
{
public:
	void set_handler(httplib::Server& svr);
};

class problem_package_upload_chunk_handler
	// .zip 题库包分片写入（POST /main/problems/package/upload/chunk?upload_id=&index=）
{
public:
	void set_handler(httplib::Server& svr);
};

class problem_package_upload_finalize_handler
	// .zip 题库包分片完成并立即执行只读预校验（POST /main/problems/package/upload/finalize）
{
public:
	void set_handler(httplib::Server& svr);
};

class problem_package_inspect_handler
	// 重新执行 .zip 题库包 Dry-run 预校验（POST /main/problems/package/inspect）
{
public:
	void set_handler(httplib::Server& svr);
};

class problem_package_merge_handler
	// 执行按 UID 合并导入（POST /main/problems/package/merge）
{
public:
	void set_handler(httplib::Server& svr);
};

class problem_package_abort_handler
	// 取消上传或清理暂存题库包（POST /main/problems/package/abort）
{
public:
	void set_handler(httplib::Server& svr);
};

class problem_package_export_handler
	// 导出全量或筛选后的 .zip 题库包（GET /main/problems/package/export）
{
public:
	void set_handler(httplib::Server& svr);
};

class problem_media_gc_handler
	// 孤立媒体文件预览/清理（GET dry-run 预览，POST confirmed=true 执行清理）
{
public:
	void set_handler(httplib::Server& svr);
};

class problem_authoring_handler : public responder_post_request
	// AI 辅助出题工作台接口（POST /main/problems/ai_generate，复用 PR #61 严格草稿审核流程）
{
protected:
	void init() override;
	http_response_data generate_http_response(const request_context& ctx) override;
};

void cancel_web_problem_review_jobs();
void cancel_web_ai_authoring_jobs();

#endif // RESPONDER_MAIN_PAGES_H
