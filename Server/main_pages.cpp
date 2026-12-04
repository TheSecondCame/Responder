// main_pages.cpp : Responder 主页和菜单页派生类实现。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "responder_pages.h"
#include "responder_problem.h"
#include "responder_competition.h"
#include "server_core.h"
#include "encoding.h"
#include "template_engine.h"
#include "build.h"
#include <cmath>

extern problem_list pl;
extern std::string authentic_pin;
extern std::string authentic_token;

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
void start_page::generate_page(const request_context&, page_context& page)
{
    page.content = render_template("start.html", {
        { "BUILD_VERSION", PROGRAM_BUILD_S }
    });
}

void login_handler::init()
{
    address = "/start";

    is_request_login = false;
}
std::string login_handler::generate_response(const request_context& ctx)
{
	// TODO: 增加次数检测，防止暴力破解

    if (ctx.has_param("pin"))
    {
        const std::string submitted_pin = ctx.get_param("pin");
        std::string new_pin;
        bool matched = false;
        {
            std::lock_guard<std::mutex> pin_lock(authentic_pin_mutex);
            if (submitted_pin == authentic_pin)
            {
                authentic_pin = generate_random_token(6, "0123456789"); // 生成新的PIN码，旧的PIN码失效
                new_pin = authentic_pin;
                matched = true;
            }
        }
        if (matched)
        {
            std::cout << "=================================================" << std::endl;
            std::cout << "Successful login. New PIN code: " << new_pin << std::endl;
            std::cout << "=================================================" << std::endl;

		    return R"(
<script> 
    document.cookie = "token=)" + authentic_token + R"(; path=/;";
    window.location.href = "/main";
</script>
    )";
        }
    }

    return R"(
<script> window.location.href = "/start"; </script>
)";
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
	std::lock_guard bank_lock(problem_bank_mutex);
    const size_t completion_total = pl.completion_problems.size();
	const size_t choice_total = pl.choice_problems.size();
	const size_t info_total = pl.info_problems.size();

	const int completion_unused = problem_list::count_unused(pl.completion_problems);
	const int choice_unused = problem_list::count_unused(pl.choice_problems);
	const int info_unused = problem_list::count_unused(pl.info_problems);

	auto calc_percent = [](int unused, size_t total) -> int {
		return total == 0 ? 0 : static_cast<int>(std::round(static_cast<double>(unused) / static_cast<double>(total) * 100.0));
	};

    const auto comlist = load_competition_list("data/competitions/list.json");
    std::string competition_rows;
    for (const auto& com : comlist)
    {
        if (!is_valid_competition_guid(com))
            continue;
        competition c;
        c.load(com);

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
    }

    const std::string empty_hint = comlist.empty()
        ? R"(<div class="text-center text-secondary py-4" style="font-size:14px;">暂无比赛，点击右上角「新建比赛」开始。</div>)"
        : "";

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

void logout_page::init()
{
    address = "/logout";

    is_full_custom = true;
    is_request_login = true;
}
void logout_page::generate_page(const request_context&, page_context& page)
{
	page.content = R"(
<script>
    document.cookie="token=; expires=Thu, 01 Jan 1970 00:00:00 UTC; path=/;";
    window.location.href = "/";
</script>
    )";
}
