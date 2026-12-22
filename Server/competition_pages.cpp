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

	std::string format_audio_time_attr(double v)
	{
		if (v <= 0.0)
			return "0";
		std::ostringstream ss;
		ss << std::setprecision(6) << v;
		return ss.str();
	}

	std::string build_stem_media_html(const DrawnProblem& p)
	{
		if (p.image.empty() && p.audio.empty())
			return "";
		std::string html = "<div id=\"stemMedia\" class=\"quiz-stem-media\">";
		if (!p.image.empty())
		{
			const std::string img_url = html_escape("/main/problems/media/" + p.image);
			html += "<img id=\"stemImage\" class=\"quiz-stem-img js-media-zoom\" src=\"" + img_url + "\" alt=\"题干图片\" loading=\"eager\">";
		}
		if (!p.audio.empty())
		{
			const std::string aud_url = html_escape("/main/problems/media/" + p.audio);
			html += "<div id=\"stemAudioBar\" class=\"quiz-audio-bar\" role=\"group\" aria-label=\"题目音频控制\">";
			html += "<audio id=\"stemAudio\" preload=\"auto\" src=\"" + aud_url + "\"></audio>";
			html += "<button type=\"button\" class=\"btn btn-primary btn-sm\" id=\"stemAudioToggle\" aria-label=\"播放或暂停音频\"><i class=\"bi bi-play-fill\"></i><span>播放</span></button>";
			html += "<button type=\"button\" class=\"btn btn-outline-secondary btn-sm\" id=\"stemAudioReplay\" aria-label=\"重播音频\"><i class=\"bi bi-arrow-counterclockwise\"></i><span>重播</span></button>";
			html += "<input type=\"range\" class=\"form-range quiz-audio-seek\" id=\"stemAudioSeek\" min=\"0\" max=\"100\" step=\"0.1\" value=\"0\" aria-label=\"音频进度\">";
			html += "<span class=\"quiz-audio-time tabular-nums\" id=\"stemAudioTime\">00:00</span>";
			html += "<div class=\"quiz-audio-alert\" id=\"stemAudioAlert\" role=\"alert\" style=\"display:none\"></div>";
			html += "</div>";
		}
		html += "</div>";
		return html;
	}

	std::string build_option_slot_html(const std::string& text, const std::string& img_filename, int type, std::string& out_class)
	{
		out_class.clear();
		if (type != 0 || img_filename.empty())
			return html_escape(text);
		const std::string img_url = html_escape("/main/problems/media/" + img_filename);
		const bool has_text = (text.find_first_not_of(" \t\r\n") != std::string::npos);
		out_class = has_text ? " quiz-option-has-img" : " quiz-option-pure-img";
		std::string html;
		if (has_text)
			html += "<span class=\"quiz-option-caption\">" + html_escape(text) + "</span>";
		html += "<img class=\"quiz-option-img js-media-zoom\" src=\"" + img_url + "\" alt=\"选项图片\" loading=\"eager\">";
		return html;
	}

	std::string render_drawn_problem_html(const DrawnProblem& p)
	{
		bool has_opt_img = false;
		if (p.type == 0)
		{
			for (int i = 0; i < 4; ++i)
			{
				if (!p.option_images[i].empty())
				{
					has_opt_img = true;
					break;
				}
			}
		}

		std::string opt_cls[4];
		std::string opt_html[4];
		for (int i = 0; i < 4; ++i)
			opt_html[i] = build_option_slot_html(p.extras[i], p.option_images[i], p.type, opt_cls[i]);

		const std::string aud_url = p.audio.empty() ? "" : ("/main/problems/media/" + p.audio);
		return render_template("problem_card.html", {
			{ "TYPE", std::to_string(p.type) },
			{ "ID", std::to_string(p.id) },
			{ "AUDIO_URL", html_escape(aud_url) },
			{ "AUDIO_START", html_escape(format_audio_time_attr(p.audio_start)) },
			{ "AUDIO_END", html_escape(format_audio_time_attr(p.audio_end)) },
			{ "HAS_OPTION_IMAGES", has_opt_img ? "1" : "0" },
			{ "CONTENT", html_escape(p.content) },
			{ "STEM_MEDIA", build_stem_media_html(p) },
			{ "OPTIONS_GRID_CLASS", has_opt_img ? " quiz-options-grid-2x2" : "" },
			{ "OPT1_CLASS", opt_cls[0] },
			{ "OPT2_CLASS", opt_cls[1] },
			{ "OPT3_CLASS", opt_cls[2] },
			{ "OPT4_CLASS", opt_cls[3] },
			{ "OPT1", opt_html[0] },
			{ "OPT2", opt_html[1] },
			{ "OPT3", opt_html[2] },
			{ "OPT4", opt_html[3] },
			{ "ANSWER", html_escape(p.answer) }
		});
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
		size_t initial_team_count = 0;
		auto append_team_row = [&](size_t idx_num, const std::string& name_val, char key_char) {
			const std::string idx = std::to_string(idx_num);
			team_rows += "\n<tr><td><b>" + idx + "</b></td><td>\n"
				"<input type=\"text\" name=\"teamName" + idx + "\" class=\"form-control form-control-sm\" placeholder=\"请输入第 " + idx + " 个队伍名称\" value=\""
				+ html_escape(name_val) + "\" autocomplete=\"off\" required>\n"
				"</td><td><kbd class=\"r-kbd\">" + std::string(1, key_char) + "</kbd></td>"
				"<td class=\"text-end\"><button type=\"button\" class=\"btn btn-outline-danger btn-sm remove-team-btn\" aria-label=\"删除第 " + idx + " 队\"><i class=\"bi bi-trash\"></i></button></td></tr>";
		};
		if (existing != nullptr)
		{
			initial_team_count = existing->teams.size();
			for (size_t i = 1; i <= existing->teams.size(); ++i)
				append_team_row(i, existing->teams[i - 1].first, existing->teams[i - 1].second);
		}
		else
		{
			initial_team_count = 2;
			append_team_row(1, "", 'A');
			append_team_row(2, "", 'B');
		}

		int choice_avail = 0;
		int completion_avail = 0;
		int info_avail = 0;
		{
			std::lock_guard<std::mutex> bank_lock(problem_bank_mutex);
			choice_avail = problem_list::count_unused(pl.choice_problems, pl.problem_dir);
			completion_avail = problem_list::count_unused(pl.completion_problems, pl.problem_dir);
			info_avail = problem_list::count_unused(pl.info_problems, pl.problem_dir);
		}

		return render_template("competition_form.html", {
			{ "HEADING_HELP", html_escape(heading_help) },
			{ "NAME_VALUE", existing ? html_escape(existing->name) : "" },
			{ "DESC_VALUE", existing ? html_escape(existing->description) : "" },
			{ "TEAM_ROWS", team_rows },
			{ "INITIAL_TEAM_COUNT", std::to_string(initial_team_count) },
			{ "CHOICE_AVAILABLE", std::to_string(choice_avail) },
			{ "CHOICE_COUNT", std::to_string(existing ? existing->choice_count : 0) },
			{ "COMPLETION_AVAILABLE", std::to_string(completion_avail) },
			{ "COMPLETION_COUNT", std::to_string(existing ? existing->completion_count : 0) },
			{ "INFO_AVAILABLE", std::to_string(info_avail) },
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
		std::shared_ptr<std::mutex> comp_mutex;
		std::unique_lock<std::mutex> comp_lock;
	};

	bool competition_exists_on_disk(const std::string& guid)
	{
		return file_exists_utf8("data/competitions/" + guid + "/competition.json");
	}

	bool competition_is_known_or_on_disk(const std::string& guid)
	{
		if (competition_exists_on_disk(guid) || dir_exists_utf8("data/competitions/" + guid))
			return true;
		const std::string target_upper = normalize_competition_guid(guid);
		const auto comlist = load_competition_list("data/competitions/list.json");
		for (const auto& item : comlist)
		{
			if (normalize_competition_guid(item) == target_upper)
				return true;
		}
		return false;
	}

	bool validate_competition_text_fields(const std::string& name, const std::string& desc, std::string& err_msg)
	{
		if (name.empty() || name.size() > 512 || !is_valid_utf8(name))
		{
			err_msg = "比赛名称不能为空、不能超过 512 字节且必须为有效 UTF-8 文本。";
			return false;
		}
		if (desc.size() > 4096 || !is_valid_utf8(desc))
		{
			err_msg = "比赛简介长度不能超过 4096 字节且必须为有效 UTF-8 文本。";
			return false;
		}
		return true;
	}

	bool competition_owns_problem(const competition& c, int type, int id)
	{
		if (id <= 0)
			return false;
		auto contains_id = [id](const auto& vec) {
			for (const auto& entry : vec)
			{
				if (entry.first.id == id)
					return true;
			}
			return false;
		};
		switch (type)
		{
		case 0: return contains_id(c.problems.choice_problems);
		case 1: return contains_id(c.problems.completion_problems);
		case 2: return contains_id(c.problems.info_problems);
		default: return false;
		}
	}

	bool parse_team_names(const request_context& ctx, std::vector<std::pair<std::string, char>>& out_teams, std::string& err_msg)
	{
		out_teams.clear();
		int max_index = 0;
		int found_count = 0;
		for (const auto& param : ctx.params)
		{
			if (param.first.rfind("teamName", 0) == 0)
			{
				const std::string suffix = param.first.substr(8);
				int idx = 0;
				if (!try_parse_int(suffix, idx) || idx < 1 || idx > 4)
				{
					err_msg = "参赛队伍数量必须在 2–4 队之间且队伍字段名须合法。";
					return false;
				}
				if (idx > max_index)
					max_index = idx;
				++found_count;
			}
		}
		if (max_index < 2 || max_index > 4 || found_count != max_index)
		{
			err_msg = "参赛队伍数量必须在 2–4 队之间且队伍编号须从 1 起连续。";
			return false;
		}

		for (int i = 1; i <= max_index; ++i)
		{
			const std::string team_name = ctx.get_param("teamName" + std::to_string(i));
			if (team_name.empty() || team_name.size() > 256 || !is_valid_utf8(team_name))
			{
				err_msg = "参赛队伍名称不能为空、不能超过 256 字节且必须为有效 UTF-8 文本。";
				return false;
			}
			const char key = static_cast<char>('A' + (i - 1));
			out_teams.emplace_back(team_name, key);
		}
		return true;
	}

	bool acquire_competition_for_api(const request_context& ctx, const char* endpoint, bool lock_bank,
		ApiCompetitionContext& out, http_response_data& err_resp, bool allow_corrupt = false)
	{
		if (!ctx.has_param("guid"))
		{
			std::cout << "[WARN] POST " << endpoint << " missing guid" << std::endl;
			err_resp = make_json_error("guid not found", 400);
			return false;
		}
		const std::string raw_guid = ctx.get_param("guid");
		if (!is_valid_competition_guid(raw_guid))
		{
			std::cout << "[WARN] POST " << endpoint << " invalid guid: " << raw_guid << std::endl;
			err_resp = make_json_error("invalid guid", 400);
			return false;
		}
		out.guid = normalize_competition_guid(raw_guid);

		const bool found = allow_corrupt
			? competition_is_known_or_on_disk(out.guid)
			: competition_exists_on_disk(out.guid);
		if (!found)
		{
			std::cout << "[WARN] POST " << endpoint << " competition not found: guid=" << out.guid << std::endl;
			err_resp = make_json_error("guid not existed", 404);
			return false;
		}

		// Lock order must always acquire problem_bank_mutex before competition mutex.
		if (lock_bank)
			out.bank_lock = std::unique_lock<std::mutex>(problem_bank_mutex);
		out.comp_mutex = get_competition_mutex(out.guid);
		out.comp_lock = std::unique_lock<std::mutex>(*out.comp_mutex);

		out.comp.load(out.guid, lock_bank);
		if (!allow_corrupt && out.comp.teams.empty())
		{
			out.comp_lock.unlock();
			out.comp_mutex.reset();
			remove_competition_mutex(out.guid);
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
    const std::string name = ctx.get_param("name");
    const std::string description = ctx.get_param("description");
    int choice_count = 0, completion_count = 0, info_count = 0;
    std::string text_err;
    if (!validate_competition_text_fields(name, description, text_err)
        || !parse_int_in_range(ctx, "choiceCount", 0, 100000, choice_count)
        || !parse_int_in_range(ctx, "completionCount", 0, 100000, completion_count)
        || !parse_int_in_range(ctx, "infoCount", 0, 100000, info_count))
    {
        std::cout << "[WARN] Rejected new competition submission: invalid parameters" << std::endl;
        return render_error_page_html("创建比赛失败",
            text_err.empty() ? "比赛名称或题目数量参数无效，请返回重试。" : text_err,
            "/main/competition/new", "返回新建比赛");
    }

    std::vector<std::pair<std::string, char>> teams;
    std::string team_err;
    if (!parse_team_names(ctx, teams, team_err))
    {
        std::cout << "[WARN] Rejected new competition submission: invalid teams" << std::endl;
        return render_error_page_html("创建比赛失败", team_err, "/main/competition/new", "返回新建比赛");
    }

    competition c;
	c.guid = normalize_competition_guid(competition::generate_guid());
    c.name = name;
	c.description = description;
	c.choice_count = choice_count;
	c.completion_count = completion_count;
	c.info_count = info_count;
	c.competition_status = competition::NOT_STARTED;
	c.teams = std::move(teams);

    if (!c.save(true))
    {
        RemoveDir(("data/competitions/" + c.guid).c_str());
        std::cout << "[ERROR] Failed to persist new competition guid=" << c.guid << std::endl;
        return render_error_page_html("创建比赛失败", "保存比赛数据失败，请检查输入内容及磁盘权限后重试。", "/main/competition/new", "返回新建比赛");
    }

    if (!update_competition_list("data/competitions/list.json", [&](std::vector<std::string>& comlist) {
        comlist.push_back(c.guid);
    }))
    {
        RemoveDir(("data/competitions/" + c.guid).c_str());
        std::cout << "[ERROR] Failed to update competition list for guid=" << c.guid << std::endl;
        return render_error_page_html("创建比赛失败", "写入比赛列表失败，请检查磁盘空间及文件权限后重试。", "/main/competition/new", "返回新建比赛");
    }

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
    if (!ctx.has_param("guid"))
    {
        std::cout << "[WARN] GET /main/competition/edit missing guid" << std::endl;
        render_error(page, "缺少比赛 ID", "请求缺少 guid 参数，无法打开编辑页面。", 400);
        return;
    }
    const std::string raw_guid = ctx.get_param("guid");
    if (!is_valid_competition_guid(raw_guid))
    {
        std::cout << "[WARN] GET /main/competition/edit invalid guid: " << raw_guid << std::endl;
        render_error(page, "无效的比赛 ID", "比赛 ID 格式不合法。", 400);
        return;
    }
    const std::string guid = normalize_competition_guid(raw_guid);
    if (!competition_exists_on_disk(guid))
    {
        std::cout << "[WARN] GET /main/competition/edit competition not found: guid=" << guid << std::endl;
        render_error(page, "比赛不存在", "找不到对应的比赛记录（guid=" + guid + "）。", 404);
        return;
    }

    auto comp_mutex = get_competition_mutex(guid);
    std::unique_lock<std::mutex> comp_lock(*comp_mutex);

    competition c;
    c.load(guid, false);

    if (c.teams.size() == 0)
    {
        comp_lock.unlock();
        comp_mutex.reset();
        remove_competition_mutex(guid);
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
    comp_lock.unlock();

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
    const std::string raw_guid = ctx.get_param("guid");
    if (!is_valid_competition_guid(raw_guid))
    {
        std::cout << "[WARN] POST /main/competition/edit invalid guid: " << raw_guid << std::endl;
        return render_error_page_html("无效的比赛 ID", "比赛 ID 格式不合法。");
    }
    const std::string guid = normalize_competition_guid(raw_guid);
    if (!competition_exists_on_disk(guid))
    {
        std::cout << "[WARN] POST /main/competition/edit competition not found: guid=" << guid << std::endl;
        return render_error_page_html("比赛不存在", "找不到对应的比赛记录（guid=" + guid + "）。");
    }

    auto comp_mutex = get_competition_mutex(guid);
    std::unique_lock<std::mutex> comp_lock(*comp_mutex);

    competition c;
    c.load(guid, false);

    if (c.teams.size() == 0)
    {
        comp_lock.unlock();
        comp_mutex.reset();
        remove_competition_mutex(guid);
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

    const std::string name = ctx.get_param("name");
    const std::string description = ctx.get_param("description");
    int choice_count = 0, completion_count = 0, info_count = 0;
    std::string text_err;
    if (!validate_competition_text_fields(name, description, text_err)
        || !parse_int_in_range(ctx, "choiceCount", 0, 100000, choice_count)
        || !parse_int_in_range(ctx, "completionCount", 0, 100000, completion_count)
        || !parse_int_in_range(ctx, "infoCount", 0, 100000, info_count))
    {
        std::cout << "[WARN] POST /main/competition/edit invalid params: guid=" << guid << std::endl;
        return render_error_page_html("保存修改失败",
            text_err.empty() ? "比赛名称或题目数量参数无效，请返回重试。" : text_err,
            "/main/competition/edit?guid=" + guid, "返回编辑比赛");
    }

    std::vector<std::pair<std::string, char>> next_teams;
    std::string team_err;
    if (!parse_team_names(ctx, next_teams, team_err))
    {
        std::cout << "[WARN] POST /main/competition/edit invalid teams: guid=" << guid << std::endl;
        return render_error_page_html("保存修改失败", team_err,
            "/main/competition/edit?guid=" + guid, "返回编辑比赛");
    }

    c.name = name;
    c.description = description;
    c.choice_count = choice_count;
    c.completion_count = completion_count;
    c.info_count = info_count;
    c.teams = std::move(next_teams);
    if (!c.save(false))
    {
        std::cout << "[ERROR] POST /main/competition/edit failed to save: guid=" << guid << std::endl;
        return render_error_page_html("保存修改失败", "保存比赛数据失败，请检查输入字符或磁盘权限后重试。",
            "/main/competition/edit?guid=" + guid, "返回编辑比赛");
    }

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
    const std::string ac = ctx.get_param("allow_corrupt");
    const bool allow_corrupt = (ac == "1" || ac == "true" || ac == "True");

    bool return_problems = true;
    if (ctx.has_param("return_problems"))
    {
        const std::string rp = ctx.get_param("return_problems");
        if (rp == "0" || rp == "false" || rp == "False")
            return_problems = false;
    }
    if (allow_corrupt && return_problems)
        return make_json_error("allow_corrupt requires return_problems=0", 400);

    ApiCompetitionContext api;
    http_response_data err_resp;
    if (!acquire_competition_for_api(ctx, "/main/competition/delete", return_problems, api, err_resp, allow_corrupt))
        return err_resp;

    competition& c = api.comp;
    if ((!allow_corrupt || !c.teams.empty()) && c.competition_status == competition::status::ONGOING)
    {
        std::cout << "[WARN] POST /main/competition/delete rejected for ongoing competition: guid=" << api.guid << std::endl;
        return make_json_error("competition is ongoing", 409);
    }

    const std::string target_guid = c.guid.empty() ? api.guid : c.guid;
    const std::string comp_dir = "data/competitions/" + target_guid;
    const std::string probs_file = comp_dir + "/problems.json";
    if (return_problems && file_exists_utf8(probs_file) && !c.problems_loaded)
    {
        std::cout << "[ERROR] POST /main/competition/delete failed to load problems for guid=" << api.guid << std::endl;
        return make_json_error("failed to load competition problems", 500);
    }

    const std::string staging_dir = "data/competitions/.deleting_" + target_guid;
    const bool has_comp_dir = path_exists_utf8(comp_dir);
    if (has_comp_dir)
    {
        if (path_exists_utf8(staging_dir))
            RemoveDir(staging_dir.c_str());
        if (!move_file_replace_utf8(comp_dir, staging_dir, 0))
        {
            std::cout << "[ERROR] Failed to stage competition directory for deletion: " << comp_dir << std::endl;
            return make_json_error("failed to delete competition directory", 500);
        }
    }

    const std::string target_upper = normalize_competition_guid(target_guid);
    bool removed_from_list = false;
    if (!update_competition_list("data/competitions/list.json", [&](std::vector<std::string>& comlist) {
        const size_t before_sz = comlist.size();
        comlist.erase(
            std::remove_if(comlist.begin(), comlist.end(), [&](const std::string& item) {
                return normalize_competition_guid(item) == target_upper;
            }),
            comlist.end());
        removed_from_list = (comlist.size() != before_sz);
    }))
    {
        bool rollback_failed = false;
        if (has_comp_dir && !move_file_replace_utf8(staging_dir, comp_dir, 0))
        {
            rollback_failed = true;
            std::cout << "[CRITICAL] Failed to roll back deletion staging directory "
                << staging_dir << " -> " << comp_dir << std::endl;
        }
        std::cout << "[ERROR] Failed to remove guid from competition list: guid=" << target_guid << std::endl;
        return make_json_error(
            rollback_failed ? "failed to update competition list (rollback failed; check staging dir)" : "failed to update competition list",
            500);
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
            if (removed_from_list)
            {
                update_competition_list("data/competitions/list.json", [&](std::vector<std::string>& comlist) {
                    comlist.push_back(target_guid);
                });
            }
            bool rollback_failed = false;
            if (has_comp_dir && !move_file_replace_utf8(staging_dir, comp_dir, 0))
            {
                rollback_failed = true;
                std::cout << "[CRITICAL] Failed to roll back deletion staging directory "
                    << staging_dir << " -> " << comp_dir << std::endl;
            }
            std::cout << "[ERROR] Failed to return problems to bank while deleting competition guid="
                << api.guid << ": " << e.what() << std::endl;
            return make_json_error(
                rollback_failed ? "failed to return problems (rollback failed; check staging dir)" : "failed to return problems",
                500);
        }
    }

    const std::string deleted_guid = target_guid;
    const std::string deleted_name = c.name;
    api.comp_lock.unlock();
    api.comp_mutex.reset();
    if (api.bank_lock.owns_lock())
        api.bank_lock.unlock();
    remove_competition_mutex(deleted_guid);

    if (has_comp_dir && !RemoveDir(staging_dir.c_str()) && path_exists_utf8(staging_dir))
    {
        std::cout << "[WARN] Failed to clean staging directory after competition deletion: " << staging_dir << std::endl;
    }

    std::cout << "Deleted competition: guid=" << deleted_guid << " (" << deleted_name << "), return_problems="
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
    if (!ctx.has_param("guid"))
    {
        std::cout << "[WARN] GET /main/competition/detail missing guid" << std::endl;
        render_error(page, "缺少比赛 ID", "请求缺少 guid 参数，无法查看比赛详情。", 400);
        return;
    }
    const std::string raw_guid = ctx.get_param("guid");
    if (!is_valid_competition_guid(raw_guid))
    {
        std::cout << "[WARN] GET /main/competition/detail invalid guid: " << raw_guid << std::endl;
        render_error(page, "无效的比赛 ID", "比赛 ID 格式不合法。", 400);
        return;
    }
    const std::string guid = normalize_competition_guid(raw_guid);
    if (!competition_is_known_or_on_disk(guid))
    {
        std::cout << "[WARN] GET /main/competition/detail competition not found: guid=" << guid << std::endl;
        render_error(page, "比赛不存在", "找不到对应的比赛记录（guid=" + guid + "）。", 404);
        return;
    }

    auto comp_mutex = get_competition_mutex(guid);
    std::unique_lock<std::mutex> comp_lock(*comp_mutex);

    competition c;
    c.load(guid);
    comp_lock.unlock();

    if (!competition_exists_on_disk(guid) || c.teams.size() == 0)
    {
        comp_mutex.reset();
        remove_competition_mutex(guid);
        std::cout << "[WARN] GET /main/competition/detail corrupted or incomplete competition: guid=" << guid << std::endl;
        const std::string display_name = c.name.empty() ? ("损坏记录 (" + guid + ")") : (c.name + " (损坏)");
        page.browser_title = html_escape(display_name) + " - 损坏修复 - Responder";
        page.breadcrumb = R"(<li><a href="/main">主页</a></li><li>损坏记录</li>)";
        page.page_title = "<b>" + html_escape(display_name) + "</b> - 损坏修复";
        page.content = render_template("competition_detail.html", {
            { "COMP_NAME", html_escape(display_name) },
            { "COMP_DESC", "该比赛记录缺少 competition.json 或文件损坏，无法正常使用。请使用右侧“强制清理损坏记录”将其移除（不退回题目）。" },
            { "STATUS_BADGE", R"(<span class="badge text-bg-secondary">记录损坏</span>)" },
            { "TEAM_ROWS", R"(<tr><td colspan="3" class="text-danger small">无法读取队伍列表</td></tr>)" },
            { "PROBLEMS_TABLE", R"(<div class="alert alert-warning mb-0 small">比赛数据文件损坏，无法读取题目配置。</div>)" },
            { "PRIMARY_ACTIONS", R"(<button class="btn btn-danger" type="button" onclick="ForceCleanupCorruptCompetition();"><i class="bi bi-trash"></i> 强制清理损坏记录</button><a class="btn btn-outline-secondary" href="/main"><i class="bi bi-arrow-left"></i> 返回主页</a>)" },
            { "RESULT_SECTION", R"(<p class="text-secondary mb-0" style="font-size:14px;">无可用结果。</p>)" },
            { "DRAWN_TOTAL", "0" },
            { "DRAWN_CHOICE", "0" },
            { "DRAWN_COMPLETION", "0" },
            { "DRAWN_INFO", "0" },
            { "DETAIL_GUID_JSON", safe_json_for_script(json(guid)) },
            { "DETAIL_NAME_JSON", safe_json_for_script(json(display_name)) },
            { "BUILD_VERSION", PROGRAM_BUILD_S }
        });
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

    int choice_avail = 0;
    int completion_avail = 0;
    int info_avail = 0;
    {
        std::lock_guard<std::mutex> bank_lock(problem_bank_mutex);
        choice_avail = problem_list::count_unused(pl.choice_problems, pl.problem_dir);
        completion_avail = problem_list::count_unused(pl.completion_problems, pl.problem_dir);
        info_avail = problem_list::count_unused(pl.info_problems, pl.problem_dir);
    }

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
            	  <td class="tabular-nums">)" + std::to_string(choice_avail) + R"(</td>
          		</tr>
				<tr>
            	  <td>填空题</td>
            	  <td class="tabular-nums">)" + std::to_string(c.completion_count) + R"(</td>
            	  <td class="tabular-nums">)" + std::to_string(drawn_completion) + R"(</td>
            	  <td class="tabular-nums">)" + std::to_string(completion_avail) + R"(</td>
          		</tr>
				<tr>
            	  <td>信息题</td>
            	  <td class="tabular-nums">)" + std::to_string(c.info_count) + R"(</td>
            	  <td class="tabular-nums">)" + std::to_string(drawn_info) + R"(</td>
            	  <td class="tabular-nums">)" + std::to_string(info_avail) + R"(</td>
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
    const std::string raw_guid = ctx.get_param("guid");
    if (!is_valid_competition_guid(raw_guid))
    {
        std::cout << "[WARN] GET /main/competition/display invalid guid: " << raw_guid << std::endl;
        render_error(page, "无效的比赛 ID", "比赛 ID 格式不合法。", 400);
        return;
    }
    const std::string guid = normalize_competition_guid(raw_guid);
    if (!competition_exists_on_disk(guid))
    {
        std::cout << "[WARN] GET /main/competition/display competition not found: guid=" << guid << std::endl;
        render_error(page, "比赛不存在", "找不到对应的比赛记录（guid=" + guid + "）。", 404);
        return;
    }

    competition c;
    competition_session session;
    bool has_session = false;
    std::string initial_problem_html;
    {
        std::lock_guard<std::mutex> bank_lock(problem_bank_mutex);
        auto comp_mutex = get_competition_mutex(guid);
        std::unique_lock<std::mutex> comp_lock(*comp_mutex);

        c.load(guid, true);

        if (c.teams.size() == 0)
        {
            comp_lock.unlock();
            comp_mutex.reset();
            remove_competition_mutex(guid);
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
        if (has_session && session.current_id > 0 && session.current_type >= 0 && session.current_type <= 2
            && competition_owns_problem(c, session.current_type, session.current_id))
        {
            lookup_and_render_problem(session.current_type, session.current_id, initial_problem_html);
        }
    }
	std::int64_t server_now = static_cast<std::int64_t>(std::time(nullptr));

    std::string team_score_rows;
    for (size_t i = 0; i < c.teams.size(); ++i)
    {
        const std::string id_str = std::to_string(i);
        const std::string safe_team = html_escape(c.teams[i].first);
        const int score_val = (i < c.team_scores.size()) ? c.team_scores[i] : 0;
        team_score_rows +=
            "                <tr class=\"quiz-team-row\" data-team-row=\"" + id_str + "\">\n"
            "                  <td class=\"quiz-team-name text-start\">" + safe_team + "</td>\n"
            "                  <td class=\"quiz-team-score text-center tabular-nums\" id=\"teamscore" + id_str + "\">" + std::to_string(score_val) + "</td>\n"
            "                  <td class=\"quiz-team-actions\">\n"
            "                    <div class=\"btn-group\">\n"
            "                      <button class=\"btn btn-success btn-sm\" id=\"btn1" + id_str + "\" onclick=\"score_add(" + id_str + ") \" aria-label=\"为 " + safe_team + " 加 1 分\"><i class=\"bi bi-plus-lg\"></i></button>\n"
            "                      <button class=\"btn btn-danger btn-sm\" id=\"btn2" + id_str + "\" onclick=\"score_sub(" + id_str + ") \" aria-label=\"为 " + safe_team + " 减 1 分\"><i class=\"bi bi-dash-lg\"></i></button>\n"
            "                      <button class=\"btn btn-secondary btn-sm\" id=\"btnEdit" + id_str + "\" onclick=\"score_edit(" + id_str + ") \" aria-label=\"编辑 " + safe_team + " 分数\"><i class=\"bi bi-three-dots\"></i></button>\n"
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
    // 分数合法区间：-1 表示已淘汰哨兵，0..10000 表示正常非负得分（拒绝 -2..-10000）
    if (!parse_int_in_range(ctx, "team", 0, static_cast<int>(c.team_scores.size()) - 1, team_idx)
        || !parse_int_in_range(ctx, "score", -1, 10000, new_score))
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
        const bool has_explicit_target = ctx.has_param("type") || ctx.has_param("id");
        if (has_explicit_target)
        {
            if (!ctx.has_param("type") || !ctx.has_param("id"))
            {
                std::cout << "[WARN] POST /main/competition/display/problem reshow missing type or id: guid=" << api.guid << std::endl;
                return make_json_error("invalid problem target", 400);
            }
            int parsed_type = -1, parsed_id = 0;
            if (!try_parse_int(ctx.get_param("type"), parsed_type)
                || !try_parse_int(ctx.get_param("id"), parsed_id)
                || parsed_type < 0 || parsed_type > 2 || parsed_id <= 0)
            {
                std::cout << "[WARN] POST /main/competition/display/problem reshow invalid type or id: guid=" << api.guid << std::endl;
                return make_json_error("invalid problem target", 400);
            }
            target_type = parsed_type;
            target_id = parsed_id;
        }
        else
        {
            if (has_session && session.current_id > 0
                && session.current_type >= 0 && session.current_type <= 2)
            {
                target_type = session.current_type;
                target_id = session.current_id;
            }
            if (target_id <= 0 && c.last_problem_id > 0
                && c.last_problem_type >= 0 && c.last_problem_type <= 2)
            {
                target_type = c.last_problem_type;
                target_id = c.last_problem_id;
            }
            if (target_id <= 0 || target_type < 0 || target_type > 2)
            {
                std::cout << "[WARN] POST /main/competition/display/problem reshow failed (no previous problem): guid=" << api.guid << std::endl;
                return make_json_error("no previous problem", 404);
            }
        }

        if (!competition_owns_problem(c, target_type, target_id))
        {
            std::cout << "[WARN] POST /main/competition/display/problem reshow rejected non-owned problem type="
                << target_type << ", id=" << target_id << ", guid=" << api.guid << std::endl;
            return make_json_error("problem not in competition", 403);
        }

        std::string reshow_html;
        if (!lookup_and_render_problem(target_type, target_id, reshow_html))
        {
            std::cout << "[WARN] POST /main/competition/display/problem reshow failed (problem file missing): guid=" << api.guid << std::endl;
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

        if (c.last_problem_type != target_type || c.last_problem_id != target_id)
        {
            c.last_problem_type = target_type;
            c.last_problem_id = target_id;
            if (!c.save(false))
                std::cout << "[WARN] POST /main/competition/display/problem reshow failed to sync last_problem on disk: guid=" << api.guid << std::endl;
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
        if (!pl.integrity_ok)
        {
            std::cout << "[ERROR] POST /main/competition/display/problem requestcomplexity blocked due to corrupted main problem bank: guid="
                << api.guid << std::endl;
            return make_json_error("problem_bank_corrupted", 500);
        }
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

    std::string draw_token = ctx.get_param("draw_token");
    if (draw_token.size() > 128)
        draw_token.clear();

    if (!draw_token.empty())
    {
        competition_session existing_session;
        if (existing_session.load(c.guid, c.teams.size())
            && !existing_session.last_draw_token.empty()
            && existing_session.last_draw_token == draw_token
            && existing_session.last_draw_type >= 0 && existing_session.last_draw_type <= 2
            && existing_session.last_draw_id > 0)
        {
            std::string replay_html;
            if (lookup_and_render_problem(existing_session.last_draw_type, existing_session.last_draw_id, replay_html))
            {
                return make_json_ok({
                    { "type", existing_session.last_draw_type },
                    { "id", existing_session.last_draw_id },
                    { "html", replay_html },
                    { "deduplicated", true },
                    { "draw_token", draw_token }
                });
            }
        }
    }

    if (ctx.has_param("expected_last_type") || ctx.has_param("expected_last_id"))
    {
        int exp_type = -1;
        int exp_id = 0;
        if (!ctx.has_param("expected_last_type") || !ctx.has_param("expected_last_id")
            || !try_parse_int(ctx.get_param("expected_last_type"), exp_type)
            || !try_parse_int(ctx.get_param("expected_last_id"), exp_id))
        {
            return make_json_error("invalid expected last problem", 400);
        }
        if (exp_type != c.last_problem_type || exp_id != c.last_problem_id)
        {
            std::cout << "[WARN] POST /main/competition/display/problem rejected stale state: guid="
                << api.guid << ", expected=" << exp_type << ":" << exp_id
                << ", actual=" << c.last_problem_type << ":" << c.last_problem_id << std::endl;
            return make_json_error("stale_display_state", 409, {
                { "expected_type", exp_type },
                { "expected_id", exp_id },
                { "actual_type", c.last_problem_type },
                { "actual_id", c.last_problem_id }
            });
        }
    }

    if (!pl.integrity_ok)
    {
        std::cout << "[ERROR] POST /main/competition/display/problem blocked because main problem bank failed integrity check: guid="
            << api.guid << std::endl;
        return make_json_error("problem_bank_corrupted", 500);
    }
    if (c.problems_load_attempted && !c.problems_loaded)
    {
        std::cout << "[ERROR] POST /main/competition/display/problem blocked because competition problems failed to load: guid="
            << api.guid << std::endl;
        return make_json_error("competition_problems_load_failed", 500);
    }

    DrawnProblem drawn;
    std::ostringstream draw_log;
    DrawStatus status = DrawStatus::InvalidType;
    const int prev_last_type = c.last_problem_type;
    const int prev_last_id = c.last_problem_id;
    try
    {
        status = g_bank_service.draw_for_competition_unlocked(
            pl, pl_unused, c.problems, "data/competitions/" + c.guid + "/problems.json",
            req_type, requested_complexity, drawn, draw_log,
            [&](int drawn_type, int drawn_id) {
                c.last_problem_type = drawn_type;
                c.last_problem_id = drawn_id;
                if (!c.save(false))
                {
                    c.last_problem_type = prev_last_type;
                    c.last_problem_id = prev_last_id;
                    return false;
                }
                return true;
            });
    }
    catch (const std::exception& e)
    {
        c.last_problem_type = prev_last_type;
        c.last_problem_id = prev_last_id;
        std::cout << "[ERROR] POST /main/competition/display/problem persist failed: guid="
            << api.guid << ", error=" << e.what() << std::endl;
        return make_json_error("problem_save_failed", 500);
    }
    if (status == DrawStatus::BankCorrupted)
    {
        std::cout << "[ERROR] POST /main/competition/display/problem blocked due to corrupted problem bank: guid="
            << api.guid << std::endl;
        return make_json_error("problem_bank_corrupted", 500);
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
        if (!draw_token.empty())
        {
            s.last_draw_token = draw_token;
            s.last_draw_type = req_type;
            s.last_draw_id = total_id;
        }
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

    json ok_payload = {
        { "type", req_type },
        { "id", total_id },
        { "html", render_drawn_problem_html(drawn) }
    };
    if (!draw_token.empty())
        ok_payload["draw_token"] = draw_token;
    return make_json_ok(ok_payload);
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
    c.competition_status = (action_val == 0) ? competition::status::PAUSED : competition::status::FINISHED;
    if (!c.save(false))
    {
        c.competition_status = old_status;
        return make_json_error("failed to save competition", 500);
    }
    const bool session_ok = (action_val == 0)
        ? competition_session::pause_if_present(c.guid, c.teams.size())
        : competition_session::clear(c.guid);
    if (!session_ok)
    {
        c.competition_status = old_status;
        c.save(false);
        return make_json_error("failed to update session state", 500);
    }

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
    if (!c.save(false))
    {
        c.competition_status = old_status;
        return make_json_error("failed to save competition", 500);
    }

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
    if (!c.save(false))
    {
        c.competition_status = old_status;
        return make_json_error("failed to save competition", 500);
    }
    if (!competition_session::pause_if_present(c.guid, c.teams.size()))
    {
        c.competition_status = old_status;
        c.save(false);
        return make_json_error("failed to pause session state", 500);
    }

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
    if (!c.save(false))
    {
        c.competition_status = old_status;
        return make_json_error("failed to save competition", 500);
    }
    if (old_status == competition::status::FINISHED && !competition_session::clear(c.guid))
    {
        c.competition_status = old_status;
        c.save(false);
        return make_json_error("failed to clear finished session state", 500);
    }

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
    if (!c.save(false))
    {
        c.competition_status = old_status;
        return make_json_error("failed to save competition", 500);
    }
    if (!competition_session::clear(c.guid))
    {
        c.competition_status = old_status;
        c.save(false);
        return make_json_error("failed to clear session state", 500);
    }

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
    copy_c.guid = normalize_competition_guid(competition::generate_guid());
    const std::string copy_suffix = " (副本)";
    std::string truncated_name = src.name;
    const size_t max_base_len = 512 - copy_suffix.size();
    if (truncated_name.size() > max_base_len)
    {
        size_t cut = max_base_len;
        while (cut > 0 && (static_cast<unsigned char>(truncated_name[cut]) & 0xC0) == 0x80)
            --cut;
        truncated_name.resize(cut);
    }
    copy_c.name = truncated_name + copy_suffix;
    copy_c.description = src.description;
    copy_c.teams = src.teams;
    copy_c.team_scores.assign(src.teams.size(), 0);
    copy_c.competition_status = competition::status::NOT_STARTED;
    copy_c.choice_count = src.choice_count;
    copy_c.completion_count = src.completion_count;
    copy_c.info_count = src.info_count;
    if (!copy_c.save(true))
    {
        return make_json_error("failed to save competition", 500);
    }

    if (!update_competition_list("data/competitions/list.json", [&](std::vector<std::string>& comlist) {
        comlist.push_back(copy_c.guid);
    }))
    {
        RemoveDir(("data/competitions/" + copy_c.guid).c_str());
        return make_json_error("failed to update competition list", 500);
    }

    std::cout << "Copied competition: src_guid=" << src.guid << " -> new_guid=" << copy_c.guid
        << " (" << copy_c.name << "), status=" << competition_status_name(copy_c.competition_status) << std::endl;

    return make_json_ok({ { "guid", copy_c.guid } });
}
