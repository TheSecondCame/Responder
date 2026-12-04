// competition_pages.cpp : Responder 比赛管理页面实现。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "responder_pages.h"
#include "responder_problem.h"
#include "responder_competition.h"
#include "competition_scoring.h"
#include "problem_bank_service.h"
#include "responder_template.h"
#include "template_engine.h"
#include "functions.h"
#include "encoding.h"
#include "build.h"
#include <algorithm>
#include <ctime>
#include <mutex>
#include <sstream>
#include <utility>

extern problem_list pl;
extern problem_list pl_unused;

namespace
{
	std::string safe_json_for_script(const json& j)
	{
		std::string s = j.dump();
		std::string out;
		out.reserve(s.size());
		for (char ch : s)
		{
			if (ch == '<')
				out += "\\u003c";
			else
				out.push_back(ch);
		}
		return out;
	}

	bool try_parse_int(const std::string& s, int& out)
	{
		if (s.empty())
			return false;
		try
		{
			size_t idx = 0;
			int val = std::stoi(s, &idx);
			if (idx != s.size())
				return false;
			out = val;
			return true;
		}
		catch (...)
		{
			return false;
		}
	}

	bool parse_int_in_range(const request_context& ctx, const std::string& key, int min_val, int max_val, int& out)
	{
		if (!ctx.has_param(key))
			return false;
		int val = 0;
		if (!try_parse_int(ctx.get_param(key), val))
			return false;
		if (val < min_val || val > max_val)
			return false;
		out = val;
		return true;
	}

	std::string build_error_body(const std::string& title, const std::string& detail,
		const std::string& back_href, const std::string& back_label)
	{
		return render_template("error.html", {
			{ "TITLE", html_escape(title) },
			{ "DETAIL", html_escape(detail) },
			{ "BACK_HREF", html_escape(back_href) },
			{ "BACK_LABEL", html_escape(back_label) }
		});
	}

	void render_error(page_context& page, const std::string& title, const std::string& detail,
		int status_code = 400, const std::string& back_href = "/main", const std::string& back_label = "返回主页")
	{
		page.status_code = status_code;
		page.is_index_page = true;
		page.is_full_custom = false;
		page.browser_title = html_escape(title) + " - Responder";
		page.page_title = html_escape(title);
		page.breadcrumb = R"(<li><a href="/main">主页</a></li><li>错误提示</li>)";
		page.content = build_error_body(title, detail, back_href, back_label);
	}

	std::string render_error_page_html(const std::string& title, const std::string& detail,
		const std::string& back_href = "/main", const std::string& back_label = "返回主页")
	{
		return output_html_code(
			html_escape(title) + " - Responder",
			R"(<li><a href="/main">主页</a></li><li>错误提示</li>)",
			html_escape(title),
			build_error_body(title, detail, back_href, back_label),
			true,
			true);
	}

	const char* competition_status_label(competition::status s)
	{
		switch (s)
		{
		case competition::NOT_STARTED: return "未开赛";
		case competition::ONGOING: return "进行中";
		case competition::PAUSED: return "暂停中";
		case competition::FINISHED: return "已结束";
		default: return "未知状态";
		}
	}

	const ProblemBankService g_bank_service;

	std::string render_problem_html(int type, int id, const std::string& p_content, const std::string p_info[5], const std::string& p_ans)
	{
		return render_template("problem_card.html", {
			{ "TYPE", std::to_string(type) },
			{ "ID", std::to_string(id) },
			{ "CONTENT", html_escape(p_content) },
			{ "OPT1", html_escape(p_info[1]) },
			{ "OPT2", html_escape(p_info[2]) },
			{ "OPT3", html_escape(p_info[3]) },
			{ "OPT4", html_escape(p_info[4]) },
			{ "ANSWER", html_escape(p_ans) }
		});
	}

	std::string render_drawn_problem_html(const DrawnProblem& p)
	{
		std::string p_info[5];
		for (int i = 0; i < 4; ++i)
			p_info[i + 1] = p.extras[i];
		return render_problem_html(p.type, p.id, p.content, p_info, p.answer);
	}

	bool lookup_and_render_problem(int type, int id, std::string& out_html)
	{
		DrawnProblem problem;
		if (!bank_ops::lookup_problem(pl, type, id, problem))
			return false;
		out_html = render_drawn_problem_html(problem);
		return true;
	}

	std::string render_competition_form(const std::string& heading_help, const competition* existing,
		const std::string& cancel_href, const std::string& submit_label)
	{
		std::string team_rows;
		if (existing != nullptr)
		{
			for (size_t i = 1; i <= existing->teams.size(); ++i)
			{
				const std::string idx = std::to_string(i);
				team_rows += "\n<tr><td><b>" + idx + "</b></td><td>\n"
					"<input type=\"text\" name=\"teamName" + idx + "\" class=\"form-control form-control-sm\" placeholder=\"请输入第 " + idx + " 个队伍名称\" value=\""
					+ html_escape(existing->teams[i - 1].first) + "\" autocomplete=\"off\" required>\n"
					"</td><td><kbd class=\"r-kbd\">" + std::string(1, existing->teams[i - 1].second) + "</kbd></td></tr>";
			}
		}

		return render_template("competition_form.html", {
			{ "HEADING_HELP", html_escape(heading_help) },
			{ "NAME_VALUE", existing ? html_escape(existing->name) : "" },
			{ "DESC_VALUE", existing ? html_escape(existing->description) : "" },
			{ "TEAM_ROWS", team_rows },
			{ "INITIAL_TEAM_COUNT", std::to_string(existing ? existing->teams.size() : 0) },
			{ "CHOICE_AVAILABLE", std::to_string(problem_list::count_unused(pl.choice_problems)) },
			{ "CHOICE_COUNT", std::to_string(existing ? existing->choice_count : 0) },
			{ "COMPLETION_AVAILABLE", std::to_string(problem_list::count_unused(pl.completion_problems)) },
			{ "COMPLETION_COUNT", std::to_string(existing ? existing->completion_count : 0) },
			{ "INFO_AVAILABLE", std::to_string(problem_list::count_unused(pl.info_problems)) },
			{ "INFO_COUNT", std::to_string(existing ? existing->info_count : 0) },
			{ "CANCEL_HREF", html_escape(cancel_href) },
			{ "SUBMIT_LABEL", html_escape(submit_label) },
			{ "BUILD_VERSION", PROGRAM_BUILD_S }
		});
	}

	struct ApiCompetitionContext
	{
		std::string guid;
		competition comp;
		std::unique_lock<std::mutex> bank_lock;
		std::unique_lock<std::mutex> comp_lock;
	};

	bool acquire_competition_for_api(const request_context& ctx, const char* endpoint, bool lock_bank,
		ApiCompetitionContext& out, http_response_data& err_resp)
	{
		if (!ctx.has_param("guid"))
		{
			std::cout << "[WARN] POST " << endpoint << " missing guid" << std::endl;
			err_resp = make_json_error("guid not found", 400);
			return false;
		}
		out.guid = ctx.get_param("guid");
		if (!is_valid_competition_guid(out.guid))
		{
			std::cout << "[WARN] POST " << endpoint << " invalid guid: " << out.guid << std::endl;
			err_resp = make_json_error("invalid guid", 400);
			return false;
		}

		// Lock order must always acquire problem_bank_mutex before competition mutex.
		if (lock_bank)
			out.bank_lock = std::unique_lock<std::mutex>(problem_bank_mutex);
		auto comp_mutex = get_competition_mutex(out.guid);
		out.comp_lock = std::unique_lock<std::mutex>(*comp_mutex);

		out.comp.load(out.guid);
		if (out.comp.teams.empty())
		{
			std::cout << "[WARN] POST " << endpoint << " competition not found: guid=" << out.guid << std::endl;
			err_resp = make_json_error("guid not existed", 404);
			return false;
		}
		return true;
	}
}

void new_competition_page::init()
{
    address = "/main/competition/new";
    browser_title = "新建比赛 - Responder";
    breadcrumb = R"(<li><a href="/main">主页</a></li><li>新建比赛</li>)";
    page_title = "新建比赛";

	is_request_login = true;
}
void new_competition_page::generate_page(const request_context&, page_context& page)
{
	std::lock_guard bank_lock(problem_bank_mutex);
	page.content = render_competition_form(
		"在此处填写比赛名称与简介。",
		nullptr,
		"/main",
		"创建比赛");
}

void new_competition_handler::init()
{
    address = "/main/competition/new";

    is_request_login = true;
}
std::string new_competition_handler::generate_response(const request_context& ctx)
{
    int teamCount = 0;
    for (const auto& param : ctx.params)
        if (param.first.substr(0, 8) == "teamName")
            teamCount++;

    const std::string name = ctx.get_param("name");
    int choice_count = 0, completion_count = 0, info_count = 0;
    if (name.empty() || teamCount < 2 || teamCount > 4
        || !parse_int_in_range(ctx, "choiceCount", 0, 100000, choice_count)
        || !parse_int_in_range(ctx, "completionCount", 0, 100000, completion_count)
        || !parse_int_in_range(ctx, "infoCount", 0, 100000, info_count))
    {
        std::cout << "[WARN] Rejected new competition submission: invalid parameters (name=\"" << name
            << "\", teamCount=" << teamCount << ")" << std::endl;
        return render_error_page_html("创建比赛失败", "比赛名称、参赛队伍数量（2–4 队）或题目数量参数无效，请返回重试。", "/main/competition/new", "返回新建比赛");
    }

    competition c;
	c.guid = competition::generate_guid();
    c.name = name;
	c.description = ctx.get_param("description");
	c.choice_count = choice_count;
	c.completion_count = completion_count;
	c.info_count = info_count;
	c.competition_status = competition::NOT_STARTED;
	for (int i = 1; i <= teamCount; i++)
    {
        std::string teamName = ctx.get_param("teamName" + std::to_string(i));
        if (teamName.empty())
        {
            std::cout << "[WARN] Rejected new competition submission: empty teamName" << i << std::endl;
            return render_error_page_html("创建比赛失败", "参赛队伍名称不能为空，请返回检查后重试。", "/main/competition/new", "返回新建比赛");
        }
        char key = 64 + i; // 从 A 开始绑定按键
        c.teams.push_back(std::make_pair(teamName, key));
    }
    c.save();

    auto comlist = load_competition_list("data/competitions/list.json");
	comlist.push_back(c.guid);
	save_competition_list("data/competitions/list.json", comlist);

    std::cout << "Created competition: guid=" << c.guid << " (" << c.name << "), status="
        << competition_status_name(c.competition_status) << std::endl;

    return R"(
<script> window.location.href = "/main/competition/detail?guid=)" + c.guid + R"("; </script>
)";
}

void competition_edit_page::init()
{
    address = "/main/competition/edit";

    is_request_login = true;
}
void competition_edit_page::generate_page(const request_context& ctx, page_context& page)
{
	std::lock_guard bank_lock(problem_bank_mutex);
    if (!ctx.has_param("guid"))
    {
        std::cout << "[WARN] GET /main/competition/edit missing guid" << std::endl;
        render_error(page, "缺少比赛 ID", "请求缺少 guid 参数，无法打开编辑页面。", 400);
        return;
    }
    const std::string guid = ctx.get_param("guid");
    if (!is_valid_competition_guid(guid))
    {
        std::cout << "[WARN] GET /main/competition/edit invalid guid: " << guid << std::endl;
        render_error(page, "无效的比赛 ID", "比赛 ID 格式不合法。", 400);
        return;
    }

    competition c;
    c.load(guid);

    if (c.teams.size() == 0)
    {
        std::cout << "[WARN] GET /main/competition/edit competition not found: guid=" << guid << std::endl;
        render_error(page, "比赛不存在", "找不到对应的比赛记录（guid=" + guid + "）。", 404);
        return;
	}
	if (c.competition_status != competition::status::NOT_STARTED)
    {
        std::cout << "[WARN] GET /main/competition/edit blocked for status="
            << competition_status_name(c.competition_status) << ", guid=" << guid << std::endl;
        render_error(page, "当前状态不允许编辑",
            std::string("比赛处于「") + competition_status_label(c.competition_status) + "」状态，仅「未开赛」的比赛可以编辑。",
            409, "/main/competition/detail?guid=" + guid, "返回比赛详情");
        return;
    }

    page.browser_title = html_escape(c.name) + " - 编辑比赛 - Responder";
    page.breadcrumb = R"(<li><a href="/main">主页</a></li><li><a href="/main/competition/detail?guid=)" + html_escape(c.guid) + R"(">)" + html_escape(c.name) + R"(</a></li><li>编辑比赛</li>)";
    page.page_title = "<b>" + html_escape(c.name) + "</b> - 编辑比赛";

    page.content = render_competition_form(
        "在此处修改比赛名称与简介。",
        &c,
        "/main/competition/detail?guid=" + guid,
        "保存修改");
}

void competition_edit_handler::init()
{
    address = "/main/competition/edit";

    is_request_login = true;
}
std::string competition_edit_handler::generate_response(const request_context& ctx)
{
    if (!ctx.has_param("guid"))
    {
        std::cout << "[WARN] POST /main/competition/edit missing guid" << std::endl;
        return render_error_page_html("缺少比赛 ID", "请求缺少 guid 参数，无法保存修改。");
    }
    const std::string guid = ctx.get_param("guid");
    if (!is_valid_competition_guid(guid))
    {
        std::cout << "[WARN] POST /main/competition/edit invalid guid: " << guid << std::endl;
        return render_error_page_html("无效的比赛 ID", "比赛 ID 格式不合法。");
    }

    auto comp_mutex = get_competition_mutex(guid);
    std::lock_guard<std::mutex> comp_lock(*comp_mutex);

    competition c;
    c.load(guid);

    if (c.teams.size() == 0)
    {
        std::cout << "[WARN] POST /main/competition/edit competition not found: guid=" << guid << std::endl;
        return render_error_page_html("比赛不存在", "找不到对应的比赛记录（guid=" + guid + "）。");
    }
    if (c.competition_status != competition::status::NOT_STARTED)
    {
        std::cout << "[WARN] POST /main/competition/edit blocked for status="
            << competition_status_name(c.competition_status) << ", guid=" << guid << std::endl;
        return render_error_page_html("当前状态不允许编辑",
            std::string("比赛处于「") + competition_status_label(c.competition_status) + "」状态，仅「未开赛」的比赛可以编辑。",
            "/main/competition/detail?guid=" + guid, "返回比赛详情");
    }

    int teamCount = 0;
    for (const auto& param : ctx.params)
        if (param.first.substr(0, 8) == "teamName")
            teamCount++;

    const std::string name = ctx.get_param("name");
    int choice_count = 0, completion_count = 0, info_count = 0;
    if (name.empty() || teamCount < 2 || teamCount > 4
        || !parse_int_in_range(ctx, "choiceCount", 0, 100000, choice_count)
        || !parse_int_in_range(ctx, "completionCount", 0, 100000, completion_count)
        || !parse_int_in_range(ctx, "infoCount", 0, 100000, info_count))
    {
        std::cout << "[WARN] POST /main/competition/edit invalid params: guid=" << guid << std::endl;
        return render_error_page_html("保存修改失败", "比赛名称、参赛队伍数量（2–4 队）或题目数量参数无效，请返回重试。",
            "/main/competition/edit?guid=" + guid, "返回编辑比赛");
    }

    std::vector<std::pair<std::string, char>> next_teams;
    for (int i = 1; i <= teamCount; i++)
    {
        std::string teamName = ctx.get_param("teamName" + std::to_string(i));
        if (teamName.empty())
        {
            std::cout << "[WARN] POST /main/competition/edit empty teamName" << i << ": guid=" << guid << std::endl;
            return render_error_page_html("保存修改失败", "参赛队伍名称不能为空。",
                "/main/competition/edit?guid=" + guid, "返回编辑比赛");
        }
        char key = 64 + i; // 从 A 开始绑定按键
        next_teams.push_back(std::make_pair(teamName, key));
    }

    c.name = name;
    c.description = ctx.get_param("description");
    c.choice_count = choice_count;
    c.completion_count = completion_count;
    c.info_count = info_count;
    c.teams = std::move(next_teams);
    c.save();

    return R"(
<script> window.location.href = "/main/competition/detail?guid=)" + c.guid + R"("; </script>
)";
}

void competition_delete_handler::init()
{
    address = "/main/competition/delete";

    is_request_login = true;
    is_json_api = true;
}
http_response_data competition_delete_handler::generate_http_response(const request_context& ctx)
{
    ApiCompetitionContext api;
    http_response_data err_resp;
    if (!acquire_competition_for_api(ctx, "/main/competition/delete", true, api, err_resp))
        return err_resp;

    competition& c = api.comp;
    if (c.competition_status == competition::status::ONGOING)
    {
        std::cout << "[WARN] POST /main/competition/delete rejected for ongoing competition: guid=" << api.guid << std::endl;
        return make_json_error("competition is ongoing", 409);
    }

    bool return_problems = true;
    if (ctx.has_param("return_problems"))
    {
        const std::string rp = ctx.get_param("return_problems");
        if (rp == "0" || rp == "false" || rp == "False")
            return_problems = false;
    }

    size_t restored_count = 0;
    if (return_problems)
    {
        try
        {
            restored_count = g_bank_service.return_problems_unlocked(c.problems, pl, pl_unused);
        }
        catch (const std::exception& e)
        {
            std::cout << "[ERROR] Failed to return problems to bank while deleting competition guid="
                << api.guid << ": " << e.what() << std::endl;
            return make_json_error("failed to return problems", 500);
        }
    }

    competition_session::clear(c.guid);
    RemoveDir(("data/competitions/" + c.guid).c_str());

	auto comlist = load_competition_list("data/competitions/list.json");
    for (auto it = comlist.begin(); it != comlist.end(); it++)
    {
        if (*it == c.guid)
        {
            comlist.erase(it);
            break;
        }
	}
	save_competition_list("data/competitions/list.json", comlist);

    std::cout << "Deleted competition: guid=" << c.guid << " (" << c.name << "), return_problems="
        << (return_problems ? "true" : "false") << ", restored_count=" << restored_count << std::endl;

    return make_json_ok({ { "restored_count", restored_count } });
}

void competition_detail_page::init()
{
    address = "/main/competition/detail";

    is_request_login = true;
}
void competition_detail_page::generate_page(const request_context& ctx, page_context& page)
{
	std::lock_guard bank_lock(problem_bank_mutex);
    if (!ctx.has_param("guid"))
    {
        std::cout << "[WARN] GET /main/competition/detail missing guid" << std::endl;
        render_error(page, "缺少比赛 ID", "请求缺少 guid 参数，无法查看比赛详情。", 400);
        return;
    }
    const std::string guid = ctx.get_param("guid");
    if (!is_valid_competition_guid(guid))
    {
        std::cout << "[WARN] GET /main/competition/detail invalid guid: " << guid << std::endl;
        render_error(page, "无效的比赛 ID", "比赛 ID 格式不合法。", 400);
        return;
    }

    competition c;
    c.load(guid);

    if (c.teams.size() == 0)
    {
        std::cout << "[WARN] GET /main/competition/detail competition not found: guid=" << guid << std::endl;
        render_error(page, "比赛不存在", "找不到对应的比赛记录（guid=" + guid + "）。", 404);
        return;
    }

    page.browser_title = html_escape(c.name) + " - 比赛详情 - Responder";
    page.breadcrumb = R"(<li><a href="/main">主页</a></li><li>比赛详情</li>)";
    page.page_title = "<b>" + html_escape(c.name) + "</b> - 比赛详情";

    std::string status, result, problems;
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

    if (c.competition_status == competition::status::FINISHED)
    {
		competition_result_info::teamlist ranking;
		competition_result_info::get_ranking(c, ranking);

        result = R"(
              <table class="table table-hover">
          		<thead><tr>
            	  <th>名次</th>
            	  <th>参赛队伍</th>
            	  <th>分数</th>
          		</tr></thead><tbody>)";

        for (auto team : ranking)
            result += R"(
          		<tr>
            	  <td class="tabular-nums"><b>)" + ((team.score == -1) ? "--" : "#" + std::to_string(team.ranking)) + R"(</b></td>
            	  <td class="fw-semibold">)" + html_escape(team.team_name) + R"(</td>
            	  <td class="tabular-nums"><b style="color:var(--r-danger);">)" + ((team.score == -1) ? "淘汰" : std::to_string(team.score)) + R"(</b></td>
          		</tr>)";

        result += R"(
        	  </tbody></table>
)";
    }
    else
    {
        result = R"(
			  <p class="text-secondary mb-0" style="font-size:14px;">比赛还未结束，暂无最终排名结果。</p>
)";
    }

    const size_t drawn_choice = c.problems.choice_problems.size();
    const size_t drawn_completion = c.problems.completion_problems.size();
    const size_t drawn_info = c.problems.info_problems.size();
    const size_t drawn_total = drawn_choice + drawn_completion + drawn_info;

    problems = R"(
				<table class="table table-hover">
          		<thead><tr>
            	  <th>题型</th>
            	  <th>预计使用数量</th>
            	  <th>实际使用数量</th>
            	  <th>题库剩余数量</th>
          		</tr></thead><tbody>
          		<tr>
            	  <td>选择题</td>
            	  <td class="tabular-nums">)" + std::to_string(c.choice_count) + R"(</td>
            	  <td class="tabular-nums">)" + std::to_string(drawn_choice) + R"(</td>
            	  <td class="tabular-nums">)" + std::to_string(problem_list::count_unused(pl.choice_problems)) + R"(</td>
          		</tr>
				<tr>
            	  <td>填空题</td>
            	  <td class="tabular-nums">)" + std::to_string(c.completion_count) + R"(</td>
            	  <td class="tabular-nums">)" + std::to_string(drawn_completion) + R"(</td>
            	  <td class="tabular-nums">)" + std::to_string(problem_list::count_unused(pl.completion_problems)) + R"(</td>
          		</tr>
				<tr>
            	  <td>信息题</td>
            	  <td class="tabular-nums">)" + std::to_string(c.info_count) + R"(</td>
            	  <td class="tabular-nums">)" + std::to_string(drawn_info) + R"(</td>
            	  <td class="tabular-nums">)" + std::to_string(problem_list::count_unused(pl.info_problems)) + R"(</td>
          		</tr>
        		</tbody></table>
)";

    std::string primary_actions;
    if (c.competition_status == competition::status::NOT_STARTED)
    {
        primary_actions = R"(
				<button class="btn btn-success" type="button" onclick="StartCompetition();"><i class="bi bi-play-fill"></i> 开始比赛</button>
				<button class="btn btn-outline-primary" type="button" onclick="window.location.href='/main/competition/edit?guid=)" + html_escape(guid) + R"('"><i class="bi bi-pencil"></i> 编辑</button>
				<button class="btn btn-outline-danger" type="button" data-bs-toggle="modal" data-bs-target="#deleteCompetitionModal"><i class="bi bi-trash"></i> 删除</button>)";
    }
    else if (c.competition_status == competition::status::ONGOING)
    {
        primary_actions = R"(
				<button class="btn btn-success" type="button" onclick="window.location.href='/main/competition/display?guid=)" + html_escape(guid) + R"('"><i class="bi bi-display"></i> 进入比赛大屏</button>
				<button class="btn btn-outline-warning" type="button" onclick="PauseCompetition();"><i class="bi bi-pause-fill"></i> 暂停比赛</button>
				<button class="btn btn-outline-primary" type="button" disabled="disabled"><i class="bi bi-pencil"></i> 编辑</button>
				<button class="btn btn-outline-danger" type="button" disabled="disabled"><i class="bi bi-trash"></i> 删除</button>)";
    }
    else if (c.competition_status == competition::status::PAUSED)
    {
        primary_actions = R"(
				<button class="btn btn-success" type="button" onclick="ResumeCompetition('ongoing', true);"><i class="bi bi-play-fill"></i> 继续比赛</button>
				<button class="btn btn-outline-danger" type="button" onclick="FinishCompetition();"><i class="bi bi-stop-fill"></i> 结束比赛</button>
				<button class="btn btn-outline-primary" type="button" disabled="disabled"><i class="bi bi-pencil"></i> 编辑</button>
				<button class="btn btn-outline-danger" type="button" data-bs-toggle="modal" data-bs-target="#deleteCompetitionModal"><i class="bi bi-trash"></i> 删除</button>)";
    }
    else
    {
        primary_actions = R"(
				<button class="btn btn-warning" type="button" data-bs-toggle="modal" data-bs-target="#restoreCompetitionModal"><i class="bi bi-arrow-counterclockwise"></i> 恢复比赛</button>
				<button class="btn btn-outline-primary" type="button" onclick="CopyCompetition();"><i class="bi bi-copy"></i> 复制为新比赛</button>
				<button class="btn btn-outline-primary" type="button" disabled="disabled"><i class="bi bi-pencil"></i> 编辑</button>
				<button class="btn btn-outline-danger" type="button" data-bs-toggle="modal" data-bs-target="#deleteCompetitionModal"><i class="bi bi-trash"></i> 删除</button>)";
    }

    std::string team_rows;
    for (size_t i = 1; i <= c.teams.size(); ++i)
    {
        team_rows += "\n<tr>\n<td><b>" + std::to_string(i) + "</b></td>\n"
            "<td class=\"fw-semibold\">" + html_escape(c.teams[i - 1].first) + "</td>\n"
            "<td><kbd class=\"r-kbd\">" + std::string(1, c.teams[i - 1].second) + "</kbd></td>\n</tr>";
    }

    page.content = render_template("competition_detail.html", {
        { "COMP_NAME", html_escape(c.name) },
        { "COMP_DESC", html_escape(c.description) },
        { "STATUS_BADGE", status },
        { "TEAM_ROWS", team_rows },
        { "PROBLEMS_TABLE", problems },
        { "PRIMARY_ACTIONS", primary_actions },
        { "RESULT_SECTION", result },
        { "DRAWN_TOTAL", std::to_string(drawn_total) },
        { "DRAWN_CHOICE", std::to_string(drawn_choice) },
        { "DRAWN_COMPLETION", std::to_string(drawn_completion) },
        { "DRAWN_INFO", std::to_string(drawn_info) },
        { "DETAIL_GUID_JSON", safe_json_for_script(json(c.guid)) },
        { "DETAIL_NAME_JSON", safe_json_for_script(json(c.name)) },
        { "BUILD_VERSION", PROGRAM_BUILD_S }
    });
}

void competition_display_page::init()
{
    address = "/main/competition/display"; // ?ID={GUID}
	is_full_custom = true;

    is_request_login = true;
}
void competition_display_page::generate_page(const request_context& ctx, page_context& page)
{
    if (!ctx.has_param("guid"))
    {
        std::cout << "[WARN] GET /main/competition/display missing guid" << std::endl;
        render_error(page, "缺少比赛 ID", "请求缺少 guid 参数，无法打开比赛大屏。", 400);
        return;
    }
    const std::string guid = ctx.get_param("guid");
    if (!is_valid_competition_guid(guid))
    {
        std::cout << "[WARN] GET /main/competition/display invalid guid: " << guid << std::endl;
        render_error(page, "无效的比赛 ID", "比赛 ID 格式不合法。", 400);
        return;
    }

    competition c;
    competition_session session;
    bool has_session = false;
    std::string initial_problem_html;
    {
        std::lock_guard<std::mutex> bank_lock(problem_bank_mutex);
        auto comp_mutex = get_competition_mutex(guid);
        std::lock_guard<std::mutex> comp_lock(*comp_mutex);

        c.load(guid);

        if (c.teams.size() == 0)
        {
            std::cout << "[WARN] GET /main/competition/display competition not found: guid=" << guid << std::endl;
            render_error(page, "比赛不存在", "找不到对应的比赛记录（guid=" + guid + "）。", 404);
            return;
        }

        if (c.competition_status != competition::ONGOING)
        {
            std::cout << "[WARN] GET /main/competition/display blocked for non-ongoing status="
                << competition_status_name(c.competition_status) << ", guid=" << guid << std::endl;
            render_error(page, "当前状态无法直接进入大屏",
                std::string("比赛处于「") + competition_status_label(c.competition_status) + "」状态。为防止误改状态，大屏页面不会自动开始或恢复比赛，请返回比赛详情页操作。",
                409, "/main/competition/detail?guid=" + guid, "返回比赛详情");
            return;
        }

        has_session = session.load(c.guid, c.teams.size());
        if (has_session && session.current_id > 0 && session.current_type >= 0 && session.current_type <= 2)
        {
            lookup_and_render_problem(session.current_type, session.current_id, initial_problem_html);
        }
    }
	std::int64_t server_now = static_cast<std::int64_t>(std::time(nullptr));

    std::string team_score_rows;
    for (size_t i = 0; i < c.teams.size(); ++i)
    {
        const std::string id_str = std::to_string(i);
        const int score_val = (i < c.team_scores.size()) ? c.team_scores[i] : 0;
        team_score_rows +=
            "                <tr class=\"quiz-team-row\" data-team-row=\"" + id_str + "\">\n"
            "                  <td class=\"quiz-team-name text-start\">" + html_escape(c.teams[i].first) + "</td>\n"
            "                  <td class=\"quiz-team-score text-center tabular-nums\" id=\"teamscore" + id_str + "\">" + std::to_string(score_val) + "</td>\n"
            "                  <td class=\"quiz-team-actions\">\n"
            "                    <div class=\"btn-group\">\n"
            "                      <button class=\"btn btn-success btn-sm\" id=\"btn1" + id_str + "\" onclick=\"score_add(" + id_str + ") \"><i class=\"bi bi-plus-lg\"></i></button>\n"
            "                      <button class=\"btn btn-danger btn-sm\" id=\"btn2" + id_str + "\" onclick=\"score_sub(" + id_str + ") \"><i class=\"bi bi-dash-lg\"></i></button>\n"
            "                      <button class=\"btn btn-secondary btn-sm\" onclick=\"score_edit(" + id_str + ") \"><i class=\"bi bi-three-dots\"></i></button>\n"
            "                    </div>\n"
            "                  </td>\n"
            "                </tr>\n";
    }

    json teams_json = json::array();
    for (const auto& team : c.teams)
        teams_json.push_back(team.first);
    json keys_json = json::array();
    for (size_t i = 0; i < c.teams.size(); ++i)
        keys_json.push_back(static_cast<int>(i));

    page.content = render_template("competition_display.html", {
        { "COMP_NAME", html_escape(c.name) },
        { "BUILD_VERSION", PROGRAM_BUILD_S },
        { "TEAM_SCORE_ROWS", team_score_rows },
        { "COMP_GUID_JSON", safe_json_for_script(json(c.guid)) },
        { "TEAMS_JSON", safe_json_for_script(teams_json) },
        { "SCORES_JSON", safe_json_for_script(json(c.team_scores)) },
        { "TEAM_KEYS_JSON", safe_json_for_script(keys_json) },
        { "HAS_INITIAL_SESSION", has_session ? "true" : "false" },
        { "INITIAL_SESSION_JSON", safe_json_for_script(session.to_json()) },
        { "SERVER_NOW", std::to_string(server_now) },
        { "INITIAL_PROBLEM_HTML_JSON", safe_json_for_script(json(initial_problem_html)) },
        { "LAST_PROBLEM_TYPE", std::to_string(c.last_problem_type) },
        { "LAST_PROBLEM_ID", std::to_string(c.last_problem_id) }
    });
}

void competition_display_scores_handler::init()
{
    address = "/main/competition/display/scores";

    is_request_login = true;
    is_json_api = true;
}
http_response_data competition_display_scores_handler::generate_http_response(const request_context& ctx)
{
    ApiCompetitionContext api;
    http_response_data err_resp;
    if (!acquire_competition_for_api(ctx, "/main/competition/display/scores", false, api, err_resp))
        return err_resp;

    competition& c = api.comp;
    if (c.competition_status != competition::status::ONGOING)
    {
        std::cout << "[WARN] POST /main/competition/display/scores rejected for status="
            << competition_status_name(c.competition_status) << ", guid=" << api.guid << std::endl;
        return make_json_error("competition isn't ongoing", 409);
    }

    if (!ctx.has_param("team") || !ctx.has_param("score"))
    {
        std::cout << "[WARN] POST /main/competition/display/scores missing team or score: guid=" << api.guid << std::endl;
        return make_json_error("team or score not found", 400);
    }

    int team_idx = -1;
    int new_score = 0;
    if (!parse_int_in_range(ctx, "team", 0, static_cast<int>(c.team_scores.size()) - 1, team_idx)
        || !parse_int_in_range(ctx, "score", -10000, 10000, new_score))
    {
        std::cout << "[WARN] POST /main/competition/display/scores out-of-range or invalid params: guid="
            << api.guid << ", team=" << ctx.get_param("team") << ", score=" << ctx.get_param("score") << std::endl;
        return make_json_error("invalid team or score", 400);
    }

	c.team_scores[team_idx] = new_score;

	if (!c.save_scores())
    {
        std::cout << "[ERROR] POST /main/competition/display/scores failed to write scores.json: guid=" << api.guid << std::endl;
        return make_json_error("can't write scores.json", 500);
    }

    return make_json_ok({ { "team", team_idx }, { "score", new_score } });
}

void competition_display_problem_handler::init()
{
    address = "/main/competition/display/problem";

    is_request_login = true;
    is_json_api = true;
}
http_response_data competition_display_problem_handler::generate_http_response(const request_context& ctx)
{
    ApiCompetitionContext api;
    http_response_data err_resp;
    if (!acquire_competition_for_api(ctx, "/main/competition/display/problem", true, api, err_resp))
        return err_resp;

    competition& c = api.comp;
    if (c.competition_status != competition::status::ONGOING)
    {
        std::cout << "[WARN] POST /main/competition/display/problem rejected for status="
            << competition_status_name(c.competition_status) << ", guid=" << api.guid << std::endl;
        return make_json_error("competition isn't ongoing", 409);
    }

    if (ctx.get_param("reshow") == "1")
    {
        competition_session session;
        bool has_session = session.load(c.guid, c.teams.size());

        int target_type = -1;
        int target_id = 0;
        if (ctx.has_param("type") && ctx.has_param("id"))
        {
            int parsed_type = -1, parsed_id = 0;
            if (try_parse_int(ctx.get_param("type"), parsed_type) && try_parse_int(ctx.get_param("id"), parsed_id))
            {
                target_type = parsed_type;
                target_id = parsed_id;
            }
        }
        if (target_id <= 0 && has_session && session.current_id > 0)
        {
            target_type = session.current_type;
            target_id = session.current_id;
        }
        if (target_id <= 0 && c.last_problem_id > 0)
        {
            target_type = c.last_problem_type;
            target_id = c.last_problem_id;
        }

        std::string reshow_html;
        if (!lookup_and_render_problem(target_type, target_id, reshow_html))
        {
            std::cout << "[WARN] POST /main/competition/display/problem reshow failed (no previous problem): guid=" << api.guid << std::endl;
            return make_json_error("no previous problem", 404);
        }

        bool saved = competition_session::update(c.guid, c.teams.size(), [&](competition_session& s, bool) {
            bool switching_problem = (s.current_type != target_type || s.current_id != target_id);
            if (ctx.has_param("state"))
            {
                json client_state = json::parse(ctx.get_param("state"), nullptr, false);
                if (client_state.is_object())
                    s.apply_client_state(client_state, c.teams.size());
            }
            if (switching_problem)
            {
                s.current_type = target_type;
                s.current_id = target_id;
                s.shown_at = static_cast<std::int64_t>(std::time(nullptr));
                s.info_id = 0;
                s.show_answer = false;
                s.discarded = false;
                s.confirm_pending = false;
            }
            if (s.shown_at <= 0)
                s.shown_at = static_cast<std::int64_t>(std::time(nullptr));
            if (s.problem_number <= 0)
                s.problem_number = 1;
        });

        if (!saved)
        {
            std::cout << "[ERROR] POST /main/competition/display/problem session save failed on reshow: guid=" << api.guid << std::endl;
            return make_json_error("session_save_failed", 500, {
                { "type", target_type },
                { "id", target_id }
            });
        }

        return make_json_ok({
            { "type", target_type },
            { "id", target_id },
            { "html", reshow_html }
        });
    }

    if (!ctx.has_param("type"))
    {
        std::cout << "[WARN] POST /main/competition/display/problem missing type: guid=" << api.guid << std::endl;
        return make_json_error("type not found", 400);
    }

    int req_type = -1;
    if (!parse_int_in_range(ctx, "type", 0, 2, req_type))
    {
        std::cout << "[WARN] POST /main/competition/display/problem invalid type=" << ctx.get_param("type")
            << ", guid=" << api.guid << std::endl;
        return make_json_error("invalid type", 400);
    }

    if (ctx.has_param("requestcomplexity")) // 用于轮答，请求一种数量足够的难度，失败则返回0; 参数只用于标记，忽略其值
    {
        return make_json_ok({
            { "complexity", bank_ops::choose_round_complexity(pl, req_type, c.teams.size()) }
        });
    }

    int requested_complexity = 0; // 默认为0：不限
    if (ctx.has_param("complexity")) // 用于轮答，以前请求了固定的难度
    {
		if (!parse_int_in_range(ctx, "complexity", 0, 3, requested_complexity))
		{
			std::cout << "[WARN] POST /main/competition/display/problem invalid complexity="
				<< ctx.get_param("complexity") << ", guid=" << api.guid << std::endl;
			return make_json_error("invalid complexity", 400);
		}
    }

    DrawnProblem drawn;
    std::ostringstream draw_log;
    DrawStatus status = DrawStatus::InvalidType;
    try
    {
        status = g_bank_service.draw_for_competition_unlocked(
            pl, pl_unused, c.problems, "data/competitions/" + c.guid + "/problems.json",
            req_type, requested_complexity, drawn, draw_log);
    }
    catch (const std::exception& e)
    {
        std::cout << "[ERROR] POST /main/competition/display/problem persist failed: guid="
            << api.guid << ", error=" << e.what() << std::endl;
        return make_json_error("problem_save_failed", 500);
    }
    if (status == DrawStatus::NoUnused)
    {
        static const char* const type_keys[] = { "choice", "completion", "info" };
        const char* type_key = (req_type >= 0 && req_type <= 2) ? type_keys[req_type] : "unknown";
        std::cout << "[WARN] No unused " << type_key << " problems left: guid=" << api.guid << std::endl;
        return make_json_error(std::string("no unused ") + type_key + " problems", 409);
    }
    if (status != DrawStatus::Ok)
        return make_json_error("invalid type", 400);

    const int total_id = drawn.id;
    c.last_problem_type = req_type;
    c.last_problem_id = total_id;
    c.save();

    bool saved = competition_session::update(c.guid, c.teams.size(), [&](competition_session& s, bool) {
        bool has_client_state = false;
        if (ctx.has_param("state"))
        {
            json client_state = json::parse(ctx.get_param("state"), nullptr, false);
            if (client_state.is_object())
            {
                s.apply_client_state(client_state, c.teams.size());
                has_client_state = true;
            }
        }
        if (!has_client_state)
        {
            s.problem_number += 1;
            s.default_type = req_type;
        }
        s.current_type = req_type;
        s.current_id = total_id;
        s.shown_at = static_cast<std::int64_t>(std::time(nullptr));
        s.info_id = 0;
        s.show_answer = false;
        s.discarded = false;
        s.confirm_pending = false;
    });

    if (!saved)
    {
        std::cout << "[ERROR] POST /main/competition/display/problem session save failed: guid=" << api.guid << std::endl;
        return make_json_error("session_save_failed", 500, {
            { "type", req_type },
            { "id", total_id }
        });
    }

    return make_json_ok({
        { "type", req_type },
        { "id", total_id },
        { "html", render_drawn_problem_html(drawn) }
    });
}

void competition_display_session_handler::init()
{
    address = "/main/competition/display/session";

    is_request_login = true;
    is_json_api = true;
}
http_response_data competition_display_session_handler::generate_http_response(const request_context& ctx)
{
    ApiCompetitionContext api;
    http_response_data err_resp;
    if (!acquire_competition_for_api(ctx, "/main/competition/display/session", false, api, err_resp))
        return err_resp;

    competition& c = api.comp;
    if (c.competition_status != competition::status::ONGOING)
        return make_json_error("competition isn't ongoing", 409);

    bool saved = competition_session::update(c.guid, c.teams.size(), [&](competition_session& s, bool) {
        if (ctx.has_param("state"))
        {
            json client_state = json::parse(ctx.get_param("state"), nullptr, false);
            if (client_state.is_object())
                s.apply_client_state(client_state, c.teams.size());
        }

        if (ctx.has_param("timer_action"))
        {
            const std::string action = ctx.get_param("timer_action");
            int parsed = 0;
            if (ctx.has_param("timer_mode") && try_parse_int(ctx.get_param("timer_mode"), parsed))
                s.timer_mode = std::clamp(parsed, 0, 3);

            if (action == "start")
            {
                if (ctx.has_param("timer_duration") && try_parse_int(ctx.get_param("timer_duration"), parsed))
                    s.timer_duration = std::max(0, parsed);
                s.timer_started_at = static_cast<std::int64_t>(std::time(nullptr));
                s.timer_paused = false;
                s.timer_remaining = 0;
            }
            else if (action == "pause")
            {
                if (ctx.has_param("timer_remaining") && try_parse_int(ctx.get_param("timer_remaining"), parsed))
                    s.timer_remaining = std::max(0, parsed);
                s.timer_started_at = 0;
                s.timer_paused = true;
            }
            else if (action == "stop")
            {
                s.timer_started_at = 0;
                s.timer_paused = false;
                s.timer_remaining = 0;
                s.timer_duration = 0;
                s.timer_mode = 0;
            }
        }
    });

    if (!saved)
        return make_json_error("can't write session.json", 500);
    return make_json_ok();
}

void competition_enddisplay_handler::init()
{
    address = "/main/competition/display/enddisplay";

    is_request_login = true;
    is_json_api = true;
}
http_response_data competition_enddisplay_handler::generate_http_response(const request_context& ctx)
{
    ApiCompetitionContext api;
    http_response_data err_resp;
    if (!acquire_competition_for_api(ctx, "/main/competition/display/enddisplay", false, api, err_resp))
        return err_resp;

    competition& c = api.comp;
    if (c.competition_status != competition::status::ONGOING)
    {
        std::cout << "[WARN] POST /main/competition/display/enddisplay rejected for status="
            << competition_status_name(c.competition_status) << ", guid=" << api.guid << std::endl;
        return make_json_error("competition isn't ongoing", 409);
    }

    if (!ctx.has_param("action"))
    {
        std::cout << "[WARN] POST /main/competition/display/enddisplay missing action: guid=" << api.guid << std::endl;
        return make_json_error("action not found", 400);
    }

    int action_val = -1;
    if (!parse_int_in_range(ctx, "action", 0, 1, action_val))
    {
        std::cout << "[WARN] POST /main/competition/display/enddisplay invalid action=" << ctx.get_param("action")
            << ", guid=" << api.guid << std::endl;
        return make_json_error("invalid action", 400);
    }

    const competition::status old_status = c.competition_status;
    switch (action_val)
    {
    case 0:
        c.competition_status = competition::status::PAUSED;
        competition_session::clear(c.guid);
        break;

    case 1:
        c.competition_status = competition::status::FINISHED;
        competition_session::clear(c.guid);
        break;
    }
    c.save();

    std::cout << "Competition status changed: guid=" << c.guid << " (" << c.name << "), "
        << competition_status_name(old_status) << " -> " << competition_status_name(c.competition_status) << std::endl;

    return make_json_ok({ { "status", competition_status_name(c.competition_status) } });
}

void competition_start_handler::init()
{
    address = "/main/competition/display/start";
    is_request_login = true;
    is_json_api = true;
}
http_response_data competition_start_handler::generate_http_response(const request_context& ctx)
{
    ApiCompetitionContext api;
    http_response_data err_resp;
    if (!acquire_competition_for_api(ctx, "/main/competition/display/start", false, api, err_resp))
        return err_resp;

    competition& c = api.comp;
    if (c.competition_status != competition::status::NOT_STARTED)
    {
        std::cout << "[WARN] POST /main/competition/display/start rejected for status="
            << competition_status_name(c.competition_status) << ", guid=" << api.guid << std::endl;
        return make_json_error("competition already started", 409);
    }

    const competition::status old_status = c.competition_status;
    c.competition_status = competition::status::ONGOING;
    c.save();

    std::cout << "Competition status changed: guid=" << c.guid << " (" << c.name << "), "
        << competition_status_name(old_status) << " -> " << competition_status_name(c.competition_status) << std::endl;

    return make_json_ok({ { "status", "ONGOING" } });
}

void competition_pause_handler::init()
{
    address = "/main/competition/display/pause";
    is_request_login = true;
    is_json_api = true;
}
http_response_data competition_pause_handler::generate_http_response(const request_context& ctx)
{
    ApiCompetitionContext api;
    http_response_data err_resp;
    if (!acquire_competition_for_api(ctx, "/main/competition/display/pause", false, api, err_resp))
        return err_resp;

    competition& c = api.comp;
    if (c.competition_status != competition::status::ONGOING)
    {
        std::cout << "[WARN] POST /main/competition/display/pause rejected for status="
            << competition_status_name(c.competition_status) << ", guid=" << api.guid << std::endl;
        return make_json_error("competition isn't ongoing", 409);
    }

    const competition::status old_status = c.competition_status;
    c.competition_status = competition::status::PAUSED;
    competition_session::clear(c.guid);
    c.save();

    std::cout << "Competition status changed: guid=" << c.guid << " (" << c.name << "), "
        << competition_status_name(old_status) << " -> " << competition_status_name(c.competition_status) << std::endl;

    return make_json_ok({ { "status", "PAUSED" } });
}

void competition_resume_handler::init()
{
    address = "/main/competition/display/resume";
    is_request_login = true;
    is_json_api = true;
}
http_response_data competition_resume_handler::generate_http_response(const request_context& ctx)
{
    ApiCompetitionContext api;
    http_response_data err_resp;
    if (!acquire_competition_for_api(ctx, "/main/competition/display/resume", false, api, err_resp))
        return err_resp;

    const std::string target = ctx.get_param("target", "ongoing");
    if (target != "ongoing" && target != "paused")
    {
        std::cout << "[WARN] POST /main/competition/display/resume invalid target=" << target
            << ", guid=" << api.guid << std::endl;
        return make_json_error("invalid target", 400);
    }

    competition& c = api.comp;
    if (c.competition_status != competition::status::PAUSED && c.competition_status != competition::status::FINISHED)
    {
        std::cout << "[WARN] POST /main/competition/display/resume rejected for status="
            << competition_status_name(c.competition_status) << ", guid=" << api.guid << std::endl;
        return make_json_error("competition cannot be resumed from current status", 409);
    }

    if (c.competition_status == competition::status::PAUSED && target == "paused")
    {
        return make_json_ok({ { "status", "PAUSED" } });
    }

    const competition::status old_status = c.competition_status;
    c.competition_status = (target == "paused") ? competition::status::PAUSED : competition::status::ONGOING;
    if (old_status == competition::status::FINISHED)
        competition_session::clear(c.guid);
    c.save();

    std::cout << "Competition status changed: guid=" << c.guid << " (" << c.name << "), "
        << competition_status_name(old_status) << " -> " << competition_status_name(c.competition_status) << std::endl;

    return make_json_ok({ { "status", competition_status_name(c.competition_status) } });
}

void competition_finish_handler::init()
{
    address = "/main/competition/display/finish";
    is_request_login = true;
    is_json_api = true;
}
http_response_data competition_finish_handler::generate_http_response(const request_context& ctx)
{
    ApiCompetitionContext api;
    http_response_data err_resp;
    if (!acquire_competition_for_api(ctx, "/main/competition/display/finish", false, api, err_resp))
        return err_resp;

    competition& c = api.comp;
    if (c.competition_status != competition::status::ONGOING && c.competition_status != competition::status::PAUSED)
    {
        std::cout << "[WARN] POST /main/competition/display/finish rejected for status="
            << competition_status_name(c.competition_status) << ", guid=" << api.guid << std::endl;
        return make_json_error("competition cannot be finished from current status", 409);
    }

    const competition::status old_status = c.competition_status;
    c.competition_status = competition::status::FINISHED;
    competition_session::clear(c.guid);
    c.save();

    std::cout << "Competition status changed: guid=" << c.guid << " (" << c.name << "), "
        << competition_status_name(old_status) << " -> " << competition_status_name(c.competition_status) << std::endl;

    return make_json_ok({ { "status", "FINISHED" } });
}

void competition_copy_handler::init()
{
    address = "/main/competition/copy";
    is_request_login = true;
    is_json_api = true;
}
http_response_data competition_copy_handler::generate_http_response(const request_context& ctx)
{
    ApiCompetitionContext api;
    http_response_data err_resp;
    if (!acquire_competition_for_api(ctx, "/main/competition/copy", false, api, err_resp))
        return err_resp;

    const competition& src = api.comp;
    competition copy_c;
    copy_c.guid = competition::generate_guid();
    copy_c.name = src.name + " (副本)";
    copy_c.description = src.description;
    copy_c.teams = src.teams;
    copy_c.team_scores.assign(src.teams.size(), 0);
    copy_c.competition_status = competition::status::NOT_STARTED;
    copy_c.choice_count = src.choice_count;
    copy_c.completion_count = src.completion_count;
    copy_c.info_count = src.info_count;
    copy_c.save();

    auto comlist = load_competition_list("data/competitions/list.json");
    comlist.push_back(copy_c.guid);
    save_competition_list("data/competitions/list.json", comlist);

    std::cout << "Copied competition: src_guid=" << src.guid << " -> new_guid=" << copy_c.guid
        << " (" << copy_c.name << "), status=" << competition_status_name(copy_c.competition_status) << std::endl;

    return make_json_ok({ { "guid", copy_c.guid } });
}
