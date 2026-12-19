// Portable contract checks for model and disk data. No model or WinHTTP required.
#include "ai_authoring.h"
#include <stdexcept>

static void check(bool ok)
{
    if (!ok) throw std::runtime_error("authoring schema test failed");
}

template<class F>
static void rejects(F action)
{
    try { action(); }
    catch (const std::exception&) { return; }
    check(false);
}

int main()
{
    using namespace authoring;
    json request = {{"mode","batch"},{"topic","数学"},{"type",0},{"complexity",2},{"count",1},{"media","image"}};
    json q = {{"type",0},{"complexity",2},{"content","看图计算"},{"answer","B"},
              {"options",{"1","2","3","4"}},{"tags",{"数学"}}};
    auto batch = [&] { return validate_reply(request, {{"items",json::array({q})}}); };
    check(!prompt(request).empty());
    auto result = batch().at("items").at(0);
    check(result.at("source") == "ai" && result.at("status") == "draft" && result.at("pending_media") == "image");
    request["count"] = 2;
    rejects(batch);
    request["count"] = 0;
    rejects([&] { prompt(request); });
    request["count"] = 1;
    q["status"] = "ready";
    rejects(batch);
    q.erase("status");
    q["answer"] = "E";
    rejects(batch);
    q["answer"] = "A";
    q["options"][0] = " 2 ";
    rejects(batch);
    q["options"][0] = std::string(513,'x');
    rejects(batch);
    q["type"] = 1;
    rejects(batch);
    q.erase("options");
    check(question(q).meta.status == "draft");
    q["type"] = 2;
    rejects([&] { question(q); });
    q["info"] = {"甲","乙","丙","丁"};
    check(question(q).lines.size() == 4);
    check(!prompt({{"mode","polish"},{"question",q}}).empty());
    json distract = {{"mode","distractors"},{"correct","A"},{"content","test"}};
    check(!prompt(distract).empty());
    check(validate_reply(distract, {{"options",{"B","C","D"}}}).at("options").size() == 3);
    rejects([&] { validate_reply(distract, {{"options",{"A","B","C"}}}); });
    json clues = {{"mode","clues"},{"answer","test"}};
    check(!prompt(clues).empty());
    check(validate_reply(clues, {{"info",q["info"]}}).at("info").size() == 4);
    rejects([&] { validate_reply(clues, {{"info",{"1","2","3"}}}); });
    ProblemMetadata m;
    check(m.load(json::object(),false) && m.status == "ready");
    check(m.load({{"source","ai"}},false) && m.status == "draft");
    check(!m.load({{"status","ready"},{"pending_media","audio"}},false));
    check(!m.load({{"image","../a.jpg"}},false));
    check(!m.load({{"audio",std::string(64,'a')+".gif"}},false));
    const auto png = std::string(64,'a')+".png";
    check(m.load({{"images",{"",png,"",""}}},true) && m.media.images[1] == png);
    check(!m.load({{"images",{"",png,"",""}}},false));
}
