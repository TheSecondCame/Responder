// responder_template.cpp : Responder 代码模板的实现。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#include "build.h"
#include "responder_template.h"
#include "template_engine.h"

std::string get_compile_info()
{
    std::string compile_info;
    const char* month_names[] = { "Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec" };
    std::string timetemp = __DATE__;
    if (timetemp[4] == ' ')
        timetemp[4] = '0';
    std::string year = timetemp.substr(9, 2);
    std::string day = timetemp.substr(4, 2);
    char month[5] = { 0 };
    std::string s_month = timetemp.substr(0, 3);
    int tmonth = 1;
    for (int i = 0; i <= 11; i++)
    {
        if (s_month == month_names[i])
        {
            tmonth = i + 1;
            break;
        }
    }
    if (tmonth < 10)
        month[0] = '0', month[1] = static_cast<char>(tmonth + '0'), month[2] = '\0';
    else
        month[0] = '1', month[1] = static_cast<char>(tmonth % 10 + '0'), month[2] = '\0';
    timetemp = __TIME__;
    std::string hour = timetemp.substr(0, 2);
    std::string min = timetemp.substr(3, 2);
    compile_info = "Build " + std::string(PROGRAM_BUILD_S) + "." + BRANCH + "." + year + month + day + "-" + hour + min;
    return compile_info;
}

// 统一控制台页面模板
std::string output_html_code(std::string _browser_title, std::string _breadcrumb, std::string _page_title,
    std::string _content, int _is_index_page, bool is_login_required)
{
    if (_is_index_page) // PT_INDEX
    {
        std::string breadcrumb_html;
        if (!_breadcrumb.empty())
            breadcrumb_html = "<ol class=\"console-breadcrumb\">" + _breadcrumb + "</ol>";

        const std::string inner = render_template("layout_index.html", {
            { "BREADCRUMB_HTML", breadcrumb_html },
            { "PAGE_TITLE", _page_title },
            { "CONTENT", _content }
        });
        return output_html_code(_browser_title, _breadcrumb, _page_title, inner, false, is_login_required);
    }

    const std::string home_href = is_login_required ? "/main" : "/";
    const std::string header_right = is_login_required ? R"(
      <nav id="navbar" class="console-nav">
        <ul>
          <li><a class="nav-link" href="/main"><i class="bi bi-grid-1x2"></i><span>主页</span></a></li>
          <li><a class="nav-link" href="/main/problems"><i class="bi bi-collection"></i><span>题库管理</span></a></li>
          <li><a class="nav-link" href="/main/competition/new"><i class="bi bi-plus-circle"></i><span>新建比赛</span></a></li>
          <li>
            <form method="post" action="/logout" class="m-0 d-inline-flex">
              <button type="submit" class="nav-link nav-link-logout border-0 bg-transparent"><i class="bi bi-box-arrow-right"></i><span>退出</span></button>
            </form>
          </li>
          <li>
            <form method="post" action="/logout_all" class="m-0 d-inline-flex">
              <button type="submit" class="nav-link nav-link-logout border-0 bg-transparent" title="吊销全部在线登录会话"><i class="bi bi-shield-x"></i><span>全部下线</span></button>
            </form>
          </li>
        </ul>
        <button type="button" class="mobile-nav-toggle" aria-label="切换导航"><i class="bi bi-list"></i></button>
      </nav>
)" : R"(
      <div class="console-header-meta d-none d-sm-flex align-items-center gap-2">
        <span class="console-org-pill">成都七中科学技术协会</span>
      </div>
)";

#ifdef BETA
    const std::string compile_suffix = "<span> · 测试版 " + get_compile_info() + "</span>";
#else
    const std::string compile_suffix = "<span> · " + get_compile_info() + "</span>";
#endif

    return render_template("layout_frame.html", {
        { "BROWSER_TITLE", _browser_title },
        { "BUILD_VERSION", PROGRAM_BUILD_S },
        { "HOME_HREF", home_href },
        { "HEADER_RIGHT", header_right },
        { "CONTENT", _content },
        { "VERSION", VERSION },
        { "COMPILE_SUFFIX", compile_suffix }
    });
}
