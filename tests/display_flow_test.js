const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

function createHarness(initialGlobals = {}) {
    const elements = new Map();
    const timers = new Map();
    let nextTimerId = 1;
    const requests = [];
    const notyfErrors = [];
    const notyfSuccesses = [];

    function makeElement(id) {
        const listeners = {};
        const el = {
            id,
            innerHTML: '',
            textContent: '',
            value: '',
            checked: false,
            disabled: false,
            className: '',
            style: { display: 'block', zoom: '' },
            attributes: {},
            addEventListener(type, fn) {
                if (!listeners[type]) listeners[type] = [];
                listeners[type].push(fn);
            },
            dispatchEvent(type) {
                for (const fn of listeners[type] || []) fn({});
            },
            getAttribute(name) {
                return Object.prototype.hasOwnProperty.call(this.attributes, name) ? this.attributes[name] : null;
            },
            setAttribute(name, val) {
                this.attributes[name] = String(val);
            }
        };
        if (id === 'problemarea') {
            el.style.display = 'none';
        }
        return el;
    }

    function getEl(id) {
        if (!elements.has(id)) {
            elements.set(id, makeElement(id));
        }
        return elements.get(id);
    }

    // Seed radios and key elements
    getEl('radioChoice').checked = true;
    getEl('reshowproblem').disabled = true;
    getEl('autoNextInfoToggle').checked = true;
    getEl('autoNextInfoIntervalInput').value = '10';

    const teamCount = Array.isArray(initialGlobals.Teams) ? initialGlobals.Teams.length : 3;
    const teamNameCells = Array.from({ length: teamCount }, (_, i) => makeElement('tn' + i));
    const teamScoreCells = Array.from({ length: teamCount }, (_, i) => makeElement('ts' + i));
    const docListeners = {};
    const winListeners = {};
    const readyCbs = [];

    const document = {
        documentElement: { clientWidth: 1470 },
        body: { style: {} },
        getElementById(id) {
            if (id === 'problemMeta') {
                return elements.get('problemMeta') || null;
            }
            return getEl(id);
        },
        querySelector() {
            return document.documentElement;
        },
        querySelectorAll(selector) {
            if (selector === '.quiz-team-name') return teamNameCells;
            if (selector === '.quiz-team-score') return teamScoreCells;
            if (selector === 'input[name="questionType"]') return [getEl('radioChoice'), getEl('radioFillIn'), getEl('radioInfo')];
            return [];
        },
        addEventListener(type, fn) {
            if (!docListeners[type]) docListeners[type] = [];
            docListeners[type].push(fn);
        },
        onkeydown: null
    };

    const window = {
        document,
        onbeforeunload: null,
        addEventListener(type, fn) {
            if (!winListeners[type]) winListeners[type] = [];
            winListeners[type].push(fn);
        }
    };

    const context = {
        window,
        document,
        navigator: {},
        console,
        Math,
        Number,
        parseInt,
        isNaN,
        String,
        Array,
        Object,
        JSON,
        Promise,
        URLSearchParams,
        encodeURIComponent,
        setTimeout(fn) { return nextTimerId++; },
        clearTimeout() {},
        setInterval(fn, ms) {
            const id = nextTimerId++;
            timers.set(id, fn);
            return id;
        },
        clearInterval(id) {
            timers.delete(id);
        },
        Audio: function () { return { play() {} }; },
        Notyf: function () {
            return {
                error(msg) { notyfErrors.push(msg); },
                success(msg) { notyfSuccesses.push(msg); }
            };
        },
        bootstrap: {
            Toast: function (el) {
                return { el, shown: false, show() { this.shown = true; }, hide() { this.shown = false; } };
            }
        },
        Swal: {
            fire() { return Promise.resolve({ isConfirmed: false }); }
        },
        jQuery: null,
        $: null,
        competition_guid: 'test-guid',
        Teams: ['Alpha', 'Beta', 'Gamma'],
        scores: [0, 0, 0],
        team_keys: [0, 1, 2],
        last_problem_type: -1,
        last_problem_id: 0,
        has_initial_session: false,
        initial_session: null,
        initial_problem_html: '',
        server_now: Math.floor(Date.now() / 1000),
        ...initialGlobals
    };
    context.self = context;
    context.window = context;
    context.addEventListener = window.addEventListener;

    let ajaxHandler = () => ({ ok: true, error: '', data: {} });
    function $(arg) {
        if (arg === document) {
            return { ready(cb) { readyCbs.push(cb); } };
        }
        return { on() {} };
    }
    $.ajax = function (opts) {
        requests.push({ url: opts.url, data: opts.data, type: opts.type });
        let resolved;
        try {
            const res = ajaxHandler(opts);
            if (res && typeof res === 'object' && res.__httpError) {
                const body = res.body || { ok: false, error: 'error', data: {} };
                const xhr = {
                    status: res.status || 500,
                    responseJSON: body,
                    responseText: JSON.stringify(body)
                };
                if (typeof opts.error === 'function') {
                    opts.error(xhr, 'error', body.error || 'error');
                    return Promise.resolve(xhr);
                }
                return Promise.reject(xhr);
            }
            resolved = res;
            if (typeof opts.success === 'function') {
                opts.success(res);
            }
        } catch (err) {
            if (typeof opts.error === 'function') {
                opts.error({}, 'error', err);
            }
            return Promise.reject(err);
        }
        return Promise.resolve(resolved);
    };
    context.$ = $;
    context.jQuery = $;

    // Intercept innerHTML assignment on dymproblemarea so problemMeta gets parsed
    const dymArea = getEl('dymproblemarea');
    let dymHtml = '';
    Object.defineProperty(dymArea, 'innerHTML', {
        get() { return dymHtml; },
        set(val) {
            dymHtml = val;
            const m = /id="problemMeta" data-type="(\d+)" data-id="(\d+)"/.exec(val);
            if (m) {
                const meta = makeElement('problemMeta');
                meta.setAttribute('data-type', m[1]);
                meta.setAttribute('data-id', m[2]);
                elements.set('problemMeta', meta);
            } else {
                elements.delete('problemMeta');
            }
        }
    });

    vm.createContext(context);
    const displayModules = [
        'display_state.js',
        'display_ui.js',
        'display_sync.js',
        'display_timer.js',
        'display_scoring.js',
        'display_flow.js',
        'competition_display.js'
    ];
    for (const fileName of displayModules) {
        const jsCode = fs.readFileSync(path.join(__dirname, '..', 'assets', 'js', fileName), 'utf8');
        vm.runInContext(jsCode, context, { filename: fileName });
    }

    for (const fn of docListeners['DOMContentLoaded'] || []) {
        fn();
    }

    return {
        context,
        getEl,
        requests,
        notyfErrors,
        notyfSuccesses,
        timers,
        setAjaxHandler(fn) { ajaxHandler = fn; },
        tickTimerOnce() {
            const fns = Array.from(timers.values());
            for (const fn of fns) {
                if (typeof fn === 'function') fn();
            }
        }
    };
}

function makeProblemHtml(id, type = 0) {
    return `<div id="problemMeta" data-type="${type}" data-id="${id}"></div><div>Question ${id}</div>`;
}

// Scenario 1: Auto-round mode: draw Q1 -> Q2 snapshot write fail -> empty-body reshow retry -> grade -> next team
async function testAutoRoundFailureRecoveryAndNextTeam() {
    const h = createHarness();
    const ctx = h.context;

    // Configure auto-round mode: WinnerTakesAll = 1, timeBefore = 0, timeAfter = 15
    ctx.IsAutoScoring = 1;
    ctx.ResponderTimerMode = 0;
    ctx.IsWinnerTakesAll = 1;
    ctx.timeBefore = 0;
    ctx.timeAfter = 15;

    let consumedCount = 0;
    let sessionWriteFail = false;
    let lastDrawnId = 0;
    const syncedPayloads = [];
    const scorePosts = [];

    h.setAjaxHandler((opts) => {
        if (opts.url.startsWith('/main/competition/display/problem')) {
            if (opts.url.includes('requestcomplexity=1')) {
                return { ok: true, error: '', data: { complexity: 1 } };
            }
            if (opts.url.includes('reshow=1')) {
                assert.strictEqual(opts.data, '', 'Browser reshowLastProblem must send empty body');
                if (sessionWriteFail) {
                    return {
                        __httpError: true,
                        status: 500,
                        body: { ok: false, error: 'session_save_failed', data: { type: 0, id: lastDrawnId } }
                    };
                }
                return { ok: true, error: '', data: { type: 0, id: lastDrawnId, html: makeProblemHtml(lastDrawnId, 0) } };
            }
            consumedCount++;
            lastDrawnId = consumedCount;
            if (sessionWriteFail) {
                return {
                    __httpError: true,
                    status: 500,
                    body: { ok: false, error: 'session_save_failed', data: { type: 0, id: lastDrawnId } }
                };
            }
            return { ok: true, error: '', data: { type: 0, id: lastDrawnId, html: makeProblemHtml(lastDrawnId, 0) } };
        }
        if (opts.url === '/main/competition/display/session') {
            syncedPayloads.push({
                ...opts.data,
                parsedState: opts.data.state ? JSON.parse(opts.data.state) : null
            });
            return { ok: true, error: '', data: {} };
        }
        if (opts.url.startsWith('/main/competition/display/scores')) {
            scorePosts.push(opts.url);
            return { ok: true, error: '', data: {} };
        }
        return { ok: true, error: '', data: {} };
    });

    // Step 1: Team 1 (Alpha) draws Q1 normally
    ctx.buttonNextProblem();
    assert.strictEqual(consumedCount, 1);
    assert.strictEqual(ctx.Round_Team, 1);
    assert.strictEqual(ctx.Round_Team_Cnt, 1);
    assert.strictEqual(ctx.Round_Count, 1);
    assert.strictEqual(ctx.SelectedTeam, 1);
    assert.strictEqual(ctx.ProblemID, 1);
    assert.strictEqual(ctx.Team_Problems_Count, 1);
    assert.strictEqual(ctx.RoundAnswering, 1);
    assert.strictEqual(ctx.IsStarted, 1);
    assert.strictEqual(ctx.Seconds, 15);

    // Team 1 finishes answering (wrong, so turn passes to Team 2)
    ctx.ShowAnswer();
    assert.strictEqual(ctx.IsRoundFlowRunning, 0);
    assert.strictEqual(ctx.IsRoundDelayed, 0);
    ctx.autoScoring_Incorrect();

    // Step 2: Next turn (Team 2 Beta), simulate session.json write failure on Q2
    sessionWriteFail = true;
    ctx.buttonNextProblem();

    assert.strictEqual(consumedCount, 2, 'Server drew and consumed Q2');
    assert.strictEqual(lastDrawnId, 2);
    // Crucial assertions: Team 2 must NOT be rolled back to Team 1!
    assert.strictEqual(ctx.Round_Team, 2, 'Round_Team must stay on Team 2 after session_save_failed');
    assert.strictEqual(ctx.Round_Team_Cnt, 2, 'Round_Team_Cnt must stay at 2');
    assert.strictEqual(ctx.Round_Count, 1);
    assert.strictEqual(ctx.SelectedTeam, 2);
    assert.strictEqual(ctx.IsRoundDelayed, 0, 'RoundDelay must NOT run on session_save_failed');
    assert.strictEqual(ctx.IsRoundFlowRunning, 1, 'Round flow must stay active awaiting reshow recovery');
    assert.strictEqual(ctx.RoundAnswering, 0);
    assert.strictEqual(ctx.ProblemID, 1, 'ProblemID must not advance until Q2 is actually rendered');
    assert.strictEqual(ctx.Team_Problems_Count, 0, 'Team_Problems_Count must not increment before Q2 renders');
    assert.strictEqual(h.getEl('reshowproblem').disabled, false, '#reshowproblem must be enabled for retry');
    assert.strictEqual(h.getEl('nextproblem').disabled, true, '#nextproblem must remain disabled');

    // Retrying while disk is still read-only keeps state intact
    ctx.reshowLastProblem();
    assert.strictEqual(consumedCount, 2);
    assert.strictEqual(ctx.Round_Team, 2);
    assert.strictEqual(ctx.ProblemID, 1);
    assert.strictEqual(ctx.IsRoundFlowRunning, 1);

    // Step 3: Disk permissions restored -> click「重新显示上一题」
    sessionWriteFail = false;
    syncedPayloads.length = 0;
    ctx.reshowLastProblem();
    await ctx.sessionSyncChain;

    assert.strictEqual(consumedCount, 2, 'Retry must NOT consume another problem from bank');
    assert.strictEqual(ctx.ProblemID, 2, 'ProblemID must increment to 2');
    assert.strictEqual(h.getEl('problemtitle').innerHTML, '第2题');
    assert.strictEqual(ctx.Team_Problems_Count, 1, 'Winner-takes-all Team_Problems_Count must increment once');
    assert.strictEqual(ctx.RoundAnswering, 1, 'RoundAnswering must become 1');
    assert.strictEqual(ctx.IsRoundFlowRunning, 1);
    assert.strictEqual(ctx.Round_Team, 2);
    assert.strictEqual(ctx.SelectedTeam, 2);
    assert.strictEqual(ctx.IsStarted, 1, 'Answering timer must start after retry succeeds');
    assert.strictEqual(ctx.IntervalMode, 0);
    assert.strictEqual(ctx.Seconds, 15);
    assert.ok(syncedPayloads.some((p) => p.timer_action === 'start'
        && p.parsedState.round_team === 2
        && p.parsedState.problem_number === 2
        && p.parsedState.round_answering === true
        && p.parsedState.team_problems_count === 1),
        'syncSession must persist recovered round_team=2, problem_number=2, round_answering=true, timer=start');

    // Clicking reshow a second time must be a pure idempotent re-render (no double increment!)
    const syncCountBeforeExtraReshow = syncedPayloads.length;
    ctx.reshowLastProblem();
    assert.strictEqual(ctx.ProblemID, 2);
    assert.strictEqual(ctx.Team_Problems_Count, 1);
    assert.strictEqual(syncedPayloads.length, syncCountBeforeExtraReshow);

    // Step 4: Team 2 answers -> ShowAnswer & grade
    ctx.ShowAnswer();
    assert.strictEqual(ctx.IsRoundFlowRunning, 0);
    assert.strictEqual(ctx.IsRoundDelayed, 0);
    ctx.autoScoring_Incorrect();
    assert.strictEqual(scorePosts.length, 2);

    // Step 5: Next team (Team 3 Gamma) draws Q3 — must advance cleanly to Team 3, NOT repeat Team 2
    ctx.buttonNextProblem();
    assert.strictEqual(consumedCount, 3);
    assert.strictEqual(ctx.Round_Team, 3, 'Must advance cleanly to Team 3 after Team 2');
    assert.strictEqual(ctx.Round_Team_Cnt, 3);
    assert.strictEqual(ctx.SelectedTeam, 3);
    assert.strictEqual(ctx.ProblemID, 3);
    assert.strictEqual(ctx.RoundAnswering, 1);
}

// Scenario 2: Auto-round with timeBefore > 0 + F5 refresh between failure and retry
async function testAutoRoundF5RefreshBeforeRetry() {
    const now = Math.floor(Date.now() / 1000);
    const h = createHarness({
        server_now: now,
        last_problem_type: 0,
        last_problem_id: 2,
        has_initial_session: true,
        initial_problem_html: makeProblemHtml(1, 0),
        initial_session: {
            current_type: 0,
            current_id: 1,
            round_team: 2,
            round_team_cnt: 2,
            round_count: 1,
            team_problems_count: 0,
            round_answering: false,
            round_delayed: false,
            round_flow_running: true,
            selected_team: 2,
            mode: 'round',
            auto_scoring: true,
            winner_takes_all: true,
            time_before: 3,
            time_after: 12,
            problem_number: 1,
            timer_started_at: now - 10,
            timer_duration: 3,
            timer_paused: false,
            timer_mode: 2
        }
    });
    const ctx = h.context;

    assert.strictEqual(ctx.Round_Team, 2, 'F5 restore must keep Round_Team=2');
    assert.strictEqual(ctx.IsRoundDelayed, 0, 'F5 restore must NOT call RoundDelay when unsaved draw exists');
    assert.strictEqual(ctx.IsRoundFlowRunning, 1, 'F5 restore must preserve IsRoundFlowRunning=1');
    assert.strictEqual(h.getEl('reshowproblem').disabled, false);

    let reshowEmptyBody = null;
    h.setAjaxHandler((opts) => {
        if (opts.url.includes('reshow=1')) {
            reshowEmptyBody = opts.data;
            return { ok: true, error: '', data: { type: 0, id: 2, html: makeProblemHtml(2, 0) } };
        }
        return { ok: true, error: '', data: {} };
    });

    ctx.reshowLastProblem();
    assert.strictEqual(reshowEmptyBody, '');
    assert.strictEqual(ctx.ProblemID, 2);
    assert.strictEqual(ctx.Team_Problems_Count, 1);
    assert.strictEqual(ctx.RoundAnswering, 1);
    assert.strictEqual(ctx.IsStarted, 1);
    assert.strictEqual(ctx.Seconds, 12);
}

// Scenario 3: Responder mode write failure -> empty-body reshow triggers ResponderFlow once
async function testResponderModeFailureRecovery() {
    const h = createHarness();
    const ctx = h.context;
    ctx.IsAutoScoring = 1;
    ctx.ResponderTimerMode = 1;
    ctx.timeBefore = 3;
    ctx.timeAfter = 15;

    let failWrite = true;
    let drawCalls = 0;
    h.setAjaxHandler((opts) => {
        if (opts.url.startsWith('/main/competition/display/problem')) {
            if (opts.url.includes('reshow=1')) {
                assert.strictEqual(opts.data, '');
                return { ok: true, error: '', data: { type: 0, id: 5, html: makeProblemHtml(5, 0) } };
            }
            drawCalls++;
            if (failWrite) {
                return {
                    __httpError: true,
                    status: 500,
                    body: { ok: false, error: 'session_save_failed', data: { type: 0, id: 5 } }
                };
            }
            return { ok: true, error: '', data: { type: 0, id: 5, html: makeProblemHtml(5, 0) } };
        }
        return { ok: true, error: '', data: {} };
    });

    ctx.buttonNextProblem();
    assert.strictEqual(drawCalls, 1);
    assert.strictEqual(ctx.IsResponderFlowRunning, 0);
    assert.strictEqual(ctx.ProblemID, 0);
    assert.strictEqual(h.getEl('reshowproblem').disabled, false);

    failWrite = false;
    ctx.reshowLastProblem();
    assert.strictEqual(drawCalls, 1, 'Must not draw again on reshow');
    assert.strictEqual(ctx.ProblemID, 1);
    assert.strictEqual(ctx.IsResponderFlowRunning, 1, 'ResponderFlow must start after recovery');
    assert.strictEqual(ctx.IntervalMode, 1);
    assert.strictEqual(ctx.Seconds, 3);
}

// Scenario 4: Auto-round with non-zero timeBefore countdown & IsWinnerTakesAll=0
async function testAutoRoundWithTimeBeforeCountdownAndCorrectAnswer() {
    const h = createHarness();
    const ctx = h.context;
    ctx.IsAutoScoring = 1;
    ctx.ResponderTimerMode = 0;
    ctx.IsWinnerTakesAll = 0;
    ctx.timeBefore = 2;
    ctx.timeAfter = 10;

    let failWrite = true;
    let drawCalls = 0;
    h.setAjaxHandler((opts) => {
        if (opts.url.startsWith('/main/competition/display/problem')) {
            if (opts.url.includes('requestcomplexity=1')) return { ok: true, error: '', data: { complexity: 1 } };
            if (opts.url.includes('reshow=1')) {
                assert.strictEqual(opts.data, '');
                return { ok: true, error: '', data: { type: 0, id: 10 + drawCalls, html: makeProblemHtml(10 + drawCalls, 0) } };
            }
            drawCalls++;
            if (failWrite && drawCalls === 1) {
                return {
                    __httpError: true,
                    status: 500,
                    body: { ok: false, error: 'session_save_failed', data: { type: 0, id: 11 } }
                };
            }
            return { ok: true, error: '', data: { type: 0, id: 10 + drawCalls, html: makeProblemHtml(10 + drawCalls, 0) } };
        }
        return { ok: true, error: '', data: {} };
    });

    // Start Team 1 with timeBefore=2 countdown -> tick down to 0 -> triggers Problem(0) which fails
    ctx.buttonNextProblem();
    assert.strictEqual(ctx.Round_Team, 1);
    assert.strictEqual(ctx.IntervalMode, 2);
    assert.strictEqual(ctx.Seconds, 2);
    h.tickTimerOnce();
    assert.strictEqual(ctx.Seconds, 1);
    h.tickTimerOnce();
    assert.strictEqual(drawCalls, 1);
    assert.strictEqual(ctx.Round_Team, 1);
    assert.strictEqual(ctx.Round_Count, 1);
    assert.strictEqual(ctx.IsRoundDelayed, 0);
    assert.strictEqual(ctx.IsRoundFlowRunning, 1);
    assert.strictEqual(ctx.RoundAnswering, 0);
    assert.strictEqual(ctx.ProblemID, 0);

    // Recover Q1 via empty-body reshow
    failWrite = false;
    ctx.reshowLastProblem();
    assert.strictEqual(drawCalls, 1);
    assert.strictEqual(ctx.ProblemID, 1);
    assert.strictEqual(ctx.RoundAnswering, 1);
    assert.strictEqual(ctx.IsStarted, 1);
    assert.strictEqual(ctx.IntervalMode, 0);
    assert.strictEqual(ctx.Seconds, 10);

    // Grade Team 1 correct (IsWinnerTakesAll=0 does not set IsRoundDelayed), advance to Team 2
    ctx.ShowAnswer();
    ctx.autoScoring_Correct();
    assert.strictEqual(ctx.scores[0], 1);
    assert.strictEqual(ctx.IsRoundDelayed, 0);

    ctx.buttonNextProblem();
    assert.strictEqual(ctx.Round_Team, 2, 'Team must advance to Team 2 after Team 1 answered');
    assert.strictEqual(ctx.SelectedTeam, 2);
    h.tickTimerOnce();
    h.tickTimerOnce();
    assert.strictEqual(drawCalls, 2);
    assert.strictEqual(ctx.ProblemID, 2);
}

// Scenario 5: Normal reshow failure on an already-displayed & revealed problem (e.g. Q3 with id=5)
// must preserve ProblemID, answer visibility, timer, and scoring state across failure -> retry
async function testNormalReshowFailureOnRevealedProblemPreservesState() {
    for (const modeCfg of [
        { name: 'responder', responderTimerMode: 1 },
        { name: 'round', responderTimerMode: 0 }
    ]) {
        const h = createHarness({
            scores: [2, 1, 0]
        });
        const ctx = h.context;
        ctx.IsAutoScoring = 1;
        ctx.ResponderTimerMode = modeCfg.responderTimerMode;
        ctx.timeBefore = 3;
        ctx.timeAfter = 15;
        ctx.ProblemID = 3;
        ctx.CurrentProblemType = 0;
        ctx.CurrentProblemID = 5;
        ctx.LastProblemType = 0;
        ctx.LastProblemID = 5;
        ctx.SelectedTeam = 1;
        ctx.Team_Problems_Count = 1;
        ctx.Round_Team = 2;
        ctx.Round_Team_Cnt = 2;
        ctx.Round_Count = 1;
        ctx.IsRoundFlowRunning = 0;
        ctx.IsResponderFlowRunning = 0;
        ctx.applyRenderedProblem(makeProblemHtml(5, 0), 0, {
            problemNumber: 3,
            infoId: 0,
            showAnswer: false,
            discarded: false
        });
        ctx.ShowAnswer();

        assert.strictEqual(ctx.ProblemID, 3);
        assert.strictEqual(ctx.IsShowAnswer, 1);
        assert.strictEqual(h.getEl('ansarea').style.display, 'block');
        assert.strictEqual(h.getEl('showanswer').disabled, true);
        assert.strictEqual(ctx.isConfirmPending, true);

        let failWrite = true;
        let reshowCalls = 0;
        let drawCalls = 0;
        let scorePosts = 0;
        h.setAjaxHandler((opts) => {
            if (opts.url.startsWith('/main/competition/display/problem')) {
                if (opts.url.includes('reshow=1')) {
                    reshowCalls++;
                    assert.strictEqual(opts.data, '');
                    if (failWrite) {
                        return {
                            __httpError: true,
                            status: 500,
                            body: { ok: false, error: 'session_save_failed', data: { type: 0, id: 5 } }
                        };
                    }
                    return { ok: true, error: '', data: { type: 0, id: 5, html: makeProblemHtml(5, 0) } };
                }
                drawCalls++;
                return { ok: true, error: '', data: {} };
            }
            if (opts.url.startsWith('/main/competition/display/scores')) {
                scorePosts++;
                return { ok: true, error: '', data: {} };
            }
            return { ok: true, error: '', data: {} };
        });

        // First reshow fails snapshot save
        ctx.reshowLastProblem();
        assert.strictEqual(reshowCalls, 1);
        assert.strictEqual(ctx.pendingUnsavedDraw, null, `(${modeCfg.name}) normal reshow failure must not set pendingUnsavedDraw`);
        assert.strictEqual(ctx.ProblemID, 3);
        assert.strictEqual(ctx.IsShowAnswer, 1);

        // Second reshow succeeds
        failWrite = false;
        ctx.reshowLastProblem();
        assert.strictEqual(reshowCalls, 2);
        assert.strictEqual(drawCalls, 0);
        assert.strictEqual(scorePosts, 0);
        assert.strictEqual(ctx.pendingUnsavedDraw, null);
        assert.strictEqual(ctx.ProblemID, 3, `(${modeCfg.name}) ProblemID must remain 3`);
        assert.strictEqual(h.getEl('problemtitle').innerHTML, '第3题');
        assert.strictEqual(ctx.CurrentProblemID, 5);
        assert.strictEqual(ctx.IsShowAnswer, 1, `(${modeCfg.name}) answer visibility must stay revealed`);
        assert.strictEqual(h.getEl('ansarea').style.display, 'block');
        assert.strictEqual(h.getEl('showanswer').disabled, true);
        assert.strictEqual(ctx.IsStarted, 0, `(${modeCfg.name}) timer must remain stopped`);
        assert.strictEqual(ctx.IsResponderFlowRunning, 0, `(${modeCfg.name}) ResponderFlow must not start`);
        assert.strictEqual(ctx.IsRoundFlowRunning, 0, `(${modeCfg.name}) RoundFlow must not start`);
        assert.strictEqual(ctx.Team_Problems_Count, 1, `(${modeCfg.name}) Team_Problems_Count must stay 1`);
        assert.strictEqual(ctx.Round_Team, 2);
        assert.deepStrictEqual(Array.from(ctx.scores), [2, 1, 0]);
        assert.strictEqual(ctx.isConfirmPending, true);
    }
}

async function testEndCompetitionDoubleConfirmation() {
    const swalResponses = [];
    const h = createHarness({
        location: { href: '' },
        Swal: {
            fire(opts) {
                const next = swalResponses.shift() || { isConfirmed: false, isDenied: false, isDismissed: true };
                return Promise.resolve(next);
            }
        }
    });
    const ctx = h.context;
    const endCalls = [];
    h.setAjaxHandler((opts) => {
        if (opts.url.startsWith('/main/competition/display/enddisplay')) {
            endCalls.push(opts.url);
            return { ok: true, error: '', data: { status: 'FINISHED' } };
        }
        return { ok: true, error: '', data: {} };
    });

    // 1) Dismissing the dialog must NOT pause or finish the competition or clear onbeforeunload
    swalResponses.push({ isConfirmed: false, isDenied: false, isDismissed: true });
    ctx.EndCompetition();
    await new Promise((r) => setImmediate(r));
    assert.strictEqual(endCalls.length, 0);
    assert.strictEqual(typeof ctx.onbeforeunload, 'function');

    // 2) Choosing "结束比赛" (isDenied) and cancelling the second confirmation must NOT finish
    swalResponses.push({ isConfirmed: false, isDenied: true, isDismissed: false });
    swalResponses.push({ isConfirmed: false, isDenied: false, isDismissed: true });
    ctx.EndCompetition();
    await new Promise((r) => setImmediate(r));
    await new Promise((r) => setImmediate(r));
    assert.strictEqual(endCalls.length, 0);
    assert.strictEqual(typeof ctx.onbeforeunload, 'function');

    // 3) Choosing "结束比赛" (isDenied) and confirming the second prompt sends action=1
    swalResponses.push({ isConfirmed: false, isDenied: true, isDismissed: false });
    swalResponses.push({ isConfirmed: true, isDenied: false, isDismissed: false });
    ctx.EndCompetition();
    await new Promise((r) => setImmediate(r));
    await new Promise((r) => setImmediate(r));
    assert.strictEqual(endCalls.length, 1);
    assert.ok(endCalls[0].includes('action=1'));
    assert.strictEqual(ctx.onbeforeunload, undefined);
}

async function testTeamNameRenderedViaTextContent() {
    const xssTeam = '<img src=x onerror=alert(1)> & "Quote"';
    const h = createHarness({
        Teams: [xssTeam, 'Beta', 'Gamma'],
        scores: [0, 0, 0]
    });
    const ctx = h.context;
    h.setAjaxHandler(() => ({ ok: true, error: '', data: {} }));

    ctx.SelectedTeam = 1;
    ctx.IsAutoScoring = 1;
    ctx.applyRenderedProblem(makeProblemHtml(1, 0), 0, { problemNumber: 1 });
    ctx.ShowAnswer();

    assert.strictEqual(h.getEl('teamName_t1').textContent, xssTeam);
    assert.strictEqual(h.getEl('teamName_t1').innerHTML, '');
    ctx.refreshTeamTableDisplay();
    const cells = h.context.document.querySelectorAll('.quiz-team-name');
    assert.strictEqual(cells[0].textContent, xssTeam);
    assert.strictEqual(cells[0].innerHTML, '');
}

async function testDisplayStateCollectionAndDefaults() {
    const h = createHarness({
        Teams: ['TeamA', 'TeamB', 'TeamC', 'TeamD'],
        scores: [0, 0, 0, 0],
        team_keys: [0, 1, 2, 3],
        last_problem_type: 1,
        last_problem_id: 7
    });
    const ctx = h.context;

    assert.ok(ctx.ResponderDisplay && ctx.DisplayState, 'ResponderDisplay and DisplayState must be initialized');
    const fresh = ctx.createInitialState();
    assert.strictEqual(fresh.IsAutoScoring, 1);
    assert.strictEqual(fresh.ResponderTimerMode, 1);
    assert.strictEqual(fresh.Round_Team, 4);
    assert.strictEqual(fresh.LastProblemType, 1);
    assert.strictEqual(fresh.LastProblemID, 7);
    assert.strictEqual(fresh.EarlyWarningCount.length, 4);

    // Bidirectional proxy between window globals and DisplayState
    ctx.IsAutoScoring = 0;
    ctx.ResponderTimerMode = 0;
    ctx.defaultTime = 45;
    ctx.DefaultType = 2;
    ctx.ProblemID = 5;
    ctx.InfoID = 3;
    ctx.IsAutoNextInfo = 0;
    ctx.AutoNextInfoInterval = 7;
    ctx.IsShowAnswer = 0;
    ctx.IsDiscarded = 1;
    assert.strictEqual(ctx.DisplayState.IsAutoScoring, 0);
    assert.strictEqual(ctx.DisplayState.defaultTime, 45);
    assert.strictEqual(ctx.getCurrentModeString(), 'timer');

    let snapshot = ctx.collectSessionState();
    assert.strictEqual(snapshot.mode, 'timer');
    assert.strictEqual(snapshot.auto_scoring, false);
    assert.strictEqual(snapshot.default_time, 45);
    assert.strictEqual(snapshot.default_type, 2);
    assert.strictEqual(snapshot.problem_number, 5);
    assert.strictEqual(snapshot.info_id, 3);
    assert.strictEqual(snapshot.auto_next_info, false);
    assert.strictEqual(snapshot.auto_next_info_interval, 7);
    assert.strictEqual(snapshot.time_responding, 15);
    assert.strictEqual(snapshot.show_answer, false);
    assert.strictEqual(snapshot.discarded, true);
    assert.deepStrictEqual(Array.from(snapshot.team_order), [0, 1, 2, 3]);

    ctx.DisplayState.IsAutoScoring = 1;
    assert.strictEqual(ctx.IsAutoScoring, 1);
    assert.strictEqual(ctx.getCurrentModeString(), 'round');

    ctx.DisplayState.ResponderTimerMode = 1;
    snapshot = ctx.collectSessionState();
    assert.strictEqual(snapshot.mode, 'responder');
    assert.strictEqual(snapshot.auto_scoring, true);
}

async function testTimerPauseResumeStopAndUrgentState() {
    const h = createHarness();
    const ctx = h.context;
    const syncActions = [];
    h.setAjaxHandler((opts) => {
        if (opts.url === '/main/competition/display/session') {
            syncActions.push({
                action: opts.data.timer_action,
                duration: opts.data.timer_duration,
                remaining: opts.data.timer_remaining,
                mode: opts.data.timer_mode
            });
        }
        return { ok: true, error: '', data: {} };
    });

    ctx.IsAutoScoring = 0;
    ctx.ResponderTimerMode = 0;
    ctx.defaultTime = 7;
    ctx.Interval_setTime(7);
    assert.strictEqual(h.getEl('NowTime').innerHTML, '00:07');
    assert.strictEqual(h.getEl('Timer1').getAttribute('data-urgent'), 'false');

    // Start countdown
    ctx.Interval_Start();
    await ctx.sessionSyncChain;
    assert.strictEqual(ctx.IsStarted, 1);
    assert.strictEqual(ctx.IsPaused, 0);
    assert.strictEqual(h.getEl('IntervalSet').disabled, true);
    assert.strictEqual(h.getEl('IntervalStop').disabled, false);
    assert.strictEqual(h.getEl('Timer1').getAttribute('data-urgent'), 'false');
    assert.strictEqual(syncActions[syncActions.length - 1].action, 'start');

    // Tick down to 5s -> enters urgent state
    h.tickTimerOnce();
    assert.strictEqual(ctx.Seconds, 6);
    assert.strictEqual(h.getEl('Timer1').getAttribute('data-urgent'), 'false');
    h.tickTimerOnce();
    assert.strictEqual(ctx.Seconds, 5);
    assert.strictEqual(h.getEl('NowTime').innerHTML, '00:05');
    assert.strictEqual(h.getEl('Timer1').getAttribute('data-urgent'), 'true');

    // Pause -> urgent clears, syncs pause with remaining=5
    ctx.Interval_Start();
    await ctx.sessionSyncChain;
    assert.strictEqual(ctx.IsStarted, 1);
    assert.strictEqual(ctx.IsPaused, 1);
    assert.strictEqual(h.getEl('Timer1').getAttribute('data-urgent'), 'false');
    assert.strictEqual(syncActions[syncActions.length - 1].action, 'pause');
    assert.strictEqual(syncActions[syncActions.length - 1].remaining, 5);

    // Resume -> urgent resumes since Seconds <= 5
    ctx.Interval_Start();
    await ctx.sessionSyncChain;
    assert.strictEqual(ctx.IsStarted, 1);
    assert.strictEqual(ctx.IsPaused, 0);
    assert.strictEqual(h.getEl('Timer1').getAttribute('data-urgent'), 'true');
    assert.strictEqual(syncActions[syncActions.length - 1].action, 'start');
    assert.strictEqual(syncActions[syncActions.length - 1].duration, 5);

    // Stop -> resets back to defaultTime and disables stop button
    ctx.Interval_Stop();
    await ctx.sessionSyncChain;
    assert.strictEqual(ctx.IsStarted, 0);
    assert.strictEqual(ctx.IsPaused, 0);
    assert.strictEqual(ctx.Seconds, 7);
    assert.strictEqual(h.getEl('NowTime').innerHTML, '00:07');
    assert.strictEqual(h.getEl('IntervalSet').disabled, false);
    assert.strictEqual(h.getEl('IntervalStop').disabled, true);
    assert.strictEqual(h.getEl('Timer1').getAttribute('data-urgent'), 'false');
    assert.strictEqual(syncActions[syncActions.length - 1].action, 'stop');
}

async function testEarlyResponderWarningAndAutoDeduction() {
    const warnings = [];
    const scoreUpdates = [];
    const h = createHarness({
        scores: [5, 3, 2],
        Swal: {
            fire(opts) {
                warnings.push({ title: opts.title, text: opts.text });
                return Promise.resolve({ isConfirmed: false });
            }
        }
    });
    const ctx = h.context;
    h.setAjaxHandler((opts) => {
        if (opts.url.startsWith('/main/competition/display/scores')) {
            scoreUpdates.push(opts.url);
        }
        return { ok: true, error: '', data: {} };
    });

    ctx.IsAutoScoring = 1;
    ctx.ResponderTimerMode = 1;
    ctx.timeBefore = 3;
    ctx.IsEarlyResponderWarning = 1;
    ctx.EarlyResponderWarningTriggerCount = 3;
    ctx.EarlyResponderWarningSubValue = 2;

    ctx.ResponderFlow();
    assert.strictEqual(ctx.IsResponderFlowRunning, 1);
    assert.strictEqual(ctx.EarlyResponding, 1);

    // 1st early buzz by Team 1 (A = 65)
    await ctx.document.onkeydown({ keyCode: 65 });
    assert.strictEqual(ctx.EarlyWarningCount[0], 1);
    assert.strictEqual(ctx.scores[0], 5);
    assert.strictEqual(scoreUpdates.length, 0);
    assert.strictEqual(ctx.IsResponderFlowRunning, 1, 'ResponderFlow must restart after warning modal closes');
    assert.strictEqual(ctx.EarlyResponding, 1);
    assert.ok(warnings.some((w) => w.title === '提早抢答警告' && w.text.includes('1/3 次')));

    // 2nd early buzz by Team 1
    await ctx.document.onkeydown({ keyCode: 65 });
    assert.strictEqual(ctx.EarlyWarningCount[0], 2);
    assert.strictEqual(ctx.scores[0], 5);
    assert.strictEqual(scoreUpdates.length, 0);

    // 3rd early buzz -> triggers auto deduction (-2) and modulo reset to 0
    await ctx.document.onkeydown({ keyCode: 65 });
    assert.strictEqual(ctx.EarlyWarningCount[0], 0);
    assert.strictEqual(ctx.scores[0], 3);
    assert.strictEqual(h.getEl('teamscore0').innerHTML, 3);
    assert.strictEqual(scoreUpdates.length, 1);
    assert.ok(scoreUpdates[0].includes('team=0&score=3'));
    assert.ok(warnings[warnings.length - 1].text.includes('已自动扣除 2 分'));
    assert.strictEqual(ctx.IsResponderFlowRunning, 1);

    // Let pre-countdown expire -> enters active buzz-in state, then Team 2 (B = 66) buzzes in
    ctx.timeAfter = 12;
    h.tickTimerOnce();
    h.tickTimerOnce();
    h.tickTimerOnce();
    assert.strictEqual(ctx.Responding, 1);
    assert.strictEqual(ctx.EarlyResponding, 0);
    await ctx.document.onkeydown({ keyCode: 66 });
    assert.strictEqual(ctx.Responding, 0);
    assert.strictEqual(ctx.SelectedTeam, 2);
    assert.strictEqual(h.getEl('NowInfo').textContent, 'Beta');
    assert.strictEqual(ctx.IsStarted, 1);
    assert.strictEqual(ctx.Seconds, 12);
}

async function testScoringSortDescAndAsc() {
    const h = createHarness({
        Teams: ['Alpha', 'Beta', 'Gamma', 'Delta'],
        scores: [5, -1, 10, 5],
        team_keys: [0, 1, 2, 3]
    });
    const ctx = h.context;
    ctx.EarlyWarningCount = [2, 1, 0, 3];

    ctx.sortTeamsByScoresDesc();
    // Order expected: Gamma(10, key 2), Alpha(5, key 0), Delta(5, key 3), Beta(-1, key 1)
    assert.deepStrictEqual(Array.from(ctx.Teams), ['Gamma', 'Alpha', 'Delta', 'Beta']);
    assert.deepStrictEqual(Array.from(ctx.scores), [10, 5, 5, -1]);
    assert.deepStrictEqual(Array.from(ctx.team_keys), [2, 0, 3, 1]);
    assert.deepStrictEqual(Array.from(ctx.EarlyWarningCount), [0, 2, 3, 1]);

    const nameCells = ctx.document.querySelectorAll('.quiz-team-name');
    const scoreCells = ctx.document.querySelectorAll('.quiz-team-score');
    assert.strictEqual(nameCells[0].textContent, 'Gamma');
    assert.strictEqual(nameCells[1].textContent, 'Alpha');
    assert.strictEqual(nameCells[2].textContent, 'Delta');
    assert.strictEqual(nameCells[3].textContent, 'Beta');
    assert.strictEqual(scoreCells[0].innerHTML, 10);
    assert.strictEqual(scoreCells[3].innerHTML, '-');
    assert.strictEqual(h.getEl('teamscore3').innerHTML, '-');
    assert.strictEqual(h.getEl('btn13').disabled, true, 'Eliminated Beta (+) button must be disabled');
    assert.strictEqual(h.getEl('btn23').disabled, true, 'Eliminated Beta (-) button must be disabled');

    // Restore ascending team_keys order
    ctx.sortTeamsByKeyAsc();
    assert.deepStrictEqual(Array.from(ctx.Teams), ['Alpha', 'Beta', 'Gamma', 'Delta']);
    assert.deepStrictEqual(Array.from(ctx.scores), [5, -1, 10, 5]);
    assert.deepStrictEqual(Array.from(ctx.team_keys), [0, 1, 2, 3]);
    assert.deepStrictEqual(Array.from(ctx.EarlyWarningCount), [2, 1, 0, 3]);
    assert.strictEqual(nameCells[0].textContent, 'Alpha');
    assert.strictEqual(nameCells[1].textContent, 'Beta');
    assert.strictEqual(scoreCells[1].innerHTML, '-');
    assert.strictEqual(scoreCells[2].innerHTML, 10);
    assert.strictEqual(h.getEl('teamscore1').innerHTML, '-');
    assert.strictEqual(h.getEl('btn11').disabled, true);
    assert.strictEqual(h.getEl('btn10').disabled, false);
}

async function testInfoAutoNextInRoundResponderAndRestore() {
    // Part A: Round mode auto-reveal, pause/resume, manual ShowNextInfo reset, Interval_Stop, and UI settings
    const h = createHarness();
    const ctx = h.context;
    const syncedStates = [];
    let infoDrawCount = 0;

    h.setAjaxHandler((opts) => {
        if (opts.url.startsWith('/main/competition/display/problem')) {
            if (opts.url.includes('requestcomplexity=1')) {
                return { ok: true, error: '', data: { complexity: 1 } };
            }
            infoDrawCount++;
            return { ok: true, error: '', data: { type: 2, id: 100 + infoDrawCount, html: makeProblemHtml(100 + infoDrawCount, 2) } };
        }
        if (opts.url === '/main/competition/display/session' && opts.data && opts.data.state) {
            syncedStates.push(JSON.parse(opts.data.state));
        }
        return { ok: true, error: '', data: {} };
    });

    // Configure via UI settings controls: interval = 3s
    const intervalInput = h.getEl('autoNextInfoIntervalInput');
    intervalInput.value = '0';
    intervalInput.dispatchEvent('change');
    assert.strictEqual(ctx.AutoNextInfoInterval, 10, 'Invalid interval <= 0 must be rejected');
    assert.strictEqual(intervalInput.value, '10');
    assert.ok(h.notyfErrors.length >= 1);

    intervalInput.value = '3';
    intervalInput.dispatchEvent('change');
    assert.strictEqual(ctx.AutoNextInfoInterval, 3);

    ctx.IsAutoScoring = 1;
    ctx.ResponderTimerMode = 0;
    ctx.timeBefore = 0;
    ctx.timeAfter = 15;
    ctx.DefaultType = 2;

    // Draw Info Q1 -> Info 1 reveals immediately
    ctx.buttonNextProblem();
    await ctx.sessionSyncChain;
    assert.strictEqual(ctx.CurrentProblemType, 2);
    assert.strictEqual(ctx.InfoID, 1);
    assert.strictEqual(h.getEl('d1area').style.display, 'block');
    assert.strictEqual(h.getEl('d2area').style.display, 'none');
    assert.strictEqual(h.getEl('nextinfo').disabled, false);
    assert.strictEqual(syncedStates[syncedStates.length - 1].info_id, 1);

    // 2s elapsed -> Info 2 not yet revealed; 3rd second -> Info 2 revealed
    h.tickTimerOnce();
    h.tickTimerOnce();
    assert.strictEqual(ctx.InfoID, 1);
    h.tickTimerOnce();
    assert.strictEqual(ctx.InfoID, 2);
    assert.strictEqual(h.getEl('d2area').style.display, 'block');

    // Pause main timer -> auto-info must pause too
    ctx.Interval_Start();
    assert.strictEqual(ctx.IsPaused, 1);
    for (let i = 0; i < 5; i++) h.tickTimerOnce();
    assert.strictEqual(ctx.InfoID, 2, 'Auto-next-info must pause while countdown is paused');

    // Resume main timer -> wait 2s then manually click ShowNextInfo -> resets interval for Info 4
    ctx.Interval_Start();
    assert.strictEqual(ctx.IsPaused, 0);
    h.tickTimerOnce();
    h.tickTimerOnce();
    assert.strictEqual(ctx.InfoID, 2);
    ctx.ShowNextInfo();
    assert.strictEqual(ctx.InfoID, 3);
    assert.strictEqual(h.getEl('d3area').style.display, 'block');

    // 2s after manual click -> Info 4 must NOT reveal early; 3rd second -> reveals Info 4 and stops timer
    h.tickTimerOnce();
    h.tickTimerOnce();
    assert.strictEqual(ctx.InfoID, 3);
    h.tickTimerOnce();
    assert.strictEqual(ctx.InfoID, 4);
    assert.strictEqual(h.getEl('d4area').style.display, 'block');
    assert.strictEqual(h.getEl('nextinfo').disabled, true);
    assert.strictEqual(ctx.AutoInfoTimerID, undefined);

    // ShowAnswer -> draws Q2 next and stops on Interval_Stop
    ctx.ShowAnswer();
    ctx.autoScoring_Correct();
    ctx.buttonNextProblem();
    assert.strictEqual(ctx.InfoID, 1);
    h.tickTimerOnce();
    ctx.Interval_Stop();
    assert.strictEqual(ctx.AutoInfoTimerID, undefined);
    for (let i = 0; i < 5; i++) h.tickTimerOnce();
    assert.strictEqual(ctx.InfoID, 1, 'Interval_Stop must stop auto-next-info');

    // Disable toggle -> next Info Q3 starts with InfoID=0 and never auto-advances
    ctx.ShowAnswer();
    ctx.autoScoring_Correct();
    const toggle = h.getEl('autoNextInfoToggle');
    toggle.checked = false;
    toggle.dispatchEvent('change');
    assert.strictEqual(ctx.IsAutoNextInfo, 0);
    assert.strictEqual(intervalInput.disabled, true);

    ctx.buttonNextProblem();
    assert.strictEqual(ctx.InfoID, 0);
    assert.strictEqual(h.getEl('d1area').style.display, 'none');
    for (let i = 0; i < 6; i++) h.tickTimerOnce();
    assert.strictEqual(ctx.InfoID, 0, 'Disabled auto-next-info must keep clues hidden');

    // Part B: Responder mode (Info 1 shows immediately on draw even with timeBefore > 0 -> continues across buzz-in open -> stops on buzz-in)
    const hr = createHarness();
    const rctx = hr.context;
    hr.setAjaxHandler((opts) => {
        if (opts.url.startsWith('/main/competition/display/problem')) {
            return { ok: true, error: '', data: { type: 2, id: 201, html: makeProblemHtml(201, 2) } };
        }
        return { ok: true, error: '', data: {} };
    });
    rctx.IsAutoScoring = 1;
    rctx.ResponderTimerMode = 1;
    rctx.timeBefore = 2;
    rctx.timeAfter = 10;
    rctx.IsAutoNextInfo = 1;
    rctx.AutoNextInfoInterval = 4;
    rctx.DefaultType = 2;

    rctx.buttonNextProblem();
    assert.strictEqual(rctx.EarlyResponding, 1);
    assert.strictEqual(rctx.InfoID, 1, 'Info 1 must reveal immediately when problem is drawn');
    assert.strictEqual(hr.getEl('d1area').style.display, 'block');
    hr.tickTimerOnce();
    assert.strictEqual(rctx.InfoID, 1);
    hr.tickTimerOnce();
    assert.strictEqual(rctx.Responding, 1);
    assert.strictEqual(rctx.InfoID, 1);

    // 2 more ticks (4s total since draw) -> Info 2 reveals without resetting elapsed at SwitchResponder
    hr.tickTimerOnce();
    hr.tickTimerOnce();
    assert.strictEqual(rctx.InfoID, 2, 'Info 2 must reveal after configured 4s interval');
    assert.strictEqual(hr.getEl('d2area').style.display, 'block');

    // Team A buzzes in -> stops auto-revealing clues while answering
    await rctx.document.onkeydown({ keyCode: 65 });
    assert.strictEqual(rctx.SelectedTeam, 1);
    assert.strictEqual(rctx.Responding, 0);
    assert.strictEqual(rctx.AutoInfoTimerID, undefined);
    for (let i = 0; i < 8; i++) hr.tickTimerOnce();
    assert.strictEqual(rctx.InfoID, 2, 'Clues must not auto-reveal after a team buzzes in');

    // Part C: F5 refresh restores settings and resumes auto-next-info for remaining clues
    const now = Math.floor(Date.now() / 1000);
    const hf = createHarness({
        server_now: now,
        last_problem_type: 2,
        last_problem_id: 301,
        has_initial_session: true,
        initial_problem_html: makeProblemHtml(301, 2),
        initial_session: {
            current_type: 2,
            current_id: 301,
            mode: 'round',
            auto_scoring: true,
            round_team: 1,
            round_team_cnt: 1,
            round_count: 1,
            round_answering: true,
            round_flow_running: true,
            selected_team: 1,
            problem_number: 1,
            info_id: 2,
            auto_next_info: true,
            auto_next_info_interval: 3,
            timer_started_at: now - 2,
            timer_duration: 15,
            timer_paused: false,
            timer_mode: 0
        }
    });
    assert.strictEqual(hf.context.IsAutoNextInfo, 1);
    assert.strictEqual(hf.context.AutoNextInfoInterval, 3);
    assert.strictEqual(hf.context.InfoID, 2);
    assert.strictEqual(hf.getEl('autoNextInfoToggle').checked, true);
    assert.strictEqual(hf.getEl('autoNextInfoIntervalInput').value, '3');

    hf.tickTimerOnce();
    hf.tickTimerOnce();
    assert.strictEqual(hf.context.InfoID, 2);
    hf.tickTimerOnce();
    assert.strictEqual(hf.context.InfoID, 3, 'Resumed auto-info timer after F5 must reveal Info 3');
}

async function testResponderWindowCountdownAndTimeout() {
    // 1) Pre-countdown (2s) -> Buzz-in window countdown (5s, IntervalMode=3) -> Timeout closes buzz-in
    const h = createHarness();
    const ctx = h.context;
    const syncCalls = [];
    h.setAjaxHandler((opts) => {
        if (opts.url.startsWith('/main/competition/display/problem')) {
            return { ok: true, error: '', data: { type: 2, id: 401, html: makeProblemHtml(401, 2) } };
        }
        if (opts.url === '/main/competition/display/session') {
            syncCalls.push({
                action: opts.data.timer_action,
                duration: opts.data.timer_duration,
                mode: opts.data.timer_mode
            });
        }
        return { ok: true, error: '', data: {} };
    });

    ctx.IsAutoScoring = 1;
    ctx.ResponderTimerMode = 1;
    ctx.DefaultType = 2;
    ctx.timeBefore = 2;
    ctx.timeResponding = 5;
    ctx.timeAfter = 10;
    ctx.IsAutoNextInfo = 1;
    ctx.AutoNextInfoInterval = 3;

    ctx.buttonNextProblem();
    assert.strictEqual(ctx.EarlyResponding, 1);
    assert.strictEqual(ctx.IntervalMode, 1);
    assert.strictEqual(ctx.Seconds, 2);
    assert.strictEqual(ctx.InfoID, 1);

    h.tickTimerOnce();
    h.tickTimerOnce();
    await ctx.sessionSyncChain;

    assert.strictEqual(ctx.Responding, 1);
    assert.strictEqual(ctx.EarlyResponding, 0);
    assert.strictEqual(ctx.IntervalMode, 3);
    assert.strictEqual(ctx.Seconds, 5);
    assert.strictEqual(ctx.IsStarted, 1);
    assert.strictEqual(h.getEl('NowTime').innerHTML, '00:05');
    assert.strictEqual(h.getEl('NowInfo').innerHTML, '抢答中...');
    assert.strictEqual(syncCalls[syncCalls.length - 1].action, 'start');
    assert.strictEqual(syncCalls[syncCalls.length - 1].mode, 3);
    assert.strictEqual(syncCalls[syncCalls.length - 1].duration, 5);

    // Tick 4s (6s total since draw) -> Info 2 at 3s, Info 3 at 6s, 1s left (urgent)
    for (let i = 0; i < 4; i++) h.tickTimerOnce();
    assert.strictEqual(ctx.Seconds, 1);
    assert.strictEqual(ctx.Responding, 1);
    assert.strictEqual(ctx.InfoID, 3);
    assert.strictEqual(h.getEl('Timer1').getAttribute('data-urgent'), 'true');

    // 5th tick -> buzz-in window expires cleanly
    h.tickTimerOnce();
    await ctx.sessionSyncChain;
    assert.strictEqual(ctx.Seconds, 0);
    assert.strictEqual(ctx.IsStarted, 0);
    assert.strictEqual(ctx.IntervalMode, 0);
    assert.strictEqual(ctx.Responding, 0);
    assert.strictEqual(ctx.IsResponderFlowRunning, 0);
    assert.strictEqual(ctx.AutoInfoTimerID, undefined);
    assert.strictEqual(h.getEl('NowInfo').innerHTML, '等待开始');
    assert.strictEqual(syncCalls[syncCalls.length - 1].action, 'stop');

    // Buzzing after timeout must be ignored
    await ctx.document.onkeydown({ keyCode: 65 });
    assert.strictEqual(ctx.SelectedTeam, 0);

    // 2) timeBefore = 0, timeResponding = 4, team buzzes in before timeout -> switches to timeAfter
    ctx.ShowAnswer();
    ctx.timeBefore = 0;
    ctx.timeResponding = 4;
    ctx.timeAfter = 8;
    ctx.buttonNextProblem();
    assert.strictEqual(ctx.Responding, 1);
    assert.strictEqual(ctx.IntervalMode, 3);
    assert.strictEqual(ctx.Seconds, 4);
    assert.strictEqual(ctx.IsStarted, 1);

    h.tickTimerOnce();
    assert.strictEqual(ctx.Seconds, 3);
    await ctx.document.onkeydown({ keyCode: 66 });
    assert.strictEqual(ctx.SelectedTeam, 2);
    assert.strictEqual(ctx.Responding, 0);
    assert.strictEqual(ctx.IntervalMode, 0);
    assert.strictEqual(ctx.Seconds, 8);
    assert.strictEqual(ctx.IsStarted, 1);

    // 3) timeResponding = 0 (unlimited) does not start countdown during Responding=1
    ctx.ShowAnswer();
    ctx.autoScoring_Correct();
    ctx.timeResponding = 0;
    ctx.buttonNextProblem();
    assert.strictEqual(ctx.Responding, 1);
    assert.strictEqual(ctx.IsStarted, 0);

    // 4) F5 restore during active IntervalMode=3 buzz-in countdown preserves Responding=1 and remaining time
    const now = Math.floor(Date.now() / 1000);
    const hf = createHarness({
        server_now: now,
        last_problem_type: 2,
        last_problem_id: 402,
        has_initial_session: true,
        initial_problem_html: makeProblemHtml(402, 2),
        initial_session: {
            current_type: 2,
            current_id: 402,
            mode: 'responder',
            auto_scoring: true,
            responder_flow_running: true,
            responding: true,
            early_responding: false,
            selected_team: 0,
            problem_number: 1,
            info_id: 1,
            auto_next_info: true,
            auto_next_info_interval: 5,
            time_before: 3,
            time_responding: 10,
            time_after: 15,
            timer_started_at: now - 3,
            timer_duration: 10,
            timer_paused: false,
            timer_mode: 3
        }
    });
    assert.strictEqual(hf.context.Responding, 1);
    assert.strictEqual(hf.context.IsResponderFlowRunning, 1);
    assert.strictEqual(hf.context.IntervalMode, 3);
    assert.strictEqual(hf.context.Seconds, 7);
    assert.strictEqual(hf.context.IsStarted, 1);
    await hf.context.document.onkeydown({ keyCode: 65 });
    assert.strictEqual(hf.context.SelectedTeam, 1);
    assert.strictEqual(hf.context.IntervalMode, 0);
    assert.strictEqual(hf.context.Seconds, 15);
}

(async () => {
    await testAutoRoundFailureRecoveryAndNextTeam();
    await testAutoRoundF5RefreshBeforeRetry();
    await testResponderModeFailureRecovery();
    await testAutoRoundWithTimeBeforeCountdownAndCorrectAnswer();
    await testNormalReshowFailureOnRevealedProblemPreservesState();
    await testEndCompetitionDoubleConfirmation();
    await testTeamNameRenderedViaTextContent();
    await testDisplayStateCollectionAndDefaults();
    await testTimerPauseResumeStopAndUrgentState();
    await testEarlyResponderWarningAndAutoDeduction();
    await testScoringSortDescAndAsc();
    await testInfoAutoNextInRoundResponderAndRestore();
    await testResponderWindowCountdownAndTimeout();
    console.log('All JS display flow tests passed.');
})().catch((err) => {
    console.error(err);
    process.exit(1);
});
