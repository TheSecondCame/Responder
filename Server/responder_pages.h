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

class problem_authoring_handler : public responder_post_request
{
public:
	void init() override;
	http_response_data generate_http_response(const request_context& ctx) override;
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

void cancel_web_problem_review_jobs();

#endif // RESPONDER_MAIN_PAGES_H
