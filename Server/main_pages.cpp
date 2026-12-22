// main_pages.cpp : Responder 主页和菜单页派生类实现。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "responder_pages.h"
#include "responder_problem.h"
#include "responder_competition.h"
#include "responder_template.h"
#include "server_core.h"
#include "encoding.h"
#include "logging.h"
#include "template_engine.h"
#include "build.h"
#include "functions.h"
#include <cmath>
#include <unordered_set>

extern problem_list pl;
extern std::string authentic_pin;

namespace
{
	std::string render_start_inner(const std::string& alert_html)
	{
		return render_template("start.html", {
			{ "BUILD_VERSION", PROGRAM_BUILD_S },
			{ "LOGIN_ALERT", alert_html }
		});
	}

	std::string render_start_full_page(const std::string& alert_html)
	{
		return output_html_code("开始 - Responder", "", "开始", render_start_inner(alert_html), false, false);
	}

	bool constant_time_equals(const std::string& a, const std::string& b)
	{
		if (a.size() != b.size())
			return false;
		unsigned char diff = 0;
		for (size_t i = 0; i < a.size(); ++i)
			diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
		return diff == 0;
	}
}

void welcome_page::init()
{
    is_index_page = false;
    address = "/";
    browser_title = "欢迎 - Responder";

	is_request_login = false;
}
void welcome_page::generate_page(const request_context&, page_context& page) // '/'
{
    page.content = render_template("welcome.html");
}

void start_page::init()
{
    is_index_page = false;
    address = "/start";
    browser_title = "开始 - Responder";
    breadcrumb = "";
    page_title = "开始";

    is_request_login = false;
}
void start_page::generate_page(const request_context& ctx, page_context& page)
{
    page.headers.emplace_back("Cache-Control", "no-store");
    if (auth::validate_session(ctx.session_token))
    {
        page.status_code = 302;
        page.redirect_location = "/main";
        page.is_full_custom = true;
        return;
    }
    page.content = render_start_inner("");
}

void login_handler::init()
{
    address = "/start";

    is_request_login = false;
}
http_response_data login_handler::generate_http_response(const request_context& ctx)
{
    const std::string client_ip = ctx.remote_addr.empty() ? "unknown" : ctx.remote_addr;
    const auto rl = auth::check_login_rate_limit(client_ip);
    if (!rl.allowed)
    {
        std::cout << "[Auth] Rate-limited login attempt from " << client_ip
                  << " (retry_after=" << rl.retry_after_seconds << "s)" << std::endl;
        const std::string alert = R"(<div class="alert alert-warning py-2 px-3 small mb-3" role="alert">尝试次数过多，请等待 )"
            + std::to_string(rl.retry_after_seconds) + R"( 秒后再试。</div>)";
        http_response_data resp;
        resp.status = 429;
        resp.content_type = "text/html;charset=utf-8";
        resp.headers.emplace_back("Retry-After", std::to_string(rl.retry_after_seconds));
        resp.headers.emplace_back("Cache-Control", "no-store");
        resp.body = render_start_full_page(alert);
        return resp;
    }

    bool matched = false;
    std::string new_pin;
    if (ctx.has_param("pin"))
    {
        const std::string submitted_pin = ctx.get_param("pin");
        std::lock_guard<std::mutex> pin_lock(authentic_pin_mutex);
        if (!authentic_pin.empty() && constant_time_equals(submitted_pin, authentic_pin))
        {
            authentic_pin = generate_random_token(6, "0123456789"); // 生成新的PIN码，旧的PIN码失效
            new_pin = authentic_pin;
            matched = true;
        }
    }

    if (matched)
    {
        auth::record_login_success(client_ip);
        const std::string session_token = auth::create_session(client_ip);

        std::cout << "=================================================" << std::endl;
        std::cout << "[Auth] Successful login from " << client_ip << ". PIN rotated." << std::endl;
        std::cout << "=================================================" << std::endl;
        logging::write_console_only("Successful login. New PIN code: " + new_pin);

        http_response_data resp;
        resp.status = 302;
        resp.content_type = "text/html;charset=utf-8";
        resp.headers.emplace_back("Set-Cookie", auth::build_set_token_cookie_header(session_token));
        resp.headers.emplace_back("Location", "/main");
        resp.headers.emplace_back("Cache-Control", "no-store");
        resp.body = R"(<script>window.location.href = "/main";</script>)";
        return resp;
    }

    const auto fail_rl = auth::record_login_failure(client_ip);
    std::cout << "[Auth] Failed login attempt from " << client_ip
              << " (ip_failures=" << fail_rl.ip_failures
              << ", global_failures=" << fail_rl.global_failures << ")" << std::endl;

    http_response_data resp;
    resp.content_type = "text/html;charset=utf-8";
    resp.headers.emplace_back("Cache-Control", "no-store");
    if (fail_rl.retry_after_seconds > 0)
    {
        resp.status = 429;
        resp.headers.emplace_back("Retry-After", std::to_string(fail_rl.retry_after_seconds));
        const std::string alert = R"(<div class="alert alert-warning py-2 px-3 small mb-3" role="alert">PIN 码错误且失败次数过多，请等待 )"
            + std::to_string(fail_rl.retry_after_seconds) + R"( 秒后再试。</div>)";
        resp.body = render_start_full_page(alert);
    }
    else
    {
        resp.status = 401;
        const std::string alert = R"(<div class="alert alert-danger py-2 px-3 small mb-3" role="alert">PIN 码错误，请核对桌面端或控制台显示的 6 位数字后重试。</div>)";
        resp.body = render_start_full_page(alert);
    }
    return resp;
}

void main_page::init()
{
    address = "/main";
    browser_title = "主页 - Responder";
    breadcrumb = "";
    page_title = "控制台主页";

	is_request_login = true;
}
void main_page::generate_page(const request_context&, page_context& page)
{
	size_t completion_total = 0;
	size_t choice_total = 0;
	size_t info_total = 0;
	int completion_unused = 0;
	int choice_unused = 0;
	int info_unused = 0;
	bool bank_corrupt = false;
	{
		std::lock_guard bank_lock(problem_bank_mutex);
		completion_total = pl.completion_problems.size();
		choice_total = pl.choice_problems.size();
		info_total = pl.info_problems.size();

		completion_unused = problem_list::count_unused(pl.completion_problems, pl.problem_dir);
		choice_unused = problem_list::count_unused(pl.choice_problems, pl.problem_dir);
		info_unused = problem_list::count_unused(pl.info_problems, pl.problem_dir);
		bank_corrupt = !pl.integrity_ok;
	}

	auto calc_percent = [](int unused, size_t total) -> int {
		return total == 0 ? 0 : static_cast<int>(std::round(static_cast<double>(unused) / static_cast<double>(total) * 100.0));
	};

    bool comp_list_ok = false;
    const auto comlist = load_competition_list("data/competitions/list.json", &comp_list_ok);
    std::string competition_rows;
    std::unordered_set<std::string> seen_upper;
    int valid_count = 0;
    int skipped_count = 0;
    for (const auto& com : comlist)
    {
        if (!is_valid_competition_guid(com))
        {
            ++skipped_count;
            continue;
        }
        const std::string upper_guid = normalize_competition_guid(com);
        if (!seen_upper.insert(upper_guid).second)
            continue;

        const std::string comp_json = "data/competitions/" + com + "/competition.json";
        if (!file_exists_utf8(comp_json))
        {
            std::cout << "[WARN] Competition entry missing competition.json on main page: guid=" << com << std::endl;
            ++skipped_count;
            competition_rows += R"(
      <tr class="table-warning">
        <td class="fw-semibold">)" + html_escape("记录文件缺失 (" + com + ")") + R"(</td>
        <td><span class="badge text-bg-secondary">记录损坏</span></td>
        <td>
          <div class="d-flex flex-wrap gap-1">
            <a href="/main/competition/detail?guid=)" + html_escape(com) + R"(" class="btn btn-outline-secondary btn-sm">检查</a>
            <button type="button" class="btn btn-danger btn-sm js-force-cleanup-corrupt" data-guid=")" + html_escape(com) + R"(">强制清理</button>
          </div>
        </td>
      </tr>)";
            continue;
        }

        competition c;
        {
            auto comp_mutex = get_competition_mutex(com);
            std::lock_guard<std::mutex> comp_lock(*comp_mutex);
            c.load(com, false);
        }
        if (c.teams.empty())
        {
            std::cout << "[WARN] Unreadable or corrupted competition entry on main page: guid=" << com << std::endl;
            ++skipped_count;
            const std::string label = c.name.empty() ? ("损坏记录 (" + com + ")") : (c.name + " (损坏)");
            competition_rows += R"(
      <tr class="table-warning">
        <td class="fw-semibold">)" + html_escape(label) + R"(</td>
        <td><span class="badge text-bg-secondary">记录损坏</span></td>
        <td>
          <div class="d-flex flex-wrap gap-1">
            <a href="/main/competition/detail?guid=)" + html_escape(com) + R"(" class="btn btn-outline-secondary btn-sm">检查</a>
            <button type="button" class="btn btn-danger btn-sm js-force-cleanup-corrupt" data-guid=")" + html_escape(com) + R"(">强制清理</button>
          </div>
        </td>
      </tr>)";
            continue;
        }

        std::string status;
        switch (c.competition_status)
        {
        case competition::status::FINISHED:
            status = R"(<span class="badge text-bg-danger">已结束</span>)";
            break;
        case competition::status::NOT_STARTED:
            status = R"(<span class="badge text-bg-success">未开赛</span>)";
            break;
        case competition::status::ONGOING:
            status = R"(<span class="badge text-bg-primary">进行中</span>)";
            break;
        case competition::status::PAUSED:
            status = R"(<span class="badge text-bg-warning">暂停中</span>)";
            break;
        }

        competition_rows += R"(
      <tr>
        <td class="fw-semibold">)" + html_escape(c.name) + R"(</td>
        <td>)" + status + R"(</td>
        <td><a href="/main/competition/detail?guid=)" + html_escape(c.guid) + R"(" class="btn btn-outline-primary btn-sm">管理</a></td>
      </tr>)";
        ++valid_count;
    }

    std::string empty_hint;
    if (bank_corrupt)
        empty_hint += R"(<div class="alert alert-danger py-2 my-2 small"><strong>维护模式警告：</strong>主用题库文件完整性校验失败（存在损坏题目）。新抽题和部分编辑功能已暂停，请前往 <a href="/main/problems" class="alert-link">题库管理</a> 检查或从备份恢复。</div>)";
    if (!comp_list_ok)
        empty_hint += R"(<div class="alert alert-warning py-2 my-2 small">比赛索引文件 <code>data/competitions/list.json</code> 解析失败，请检查文件格式。</div>)";
    if (valid_count == 0 && skipped_count == 0)
        empty_hint += R"(<div class="text-center text-secondary py-4" style="font-size:14px;">暂无比赛，点击右上角「新建比赛」开始。</div>)";
    if (skipped_count > 0)
        empty_hint += "<div class=\"text-warning small py-1\">发现 " + std::to_string(skipped_count) + " 条损坏或无法读取的比赛记录，可点击对应行的“强制清理”移除。</div>";

    page.content = render_template("main.html", {
        { "CHOICE_UNUSED", std::to_string(choice_unused) },
        { "CHOICE_TOTAL", std::to_string(choice_total) },
        { "CHOICE_PERCENT", std::to_string(calc_percent(choice_unused, choice_total)) },
        { "COMPLETION_UNUSED", std::to_string(completion_unused) },
        { "COMPLETION_TOTAL", std::to_string(completion_total) },
        { "COMPLETION_PERCENT", std::to_string(calc_percent(completion_unused, completion_total)) },
        { "INFO_UNUSED", std::to_string(info_unused) },
        { "INFO_TOTAL", std::to_string(info_total) },
        { "INFO_PERCENT", std::to_string(calc_percent(info_unused, info_total)) },
        { "COMPETITION_ROWS", competition_rows },
        { "EMPTY_COMPETITION_HINT", empty_hint }
    });
}

void logout_handler::init()
{
    address = "/logout";
    is_request_login = true;
}

void logout_handler::set_handler(httplib::Server& svr)
{
    responder_post_request::set_handler(svr);
    svr.Get(address, [](const httplib::Request&, httplib::Response& res) {
        res.status = 405;
        res.set_header("Allow", "POST");
        res.set_content("Method Not Allowed", "text/plain;charset=utf-8");
    });
}

http_response_data logout_handler::generate_http_response(const request_context& ctx)
{
    auth::revoke_session(ctx.session_token);
    std::cout << "[Auth] Session logged out from "
              << (ctx.remote_addr.empty() ? "unknown" : ctx.remote_addr) << std::endl;

    http_response_data resp;
    resp.status = 302;
    resp.content_type = "text/html;charset=utf-8";
    resp.headers.emplace_back("Set-Cookie", auth::build_clear_token_cookie_header());
    resp.headers.emplace_back("Location", "/");
    resp.headers.emplace_back("Cache-Control", "no-store");
    resp.body = R"(<script>window.location.href = "/";</script>)";
    return resp;
}

void logout_all_handler::init()
{
    address = "/logout_all";
    is_request_login = true;
}

void logout_all_handler::set_handler(httplib::Server& svr)
{
    responder_post_request::set_handler(svr);
    svr.Get(address, [](const httplib::Request&, httplib::Response& res) {
        res.status = 405;
        res.set_header("Allow", "POST");
        res.set_content("Method Not Allowed", "text/plain;charset=utf-8");
    });
}

http_response_data logout_all_handler::generate_http_response(const request_context& ctx)
{
    auth::revoke_all_sessions();
    std::cout << "[AUDIT] All sessions revoked by request from "
              << (ctx.remote_addr.empty() ? "unknown" : ctx.remote_addr) << std::endl;

    http_response_data resp;
    resp.status = 302;
    resp.content_type = "text/html;charset=utf-8";
    resp.headers.emplace_back("Set-Cookie", auth::build_clear_token_cookie_header());
    resp.headers.emplace_back("Location", "/");
    resp.headers.emplace_back("Cache-Control", "no-store");
    resp.body = R"(<script>window.location.href = "/";</script>)";
    return resp;
}
