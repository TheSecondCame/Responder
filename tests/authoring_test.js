// Exercise the actual single-file editor without external modules or network.
const assert = require("node:assert/strict");
const vm = require("node:vm");
const fs = require("node:fs");
const path = require("node:path");
const {webcrypto} = require("node:crypto");
const source = fs.readFileSync(path.join(__dirname,"../assets/author.html"),"utf8").split("<script>")[1].split("</script>")[0];

class Element {
    constructor(tag) {
        this.tag = tag;
        this.children = [];
        this.value = "";
    }
    append(child) { this.children.push(child); }
    replaceChildren() { this.children = []; }
    scrollIntoView() {}
    querySelectorAll(tag) {
        return this.children.flatMap(child=>child.tag === tag ? [child] : child.querySelectorAll(tag));
    }
}
async function test(server) {
    const elements = {};
    const get = id => elements[id] ??= new Element(id);
    const click = id => get(id).onclick();
    let calls = 0, saved = [], broken = false;
    async function fetch(url,opts) {
        calls++;
        const form = server && opts.body;
        const action = server ? form.get("action") : "generate";
        if (server) assert.equal(url,"/main/problems/ai_generate");
        else {
            assert.equal(url.pathname,"/custom-path");
            assert.equal(opts.redirect,"error");
            assert.equal(opts.credentials,"omit");
        }
        const input = server ? JSON.parse(form.get("payload")) : JSON.parse(JSON.parse(opts.body).messages[1].content);
        let data;
        if (action === "list") data = {items:saved.slice()};
        else if (action === "add") {
            assert(!("status" in input.question));
            saved.push({...input.question,id:1,revision:"test",source:"ai",status:"draft"});
            data = {id:1};
        } else if (action === "approve") {
            assert.equal(input.confirmed,true);
            assert.equal(input.revision,"test");
            saved = [];
            data = {status:"ready"};
        } else if (input.mode === "batch") {
            const q = {type:1,complexity:1,content:"<img src=x>",answer:"4",tags:["数学"]};
            if (server) {
                Object.assign(q,{source:"ai",status:"draft"});
                if (input.media) q.pending_media = input.media;
            }
            if (broken) q.status = "ready";
            data = {items:[q]};
        } else if (input.mode === "distractors") data = {options:["1","2","3"]};
        else if (input.mode === "clues") data = {info:["甲","乙","丙","丁"]};
        else data = {content:"新题干",review:"歧义检查"};
        return {ok:true,json:async()=>server?{ok:true,data}:{choices:[{message:{content:JSON.stringify(data)}}]}};
    }
    const context = vm.createContext({
        location:{protocol:server?"https:":"file:",search:server?"?server=1":""},
        document:{getElementById:get,createElement:tag=>new Element(tag)},
        URLSearchParams,URL,AbortController,setTimeout,clearTimeout,TextEncoder,fetch,crypto:webcrypto,confirm:()=>true
    });
    vm.runInContext(source,context);
    await new Promise(resolve=>setImmediate(resolve));
    get("type").value = "1";
    get("level").value = get("count").value = "1";
    get("topic").value = "数学";
    if (!server) {
        get("stem").value = "test";
        get("answer").value = "4";
        get("tags").value = "数学";
        await click("save");
        assert.equal(get("drafts").children[0].tag,"article");
        assert.equal(calls,0);
        get("endpoint").value = "https://example.invalid/custom-path";
        get("model").value = "test";
    }
    await click("generate");
    assert.equal(get("preview").querySelectorAll("b")[0].textContent,"<img src=x>");
    get("preview").querySelectorAll("input")[0].checked = true;
    await click("saveAll");
    assert(get("previews").hidden);
    if (server) {
        assert.equal(saved.length,1);
        await get("drafts").querySelectorAll("button").find(b=>b.textContent==="确认入池").onclick();
        assert.equal(saved.length,0);
    }
    get("type").value = "0";
    get("stem").value = "2+2?";
    get("answer").value = "4";
    get("tags").value = "数学";
    await click("assist");
    assert.equal(get("extra").value.split("\n")[get("answer").value.charCodeAt(0)-65],"4");
    await click("polish");
    assert.equal(get("review").textContent,"歧义检查");
    get("type").value = "2";
    await click("assist");
    assert.equal(get("extra").value,"甲\n乙\n丙\n丁");
    get("type").value = "1";
    get("media").value = "audio";
    await click("generate");
    assert.match(get("preview").querySelectorAll("small")[0].textContent,/待补音频/);
    broken = true;
    await click("generate");
    assert.equal(get("status").className,"error");
    assert(!get("workspace").disabled);
    console.log(server ? "Server mode OK" : "Offline mode OK");
}
Promise.all([test(true),test(false)]).catch(e=>{console.error(e);process.exitCode = 1;});
