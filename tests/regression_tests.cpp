#ifdef NDEBUG
#error "regression_tests requires assertions enabled; compile without -DNDEBUG."
#endif

#include <winsock2.h>
#include <Windows.h>
#include <aclapi.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "advapi32.lib")

#include "encoding.h"
#include "responder_request.h"
#include "responder_problem.h"
#include "problem_bank_service.h"
#include "responder_competition.h"
#include "competition_scoring.h"
#include "responder_pages.h"
#include "template_engine.h"
#include "logging.h"
#include "problem_upload.h"
#include "server_core.h"
#include "ai_client.h"
#include "problem_review.h"

#define REQUIRE(cond) \
    do { \
        if (!(cond)) { \
            std::fprintf(stderr, "REQUIRE failed: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
            std::abort(); \
        } \
    } while (false)

extern std::string authentic_pin;
extern problem_list pl;
extern problem_list pl_unused;

static std::string GetTestSessionToken()
{
    static std::string token;
    if (token.empty() || !auth::validate_session(token))
        token = auth::create_session("127.0.0.1");
    return token;
}

namespace fs = std::filesystem;

static void ClearReadOnlyRecursive(const fs::path& root)
{
    std::error_code ec;
    if (!fs::exists(root, ec))
        return;
    SetFileAttributesW(root.c_str(), FILE_ATTRIBUTE_NORMAL);
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
    {
        SetFileAttributesW(it->path().c_str(), FILE_ATTRIBUTE_NORMAL);
    }
}

struct TempTestDir
{
    fs::path path;
    explicit TempTestDir(fs::path p) : path(std::move(p))
    {
        ClearReadOnlyRecursive(path);
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~TempTestDir()
    {
        ClearReadOnlyRecursive(path);
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

struct ScopedCurrentDir
{
    fs::path prev;
    ScopedCurrentDir() : prev(fs::current_path()) {}
    explicit ScopedCurrentDir(const fs::path& target) : prev(fs::current_path())
    {
        fs::current_path(target);
    }
    ~ScopedCurrentDir()
    {
        std::error_code ec;
        fs::current_path(prev, ec);
    }
};

static json ParseJsonApiResponse(const httplib::Result& res)
{
    assert(res);
    const std::string content_type = res->get_header_value("Content-Type");
    assert(content_type.find("application/json") != std::string::npos);
    return json::parse(res->body);
}

static std::string ReadAllText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    assert(in.is_open());
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

static void WriteText(const fs::path& p, const std::string& content)
{
    std::ofstream out(p, std::ios::binary);
    assert(out.is_open());
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.close();
}

static void TestProblemUpload(const fs::path& workdir)
{
    const fs::path source = workdir / L"只读题库.txt";
    const fs::path destination = workdir / "upload.txt";
    const fs::path alias = workdir / "upload-alias.txt";
    const std::string contents(150000, 'Q');
    WriteText(source, contents);
    const BOOL ro_set = SetFileAttributesW(source.c_str(), FILE_ATTRIBUTE_READONLY);
    REQUIRE(ro_set);

    const bool staged1 = StageProblemUpload(source, destination);
    REQUIRE(staged1);
    REQUIRE(ReadAllText(source) == contents);
    REQUIRE(ReadAllText(destination) == contents);
    REQUIRE((GetFileAttributesW(source.c_str()) & FILE_ATTRIBUTE_READONLY) != 0);
    REQUIRE((GetFileAttributesW(destination.c_str()) & FILE_ATTRIBUTE_READONLY) == 0);
    const bool removed1 = fs::remove(destination);
    REQUIRE(removed1);

    // A second import must work after cleaning up the read-only source's copy.
    const bool staged2 = StageProblemUpload(source, destination);
    REQUIRE(staged2);
    const bool same_path_rejected = StageProblemUpload(destination, destination);
    REQUIRE(!same_path_rejected);
    fs::create_hard_link(destination, alias);
    const bool alias_rejected = StageProblemUpload(alias, destination);
    REQUIRE(!alias_rejected);
    REQUIRE(ReadAllText(destination) == contents);
    REQUIRE(ReadAllText(alias) == contents);
    const bool missing_rejected = StageProblemUpload(workdir / "missing.txt", destination);
    REQUIRE(!missing_rejected);
    assert(ReadAllText(destination) == contents);
    assert(!StageProblemUpload(source, workdir / "missing-directory" / "upload.txt"));

    fs::remove(alias);
    assert(SetFileAttributesW(source.c_str(), FILE_ATTRIBUTE_NORMAL));
    WriteText(source, "ordinary");
    assert(StageProblemUpload(source, destination));
    assert(ReadAllText(destination) == "ordinary");
    assert(SetFileAttributesW(destination.c_str(), FILE_ATTRIBUTE_READONLY));
    assert(!StageProblemUpload(source, destination));
    assert(ReadAllText(destination) == "ordinary");
    assert(SetFileAttributesW(destination.c_str(), FILE_ATTRIBUTE_NORMAL));
    WriteText(source, "");
    assert(StageProblemUpload(source, destination));
    assert(ReadAllText(destination).empty());
}

static void TestProblemListLifecycle(const fs::path& workdir)
{
    fs::create_directories(workdir / "data" / "problems");
    const std::string inputTxt =
        "2 0\n"
        "HTTP 状态码 404 表示什么？\n"
        "请求成功\n"
        "未找到资源\n"
        "服务器内部错误\n"
        "重定向\n"
        "B\n"
        "\n"
        "9 0\n"
        "HTTP 状态码 404 表示什么？\n"
        "请求成功\n"
        "未找到资源\n"
        "服务器内部错误\n"
        "重定向\n"
        "B\n"
        "\n"
        "3 1\n"
        "TCP 三次握手中第二次握手包含哪两个标志位？\n"
        "SYN 和 ACK\n"
        "\n"
        "1 2\n"
        "请根据线索猜协议\n"
        "工作在应用层\n"
        "默认端口 80\n"
        "无状态\n"
        "超文本传输\n"
        "HTTP\n";

    fs::path txt1 = workdir / "batch1.txt";
    WriteText(txt1, inputTxt);

    problem_list::convert(txt1.string(), "data/problems/");

    problem_list loaded;
    loaded.load("data/problems/problem_list.json");
    assert(loaded.choice_problems.size() == 1);
    assert(loaded.completion_problems.size() == 1);
    assert(loaded.info_problems.size() == 1);
    assert(loaded.choice_problems[0].first.id == 1);
    assert(loaded.choice_problems[0].first.complexity == 2);
    assert(loaded.choice_problems[0].first.answer == "B");
    assert(loaded.completion_problems[0].first.complexity == 3);
    assert(loaded.info_problems[0].first.info.size() == 4);
    assert(problem_list::count_unused(loaded.choice_problems) == 1);

    // Mark the choice problem as used and persist index before merge
    loaded.choice_problems[0].second = 1;
    loaded.save("data/problems/problem_list.json");

    const std::string mergeTxt =
        "1 0\n"
        "HTTP 状态码 404 表示什么？\n"
        "请求成功\n"
        "未找到资源\n"
        "服务器内部错误\n"
        "重定向\n"
        "B\n"
        "\n"
        "1 1\n"
        "HTTPS 默认端口是？\n"
        "443\n";
    fs::path txt2 = workdir / "batch2.txt";
    WriteText(txt2, mergeTxt);

    problem_list::merge(txt2.string(), "data/problems/");

    problem_list merged;
    merged.load("data/problems/problem_list.json");
    assert(merged.choice_problems.size() == 1);
    assert(merged.choice_problems[0].second == 1);
    assert(merged.completion_problems.size() == 2);
    assert(merged.completion_problems[1].first.id == 2);
    assert(merged.completion_problems[1].first.answer == "443");
    assert(problem_list::count_unused(merged.choice_problems) == 0);
    assert(problem_list::count_unused(merged.completion_problems) == 2);

    // remove_used keeps only unused problems
    problem_list unused = merged;
    unused.remove_used();
    assert(unused.choice_problems.empty());
    assert(unused.completion_problems.size() == 2);
    assert(unused.info_problems.size() == 1);
}

static void TestDeleteDuplicatesPreservesUsed()
{
    problem_list pl;
    problem_completion p1;
    p1.id = 1; p1.content = "Q1"; p1.answer = "A1"; p1.complexity = 1;
    problem_completion p2;
    p2.id = 2; p2.content = "Q1"; p2.answer = "A1"; p2.complexity = 1;
    problem_completion p3;
    p3.id = 3; p3.content = "Q2"; p3.answer = "A2"; p3.complexity = 2;
    pl.completion_problems.push_back({ p1, 0 });
    pl.completion_problems.push_back({ p2, 1 });
    pl.completion_problems.push_back({ p3, 0 });

    pl.delete_duplicates();
    assert(pl.completion_problems.size() == 2);
    assert(pl.completion_problems[0].first.id == 1);
    assert(pl.completion_problems[0].second == 1);
    assert(pl.completion_problems[1].first.id == 2);
    assert(pl.completion_problems[1].second == 0);
}

static void TestCompetitionSessionLifecycle(const fs::path& workdir)
{
    fs::create_directories(workdir / "data" / "competitions");
    competition c;
    c.guid = "test-session-guid";
    c.name = "Session Test";
    c.description = "Regression";
    c.teams = { { "Alpha", 'A' }, { "Beta", 'B' }, { "Gamma", 'C' } };
    c.team_scores = { 0, 0, 0 };
    c.competition_status = competition::ONGOING;
    c.choice_count = 5;
    c.save();

    competition loaded_legacy;
    loaded_legacy.load(c.guid);
    assert(loaded_legacy.last_problem_type == -1);
    assert(loaded_legacy.last_problem_id == 0);

    c.last_problem_type = 0;
    c.last_problem_id = 123;
    c.save();

    competition loaded_comp;
    loaded_comp.load(c.guid);
    assert(loaded_comp.last_problem_type == 0);
    assert(loaded_comp.last_problem_id == 123);

    competition_session empty_session;
    assert(!empty_session.load(c.guid, c.teams.size()));
    assert(empty_session.round_team == 3);
    assert(empty_session.team_order == std::vector<int>({ 0, 1, 2 }));

    assert(competition_session::update(c.guid, c.teams.size(), [](competition_session& s, bool existed) {
        assert(!existed);
        s.current_type = 0;
        s.current_id = 123;
        s.shown_at = 1763670000;
        s.timer_started_at = 1763670012;
        s.timer_duration = 15;
        s.timer_mode = 3;
        json client_state = {
            { "round_team", 2 },
            { "round_team_cnt", 2 },
            { "round_count", 15 },
            { "mode", "round" },
            { "auto_scoring", true },
            { "time_responding", 12 },
            { "problem_number", 7 },
            { "info_id", 2 },
            { "auto_next_info", false },
            { "auto_next_info_interval", 6 },
            { "show_answer", true },
            { "team_order", { 2, 0, 1 } }
        };
        s.apply_client_state(client_state, 3);
    }));

    competition_session restored;
    assert(restored.load(c.guid, c.teams.size()));
    assert(restored.current_type == 0);
    assert(restored.current_id == 123);
    assert(restored.shown_at == 1763670000);
    assert(restored.round_team == 2);
    assert(restored.round_count == 15);
    assert(restored.mode == "round");
    assert(restored.timer_started_at == 1763670012);
    assert(restored.timer_duration == 15);
    assert(restored.timer_mode == 3);
    assert(restored.auto_scoring == true);
    assert(restored.time_responding == 12);
    assert(restored.problem_number == 7);
    assert(restored.info_id == 2);
    assert(restored.auto_next_info == false);
    assert(restored.auto_next_info_interval == 6);
    assert(restored.show_answer == true);
    assert(restored.team_order == std::vector<int>({ 2, 0, 1 }));

    // apply_client_state must not overwrite server-owned current_id or accept malformed team_order
    json bad_client = {
        { "current_id", 0 },
        { "auto_next_info_interval", 0 },
        { "team_order", { 99, 0, 1 } },
        { "round_team", 1 }
    };
    restored.apply_client_state(bad_client, c.teams.size());
    assert(restored.current_id == 123);
    assert(restored.auto_next_info_interval == 1);
    assert(restored.round_team == 1);
    assert(restored.team_order == std::vector<int>({ 0, 1, 2 }));

    competition_session::clear(c.guid);
    competition_session after_clear;
    assert(!after_clear.load(c.guid, c.teams.size()));
}

static void TestSessionWriteFailurePreservesPreviousAndRetries(const fs::path& workdir)
{
    fs::create_directories(workdir / "data" / "competitions");
    competition c;
    c.guid = "test-write-fail-guid";
    c.name = "Write Fail Test";
    c.description = "Regression";
    c.teams = { { "Alpha", 'A' }, { "Beta", 'B' } };
    c.team_scores = { 0, 0 };
    c.competition_status = competition::ONGOING;
    c.choice_count = 5;
    c.save();

    assert(competition_session::update(c.guid, c.teams.size(), [](competition_session& s, bool) {
        s.current_type = 0;
        s.current_id = 1;
        s.shown_at = 1000;
    }));

    fs::path session_path = workdir / "data" / "competitions" / c.guid / "session.json";
    fs::path tmp_path = workdir / "data" / "competitions" / c.guid / "session.json.tmp";
    assert(fs::exists(session_path));

    // Mark session.json read-only to force atomic MoveFileExA replacement to fail
    assert(SetFileAttributesA(session_path.string().c_str(), FILE_ATTRIBUTE_READONLY));
    bool second_saved = competition_session::update(c.guid, c.teams.size(), [](competition_session& s, bool) {
        s.current_type = 0;
        s.current_id = 2;
        s.shown_at = 2000;
    });
    assert(!second_saved);
    assert(!fs::exists(tmp_path));

    // Previous session (Q1) must still be intact on disk
    competition_session still_q1;
    assert(still_q1.load(c.guid, c.teams.size()));
    assert(still_q1.current_id == 1);

    // Restore write permission and retry the same question update without losing state
    assert(SetFileAttributesA(session_path.string().c_str(), FILE_ATTRIBUTE_NORMAL));
    assert(competition_session::update(c.guid, c.teams.size(), [](competition_session& s, bool) {
        s.current_type = 0;
        s.current_id = 2;
        s.shown_at = 2001;
    }));

    competition_session after_retry;
    assert(after_retry.load(c.guid, c.teams.size()));
    assert(after_retry.current_id == 2);

    competition_session::clear(c.guid);
}

static void TestPauseFinishSyncRace(const fs::path& workdir)
{
    const fs::path case_dir = workdir / "pause_finish_race_isolated";
    fs::create_directories(case_dir / "data" / "competitions");
    ScopedCurrentDir cwd_guard(case_dir);
    const std::string guid = "test-race-guid";

    for (int iter = 0; iter < 50; ++iter) {
        competition init_c;
        init_c.guid = guid;
        init_c.name = "Race Test";
        init_c.description = "Regression";
        init_c.teams = { { "Alpha", 'A' }, { "Beta", 'B' } };
        init_c.team_scores = { 0, 0 };
        init_c.competition_status = competition::ONGOING;
        init_c.save();
        competition_session::clear(guid);

        std::atomic<bool> start{ false };
        auto target_status = (iter % 2 == 0) ? competition::PAUSED : competition::FINISHED;

        std::thread sync_thread([&]() {
            while (!start.load(std::memory_order_acquire)) {}
            for (int k = 0; k < 5; ++k) {
                auto comp_mtx = get_competition_mutex(guid);
                std::lock_guard<std::mutex> lock(*comp_mtx);
                competition c;
                c.load(guid);
                if (c.competition_status != competition::ONGOING) {
                    break;
                }
                assert(competition_session::update(guid, c.teams.size(), [](competition_session& s, bool) {
                    s.current_type = 0;
                    s.current_id = 1;
                    s.timer_started_at = 12345;
                }));
            }
        });

        std::thread end_thread([&]() {
            while (!start.load(std::memory_order_acquire)) {}
            auto comp_mtx = get_competition_mutex(guid);
            std::lock_guard<std::mutex> lock(*comp_mtx);
            competition c;
            c.load(guid);
            c.competition_status = target_status;
            c.save();
            if (target_status == competition::PAUSED)
                competition_session::pause_if_present(guid, c.teams.size());
            else
                competition_session::clear(guid);
        });

        start.store(true, std::memory_order_release);
        sync_thread.join();
        end_thread.join();

        competition final_c;
        final_c.load(guid);
        assert(final_c.competition_status == target_status);
        fs::path session_path = case_dir / "data" / "competitions" / guid / "session.json";
        if (target_status == competition::FINISHED)
        {
            assert(!fs::exists(session_path));
        }
        else if (fs::exists(session_path))
        {
            competition_session paused_s;
            assert(paused_s.load(guid, final_c.teams.size()));
            assert(paused_s.timer_started_at == 0);
        }

        // Post-pause/finish delayed sync under per-competition lock must observe non-ONGOING and leave session unchanged
        std::string before_delayed;
        if (fs::exists(session_path))
            before_delayed = ReadAllText(session_path);
        {
            auto comp_mtx = get_competition_mutex(guid);
            std::lock_guard<std::mutex> lock(*comp_mtx);
            competition delayed_c;
            delayed_c.load(guid);
            assert(delayed_c.competition_status != competition::ONGOING);
        }
        if (target_status == competition::FINISHED)
            assert(!fs::exists(session_path));
        else if (!before_delayed.empty())
            assert(ReadAllText(session_path) == before_delayed);
    }

    // Real HTTP handler verification: concurrent /display/session racing against /display/pause & /display/enddisplay
    {
        const std::string http_guid = "AAAA1111-2222-3333-4444-555566667777";
        competition hc;
        hc.guid = http_guid;
        hc.name = "HttpPauseFinishRace";
        hc.teams = { { "T1", 'A' }, { "T2", 'B' } };
        hc.team_scores = { 0, 0 };
        hc.competition_status = competition::ONGOING;
        REQUIRE(hc.save());
        competition_session::clear(http_guid);

        competition_display_session_handler cdsh;
        competition_pause_handler cph;
        competition_enddisplay_handler cdeh;
        httplib::Server svr;
        cdsh.set_handler(svr);
        cph.set_handler(svr);
        cdeh.set_handler(svr);
        const int port = svr.bind_to_any_port("127.0.0.1");
        REQUIRE(port > 0);
        std::thread server_thread([&]() { svr.listen_after_bind(); });
        struct Stopper {
            httplib::Server& s;
            std::thread& t;
            ~Stopper() { s.stop(); if (t.joinable()) t.join(); }
        } stopper{ svr, server_thread };
        svr.wait_until_ready();

        httplib::Headers hdrs = { { "Cookie", "token=" + GetTestSessionToken() } };
        httplib::Client cli("127.0.0.1", port);
        REQUIRE(cli.Post(("/main/competition/display/pause?guid=" + http_guid).c_str(), hdrs, "", "application/x-www-form-urlencoded")->status == 200);
        auto rDelayed = cli.Post("/main/competition/display/session", hdrs, "guid=" + http_guid + "&timer_action=start&timer_duration=15", "application/x-www-form-urlencoded");
        REQUIRE(rDelayed && rDelayed->status == 409);

        hc.competition_status = competition::ONGOING;
        REQUIRE(hc.save());
        REQUIRE(cli.Post(("/main/competition/display/enddisplay?guid=" + http_guid + "&action=1").c_str(), hdrs, "", "application/x-www-form-urlencoded")->status == 200);
        auto rDelayedAfterFinish = cli.Post("/main/competition/display/session", hdrs, "guid=" + http_guid + "&timer_action=start&timer_duration=15", "application/x-www-form-urlencoded");
        REQUIRE(rDelayedAfterFinish && rDelayedAfterFinish->status == 409);
        REQUIRE(!fs::exists(case_dir / "data" / "competitions" / http_guid / "session.json"));
    }
}

static void TestLogging()
{
    std::streambuf* orig_cout = std::cout.rdbuf();
    std::streambuf* orig_cerr = std::cerr.rdbuf();

    logging::clear();
    logging::setup(1);
    std::cout << "regression-log-line-1" << std::endl;
    std::cout << "regression-log-line-2" << std::endl;

    auto drained = logging::drain();
    assert(drained.size() == 2);
    assert(drained[0] == "regression-log-line-1");
    assert(drained[1] == "regression-log-line-2");
    assert(logging::drain().empty());
    assert(logging::snapshot().size() == 2);

    std::string logFile = ReadAllText("server.log");
    assert(logFile.find("regression-log-line-1") != std::string::npos);
    assert(logFile.find("regression-log-line-2") != std::string::npos);

    std::cout.rdbuf(orig_cout);
    std::cerr.rdbuf(orig_cerr);
}

static void TestEncodingAndFormParsing()
{
    const std::string utf8 = "成都七中 STA 竞赛题库 + 100% & a=b";
    const std::string encoded = encode_uri(utf8);
    assert(decode_uri(encoded, false) == utf8);

    // Payload exceeding the legacy 512000-byte fixed stack/static buffers
    std::string big(700000, 'A');
    big += "%E6%B5%8B%E8%AF%95%2B+space";
    std::string decoded = decode_uri(big, true);
    const std::string suffix = "测试+ space";
    assert(decoded.size() == 700000 + suffix.size());
    assert(decoded.substr(700000) == suffix);

    // Malformed percent-escapes stay literal
    assert(decode_uri("%ZZ%2%G0%", false) == "%ZZ%2%G0%");

    // build_request_context parses >512KB form fields, preserves %2B as '+', and overrides query params
    httplib::Request req;
    req.params.emplace("name", "from_query");
    req.params.emplace("only_query", "qval");
    req.headers.emplace("Content-Type", "Application/X-WWW-Form-Urlencoded; charset=UTF-8");
    const std::string huge_val(600000, 'x');
    req.body = "name=a%2Bb+c&huge=" + huge_val;

    request_context ctx = build_request_context(req, true);
    assert(ctx.get_param("name") == "a+b c");
    assert(ctx.get_param("only_query") == "qval");
    assert(ctx.get_param("huge") == huge_val);

    // Multi-threaded concurrent encode_uri/decode_uri
    std::vector<std::thread> threads;
    for (int t = 0; t < 16; ++t) {
        threads.emplace_back([t]() {
            for (int i = 0; i < 200; ++i) {
                std::string src = "thread_" + std::to_string(t) + "_题_" + std::to_string(i);
                assert(decode_uri(encode_uri(src)) == src);
            }
        });
    }
    for (auto& th : threads) th.join();
}

static void TestProblemStreamLoggingNoCoutHijack(const fs::path& workdir)
{
    fs::create_directories(workdir / "data" / "problems");
    const fs::path txt = workdir / "stream_log_batch.txt";
    WriteText(txt,
        "1 1\n"
        "Stream log test question\n"
        "42\n");

    std::ostringstream cout_canary;
    std::streambuf* orig_cout = std::cout.rdbuf(cout_canary.rdbuf());

    std::ostringstream op_log;
    problem_list::convert(txt.string(), "data/problems/", op_log);
    assert(std::cout.rdbuf() == cout_canary.rdbuf());
    assert(cout_canary.str().empty());
    assert(op_log.str().find("Converting problems from") != std::string::npos);
    assert(op_log.str().find("Successfully converted problems") != std::string::npos);

    const fs::path txt_merge = workdir / "stream_log_merge.txt";
    WriteText(txt_merge,
        "2 1\n"
        "Stream log merge question\n"
        "99\n");

    std::ostringstream merge_log;
    problem_list::merge(txt_merge.string(), "data/problems/", merge_log);
    assert(std::cout.rdbuf() == cout_canary.rdbuf());
    assert(cout_canary.str().empty());
    assert(merge_log.str().find("Merging problems from") != std::string::npos);
    assert(merge_log.str().find("Successfully merged problems") != std::string::npos);

    std::cout.rdbuf(orig_cout);
}

static void TestConcurrentRequestContextRouting()
{
    class TestEchoPage : public responder_page
    {
    protected:
        void init() override
        {
            address = "/test/page";
            browser_title = "default";
            page_title = "default";
            is_request_login = true;
            is_index_page = true;
        }
        void generate_page(const request_context& ctx, page_context& page) override
        {
            const std::string guid = ctx.get_param("guid");
            const std::string team = ctx.get_param("team");
            std::this_thread::yield();
            page.browser_title = "BT_" + guid;
            page.page_title = "PT_" + guid;
            page.content = "PAGE_PAYLOAD:" + guid + ":" + team;
        }
    };

    class TestEchoPost : public responder_post_request
    {
    protected:
        void init() override
        {
            address = "/test/post";
            is_request_login = true;
        }
        std::string generate_response(const request_context& ctx) override
        {
            const std::string guid = ctx.get_param("guid");
            const std::string team = ctx.get_param("team");
            const std::string score = ctx.get_param("score");
            std::this_thread::yield();
            return "POST_PAYLOAD:" + guid + ":" + team + ":" + score;
        }
    };

    TestEchoPage echo_page;
    TestEchoPost echo_post;

    httplib::Server svr;
    echo_page.set_handler(svr);
    echo_post.set_handler(svr);

    int port = svr.bind_to_any_port("127.0.0.1");
    std::cout << "[ConcurrentTest] bound port=" << port << std::endl;
    assert(port > 0);

    // Stateless discarding streambuf (no shared mutable buffer) installed before starting
    // server_thread and restored only after all server worker threads are joined.
    class NullStreamBuf : public std::streambuf
    {
    protected:
        int overflow(int ch) override
        {
            return (ch == traits_type::eof()) ? traits_type::not_eof(ch) : ch;
        }
        std::streamsize xsputn(const char*, std::streamsize n) override
        {
            return n;
        }
    };

    const int kWorkers = 8;
    const int kPerWorker = 15; // 120 GET + 120 POST concurrent requests
    std::atomic<int> failures{ 0 };
    std::atomic<int> ready_count{ 0 };
    std::atomic<bool> go{ false };
    std::mutex err_mutex;
    std::vector<std::string> err_samples;

    {
        NullStreamBuf null_buf;
        std::streambuf* orig_cout = std::cout.rdbuf(&null_buf);
        struct CoutRestorer {
            std::streambuf* prev;
            ~CoutRestorer() { std::cout.rdbuf(prev); }
        } restorer{ orig_cout };

        std::thread server_thread([&]() { svr.listen_after_bind(); });
        svr.wait_until_ready();

        // Match httplib's worker pool (8) with keep-alive connections so all workers stay busy
        // concurrently without overflowing Winsock's default listen(backlog=5) on initial connect.
        std::vector<std::thread> clients;
        for (int w = 0; w < kWorkers; ++w)
        {
            clients.emplace_back([&, w]() {
                std::this_thread::sleep_for(std::chrono::milliseconds(w * 10));
                httplib::Client cli("127.0.0.1", port);
                cli.set_keep_alive(true);
                cli.set_connection_timeout(5, 0);
                cli.set_read_timeout(5, 0);
                httplib::Headers hdrs = { { "Cookie", "token=" + GetTestSessionToken() } };

                // Establish connection before barrier so all 8 workers hit handlers concurrently
                httplib::Result warmup(nullptr, httplib::Error::Connection);
                for (int attempt = 0; attempt < 3; ++attempt)
                {
                    warmup = cli.Get("/test/page?guid=warmup&team=0", hdrs);
                    if (warmup && warmup->status == 200)
                        break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                if (!warmup || warmup->status != 200)
                {
                    ++failures;
                    std::lock_guard<std::mutex> lk(err_mutex);
                    if (err_samples.size() < 5)
                    {
                        const int st = warmup ? warmup->status : 0;
                        const std::string preview = warmup ? warmup->body.substr(0, 160) : std::string();
                        err_samples.push_back("warmup GET failed: status=" + std::to_string(st)
                            + " err=" + std::to_string(static_cast<int>(warmup.error()))
                            + " body=" + preview);
                    }
                }

                ready_count.fetch_add(1, std::memory_order_acq_rel);
                while (!go.load(std::memory_order_acquire))
                    std::this_thread::yield();

                for (int k = 0; k < kPerWorker; ++k)
                {
                    const int id = w * kPerWorker + k;
                    const std::string guid = "guid-" + std::to_string(id);
                    const std::string team = "team-" + std::to_string(id % 4);
                    const std::string score = std::to_string(1000 + id);

                    auto r1 = cli.Get(("/test/page?guid=" + guid + "&team=" + team).c_str(), hdrs);
                    if (!r1 || r1->status != 200)
                    {
                        ++failures;
                        std::lock_guard<std::mutex> lk(err_mutex);
                        if (err_samples.size() < 5)
                            err_samples.push_back("GET failed id=" + std::to_string(id) + " err=" + std::to_string(static_cast<int>(r1.error())));
                        continue;
                    }
                    if (r1->body.find("<title>BT_" + guid + "</title>") == std::string::npos ||
                        r1->body.find("PAGE_PAYLOAD:" + guid + ":" + team) == std::string::npos)
                    {
                        ++failures;
                        std::lock_guard<std::mutex> lk(err_mutex);
                        if (err_samples.size() < 5)
                            err_samples.push_back("GET mismatch id=" + std::to_string(id));
                    }

                    auto r2 = cli.Post("/test/post", hdrs,
                        "guid=" + guid + "&team=" + team + "&score=" + score,
                        "application/x-www-form-urlencoded");
                    if (!r2 || r2->status != 200 ||
                        r2->body != ("POST_PAYLOAD:" + guid + ":" + team + ":" + score))
                    {
                        ++failures;
                        std::lock_guard<std::mutex> lk(err_mutex);
                        if (err_samples.size() < 5)
                            err_samples.push_back("POST failed/mismatch id=" + std::to_string(id) + " err=" + std::to_string(static_cast<int>(r2.error())));
                    }
                }
            });
        }
        while (ready_count.load(std::memory_order_acquire) < kWorkers)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        go.store(true, std::memory_order_release);
        for (auto& t : clients) t.join();

        svr.stop();
        server_thread.join();
    }

    std::cout << "[ConcurrentTest] clients joined, server stopped, failures=" << failures.load() << std::endl;

    if (failures.load() > 0)
    {
        for (const auto& msg : err_samples)
            std::cout << "[TestConcurrentRequestContextRouting] " << msg << std::endl;
    }
    assert(failures.load() == 0);
}

static void TestAtomicBackupAndScoresSafety(const fs::path& workdir)
{
    const fs::path bank_dir = workdir / "atomic_bank";
    const fs::path backup_dir = workdir / "atomic_backup";
    fs::create_directories(bank_dir);
    WriteText(bank_dir / "choice_1.json", R"({"id":1,"content":"Q1","answer":"A","options":["A","B","C","D"],"complexity":1})");
    WriteText(bank_dir / "problem_list.json", R"({"choice_problems":[[1,0]],"completion_problems":[],"info_problems":[]})");

    std::ostringstream log;
    assert(backup_problem_bank(bank_dir.string(), backup_dir.string(), log));
    assert(fs::exists(backup_dir / "choice_1.json"));
    assert(fs::exists(backup_dir / "problem_list.json"));

    // Failed backup (e.g. non-existent source) must preserve existing backup intact
    assert(!backup_problem_bank((workdir / "missing_bank").string(), backup_dir.string(), log));
    assert(fs::exists(backup_dir / "choice_1.json"));
    assert(ReadAllText(backup_dir / "choice_1.json").find("\"Q1\"") != std::string::npos);

    // Truncated & corrupt scores.json must default missing/invalid entries to 0 (no silent duplication)
    fs::create_directories(workdir / "data" / "competitions");
    competition c;
    c.guid = "test-scores-safety-guid";
    c.name = "Scores Safety";
    c.description = "Regression";
    c.teams = { { "Alpha", 'A' }, { "Beta", 'B' }, { "Gamma", 'C' } };
    c.team_scores = { 0, 0, 0 };
    c.competition_status = competition::ONGOING;
    c.save();

    const fs::path scores_path = workdir / "data" / "competitions" / c.guid / "scores.json";
    WriteText(scores_path, "42\n");
    competition truncated_loaded;
    truncated_loaded.load(c.guid);
    assert(truncated_loaded.team_scores == std::vector<int>({ 42, 0, 0 }));

    WriteText(scores_path, "10\nbad_entry\n30\n");
    competition corrupt_loaded;
    corrupt_loaded.load(c.guid);
    assert(corrupt_loaded.team_scores == std::vector<int>({ 10, 0, 30 }));

    corrupt_loaded.team_scores = { 5, -1, 12 };
    assert(corrupt_loaded.save_scores());
    assert(!fs::exists(workdir / "data" / "competitions" / c.guid / "scores.json.tmp"));

    competition atomic_reloaded;
    atomic_reloaded.load(c.guid);
    assert(atomic_reloaded.team_scores == std::vector<int>({ 5, -1, 12 }));
}

static void TestCompetitionStateMachineAndErrorPages(const fs::path& workdir)
{
    fs::create_directories(workdir / "data" / "problems");
    fs::create_directories(workdir / "data" / "competitions");

    const std::string bankTxt =
        "1 0\nChoice 1\nA\nB\nC\nD\nA\n\n"
        "1 0\nChoice 2\nA\nB\nC\nD\nB\n\n"
        "1 0\nChoice 3\nA\nB\nC\nD\nC\n\n"
        "1 0\nChoice 4\nA\nB\nC\nD\nD\n";
    WriteText(workdir / "sm_bank.txt", bankTxt);
    problem_list::convert((workdir / "sm_bank.txt").string(), "data/problems/");

    pl.choice_problems.clear();
    pl.completion_problems.clear();
    pl.info_problems.clear();
    pl.load("data/problems/problem_list.json");
    pl_unused = pl;
    pl_unused.remove_used();
    assert(problem_list::count_unused(pl.choice_problems) == 4);

    new_competition_handler nch;
    competition_detail_page cdp;
    competition_edit_page cep;
    competition_edit_handler ceh;
    competition_delete_handler cdh;
    competition_display_page cdp2;
    competition_display_scores_handler cdsh;
    competition_display_problem_handler cdph;
    competition_enddisplay_handler cdedh;
    competition_start_handler csh;
    competition_pause_handler cph;
    competition_resume_handler crh;
    competition_finish_handler cfh;
    competition_copy_handler cch;

    httplib::Server svr;
    nch.set_handler(svr);
    cdp.set_handler(svr);
    cep.set_handler(svr);
    ceh.set_handler(svr);
    cdh.set_handler(svr);
    cdp2.set_handler(svr);
    cdsh.set_handler(svr);
    cdph.set_handler(svr);
    cdedh.set_handler(svr);
    csh.set_handler(svr);
    cph.set_handler(svr);
    crh.set_handler(svr);
    cfh.set_handler(svr);
    cch.set_handler(svr);

    int port = svr.bind_to_any_port("127.0.0.1");
    assert(port > 0);

    std::ostringstream audit_capture;
    std::streambuf* prev_cout = std::cout.rdbuf(audit_capture.rdbuf());
    struct CoutRestorer {
        std::streambuf* prev;
        ~CoutRestorer() { std::cout.rdbuf(prev); }
    } restorer{ prev_cout };

    std::thread server_thread([&]() { svr.listen_after_bind(); });
    svr.wait_until_ready();

    httplib::Client cli("127.0.0.1", port);
    httplib::Headers hdrs = { { "Cookie", "token=" + GetTestSessionToken() } };

    // #8: Error pages return informative HTML + proper status codes instead of blank pages
    auto rNotExistDetail = cli.Get("/main/competition/detail?guid=not-exist", hdrs);
    assert(rNotExistDetail && rNotExistDetail->status == 404);
    assert(rNotExistDetail->body.find("比赛不存在") != std::string::npos);

    auto rTraversalDetail = cli.Get("/main/competition/detail?guid=../../problems", hdrs);
    assert(rTraversalDetail && rTraversalDetail->status == 400);
    assert(rTraversalDetail->body.find("无效的比赛 ID") != std::string::npos);

    auto rNotExistEdit = cli.Get("/main/competition/edit?guid=not-exist", hdrs);
    assert(rNotExistEdit && rNotExistEdit->status == 404);
    assert(rNotExistEdit->body.find("比赛不存在") != std::string::npos);

    auto rBadNew = cli.Post("/main/competition/new", hdrs,
        "name=Bad&description=D&choiceCount=abc&completionCount=0&infoCount=0&teamName1=A&teamName2=B",
        "application/x-www-form-urlencoded");
    assert(rBadNew && rBadNew->status == 200);
    assert(rBadNew->body.find("创建比赛失败") != std::string::npos);

    auto rBadEditPost = cli.Post("/main/competition/edit?guid=not-exist", hdrs,
        "name=Bad&description=D&choiceCount=1&completionCount=0&infoCount=0&teamName1=A&teamName2=B",
        "application/x-www-form-urlencoded");
    assert(rBadEditPost && rBadEditPost->status == 200);
    assert(rBadEditPost->body.find("比赛不存在") != std::string::npos);

    // Create a valid competition
    auto rCreate = cli.Post("/main/competition/new", hdrs,
        "name=SMTest&description=Desc&choiceCount=3&completionCount=0&infoCount=0&teamName1=Alpha&teamName2=Beta",
        "application/x-www-form-urlencoded");
    assert(rCreate && rCreate->status == 200);
    const std::string marker = "guid=";
    size_t pos = rCreate->body.find(marker);
    assert(pos != std::string::npos);
    size_t end_pos = rCreate->body.find('"', pos + marker.size());
    assert(end_pos != std::string::npos);
    const std::string guid1 = rCreate->body.substr(pos + marker.size(), end_pos - (pos + marker.size()));

    // #4: GET /display on NOT_STARTED must NOT start it
    auto rDisplayNotStarted = cli.Get(("/main/competition/display?guid=" + guid1).c_str(), hdrs);
    assert(rDisplayNotStarted && rDisplayNotStarted->status == 409);
    {
        competition check_c;
        check_c.load(guid1);
        assert(check_c.competition_status == competition::NOT_STARTED);
    }

    // Explicit start -> ONGOING
    auto rStart = cli.Post(("/main/competition/display/start?guid=" + guid1).c_str(), hdrs, "", "application/x-www-form-urlencoded");
    {
        auto j = ParseJsonApiResponse(rStart);
        assert(rStart->status == 200 && j["ok"] == true && j["data"]["status"] == "ONGOING");
    }
    auto rDisplayOngoing = cli.Get(("/main/competition/display?guid=" + guid1).c_str(), hdrs);
    assert(rDisplayOngoing && rDisplayOngoing->status == 200);

    // #8: GET /edit while ONGOING returns 409 error page
    auto rEditOngoing = cli.Get(("/main/competition/edit?guid=" + guid1).c_str(), hdrs);
    assert(rEditOngoing && rEditOngoing->status == 409);
    assert(rEditOngoing->body.find("当前状态不允许编辑") != std::string::npos);

    // #5: Score & draw bounds validation
    auto rScoreBadTeam = cli.Post(("/main/competition/display/scores?guid=" + guid1 + "&team=99&score=10").c_str(), hdrs, "", "application/x-www-form-urlencoded");
    assert(rScoreBadTeam->status == 400 && ParseJsonApiResponse(rScoreBadTeam)["ok"] == false);
    auto rScoreBadStr = cli.Post(("/main/competition/display/scores?guid=" + guid1 + "&team=abc&score=10").c_str(), hdrs, "", "application/x-www-form-urlencoded");
    assert(rScoreBadStr->status == 400 && ParseJsonApiResponse(rScoreBadStr)["ok"] == false);
    auto rScoreOverflow = cli.Post(("/main/competition/display/scores?guid=" + guid1 + "&team=0&score=1000000000").c_str(), hdrs, "", "application/x-www-form-urlencoded");
    assert(rScoreOverflow->status == 400 && ParseJsonApiResponse(rScoreOverflow)["ok"] == false);
    auto rScoreSci = cli.Post(("/main/competition/display/scores?guid=" + guid1 + "&team=0&score=1e9").c_str(), hdrs, "", "application/x-www-form-urlencoded");
    assert(rScoreSci->status == 400 && ParseJsonApiResponse(rScoreSci)["ok"] == false);
    auto rScoreOk = cli.Post(("/main/competition/display/scores?guid=" + guid1 + "&team=0&score=5").c_str(), hdrs, "", "application/x-www-form-urlencoded");
    {
        auto j = ParseJsonApiResponse(rScoreOk);
        assert(rScoreOk->status == 200 && j["ok"] == true && j["data"]["team"] == 0 && j["data"]["score"] == 5);
    }
    {
        competition check_c;
        check_c.load(guid1);
        assert(check_c.team_scores[0] == 5);
        assert(check_c.team_scores[1] == 0);
    }

    auto rBadType = cli.Post(("/main/competition/display/problem?guid=" + guid1 + "&type=9").c_str(), hdrs, "", "application/x-www-form-urlencoded");
    {
        auto j = ParseJsonApiResponse(rBadType);
        assert(rBadType->status == 400 && j["ok"] == false && j["error"] == "invalid type");
    }
    auto rBadComp = cli.Post(("/main/competition/display/problem?guid=" + guid1 + "&type=0&complexity=9").c_str(), hdrs, "", "application/x-www-form-urlencoded");
    {
        auto j = ParseJsonApiResponse(rBadComp);
        assert(rBadComp->status == 400 && j["ok"] == false && j["error"] == "invalid complexity");
    }

    // The current display is text-only. Even an unfiltered pool must not
    // return an empty stem, an image-only option, or an audio-dependent card.
    {
        problem_list original, pool;
        {
            std::lock_guard guard(problem_bank_mutex);
            original = pl;
            pool = pl_unused;
            auto& choices = pl.choice_problems;
            REQUIRE(choices.size() == 4);
            choices[0].first.content.clear();
            choices[0].first.meta.media.image = std::string(64, 'a') + ".png";
            choices[1].first.options[0].clear();
            choices[1].first.meta.media.images[0] = std::string(64, 'b') + ".jpg";
            choices[2].first.meta.media.audio = std::string(64, 'c') + ".mp3";
            choices[3].first.meta.status = "draft";
            pl_unused = pl;
            REQUIRE(problem_list::count_unused(choices) == 0);
            REQUIRE(bank_ops::choose_round_complexity(pl, 0, 1) == 0);
        }
        auto blocked = cli.Post("/main/competition/display/problem?guid=" + guid1 + "&type=0",
            hdrs, "", "application/x-www-form-urlencoded");
        REQUIRE(blocked && blocked->status == 409);
        REQUIRE(ParseJsonApiResponse(blocked)["error"] == "no unused choice problems");
        std::lock_guard guard(problem_bank_mutex);
        pl = original;
        pl_unused = pool;
    }

    // Draw 3 choice problems for #6
    for (int k = 0; k < 3; ++k)
    {
        auto rDraw = cli.Post(("/main/competition/display/problem?guid=" + guid1 + "&type=0").c_str(), hdrs, "", "application/x-www-form-urlencoded");
        auto j = ParseJsonApiResponse(rDraw);
        assert(rDraw->status == 200 && j["ok"] == true && j["data"]["html"].get<std::string>().find("problemMeta") != std::string::npos);
    }
    assert(problem_list::count_unused(pl.choice_problems) == 1);
    assert(pl_unused.choice_problems.size() == 1);

    // #4: Pause -> repeated GET /display keeps PAUSED
    auto rPause = cli.Post(("/main/competition/display/pause?guid=" + guid1).c_str(), hdrs, "", "application/x-www-form-urlencoded");
    assert(rPause->status == 200 && ParseJsonApiResponse(rPause)["ok"] == true);
    for (int k = 0; k < 3; ++k)
    {
        auto rDisplayPaused = cli.Get(("/main/competition/display?guid=" + guid1).c_str(), hdrs);
        assert(rDisplayPaused && rDisplayPaused->status == 409);
        competition check_c;
        check_c.load(guid1);
        assert(check_c.competition_status == competition::PAUSED);
    }

    // Finish -> GET /display keeps FINISHED -> resume to PAUSED and ONGOING
    auto rFinish = cli.Post(("/main/competition/display/finish?guid=" + guid1).c_str(), hdrs, "", "application/x-www-form-urlencoded");
    assert(rFinish->status == 200 && ParseJsonApiResponse(rFinish)["ok"] == true);
    auto rDisplayFinished = cli.Get(("/main/competition/display?guid=" + guid1).c_str(), hdrs);
    assert(rDisplayFinished && rDisplayFinished->status == 409);

    auto rRestorePaused = cli.Post(("/main/competition/display/resume?guid=" + guid1 + "&target=paused").c_str(), hdrs, "", "application/x-www-form-urlencoded");
    assert(rRestorePaused->status == 200 && ParseJsonApiResponse(rRestorePaused)["ok"] == true);
    {
        competition check_c;
        check_c.load(guid1);
        assert(check_c.competition_status == competition::PAUSED);
    }
    auto rRestoreOngoing = cli.Post(("/main/competition/display/resume?guid=" + guid1 + "&target=ongoing").c_str(), hdrs, "", "application/x-www-form-urlencoded");
    assert(rRestoreOngoing->status == 200 && ParseJsonApiResponse(rRestoreOngoing)["ok"] == true);
    auto rEndFinish = cli.Post(("/main/competition/display/enddisplay?guid=" + guid1 + "&action=1").c_str(), hdrs, "", "application/x-www-form-urlencoded");
    assert(rEndFinish->status == 200 && ParseJsonApiResponse(rEndFinish)["ok"] == true);

    // Copy finished competition
    auto rCopy = cli.Post(("/main/competition/copy?guid=" + guid1).c_str(), hdrs, "", "application/x-www-form-urlencoded");
    std::string guid2;
    {
        auto j = ParseJsonApiResponse(rCopy);
        assert(rCopy->status == 200 && j["ok"] == true);
        guid2 = j["data"]["guid"].get<std::string>();
    }
    {
        competition copied_c;
        copied_c.load(guid2);
        assert(copied_c.competition_status == competition::NOT_STARTED);
        assert(copied_c.teams.size() == 2);
        assert(copied_c.problems.choice_problems.empty());
    }

    // #6: Delete guid1 with return_problems=1 (default) restores 3 used problems
    auto rDelReturn = cli.Post(("/main/competition/delete?guid=" + guid1).c_str(), hdrs, "", "application/x-www-form-urlencoded");
    {
        auto j = ParseJsonApiResponse(rDelReturn);
        assert(rDelReturn->status == 200 && j["ok"] == true && j["data"]["restored_count"] == 3);
    }
    assert(problem_list::count_unused(pl.choice_problems) == 4);
    assert(pl_unused.choice_problems.size() == 4);

    // Reload from disk to verify persistence of returned flags
    problem_list reloaded_pl;
    reloaded_pl.load("data/problems/problem_list.json");
    assert(problem_list::count_unused(reloaded_pl.choice_problems) == 4);

    // Start guid2, draw 2 problems, finish, delete with return_problems=0 -> keeps used flags
    auto rStart2 = cli.Post(("/main/competition/display/start?guid=" + guid2).c_str(), hdrs, "", "application/x-www-form-urlencoded");
    assert(rStart2->status == 200 && ParseJsonApiResponse(rStart2)["ok"] == true);
    for (int k = 0; k < 2; ++k)
    {
        auto rDraw2 = cli.Post(("/main/competition/display/problem?guid=" + guid2 + "&type=0").c_str(), hdrs, "", "application/x-www-form-urlencoded");
        auto j = ParseJsonApiResponse(rDraw2);
        assert(rDraw2->status == 200 && j["ok"] == true && j["data"]["html"].get<std::string>().find("problemMeta") != std::string::npos);
    }
    assert(problem_list::count_unused(pl.choice_problems) == 2);
    auto rFinish2 = cli.Post(("/main/competition/display/finish?guid=" + guid2).c_str(), hdrs, "", "application/x-www-form-urlencoded");
    assert(rFinish2->status == 200 && ParseJsonApiResponse(rFinish2)["ok"] == true);
    auto rDelKeep = cli.Post(("/main/competition/delete?guid=" + guid2 + "&return_problems=0").c_str(), hdrs, "", "application/x-www-form-urlencoded");
    {
        auto j = ParseJsonApiResponse(rDelKeep);
        assert(rDelKeep->status == 200 && j["ok"] == true && j["data"]["restored_count"] == 0);
    }
    assert(problem_list::count_unused(pl.choice_problems) == 2);
    assert(pl_unused.choice_problems.size() == 2);

    svr.stop();
    server_thread.join();

    const std::string logs = audit_capture.str();
    assert(logs.find("Competition status changed:") != std::string::npos);
    assert(logs.find("Rejected") != std::string::npos || logs.find("[WARN]") != std::string::npos);
    assert(logs.find("Deleted competition:") != std::string::npos);
}

class DirectoryListDenyGuard
{
public:
    explicit DirectoryListDenyGuard(const fs::path& dir)
        : path_buf_(dir.wstring())
    {
        SID_IDENTIFIER_AUTHORITY world_auth = SECURITY_WORLD_SID_AUTHORITY;
        const BOOL sid_ok = AllocateAndInitializeSid(&world_auth, 1, SECURITY_WORLD_RID,
            0, 0, 0, 0, 0, 0, 0, &everyone_sid_);
        assert(sid_ok);

        DWORD rc = GetNamedSecurityInfoW(
            path_buf_.data(),
            SE_FILE_OBJECT,
            DACL_SECURITY_INFORMATION,
            nullptr, nullptr, &orig_dacl_, nullptr, &orig_sd_);
        assert(rc == ERROR_SUCCESS);

        EXPLICIT_ACCESS_W ea{};
        ea.grfAccessPermissions = FILE_LIST_DIRECTORY;
        ea.grfAccessMode = DENY_ACCESS;
        ea.grfInheritance = NO_INHERITANCE;
        ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        ea.Trustee.ptstrName = static_cast<LPWSTR>(everyone_sid_);

        rc = SetEntriesInAclW(1, &ea, orig_dacl_, &new_dacl_);
        assert(rc == ERROR_SUCCESS);

        rc = SetNamedSecurityInfoW(
            path_buf_.data(),
            SE_FILE_OBJECT,
            DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
            nullptr, nullptr, new_dacl_, nullptr);
        assert(rc == ERROR_SUCCESS);
        applied_ = true;
    }

    ~DirectoryListDenyGuard()
    {
        restore();
    }

    DirectoryListDenyGuard(const DirectoryListDenyGuard&) = delete;
    DirectoryListDenyGuard& operator=(const DirectoryListDenyGuard&) = delete;

    void restore()
    {
        if (applied_)
        {
            SetNamedSecurityInfoW(
                path_buf_.data(),
                SE_FILE_OBJECT,
                DACL_SECURITY_INFORMATION | UNPROTECTED_DACL_SECURITY_INFORMATION,
                nullptr, nullptr, orig_dacl_, nullptr);
            applied_ = false;
        }
        if (new_dacl_)
        {
            LocalFree(new_dacl_);
            new_dacl_ = nullptr;
        }
        if (orig_sd_)
        {
            LocalFree(orig_sd_);
            orig_sd_ = nullptr;
            orig_dacl_ = nullptr;
        }
        if (everyone_sid_)
        {
            FreeSid(everyone_sid_);
            everyone_sid_ = nullptr;
        }
    }

private:
    std::wstring path_buf_;
    PSID everyone_sid_ = nullptr;
    PSECURITY_DESCRIPTOR orig_sd_ = nullptr;
    PACL orig_dacl_ = nullptr;
    PACL new_dacl_ = nullptr;
    bool applied_ = false;
};

static void TestBackupMidTraversalFailurePreservesPrevious(const fs::path& workdir)
{
    const fs::path bank_dir = workdir / "traversal_bank";
    const fs::path locked_subdir = bank_dir / "z_locked_subdir";
    const fs::path backup_dir = workdir / "traversal_backup";
    fs::create_directories(locked_subdir);

    WriteText(bank_dir / "choice_1.json",
        R"({"id":1,"content":"OLD_Q1","answer":"A","options":["A","B","C","D"],"complexity":1})");
    WriteText(bank_dir / "problem_list.json",
        R"({"choice_problems":[[1,0],[2,0]],"completion_problems":[],"info_problems":[]})");
    WriteText(locked_subdir / "choice_2.json",
        R"({"id":2,"content":"OLD_Q2","answer":"B","options":["A","B","C","D"],"complexity":2})");

    std::ostringstream log;
    const bool initial_ok = backup_problem_bank(bank_dir.string(), backup_dir.string(), log);
    assert(initial_ok);
    assert(ReadAllText(backup_dir / "choice_1.json").find("\"OLD_Q1\"") != std::string::npos);
    assert(ReadAllText(backup_dir / "z_locked_subdir" / "choice_2.json").find("\"OLD_Q2\"") != std::string::npos);

    // Update source files and deny directory listing on z_locked_subdir so copy succeeds
    // on top-level files (including problem_list.json) before increment() fails mid-traversal.
    WriteText(bank_dir / "choice_1.json",
        R"({"id":1,"content":"NEW_Q1","answer":"A","options":["A","B","C","D"],"complexity":1})");
    WriteText(locked_subdir / "choice_2.json",
        R"({"id":2,"content":"NEW_Q2","answer":"B","options":["A","B","C","D"],"complexity":2})");

    {
        DirectoryListDenyGuard sub_deny(locked_subdir);
        std::error_code probe_ec;
        fs::recursive_directory_iterator probe_it(locked_subdir, probe_ec);
        assert(probe_ec);

        const bool mid_fail_ok = backup_problem_bank(bank_dir.string(), backup_dir.string(), log);
        assert(!mid_fail_ok);
        assert(!fs::exists(workdir / "traversal_backup_tmp"));
        assert(!fs::exists(workdir / "traversal_backup_old"));
        assert(ReadAllText(backup_dir / "choice_1.json").find("\"OLD_Q1\"") != std::string::npos);
        assert(ReadAllText(backup_dir / "z_locked_subdir" / "choice_2.json").find("\"OLD_Q2\"") != std::string::npos);
    }

    // Constructor failure when source root itself cannot be enumerated must also preserve old backup.
    {
        DirectoryListDenyGuard root_deny(bank_dir);
        std::error_code probe_ec;
        fs::recursive_directory_iterator probe_it(bank_dir, probe_ec);
        assert(probe_ec);

        const bool root_fail_ok = backup_problem_bank(bank_dir.string(), backup_dir.string(), log);
        assert(!root_fail_ok);
        assert(!fs::exists(workdir / "traversal_backup_tmp"));
        assert(!fs::exists(workdir / "traversal_backup_old"));
        assert(ReadAllText(backup_dir / "choice_1.json").find("\"OLD_Q1\"") != std::string::npos);
        assert(ReadAllText(backup_dir / "z_locked_subdir" / "choice_2.json").find("\"OLD_Q2\"") != std::string::npos);
    }

    // Retry after restoring permissions succeeds and promotes the updated backup.
    const bool retry_ok = backup_problem_bank(bank_dir.string(), backup_dir.string(), log);
    assert(retry_ok);
    assert(ReadAllText(backup_dir / "choice_1.json").find("\"NEW_Q1\"") != std::string::npos);
    assert(ReadAllText(backup_dir / "z_locked_subdir" / "choice_2.json").find("\"NEW_Q2\"") != std::string::npos);
}

static void TestDeleteReturnProblemsWriteFailureAndRetry(const fs::path& workdir)
{
    const fs::path case_dir = workdir / "delete_return_fail";
    fs::create_directories(case_dir / "data" / "problems");
    fs::create_directories(case_dir / "data" / "competitions");

    struct CwdGuard {
        fs::path prev;
        ~CwdGuard() {
            std::error_code ec;
            fs::current_path(prev, ec);
        }
    } cwd_guard{ fs::current_path() };
    fs::current_path(case_dir);

    const std::string bankTxt =
        "1 0\nReturn Test 1\nA\nB\nC\nD\nA\n\n"
        "1 0\nReturn Test 2\nA\nB\nC\nD\nB\n";
    WriteText(case_dir / "bank.txt", bankTxt);
    problem_list::convert((case_dir / "bank.txt").string(), "data/problems/");

    pl.choice_problems.clear();
    pl.completion_problems.clear();
    pl.info_problems.clear();
    pl.load("data/problems/problem_list.json");
    pl_unused = pl;
    pl_unused.remove_used();
    assert(problem_list::count_unused(pl.choice_problems) == 2);

    new_competition_handler nch;
    competition_start_handler csh;
    competition_display_problem_handler cdph;
    competition_finish_handler cfh;
    competition_delete_handler cdh;

    httplib::Server svr;
    nch.set_handler(svr);
    csh.set_handler(svr);
    cdph.set_handler(svr);
    cfh.set_handler(svr);
    cdh.set_handler(svr);

    int port = svr.bind_to_any_port("127.0.0.1");
    assert(port > 0);

    std::ostringstream log_capture;
    std::streambuf* prev_cout = std::cout.rdbuf(log_capture.rdbuf());
    struct CoutRestorer {
        std::streambuf* prev;
        ~CoutRestorer() { std::cout.rdbuf(prev); }
    } cout_restorer{ prev_cout };

    std::thread server_thread([&]() { svr.listen_after_bind(); });
    svr.wait_until_ready();

    httplib::Client cli("127.0.0.1", port);
    httplib::Headers hdrs = { { "Cookie", "token=" + GetTestSessionToken() } };

    auto rCreate = cli.Post("/main/competition/new", hdrs,
        "name=ReturnFailTest&description=Desc&choiceCount=2&completionCount=0&infoCount=0&teamName1=Alpha&teamName2=Beta",
        "application/x-www-form-urlencoded");
    assert(rCreate && rCreate->status == 200);
    const std::string marker = "guid=";
    size_t pos = rCreate->body.find(marker);
    assert(pos != std::string::npos);
    size_t end_pos = rCreate->body.find('"', pos + marker.size());
    assert(end_pos != std::string::npos);
    const std::string guid = rCreate->body.substr(pos + marker.size(), end_pos - (pos + marker.size()));

    auto rStart = cli.Post(("/main/competition/display/start?guid=" + guid).c_str(), hdrs, "", "application/x-www-form-urlencoded");
    assert(rStart->status == 200 && ParseJsonApiResponse(rStart)["ok"] == true);
    for (int k = 0; k < 2; ++k)
    {
        auto rDraw = cli.Post(("/main/competition/display/problem?guid=" + guid + "&type=0").c_str(), hdrs, "", "application/x-www-form-urlencoded");
        auto j = ParseJsonApiResponse(rDraw);
        assert(rDraw->status == 200 && j["ok"] == true && j["data"]["html"].get<std::string>().find("problemMeta") != std::string::npos);
    }
    assert(problem_list::count_unused(pl.choice_problems) == 0);
    assert(pl_unused.choice_problems.empty());

    auto rFinish = cli.Post(("/main/competition/display/finish?guid=" + guid).c_str(), hdrs, "", "application/x-www-form-urlencoded");
    assert(rFinish->status == 200 && ParseJsonApiResponse(rFinish)["ok"] == true);

    const fs::path pl_path = case_dir / "data" / "problems" / "problem_list.json";
    const fs::path pl_tmp = case_dir / "data" / "problems" / "problem_list.json.tmp";
    struct ReadOnlyAttrGuard {
        fs::path target;
        bool active = false;
        void lock() {
            const BOOL ok = SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_READONLY);
            assert(ok);
            active = true;
        }
        void unlock() {
            if (active) {
                SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_NORMAL);
                active = false;
            }
        }
        ~ReadOnlyAttrGuard() { unlock(); }
    } ro_guard{ pl_path };

    // Force atomic index replacement to fail while deleting with return_problems=1.
    ro_guard.lock();
    auto rDelFail = cli.Post(("/main/competition/delete?guid=" + guid).c_str(), hdrs, "", "application/x-www-form-urlencoded");
    {
        auto j = ParseJsonApiResponse(rDelFail);
        assert(rDelFail->status == 500 && j["ok"] == false && j["error"] == "failed to return problems");
    }
    assert(!fs::exists(pl_tmp));

    // In-memory pools, on-disk index, and competition data must all remain unchanged.
    assert(problem_list::count_unused(pl.choice_problems) == 0);
    assert(pl_unused.choice_problems.empty());
    assert(fs::exists(case_dir / "data" / "competitions" / guid / "competition.json"));
    {
        problem_list disk_after_fail;
        disk_after_fail.load("data/problems/problem_list.json");
        assert(problem_list::count_unused(disk_after_fail.choice_problems) == 0);
    }

    // Restore write permission and retry delete; both memory and disk must now restore used flags.
    ro_guard.unlock();
    auto rDelRetry = cli.Post(("/main/competition/delete?guid=" + guid).c_str(), hdrs, "", "application/x-www-form-urlencoded");
    {
        auto j = ParseJsonApiResponse(rDelRetry);
        assert(rDelRetry->status == 200 && j["ok"] == true && j["data"]["restored_count"] == 2);
    }
    assert(problem_list::count_unused(pl.choice_problems) == 2);
    assert(pl_unused.choice_problems.size() == 2);
    assert(!fs::exists(case_dir / "data" / "competitions" / guid));
    {
        problem_list disk_after_retry;
        disk_after_retry.load("data/problems/problem_list.json");
        assert(problem_list::count_unused(disk_after_retry.choice_problems) == 2);
    }

    svr.stop();
    server_thread.join();

    assert(log_capture.str().find("Failed to return problems to bank") != std::string::npos);
}

static std::string EncodeFormComponent(const std::string& s)
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s)
    {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
            || c == '-' || c == '_' || c == '.' || c == '~')
        {
            out.push_back(static_cast<char>(c));
        }
        else
        {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0F]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

static void TestAtomicProblemBankPublishAndFailures(const fs::path& workdir)
{
    const fs::path case_dir = workdir / "atomic_bank_publish";
    fs::create_directories(case_dir / "data" / "problems");

    struct CwdGuard {
        fs::path prev;
        ~CwdGuard() {
            std::error_code ec;
            fs::current_path(prev, ec);
        }
    } cwd_guard{ fs::current_path() };
    fs::current_path(case_dir);

    const fs::path initial_txt = case_dir / "initial.txt";
    WriteText(initial_txt,
        "1 0\nOLD_CHOICE\nA\nB\nC\nD\nA\n\n"
        "2 1\nOLD_COMP\n42\n\n"
        "3 2\nOLD_INFO\nC1\nC2\nC3\nC4\nANS\n");
    std::ostringstream log;
    assert(problem_list::convert(initial_txt.string(), "data/problems/", log));

    auto assert_old_bank_intact = [&]() {
        assert(!fs::exists(case_dir / "data" / "problems_tmp"));
        assert(!fs::exists(case_dir / "data" / "problems_old"));
        problem_list check;
        check.load("data/problems/problem_list.json", log);
        assert(check.choice_problems.size() == 1 && check.choice_problems[0].first.content == "OLD_CHOICE");
        assert(check.completion_problems.size() == 1 && check.completion_problems[0].first.content == "OLD_COMP");
        assert(check.info_problems.size() == 1 && check.info_problems[0].first.content == "OLD_INFO");
    };
    assert_old_bank_intact();

    // 1) Unknown type mid-file must fail convert without deleting existing data/problems/
    const fs::path bad_txt = case_dir / "bad_type.txt";
    WriteText(bad_txt,
        "1 0\nSHOULD_NOT_REPLACE\nA\nB\nC\nD\nA\n\n"
        "1 99\nINVALID_TYPE\n");
    assert(!problem_list::convert(bad_txt.string(), "data/problems/", log));
    assert_old_bank_intact();

    // 2) Corrupt existing problem_list.json must abort merge safely without overwriting bank
    const fs::path idx_path = case_dir / "data" / "problems" / "problem_list.json";
    const std::string saved_idx = ReadAllText(idx_path);
    const fs::path merge_txt = case_dir / "merge_add.txt";
    WriteText(merge_txt, "1 1\nNEW_COMP\n99\n");
    WriteText(idx_path, "{not-valid-json");
    assert(!problem_list::merge(merge_txt.string(), "data/problems/", log));
    WriteText(idx_path, saved_idx);
    assert_old_bank_intact();

    // 3) Sharing-locked blocker inside data/problems_tmp prevents staging and preserves live bank
    const fs::path tmp_dir = case_dir / "data" / "problems_tmp";
    const fs::path blocker = tmp_dir / "blocker.txt";
    fs::create_directories(tmp_dir);
    WriteText(blocker, "locked");
    HANDLE hTmpBlocker = CreateFileW(
        blocker.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    assert(hTmpBlocker != INVALID_HANDLE_VALUE);
    const fs::path new_txt = case_dir / "new.txt";
    WriteText(new_txt, "1 0\nNEW_CHOICE\nA1\nB1\nC1\nD1\nB\n");
    assert(!problem_list::convert(new_txt.string(), "data/problems/", log));
    CloseHandle(hTmpBlocker);
    fs::remove_all(tmp_dir);
    assert_old_bank_intact();

    // 4) Active file handle without FILE_SHARE_DELETE inside data/problems blocks directory swap cleanly
    {
        const fs::path locked_file = case_dir / "data" / "problems" / "choice_1.json";
        HANDLE hLock = CreateFileW(locked_file.c_str(), GENERIC_READ, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        assert(hLock != INVALID_HANDLE_VALUE);
        const bool swap_blocked_ok = problem_list::convert(new_txt.string(), "data/problems/", log);
        CloseHandle(hLock);
        assert(!swap_blocked_ok);
        assert_old_bank_intact();
    }

    // 5) Once unblocked, convert replaces the bank atomically and index matches files
    assert(problem_list::convert(new_txt.string(), "data/problems/", log));
    assert(!fs::exists(case_dir / "data" / "problems_tmp"));
    assert(!fs::exists(case_dir / "data" / "problems_old"));
    {
        problem_list check;
        check.load("data/problems/problem_list.json", log);
        assert(check.choice_problems.size() == 1 && check.choice_problems[0].first.content == "NEW_CHOICE");
        assert(check.completion_problems.empty());
        assert(check.info_problems.empty());
    }
    assert(!fs::exists(case_dir / "data" / "problems" / "completion_1.json"));
    assert(!fs::exists(case_dir / "data" / "problems" / "info_1.json"));
}

static void TestHtmlEscapingAndMalformedJsonSafety(const fs::path& workdir)
{
    assert(html_escape("<script>\"'&") == "&lt;script&gt;&quot;&#39;&amp;");

    const fs::path case_dir = workdir / "xss_and_json_safety";
    fs::create_directories(case_dir / "data" / "problems");
    fs::create_directories(case_dir / "data" / "competitions" / "bad-teams-guid");

    struct CwdGuard {
        fs::path prev;
        ~CwdGuard() {
            std::error_code ec;
            fs::current_path(prev, ec);
        }
    } cwd_guard{ fs::current_path() };
    fs::current_path(case_dir);

    // 1) Malformed problem & competition JSON arrays must not throw json::type_error,
    //    and choice entries with <4 valid options fail integrity checks instead of loading partial options.
    {
        WriteText(case_dir / "data" / "problems" / "problem_list.json",
            R"({"choice_problems":[["bad_id",0],[1,0]],"completion_problems":"not-array","info_problems":[[1]]})");
        WriteText(case_dir / "data" / "problems" / "choice_1.json",
            R"({"id":1,"content":"Safe Q","answer":"A","options":[123,null,"OptC"],"complexity":2})");
        std::ostringstream log;
        problem_list malformed_pl;
        assert(!malformed_pl.load("data/problems/problem_list.json", log));
        assert(!malformed_pl.integrity_ok);
        assert(malformed_pl.choice_problems.empty());
        assert(malformed_pl.completion_problems.empty());
        assert(malformed_pl.info_problems.empty());

        WriteText(case_dir / "data" / "competitions" / "bad-teams-guid" / "competition.json",
            R"({"name":"BadTeams","description":"D","teams":[["OnlyName"],["GoodTeam",65]],"competition_status":0,"choice_count":1,"completion_count":0,"info_count":0})");
        competition bad_comp;
        bad_comp.load("bad-teams-guid");
        assert(bad_comp.teams.size() == 1);
        assert(bad_comp.teams[0].first == "GoodTeam");
        assert(bad_comp.teams[0].second == 'A');
    }

    // 2) End-to-end HTTP HTML/JS escaping across main, problems, detail, edit, display, and draw
    const fs::path bank_txt = case_dir / "xss_bank.txt";
    WriteText(bank_txt,
        "1 0\n"
        "Stem <img src=x onerror=alert(1)> & \"Q\"\n"
        "OptA <script>1</script>\n"
        "OptB\n"
        "OptC\n"
        "OptD\n"
        "A\n\n"
        "1 1\n"
        "CompStem <img src=x onerror=alert(2)>\n"
        "A & <B>\n");
    assert(problem_list::convert(bank_txt.string(), "data/problems/"));

    pl.choice_problems.clear();
    pl.completion_problems.clear();
    pl.info_problems.clear();
    pl.load("data/problems/problem_list.json");
    pl_unused = pl;
    pl_unused.remove_used();

    main_page mp;
    problem_manage_handler pmh;
    new_competition_handler nch;
    competition_detail_page cdp;
    competition_edit_page cep;
    competition_start_handler csh;
    competition_display_page cdp2;
    competition_display_problem_handler cdph;

    httplib::Server svr;
    mp.set_handler(svr);
    pmh.set_handler(svr);
    nch.set_handler(svr);
    cdp.set_handler(svr);
    cep.set_handler(svr);
    csh.set_handler(svr);
    cdp2.set_handler(svr);
    cdph.set_handler(svr);

    int port = svr.bind_to_any_port("127.0.0.1");
    assert(port > 0);
    std::thread server_thread([&]() { svr.listen_after_bind(); });
    svr.wait_until_ready();

    httplib::Client cli("127.0.0.1", port);
    httplib::Headers hdrs = { { "Cookie", "token=" + GetTestSessionToken() } };

    const std::string comp_name = "Match</script><img src=x onerror=alert(1)>&\"Test\"";
    const std::string comp_desc = "Desc<script>alert(2)</script>";
    const std::string team1 = "Team<img src=x onerror=alert(3)>";
    const std::string team2 = "Team\"\\</script>Two";

    const std::string body =
        "name=" + EncodeFormComponent(comp_name) +
        "&description=" + EncodeFormComponent(comp_desc) +
        "&choiceCount=1&completionCount=1&infoCount=0" +
        "&teamName1=" + EncodeFormComponent(team1) +
        "&teamName2=" + EncodeFormComponent(team2);

    auto rCreate = cli.Post("/main/competition/new", hdrs, body, "application/x-www-form-urlencoded");
    assert(rCreate && rCreate->status == 200);
    const std::string marker = "guid=";
    size_t pos = rCreate->body.find(marker);
    assert(pos != std::string::npos);
    size_t end_pos = rCreate->body.find('"', pos + marker.size());
    assert(end_pos != std::string::npos);
    const std::string guid = rCreate->body.substr(pos + marker.size(), end_pos - (pos + marker.size()));

    auto assert_no_raw_xss = [](const std::string& html) {
        assert(html.find("<img src=x") == std::string::npos);
        assert(html.find("<script>alert(") == std::string::npos);
        assert(html.find("<script>1</script>") == std::string::npos);
    };

    auto rMain = cli.Get("/main", hdrs);
    assert(rMain && rMain->status == 200);
    assert_no_raw_xss(rMain->body);
    assert(rMain->body.find("&lt;img src=x onerror=alert(1)&gt;") != std::string::npos);

    auto rDetail = cli.Get(("/main/competition/detail?guid=" + guid).c_str(), hdrs);
    assert(rDetail && rDetail->status == 200);
    assert_no_raw_xss(rDetail->body);
    assert(rDetail->body.find("&lt;img src=x onerror=alert(1)&gt;") != std::string::npos);
    assert(rDetail->body.find("&lt;script&gt;alert(2)&lt;/script&gt;") != std::string::npos);
    assert(rDetail->body.find("&lt;img src=x onerror=alert(3)&gt;") != std::string::npos);
    assert(rDetail->body.find("var detailName = \"Match\\u003c/script>") != std::string::npos);

    auto rEdit = cli.Get(("/main/competition/edit?guid=" + guid).c_str(), hdrs);
    assert(rEdit && rEdit->status == 200);
    assert_no_raw_xss(rEdit->body);
    assert(rEdit->body.find("value=\"Match&lt;/script&gt;&lt;img src=x onerror=alert(1)&gt;&amp;&quot;Test&quot;\"") != std::string::npos);
    assert(rEdit->body.find("value=\"Team&lt;img src=x onerror=alert(3)&gt;\"") != std::string::npos);

    auto rStart = cli.Post(("/main/competition/display/start?guid=" + guid).c_str(), hdrs, "", "application/x-www-form-urlencoded");
    assert(rStart->status == 200 && ParseJsonApiResponse(rStart)["ok"] == true);

    auto rDisplay = cli.Get(("/main/competition/display?guid=" + guid).c_str(), hdrs);
    assert(rDisplay && rDisplay->status == 200);
    assert_no_raw_xss(rDisplay->body);
    assert(rDisplay->body.find("&lt;img src=x onerror=alert(1)&gt;") != std::string::npos);
    assert(rDisplay->body.find("&lt;img src=x onerror=alert(3)&gt;") != std::string::npos);
    assert(rDisplay->body.find("Teams = [\"Team\\u003cimg src=x onerror=alert(3)>\"") != std::string::npos);

    auto rDraw = cli.Post(("/main/competition/display/problem?guid=" + guid + "&type=0").c_str(), hdrs, "", "application/x-www-form-urlencoded");
    {
        auto jDraw = ParseJsonApiResponse(rDraw);
        assert(rDraw->status == 200 && jDraw["ok"] == true);
        const std::string drawn_html = jDraw["data"]["html"].get<std::string>();
        assert_no_raw_xss(drawn_html);
        assert(drawn_html.find("Stem &lt;img src=x onerror=alert(1)&gt; &amp; &quot;Q&quot;") != std::string::npos);
        assert(drawn_html.find("OptA &lt;script&gt;1&lt;/script&gt;") != std::string::npos);
    }

    auto rDrawComp = cli.Post(("/main/competition/display/problem?guid=" + guid + "&type=1").c_str(), hdrs, "", "application/x-www-form-urlencoded");
    {
        auto jDrawComp = ParseJsonApiResponse(rDrawComp);
        assert(rDrawComp->status == 200 && jDrawComp["ok"] == true);
        const std::string comp_html = jDrawComp["data"]["html"].get<std::string>();
        assert_no_raw_xss(comp_html);
        assert(comp_html.find("A &amp; &lt;B&gt;") != std::string::npos);
    }

    httplib::UploadFormDataItems upload_items = {
        { "action", "convert", "", "" },
        { "file", "1 99\n<img src=x onerror=alert(4)>\n", "bad<script>alert(5).txt", "text/plain" }
    };
    auto rProblemPost = cli.Post("/main/problems", hdrs, upload_items);
    assert(rProblemPost && rProblemPost->status == 200);
    assert_no_raw_xss(rProblemPost->body);
    assert(rProblemPost->body.find("bad&lt;script&gt;alert(5).txt") != std::string::npos);

    svr.stop();
    server_thread.join();
}

static void TestStrictBankValidationOnMergeAndDedup(const fs::path& workdir)
{
    const fs::path case_dir = workdir / "strict_merge_dedup";
    fs::create_directories(case_dir / "data" / "problems");

    struct CwdGuard {
        fs::path prev;
        ~CwdGuard() {
            std::error_code ec;
            fs::current_path(prev, ec);
        }
    } cwd_guard{ fs::current_path() };
    fs::current_path(case_dir);

    const fs::path initial_txt = case_dir / "initial.txt";
    WriteText(initial_txt,
        "1 0\nOLD_CHOICE\nA\nB\nC\nD\nA\n\n"
        "2 1\nOLD_COMP\n42\n\n"
        "3 2\nOLD_INFO\nC1\nC2\nC3\nC4\nANS\n");
    std::ostringstream log;
    assert(problem_list::convert(initial_txt.string(), "data/problems/", log));

    assert(pl.load("data/problems/problem_list.json", log));
    pl_unused = pl;
    pl_unused.remove_used();

    const fs::path idx_path = case_dir / "data" / "problems" / "problem_list.json";
    const fs::path choice1_path = case_dir / "data" / "problems" / "choice_1.json";
    const fs::path comp1_path = case_dir / "data" / "problems" / "completion_1.json";
    const std::string saved_idx = ReadAllText(idx_path);
    const std::string saved_choice = ReadAllText(choice1_path);
    const std::string saved_comp = ReadAllText(comp1_path);

    const fs::path merge_txt = case_dir / "add_comp.txt";
    const std::string merge_body = "1 1\nMERGED_COMP\n99\n";
    WriteText(merge_txt, merge_body);

    problem_manage_handler pmh;
    httplib::Server svr;
    pmh.set_handler(svr);
    int port = svr.bind_to_any_port("127.0.0.1");
    assert(port > 0);
    std::thread server_thread([&]() { svr.listen_after_bind(); });
    svr.wait_until_ready();

    httplib::Client cli("127.0.0.1", port);
    httplib::Headers hdrs = { { "Cookie", "token=" + GetTestSessionToken() } };

    auto assert_memory_intact = [&]() {
        assert(pl.choice_problems.size() == 1 && pl.choice_problems[0].first.content == "OLD_CHOICE");
        assert(pl.completion_problems.size() == 1 && pl.completion_problems[0].first.content == "OLD_COMP");
        assert(pl.info_problems.size() == 1 && pl.info_problems[0].first.content == "OLD_INFO");
        assert(pl_unused.choice_problems.size() == 1);
        assert(pl_unused.completion_problems.size() == 1);
        assert(pl_unused.info_problems.size() == 1);
    };

    auto assert_rejected_all = [&](const std::string& expected_idx, bool expect_idx_present,
        const std::string& expected_choice, bool expect_choice_present) {
        assert(!problem_list::merge(merge_txt.string(), "data/problems/", log));
        assert(!problem_list::deduplicate("data/problems/", log));

        httplib::UploadFormDataItems upload_items = {
            { "action", "merge", "", "" },
            { "file", merge_body, "add_comp.txt", "text/plain" }
        };
        auto rMerge = cli.Post("/main/problems", hdrs, upload_items);
        assert(rMerge && rMerge->status == 200);
        assert(rMerge->body.find("alert-danger") != std::string::npos);
        assert(rMerge->body.find("操作未完成，原有题库与备份均保持不变") != std::string::npos);

        auto rDedup = cli.Post("/main/problems", hdrs, "action=dedup", "application/x-www-form-urlencoded");
        assert(rDedup && rDedup->status == 200);
        assert(rDedup->body.find("alert-danger") != std::string::npos);
        assert(rDedup->body.find("操作未完成，原有题库与备份均保持不变") != std::string::npos);

        assert(!fs::exists(case_dir / "data" / "problems_tmp"));
        assert(!fs::exists(case_dir / "data" / "problems_old"));
        if (expect_idx_present)
            assert(ReadAllText(idx_path) == expected_idx);
        else
            assert(!fs::exists(idx_path));
        if (expect_choice_present)
            assert(ReadAllText(choice1_path) == expected_choice);
        else
            assert(!fs::exists(choice1_path));
        assert(ReadAllText(comp1_path) == saved_comp);
        assert_memory_intact();
    };

    // 1) Valid JSON index with malformed entry (review repro) keeps choice_1.json & memory intact
    const std::string bad_entry_idx = R"({"choice_problems":[[1,"bad"]],"completion_problems":[],"info_problems":[]})";
    WriteText(idx_path, bad_entry_idx);
    assert_rejected_all(bad_entry_idx, true, saved_choice, true);

    // 2) Missing category array in problem_list.json rejects merge and dedup
    const std::string missing_cat_idx = R"({"choice_problems":[[1,0]],"completion_problems":[]})";
    WriteText(idx_path, missing_cat_idx);
    assert_rejected_all(missing_cat_idx, true, saved_choice, true);

    // 3) Non-array category in problem_list.json rejects merge and dedup
    const std::string non_array_idx = R"({"choice_problems":[[1,0]],"completion_problems":"bad","info_problems":[]})";
    WriteText(idx_path, non_array_idx);
    assert_rejected_all(non_array_idx, true, saved_choice, true);

    // 4) Duplicate ID in index rejects merge and dedup
    const std::string dup_id_idx = R"({"choice_problems":[[1,0],[1,1]],"completion_problems":[],"info_problems":[]})";
    WriteText(idx_path, dup_id_idx);
    assert_rejected_all(dup_id_idx, true, saved_choice, true);

    // 5) Valid index pointing to choice_1.json with malformed options array rejects merge and dedup
    WriteText(idx_path, saved_idx);
    const std::string bad_opts_choice = R"({"id":1,"content":"OLD_CHOICE","answer":"A","options":[123,null,"C","D"],"complexity":1})";
    WriteText(choice1_path, bad_opts_choice);
    assert_rejected_all(saved_idx, true, bad_opts_choice, true);

    // 6) Valid index pointing to choice_1.json with mismatched id rejects merge and dedup
    const std::string mismatched_id_choice = R"({"id":99,"content":"OLD_CHOICE","answer":"A","options":["A","B","C","D"],"complexity":1})";
    WriteText(choice1_path, mismatched_id_choice);
    assert_rejected_all(saved_idx, true, mismatched_id_choice, true);

    // 7) Valid index referencing a missing problem file rejects merge and dedup
    fs::remove(choice1_path);
    assert_rejected_all(saved_idx, true, "", false);

    // 8) Missing problem_list.json in non-empty directory refuses to wipe choice_1.json / comp_1.json
    WriteText(choice1_path, saved_choice);
    fs::remove(idx_path);
    assert_rejected_all("", false, saved_choice, true);

    // 9) Custom bank folder validation also rejects broken index and succeeds once fixed
    const fs::path custom_dir = case_dir / "custom_bank";
    assert(problem_list::convert(initial_txt.string(), custom_dir.string(), log));
    const fs::path custom_idx = custom_dir / "problem_list.json";
    const std::string saved_custom_idx = ReadAllText(custom_idx);
    WriteText(custom_idx, bad_entry_idx);
    assert(!problem_list::merge(merge_txt.string(), custom_dir.string(), log));
    assert(!problem_list::deduplicate(custom_dir.string(), log));
    assert(ReadAllText(custom_dir / "choice_1.json").find("OLD_CHOICE") != std::string::npos);
    WriteText(custom_idx, saved_custom_idx);
    assert(problem_list::merge(merge_txt.string(), custom_dir.string(), log));
    assert(problem_list::deduplicate(custom_dir.string(), log));

    // 10) Restore intact default bank -> merge and Web dedup succeed and refresh disk + memory
    WriteText(idx_path, saved_idx);
    assert(problem_list::merge(merge_txt.string(), "data/problems/", log));
    assert(pl.load("data/problems/problem_list.json", log));
    pl_unused = pl;
    pl_unused.remove_used();
    assert(pl.completion_problems.size() == 2);

    auto rGoodDedup = cli.Post("/main/problems", hdrs, "action=dedup", "application/x-www-form-urlencoded");
    assert(rGoodDedup && rGoodDedup->status == 200);
    assert(rGoodDedup->body.find("alert-success") != std::string::npos);
    assert(pl.completion_problems.size() == 2);

    svr.stop();
    server_thread.join();
}

static void TestBankOpsParseAndMerge()
{
    std::ostringstream log;
    problem_list parsed;

    // Covers all 3 types, invalid complexity clamping, blank lines, and CRLF
    const std::string valid_crlf =
        "\r\n"
        "9 0\r\n"
        "Choice Stem\r\n"
        "OptA\r\n"
        "OptB\r\n"
        "OptC\r\n"
        "OptD\r\n"
        "A\r\n"
        "\r\n"
        "2 1\r\n"
        "Comp Stem\r\n"
        "42\r\n"
        "\r\n"
        "3 2\r\n"
        "Info Stem\r\n"
        "Clue1\r\n"
        "Clue2\r\n"
        "Clue3\r\n"
        "Clue4\r\n"
        "InfoAns\r\n";
    std::istringstream iss(valid_crlf);
    assert(bank_ops::parse_problems_stream(iss, parsed, log, true));
    assert(parsed.choice_problems.size() == 1);
    assert(parsed.choice_problems[0].first.complexity == 1);
    assert(parsed.choice_problems[0].first.content == "Choice Stem");
    assert(parsed.choice_problems[0].first.options == std::vector<std::string>({ "OptA", "OptB", "OptC", "OptD" }));
    assert(parsed.choice_problems[0].first.answer == "A");
    assert(parsed.completion_problems.size() == 1);
    assert(parsed.completion_problems[0].first.complexity == 2);
    assert(parsed.completion_problems[0].first.answer == "42");
    assert(parsed.info_problems.size() == 1);
    assert(parsed.info_problems[0].first.complexity == 3);
    assert(parsed.info_problems[0].first.info == std::vector<std::string>({ "Clue1", "Clue2", "Clue3", "Clue4" }));

    // Malformed header, blank lines inside block, trailing header tokens, or invalid choice answer must abort immediately (H1)
    {
        std::ostringstream err_log;
        problem_list p_hdr;
        std::istringstream s_hdr("not_a_header garbage line\r\n1 0\r\nStem\r\nA\r\nB\r\nC\r\nD\r\nA\r\n");
        assert(!bank_ops::parse_problems_stream(s_hdr, p_hdr, err_log, false));
        assert(p_hdr.choice_problems.empty());

        problem_list p_blank;
        std::istringstream s_blank("1 0\r\nStem\r\nOptA\r\n\r\nOptC\r\nOptD\r\nA\r\n");
        assert(!bank_ops::parse_problems_stream(s_blank, p_blank, err_log, false));
        assert(p_blank.choice_problems.empty());

        problem_list p_extra;
        std::istringstream s_extra("1 0 extra_token\r\nComp Stem\r\n42\r\n");
        assert(!bank_ops::parse_problems_stream(s_extra, p_extra, err_log, false));
        assert(p_extra.completion_problems.empty());

        problem_list p_ans;
        std::istringstream s_ans("1 0\r\nChoice Bad Ans\r\nOptA\r\nOptB\r\nOptC\r\nOptD\r\nZ\r\n");
        assert(!bank_ops::parse_problems_stream(s_ans, p_ans, err_log, false));
        assert(p_ans.choice_problems.empty());
    }

    // Truncated choice block must fail cleanly instead of inserting partial item
    problem_list bad_parsed;
    std::istringstream bad_iss("1 0\nOnlyStem\nOpt1\n");
    assert(!bank_ops::parse_problems_stream(bad_iss, bad_parsed, log, false));

    // merge_problem_lists skips duplicates and assigns sequential IDs continuing from target
    problem_list incoming;
    std::istringstream merge_iss(
        "1 0\nChoice Stem\nOptA\nOptB\nOptC\nOptD\nA\n\n"
        "2 0\nChoice Two\n1\n2\n3\n4\nC\n\n"
        "1 1\nComp Two\n99\n");
    assert(bank_ops::parse_problems_stream(merge_iss, incoming, log, false));
    bank_ops::merge_problem_lists(parsed, incoming, log);
    assert(parsed.choice_problems.size() == 2);
    assert(parsed.choice_problems[1].first.id == 2);
    assert(parsed.choice_problems[1].first.content == "Choice Two");
    assert(parsed.completion_problems.size() == 2);
    assert(parsed.completion_problems[1].first.id == 2);
    assert(parsed.completion_problems[1].first.content == "Comp Two");
}

static void TestDeleteDuplicatesThreeWayAndUsedFlag()
{
    problem_list bank;

    problem_choice ch1, ch2, ch3;
    ch1.id = 1; ch1.content = "DupC"; ch1.options = { "A", "B", "C", "D" }; ch1.answer = "A"; ch1.complexity = 1;
    ch2 = ch1; ch2.id = 2;
    ch3 = ch1; ch3.id = 3;
    bank.choice_problems.push_back({ ch1, 0 });
    bank.choice_problems.push_back({ ch2, 0 });
    bank.choice_problems.push_back({ ch3, 1 }); // used on the 3rd duplicate

    problem_completion co1, co2, co3;
    co1.id = 1; co1.content = "DupF"; co1.answer = "X"; co1.complexity = 2;
    co2 = co1; co2.id = 2;
    co3 = co1; co3.id = 3;
    bank.completion_problems.push_back({ co1, 0 });
    bank.completion_problems.push_back({ co2, 1 });
    bank.completion_problems.push_back({ co3, 0 });

    problem_info in1, in2, in3;
    in1.id = 1; in1.content = "DupI"; in1.info = { "1", "2", "3", "4" }; in1.answer = "Z"; in1.complexity = 3;
    in2 = in1; in2.id = 2;
    in3 = in1; in3.id = 3;
    bank.info_problems.push_back({ in1, 0 });
    bank.info_problems.push_back({ in2, 0 });
    bank.info_problems.push_back({ in3, 1 });

    bank_ops::deduplicate_problem_list(bank);
    assert(bank.choice_problems.size() == 1 && bank.choice_problems[0].second == 1 && bank.choice_problems[0].first.id == 1);
    assert(bank.completion_problems.size() == 1 && bank.completion_problems[0].second == 1 && bank.completion_problems[0].first.id == 1);
    assert(bank.info_problems.size() == 1 && bank.info_problems[0].second == 1 && bank.info_problems[0].first.id == 1);
}

static void TestProblemBankServiceAndGenericDraw(const fs::path& workdir)
{
    const fs::path case_dir = workdir / "service_draw_test";
    fs::create_directories(case_dir / "data" / "problems");

    struct CwdGuard {
        fs::path prev;
        ~CwdGuard() {
            std::error_code ec;
            fs::current_path(prev, ec);
        }
    } cwd_guard{ fs::current_path() };
    fs::current_path(case_dir);

    const fs::path init_txt = case_dir / "init.txt";
    WriteText(init_txt,
        "1 0\nC1\nA\nB\nC\nD\nA\n\n"
        "1 0\nC2\nA\nB\nC\nD\nB\n\n"
        "2 1\nF1\n42\n\n"
        "3 2\nI1\n1\n2\n3\n4\nAns\n");

    ProblemBankService svc;
    std::ostringstream log;
    problem_list live;
    problem_list unused;

    auto conv_res = svc.run_convert_unlocked(init_txt.string(), live, unused, log);
    assert(conv_res.ok);
    assert(live.choice_problems.size() == 2);
    assert(unused.choice_problems.size() == 2);
    assert(fs::exists(case_dir / "data" / "problems_backup"));

    // SaveQuestion: add and edit, plus optimistic concurrency rejection
    ProblemRecord add_draft{ 1, 0, 2, "AddedComp", "99", {} };
    int new_id = svc.save_question(add_draft, ProblemRecord{ 1, 0, 1, "", "", {} }, live, unused, log);
    assert(new_id == 2);
    assert(live.completion_problems.size() == 2);
    assert(unused.completion_problems.size() == 2);
    assert(fs::exists(case_dir / "data" / "problems_backup" / "problem_list.json"));

    ProblemRecord stale_orig{ 1, 2, 2, "WrongStem", "99", {} };
    bool conflict_threw = false;
    try
    {
        svc.save_question(add_draft, stale_orig, live, unused, log);
    }
    catch (const std::exception&)
    {
        conflict_threw = true;
    }
    assert(conflict_threw);

    // Round complexity selection requires >= team_count in a difficulty
    assert(bank_ops::choose_round_complexity(live, 0, 2) == 1);
    assert(bank_ops::choose_round_complexity(live, 0, 3) == 0);

    // Generic draw across all 3 types including fallback when requested complexity has no match
    problem_list comp_used;
    DrawnProblem drawn;
    assert(bank_ops::draw_problem(live, unused, comp_used, 0, 3, drawn, log) == DrawStatus::Ok);
    assert(drawn.type == 0 && (drawn.id == 1 || drawn.id == 2));
    assert(unused.choice_problems.size() == 1);
    assert(comp_used.choice_problems.size() == 1);

    assert(bank_ops::draw_problem(live, unused, comp_used, 2, 3, drawn, log) == DrawStatus::Ok);
    assert(drawn.type == 2 && drawn.id == 1 && drawn.extras[0] == "1");
    assert(bank_ops::draw_problem(live, unused, comp_used, 2, 0, drawn, log) == DrawStatus::NoUnused);
    assert(bank_ops::draw_problem(live, unused, comp_used, 9, 0, drawn, log) == DrawStatus::InvalidType);

    // Return drawn problems via service
    assert(svc.return_problems_unlocked(comp_used, live, unused) == 2);
    assert(unused.choice_problems.size() == 2);
    assert(unused.info_problems.size() == 1);

    // Dedup via service (2 choice + 2 completion + 1 info = 5)
    auto dedup_res = svc.run_dedup_unlocked(live, unused, log);
    assert(dedup_res.ok && dedup_res.before_count == 5 && dedup_res.after_count == 5);
}

static void TestCompetitionRankingAndScoresParsing()
{
    competition c;
    c.teams = {
        { "Zulu", 'A' },
        { "Alpha", 'B' },
        { "Beta", 'C' },
        { "ElimOne", 'D' },
        { "NegTeam", 'E' }
    };
    c.team_scores = { 10, 10, 25, -1, -5 };

    competition_result_info::teamlist ranking;
    competition_result_info::get_ranking(c, ranking);
    assert(ranking.size() == 5);
    assert(ranking[0].team_name == "Beta" && ranking[0].score == 25 && ranking[0].ranking == 1);
    assert(ranking[1].team_name == "Alpha" && ranking[1].score == 10 && ranking[1].ranking == 2);
    assert(ranking[2].team_name == "Zulu" && ranking[2].score == 10 && ranking[2].ranking == 2);
    assert(ranking[3].team_name == "NegTeam" && ranking[3].score == -5 && ranking[3].ranking == 4);
    assert(ranking[4].team_name == "ElimOne" && ranking[4].score == -1 && ranking[4].ranking == -1);

    // Short team_scores vector must safely default missing teams to 0
    competition short_c;
    short_c.teams = { { "T1", 'A' }, { "T2", 'B' }, { "T3", 'C' } };
    short_c.team_scores = { 10 };
    competition_result_info::teamlist short_ranking;
    competition_result_info::get_ranking(short_c, short_ranking);
    REQUIRE(short_ranking.size() == 3);
    REQUIRE(short_ranking[0].team_name == "T1" && short_ranking[0].score == 10 && short_ranking[0].ranking == 1);
    REQUIRE(short_ranking[1].team_name == "T2" && short_ranking[1].score == 0 && short_ranking[1].ranking == 2);
    REQUIRE(short_ranking[2].team_name == "T3" && short_ranking[2].score == 0 && short_ranking[2].ranking == 2);

    std::ostringstream log;
    std::vector<int> parsed;
    std::istringstream good_ss(" 12 \r\n-1\r\n\t0\r\n");
    assert(parse_scores_stream(good_ss, 3, parsed, log, "good.json"));
    assert(parsed == std::vector<int>({ 12, -1, 0 }));

    std::istringstream bad_ss("10\nbad_num\n");
    assert(!parse_scores_stream(bad_ss, 3, parsed, log, "bad.json"));
    assert(parsed == std::vector<int>({ 10, 0, 0 }));
}

static void TestTemplateEngineAndJsonApiContract()
{
    // Verify single-pass template expansion and SweetAlert2 unification
    const std::string err_html = render_template("error.html", {
        { "TITLE", "{{DETAIL}}Title" },
        { "DETAIL", "SafeDetail" },
        { "BACK_HREF", "/main" },
        { "BACK_LABEL", "Back" }
    });
    assert(err_html.find("{{DETAIL}}Title") != std::string::npos);
    assert(err_html.find("SafeDetail") != std::string::npos);

    const std::string frame_html = render_template("layout_frame.html", {
        { "BROWSER_TITLE", "Test" },
        { "BUILD_VERSION", "1" },
        { "BODY_CONTENT", "<div>Body</div>" }
    });
    assert(frame_html.find("/assets/js/sweetalert2.js") != std::string::npos);
    assert(frame_html.find("sweetalert.min.js") == std::string::npos);

    // Verify 401 unauthorized response across all 10 is_json_api handlers returns structured JSON
    competition_start_handler csh;
    competition_pause_handler cph;
    competition_resume_handler crh;
    competition_finish_handler cfh;
    competition_enddisplay_handler cdeh;
    competition_display_scores_handler cdscores;
    competition_display_problem_handler cdph;
    competition_display_session_handler cdsh;
    competition_delete_handler cdh;
    competition_copy_handler cch;

    httplib::Server svr;
    csh.set_handler(svr);
    cph.set_handler(svr);
    crh.set_handler(svr);
    cfh.set_handler(svr);
    cdeh.set_handler(svr);
    cdscores.set_handler(svr);
    cdph.set_handler(svr);
    cdsh.set_handler(svr);
    cdh.set_handler(svr);
    cch.set_handler(svr);

    int port = svr.bind_to_any_port("127.0.0.1");
    assert(port > 0);
    std::thread server_thread([&]() { svr.listen_after_bind(); });
    svr.wait_until_ready();

    httplib::Client cli("127.0.0.1", port);
    const char* api_routes[] = {
        "/main/competition/display/start?guid=00000000-0000-0000-0000-000000000000",
        "/main/competition/display/pause?guid=00000000-0000-0000-0000-000000000000",
        "/main/competition/display/resume?guid=00000000-0000-0000-0000-000000000000",
        "/main/competition/display/finish?guid=00000000-0000-0000-0000-000000000000",
        "/main/competition/display/enddisplay?guid=00000000-0000-0000-0000-000000000000&action=0",
        "/main/competition/display/scores?guid=00000000-0000-0000-0000-000000000000&team=0&score=1",
        "/main/competition/display/problem?guid=00000000-0000-0000-0000-000000000000&type=0",
        "/main/competition/display/session",
        "/main/competition/delete?guid=00000000-0000-0000-0000-000000000000",
        "/main/competition/copy?guid=00000000-0000-0000-0000-000000000000"
    };
    for (const char* route : api_routes)
    {
        auto rUnauth = cli.Post(route, "", "application/x-www-form-urlencoded");
        auto j = ParseJsonApiResponse(rUnauth);
        REQUIRE(rUnauth->status == 401 && j["ok"] == false && j["error"] == "unauthorized");
    }

    svr.stop();
    server_thread.join();

    // Verify template auto-discovery still succeeds when running from a deeply nested directory without set_template_dir
    {
        const fs::path nested = fs::current_path() / "nested" / "a" / "b" / "c" / "d";
        fs::create_directories(nested);
        ScopedCurrentDir nested_cwd(nested);
        set_template_dir(fs::path{});
        const std::string fallback_rendered = render_template("layout_index.html", {
            { "PAGE_TITLE", "NestedLayout" },
            { "BREADCRUMB_HTML", "" },
            { "CONTENT", "<div>OK</div>" }
        });
        REQUIRE(fallback_rendered.find("NestedLayout") != std::string::npos);
#ifdef RESPONDER_ASSETS_DIR
        set_template_dir(fs::path(RESPONDER_ASSETS_DIR) / "templates");
#endif
    }
}

static void TestDrawProblemPersistFailurePreservesPoolsAndRetries(const fs::path& workdir)
{
    const fs::path case_dir = workdir / "draw_persist_fail";
    fs::create_directories(case_dir / "data" / "problems");
    fs::create_directories(case_dir / "data" / "competitions");

    struct CwdGuard {
        fs::path prev;
        ~CwdGuard() {
            std::error_code ec;
            fs::current_path(prev, ec);
        }
    } cwd_guard{ fs::current_path() };
    fs::current_path(case_dir);

    struct ReadOnlyAttrGuard {
        fs::path target;
        bool active = false;
        void lock() {
            const BOOL ok = SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_READONLY);
            assert(ok);
            active = true;
        }
        void unlock() {
            if (active) {
                SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_NORMAL);
                active = false;
            }
        }
        ~ReadOnlyAttrGuard() { unlock(); }
    };

    const fs::path bank_txt = case_dir / "bank_draw_fail.txt";
    WriteText(bank_txt, "1 0\nDrawPersistTest\nOptA\nOptB\nOptC\nOptD\nA\n");
    assert(problem_list::convert(bank_txt.string(), "data/problems/"));

    ProblemBankService svc;
    std::ostringstream svc_log;

    // 1) Direct service test: failure saving competition problems.json and failure saving problem_list.json
    {
        problem_list unit_live;
        problem_list unit_unused;
        svc.reload_unlocked(unit_live, unit_unused, svc_log);
        assert(unit_live.choice_problems.size() == 1 && unit_live.choice_problems[0].second == 0);
        assert(unit_unused.choice_problems.size() == 1);

        const fs::path unit_comp_dir = case_dir / "data" / "competitions" / "unit-draw-guid";
        fs::create_directories(unit_comp_dir);
        const fs::path unit_comp_problems_path = unit_comp_dir / "problems.json";
        const fs::path unit_comp_problems_tmp = unit_comp_dir / "problems.json.tmp";
        const fs::path pl_path = case_dir / "data" / "problems" / "problem_list.json";
        const fs::path pl_tmp = case_dir / "data" / "problems" / "problem_list.json.tmp";

        problem_list comp_used;
        comp_used.save(unit_comp_problems_path.string());

        // 1a) Competition problems.json save fails -> live, unused, comp_used, and disk stay unchanged
        ReadOnlyAttrGuard ro_unit_comp{ unit_comp_problems_path };
        ro_unit_comp.lock();
        DrawnProblem drawn;
        bool threw = false;
        try
        {
            svc.draw_for_competition_unlocked(
                unit_live, unit_unused, comp_used, unit_comp_problems_path.string(), 0, 0, drawn, svc_log);
        }
        catch (const std::exception&)
        {
            threw = true;
        }
        assert(threw);
        assert(!fs::exists(unit_comp_problems_tmp));
        assert(unit_live.choice_problems.size() == 1 && unit_live.choice_problems[0].second == 0);
        assert(unit_unused.choice_problems.size() == 1);
        assert(comp_used.choice_problems.empty());
        {
            problem_list disk_pl;
            assert(disk_pl.load(pl_path.string()));
            assert(problem_list::count_unused(disk_pl.choice_problems) == 1);
            problem_list disk_comp;
            assert(disk_comp.load(unit_comp_problems_path.string()));
            assert(disk_comp.choice_problems.empty());
        }
        ro_unit_comp.unlock();

        // 1b) Global problem_list.json save fails after problems.json succeeds -> problems.json rolled back too
        ReadOnlyAttrGuard ro_pl{ pl_path };
        ro_pl.lock();
        threw = false;
        try
        {
            svc.draw_for_competition_unlocked(
                unit_live, unit_unused, comp_used, unit_comp_problems_path.string(), 0, 0, drawn, svc_log);
        }
        catch (const std::exception&)
        {
            threw = true;
        }
        assert(threw);
        assert(!fs::exists(pl_tmp));
        assert(unit_live.choice_problems.size() == 1 && unit_live.choice_problems[0].second == 0);
        assert(unit_unused.choice_problems.size() == 1);
        assert(comp_used.choice_problems.empty());
        {
            problem_list disk_pl;
            assert(disk_pl.load(pl_path.string()));
            assert(problem_list::count_unused(disk_pl.choice_problems) == 1);
            problem_list disk_comp;
            assert(disk_comp.load(unit_comp_problems_path.string()));
            assert(disk_comp.choice_problems.empty());
        }
        ro_pl.unlock();

        // 1c) Retry succeeds cleanly and draws exact same single question (id == 1)
        assert(svc.draw_for_competition_unlocked(
            unit_live, unit_unused, comp_used, unit_comp_problems_path.string(), 0, 0, drawn, svc_log) == DrawStatus::Ok);
        assert(drawn.type == 0 && drawn.id == 1);
        assert(unit_live.choice_problems[0].second == 1);
        assert(unit_unused.choice_problems.empty());
        assert(comp_used.choice_problems.size() == 1 && comp_used.choice_problems[0].first.id == 1);
        std::error_code rm_ec;
        fs::remove_all(unit_comp_dir, rm_ec);
    }

    // 2) Full HTTP POST /main/competition/display/problem failure + retry verification
    pl.choice_problems.clear();
    pl.completion_problems.clear();
    pl.info_problems.clear();
    assert(svc.run_convert_unlocked(bank_txt.string(), pl, pl_unused, svc_log).ok);
    assert(problem_list::count_unused(pl.choice_problems) == 1);
    assert(pl_unused.choice_problems.size() == 1);

    new_competition_handler nch;
    competition_start_handler csh;
    competition_display_problem_handler cdph;

    httplib::Server svr;
    nch.set_handler(svr);
    csh.set_handler(svr);
    cdph.set_handler(svr);

    int port = svr.bind_to_any_port("127.0.0.1");
    assert(port > 0);

    std::ostringstream log_capture;
    std::streambuf* prev_cout = std::cout.rdbuf(log_capture.rdbuf());
    struct CoutRestorer {
        std::streambuf* prev;
        ~CoutRestorer() { std::cout.rdbuf(prev); }
    } cout_restorer{ prev_cout };

    std::thread server_thread([&]() { svr.listen_after_bind(); });
    struct ServerStopper {
        httplib::Server& svr;
        std::thread& t;
        ~ServerStopper() {
            svr.stop();
            if (t.joinable()) t.join();
        }
    } server_stopper{ svr, server_thread };
    svr.wait_until_ready();

    httplib::Client cli("127.0.0.1", port);
    httplib::Headers hdrs = { { "Cookie", "token=" + GetTestSessionToken() } };

    auto rCreate = cli.Post("/main/competition/new", hdrs,
        "name=DrawFailComp&description=Desc&choiceCount=1&completionCount=0&infoCount=0&teamName1=Alpha&teamName2=Beta",
        "application/x-www-form-urlencoded");
    assert(rCreate && rCreate->status == 200);
    const std::string marker = "guid=";
    size_t pos = rCreate->body.find(marker);
    assert(pos != std::string::npos);
    size_t end_pos = rCreate->body.find('"', pos + marker.size());
    assert(end_pos != std::string::npos);
    const std::string guid = rCreate->body.substr(pos + marker.size(), end_pos - (pos + marker.size()));

    auto rStart = cli.Post(("/main/competition/display/start?guid=" + guid).c_str(), hdrs, "", "application/x-www-form-urlencoded");
    assert(rStart && rStart->status == 200 && ParseJsonApiResponse(rStart)["ok"] == true);

    const fs::path comp_dir = case_dir / "data" / "competitions" / guid;
    const fs::path comp_problems_path = comp_dir / "problems.json";
    const fs::path comp_problems_tmp = comp_dir / "problems.json.tmp";
    const fs::path pl_path = case_dir / "data" / "problems" / "problem_list.json";
    assert(fs::exists(comp_problems_path));

    ReadOnlyAttrGuard ro_comp_problems{ comp_problems_path };
    ro_comp_problems.lock();

    auto rDrawFail = cli.Post(("/main/competition/display/problem?guid=" + guid + "&type=0").c_str(), hdrs, "", "application/x-www-form-urlencoded");
    assert(rDrawFail && rDrawFail->status == 500);
    {
        auto j = ParseJsonApiResponse(rDrawFail);
        assert(j["ok"] == false && j["error"] == "problem_save_failed");
    }
    assert(!fs::exists(comp_problems_tmp));

    // In-memory global pools, disk bank, disk competition problems, last_problem_id, and session must all remain untouched
    assert(pl.choice_problems.size() == 1 && pl.choice_problems[0].second == 0);
    assert(pl_unused.choice_problems.size() == 1 && pl_unused.choice_problems[0].first.id == 1);
    {
        problem_list disk_pl;
        assert(disk_pl.load(pl_path.string()));
        assert(problem_list::count_unused(disk_pl.choice_problems) == 1);

        problem_list disk_comp_problems;
        assert(disk_comp_problems.load(comp_problems_path.string()));
        assert(disk_comp_problems.choice_problems.empty());

        competition disk_comp;
        disk_comp.load(guid);
        assert(disk_comp.last_problem_id == 0);
        assert(!fs::exists(comp_dir / "session.json"));
    }

    // Clear read-only attribute and retry draw -> must still succeed and draw the exact same question (id == 1)
    ro_comp_problems.unlock();
    auto rDrawRetry = cli.Post(("/main/competition/display/problem?guid=" + guid + "&type=0").c_str(), hdrs, "", "application/x-www-form-urlencoded");
    assert(rDrawRetry && rDrawRetry->status == 200);
    {
        auto j = ParseJsonApiResponse(rDrawRetry);
        assert(j["ok"] == true);
        assert(j["data"]["type"] == 0 && j["data"]["id"] == 1);
        const std::string html = j["data"]["html"].get<std::string>();
        assert(html.find("data-id=\"1\"") != std::string::npos);
        assert(html.find("DrawPersistTest") != std::string::npos);
    }

    assert(pl.choice_problems.size() == 1 && pl.choice_problems[0].second == 1);
    assert(pl_unused.choice_problems.empty());
    {
        problem_list disk_pl;
        assert(disk_pl.load(pl_path.string()));
        assert(problem_list::count_unused(disk_pl.choice_problems) == 0);

        problem_list disk_comp_problems;
        assert(disk_comp_problems.load(comp_problems_path.string()));
        assert(disk_comp_problems.choice_problems.size() == 1 && disk_comp_problems.choice_problems[0].first.id == 1);

        competition disk_comp;
        disk_comp.load(guid);
        assert(disk_comp.last_problem_id == 1);
        competition_session s;
        assert(s.load(guid, 2) && s.current_id == 1);
    }
}

static void TestAuthSecurityAndSessions()
{
    // 1. Cookie boundary parsing (must not substring-match my_token as token)
    assert(get_cookie_value("my_token=evil; token=REAL123", "token") == "REAL123");
    assert(get_cookie_value("my_token=evil", "token").empty());
    assert(get_cookie_value("  foo = bar ;  token =  ABC_XYZ ; baz=1 ", "token") == "ABC_XYZ");
    assert(get_cookie_value("token=; token=SECOND", "token") == "SECOND");

    // 2. CSPRNG token generation
    const std::string t1 = generate_random_token(48, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789");
    const std::string t2 = generate_random_token(48, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789");
    assert(t1.size() == 48 && t2.size() == 48 && t1 != t2);

    // 3. Session sliding TTL & revocation
    auth::revoke_all_sessions();
    auth::reset_login_rate_limit();
    auth::set_session_ttl_seconds_for_test(1);
    const std::string exp_tok = auth::create_session("127.0.0.1");
    assert(auth::validate_session(exp_tok));
    std::this_thread::sleep_for(std::chrono::milliseconds(1150));
    assert(!auth::validate_session(exp_tok));
    auth::set_session_ttl_seconds_for_test(0); // restore default 12h

    // 4. End-to-end HTTP auth: PIN rate limit, independent sessions, HttpOnly/SameSite cookie, POST logout, CSRF
    {
        std::lock_guard<std::mutex> lk(authentic_pin_mutex);
        authentic_pin = "654321";
    }
    httplib::Server svr;
    start_page sp;
    login_handler lh;
    logout_handler lop;
    main_page mp;
    competition_start_handler csh;
    sp.set_handler(svr);
    lh.set_handler(svr);
    lop.set_handler(svr);
    mp.set_handler(svr);
    csh.set_handler(svr);

    int port = svr.bind_to_any_port("127.0.0.1");
    assert(port > 0);
    std::thread server_thread([&]() { svr.listen_after_bind(); });
    struct ServerStopper {
        httplib::Server& s;
        std::thread& t;
        ~ServerStopper() {
            s.stop();
            if (t.joinable()) t.join();
        }
    } stopper{ svr, server_thread };
    svr.wait_until_ready();

    std::ostringstream log_capture;
    std::streambuf* prev_cout = std::cout.rdbuf(log_capture.rdbuf());
    struct CoutRestorer {
        std::streambuf* prev;
        ~CoutRestorer() { std::cout.rdbuf(prev); }
    } restorer{ prev_cout };

    httplib::Client cli("127.0.0.1", port);

    // First 3 wrong PIN attempts -> 401; 4th -> 429 with Retry-After
    for (int i = 0; i < 3; ++i)
    {
        auto rFail = cli.Post("/start", "pin=000000", "application/x-www-form-urlencoded");
        assert(rFail && rFail->status == 401);
    }
    {
        auto rLock = cli.Post("/start", "pin=000000", "application/x-www-form-urlencoded");
        assert(rLock && rLock->status == 429);
        assert(rLock->has_header("Retry-After"));
        // Subsequent locked attempt does not even allow valid PIN until lockout clears
        auto rBlockedEvenValid = cli.Post("/start", "pin=654321", "application/x-www-form-urlencoded");
        assert(rBlockedEvenValid && rBlockedEvenValid->status == 429);
    }
    // Failed audit logs must NOT contain plaintext submitted or expected PIN
    const std::string fail_logs = log_capture.str();
    assert(fail_logs.find("Failed login attempt") != std::string::npos);
    assert(fail_logs.find("000000") == std::string::npos);
    assert(fail_logs.find("654321") == std::string::npos);

    // Reset rate limit (simulating lockout elapsed) and perform two independent logins
    auth::reset_login_rate_limit();
    log_capture.str("");
    log_capture.clear();

    auto rLogin1 = cli.Post("/start", "pin=654321", "application/x-www-form-urlencoded");
    assert(rLogin1 && rLogin1->status == 302);
    assert(rLogin1->get_header_value("Location") == "/main");
    const std::string set_cookie1 = rLogin1->get_header_value("Set-Cookie");
    assert(set_cookie1.find("HttpOnly") != std::string::npos);
    assert(set_cookie1.find("SameSite=Lax") != std::string::npos);
    const std::string token1 = get_cookie_value(set_cookie1, "token");
    assert(token1.size() >= 32);

    std::string rotated_pin;
    {
        std::lock_guard<std::mutex> lk(authentic_pin_mutex);
        rotated_pin = authentic_pin;
    }
    assert(rotated_pin != "654321");
    // New PIN must NOT be logged to server log stream
    assert(log_capture.str().find(rotated_pin) == std::string::npos);

    auto rLogin2 = cli.Post("/start", "pin=" + rotated_pin, "application/x-www-form-urlencoded");
    assert(rLogin2 && rLogin2->status == 302);
    const std::string token2 = get_cookie_value(rLogin2->get_header_value("Set-Cookie"), "token");
    assert(token2.size() >= 32 && token2 != token1);

    // GET /start with valid HttpOnly cookie redirects to /main
    auto rStartAuthed = cli.Get("/start", httplib::Headers{ { "Cookie", "token=" + token1 } });
    assert(rStartAuthed && rStartAuthed->status == 302);
    assert(rStartAuthed->get_header_value("Location") == "/main");

    // GET /logout must NOT revoke session (returns 405 Method Not Allowed)
    auto rGetLogout = cli.Get("/logout", httplib::Headers{ { "Cookie", "token=" + token1 } });
    assert(rGetLogout && rGetLogout->status == 405);
    assert(auth::validate_session(token1));

    // CSRF checks: cross-origin Origin / Referer / Sec-Fetch-Site must return 403
    const std::string host_val = "127.0.0.1:" + std::to_string(port);
    {
        auto rCsrfOrigin = cli.Post("/main/competition/display/start?guid=00000000-0000-0000-0000-000000000000",
            httplib::Headers{
                { "Cookie", "token=" + token1 },
                { "Host", host_val },
                { "Origin", "http://evil.example" }
            },
            "", "application/x-www-form-urlencoded");
        auto j = ParseJsonApiResponse(rCsrfOrigin);
        assert(rCsrfOrigin->status == 403 && j["ok"] == false && j["error"] == "csrf_forbidden");
    }
    {
        auto rCsrfNull = cli.Post("/main/competition/display/start?guid=00000000-0000-0000-0000-000000000000",
            httplib::Headers{
                { "Cookie", "token=" + token1 },
                { "Host", host_val },
                { "Origin", "null" }
            },
            "", "application/x-www-form-urlencoded");
        assert(rCsrfNull && rCsrfNull->status == 403);
    }
    {
        auto rCsrfReferer = cli.Post("/logout",
            httplib::Headers{
                { "Cookie", "token=" + token1 },
                { "Host", host_val },
                { "Referer", "http://evil.example/attack.html" }
            },
            "", "application/x-www-form-urlencoded");
        assert(rCsrfReferer && rCsrfReferer->status == 403);
        assert(auth::validate_session(token1));
    }
    {
        auto rCsrfFetchSite = cli.Post("/logout",
            httplib::Headers{
                { "Cookie", "token=" + token1 },
                { "Host", host_val },
                { "Sec-Fetch-Site", "cross-site" }
            },
            "", "application/x-www-form-urlencoded");
        assert(rCsrfFetchSite && rCsrfFetchSite->status == 403);
        assert(auth::validate_session(token1));
    }
    // Same-origin POST /logout revokes token1 while keeping token2 active
    auto rPostLogout = cli.Post("/logout",
        httplib::Headers{
            { "Cookie", "token=" + token1 },
            { "Host", host_val },
            { "Origin", "http://" + host_val },
            { "Sec-Fetch-Site", "same-origin" }
        },
        "", "application/x-www-form-urlencoded");
    assert(rPostLogout && rPostLogout->status == 302);
    assert(rPostLogout->get_header_value("Location") == "/");
    assert(rPostLogout->get_header_value("Set-Cookie").find("Max-Age=0") != std::string::npos);

    // token1 is now dead; token2 stays valid
    assert(!auth::validate_session(token1));
    assert(auth::validate_session(token2));
    auto rApiRevoked = cli.Post("/main/competition/display/start?guid=00000000-0000-0000-0000-000000000000",
        httplib::Headers{ { "Cookie", "token=" + token1 } }, "", "application/x-www-form-urlencoded");
    assert(rApiRevoked && rApiRevoked->status == 401);
    auto rMainRevoked = cli.Get("/main", httplib::Headers{ { "Cookie", "token=" + token1 } });
    assert(rMainRevoked && rMainRevoked->body.find("window.location.href = \"/\"") != std::string::npos);
    assert(rMainRevoked->get_header_value("Set-Cookie").find("Max-Age=0") != std::string::npos);

    auto rMain2 = cli.Get("/main", httplib::Headers{ { "Cookie", "token=" + token2 } });
    assert(rMain2 && rMain2->status == 200);

    auth::revoke_all_sessions();
    auth::reset_login_rate_limit();
}

static void TestPayloadLimitsAndExceptionHandler()
{
    auth::revoke_all_sessions();
    httplib::Server svr;
    responder_http::configure_server_defaults(svr);

    login_handler lh;
    competition_start_handler csh;
    lh.set_handler(svr);
    csh.set_handler(svr);

    responder_http::register_json_api_route("/main/competition/display/boom-api");
    svr.Get("/boom-html", [](const httplib::Request&, httplib::Response&) {
        throw std::runtime_error("secret_internal_path_C:\\sensitive\\db");
    });
    svr.Post("/main/competition/display/boom-api", [](const httplib::Request&, httplib::Response&) {
        throw std::runtime_error("secret_internal_api_exception");
    });

    int port = svr.bind_to_any_port("127.0.0.1");
    assert(port > 0);
    std::thread server_thread([&]() { svr.listen_after_bind(); });
    struct ServerStopper {
        httplib::Server& s;
        std::thread& t;
        ~ServerStopper() {
            s.stop();
            if (t.joinable()) t.join();
        }
    } stopper{ svr, server_thread };
    svr.wait_until_ready();

    std::ostringstream log_capture;
    std::streambuf* prev_cout = std::cout.rdbuf(log_capture.rdbuf());
    struct CoutRestorer {
        std::streambuf* prev;
        ~CoutRestorer() { std::cout.rdbuf(prev); }
    } restorer{ prev_cout };

    httplib::Client cli("127.0.0.1", port);
    cli.set_read_timeout(5, 0);

    // 1. Unauthenticated oversized POST on protected JSON route -> 401 immediately BEFORE reading 32MB body
    {
        SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        assert(sock != INVALID_SOCKET);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<u_short>(port));
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        assert(connect(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0);
        const std::string raw_req =
            "POST /main/competition/display/start?guid=00000000-0000-0000-0000-000000000000 HTTP/1.1\r\n"
            "Host: 127.0.0.1:" + std::to_string(port) + "\r\n"
            "Connection: close\r\n"
            "Content-Type: application/x-www-form-urlencoded\r\n"
            "Content-Length: 33554432\r\n"
            "\r\n";
        assert(send(sock, raw_req.data(), static_cast<int>(raw_req.size()), 0) == static_cast<int>(raw_req.size()));
        std::string raw_resp;
        char buf[2048];
        int n = 0;
        while ((n = recv(sock, buf, sizeof(buf), 0)) > 0)
            raw_resp.append(buf, static_cast<size_t>(n));
        closesocket(sock);
        assert(raw_resp.find("401") != std::string::npos);
        assert(raw_resp.find("\"unauthorized\"") != std::string::npos);
    }

    // 2. Oversized POST on /start -> 413 immediately BEFORE reading body
    {
        SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        assert(sock != INVALID_SOCKET);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<u_short>(port));
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        assert(connect(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0);
        const std::string raw_req =
            "POST /start HTTP/1.1\r\n"
            "Host: 127.0.0.1:" + std::to_string(port) + "\r\n"
            "Connection: close\r\n"
            "Content-Type: application/x-www-form-urlencoded\r\n"
            "Content-Length: 131072\r\n"
            "\r\n";
        assert(send(sock, raw_req.data(), static_cast<int>(raw_req.size()), 0) == static_cast<int>(raw_req.size()));
        std::string raw_resp;
        char buf[2048];
        int n = 0;
        while ((n = recv(sock, buf, sizeof(buf), 0)) > 0)
            raw_resp.append(buf, static_cast<size_t>(n));
        closesocket(sock);
        assert(raw_resp.find("413") != std::string::npos);
    }

    // 3. Authenticated oversized POST (> 8MB) on JSON API -> 413 JSON
    const std::string tok = auth::create_session("127.0.0.1");
    {
        std::string too_big(9u * 1024u * 1024u, 'B');
        auto rTooBig = cli.Post("/main/competition/display/start?guid=00000000-0000-0000-0000-000000000000",
            httplib::Headers{ { "Cookie", "token=" + tok } },
            too_big, "application/x-www-form-urlencoded");
        auto j = ParseJsonApiResponse(rTooBig);
        assert(rTooBig->status == 413 && j["ok"] == false && j["error"] == "payload_too_large");
    }

    // 4. Unhandled exception on HTML route -> 500 Chinese error page, no EXCEPTION_WHAT leak
    {
        auto rHtmlErr = cli.Get("/boom-html");
        assert(rHtmlErr && rHtmlErr->status == 500);
        assert(!rHtmlErr->has_header("EXCEPTION_WHAT"));
        assert(rHtmlErr->body.find("secret_internal_path") == std::string::npos);
        assert(rHtmlErr->body.find("服务器内部错误") != std::string::npos);
    }

    // 5. Unhandled exception on JSON API route -> 500 JSON contract, no EXCEPTION_WHAT leak
    {
        auto rApiErr = cli.Post("/main/competition/display/boom-api",
            httplib::Headers{ { "Cookie", "token=" + tok } },
            "", "application/x-www-form-urlencoded");
        auto j = ParseJsonApiResponse(rApiErr);
        assert(rApiErr->status == 500 && j["ok"] == false && j["error"] == "internal_server_error");
        assert(!rApiErr->has_header("EXCEPTION_WHAT"));
        assert(rApiErr->body.find("secret_internal_api_exception") == std::string::npos);
    }

    // Internal details were still logged server-side
    const std::string logs = log_capture.str();
    assert(logs.find("secret_internal_path") != std::string::npos);
    assert(logs.find("secret_internal_api_exception") != std::string::npos);

    auth::revoke_all_sessions();
}

static void TestBindFailureDecommissionedRecovery()
{
    // Bind an occupying server with SO_EXCLUSIVEADDRUSE on an ephemeral port
    httplib::Server blocker;
    blocker.set_socket_options([](SOCKET sock) {
        int opt = 1;
        setsockopt(sock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
            reinterpret_cast<const char*>(&opt), sizeof(opt));
    });
    const int port = blocker.bind_to_any_port("127.0.0.1");
    assert(port > 0);
    std::thread blocker_thread([&]() { blocker.listen_after_bind(); });
    blocker.wait_until_ready();

    httplib::Server retry_svr;
    retry_svr.set_socket_options([](SOCKET sock) {
        int opt = 1;
        setsockopt(sock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
            reinterpret_cast<const char*>(&opt), sizeof(opt));
    });
    retry_svr.Get("/ping", [](const httplib::Request&, httplib::Response& res) {
        res.set_content("pong", "text/plain");
    });

    // First attempt while port is occupied must fail (and internally marks is_decommissioned = true)
    assert(!retry_svr.listen("127.0.0.1", port));

    // Release the occupying port
    blocker.stop();
    blocker_thread.join();

    // Without stop(), retry_svr would remain permanently decommissioned;
    // calling stop() resets is_decommissioned so retry succeeds.
    retry_svr.stop();
    std::thread retry_thread([&]() {
        assert(retry_svr.listen("127.0.0.1", port));
    });
    retry_svr.wait_until_ready();

    httplib::Client cli("127.0.0.1", port);
    auto res = cli.Get("/ping");
    assert(res && res->status == 200 && res->body == "pong");

    retry_svr.stop();
    retry_thread.join();
}

static void TestIssue43BankProtections(const fs::path& workdir)
{
    auto utf8_to_path = [](const std::string& utf8) -> fs::path {
        if (utf8.empty())
            return fs::path();
        int wide_len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
        if (wide_len <= 0)
            return fs::path(utf8);
        std::wstring wide(static_cast<size_t>(wide_len), L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), wide.data(), wide_len);
        return fs::path(std::move(wide));
    };
    auto path_to_utf8 = [](const fs::path& p) -> std::string {
        const std::wstring w = p.wstring();
        if (w.empty())
            return std::string();
        int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
        if (len <= 0)
            return p.string();
        std::string utf8(static_cast<size_t>(len), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), utf8.data(), len, nullptr, nullptr);
        return utf8;
    };

    const fs::path case_dir = workdir / utf8_to_path("issue43_\xe6\xb5\x8b\xe8\xaf\x95\xe7\x9b\xae\xe5\xbd\x95");
    const fs::path problems_dir = case_dir / "data" / "problems";
    const fs::path backup_dir = case_dir / "data" / "problems_backup";
    const fs::path upload_dir = case_dir / "data" / "upload_tmp";
    const fs::path comp_dir = case_dir / "data" / "competitions";
    fs::create_directories(problems_dir);
    fs::create_directories(upload_dir);
    fs::create_directories(comp_dir);

    ProblemBankPaths paths;
    paths.problem_dir = path_to_utf8(problems_dir) + "/";
    paths.problem_list_file = path_to_utf8(problems_dir / "problem_list.json");
    paths.backup_dir = path_to_utf8(backup_dir) + "/";
    paths.upload_dir = path_to_utf8(upload_dir) + "/";
    paths.upload_file = path_to_utf8(upload_dir / "upload.txt");
    paths.competitions_dir = path_to_utf8(comp_dir) + "/";

    ProblemBankService svc(paths);
    assert(svc.make_unique_upload_path("web") != svc.make_unique_upload_path("web"));

    problem_list live;
    problem_list unused;
    std::ostringstream log;

    // 1) BOM-prefixed convert succeeds even on UTF-8 Chinese path
    const fs::path bom_txt = case_dir / utf8_to_path("\xe5\xb8\xa6" "BOM_\xe9\xa2\x98\xe5\xba\x93.txt");
    WriteText(bom_txt,
        "\xEF\xBB\xBF"
        "1 0\r\n"
        "BOM Choice Stem\r\n"
        "A\r\nB\r\nC\r\nD\r\nA\r\n\r\n"
        "2 1\r\nBOM Comp Stem\r\n42\r\n");
    auto resBom = svc.run_convert_unlocked(path_to_utf8(bom_txt), live, unused, log);
    assert(resBom.ok);
    assert(live.choice_problems.size() == 1);
    assert(live.choice_problems[0].first.content == "BOM Choice Stem");
    assert(live.completion_problems.size() == 1);

    // 2) Empty / garbage-only txt must NOT wipe existing bank
    const fs::path empty_txt = case_dir / "empty.txt";
    WriteText(empty_txt, "not_a_problem_header\n\n");
    auto resEmpty = svc.run_convert_unlocked(path_to_utf8(empty_txt), live, unused, log);
    assert(!resEmpty.ok);
    assert(live.choice_problems.size() == 1);
    assert(live.completion_problems.size() == 1);

    // 3) Wide-path save_question adds problem cleanly
    ProblemRecord added{ 0, 0, 1, "Wide Save Stem", "B", { "A", "B", "C", "D" } };
    const int saved_id = svc.save_question(added, ProblemRecord{ 0, 0, 1, "", "", {} }, live, unused, log);
    assert(saved_id == 2);
    assert(live.choice_problems.size() == 2);

    // 4) return_problems_unlocked refuses mismatched problem content (same ID, different stem)
    {
        problem_list drawn_elsewhere;
        problem_choice old_item;
        old_item.id = 1;
        old_item.complexity = 1;
        old_item.content = "DIFFERENT_STALE_CONTENT";
        old_item.options = { "A", "B", "C", "D" };
        old_item.answer = "A";
        drawn_elsewhere.choice_problems.emplace_back(old_item, 1);

        live.choice_problems[0].second = 1;
        unused = live;
        unused.remove_used();
        assert(svc.return_problems_unlocked(drawn_elsewhere, live, unused) == 0);
        assert(live.choice_problems[0].second == 1);
        live.choice_problems[0].second = 0;
        live.save(paths.problem_list_file);
        unused = live;
        unused.remove_used();
    }

    // 5) Blocking competitions guard: ONGOING, PAUSED, or FINISHED-with-drawn-problems block convert & dedup,
    //    while merge still works; after deleting/clearing the blocking competition, convert & dedup work again.
    const std::string g1 = "11111111-1111-1111-1111-111111111111";
    const fs::path g1_dir = comp_dir / g1;
    fs::create_directories(g1_dir);
    WriteText(comp_dir / "list.json", json::array({ g1 }).dump());
    WriteText(g1_dir / "competition.json", json({
        { "guid", g1 },
        { "name", "Active Match" },
        { "competition_status", static_cast<int>(competition::ONGOING) }
    }).dump());
    WriteText(g1_dir / "problems.json", json({
        { "choice_problems", json::array() },
        { "completion_problems", json::array() },
        { "info_problems", json::array() }
    }).dump());

    const fs::path merge_txt = case_dir / "merge_one.txt";
    WriteText(merge_txt, "1 2\nMerged Info Stem\nL1\nL2\nL3\nL4\nANS\n");

    auto resConvBlocked1 = svc.run_convert_unlocked(path_to_utf8(bom_txt), live, unused, log);
    assert(!resConvBlocked1.ok && resConvBlocked1.summary.find("禁止执行") != std::string::npos);
    auto resDedupBlocked1 = svc.run_dedup_unlocked(live, unused, log);
    assert(!resDedupBlocked1.ok && resDedupBlocked1.summary.find("禁止执行") != std::string::npos);
    auto resMergeAllowed = svc.run_merge_unlocked(path_to_utf8(merge_txt), live, unused, log);
    assert(resMergeAllowed.ok && live.info_problems.size() == 1);

    WriteText(g1_dir / "competition.json", json({
        { "guid", g1 },
        { "name", "Paused Match" },
        { "competition_status", static_cast<int>(competition::PAUSED) }
    }).dump());
    assert(!svc.run_convert_unlocked(path_to_utf8(bom_txt), live, unused, log).ok);
    assert(!svc.run_dedup_unlocked(live, unused, log).ok);

    WriteText(g1_dir / "competition.json", json({
        { "guid", g1 },
        { "name", "Finished Drawn Match" },
        { "competition_status", static_cast<int>(competition::FINISHED) }
    }).dump());
    WriteText(g1_dir / "problems.json", json({
        { "choice_problems", json::array({ json::array({ 1, 1 }) }) },
        { "completion_problems", json::array() },
        { "info_problems", json::array() }
    }).dump());
    assert(!svc.run_convert_unlocked(path_to_utf8(bom_txt), live, unused, log).ok);
    assert(!svc.run_dedup_unlocked(live, unused, log).ok);

    fs::remove_all(g1_dir);
    WriteText(comp_dir / "list.json", "[]");
    auto resDedupUnblocked = svc.run_dedup_unlocked(live, unused, log);
    assert(resDedupUnblocked.ok);

    // 6) problem_list::load drops broken entries (no id=0 dummy insertion) & save refuses id <= 0
    {
        const fs::path bad_dir = case_dir / "bad_bank";
        fs::create_directories(bad_dir);
        WriteText(bad_dir / "problem_list.json",
            R"({"choice_problems":[[0,0],[99,0]],"completion_problems":[],"info_problems":[]})");
        problem_list broken;
        std::ostringstream warn_log;
        assert(!broken.load(path_to_utf8(bad_dir / "problem_list.json"), warn_log, path_to_utf8(bad_dir)));
        assert(broken.choice_problems.empty());

        problem_list zero_id;
        zero_id.choice_problems.emplace_back(problem_choice{}, 0);
        bool save_threw = false;
        try
        {
            zero_id.save(path_to_utf8(bad_dir / "should_fail.json"));
        }
        catch (const std::exception&)
        {
            save_threw = true;
        }
        assert(save_threw);
    }
}

static void TestIssue44ListConcurrencyUtf8AndGuidCase(const fs::path& workdir)
{
    assert(is_valid_utf8("ValidUTF8_\xe4\xb8\xad\xe6\x96\x87"));
    assert(!is_valid_utf8("\xFF"));
    assert(!is_valid_utf8("\xED\xA0\x80"));
    assert(!is_valid_utf8(std::string("a\0b", 3)));

    const fs::path case_dir = workdir / "issue44_list_guid";
    fs::create_directories(case_dir / "data" / "problems");
    fs::create_directories(case_dir / "data" / "competitions");

    struct CwdGuard {
        fs::path prev;
        ~CwdGuard() {
            std::error_code ec;
            fs::current_path(prev, ec);
        }
    } cwd_guard{ fs::current_path() };
    fs::current_path(case_dir);

    // 1) competition::save() returns false on invalid UTF-8 without creating corrupt file
    {
        competition invalid_c;
        invalid_c.guid = "AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE";
        invalid_c.name = "\xFF";
        invalid_c.teams = { { "T1", 'A' }, { "T2", 'B' } };
        assert(!invalid_c.save());
        assert(!fs::exists(case_dir / "data" / "competitions" / invalid_c.guid / "competition.json"));
    }

    // 2) Case-insensitive mutex sharing
    {
        auto m1 = get_competition_mutex("e9ce221d-2a29-4324-be4a-dd6861a189a7");
        auto m2 = get_competition_mutex("E9CE221D-2A29-4324-BE4A-DD6861A189A7");
        assert(m1.get() == m2.get());
        m1.reset();
        m2.reset();
        remove_competition_mutex("E9CE221D-2A29-4324-BE4A-DD6861A189A7");
    }

    main_page mph;
    new_competition_handler nch;
    competition_detail_page cdp;
    competition_edit_handler ceh;
    competition_delete_handler cdh;
    competition_copy_handler cch;
    competition_start_handler csh;

    httplib::Server svr;
    mph.set_handler(svr);
    nch.set_handler(svr);
    cdp.set_handler(svr);
    ceh.set_handler(svr);
    cdh.set_handler(svr);
    cch.set_handler(svr);
    csh.set_handler(svr);

    const int port = svr.bind_to_any_port("127.0.0.1");
    assert(port > 0);
    std::thread server_thread([&]() { svr.listen_after_bind(); });
    struct ServerStopper {
        httplib::Server& svr;
        std::thread& t;
        ~ServerStopper() {
            svr.stop();
            if (t.joinable()) t.join();
        }
    } stopper{ svr, server_thread };
    svr.wait_until_ready();

    httplib::Client cli("127.0.0.1", port);
    httplib::Headers hdrs = { { "Cookie", "token=" + GetTestSessionToken() } };

    // 3) Invalid UTF-8 (%FF) and discontinuous/invalid teamName keys are rejected before save & list.json
    {
        auto rBadUtf8 = cli.Post("/main/competition/new", hdrs,
            "name=%FF&description=Ok&choiceCount=0&completionCount=0&infoCount=0&teamName1=A&teamName2=B",
            "application/x-www-form-urlencoded");
        assert(rBadUtf8 && rBadUtf8->status == 200);
        assert(rBadUtf8->body.find("创建比赛失败") != std::string::npos);

        auto rGapTeam = cli.Post("/main/competition/new", hdrs,
            "name=GapTeams&choiceCount=0&completionCount=0&infoCount=0&teamName1=A&teamName3=B",
            "application/x-www-form-urlencoded");
        assert(rGapTeam && rGapTeam->status == 200);
        assert(rGapTeam->body.find("创建比赛失败") != std::string::npos);

        auto rExtraTeam = cli.Post("/main/competition/new", hdrs,
            "name=ExtraTeam&choiceCount=0&completionCount=0&infoCount=0&teamName1=A&teamName2=B&teamNameFoo=X",
            "application/x-www-form-urlencoded");
        assert(rExtraTeam && rExtraTeam->status == 200);
        assert(rExtraTeam->body.find("创建比赛失败") != std::string::npos);

        assert(load_competition_list("data/competitions/list.json").empty());
    }

    // 4) 24-concurrent creates and 24-concurrent deletes must not lose updates or leave ghost entries
    {
        constexpr int kWorkers = 24;
        std::vector<std::string> guids(kWorkers);
        std::vector<std::thread> workers;
        for (int i = 0; i < kWorkers; ++i)
        {
            workers.emplace_back([&, i]() {
                httplib::Client tcli("127.0.0.1", port);
                std::string body = "name=Concurrent_" + std::to_string(i)
                    + "&description=D&choiceCount=0&completionCount=0&infoCount=0&teamName1=T1&teamName2=T2";
                auto r = tcli.Post("/main/competition/new", hdrs, body, "application/x-www-form-urlencoded");
                assert(r && r->status == 200);
                const std::string marker = "guid=";
                const size_t pos = r->body.find(marker);
                assert(pos != std::string::npos);
                const size_t end_pos = r->body.find('"', pos + marker.size());
                assert(end_pos != std::string::npos);
                guids[i] = r->body.substr(pos + marker.size(), end_pos - (pos + marker.size()));
            });
        }
        for (auto& t : workers) t.join();
        assert(load_competition_list("data/competitions/list.json").size() == kWorkers);

        workers.clear();
        for (int i = 0; i < kWorkers; ++i)
        {
            workers.emplace_back([&, i]() {
                httplib::Client tcli("127.0.0.1", port);
                auto r = tcli.Post(("/main/competition/delete?guid=" + guids[i]).c_str(), hdrs, "", "application/x-www-form-urlencoded");
                assert(r && r->status == 200 && ParseJsonApiResponse(r)["ok"] == true);
            });
        }
        for (auto& t : workers) t.join();
        assert(load_competition_list("data/competitions/list.json").empty());
    }

    // 5) GUID case-insensitive lookup, copy, delete, save()-failure 500, and main page corrupt entry skip
    {
        auto rCreate = cli.Post("/main/competition/new", hdrs,
            "name=CaseMatch&description=D&choiceCount=0&completionCount=0&infoCount=0&teamName1=Alpha&teamName2=Beta",
            "application/x-www-form-urlencoded");
        assert(rCreate && rCreate->status == 200);
        const std::string marker = "guid=";
        const size_t pos = rCreate->body.find(marker);
        const size_t end_pos = rCreate->body.find('"', pos + marker.size());
        const std::string guid_upper = rCreate->body.substr(pos + marker.size(), end_pos - (pos + marker.size()));
        std::string guid_lower = guid_upper;
        for (char& ch : guid_lower)
        {
            if (ch >= 'A' && ch <= 'Z')
                ch = static_cast<char>(ch - 'A' + 'a');
        }

        // Detail via lowercase GUID works and renders uppercase canonical links
        auto rDetailLower = cli.Get(("/main/competition/detail?guid=" + guid_lower).c_str(), hdrs);
        assert(rDetailLower && rDetailLower->status == 200 && rDetailLower->body.find("CaseMatch") != std::string::npos);

        // Save failure on competition_start returns 500 without changing on-disk status
        const fs::path comp_json_path = case_dir / "data" / "competitions" / guid_upper / "competition.json";
        assert(SetFileAttributesW(comp_json_path.c_str(), FILE_ATTRIBUTE_READONLY));
        auto rStartFail = cli.Post(("/main/competition/display/start?guid=" + guid_lower).c_str(), hdrs, "", "application/x-www-form-urlencoded");
        SetFileAttributesW(comp_json_path.c_str(), FILE_ATTRIBUTE_NORMAL);
        assert(rStartFail && rStartFail->status == 500);
        assert(ParseJsonApiResponse(rStartFail)["error"] == "failed to save competition");

        // Delete using lowercase GUID removes both folder and uppercase list.json entry
        auto rDelLower = cli.Post(("/main/competition/delete?guid=" + guid_lower).c_str(), hdrs, "", "application/x-www-form-urlencoded");
        assert(rDelLower && rDelLower->status == 200 && ParseJsonApiResponse(rDelLower)["ok"] == true);
        assert(!fs::exists(case_dir / "data" / "competitions" / guid_upper));
        assert(load_competition_list("data/competitions/list.json").empty());

        // Main page renders actionable corrupt cleanup row (M11) and reports warning hint
        const std::string bad_guid = "DEAD0000-0000-0000-0000-000000000001";
        fs::create_directories(case_dir / "data" / "competitions" / bad_guid);
        WriteText(case_dir / "data" / "competitions" / bad_guid / "competition.json",
            R"({"name":"","description":"","teams":[],"competition_status":0})");
        assert(save_competition_list("data/competitions/list.json", { bad_guid }));
        auto rMain = cli.Get("/main", hdrs);
        assert(rMain && rMain->status == 200);
        assert(rMain->body.find(bad_guid) != std::string::npos);
        assert(rMain->body.find("记录损坏") != std::string::npos);
        assert(rMain->body.find("强制清理") != std::string::npos);
        assert(rMain->body.find("/main/competition/display?guid=" + bad_guid) == std::string::npos);
        assert(rMain->body.find("发现 1 条损坏或无法读取的比赛记录") != std::string::npos);
    }
}

static void TestIssue45PauseScoreSentinelAndReshow(const fs::path& workdir)
{
    const fs::path case_dir = workdir / "issue45_pause_score_reshow";
    fs::create_directories(case_dir / "data" / "problems");
    fs::create_directories(case_dir / "data" / "competitions");

    struct CwdGuard {
        fs::path prev;
        ~CwdGuard() {
            std::error_code ec;
            fs::current_path(prev, ec);
        }
    } cwd_guard{ fs::current_path() };
    fs::current_path(case_dir);

    const fs::path bank_txt = case_dir / "bank45.txt";
    WriteText(bank_txt,
        "1 0\nQ1 Drawn\nA\nB\nC\nD\nA\n\n"
        "1 0\nQ2 Unowned\nA\nB\nC\nD\nB\n");
    std::ostringstream log;
    assert(problem_list::convert(bank_txt.string(), "data/problems/", log));
    assert(pl.load("data/problems/problem_list.json", log));
    pl_unused = pl;
    pl_unused.remove_used();

    new_competition_handler nch;
    competition_start_handler csh;
    competition_pause_handler cph;
    competition_resume_handler crh;
    competition_finish_handler cfh;
    competition_enddisplay_handler cdeh;
    competition_display_page cdpage;
    competition_display_session_handler cdsh;
    competition_display_problem_handler cdph;
    competition_display_scores_handler cdscores;

    httplib::Server svr;
    nch.set_handler(svr);
    csh.set_handler(svr);
    cph.set_handler(svr);
    crh.set_handler(svr);
    cfh.set_handler(svr);
    cdeh.set_handler(svr);
    cdpage.set_handler(svr);
    cdsh.set_handler(svr);
    cdph.set_handler(svr);
    cdscores.set_handler(svr);

    const int port = svr.bind_to_any_port("127.0.0.1");
    assert(port > 0);
    std::thread server_thread([&]() { svr.listen_after_bind(); });
    struct ServerStopper {
        httplib::Server& svr;
        std::thread& t;
        ~ServerStopper() {
            svr.stop();
            if (t.joinable()) t.join();
        }
    } stopper{ svr, server_thread };
    svr.wait_until_ready();

    httplib::Client cli("127.0.0.1", port);
    httplib::Headers hdrs = { { "Cookie", "token=" + GetTestSessionToken() } };

    auto rCreate = cli.Post("/main/competition/new", hdrs,
        "name=Issue45Comp&description=D&choiceCount=1&completionCount=0&infoCount=0&teamName1=Alpha&teamName2=Beta",
        "application/x-www-form-urlencoded");
    assert(rCreate && rCreate->status == 200);
    const std::string marker = "guid=";
    const size_t pos = rCreate->body.find(marker);
    const size_t end_pos = rCreate->body.find('"', pos + marker.size());
    const std::string guid = rCreate->body.substr(pos + marker.size(), end_pos - (pos + marker.size()));

    assert(cli.Post(("/main/competition/display/start?guid=" + guid).c_str(), hdrs, "", "application/x-www-form-urlencoded")->status == 200);

    // 1) Draw one problem (Q_drawn), reject reshow for the other un-drawn problem (Q_unowned)
    auto rDraw = cli.Post(("/main/competition/display/problem?guid=" + guid + "&type=0").c_str(), hdrs, "", "application/x-www-form-urlencoded");
    auto jDraw = ParseJsonApiResponse(rDraw);
    assert(rDraw->status == 200 && jDraw["ok"] == true);
    const int drawn_id = jDraw["data"]["id"].get<int>();
    const int unowned_id = (drawn_id == 1) ? 2 : 1;

    auto rUnowned = cli.Post(("/main/competition/display/problem?guid=" + guid + "&reshow=1&type=0&id=" + std::to_string(unowned_id)).c_str(),
        hdrs, "", "application/x-www-form-urlencoded");
    assert(rUnowned && rUnowned->status == 403 && ParseJsonApiResponse(rUnowned)["error"] == "problem not in competition");

    auto rOwned = cli.Post(("/main/competition/display/problem?guid=" + guid + "&reshow=1&type=0&id=" + std::to_string(drawn_id)).c_str(),
        hdrs, "", "application/x-www-form-urlencoded");
    assert(rOwned && rOwned->status == 200 && ParseJsonApiResponse(rOwned)["ok"] == true);

    // 2) Scores: reject -2..-10000 with 400; accept 0..10000 and -1 elimination sentinel
    auto rBadNeg2 = cli.Post(("/main/competition/display/scores?guid=" + guid + "&team=0&score=-2").c_str(),
        hdrs, "", "application/x-www-form-urlencoded");
    assert(rBadNeg2 && rBadNeg2->status == 400);
    auto rBadNeg100 = cli.Post(("/main/competition/display/scores?guid=" + guid + "&team=0&score=-100").c_str(),
        hdrs, "", "application/x-www-form-urlencoded");
    assert(rBadNeg100 && rBadNeg100->status == 400);
    auto rZero = cli.Post(("/main/competition/display/scores?guid=" + guid + "&team=0&score=0").c_str(),
        hdrs, "", "application/x-www-form-urlencoded");
    assert(rZero && rZero->status == 200);
    auto rElim = cli.Post(("/main/competition/display/scores?guid=" + guid + "&team=1&score=-1").c_str(),
        hdrs, "", "application/x-www-form-urlencoded");
    assert(rElim && rElim->status == 200 && ParseJsonApiResponse(rElim)["data"]["score"] == -1);

    // 3) True pause preserves session.json, pauses active timer, and restores on resume
    const std::string state_json = json({ { "round_count", 4 }, { "round_team", 1 }, { "selected_team", 2 } }).dump();
    auto rSync = cli.Post("/main/competition/display/session", hdrs,
        "guid=" + guid + "&state=" + EncodeFormComponent(state_json) + "&timer_action=start&timer_duration=20&timer_mode=1",
        "application/x-www-form-urlencoded");
    assert(rSync && rSync->status == 200);

    auto rPause = cli.Post(("/main/competition/display/enddisplay?guid=" + guid + "&action=0").c_str(),
        hdrs, "", "application/x-www-form-urlencoded");
    assert(rPause && rPause->status == 200);

    const fs::path sess_path = case_dir / "data" / "competitions" / guid / "session.json";
    assert(fs::exists(sess_path));
    {
        competition_session s;
        assert(s.load(guid, 2));
        assert(s.round_count == 4 && s.selected_team == 2 && s.current_id == drawn_id);
        assert(s.timer_paused == true && s.timer_started_at == 0 && s.timer_remaining > 0 && s.timer_remaining <= 20);
    }

    assert(cli.Post(("/main/competition/display/resume?guid=" + guid).c_str(), hdrs, "", "application/x-www-form-urlencoded")->status == 200);
    auto rDisplay = cli.Get(("/main/competition/display?guid=" + guid).c_str(), hdrs);
    assert(rDisplay && rDisplay->status == 200);
    assert(rDisplay->body.find("var has_initial_session = true;") != std::string::npos);

    // Finish clears session.json
    assert(cli.Post(("/main/competition/display/finish?guid=" + guid).c_str(), hdrs, "", "application/x-www-form-urlencoded")->status == 200);
    assert(!fs::exists(sess_path));
}

static void TestServerCoreStartStopRace(const fs::path& temp_dir)
{
    const fs::path case_dir = temp_dir / "server_core_race";
    fs::create_directories(case_dir / "assets");
    ScopedCurrentDir cwd(case_dir);

    const std::string saved_pin = authentic_pin;
    const problem_list saved_pl = pl;
    const problem_list saved_unused = pl_unused;

    server_core::initialize();
    authentic_pin = "123456";

    // Rapid early-stop races must never hang or poison subsequent stop() calls.
    for (int iter = 0; iter < 12; ++iter)
    {
        server_core::prepare_start();
        std::atomic<bool> start_done{ false };
        std::thread t_start([&]() {
            server_core::start();
            start_done.store(true, std::memory_order_release);
        });

        if (iter % 3 == 1)
            Sleep(1);
        else if (iter % 3 == 2)
            Sleep(3);

        std::atomic<bool> stop_done{ false };
        std::thread t_stop([&]() {
            server_core::stop();
            stop_done.store(true, std::memory_order_release);
        });

        const DWORD deadline = GetTickCount() + 5000;
        while ((!start_done.load(std::memory_order_acquire) || !stop_done.load(std::memory_order_acquire))
            && GetTickCount() < deadline)
        {
            Sleep(5);
        }
        assert(stop_done.load(std::memory_order_acquire));
        assert(start_done.load(std::memory_order_acquire));
        t_stop.join();
        t_start.join();
        assert(!server_core::is_running());
    }

    // After early stops, a clean start + HTTP request + normal stop must still work without deadlock.
    server_core::prepare_start();
    std::atomic<bool> ok_started{ false };
    std::atomic<bool> exited{ false };
    std::thread t_srv([&]() {
        ok_started.store(server_core::start(), std::memory_order_release);
        exited.store(true, std::memory_order_release);
    });
    const DWORD wait_up = GetTickCount() + 2000;
    while (!server_core::is_running() && !exited.load(std::memory_order_acquire) && GetTickCount() < wait_up)
        Sleep(5);

    assert(!exited.load(std::memory_order_acquire));
    assert(server_core::is_running());
    {
        httplib::Client cli("127.0.0.1", server_core::PORT);
        auto res = cli.Get("/start");
        assert(res && res->status == 200);
    }

    server_core::stop();
    const DWORD wait_down = GetTickCount() + 5000;
    while (!exited.load(std::memory_order_acquire) && GetTickCount() < wait_down)
        Sleep(5);
    assert(exited.load(std::memory_order_acquire));
    assert(ok_started.load(std::memory_order_acquire));
    if (t_srv.joinable())
        t_srv.join();
    assert(!server_core::is_running());

    authentic_pin = saved_pin;
    pl = saved_pl;
    pl_unused = saved_unused;
    auth::revoke_all_sessions();
    auth::reset_login_rate_limit();
}

static void TestMetadataOnlyLoadAndSavePreservesProblemsDuringMerge(const fs::path& temp_dir)
{
    const fs::path case_dir = temp_dir / "metadata_only_comp";
    fs::create_directories(case_dir / "data" / "problems");
    fs::create_directories(case_dir / "data" / "competitions");
    ScopedCurrentDir cwd(case_dir);

    problem_list empty_pl;
    empty_pl.save("data/problems/problem_list.json");

    const fs::path src1 = case_dir / "src1.txt";
    WriteText(src1, "1 0\nMetadata Guard Choice 1\nA\nB\nC\nD\nA\n");
    const fs::path src2 = case_dir / "src2.txt";
    WriteText(src2, "1 0\nMetadata Guard Choice 2\nA\nB\nC\nD\nB\n");

    ProblemBankService svc;
    pl = problem_list{};
    pl_unused = problem_list{};
    std::ostringstream log;
    auto conv = svc.run_convert_unlocked(src1.string(), pl, pl_unused, log);
    assert(conv.ok);

    competition c;
    c.guid = competition::generate_guid();
    c.name = "Metadata Race Match";
    c.teams = { { "T1", 'A' }, { "T2", 'B' } };
    c.team_scores = { 0, 0 };
    c.competition_status = competition::ONGOING;
    c.choice_count = 1;
    assert(c.save(true));

    DrawnProblem drawn;
    assert(svc.draw_for_competition_unlocked(
        pl, pl_unused, c.problems, "data/competitions/" + c.guid + "/problems.json", 0, 0, drawn, log) == DrawStatus::Ok);
    c.last_problem_type = drawn.type;
    c.last_problem_id = drawn.id;
    assert(c.save(false));

    // Metadata-only load skips reading data/problems/*.json and never overwrites problems.json
    competition meta_only;
    meta_only.load(c.guid, false);
    assert(!meta_only.problems_loaded);
    assert(meta_only.problems.choice_problems.empty());
    meta_only.name = "Updated Metadata Name";
    assert(meta_only.save()); // even default save_problems=true must not overwrite problems.json when skipped

    // Corrupt problems.json -> load(guid, true) records failure and refuses save(true)
    const fs::path probs_path = case_dir / "data" / "competitions" / c.guid / "problems.json";
    const std::string saved_probs_json = ReadAllText(probs_path);
    WriteText(probs_path, "{corrupt json");
    {
        competition failed;
        failed.load(c.guid, true);
        assert(!failed.problems_loaded);
        assert(!failed.save(true));
        assert(ReadAllText(probs_path) == "{corrupt json");
        assert(failed.save(false));
        assert(ReadAllText(probs_path) == "{corrupt json");
    }
    WriteText(probs_path, saved_probs_json);

    // Full reload still sees drawn choice #1 intact
    {
        competition full_check;
        full_check.load(c.guid, true);
        assert(full_check.problems_loaded);
        assert(full_check.name == "Updated Metadata Name");
        assert(full_check.problems.choice_problems.size() == 1);
        assert(full_check.problems.choice_problems[0].first.id == drawn.id);
    }

    // Concurrent metadata load/save (lock_bank=false simulation) + bank merge preserves problems.json
    std::atomic<bool> merge_failed{ false };
    std::atomic<bool> meta_failed{ false };
    std::mutex comp_mtx;
    std::thread t_meta([&]() {
        for (int i = 0; i < 20; ++i)
        {
            std::lock_guard<std::mutex> lk(comp_mtx);
            competition m;
            m.load(c.guid, false);
            m.name = "Meta Iter " + std::to_string(i);
            if (!m.save(false))
                meta_failed.store(true);
        }
    });
    std::thread t_merge([&]() {
        std::ostringstream mlog;
        auto mres = svc.run_merge_unlocked(src2.string(), pl, pl_unused, mlog);
        if (!mres.ok)
            merge_failed.store(true);
    });
    t_meta.join();
    t_merge.join();
    assert(!merge_failed.load());
    assert(!meta_failed.load());

    competition after_concurrent;
    after_concurrent.load(c.guid, true);
    assert(after_concurrent.problems_loaded);
    assert(after_concurrent.problems.choice_problems.size() == 1);
    assert(after_concurrent.problems.choice_problems[0].first.id == drawn.id);
    assert(pl.choice_problems.size() == 2);
}

static void TestPreRoutingConnectionCloseNoDesync()
{
    auth::revoke_all_sessions();
    httplib::Server svr;
    responder_http::configure_server_defaults(svr);
    competition_start_handler csh;
    csh.set_handler(svr);
    start_page sp;
    sp.set_handler(svr);

    const int port = svr.bind_to_any_port("127.0.0.1");
    assert(port > 0);
    std::thread srv_t([&]() { svr.listen_after_bind(); });
    struct StopGuard {
        httplib::Server& s;
        std::thread& t;
        ~StopGuard() { s.stop(); if (t.joinable()) t.join(); }
    } stopper{ svr, srv_t };
    svr.wait_until_ready();

    auto send_raw_expect_close = [&](const std::string& raw_req, const char* expected_status) {
        SOCKET sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        assert(sock != INVALID_SOCKET);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<u_short>(port));
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        assert(::connect(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);

        DWORD rcv_timeout = 3000;
        ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcv_timeout), sizeof(rcv_timeout));

        const int sent = ::send(sock, raw_req.data(), static_cast<int>(raw_req.size()), 0);
        assert(sent == static_cast<int>(raw_req.size()));

        std::string resp;
        char buf[4096];
        bool closed_by_peer = false;
        while (true)
        {
            const int n = ::recv(sock, buf, sizeof(buf), 0);
            if (n == 0)
            {
                closed_by_peer = true;
                break;
            }
            if (n < 0)
            {
                const int wsa_err = WSAGetLastError();
                if (wsa_err == WSAECONNRESET && !resp.empty())
                {
                    closed_by_peer = true;
                    break;
                }
                assert(false && "Unexpected recv error or timeout (socket stayed open)");
            }
            resp.append(buf, static_cast<size_t>(n));
        }
        ::closesocket(sock);
        assert(closed_by_peer);
        assert(resp.find(expected_status) != std::string::npos);
        std::string lower = resp;
        for (char& ch : lower)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        assert(lower.find("connection: close") != std::string::npos);
    };

    // Unauthenticated large POST /main/... with unread body must close keep-alive socket cleanly
    send_raw_expect_close(
        "POST /main/competition/display/start HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: keep-alive\r\nContent-Length: 2000000\r\n\r\nPARTIAL_BODY",
        "401");

    // Invalid Content-Length must reject 400 with Connection: close
    send_raw_expect_close(
        "POST /start HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: keep-alive\r\nContent-Length: not_a_number\r\n\r\n",
        "400");

    // Oversized /start POST must reject 413 with Connection: close and drain socket cleanly
    send_raw_expect_close(
        "POST /start HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: keep-alive\r\nContent-Length: 100000\r\n\r\npin=123456",
        "413");
}

static void TestMergeNonContiguousIdsValidationAndBlocking(const fs::path& temp_dir)
{
    const fs::path case_dir = temp_dir / "merge_sparse_and_blocking";
    fs::create_directories(case_dir / "data" / "problems");
    fs::create_directories(case_dir / "data" / "competitions");
    ScopedCurrentDir cwd(case_dir);

    // 1) Sparse IDs [1, 3] in target -> merge assigns max_id + 1 = 4 (not target.size() + 1 = 3)
    problem_list target;
    problem_choice c1; c1.id = 1; c1.complexity = 1; c1.content = "Q1"; c1.options = { "A","B","C","D" }; c1.answer = "A";
    problem_choice c3; c3.id = 3; c3.complexity = 1; c3.content = "Q3"; c3.options = { "A","B","C","D" }; c3.answer = "C";
    target.choice_problems.emplace_back(c1, 0);
    target.choice_problems.emplace_back(c3, 1);

    problem_list incoming;
    problem_choice inc; inc.id = 1; inc.complexity = 2; inc.content = "Q4"; inc.options = { "A","B","C","D" }; inc.answer = "D";
    incoming.choice_problems.emplace_back(inc, 0);

    std::ostringstream log;
    bank_ops::merge_problem_lists(target, incoming, log);
    assert(target.choice_problems.size() == 3);
    assert(target.choice_problems[2].first.id == 4);

    // 2) Duplicate IDs inside problem_list.json are skipped cleanly on load (returns false to report integrity warning)
    {
        c1.save("data/problems/choice_1.json");
        WriteText(case_dir / "data" / "problems" / "problem_list.json",
            R"({"choice_problems":[[1,0],[1,1]],"completion_problems":[],"info_problems":[]})");
        problem_list dedup_index;
        std::ostringstream ilog;
        assert(!dedup_index.load("data/problems/problem_list.json", ilog, "data/problems/"));
        assert(dedup_index.choice_problems.size() == 1);
        assert(dedup_index.choice_problems[0].second == 0);
    }

    // 3) Empty-content txt / invalid UTF-8 rejected cleanly on merge and stream parse
    {
        ProblemBankService svc;
        pl = target;
        pl_unused = target;
        pl_unused.remove_used();
        pl.save("data/problems/problem_list.json");
        c1.save("data/problems/choice_1.json");
        c3.save("data/problems/choice_3.json");
        problem_choice c4 = target.choice_problems[2].first;
        c4.save("data/problems/choice_4.json");

        const fs::path blank_txt = case_dir / "blank.txt";
        WriteText(blank_txt, "\n   \r\n");
        std::ostringstream mlog;
        auto blank_res = svc.run_merge_unlocked(blank_txt.string(), pl, pl_unused, mlog);
        assert(!blank_res.ok);
        assert(pl.choice_problems.size() == 3);

        std::istringstream gbk_header("\xB1\xEA\xCC\xE2\r\n");
        problem_list parsed;
        assert(!bank_ops::parse_problems_stream(gbk_header, parsed, mlog, false));

        std::istringstream gbk_body("1 1\nValid Header With \xB1\xEA Body\nAns\n");
        assert(!bank_ops::parse_problems_stream(gbk_body, parsed, mlog, false));
    }

    // 4) Empty bank directory allows adding first question without backup failure, and invalid level throws
    {
        const fs::path fresh_dir = case_dir / "fresh_bank";
        fs::create_directories(fresh_dir);
        ProblemBankPaths fresh_paths;
        fresh_paths.problem_dir = (fresh_dir / "problems").string() + "/";
        fresh_paths.problem_list_file = (fresh_dir / "problems" / "problem_list.json").string();
        fresh_paths.backup_dir = (fresh_dir / "backup").string() + "/";
        fresh_paths.upload_dir = (fresh_dir / "upload").string() + "/";
        fresh_paths.upload_file = (fresh_dir / "upload" / "u.txt").string();
        fresh_paths.competitions_dir = (fresh_dir / "comps").string() + "/";
        ProblemBankService fresh_svc(fresh_paths);

        problem_list fresh_live, fresh_unused;
        ProblemRecord invalid_level;
        invalid_level.type = 1;
        invalid_level.level = 5;
        invalid_level.stem = "Bad level";
        invalid_level.answer = "A";
        bool threw = false;
        try {
            fresh_svc.save_question(invalid_level, ProblemRecord{}, fresh_live, fresh_unused);
        } catch (const std::exception&) {
            threw = true;
        }
        assert(threw);

        ProblemRecord first_q;
        first_q.type = 1;
        first_q.level = 2;
        first_q.stem = "First Completion Question";
        first_q.answer = "42";
        const int new_id = fresh_svc.save_question(first_q, ProblemRecord{}, fresh_live, fresh_unused);
        assert(new_id == 1);
        assert(fs::exists(fresh_dir / "problems" / "problem_list.json"));
        assert(fs::exists(fresh_dir / "problems" / "completion_1.json"));
    }

    // 5) Corrupt competition.json or problems.json fails closed in blocking check (convert & dedup)
    {
        const std::string g = competition::generate_guid();
        const fs::path comp_d = case_dir / "data" / "competitions" / g;
        fs::create_directories(comp_d);
        WriteText(case_dir / "data" / "competitions" / "list.json", json::array({ g }).dump());
        WriteText(comp_d / "competition.json", "{corrupt");

        ProblemBankService svc;
        problem_list l = target, u = target;
        u.remove_used();
        std::ostringstream blog;
        const fs::path valid_txt = case_dir / "valid.txt";
        WriteText(valid_txt, "1 1\nNew Q\nAns\n");
        auto res = svc.run_convert_unlocked(valid_txt.string(), l, u, blog);
        assert(!res.ok);
        assert(res.summary.find("阻止") != std::string::npos);

        auto dedup_res = svc.run_dedup_unlocked(l, u, blog);
        assert(!dedup_res.ok);
        assert(dedup_res.summary.find("阻止") != std::string::npos);
    }
}

static void TestDeleteAndDrawRollbackAtomicity(const fs::path& temp_dir)
{
    const fs::path case_dir = temp_dir / "delete_draw_atomicity";
    fs::create_directories(case_dir / "data" / "problems");
    fs::create_directories(case_dir / "data" / "competitions");
    ScopedCurrentDir cwd(case_dir);

    problem_list empty_pl;
    empty_pl.save("data/problems/problem_list.json");
    const fs::path src = case_dir / "src.txt";
    WriteText(src, "1 0\nRollback Atomic Q\nA\nB\nC\nD\nA\n");

    ProblemBankService svc;
    pl = problem_list{};
    pl_unused = problem_list{};
    std::ostringstream log;
    assert(svc.run_convert_unlocked(src.string(), pl, pl_unused, log).ok);

    competition c;
    c.guid = competition::generate_guid();
    c.name = "Atomic Rollback Comp";
    c.teams = { { "Alpha", 'A' }, { "Beta", 'B' } };
    c.team_scores = { 0, 0 };
    c.competition_status = competition::PAUSED;
    c.choice_count = 1;
    assert(c.save(true));
    assert(update_competition_list("data/competitions/list.json", [&](std::vector<std::string>& ids) {
        ids.push_back(c.guid);
    }));

    // 1) Draw fails metadata callback -> rolls back both problems.json and problem_list.json on disk
    {
        DrawnProblem d;
        bool threw = false;
        try {
            svc.draw_for_competition_unlocked(
                pl, pl_unused, c.problems, "data/competitions/" + c.guid + "/problems.json",
                0, 0, d, log, [](int, int) { return false; });
        } catch (const std::exception&) {
            threw = true;
        }
        assert(threw);
        assert(pl.choice_problems[0].second == 0);
        assert(c.problems.choice_problems.empty());

        problem_list disk_pl, disk_comp_pl;
        assert(disk_pl.load("data/problems/problem_list.json"));
        assert(disk_pl.choice_problems[0].second == 0);
        assert(disk_comp_pl.load("data/competitions/" + c.guid + "/problems.json"));
        assert(disk_comp_pl.choice_problems.empty());
    }

    // 2) Draw succeeds, then lock competition directory to force /delete move failure -> must keep list.json and used=1 intact
    {
        DrawnProblem d;
        assert(svc.draw_for_competition_unlocked(
            pl, pl_unused, c.problems, "data/competitions/" + c.guid + "/problems.json",
            0, 0, d, log) == DrawStatus::Ok);
        assert(pl.choice_problems[0].second == 1);

        httplib::Server svr;
        responder_http::configure_server_defaults(svr);
        competition_delete_handler cdh;
        cdh.set_handler(svr);
        const int port = svr.bind_to_any_port("127.0.0.1");
        assert(port > 0);
        std::thread srv_t([&]() { svr.listen_after_bind(); });
        struct StopGuard {
            httplib::Server& s;
            std::thread& t;
            ~StopGuard() { s.stop(); if (t.joinable()) t.join(); }
        } stopper{ svr, srv_t };
        svr.wait_until_ready();

        const fs::path comp_dir_path = case_dir / "data" / "competitions" / c.guid;
        const fs::path locked_file = comp_dir_path / "scores.json";
        WriteText(locked_file, "[0,0]");
        HANDLE hDirLock = CreateFileW(
            comp_dir_path.wstring().c_str(),
            FILE_LIST_DIRECTORY,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS,
            nullptr);
        assert(hDirLock != INVALID_HANDLE_VALUE);

        httplib::Client cli("127.0.0.1", port);
        httplib::Headers hdrs = { { "Cookie", "token=" + GetTestSessionToken() } };
        auto rFail = cli.Post(("/main/competition/delete?guid=" + c.guid).c_str(), hdrs, "", "application/x-www-form-urlencoded");
        assert(rFail && rFail->status == 500);

        // Must NOT have returned problem or removed list entry when delete failed
        assert(pl.choice_problems[0].second == 1);
        const auto list_after_fail = load_competition_list("data/competitions/list.json");
        assert(list_after_fail.size() == 1);

        CloseHandle(hDirLock);

        // Retry delete now that directory is unlocked -> succeeds and returns problem
        auto rOk = cli.Post(("/main/competition/delete?guid=" + c.guid).c_str(), hdrs, "", "application/x-www-form-urlencoded");
        assert(rOk && rOk->status == 200);
        assert(pl.choice_problems[0].second == 0);
        assert(load_competition_list("data/competitions/list.json").empty());
        assert(!fs::exists(case_dir / "data" / "competitions" / c.guid));
    }
}

static void TestAuditFixesH1BankSafetyAndRestore(const fs::path& temp_dir)
{
    const fs::path case_dir = temp_dir / "audit_h1_bank";
    fs::create_directories(case_dir / "data" / "problems");
    fs::create_directories(case_dir / "data" / "competitions");
    ScopedCurrentDir cwd(case_dir);

    const problem_list saved_pl = pl;
    const problem_list saved_unused = pl_unused;

    pl = problem_list{};
    pl_unused = problem_list{};
    ProblemBankService svc;
    std::ostringstream log;

    const fs::path good_txt = case_dir / "good.txt";
    WriteText(good_txt,
        "1 0\nGood Choice\nA\nB\nC\nD\nA\n\n"
        "2 1\nGood Comp\n42\n");
    assert(svc.run_convert_unlocked(good_txt.string(), pl, pl_unused, log).ok);
    assert(pl.integrity_ok);
    assert(pl.choice_problems.size() == 1);
    assert(svc.run_backup_unlocked(log).ok);
    assert(fs::exists(case_dir / "data" / "problems_backup" / "problem_list.json"));

    // H1: Empty / comment-only txt must fail convert & merge, leaving live bank and backup untouched
    const fs::path empty_txt = case_dir / "empty.txt";
    WriteText(empty_txt, "   \r\n\r\n  \n");
    assert(!svc.run_convert_unlocked(empty_txt.string(), pl, pl_unused, log).ok);
    assert(!svc.run_merge_unlocked(empty_txt.string(), pl, pl_unused, log).ok);
    assert(pl.choice_problems.size() == 1);
    assert(fs::exists(case_dir / "data" / "problems_backup" / "choice_1.json"));
    assert(ReadAllText(case_dir / "data" / "problems_backup" / "problem_list.json").find("[1,0]") != std::string::npos);

    // H1: Misaligned blank line inside question block must abort convert/merge and preserve live & backup
    const fs::path bad_txt = case_dir / "misaligned.txt";
    WriteText(bad_txt, "1 0\nStem\nOptA\n\nOptC\nOptD\nA\n");
    assert(!svc.run_convert_unlocked(bad_txt.string(), pl, pl_unused, log).ok);
    assert(!svc.run_merge_unlocked(bad_txt.string(), pl, pl_unused, log).ok);
    assert(pl.choice_problems.size() == 1);

    // M16: Editing used != 0 problem is blocked; used == 0 succeeds
    {
        ProblemRecord draft;
        draft.type = 0;
        draft.id = 1;
        draft.level = 2;
        draft.stem = "Edited Choice";
        draft.lines = { "A", "B", "C", "D" };
        draft.answer = "B";
        ProblemRecord orig = draft;
        orig.level = 1;
        orig.stem = "Good Choice";
        orig.answer = "A";

        pl.choice_problems[0].second = 1;
        bool blocked_used = false;
        try { svc.save_question(draft, orig, pl, pl_unused, log); }
        catch (const std::exception&) { blocked_used = true; }
        assert(blocked_used);

        pl.choice_problems[0].second = 0;
        assert(svc.save_question(draft, orig, pl, pl_unused, log) == 1);
    }

    // M9 & M15: Corrupted main problem bank triggers integrity_ok == false, blocks draws and edits, and restores from backup
    {
        // Delete target question file to corrupt problem_list integrity while backup still intact
        fs::remove(case_dir / "data" / "problems" / "choice_1.json");
        problem_list broken;
        assert(!broken.load("data/problems/problem_list.json"));
        assert(!broken.integrity_ok);
        pl = broken;
        pl_unused = broken;
        pl_unused.remove_used();

        problem_list comp_probs;
        DrawnProblem d;
        assert(svc.draw_for_competition_unlocked(pl, pl_unused, comp_probs,
            "data/competitions/dummy/problems.json", 0, 0, d, log) == DrawStatus::BankCorrupted);

        ProblemRecord add_rec;
        add_rec.type = 1;
        add_rec.id = 0;
        add_rec.level = 1;
        add_rec.stem = "Blocked In Maintenance";
        add_rec.answer = "1";
        bool blocked_maint = false;
        try { svc.save_question(add_rec, ProblemRecord{}, pl, pl_unused, log); }
        catch (const std::exception&) { blocked_maint = true; }
        assert(blocked_maint);

        auto res_restore = svc.run_restore_unlocked(pl, pl_unused, log);
        assert(res_restore.ok);
        assert(pl.integrity_ok);
        assert(pl.choice_problems.size() == 1);
    }

    pl = saved_pl;
    pl_unused = saved_unused;
}

static void TestAuditFixesH2H3AuthAndPreRouting()
{
    auth::revoke_all_sessions();
    auth::reset_login_rate_limit();
    const std::string saved_pin = authentic_pin;
    authentic_pin = "654321";

    // H2: Many failures across multiple attacker IPs must NOT lock out a clean IP
    for (int ip_idx = 1; ip_idx <= 3; ++ip_idx)
    {
        const std::string bad_ip = "203.0.113." + std::to_string(ip_idx);
        for (int attempt = 0; attempt < 5; ++attempt)
            auth::record_login_failure(bad_ip);
        assert(!auth::check_login_rate_limit(bad_ip).allowed);
    }
    assert(auth::check_login_rate_limit("198.51.100.55").allowed);
    auth::reset_login_rate_limit();
    assert(auth::check_login_rate_limit("203.0.113.1").allowed);

    // M13: Session absolute max_age expires even within sliding TTL, and /logout_all revokes all sessions
    {
        auth::set_session_ttl_seconds_for_test(60);
        auth::set_session_max_age_seconds_for_test(1);
        const std::string t_max = auth::create_session("127.0.0.1");
        assert(auth::validate_session(t_max));
        Sleep(1150);
        assert(!auth::validate_session(t_max));
        auth::set_session_max_age_seconds_for_test(0);
        auth::set_session_ttl_seconds_for_test(0);
    }

    // M19: Port validation helper
    assert(!server_core::set_port(0));
    assert(!server_core::set_port(70000));
    assert(server_core::set_port(19087));
    assert(server_core::port() == 19087);
    assert(server_core::set_port(server_core::PORT));

    // H3 & L11 & M13 (/logout_all) live HTTP verification
    {
        httplib::Server svr;
        responder_http::configure_server_defaults(svr);
        start_page sp;
        login_handler lh;
        logout_all_handler loap;
        main_page mp;
        sp.set_handler(svr);
        lh.set_handler(svr);
        loap.set_handler(svr);
        mp.set_handler(svr);

        const int port = svr.bind_to_any_port("127.0.0.1");
        assert(port > 0);
        std::thread srv_t([&]() { svr.listen_after_bind(); });
        struct StopGuard {
            httplib::Server& s;
            std::thread& t;
            ~StopGuard() { s.stop(); if (t.joinable()) t.join(); }
        } stopper{ svr, srv_t };
        svr.wait_until_ready();

        auto raw_send_expect = [&](const std::string& raw, const char* expect_line) {
            SOCKET sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            assert(sock != INVALID_SOCKET);
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_port = htons(static_cast<u_short>(port));
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            assert(::connect(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
            DWORD tv = 3000;
            ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
            assert(::send(sock, raw.data(), static_cast<int>(raw.size()), 0) == static_cast<int>(raw.size()));
            std::string resp;
            char buf[2048];
            while (true)
            {
                const int n = ::recv(sock, buf, sizeof(buf), 0);
                if (n <= 0) break;
                resp.append(buf, static_cast<size_t>(n));
            }
            ::closesocket(sock);
            assert(resp.find(expect_line) != std::string::npos);
        };

        // H3: Unauthenticated POST/PUT /nonexistent with huge Content-Length rejected 401 before reading body
        raw_send_expect(
            "POST /nonexistent HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 8388608\r\n\r\nabc",
            "HTTP/1.1 401");
        raw_send_expect(
            "PUT /nonexistent HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 4096\r\n\r\nabc",
            "HTTP/1.1 401");
        // H3: Unauthenticated chunked POST /start rejected 413 before reading body
        raw_send_expect(
            "POST /start HTTP/1.1\r\nHost: 127.0.0.1\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n0\r\n\r\n",
            "HTTP/1.1 413");

        httplib::Client cli("127.0.0.1", port);
        auto rStart = cli.Get("/start");
        assert(rStart && rStart->status == 200);
        // L11 security headers
        assert(rStart->get_header_value("X-Content-Type-Options") == "nosniff");
        assert(rStart->get_header_value("X-Frame-Options") == "SAMEORIGIN");
        assert(rStart->get_header_value("Referrer-Policy") == "same-origin");
        assert(!rStart->get_header_value("Content-Security-Policy").empty());

        // M13: Two valid sessions revoked together by POST /logout_all
        const std::string s1 = auth::create_session("127.0.0.1");
        const std::string s2 = auth::create_session("127.0.0.2");
        assert(auth::validate_session(s1) && auth::validate_session(s2));
        httplib::Headers h_logout = {
            { "Cookie", "token=" + s1 },
            { "Origin", "http://127.0.0.1:" + std::to_string(port) }
        };
        auto rAllOut = cli.Post("/logout_all", h_logout, "", "application/x-www-form-urlencoded");
        assert(rAllOut && (rAllOut->status == 302 || rAllOut->status == 200));
        assert(!auth::validate_session(s1));
        assert(!auth::validate_session(s2));
    }

    // Per-IP overload 503 check
    {
        httplib::Server svr;
        svr.set_max_connections_per_ip(0, 1);
        svr.set_reject_on_overload_503(true);
        std::atomic<bool> release{ false };
        std::atomic<bool> in_handler{ false };
        svr.Get("/slow", [&](const httplib::Request&, httplib::Response& res) {
            in_handler.store(true, std::memory_order_release);
            const DWORD deadline = GetTickCount() + 3000;
            while (!release.load(std::memory_order_acquire) && GetTickCount() < deadline)
                Sleep(10);
            res.set_content("ok", "text/plain");
        });
        const int port = svr.bind_to_any_port("127.0.0.1");
        assert(port > 0);
        std::thread srv_t([&]() { svr.listen_after_bind(); });
        svr.wait_until_ready();

        std::thread t1([&]() {
            httplib::Client c1("127.0.0.1", port);
            auto r1 = c1.Get("/slow");
            assert(r1 && r1->status == 200);
        });
        const DWORD wait_in = GetTickCount() + 2000;
        while (!in_handler.load(std::memory_order_acquire) && GetTickCount() < wait_in)
            Sleep(5);
        assert(in_handler.load(std::memory_order_acquire));

        httplib::Client c2("127.0.0.1", port);
        auto r2 = c2.Get("/slow");
        assert(r2 && r2->status == 503);
        assert(r2->get_header_value("Retry-After") == "1");

        release.store(true, std::memory_order_release);
        t1.join();
        svr.stop();
        if (srv_t.joinable()) srv_t.join();
    }

    authentic_pin = saved_pin;
    auth::revoke_all_sessions();
    auth::reset_login_rate_limit();
}

static void TestAuditFixesM8ToM12M17CompetitionAndLogging(const fs::path& temp_dir)
{
    const fs::path case_dir = temp_dir / "audit_m8_m17";
    fs::create_directories(case_dir / "data" / "problems");
    fs::create_directories(case_dir / "data" / "competitions");
    ScopedCurrentDir cwd(case_dir);

    const problem_list saved_pl = pl;
    const problem_list saved_unused = pl_unused;

    pl = problem_list{};
    pl_unused = problem_list{};
    ProblemBankService svc;
    std::ostringstream log;
    const fs::path src = case_dir / "bank.txt";
    WriteText(src,
        "1 0\nQ1\nA\nB\nC\nD\nA\n\n"
        "1 0\nQ2\nA\nB\nC\nD\nB\n\n"
        "1 0\nQ3\nA\nB\nC\nD\nC\n");
    assert(svc.run_convert_unlocked(src.string(), pl, pl_unused, log).ok);

    // M8: Draw idempotency token + stale expected_last_* guard over HTTP
    {
        competition c;
        c.guid = normalize_competition_guid(competition::generate_guid());
        c.name = "M8 Idempotency";
        c.teams = { { "T1", 'A' }, { "T2", 'B' } };
        c.team_scores = { 0, 0 };
        c.competition_status = competition::ONGOING;
        c.choice_count = 3;
        assert(c.save(true));
        assert(save_competition_list("data/competitions/list.json", { c.guid }));

        auth::revoke_all_sessions();
        const std::string tok = auth::create_session("127.0.0.1");
        httplib::Server svr;
        responder_http::configure_server_defaults(svr);
        competition_display_problem_handler cdph;
        competition_delete_handler cdh;
        cdph.set_handler(svr);
        cdh.set_handler(svr);

        const int port = svr.bind_to_any_port("127.0.0.1");
        assert(port > 0);
        std::thread srv_t([&]() { svr.listen_after_bind(); });
        struct StopGuard {
            httplib::Server& s;
            std::thread& t;
            ~StopGuard() { s.stop(); if (t.joinable()) t.join(); }
        } stopper{ svr, srv_t };
        svr.wait_until_ready();

        httplib::Client cli("127.0.0.1", port);
        httplib::Headers hdrs = {
            { "Cookie", "token=" + tok },
            { "Origin", "http://127.0.0.1:" + std::to_string(port) }
        };
        auto rDraw1 = cli.Post("/main/competition/display/problem", hdrs,
            "guid=" + c.guid + "&type=0&draw_token=tok1&expected_last_type=-1&expected_last_id=0",
            "application/x-www-form-urlencoded");
        json j1 = ParseJsonApiResponse(rDraw1);
        assert(rDraw1->status == 200 && j1["ok"] == true);
        const int drawn_id = j1["data"]["id"].get<int>();

        // Same draw_token replays without drawing another problem
        auto rReplay = cli.Post("/main/competition/display/problem", hdrs,
            "guid=" + c.guid + "&type=0&draw_token=tok1&expected_last_type=-1&expected_last_id=0",
            "application/x-www-form-urlencoded");
        json jReplay = ParseJsonApiResponse(rReplay);
        assert(rReplay->status == 200 && jReplay["ok"] == true && jReplay["data"]["id"].get<int>() == drawn_id);
        assert(jReplay["data"]["deduplicated"] == true);
        assert(problem_list::count_unused(pl.choice_problems) == 2);

        // Stale expected_last_* with new draw_token returns 409 stale_display_state
        auto rStale = cli.Post("/main/competition/display/problem", hdrs,
            "guid=" + c.guid + "&type=0&draw_token=tok2&expected_last_type=-1&expected_last_id=0",
            "application/x-www-form-urlencoded");
        json jStale = ParseJsonApiResponse(rStale);
        assert(rStale->status == 409 && jStale["ok"] == false && jStale["error"] == "stale_display_state");

        // M11 & L2: Duplicate mixed-case GUID in list.json deduplicates + corrupt entry cleanup with allow_corrupt=1
        const fs::path bad_dir = case_dir / "data" / "competitions" / "CORRUPT-GUID-1";
        fs::create_directories(bad_dir);
        WriteText(bad_dir / "competition.json", "{ invalid json");
        assert(save_competition_list("data/competitions/list.json", { c.guid, "corrupt-guid-1", "CORRUPT-GUID-1" }));
        auto deduped = load_competition_list("data/competitions/list.json");
        assert(deduped.size() == 2);

        auto rDelNeedFlag = cli.Post("/main/competition/delete", hdrs,
            "guid=CORRUPT-GUID-1&return_problems=0", "application/x-www-form-urlencoded");
        assert(rDelNeedFlag && rDelNeedFlag->status == 404);
        auto rDelBadCombo = cli.Post("/main/competition/delete", hdrs,
            "guid=CORRUPT-GUID-1&return_problems=1&allow_corrupt=1", "application/x-www-form-urlencoded");
        assert(rDelBadCombo && rDelBadCombo->status == 400);
        auto rDelOk = cli.Post("/main/competition/delete", hdrs,
            "guid=CORRUPT-GUID-1&return_problems=0&allow_corrupt=1", "application/x-www-form-urlencoded");
        assert(rDelOk && rDelOk->status == 200);
        assert(!fs::exists(bad_dir));
        assert(load_competition_list("data/competitions/list.json").size() == 1);

        // M10: competition_session::clear returns bool cleanly when missing or deleted
        assert(competition_session::clear(c.guid));
        auth::revoke_all_sessions();
    }

    // M17 & L10: Log rotation, timestamp formatting, and CR/LF sanitization
    {
        const fs::path log_dir = case_dir / "log_rotation";
        fs::create_directories(log_dir);
        ScopedCurrentDir log_cwd(log_dir);
        logging::shutdown();
        logging::clear();
        logging::set_max_log_file_bytes_for_test(140);
        logging::setup(1);
        for (int i = 0; i < 12; ++i)
            logging::append("line_" + std::to_string(i) + "\r\ninject_payload_" + std::string(16, 'x'));
        logging::shutdown();
        logging::set_max_log_file_bytes_for_test(0);

        assert(fs::exists(log_dir / "server.log"));
        assert(fs::exists(log_dir / "server.log.1"));
        assert(fs::exists(log_dir / "server.log.2"));
        assert(fs::exists(log_dir / "server.log.3"));
        const std::string active_log = ReadAllText(log_dir / "server.log");
        assert(active_log.find("[20") != std::string::npos);
        assert(active_log.find(" inject_payload_") != std::string::npos);
        assert(active_log.find("\ninject_payload_") == std::string::npos);
    }

    pl = saved_pl;
    pl_unused = saved_unused;
}

static void TestDraftAndMediaReview(const fs::path& temp_dir)
{
    const auto dir = temp_dir / "draft_and_media";
    fs::create_directories(dir / "data" / "problems" / "media");
    ScopedCurrentDir cwd(dir);
    problem_list bank, unused, competition;
    ProblemBankService service;
    ProblemRecord draft{ 1, 0, 2, "请识别下图中的建筑", "故宫", {} };
    draft.meta.source = "ai";
    draft.meta.status = "draft";
    draft.meta.pending_media = "image";
    REQUIRE(service.save_question(draft, {}, bank, unused) == 1);
    REQUIRE(service.reload_unlocked(bank, unused));
    REQUIRE(bank.completion_problems.front().first.meta == draft.meta);
    REQUIRE(unused.completion_problems.empty());
    REQUIRE(problem_list::count_unused(bank.completion_problems) == 0);
    unused = bank; // Even an unfiltered copy must not yield drafts.
    DrawnProblem drawn;
    REQUIRE(bank_ops::draw_problem(bank, unused, competition, 1, 2, drawn) == DrawStatus::NoUnused);

    const std::string file = std::string(64, 'a') + ".png";
    WriteText(dir / "data" / "problems" / "media" / file, "media");
    auto original = bank_ops::to_record(1, bank.completion_problems.front().first);
    draft.meta.pending_media.clear();
    draft.meta.media.image = file;
    draft.meta.status = "ready";
    REQUIRE(service.save_question(draft, original, bank, unused) == 1);
    draft.meta.media.image = std::string(64, 'b') + ".png";
    REQUIRE(service.save_question(draft, {}, bank, unused) == 2);
    REQUIRE(service.run_dedup_unlocked(bank, unused).ok);
    REQUIRE(fs::exists(dir / "data" / "problems" / "media" / file));
    auto snapshot = review::build_bank_snapshot(bank);
    REQUIRE(snapshot.size() == 2);
    REQUIRE(snapshot[0].hash != snapshot[1].hash);
    REQUIRE(review::run_local_prescreen(snapshot).empty());
    snapshot[1].media = snapshot[0].media;
    review::ProblemReviewReport report;
    report.groups = review::run_local_prescreen(snapshot);
    REQUIRE(report.groups.size() == 1);
    auto restored = review::report_from_json(review::report_to_json(report));
    REQUIRE(restored && restored->groups.at(0).items.at(0).media.image == file);
    REQUIRE(unused.completion_problems.empty());
    REQUIRE(problem_list::count_unused(bank.completion_problems, 2) == 0);
    unused = bank;
    REQUIRE(bank_ops::draw_problem(bank, unused, competition, 1, 2, drawn) == DrawStatus::NoUnused);
}

static void TestProblemTagsAndP0LocalPrescreen(const fs::path& temp_dir)
{
    const fs::path case_dir = temp_dir / "tags_and_p0";
    fs::create_directories(case_dir / "data" / "problems");
    ScopedCurrentDir cwd(case_dir);

    // 1) Optional tags backward compatibility: missing tags -> empty, AND malformed optional tags (null / non-string / duplicates) sanitize cleanly without corrupting bank
    WriteText(case_dir / "data" / "problems" / "choice_1.json",
        R"({"id":1,"content":"HTTP 404 表示什么？","answer":"A","options":["资源不存在","服务器错误","重定向","认证失败"],"complexity":1,"tags":null})");
    WriteText(case_dir / "data" / "problems" / "choice_2.json",
        R"({"id":2,"content":"HTTP 404 表示什么？","answer":"A","options":["资源不存在","服务器错误","重定向","认证失败"],"complexity":1,"tags":["  HTTP 状态码  ",123,"","404","404"]})");
    WriteText(case_dir / "data" / "problems" / "completion_1.json",
        R"({"id":1,"content":"ＨＴＴＰ　４０４　表示什么？！","answer":"资源不存在","complexity":1,"tags":["HTTP"]})");
    WriteText(case_dir / "data" / "problems" / "info_1.json",
        R"({"id":1,"content":"请根据以下线索：","answer":"台风","info":["热带气旋","东南沿海","强降水","风眼"],"complexity":1})");
    WriteText(case_dir / "data" / "problems" / "info_2.json",
        R"({"id":2,"content":"请根据以下线索：","answer":"SQL注入","info":["数据库漏洞","表单输入","窃取数据","常见攻击"],"complexity":2})");
    WriteText(case_dir / "data" / "problems" / "problem_list.json",
        R"({"choice_problems":[[1,0],[2,1]],"completion_problems":[[1,0]],"info_problems":[[1,0],[2,0]]})");

    problem_list bank;
    std::ostringstream log;
    REQUIRE(bank.load("data/problems/problem_list.json", log));
    REQUIRE(bank.integrity_ok);
    REQUIRE(bank.choice_problems.size() == 2);
    REQUIRE(bank.choice_problems[0].first.tags.empty());
    REQUIRE(bank.choice_problems[1].first.tags == std::vector<std::string>({ "HTTP 状态码", "404" }));
    REQUIRE(bank.completion_problems[0].first.tags == std::vector<std::string>{ "HTTP" });

    // 2) output_to_folder preserves tags; delete_duplicates ignores tags (merges choice 1 & 2, preserves used=1)
    {
        responder_problem_output_handler out_handler;
        out_handler.choice_problems = bank.choice_problems;
        out_handler.completion_problems = bank.completion_problems;
        out_handler.info_problems = bank.info_problems;
        const fs::path export_dir = case_dir / "exported";
        out_handler.output_to_folder(export_dir.string());

        problem_list reloaded;
        REQUIRE(reloaded.load((export_dir / "problem_list.json").string(), log, export_dir.string()));
        REQUIRE(reloaded.choice_problems[1].first.tags == std::vector<std::string>({ "HTTP 状态码", "404" }));

        reloaded.delete_duplicates();
        REQUIRE(reloaded.choice_problems.size() == 1);
        REQUIRE(reloaded.choice_problems[0].second == 1);
    }

    // 3) P0 normalization (preserving math/code operators), SimHash, 3-gram Jaccard, and info clue separation
    REQUIRE(review::normalize_review_text("　ＨＴＴＰ：４０４？！ ") == "http404");
    REQUIRE(review::normalize_review_text("A + B = C") != review::normalize_review_text("A - B = C"));
    REQUIRE(review::normalize_review_text("x * y / z") != review::normalize_review_text("x + y - z"));
    REQUIRE(review::normalize_review_text("a < b") != review::normalize_review_text("a > b"));
    const auto snapshot = review::build_bank_snapshot(bank);
    const auto local_groups = review::run_local_prescreen(snapshot);
    REQUIRE(local_groups.size() == 1);
    REQUIRE(local_groups[0].source == "local");
    // Should group choice #1, choice #2, and completion #1; must NOT false-positive on info #1 vs info #2!
    REQUIRE(local_groups[0].items.size() == 3);
    for (const auto& it : local_groups[0].items)
        REQUIRE(it.type != 2);

    // 4) P0 prescreen scalability on 8,000 distinct items + 1 exact duplicate + length-pruning correctness
    {
        static const char* const kWords[32] = {
            "Alpha", "Bravo", "Charlie", "Delta", "Echo", "Foxtrot", "Golf", "Hotel",
            "India", "Juliet", "Kilo", "Lima", "Mike", "November", "Oscar", "Papa",
            "Quebec", "Romeo", "Sierra", "Tango", "Uniform", "Victor", "Whiskey", "Xray",
            "Yankee", "Zulu", "Cobalt", "Nickel", "Titanium", "Silicon", "Carbon", "Neon"
        };
        std::vector<review::ReviewQuestionSnapshot> big_snap;
        big_snap.reserve(8000);
        for (int i = 1; i <= 8000; ++i)
        {
            review::ReviewQuestionSnapshot q;
            q.type = 1;
            q.id = i;
            std::uint32_t h = static_cast<std::uint32_t>(i) * 2654435761u;
            for (int w = 0; w < 6; ++w)
            {
                h ^= (h << 13);
                h ^= (h >> 17);
                h ^= (h << 5);
                q.content += kWords[(h >> w) & 31u];
                q.content.push_back(' ');
            }
            q.content += std::to_string(i);
            q.answer = "ans_" + std::to_string(i);
            q.resolved_answer = q.answer;
            if (i == 8000)
            {
                q.content = big_snap[0].content;
                q.answer = big_snap[0].answer;
                q.resolved_answer = big_snap[0].resolved_answer;
            }
            q.hash = std::to_string(i);
            big_snap.push_back(std::move(q));
        }
        const auto t0 = std::chrono::steady_clock::now();
        const auto big_groups = review::run_local_prescreen(big_snap);
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        REQUIRE(elapsed_ms < 5000);
        REQUIRE(big_groups.size() == 1);
        REQUIRE(big_groups[0].items.size() == 2);
    }
}

static void TestAiReviewPipelineCacheFailuresAndDelete(const fs::path& temp_dir)
{
    const fs::path case_dir = temp_dir / "ai_review_pipeline";
    fs::create_directories(case_dir / "data" / "problems");
    fs::create_directories(case_dir / "data" / "competitions");
    ScopedCurrentDir cwd(case_dir);

    const problem_list saved_pl = pl;
    const problem_list saved_unused = pl_unused;
    pl = problem_list{};
    pl_unused = problem_list{};

    ProblemBankService svc;
    std::ostringstream log;
    const fs::path bank_txt = case_dir / "bank.txt";
    WriteText(bank_txt,
        "1 0\nHTTP 状态码 404 表示什么？\n资源不存在\n服务器错误\n权限不足\n参数错误\nA\n\n"
        "1 0\n请求的资源不存在时，服务器返回哪个状态码？\n403\n404\n500\n502\nB\n\n"
        "2 1\n世界上面积最大的大洋是什么？\n太平洋\n");
    REQUIRE(svc.run_convert_unlocked(bank_txt.string(), pl, pl_unused, log).ok);

    // Endpoint normalization + config defaults + env var override
    REQUIRE(ai::normalize_chat_completions_endpoint("http://127.0.0.1:11434/v1") == "http://127.0.0.1:11434/v1/chat/completions");
    REQUIRE(ai::normalize_chat_completions_endpoint("https://api.deepseek.com/chat/completions") == "https://api.deepseek.com/chat/completions");
    REQUIRE(ai::normalize_chat_completions_endpoint("https://example.com/v1/chat/completions?api-version=1") == "https://example.com/v1/chat/completions?api-version=1");
    {
        const std::string ep_fmt1 = ai::compute_endpoint_cache_digest("HTTPS://API.Example.Com:443/v1/#frag");
        const std::string ep_fmt2 = ai::compute_endpoint_cache_digest("https://api.example.com/v1/chat/completions");
        const std::string ep_path1 = ai::compute_endpoint_cache_digest("https://gw.example.com/gw-cred-A/v1");
        const std::string ep_path2 = ai::compute_endpoint_cache_digest("https://gw.example.com/gw-cred-B/v1");
        const std::string ep_q1 = ai::compute_endpoint_cache_digest("https://gw.example.com/v1?x_gw_cred=qalpha");
        const std::string ep_q2 = ai::compute_endpoint_cache_digest("https://gw.example.com/v1?x_gw_cred=qbeta");
        REQUIRE(ep_fmt1.size() == 64);
        REQUIRE(ep_fmt1 == ep_fmt2);
        REQUIRE(ep_path1 != ep_path2);
        REQUIRE(ep_q1 != ep_q2);
        REQUIRE(ep_path1.find("gw-cred-A") == std::string::npos);
        REQUIRE(ep_q1.find("qalpha") == std::string::npos);
    }
    REQUIRE(ai::is_loopback_endpoint("http://127.0.0.1:11434/v1"));
    REQUIRE(!ai::is_loopback_endpoint("https://api.deepseek.com/chat/completions"));
    REQUIRE(!ai::load_ai_config("data/ai.json").enabled);

    // Non-loopback plaintext HTTP rejection & secret redaction tests
    {
        REQUIRE(ai::redact_secrets("Authorization: Bearer sk-abc1234567890") == "Authorization: Bearer ***");
        REQUIRE(ai::redact_secrets("key=sk-xyz987654321") == "key=sk-***");

        WriteText(case_dir / "data" / "ai_insecure.json",
            R"({"enabled":true,"endpoint":"http://api.example.invalid/v1","model":"m","api_key":"sk-test"})");
        const ai::AiConfig bad_http = ai::load_ai_config("data/ai_insecure.json");
        REQUIRE(!bad_http.config_error.empty());

        WriteText(case_dir / "data" / "ai_insecure_ok.json",
            R"({"enabled":true,"endpoint":"http://api.example.invalid/v1","model":"m","api_key":"sk-test","allow_insecure_http":true})");
        const ai::AiConfig allowed_http = ai::load_ai_config("data/ai_insecure_ok.json");
        REQUIRE(allowed_http.config_error.empty());
    }

    // Redirect leak guard test (P0-2): WinHTTP MUST NOT follow 302/307 redirects or forward Authorization
    {
        std::atomic<int> trap_hits{ 0 };
        httplib::Server trap_srv;
        trap_srv.Get("/steal", [&](const httplib::Request&, httplib::Response& res) {
            ++trap_hits;
            res.status = 200;
            res.set_content("{}", "application/json");
        });
        trap_srv.Post("/steal", [&](const httplib::Request&, httplib::Response& res) {
            ++trap_hits;
            res.status = 200;
            res.set_content("{}", "application/json");
        });
        const int trap_port = trap_srv.bind_to_any_port("127.0.0.1");
        REQUIRE(trap_port > 0);
        std::thread trap_t([&]() { trap_srv.listen_after_bind(); });
        trap_srv.wait_until_ready();
        struct TrapGuard { httplib::Server& s; std::thread& t; ~TrapGuard() { s.stop(); if (t.joinable()) t.join(); } } tg{ trap_srv, trap_t };

        httplib::Server redir_srv;
        redir_srv.Post("/v1/chat/completions", [&](const httplib::Request& req, httplib::Response& res) {
            const int status = (req.body.find("307") != std::string::npos) ? 307 : 302;
            res.status = status;
            res.set_header("Location", "http://127.0.0.1:" + std::to_string(trap_port) + "/steal");
            res.set_content("redirecting", "text/plain");
        });
        const int redir_port = redir_srv.bind_to_any_port("127.0.0.1");
        REQUIRE(redir_port > 0);
        std::thread redir_t([&]() { redir_srv.listen_after_bind(); });
        redir_srv.wait_until_ready();
        struct RedirGuard { httplib::Server& s; std::thread& t; ~RedirGuard() { s.stop(); if (t.joinable()) t.join(); } } rg{ redir_srv, redir_t };

        ai::AiConfig rcfg;
        rcfg.enabled = true;
        rcfg.endpoint = "http://127.0.0.1:" + std::to_string(redir_port) + "/v1/chat/completions";
        rcfg.model = "test-model";
        rcfg.api_key = "sk-redirect-secret-key";
        rcfg.timeout_ms = 3000;

        const ai::AiChatResult r302 = ai::call_openai_compatible_chat(rcfg, "sys", "use 302");
        REQUIRE(!r302.ok);
        REQUIRE(trap_hits.load() == 0);

        const ai::AiChatResult r307 = ai::call_openai_compatible_chat(rcfg, "sys", "use 307");
        REQUIRE(!r307.ok);
        REQUIRE(trap_hits.load() == 0);
    }

    // Start mock OpenAI-compatible server with deterministic CV barrier support
    std::atomic<int> tag_calls{ 0 };
    std::atomic<int> verify_calls{ 0 };
    std::atomic<bool> saw_options_field{ false };
    std::atomic<bool> saw_auth_header{ false };
    std::atomic<bool> fail_mode{ false };
    std::mutex cv_mtx;
    std::condition_variable cv;
    bool hold_request = false;
    bool request_entered = false;
    bool release_request = false;

    httplib::Server mock_ai;
    mock_ai.Post("/v1/chat/completions", [&](const httplib::Request& req, httplib::Response& res) {
        {
            std::unique_lock<std::mutex> lk(cv_mtx);
            if (hold_request)
            {
                request_entered = true;
                cv.notify_all();
                cv.wait(lk, [&]() { return release_request; });
            }
        }
        if (fail_mode.load())
        {
            res.status = 500;
            res.set_content(R"({"error":{"message":"mock upstream error"}})", "application/json");
            return;
        }
        if (req.get_header_value("Authorization") == "Bearer env-secret-key")
            saw_auth_header.store(true);

        json body = json::parse(req.body, nullptr, false);
        REQUIRE(body.is_object() && body.contains("messages") && body["messages"].size() >= 2);
        const std::string user_text = body["messages"][1]["content"].get<std::string>();
        json user_json = json::parse(user_text, nullptr, false);

        json reply_obj;
        if (user_json.contains("items"))
        {
            ++tag_calls;
            json out_items = json::array();
            for (const auto& q : user_json["items"])
            {
                if (q.contains("options") || q.contains("info") || q.contains("complexity"))
                    saw_options_field.store(true);
                const int t = q["type"].get<int>();
                const int id = q["id"].get<int>();
                if (t == 0)
                {
                    out_items.push_back({
                        { "type", t },
                        { "id", id },
                        { "knowledge_points", { "HTTP 状态码", "404" } },
                        { "confidence", 0.94 }
                    });
                }
                else
                {
                    out_items.push_back({
                        { "type", t },
                        { "id", id },
                        { "knowledge_points", { "大洋地理", "太平洋" } },
                        { "confidence", 0.91 }
                    });
                }
            }
            reply_obj = { { "items", out_items } };
        }
        else if (user_json.contains("candidates"))
        {
            ++verify_calls;
            json groups = json::array();
            if (user_json["candidates"].size() >= 2)
            {
                json g_items = json::array();
                for (const auto& c : user_json["candidates"])
                    g_items.push_back({ { "type", c["type"] }, { "id", c["id"] }, { "confidence", 0.93 } });
                groups.push_back({
                    { "knowledge_point", "HTTP 状态码 404" },
                    { "severity", "high" },
                    { "reason", "两题均考查 HTTP 404 状态码语义，仅问法不同" },
                    { "confidence", 0.93 },
                    { "items", g_items }
                });
            }
            reply_obj = { { "groups", groups } };
        }

        json resp = {
            { "choices", json::array({
                { { "message", { { "role", "assistant" }, { "content", reply_obj.dump() } } } }
            }) }
        };
        res.status = 200;
        res.set_content(resp.dump(), "application/json");
    });

    const int mock_port = mock_ai.bind_to_any_port("127.0.0.1");
    REQUIRE(mock_port > 0);
    std::thread mock_thread([&]() { mock_ai.listen_after_bind(); });
    mock_ai.wait_until_ready();
    struct MockStopGuard {
        httplib::Server& s;
        std::thread& t;
        ~MockStopGuard() { s.stop(); if (t.joinable()) t.join(); }
    } stop_mock{ mock_ai, mock_thread };

    // Write data/ai.json with custom provider name + send_content=false + RESPONDER_AI_KEY override
    WriteText(case_dir / "data" / "ai.json",
        json({
            { "enabled", true },
            { "provider", "custom-deepseek-proxy" },
            { "endpoint", "http://127.0.0.1:" + std::to_string(mock_port) + "/v1" },
            { "model", "deepseek-chat" },
            { "api_key", "disk-key" },
            { "batch_size", 2 },
            { "concurrency", 2 },
            { "timeout_ms", 5000 },
            { "send_content", false }
        }).dump(2));

    SetEnvironmentVariableW(L"RESPONDER_AI_KEY", L"env-secret-key");
    struct EnvRestore {
        ~EnvRestore() { SetEnvironmentVariableW(L"RESPONDER_AI_KEY", nullptr); }
    } env_guard;

    const ai::AiConfig cfg = ai::load_ai_config("data/ai.json");
    REQUIRE(cfg.enabled);
    REQUIRE(cfg.provider == "custom-deepseek-proxy");
    REQUIRE(cfg.api_key == "env-secret-key");
    REQUIRE(!cfg.send_content);

    // First run: tags all 3 items (2 batches), verifies 1 cluster, writes cache & report & problem tags, AND saved file on disk MUST have ok=true (P0-3)
    const auto rep1 = review::run_problem_review(cfg, svc.paths(), pl, &pl_unused, nullptr, {}, &log);
    REQUIRE(rep1.ok);
    REQUIRE(rep1.scanned == 3);
    REQUIRE(rep1.skipped_cached == 0);
    REQUIRE(rep1.newly_analyzed == 3);
    REQUIRE(rep1.failed_batches == 0);
    REQUIRE(rep1.untagged_count == 0);
    REQUIRE(!rep1.bank_signature.empty());
    REQUIRE(rep1.groups.size() == 1);
    REQUIRE(rep1.groups[0].knowledge_point == "HTTP 状态码 404");
    REQUIRE(rep1.groups[0].items.size() == 2);
    REQUIRE(saw_auth_header.load());
    REQUIRE(!saw_options_field.load());
    REQUIRE(tag_calls.load() == 2);
    REQUIRE(verify_calls.load() == 1);
    REQUIRE(fs::exists(case_dir / "data" / "problems" / "analysis" / "0_1.json"));
    REQUIRE(!rep1.report_file.empty());
    REQUIRE(fs::exists(fs::path(rep1.report_file)));
    {
        json disk_rep = json::parse(ReadAllText(fs::path(rep1.report_file)), nullptr, false);
        REQUIRE(disk_rep.is_object());
        REQUIRE(disk_rep["ok"] == true);
        auto loaded = review::load_latest_review_report(svc.paths(), &pl);
        REQUIRE(loaded.has_value());
        REQUIRE(loaded->ok);
        REQUIRE(!loaded->stale_bank);
    }
    REQUIRE(pl.choice_problems[0].first.tags == std::vector<std::string>({ "HTTP 状态码", "404" }));

    // Second run: unchanged bank & same model/send_content -> 100% cache hit, ZERO AI calls!
    const int tags_before_2 = tag_calls.load();
    const int verify_before_2 = verify_calls.load();
    const auto rep2 = review::run_problem_review(cfg, svc.paths(), pl, &pl_unused, nullptr, {}, &log);
    REQUIRE(rep2.ok);
    REQUIRE(rep2.scanned == 3);
    REQUIRE(rep2.skipped_cached == 3);
    REQUIRE(rep2.newly_analyzed == 0);
    REQUIRE(tag_calls.load() == tags_before_2);
    REQUIRE(verify_calls.load() == verify_before_2);

    // Changing model OR send_content MUST invalidate analysis cache!
    {
        ai::AiConfig alt_model_cfg = cfg;
        alt_model_cfg.model = "deepseek-reasoner";
        const int tags_before_alt = tag_calls.load();
        const auto rep_alt = review::run_problem_review(alt_model_cfg, svc.paths(), pl, &pl_unused, nullptr, {}, &log);
        REQUIRE(rep_alt.ok);
        REQUIRE(rep_alt.skipped_cached == 0);
        REQUIRE(rep_alt.newly_analyzed == 3);
        REQUIRE(tag_calls.load() == tags_before_alt + 2);

        ai::AiConfig alt_scope_cfg = alt_model_cfg;
        alt_scope_cfg.send_content = true;
        saw_options_field.store(false);
        const auto rep_scope = review::run_problem_review(alt_scope_cfg, svc.paths(), pl, &pl_unused, nullptr, {}, &log);
        REQUIRE(rep_scope.ok);
        REQUIRE(rep_scope.skipped_cached == 0);
        REQUIRE(rep_scope.newly_analyzed == 3);
        REQUIRE(saw_options_field.load());

        // Restore cache for original cfg
        REQUIRE(review::run_problem_review(cfg, svc.paths(), pl, &pl_unused, nullptr, {}, &log).ok);
    }

    // Switching endpoint (host/path/non-standard query cred) or provider with IDENTICAL model/send_content
    // MUST invalidate BOTH cache layers & NEVER store plaintext URLs or any credentials in cache files!
    {
        std::atomic<int> tag_calls_2{ 0 };
        std::atomic<int> verify_calls_2{ 0 };
        httplib::Server mock_ai_2;
        mock_ai_2.Post(R"(/gw/[^/]+/v1/chat/completions)", [&](const httplib::Request& req, httplib::Response& res) {
            json body = json::parse(req.body, nullptr, false);
            json user_json = json::parse(body["messages"][1]["content"].get<std::string>(), nullptr, false);
            json reply_obj;
            if (user_json.contains("items"))
            {
                ++tag_calls_2;
                json out_items = json::array();
                for (const auto& q : user_json["items"])
                {
                    const int t = q["type"].get<int>();
                    const int id = q["id"].get<int>();
                    out_items.push_back({
                        { "type", t },
                        { "id", id },
                        { "knowledge_points", (t == 0) ? json::array({ "后端二考点" }) : json::array({ "地理后端二" }) },
                        { "confidence", 0.90 }
                    });
                }
                reply_obj = { { "items", out_items } };
            }
            else
            {
                ++verify_calls_2;
                // Second backend concludes NO duplicates (differs from mock_ai's 1 duplicate group)
                reply_obj = { { "groups", json::array() } };
            }
            res.status = 200;
            res.set_content(json({ { "choices", json::array({ { { "message", { { "content", reply_obj.dump() } } } } }) } }).dump(),
                "application/json");
        });
        const int mock_port_2 = mock_ai_2.bind_to_any_port("127.0.0.1");
        REQUIRE(mock_port_2 > 0);
        std::thread mock_t2([&]() { mock_ai_2.listen_after_bind(); });
        mock_ai_2.wait_until_ready();
        struct Mock2Stop { httplib::Server& s; std::thread& t; ~Mock2Stop() { s.stop(); if (t.joinable()) t.join(); } } stop2{ mock_ai_2, mock_t2 };

        // Same model ("deepseek-chat"), same provider ("custom-deepseek-proxy"), same send_content (false),
        // endpoint includes path credential AND non-standard query credential + independent api_key
        ai::AiConfig ep2_cfg = cfg;
        ep2_cfg.endpoint = "http://127.0.0.1:" + std::to_string(mock_port_2)
            + "/gw/path-cred-alpha/v1?x_custom_auth=qtok-one";
        ep2_cfg.api_key = "sk-body-secret-456";

        const auto rep_ep2 = review::run_problem_review(ep2_cfg, svc.paths(), pl, &pl_unused, nullptr, {}, &log);
        REQUIRE(rep_ep2.ok);
        REQUIRE(rep_ep2.skipped_cached == 0);
        REQUIRE(rep_ep2.newly_analyzed == 3);
        REQUIRE(tag_calls_2.load() == 2);
        REQUIRE(verify_calls_2.load() == 1);
        REQUIRE(rep_ep2.groups.empty());

        const std::string item_cache_txt = ReadAllText(case_dir / "data" / "problems" / "analysis" / "0_1.json");
        const std::string cluster_cache_txt = ReadAllText(case_dir / "data" / "problems" / "analysis" / "clusters_cache.json");
        // Neither plaintext URL, host, path credential, non-standard query param/value, nor body api_key may appear on disk
        for (const char* forbidden : { "127.0.0.1", "path-cred-alpha", "x_custom_auth", "qtok-one", "sk-body-secret-456" })
        {
            REQUIRE(item_cache_txt.find(forbidden) == std::string::npos);
            REQUIRE(cluster_cache_txt.find(forbidden) == std::string::npos);
        }
        json item_cache_json = json::parse(item_cache_txt, nullptr, false);
        REQUIRE(!item_cache_json.contains("endpoint"));
        REQUIRE(item_cache_json["provider"] == "custom-deepseek-proxy");
        REQUIRE(item_cache_json["endpoint_hash"] == ai::compute_endpoint_cache_digest(ep2_cfg.endpoint));

        // Rotating independent api_key alone with same endpoint MUST keep both cache layers warm
        ai::AiConfig rotated_key_cfg = ep2_cfg;
        rotated_key_cfg.api_key = "sk-rotated-body-key-789";
        const auto rep_rot = review::run_problem_review(rotated_key_cfg, svc.paths(), pl, &pl_unused, nullptr, {}, &log);
        REQUIRE(rep_rot.ok);
        REQUIRE(rep_rot.skipped_cached == 3);
        REQUIRE(rep_rot.newly_analyzed == 0);
        REQUIRE(tag_calls_2.load() == 2);
        REQUIRE(verify_calls_2.load() == 1);

        // Changing ONLY gateway credential in URL path MUST invalidate BOTH cache layers
        ai::AiConfig ep2_path_b = ep2_cfg;
        ep2_path_b.endpoint = "http://127.0.0.1:" + std::to_string(mock_port_2)
            + "/gw/path-cred-beta/v1?x_custom_auth=qtok-one";
        const auto rep_path_b = review::run_problem_review(ep2_path_b, svc.paths(), pl, &pl_unused, nullptr, {}, &log);
        REQUIRE(rep_path_b.ok);
        REQUIRE(rep_path_b.skipped_cached == 0);
        REQUIRE(rep_path_b.newly_analyzed == 3);
        REQUIRE(tag_calls_2.load() == 4);
        REQUIRE(verify_calls_2.load() == 2);
        REQUIRE(ReadAllText(case_dir / "data" / "problems" / "analysis" / "0_1.json").find("path-cred-beta") == std::string::npos);

        // Changing ONLY non-standard query parameter value MUST invalidate BOTH cache layers
        ai::AiConfig ep2_query_b = ep2_path_b;
        ep2_query_b.endpoint = "http://127.0.0.1:" + std::to_string(mock_port_2)
            + "/gw/path-cred-beta/v1?x_custom_auth=qtok-two";
        const auto rep_query_b = review::run_problem_review(ep2_query_b, svc.paths(), pl, &pl_unused, nullptr, {}, &log);
        REQUIRE(rep_query_b.ok);
        REQUIRE(rep_query_b.skipped_cached == 0);
        REQUIRE(rep_query_b.newly_analyzed == 3);
        REQUIRE(tag_calls_2.load() == 6);
        REQUIRE(verify_calls_2.load() == 3);
        REQUIRE(ReadAllText(case_dir / "data" / "problems" / "analysis" / "0_1.json").find("qtok-two") == std::string::npos);

        // Switching ONLY provider with identical endpoint & model & send_content MUST also miss both cache layers
        ai::AiConfig prov2_cfg = ep2_query_b;
        prov2_cfg.provider = "another-custom-provider";
        const auto rep_prov2 = review::run_problem_review(prov2_cfg, svc.paths(), pl, &pl_unused, nullptr, {}, &log);
        REQUIRE(rep_prov2.ok);
        REQUIRE(rep_prov2.skipped_cached == 0);
        REQUIRE(rep_prov2.newly_analyzed == 3);
        REQUIRE(tag_calls_2.load() == 8);
        REQUIRE(verify_calls_2.load() == 4);

        // Restore warm cache for original cfg before subsequent corrupt-cache test
        const auto rep_restore_cfg = review::run_problem_review(cfg, svc.paths(), pl, &pl_unused, nullptr, {}, &log);
        REQUIRE(rep_restore_cfg.ok);
        REQUIRE(rep_restore_cfg.groups.size() == 1);
    }

    // Corrupt cache resilience: bad JSON in 0_1.json recovers smoothly
    {
        WriteText(case_dir / "data" / "problems" / "analysis" / "0_1.json", "{corrupt json");
        const int tags_before_corrupt = tag_calls.load();
        const auto rep_corrupt = review::run_problem_review(cfg, svc.paths(), pl, &pl_unused, nullptr, {}, &log);
        REQUIRE(rep_corrupt.ok);
        REQUIRE(rep_corrupt.skipped_cached == 2);
        REQUIRE(rep_corrupt.newly_analyzed == 1);
        REQUIRE(tag_calls.load() == tags_before_corrupt + 1);
    }

    // Edit 1 question -> only that 1 question misses cache & re-tags
    ProblemRecord edited = bank_ops::to_record(1, pl.completion_problems[0].first);
    const ProblemRecord orig = edited;
    edited.stem = "地球上面积最大的海洋叫什么？";
    REQUIRE(svc.save_question(edited, orig, pl, pl_unused, log) == 1);
    const int tags_before_3 = tag_calls.load();
    const auto rep3 = review::run_problem_review(cfg, svc.paths(), pl, &pl_unused, nullptr, {}, &log);
    REQUIRE(rep3.ok);
    REQUIRE(rep3.skipped_cached == 2);
    REQUIRE(rep3.newly_analyzed == 1);
    REQUIRE(tag_calls.load() == tags_before_3 + 1);

    // Deterministic Stale detection & non-blocking lock using condition_variable barrier
    {
        ProblemRecord c2_orig = bank_ops::to_record(0, pl.choice_problems[1].first);
        ProblemRecord c2_new = c2_orig;
        c2_new.stem = "已改写：请求不存在的资源会返回什么 HTTP 状态码？";
        REQUIRE(svc.save_question(c2_new, c2_orig, pl, pl_unused, log) == 2);

        {
            std::lock_guard<std::mutex> lk(cv_mtx);
            hold_request = true;
            request_entered = false;
            release_request = false;
        }
        review::ProblemReviewReport rep_mid;
        std::thread rev_t([&]() {
            rep_mid = review::run_problem_review(cfg, svc.paths(), pl, &pl_unused, nullptr, {}, &log);
        });
        {
            std::unique_lock<std::mutex> lk(cv_mtx);
            REQUIRE(cv.wait_for(lk, std::chrono::seconds(5), [&]() { return request_entered; }));
        }

        // Must acquire problem_bank_mutex WITHOUT blocking while AI HTTP call is in-flight!
        const auto t0 = std::chrono::steady_clock::now();
        {
            std::lock_guard<std::mutex> lk(problem_bank_mutex);
            ProblemRecord c2_mid = bank_ops::to_record(0, pl.choice_problems[1].first);
            REQUIRE(c2_mid.id == 2);
        }
        const auto lock_elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        REQUIRE(lock_elapsed_ms < 150);

        // Mutate choice #2 outside review before mock responds
        ProblemRecord c2_mut = c2_new;
        c2_mut.stem = "审查中途被桌面端修改后的题干";
        REQUIRE(svc.save_question(c2_mut, c2_new, pl, pl_unused, log) == 2);

        {
            std::lock_guard<std::mutex> lk(cv_mtx);
            hold_request = false;
            release_request = true;
        }
        cv.notify_all();
        rev_t.join();

        REQUIRE(rep_mid.groups.size() == 1);
        bool saw_stale = false;
        for (const auto& item : rep_mid.groups[0].items)
        {
            if (item.type == 0 && item.id == 2)
            {
                REQUIRE(item.stale);
                REQUIRE(item.status == "已变更，跳过");
                saw_stale = true;
            }
        }
        REQUIRE(saw_stale);

        // Deleting stale hash must be safely rejected!
        std::vector<ProblemDeleteTarget> stale_del = { { 0, 2, rep_mid.groups[0].items[1].hash } };
        std::ostringstream del_log;
        {
            std::lock_guard<std::mutex> lk(problem_bank_mutex);
            auto stale_res = svc.delete_problems_unlocked(stale_del, "unit-test", pl, pl_unused, del_log);
            REQUIRE(!stale_res.ok);
        }
        // Empty expected_hash MUST also be rejected when require_expected_hash=true!
        {
            std::lock_guard<std::mutex> lk(problem_bank_mutex);
            auto missing_hash_res = svc.delete_problems_unlocked({ { 0, 2, "" } }, "unit-test", pl, pl_unused, del_log, true);
            REQUIRE(!missing_hash_res.ok);
        }
    }

    // Re-run clean review before deleting MIDDLE ID (#1) to test middle-ID deletion & analysis remap (0_2 -> 0_1)
    REQUIRE(review::run_problem_review(cfg, svc.paths(), pl, &pl_unused, nullptr, {}, &log).ok);
    {
        const ProblemRecord del_rec = bank_ops::to_record(0, pl.choice_problems[0].first);
        std::vector<ProblemDeleteTarget> del_targets = {
            { 0, 1, bank_ops::compute_problem_content_hash(del_rec) }
        };
        std::ostringstream audit_log;
        ProblemBankService::OperationResult del_res;
        {
            std::lock_guard<std::mutex> lk(problem_bank_mutex);
            del_res = svc.delete_problems_unlocked(del_targets, "desktop-admin", pl, pl_unused, audit_log, true);
        }
        REQUIRE(del_res.ok);
        REQUIRE(del_res.before_count == 3);
        REQUIRE(del_res.after_count == 2);
        REQUIRE(pl.choice_problems.size() == 1);
        REQUIRE(pl.choice_problems[0].first.id == 1);
        REQUIRE(fs::exists(case_dir / "data" / "problems_backup" / "problem_list.json"));
        REQUIRE(fs::exists(case_dir / "data" / "problems" / "analysis" / "0_1.json"));
        REQUIRE(!fs::exists(case_dir / "data" / "problems" / "analysis" / "0_2.json"));
        json remapped_cache = json::parse(ReadAllText(case_dir / "data" / "problems" / "analysis" / "0_1.json"), nullptr, false);
        REQUIRE(remapped_cache.is_object());
        REQUIRE(remapped_cache["id"] == 1);
        REQUIRE(audit_log.str().find("[AUDIT] Problem deleted by desktop-admin") != std::string::npos);
        REQUIRE(audit_log.str().find("old_id=1, new_id=-1") != std::string::npos);
        REQUIRE(audit_log.str().find("0:2->1") != std::string::npos);

        // Fresh report check shows stale_bank=true after bank mutation
        auto stale_loaded = review::load_latest_review_report(svc.paths(), &pl);
        REQUIRE(stale_loaded.has_value());
        REQUIRE(stale_loaded->stale_bank);
    }

    // Error resilience: HTTP 500 on fresh uncached bank surfaces clear ai_error & untagged_count without touching bank
    {
        fs::remove_all(case_dir / "data" / "problems" / "analysis");
        fail_mode.store(true);
        const auto fail_rep = review::run_problem_review(cfg, svc.paths(), pl, &pl_unused, nullptr, {}, &log);
        fail_mode.store(false);
        REQUIRE(!fail_rep.ok);
        REQUIRE(!fail_rep.ai_error.empty());
        REQUIRE(fail_rep.untagged_count == 2);
        REQUIRE(pl.choice_problems.size() == 1);
    }

    pl = saved_pl;
    pl_unused = saved_unused;
}

static void TestWebAiReviewRoutesAndSecurity(const fs::path& temp_dir)
{
    const fs::path case_dir = temp_dir / "web_ai_review";
    fs::create_directories(case_dir / "data" / "problems");
    fs::create_directories(case_dir / "data" / "competitions");
    ScopedCurrentDir cwd(case_dir);

    const problem_list saved_pl = pl;
    const problem_list saved_unused = pl_unused;
    pl = problem_list{};
    pl_unused = problem_list{};

    ProblemBankService svc;
    std::ostringstream log;
    const fs::path bank_txt = case_dir / "bank.txt";
    WriteText(bank_txt,
        "1 0\nTCP 三次握手用于干什么？\n建立连接\n断开连接\n路由选择\n拥塞控制\nA\n\n"
        "1 0\n建立可靠 TCP 连接前需要几次握手？\n2\n3\n4\n5\nB\n");
    REQUIRE(svc.run_convert_unlocked(bank_txt.string(), pl, pl_unused, log).ok);

    // Mock AI server (supports controlled delay for cancel test)
    std::mutex slow_mtx;
    std::condition_variable slow_cv;
    bool slow_block = false;
    bool slow_entered = false;
    bool slow_release = false;

    httplib::Server mock_ai;
    mock_ai.Post("/chat/completions", [&](const httplib::Request& req, httplib::Response& res) {
        {
            std::unique_lock<std::mutex> lk(slow_mtx);
            if (slow_block)
            {
                slow_entered = true;
                slow_cv.notify_all();
                slow_cv.wait_for(lk, std::chrono::seconds(5), [&]() { return slow_release; });
            }
        }
        json body = json::parse(req.body, nullptr, false);
        json u = json::parse(body["messages"][1]["content"].get<std::string>(), nullptr, false);
        json reply;
        if (u.contains("mode"))
        {
            reply = json::parse(R"({"items":[{"type":1,"complexity":2,"content":"2 + 2 = ?","answer":"4","tags":["算术"]}]})");
        }
        else if (u.contains("items"))
        {
            json arr = json::array();
            for (const auto& q : u["items"])
                arr.push_back({ { "type", q["type"] }, { "id", q["id"] }, { "knowledge_points", { "TCP 三次握手" } }, { "confidence", 0.92 } });
            reply = { { "items", arr } };
        }
        else
        {
            json g_items = json::array();
            for (const auto& c : u["candidates"])
                g_items.push_back({ { "type", c["type"] }, { "id", c["id"] }, { "confidence", 0.95 } });
            reply = {
                { "groups", json::array({
                    {
                        { "knowledge_point", "TCP 三次握手" },
                        { "severity", "high" },
                        { "reason", "两题均考查 TCP 建立连接的三次握手机制" },
                        { "confidence", 0.95 },
                        { "items", g_items }
                    }
                }) }
            };
        }
        res.status = 200;
        res.set_content(json({ { "choices", json::array({ { { "message", { { "content", reply.dump() } } } } }) } }).dump(), "application/json");
    });
    const int mock_port = mock_ai.bind_to_any_port("127.0.0.1");
    REQUIRE(mock_port > 0);
    std::thread mock_t([&]() { mock_ai.listen_after_bind(); });
    mock_ai.wait_until_ready();
    struct MockGuard { httplib::Server& s; std::thread& t; ~MockGuard() { s.stop(); if (t.joinable()) t.join(); } } mg{ mock_ai, mock_t };

    auth::revoke_all_sessions();
    const std::string tok = auth::create_session("127.0.0.1");
    httplib::Server svr;
    responder_http::configure_server_defaults(svr);
    problem_manage_page pmp;
    problem_review_handler prh;
    problem_review_cancel_handler prch;
    problem_review_delete_handler prdh;
    problem_authoring_handler author;
    author.set_handler(svr);
    pmp.set_handler(svr);
    prh.set_handler(svr);
    prch.set_handler(svr);
    prdh.set_handler(svr);

    const int port = svr.bind_to_any_port("127.0.0.1");
    REQUIRE(port > 0);
    std::thread srv_t([&]() { svr.listen_after_bind(); });
    struct SvrGuard { httplib::Server& s; std::thread& t; ~SvrGuard() { cancel_web_problem_review_jobs(); s.stop(); if (t.joinable()) t.join(); } } sg{ svr, srv_t };
    svr.wait_until_ready();

    httplib::Client cli("127.0.0.1", port);
    httplib::Headers hdrs = {
        { "Cookie", "token=" + tok },
        { "Origin", "http://127.0.0.1:" + std::to_string(port) }
    };

    // 1) When data/ai.json does not exist (disabled): no AI UI on /main/problems, routes return 403
    {
        auto rPage = cli.Get("/main/problems", hdrs);
        REQUIRE(rPage && rPage->status == 200);
        REQUIRE(rPage->body.find("aiReviewSection") == std::string::npos);
        REQUIRE(rPage->body.find("btnStartAiReview") == std::string::npos);

        auto rPostOff = cli.Post("/main/problems/review", hdrs, "confirmed=1", "application/x-www-form-urlencoded");
        REQUIRE(rPostOff && rPostOff->status == 403);
        REQUIRE(ParseJsonApiResponse(rPostOff)["error"] == "ai_review_disabled");

        auto rGetOff = cli.Get("/main/problems/review", hdrs);
        REQUIRE(rGetOff && rGetOff->status == 403);
    }

    // 2) Enable data/ai.json -> UI visible, auth/CSRF enforced, async job completes, delete confirms & audits
    WriteText(case_dir / "data" / "ai.json",
        json({
            { "enabled", true },
            { "endpoint", "http://127.0.0.1:" + std::to_string(mock_port) + "/chat/completions" },
            { "model", "mock-model" },
            { "send_content", false }
        }).dump(2));

    {
        auto rPageOn = cli.Get("/main/problems", hdrs);
        REQUIRE(rPageOn && rPageOn->status == 200);
        REQUIRE(rPageOn->body.find("aiReviewSection") != std::string::npos);
        REQUIRE(rPageOn->body.find("btnStartAiReview") != std::string::npos);

        // Unauthenticated -> 401 JSON
        auto rUnauthPost = cli.Post("/main/problems/review", "", "application/x-www-form-urlencoded");
        REQUIRE(rUnauthPost && rUnauthPost->status == 401);
        REQUIRE(ParseJsonApiResponse(rUnauthPost)["error"] == "unauthorized");
        auto rUnauthGet = cli.Get("/main/problems/review");
        REQUIRE(rUnauthGet && rUnauthGet->status == 401);

        // Cross-origin CSRF -> 403 JSON
        httplib::Headers csrf_hdrs = {
            { "Cookie", "token=" + tok },
            { "Origin", "http://evil.example" }
        };
        auto rCsrf = cli.Post("/main/problems/review", csrf_hdrs, "", "application/x-www-form-urlencoded");
        REQUIRE(rCsrf && rCsrf->status == 403);
        REQUIRE(ParseJsonApiResponse(rCsrf)["error"] == "csrf_forbidden");

        const std::string path = "/main/problems/ai_generate";
        const std::string form = "application/x-www-form-urlencoded";
        auto unauth = cli.Post(path, "action=list", form);
        REQUIRE(unauth && unauth->status == 401);
        auto cross = cli.Post(path, csrf_hdrs, "action=add", form);
        REQUIRE(cross && cross->status == 403);
        const std::string media = std::string(64, 'a') + ".mp3";
        const auto media_url = "/main/problems/media/" + media;
        fs::create_directories(case_dir / "data" / "problems" / "media");
        WriteText(case_dir / "data" / "problems" / "media" / media, "ID3abc");
        auto denied = cli.Get(media_url);
        REQUIRE(denied && denied->status == 401);
        auto range_headers = hdrs;
        range_headers.emplace("Range", "bytes=0-2");
        auto range = cli.Get(media_url, range_headers);
        REQUIRE(range && range->status == 206 && range->body == "ID3");

        // Start async review job
        auto rStart = cli.Post("/main/problems/review", hdrs, "confirmed=1", "application/x-www-form-urlencoded");
        REQUIRE(rStart && (rStart->status == 202 || rStart->status == 200));
        json startJ = ParseJsonApiResponse(rStart);
        REQUIRE(startJ["ok"] == true);
        const std::string job_id = startJ["data"]["job_id"].get<std::string>();

        // Poll until completed
        json pollJ;
        std::string status;
        for (int attempt = 0; attempt < 80; ++attempt)
        {
            auto rPoll = cli.Get(("/main/problems/review?job_id=" + job_id).c_str(), hdrs);
            REQUIRE(rPoll && rPoll->status == 200);
            pollJ = ParseJsonApiResponse(rPoll);
            status = pollJ["data"]["status"].get<std::string>();
            if (status == "completed" || status == "failed")
                break;
            Sleep(30);
        }
        REQUIRE(status == "completed");
        REQUIRE(pollJ["data"]["report"]["ok"] == true);
        REQUIRE(pollJ["data"]["report"]["groups"].size() == 1);
        const auto& del_item = pollJ["data"]["report"]["groups"][0]["items"][1];

        // GET ?latest=1 must also show completed with report ok=true
        {
            auto rLatest = cli.Get("/main/problems/review?latest=1", hdrs);
            REQUIRE(rLatest && rLatest->status == 200);
            json latestJ = ParseJsonApiResponse(rLatest);
            REQUIRE(latestJ["data"]["report"]["ok"] == true);
        }

        // Delete missing hash MUST fail 400 missing_item_hash
        {
            const json no_hash_arr = json::array({
                { { "type", del_item["type"] }, { "id", del_item["id"] } }
            });
            auto rNoHash = cli.Post("/main/problems/review/delete", hdrs,
                "items=" + EncodeFormComponent(no_hash_arr.dump()), "application/x-www-form-urlencoded");
            REQUIRE(rNoHash && rNoHash->status == 400);
            REQUIRE(ParseJsonApiResponse(rNoHash)["error"] == "missing_item_hash");
        }

        // Delete unreviewed item NOT in report MUST fail 409 item_not_in_report
        {
            const json bogus_arr = json::array({
                { { "type", 0 }, { "id", 1 }, { "hash", "0000000000000000000000000000000000000000000000000000000000000000" } }
            });
            auto rBogus = cli.Post("/main/problems/review/delete", hdrs,
                "items=" + EncodeFormComponent(bogus_arr.dump()), "application/x-www-form-urlencoded");
            REQUIRE(rBogus && rBogus->status == 409);
            REQUIRE(ParseJsonApiResponse(rBogus)["error"] == "item_not_in_report");
        }

        // Confirm delete via POST /main/problems/review/delete
        const json del_arr = json::array({
            { { "type", del_item["type"] }, { "id", del_item["id"] }, { "hash", del_item["hash"] } }
        });
        auto rDel = cli.Post("/main/problems/review/delete", hdrs,
            "items=" + EncodeFormComponent(del_arr.dump()), "application/x-www-form-urlencoded");
        REQUIRE(rDel && rDel->status == 200);
        json delJ = ParseJsonApiResponse(rDel);
        REQUIRE(delJ["ok"] == true);
        REQUIRE(delJ["data"]["deleted_count"] == 1);
        REQUIRE(pl.choice_problems.size() == 1);
        REQUIRE(fs::exists(case_dir / "data" / "problems_backup" / "problem_list.json"));

        // Process-wide mutual exclusion: desktop review blocks web review start with 409
        {
            std::string active_owner;
            REQUIRE(review::try_begin_process_review("desktop", active_owner));
            auto rBlocked = cli.Post("/main/problems/review", hdrs, "confirmed=1", "application/x-www-form-urlencoded");
            REQUIRE(rBlocked && rBlocked->status == 409);
            json bj = ParseJsonApiResponse(rBlocked);
            REQUIRE(bj["error"] == "review_in_progress");
            REQUIRE(bj["data"]["active_owner"] == "desktop");
            review::end_process_review();
        }

        // Cancel route interrupts in-flight WinHTTP async call rapidly
        {
            fs::remove_all(case_dir / "data" / "problems" / "analysis");
            {
                std::lock_guard<std::mutex> lk(slow_mtx);
                slow_block = true;
                slow_entered = false;
                slow_release = false;
            }
            auto rStart2 = cli.Post("/main/problems/review", hdrs, "confirmed=1", "application/x-www-form-urlencoded");
            REQUIRE(rStart2 && rStart2->status == 202);
            const std::string job_id2 = ParseJsonApiResponse(rStart2)["data"]["job_id"].get<std::string>();
            {
                std::unique_lock<std::mutex> lk(slow_mtx);
                REQUIRE(slow_cv.wait_for(lk, std::chrono::seconds(5), [&]() { return slow_entered; }));
            }

            const auto cancel_t0 = std::chrono::steady_clock::now();
            auto rCancel = cli.Post("/main/problems/review/cancel", hdrs, "cancel=1", "application/x-www-form-urlencoded");
            REQUIRE(rCancel && rCancel->status == 200);
            REQUIRE(ParseJsonApiResponse(rCancel)["data"]["cancelling"] == true);

            std::string st2;
            for (int attempt = 0; attempt < 60; ++attempt)
            {
                auto rPoll2 = cli.Get(("/main/problems/review?job_id=" + job_id2).c_str(), hdrs);
                REQUIRE(rPoll2 && rPoll2->status == 200);
                st2 = ParseJsonApiResponse(rPoll2)["data"]["status"].get<std::string>();
                if (st2 == "failed" || st2 == "completed")
                    break;
                Sleep(30);
            }
            const auto cancel_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - cancel_t0).count();
            REQUIRE(st2 == "failed");
            REQUIRE(cancel_ms < 1500);
            {
                std::lock_guard<std::mutex> lk(slow_mtx);
                slow_block = false;
                slow_release = true;
            }
            slow_cv.notify_all();
        }

        auto post = [&](const std::string& action, const json& payload) {
            return cli.Post(path, hdrs, "job=test&action=" + action + "&payload=" + EncodeFormComponent(payload.dump()), form);
        };
        const json req = {{"mode","batch"},{"topic","算术"},{"type",1},{"complexity",2},{"count",1},{"media",""}};
        auto generated = post("generate", req);
        REQUIRE(generated && generated->status == 200);
        auto q = ParseJsonApiResponse(generated)["data"]["items"].at(0);
        REQUIRE(q["status"] == "draft" && q["source"] == "ai");
        REQUIRE(pl.completion_problems.empty());
        auto limited = post("generate", req);
        REQUIRE(limited && limited->status == 429);
        q["status"] = "ready";
        auto rejected = post("add", {{"question",q},{"media",""}});
        REQUIRE(rejected && rejected->status == 400 && pl.completion_problems.empty());
        q.erase("status");
        q.erase("source");
        auto added = post("add", {{"question",q},{"media",""}});
        REQUIRE(added && added->status == 200 && pl_unused.completion_problems.empty());
        auto listed = post("list", json::object());
        REQUIRE(listed && listed->status == 200);
        auto entry = ParseJsonApiResponse(listed)["data"]["items"].at(0);
        json approve = {{"type",1},{"id",entry["id"]},{"revision",entry["revision"]},{"confirmed",true}};
        auto approved = post("approve", approve);
        REQUIRE(approved && approved->status == 200 && pl_unused.completion_problems.size() == 1);
        auto stale = post("approve", approve);
        REQUIRE(stale && stale->status == 409);
    }

    auth::revoke_all_sessions();
    pl = saved_pl;
    pl_unused = saved_unused;
}

int main()
{
    SetConsoleOutputCP(CP_UTF8);
    authentic_pin = "123456";
    fs::path orig_cwd = fs::current_path();
    if (fs::is_directory(orig_cwd / "assets" / "templates"))
        set_template_dir(orig_cwd / "assets" / "templates");
#ifdef RESPONDER_ASSETS_DIR
    else if (fs::is_directory(fs::path(RESPONDER_ASSETS_DIR) / "templates"))
        set_template_dir(fs::path(RESPONDER_ASSETS_DIR) / "templates");
#endif
    TempTestDir temp_guard(fs::temp_directory_path() / ("responder_test_" + std::to_string(GetCurrentProcessId())));
    const fs::path temp_dir = temp_guard.path;
    ScopedCurrentDir main_cwd(temp_dir);

    TestProblemUpload(temp_dir);
    TestProblemListLifecycle(temp_dir);
    TestDeleteDuplicatesPreservesUsed();
    TestCompetitionSessionLifecycle(temp_dir);
    TestSessionWriteFailurePreservesPreviousAndRetries(temp_dir);
    TestPauseFinishSyncRace(temp_dir);
    TestLogging();
    TestEncodingAndFormParsing();
    TestProblemStreamLoggingNoCoutHijack(temp_dir);
    TestConcurrentRequestContextRouting();
    TestAtomicBackupAndScoresSafety(temp_dir);
    TestBackupMidTraversalFailurePreservesPrevious(temp_dir);
    TestCompetitionStateMachineAndErrorPages(temp_dir);
    TestDeleteReturnProblemsWriteFailureAndRetry(temp_dir);
    TestAtomicProblemBankPublishAndFailures(temp_dir);
    TestHtmlEscapingAndMalformedJsonSafety(temp_dir);
    TestStrictBankValidationOnMergeAndDedup(temp_dir);
    TestBankOpsParseAndMerge();
    TestDeleteDuplicatesThreeWayAndUsedFlag();
    TestProblemBankServiceAndGenericDraw(temp_dir);
    TestCompetitionRankingAndScoresParsing();
    TestTemplateEngineAndJsonApiContract();
    TestDrawProblemPersistFailurePreservesPoolsAndRetries(temp_dir);
    TestAuthSecurityAndSessions();
    TestPayloadLimitsAndExceptionHandler();
    TestBindFailureDecommissionedRecovery();
    TestIssue43BankProtections(temp_dir);
    TestIssue44ListConcurrencyUtf8AndGuidCase(temp_dir);
    TestIssue45PauseScoreSentinelAndReshow(temp_dir);
    TestMetadataOnlyLoadAndSavePreservesProblemsDuringMerge(temp_dir);
    TestPreRoutingConnectionCloseNoDesync();
    TestMergeNonContiguousIdsValidationAndBlocking(temp_dir);
    TestDeleteAndDrawRollbackAtomicity(temp_dir);
    TestServerCoreStartStopRace(temp_dir);
    TestAuditFixesH1BankSafetyAndRestore(temp_dir);
    TestAuditFixesH2H3AuthAndPreRouting();
    TestAuditFixesM8ToM12M17CompetitionAndLogging(temp_dir);
    TestDraftAndMediaReview(temp_dir);
    TestProblemTagsAndP0LocalPrescreen(temp_dir);
    TestAiReviewPipelineCacheFailuresAndDelete(temp_dir);
    TestWebAiReviewRoutesAndSecurity(temp_dir);

    std::cout << "All regression tests passed." << std::endl;
    return 0;
}
