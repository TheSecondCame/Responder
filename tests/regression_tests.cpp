#include <winsock2.h>
#include <Windows.h>
#include <aclapi.h>
#include <atomic>
#include <cassert>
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

std::string authentic_token = "CONCURRENCY_TEST_TOKEN_50_CHARS_0123456789ABCDEFGH";
std::string authentic_pin = "123456";
problem_list pl;
problem_list pl_unused;

namespace fs = std::filesystem;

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
    assert(SetFileAttributesW(source.c_str(), FILE_ATTRIBUTE_READONLY));

    assert(StageProblemUpload(source, destination));
    assert(ReadAllText(source) == contents);
    assert(ReadAllText(destination) == contents);
    assert(GetFileAttributesW(source.c_str()) & FILE_ATTRIBUTE_READONLY);
    assert(!(GetFileAttributesW(destination.c_str()) & FILE_ATTRIBUTE_READONLY));
    assert(fs::remove(destination));

    // A second import must work after cleaning up the read-only source's copy.
    assert(StageProblemUpload(source, destination));
    assert(!StageProblemUpload(destination, destination));
    fs::create_hard_link(destination, alias);
    assert(!StageProblemUpload(alias, destination));
    assert(ReadAllText(destination) == contents);
    assert(ReadAllText(alias) == contents);
    assert(!StageProblemUpload(workdir / "missing.txt", destination));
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
    fs::create_directories(workdir / "data" / "competitions");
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
            competition_session::clear(guid);
            c.save();
        });

        start.store(true, std::memory_order_release);
        sync_thread.join();
        end_thread.join();

        competition final_c;
        final_c.load(guid);
        assert(final_c.competition_status == target_status);
        fs::path session_path = workdir / "data" / "competitions" / guid / "session.json";
        assert(!fs::exists(session_path));

        // Post-pause/finish delayed sync under per-competition lock must observe non-ONGOING and leave session absent
        {
            auto comp_mtx = get_competition_mutex(guid);
            std::lock_guard<std::mutex> lock(*comp_mtx);
            competition delayed_c;
            delayed_c.load(guid);
            assert(delayed_c.competition_status != competition::ONGOING);
        }
        assert(!fs::exists(session_path));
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
                httplib::Headers hdrs = { { "Cookie", "token=" + authentic_token } };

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
                        err_samples.push_back("warmup GET failed: err=" + std::to_string(static_cast<int>(warmup.error())));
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
    httplib::Headers hdrs = { { "Cookie", "token=" + authentic_token } };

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
    httplib::Headers hdrs = { { "Cookie", "token=" + authentic_token } };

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

    // 1) Malformed problem & competition JSON arrays must not throw json::type_error
    {
        WriteText(case_dir / "data" / "problems" / "problem_list.json",
            R"({"choice_problems":[["bad_id",0],[1,0]],"completion_problems":"not-array","info_problems":[[1]]})");
        WriteText(case_dir / "data" / "problems" / "choice_1.json",
            R"({"id":1,"content":"Safe Q","answer":"A","options":[123,null,"OptC"],"complexity":2})");
        std::ostringstream log;
        problem_list malformed_pl;
        assert(!malformed_pl.load("data/problems/problem_list.json", log));
        assert(malformed_pl.choice_problems.size() == 1);
        assert(malformed_pl.choice_problems[0].first.content == "Safe Q");
        assert(malformed_pl.choice_problems[0].first.options.size() == 1);
        assert(malformed_pl.choice_problems[0].first.options[0] == "OptC");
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
    httplib::Headers hdrs = { { "Cookie", "token=" + authentic_token } };

    const std::string comp_name = "Match</script><img src=x onerror=alert(1)>&\"Test\"";
    const std::string comp_desc = "Desc<script>alert(2)</script>";
    const std::string team1 = "Team<img src=x onerror=alert(3)>";
    const std::string team2 = "Team\"\\</script>Two";

    const std::string body =
        "name=" + EncodeFormComponent(comp_name) +
        "&description=" + EncodeFormComponent(comp_desc) +
        "&choiceCount=1&completionCount=0&infoCount=0" +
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
        assert(drawn_html.find("A &amp; &lt;B&gt;") != std::string::npos);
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
    httplib::Headers hdrs = { { "Cookie", "token=" + authentic_token } };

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
        assert(rMerge->body.find("操作未完成，原有题库保持不变") != std::string::npos);

        auto rDedup = cli.Post("/main/problems", hdrs, "action=dedup", "application/x-www-form-urlencoded");
        assert(rDedup && rDedup->status == 200);
        assert(rDedup->body.find("alert-danger") != std::string::npos);
        assert(rDedup->body.find("操作未完成，原有题库保持不变") != std::string::npos);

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

    // Covers all 3 types, invalid complexity clamping, malformed header line skipping, empty lines, and CRLF
    const std::string valid_crlf =
        "\r\n"
        "not_a_header garbage line\r\n"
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
    assert(log.str().find("Skipping line") != std::string::npos);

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

    // Verify 401 unauthorized response on is_json_api handler returns structured JSON
    competition_start_handler csh;
    httplib::Server svr;
    csh.set_handler(svr);
    int port = svr.bind_to_any_port("127.0.0.1");
    assert(port > 0);
    std::thread server_thread([&]() { svr.listen_after_bind(); });
    svr.wait_until_ready();

    httplib::Client cli("127.0.0.1", port);
    auto rUnauth = cli.Post("/main/competition/display/start?guid=00000000-0000-0000-0000-000000000000", "", "application/x-www-form-urlencoded");
    {
        auto j = ParseJsonApiResponse(rUnauth);
        assert(rUnauth->status == 401 && j["ok"] == false && j["error"] == "unauthorized");
    }

    svr.stop();
    server_thread.join();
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
    httplib::Headers hdrs = { { "Cookie", "token=" + authentic_token } };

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

int main()
{
    SetConsoleOutputCP(CP_UTF8);
    fs::path orig_cwd = fs::current_path();
    if (fs::is_directory(orig_cwd / "assets" / "templates"))
        set_template_dir(orig_cwd / "assets" / "templates");
    fs::path temp_dir = fs::temp_directory_path() / ("responder_test_" + std::to_string(GetCurrentProcessId()));
    fs::remove_all(temp_dir);
    fs::create_directories(temp_dir);
    fs::current_path(temp_dir);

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

    fs::current_path(orig_cwd);
    std::error_code ec;
    fs::remove_all(temp_dir, ec);

    std::cout << "All regression tests passed." << std::endl;
    return 0;
}
