const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

function createHarness(initialGlobals = {}, options = {}) {
    const displayHtml = fs.readFileSync(path.join(__dirname, '..', 'assets', 'templates', 'competition_display.html'), 'utf8');
    const templateDomIds = new Set([...displayHtml.matchAll(/\bid="([^"]+)"/g)].map((m) => m[1]));
    const dynamicIdPatterns = [
        /^problemMeta$/,
        /^optionsWrap$/,
        /^stemMedia$/,
        /^stemImage$/,
        /^stemAudioBar$/,
        /^stemAudio$/,
        /^stemAudioToggle$/,
        /^stemAudioReplay$/,
        /^stemAudioSeek$/,
        /^stemAudioTime$/,
        /^stemAudioAlert$/,
        /^team-score$/,
        /^eliminated-toggle$/,
        /^swal-.+$/,
        /^teamscore\d+$/,
        /^btn1\d+$/,
        /^btn2\d+$/,
        /^btnEdit\d+$/
    ];
    function isKnownDisplayDomId(id) {
        return templateDomIds.has(id) || dynamicIdPatterns.some((re) => re.test(id));
    }

    let fixedNowMs = typeof options.initialNowMs === 'number' ? options.initialNowMs : null;
    let nowOffsetMs = 0;
    function getNowMs() {
        return fixedNowMs !== null ? fixedNowMs : (Date.now() + nowOffsetMs);
    }
    const HostDate = Date;
    class HarnessDate extends HostDate {
        constructor(...args) {
            if (args.length === 0) {
                super(getNowMs());
            } else {
                super(...args);
            }
        }
        static now() {
            return getNowMs();
        }
    }

    const elements = new Map();
    const timers = new Map();
    const timeouts = new Map();
    let nextTimerId = 1;
    const requests = [];
    const notyfErrors = [];
    const notyfSuccesses = [];
    const beaconCalls = [];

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
        if (!isKnownDisplayDomId(id)) {
            throw new Error(`Unknown DOM element id requested in display harness: "${id}"`);
        }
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
            if (id === 'problemMeta' || id === 'stemAudio' || id === 'stemAudioBar'
                || id === 'stemAudioToggle' || id === 'stemAudioReplay'
                || id === 'stemAudioSeek' || id === 'stemAudioTime'
                || id === 'stemAudioAlert' || id === 'stemMedia'
                || id === 'stemImage' || id === 'optionsWrap') {
                return elements.get(id) || null;
            }
            return getEl(id);
        },
        querySelector(selector) {
            if (selector === '.swal2-container' || selector === '.modal.show') {
                return null;
            }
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
        navigator: {
            sendBeacon(url, data) {
                beaconCalls.push({ url, data });
                return true;
            }
        },
        console,
        Date: HarnessDate,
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
        setTimeout(fn, ms) {
            const id = nextTimerId++;
            timeouts.set(id, { fn, ms: Number(ms) || 0 });
            return id;
        },
        clearTimeout(id) {
            timeouts.delete(id);
        },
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
                const ms = /data-audio-start="([^"]*)"/.exec(val);
                const me = /data-audio-end="([^"]*)"/.exec(val);
                if (ms) meta.setAttribute('data-audio-start', ms[1]);
                if (me) meta.setAttribute('data-audio-end', me[1]);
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

    function runDomContentLoaded() {
        for (const fn of docListeners['DOMContentLoaded'] || []) {
            fn();
        }
    }
    if (!options.deferDomContentLoaded) {
        runDomContentLoaded();
    }

    return {
        context,
        elements,
        getEl,
        requests,
        notyfErrors,
        notyfSuccesses,
        beaconCalls,
        timers,
        timeouts,
        runDomContentLoaded,
        setNow(ms) {
            fixedNowMs = ms;
        },
        advanceTime(ms) {
            if (fixedNowMs !== null) {
                fixedNowMs += ms;
            } else {
                nowOffsetMs += ms;
            }
        },
        getNow() {
            return getNowMs();
        },
        fireDocEvent(type) {
            for (const fn of docListeners[type] || []) {
                if (typeof fn === 'function') fn({});
            }
        },
        fireWindowEvent(type) {
            for (const fn of winListeners[type] || []) {
                if (typeof fn === 'function') fn({});
            }
        },
        setAjaxHandler(fn) { ajaxHandler = fn; },
        tickTimerOnce(advanceMs = 1000) {
            if (fixedNowMs !== null) {
                fixedNowMs += advanceMs;
            } else {
                nowOffsetMs += advanceMs;
            }
            const fns = Array.from(timers.values());
            for (const fn of fns) {
                if (typeof fn === 'function') fn();
            }
        },
        flushTimeouts() {
            const pending = Array.from(timeouts.entries());
            timeouts.clear();
            for (const [, entry] of pending) {
                if (typeof entry.fn === 'function') entry.fn();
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

async function testIssue46RoundFlowModeAndSortingBugs() {
    // 1) Team 1 only surviving must NOT report all teams eliminated; all -1 must stop cleanly
    {
        const h = createHarness({ Teams: ['Alpha', 'Beta', 'Gamma'], scores: [10, -1, -1] });
        h.context.IsAutoScoring = 1;
        h.context.ResponderTimerMode = 0;
        h.context.timeBefore = 0;
        h.setAjaxHandler(() => ({ ok: true, error: '', data: { html: makeProblemHtml(501, 0) } }));
        h.context.ResponderDisplay.flow.RoundFlow();
        assert.strictEqual(h.notyfErrors.length, 0);
        assert.strictEqual(h.context.SelectedTeam, 1);
        assert.strictEqual(h.context.Round_Team, 1);
    }
    {
        const hAllElim = createHarness({ Teams: ['Alpha', 'Beta'], scores: [-1, -1] });
        hAllElim.context.IsAutoScoring = 1;
        hAllElim.context.ResponderTimerMode = 0;
        hAllElim.context.ResponderDisplay.flow.RoundFlow();
        assert.strictEqual(hAllElim.context.IsRoundFlowRunning, 0);
        assert(hAllElim.notyfErrors.some((m) => m.includes('所有队伍都被淘汰')));
    }

    // 2) Winner-takes-all discard decrements Team_Problems_Count back to 0
    {
        const h = createHarness();
        h.context.IsAutoScoring = 1;
        h.context.ResponderTimerMode = 0;
        h.context.IsWinnerTakesAll = 1;
        h.context.timeBefore = 0;
        h.setAjaxHandler(() => ({ ok: true, error: '', data: { html: makeProblemHtml(502, 0) } }));
        h.context.ResponderDisplay.flow.RoundFlow();
        assert.strictEqual(h.context.Team_Problems_Count, 1);
        h.context.Swal.fire = async () => ({ isConfirmed: true });
        h.getEl('discardCurrentQuestion').dispatchEvent('click');
        await new Promise((resolve) => setImmediate(resolve));
        assert.strictEqual(h.context.Team_Problems_Count, 0);
    }

    // 3) wireSetResponderDialog / syncAutoScoringInputs must preserve roundLocked on complexity & WTA toggles
    {
        const h = createHarness();
        h.context.Round_Team = 1; // mid-round
        h.context.IsAutoScoring = 1;
        h.context.ResponderTimerMode = 0;
        let capturedOpts = null;
        h.context.Swal.fire = (opts) => { capturedOpts = opts; return Promise.resolve({ isConfirmed: false }); };
        h.context.ResponderDisplay.flow.SetResponder();
        assert(capturedOpts && typeof capturedOpts.didOpen === 'function');
        const autoToggle = h.getEl('swal-auto-scoring');
        const compToggle = h.getEl('swal-auto-complexity');
        const wtaToggle = h.getEl('swal-winner-takes-all');
        autoToggle.checked = true;
        h.getEl('swal-early-responder-warning').checked = false;
        capturedOpts.didOpen();
        assert.strictEqual(compToggle.disabled, true);
        assert.strictEqual(wtaToggle.disabled, true);
        autoToggle.checked = false;
        autoToggle.dispatchEvent('change');
        assert.strictEqual(compToggle.disabled, true);
        assert.strictEqual(wtaToggle.disabled, true);
        autoToggle.checked = true;
        autoToggle.dispatchEvent('change');
        assert.strictEqual(compToggle.disabled, true);
        assert.strictEqual(wtaToggle.disabled, true);
    }

    // 4) Team permutation remaps SelectedTeam and active Round_Team (and keeps finished rounds finished)
    {
        const h = createHarness({ Teams: ['Alpha', 'Beta', 'Gamma'], scores: [5, 20, 10] });
        h.context.Round_Team = 1;
        h.context.SelectedTeam = 1;
        h.context.IsRoundFlowRunning = 1;
        h.context.isConfirmPending = true;
        h.context.ResponderDisplay.scoring.sortTeamsByScoresDesc();
        assert.deepStrictEqual(Array.from(h.context.Teams), ['Beta', 'Gamma', 'Alpha']);
        assert.strictEqual(h.context.SelectedTeam, 3);
        assert.strictEqual(h.context.Round_Team, 3);
        h.context.ResponderDisplay.scoring.autoScoring_Correct();
        assert.strictEqual(h.context.scores[2], 6);
        assert.strictEqual(h.context.scores[0], 20);
    }

    // 5) Manual mode problem draw resets timer & SelectedTeam unconditionally
    {
        const h = createHarness();
        h.context.IsAutoScoring = 0;
        h.context.ResponderTimerMode = 0;
        h.context.SelectedTeam = 2;
        h.context.Seconds = 4;
        h.setAjaxHandler(() => ({ ok: true, error: '', data: { html: makeProblemHtml(503, 0) } }));
        h.context.ResponderDisplay.flow.Problem(0);
        assert.strictEqual(h.context.SelectedTeam, 0);
        assert.strictEqual(h.context.Seconds, h.context.defaultTime);
    }

    // 6) Round mode with timeAfter == 0 stops info auto-next timer when ending round flow immediately
    {
        const h = createHarness();
        h.context.IsAutoScoring = 1;
        h.context.ResponderTimerMode = 0;
        h.context.timeBefore = 0;
        h.context.timeAfter = 0;
        h.context.DefaultType = 2;
        h.setAjaxHandler(() => ({ ok: true, error: '', data: { html: makeProblemHtml(504, 2) } }));
        h.context.ResponderDisplay.flow.RoundFlow();
        assert.strictEqual(h.context.IsRoundFlowRunning, 0);
        assert.strictEqual(h.context.AutoInfoTimerID, undefined);
    }
}

async function testIssue47DrawScoringKeysTimerAndForms() {
    // 1) isDrawing single-flight lock + async RequestTargetComplexity
    {
        const h = createHarness();
        let complexityCb = null;
        let complexityCalls = 0;
        let drawCalls = 0;
        h.context.IsAutoScoring = 1;
        h.context.ResponderTimerMode = 0;
        h.context.IsAutoComplexity = 1;
        h.context.IsRoundFlowRunning = 1;
        h.context.Round_Team_Cnt = 1;
        h.context.Team_Problems_Count = 0;
        h.context.$.ajax = function (opts) {
            if (opts.url.startsWith('/main/competition/display/problem')) {
                assert.strictEqual(opts.async, true, 'Both complexity and draw requests must be async');
            } else {
                return Promise.resolve({ ok: true });
            }
            if (opts.url.includes('requestcomplexity=1')) {
                complexityCalls++;
                complexityCb = opts.success;
                return Promise.resolve({});
            }
            drawCalls++;
            opts.success({ ok: true, data: { html: makeProblemHtml(601, 0) } });
            return Promise.resolve({});
        };

        h.context.ResponderDisplay.flow.Problem(0);
        assert.strictEqual(h.context.DisplayState.isDrawing, true);
        assert.strictEqual(h.getEl('nextproblem').disabled, true);
        // Second click while complexity request is in flight must be ignored
        h.context.ResponderDisplay.flow.Problem(0);
        assert.strictEqual(complexityCalls, 1);
        assert.strictEqual(drawCalls, 0);

        complexityCb({ ok: true, data: { complexity: 2 } });
        assert.strictEqual(drawCalls, 1);
        assert.strictEqual(h.context.TargetComplexity, '2');
        assert.strictEqual(h.context.DisplayState.isDrawing, false);
    }

    // 2) scoreQueue serializes score POSTs FIFO and rolls back on failure
    {
        const h = createHarness({ Teams: ['Alpha', 'Beta'], scores: [10, 5], team_keys: [0, 1] });
        const pendingCallbacks = [];
        h.context.$.ajax = function (opts) {
            pendingCallbacks.push(opts);
            return Promise.resolve({});
        };
        h.context.ResponderDisplay.scoring.score_add(0); // 11
        h.context.ResponderDisplay.scoring.score_add(0); // 12
        assert.strictEqual(pendingCallbacks.length, 1, 'Second score POST must wait in queue');
        assert(pendingCallbacks[0].url.includes('score=11'));

        pendingCallbacks[0].success({ ok: true, data: { score: 11 } });
        assert.strictEqual(pendingCallbacks.length, 2, 'Queued score POST flushes after first completes');
        assert(pendingCallbacks[1].url.includes('score=12'));

        // Simulate failure on score=12 -> rolls back to last committed 11
        pendingCallbacks[1].error({ status: 400 });
        assert.strictEqual(h.context.scores[0], 11);
        assert.strictEqual(h.getEl('teamscore0').innerHTML, 11);
    }

    // 3) score_edit rejects invalid decimals/empty strings and -1 without checkbox
    {
        const h = createHarness({ Teams: ['Alpha'], scores: [5], team_keys: [0] });
        let capturedOpts = null;
        h.context.Swal.fire = (opts) => { capturedOpts = opts; return Promise.resolve({ isConfirmed: false }); };
        const validationMsgs = [];
        h.context.Swal.showValidationMessage = (msg) => { validationMsgs.push(msg); };
        h.context.ResponderDisplay.scoring.score_edit(0);
        h.getEl('eliminated-toggle').checked = false;
        h.getEl('team-score').value = '-1';
        assert.strictEqual(capturedOpts.preConfirm(), false);
        h.getEl('team-score').value = '3.5';
        assert.strictEqual(capturedOpts.preConfirm(), false);
        h.getEl('eliminated-toggle').checked = true;
        assert.deepStrictEqual({ ...capturedOpts.preConfirm() }, { score: -1, eliminated: true });
        assert(validationMsgs.length >= 2);
    }

    // 4) buttonNextProblem warns if isConfirmPending === true
    {
        const h = createHarness();
        let warnTitle = null;
        h.context.IsShowAnswer = 1;
        h.context.isConfirmPending = true;
        h.context.Swal.fire = (opts) => { warnTitle = opts.title; return Promise.resolve({ isConfirmed: false }); };
        h.context.ResponderDisplay.flow.buttonNextProblem();
        assert.strictEqual(warnTitle, '尚有待确认的自动计分');
    }

    // 5) F5 restore preserves early_warning_counts aligned with team_order (no double permutation)
    {
        const now = Math.floor(Date.now() / 1000);
        const h = createHarness({
            Teams: ['Alpha', 'Beta', 'Gamma'],
            scores: [5, 20, 10],
            team_keys: [0, 1, 2],
            has_initial_session: true,
            server_now: now,
            initial_session: {
                mode: 'responder',
                auto_scoring: true,
                team_order: [1, 2, 0], // Beta, Gamma, Alpha
                early_warning_counts: [4, 2, 1], // already in display order: Beta=4, Gamma=2, Alpha=1
                current_type: -1,
                current_id: 0
            }
        });
        assert.deepStrictEqual(Array.from(h.context.Teams), ['Beta', 'Gamma', 'Alpha']);
        assert.deepStrictEqual(Array.from(h.context.DisplayState.EarlyWarningCount), [4, 2, 1]);
    }

    // 6) handleKeyDown filters modifiers, inputs, eliminated teams in early warning, and post-await mode change
    {
        let resolver = null;
        const h = createHarness({
            Teams: ['Alpha', 'Beta'],
            scores: [-1, 5],
            team_keys: [0, 1],
            Swal: {
                isVisible() { return false; },
                fire() { return new Promise((r) => { resolver = r; }); }
            }
        });
        h.context.IsAutoScoring = 1;
        h.context.ResponderTimerMode = 1;
        h.context.IsEarlyResponderWarning = 1;
        h.context.timeBefore = 3;
        h.context.ResponderFlow();
        assert.strictEqual(h.context.IsResponderFlowRunning, 1);

        // Ignored due to ctrlKey or INPUT tag
        await h.context.document.onkeydown({ keyCode: 66, ctrlKey: true });
        assert.strictEqual(h.context.EarlyWarningCount[1], 0);
        await h.context.document.onkeydown({ keyCode: 66, target: { tagName: 'INPUT' } });
        assert.strictEqual(h.context.EarlyWarningCount[1], 0);

        // Eliminated Team A (65) ignored in early warning
        await h.context.document.onkeydown({ keyCode: 65 });
        assert.strictEqual(h.context.EarlyWarningCount[0], 0);
        assert.strictEqual(h.context.IsResponderFlowRunning, 1);

        // Alive Team B (66) triggers early warning; switch mode before modal closes -> must NOT restart ResponderFlow
        const keyPromise = h.context.document.onkeydown({ keyCode: 66 });
        assert.strictEqual(h.context.EarlyWarningCount[1], 1);
        h.context.ResponderTimerMode = 0;
        resolver({ isConfirmed: false });
        await keyPromise;
        assert.strictEqual(h.context.IsResponderFlowRunning, 0);
    }

    // 7) Countdown deadline resync + <= 0 guard + timer mode preservation in applyResponderSettings + 409 sync alert
    {
        const h = createHarness({ server_now: 2000 });
        h.context.IsAutoScoring = 0;
        h.context.ResponderTimerMode = 0;
        h.context.defaultTime = 42;
        h.context.timeBefore = 3;
        h.context.Seconds = 42;
        h.context.Interval_Start();
        assert.strictEqual(h.context.IsStarted, 1);
        h.context.DisplayState.timerDeadlineMs = Date.now() + 2000;
        h.context.ResponderDisplay.timer.resyncCountdownFromDeadline();
        assert(h.context.Seconds >= 1 && h.context.Seconds <= 2);
        h.context.DisplayState.timerDeadlineMs = Date.now() - 500;
        h.context.ResponderDisplay.timer.resyncCountdownFromDeadline();
        assert.strictEqual(h.context.Seconds, 0);
        assert.strictEqual(h.context.IsStarted, 0);

        // Stop & set time back to defaultTime; applying settings in timer mode must keep defaultTime
        h.context.Seconds = 42;
        h.context.IsStarted = 0;
        h.context.DisplayState.IsAutoScoring = 0;
        h.context.DisplayState.ResponderTimerMode = 0;
        h.context.Swal.fire = () => Promise.resolve({
            isConfirmed: true,
            value: {
                before: 5,
                respondingTime: 10,
                after: 8,
                autoScoring: 0,
                earlyResponderWarning: 0,
                autoComplexity: 0,
                winnerTakesAll: 0,
                addValue: 1,
                subValue: 1,
                earlyResponderWarningCount: 3,
                earlyResponderWarningSubValue: 1
            }
        });
        h.context.ResponderDisplay.flow.SetResponder();
        await new Promise((resolve) => setImmediate(resolve));
        assert.strictEqual(h.context.timeBefore, 5);
        assert.strictEqual(h.context.Seconds, 42);

        const prevErrors = h.notyfErrors.length;
        h.setAjaxHandler((opts) => {
            if (opts.url === '/main/competition/display/session') {
                return { __httpError: true, status: 409, body: { ok: false, error: "competition isn't ongoing" } };
            }
            return { ok: true, data: {} };
        });
        h.context.ResponderDisplay.sync.syncSession();
        await new Promise((resolve) => setImmediate(resolve));
        assert(h.notyfErrors.length > prevErrors);
    }

    // 8) aria-pressed fullscreen toggle + competition_form.js team delete/renumbering
    {
        const h = createHarness();
        const fsBtn = h.getEl('fullscreenToggle');
        h.context.document.fullscreenElement = {};
        h.context.ResponderDisplay.ui.syncFullscreenButton();
        assert.strictEqual(fsBtn.getAttribute('aria-pressed'), 'true');
        h.context.document.fullscreenElement = null;
        h.context.ResponderDisplay.ui.syncFullscreenButton();
        assert.strictEqual(fsBtn.getAttribute('aria-pressed'), 'false');
    }
    {
        // Lightweight DOM harness for competition_form.js add/remove/renumbering
        const listeners = {};
        const formListeners = {};
        const rows = [];
        function makeNode(tag) {
            const node = {
                tagName: tag.toUpperCase(),
                children: [],
                attributes: {},
                classList: {
                    _set: new Set(),
                    add(...c) { c.forEach((x) => this._set.add(x)); },
                    remove(...c) { c.forEach((x) => this._set.delete(x)); },
                    contains(x) { return this._set.has(x); }
                },
                className: '',
                textContent: '',
                innerHTML: '',
                value: '',
                name: '',
                placeholder: '',
                type: '',
                autocomplete: '',
                required: false,
                focus() {},
                getAttribute(k) { return this.attributes[k] || null; },
                setAttribute(k, v) { this.attributes[k] = String(v); },
                appendChild(child) {
                    child.parentNode = this;
                    this.children.push(child);
                    if (child === undefined) return;
                    if (this === teamContainer) rows.push(child);
                    return child;
                },
                removeChild(child) {
                    const i = this.children.indexOf(child);
                    if (i >= 0) this.children.splice(i, 1);
                    const r = rows.indexOf(child);
                    if (r >= 0) rows.splice(r, 1);
                },
                addEventListener(t, fn) {
                    if (this === newComForm) {
                        if (!formListeners[t]) formListeners[t] = [];
                        formListeners[t].push(fn);
                    } else {
                        if (!listeners[t]) listeners[t] = [];
                        listeners[t].push(fn);
                    }
                },
                querySelector(sel) {
                    if (sel === 'td b') return this.children[0] && this.children[0].children[0];
                    if (sel === 'input[type="text"]') return this.children[1] && this.children[1].children[0];
                    if (sel === 'kbd') return this.children[2] && this.children[2].children[0];
                    return null;
                },
                querySelectorAll(sel) {
                    return sel === 'tr' ? rows.slice() : [];
                }
            };
            return node;
        }
        const addTeamBtn = makeNode('button');
        const teamContainer = makeNode('tbody');
        const newComForm = makeNode('form');
        newComForm.setAttribute('data-initial-team-count', '0');
        newComForm.checkValidity = () => true;
        newComForm.submit = () => {};
        const docForm = {
            getElementById(id) {
                if (id === 'addTeamBtn') return addTeamBtn;
                if (id === 'teamContainer') return teamContainer;
                if (id === 'newComForm') return newComForm;
                return null;
            },
            createElement: makeNode,
            addEventListener(t, fn) {
                if (t === 'DOMContentLoaded') docForm._ready = fn;
            }
        };
        const formCtx = {
            document: docForm,
            Notyf: function () { return { error() {}, success() {} }; },
            Array,
            String,
            Number,
            parseInt
        };
        vm.createContext(formCtx);
        vm.runInContext(fs.readFileSync(path.join(__dirname, '..', 'assets', 'js', 'competition_form.js'), 'utf8'), formCtx);
        docForm._ready();

        // Add 3 teams, delete the middle row, verify renumbering to 1..2 and keys A..B
        const addClick = listeners['click'][1];
        const containerClick = listeners['click'][0];
        addClick({});
        addClick({});
        addClick({});
        assert.strictEqual(rows.length, 3);
        const middleRow = rows[1];
        const removeBtn = middleRow.children[3].children[0];
        removeBtn.closest = (sel) => (sel === 'tr' ? middleRow : (sel === '.remove-team-btn' ? removeBtn : null));
        containerClick({ target: removeBtn });
        assert.strictEqual(rows.length, 2);
        assert.strictEqual(rows[1].children[1].children[0].name, 'teamName2');
        assert.strictEqual(rows[1].children[2].children[0].textContent, 'B');
        assert.strictEqual(newComForm.getAttribute('data-initial-team-count'), '2');
    }

    // 9) Timer mode setTimeout (3s delay -> Interval_Finish) executes cleanly via flushTimeouts()
    {
        const h = createHarness();
        h.context.IsAutoScoring = 0;
        h.context.ResponderTimerMode = 0;
        h.context.defaultTime = 18;
        h.context.IntervalMode = 0;
        h.context.Seconds = 1;
        h.context.IsStarted = 1;
        h.context.Interval_Counting();
        assert.strictEqual(h.context.Seconds, 0);
        assert.strictEqual(h.timeouts.size, 1);
        h.flushTimeouts();
        assert.strictEqual(h.context.Seconds, 18);
    }
}

async function testCodeReviewFixesPart5() {
    const now = Math.floor(Date.now() / 1000);

    // 1) High #3: Paused responder/round timer restores visible resume button and resumes cleanly
    for (const modeCfg of [
        { mode: 'responder', autoScoring: true, timerMode: 3, btnId: 'ResponderResumeTimer' },
        { mode: 'round', autoScoring: true, timerMode: 0, btnId: 'RoundResumeTimer' }
    ]) {
        const h = createHarness({
            server_now: now,
            last_problem_type: 0,
            last_problem_id: 1,
            has_initial_session: true,
            initial_problem_html: makeProblemHtml(1, 0),
            initial_session: {
                mode: modeCfg.mode,
                auto_scoring: modeCfg.autoScoring,
                responder_flow_running: modeCfg.mode === 'responder',
                round_flow_running: modeCfg.mode === 'round',
                round_answering: modeCfg.mode === 'round',
                selected_team: 1,
                problem_number: 1,
                timer_started_at: 0,
                timer_duration: 15,
                timer_paused: true,
                timer_remaining: 7,
                timer_mode: modeCfg.timerMode
            }
        });
        assert.strictEqual(h.getEl(modeCfg.btnId).style.display, 'inline-flex', `${modeCfg.btnId} must show when paused timer restores`);
        assert.strictEqual(h.context.IsStarted, 1);
        assert.strictEqual(h.context.IsPaused, 1);
        assert.strictEqual(h.context.Seconds, 7);

        h.requests.length = 0;
        h.context.resumePausedFlowTimer();
        await h.context.sessionSyncChain;
        assert.strictEqual(h.getEl(modeCfg.btnId).style.display, 'none', `${modeCfg.btnId} must hide after resuming`);
        assert.strictEqual(h.context.IsPaused, 0);
        assert.ok(h.timers.size >= 1, 'Countdown interval must restart on resume');
        assert.ok(h.requests.some((r) => r.data && r.data.timer_action === 'start' && Number(r.data.timer_duration) === 7));
    }

    // 2) High #4: score_edit uses titleText (not HTML-parsed title) to block stored XSS
    {
        let capturedOpts = null;
        const xssTeam = '<img src=x onerror=alert(1)>';
        const h = createHarness({
            Teams: [xssTeam, 'Beta'],
            scores: [5, 0],
            team_keys: [0, 1],
            Swal: {
                fire(opts) {
                    capturedOpts = opts;
                    return Promise.resolve({ isConfirmed: false });
                }
            }
        });
        h.context.score_edit(0);
        assert.ok(capturedOpts);
        assert.strictEqual(capturedOpts.title, undefined, 'Must not pass team name via HTML-parsed title');
        assert.strictEqual(capturedOpts.titleText, `${xssTeam} 分数设置`);
    }

    // 3) High #5: Double-click autoScoring_Correct only scores once & closing confirmAns resets isConfirmPending
    {
        const h = createHarness({
            Teams: ['Alpha', 'Beta'],
            scores: [0, 0],
            team_keys: [0, 1]
        });
        h.context.ResponderDisplay.state.DisplayState.IsAutoScoring = 1;
        h.context.ResponderDisplay.state.DisplayState.ResponderTimerMode = 1;
        h.context.ResponderDisplay.state.DisplayState.autoAddValue = 10;
        h.context.ResponderDisplay.state.DisplayState.autoSubValue = 5;
        h.context.ResponderDisplay.state.DisplayState.SelectedTeam = 1;
        h.context.ResponderDisplay.state.DisplayState.CurrentProblemID = 1;

        h.context.ShowAnswer();
        assert.strictEqual(h.context.ResponderDisplay.state.DisplayState.isConfirmPending, true);
        h.context.autoScoring_Correct();
        h.context.autoScoring_Correct();
        assert.strictEqual(h.context.scores[0], 10, 'Second click must be ignored once confirmAns consumed');

        h.context.ShowAnswer();
        assert.strictEqual(h.context.ResponderDisplay.state.DisplayState.isConfirmPending, true);
        h.getEl('confirmAns').dispatchEvent('hidden.bs.toast');
        assert.strictEqual(h.context.ResponderDisplay.state.DisplayState.isConfirmPending, false);
        h.context.autoScoring_Incorrect();
        assert.strictEqual(h.context.scores[0], 10, 'Dismissing confirmAns toast must disarm autoScoring_Incorrect');
    }

    // 4) High #6: Early pagehide before restoreSessionOnLoad finishes must NOT overwrite server session.json
    {
        const h = createHarness({
            has_initial_session: false
        }, { deferDomContentLoaded: true });
        h.fireWindowEvent('pagehide');
        assert.strictEqual(h.beaconCalls.length, 0, 'Must suppress sendBeacon before restore finishes');
        h.runDomContentLoaded();
        h.fireWindowEvent('pagehide');
        assert.strictEqual(h.beaconCalls.length, 1, 'Must send unload beacon once session restored');
    }

    // 5) Medium #1: Expired time_responding session does not stick in Responding = 1
    {
        const h = createHarness({
            server_now: now,
            last_problem_type: 0,
            last_problem_id: 1,
            has_initial_session: true,
            initial_problem_html: makeProblemHtml(1, 0),
            initial_session: {
                mode: 'responder',
                auto_scoring: true,
                responder_flow_running: true,
                responding: true,
                time_responding: 10,
                timer_started_at: now - 30,
                timer_duration: 10,
                timer_paused: false,
                timer_remaining: 0,
                timer_mode: 3
            }
        });
        await h.context.sessionSyncChain;
        assert.strictEqual(h.context.ResponderDisplay.state.DisplayState.Responding, 0);
        assert.strictEqual(h.context.ResponderDisplay.state.DisplayState.IsResponderFlowRunning, 0);
        assert.ok(h.requests.some((r) => r.data && r.data.timer_action === 'stop'));
    }

    // 6) Medium #2, #3, #4, #5, #6 & Low:
    //    - Interval_Start ignores Seconds <= 0
    //    - RequestTargetComplexity aborts draw if flow stopped mid-flight
    //    - ShowAnswer stops ResponderFlow even in manual-scoring mode
    //    - submitEndCompetition waits for pending scoreQueue flush
    //    - score_add_custom clamps to 10000 and resetResponderAndTimer clears EarlyResponding
    {
        const h = createHarness({
            Teams: ['Alpha', 'Beta'],
            scores: [9995, 0],
            team_keys: [0, 1]
        });
        const ds = h.context.ResponderDisplay.state.DisplayState;

        // Interval_Start with 0s is a no-op
        ds.IsStarted = 0;
        ds.Seconds = 0;
        h.context.Interval_Start();
        assert.strictEqual(ds.IsStarted, 0);

        // score_add_custom caps at 10000
        h.context.score_add_custom(0, 20);
        assert.strictEqual(h.context.scores[0], 10000);

        // resetResponderAndTimer clears EarlyResponding
        ds.EarlyResponding = 1;
        h.context.resetResponderAndTimer();
        assert.strictEqual(ds.EarlyResponding, 0);

        // ShowAnswer stops ResponderFlow even when IsAutoScoring == 0
        ds.IsAutoScoring = 0;
        ds.ResponderTimerMode = 1;
        ds.IsResponderFlowRunning = 1;
        ds.Responding = 1;
        ds.CurrentProblemID = 1;
        h.context.ShowAnswer();
        assert.strictEqual(ds.IsResponderFlowRunning, 0);

        // RequestTargetComplexity aborted if RoundFlow stops before async response completes
        let capturedComplexitySuccess = null;
        let drawRequests = 0;
        h.setAjaxHandler((opts) => {
            if (opts.url.includes('requestcomplexity=1')) {
                capturedComplexitySuccess = opts.success;
                return {};
            }
            if (opts.url.startsWith('/main/competition/display/problem') && !opts.url.includes('reshow')) {
                drawRequests++;
            }
            return { ok: true, error: '', data: {} };
        });
        // Prevent auto-invoke of opts.success by replacing $.ajax just for this async check
        const origAjax = h.context.$.ajax;
        h.context.$.ajax = function (opts) {
            if (opts.url.includes('requestcomplexity=1')) {
                capturedComplexitySuccess = opts.success;
                return Promise.resolve({});
            }
            return origAjax(opts);
        };
        ds.IsAutoScoring = 1;
        ds.ResponderTimerMode = 0;
        ds.IsAutoComplexity = 1;
        ds.Round_Team_Cnt = 1;
        ds.IsRoundFlowRunning = 1;
        h.context.Problem(0);
        assert.ok(capturedComplexitySuccess);
        // Stop round flow while complexity lookup is in flight
        h.context.RoundFlow();
        assert.strictEqual(ds.IsRoundFlowRunning, 0);
        capturedComplexitySuccess({ ok: true, error: '', data: { complexity: 2 } });
        assert.strictEqual(drawRequests, 0, 'Aborted RequestTargetComplexity must not draw a problem');
        assert.strictEqual(ds.isDrawing, false, 'Abort must unlock isDrawing');
    }

    // 7) submitEndCompetition drains scoreQueue before issuing /enddisplay
    {
        const events = [];
        let finishScoreAjax = null;
        const h = createHarness({
            Teams: ['Alpha', 'Beta'],
            scores: [0, 0],
            team_keys: [0, 1],
            location: { href: '' }
        });
        h.context.$.ajax = function (opts) {
            if (opts.url.startsWith('/main/competition/display/scores')) {
                events.push('score_start');
                finishScoreAjax = () => {
                    events.push('score_done');
                    if (typeof opts.success === 'function') opts.success({ ok: true });
                };
                return Promise.resolve({ ok: true });
            }
            if (opts.url.startsWith('/main/competition/display/enddisplay')) {
                events.push('enddisplay');
                if (typeof opts.success === 'function') opts.success({ ok: true, data: {} });
                return Promise.resolve({ ok: true });
            }
            return Promise.resolve({ ok: true, data: {} });
        };
        h.context.score_add(0);
        assert.deepStrictEqual(events, ['score_start']);
        h.context.submitEndCompetition(0);
        await new Promise((r) => setImmediate(r));
        assert.deepStrictEqual(events, ['score_start'], 'enddisplay must wait until scoreQueue finishes');
        finishScoreAjax();
        await new Promise((r) => setImmediate(r));
        assert.deepStrictEqual(events, ['score_start', 'score_done', 'enddisplay']);
    }
}

async function testAuditFixesH4M1ToM8L9() {
    // 1) H4: HTTP 401 redirects to /start, stops timers & clears onbeforeunload; HTTP 403 alerts & rolls back
    {
        const h = createHarness({
            Teams: ['A', 'B'],
            scores: [10, 10],
            team_keys: [0, 1],
            location: { href: '/main/competition/display?guid=G1' }
        });
        h.context.onbeforeunload = () => 'stay';
        h.context.$.ajax = function (opts) {
            if (typeof opts.error === 'function') opts.error({ status: 401 });
        };
        h.context.Problem(0);
        assert.strictEqual(h.context.location.href, '/start');
        assert.strictEqual(h.context.onbeforeunload, undefined);
        assert.strictEqual(h.context.ResponderDisplay.state.DisplayState.hasAuthRedirected, true);

        const h403 = createHarness({
            Teams: ['A', 'B'],
            scores: [10, 10],
            team_keys: [0, 1],
            location: { href: '/main/competition/display?guid=G1' }
        });
        h403.context.$.ajax = function (opts) {
            if (typeof opts.error === 'function') opts.error({ status: 403 });
        };
        h403.context.score_add(0);
        assert.strictEqual(h403.context.location.href, '/main/competition/display?guid=G1');
        assert.strictEqual(h403.context.scores[0], 10);
        assert(h403.notyfErrors.some((m) => m.includes('403')));
    }

    // 2) M1 & M3: Mode switch confirms if isConfirmPending and clears IsRoundDelayed / Team_Problems_Count on exit
    {
        const swalResponses = [];
        const h = createHarness({
            Teams: ['A', 'B'],
            scores: [0, 0],
            team_keys: [0, 1],
            Swal: {
                fire() {
                    return Promise.resolve(swalResponses.shift() || { isConfirmed: false });
                }
            }
        });
        const st = h.context.ResponderDisplay.state.DisplayState;
        st.isConfirmPending = true;
        st.ResponderTimerMode = 1;
        swalResponses.push({ isConfirmed: false });
        h.context.buttonSwitchTimerMode();
        await Promise.resolve();
        assert.strictEqual(st.ResponderTimerMode, 1, 'declining confirmation must keep mode');
        assert.strictEqual(st.isConfirmPending, true);

        swalResponses.push({ isConfirmed: true });
        h.context.buttonSwitchTimerMode();
        await Promise.resolve();
        assert.strictEqual(st.ResponderTimerMode, 0);
        assert.strictEqual(st.isConfirmPending, false);
        assert.strictEqual(st.IsRoundDelayed, 1);
        st.Team_Problems_Count = 3;
        h.context.SwitchTimerMode(1);
        assert.strictEqual(st.IsRoundDelayed, 0);
        assert.strictEqual(st.Team_Problems_Count, 0);
    }

    // 3) M2: Manual timer reaching 0 re-enables IntervalSet immediately; Interval_Start at 0 keeps finish timer; showSecondInput clears it
    {
        const h = createHarness();
        const st = h.context.ResponderDisplay.state.DisplayState;
        st.ResponderTimerMode = 0;
        st.IsAutoScoring = 0;
        st.IntervalMode = 0;
        st.IsResponderFlowRunning = 0;
        st.IsRoundFlowRunning = 0;
        st.Seconds = 1;
        h.context.Interval_Start();
        assert.strictEqual(h.getEl('IntervalSet').disabled, true);
        h.tickTimerOnce();
        assert.strictEqual(st.Seconds, 0);
        assert.strictEqual(h.getEl('IntervalSet').disabled, false, 'IntervalSet must re-enable immediately at 0');
        assert.strictEqual(h.timeouts.size, 1);

        h.context.Interval_Start();
        assert.strictEqual(h.timeouts.size, 1);

        h.context.showSecondInput();
        assert.strictEqual(h.timeouts.size, 0);
    }

    // 4) M4, M5 & M8: flowEpoch guards late draw response, ajax includes timeout:10000 + draw_token + expected_last_*
    {
        const h = createHarness({ Teams: ['A', 'B'], scores: [0, 0], team_keys: [0, 1] });
        let capturedOpts = null;
        h.context.$.ajax = function (opts) {
            capturedOpts = opts;
        };
        h.context.Problem(0);
        assert(capturedOpts, '$.ajax must be called');
        assert.strictEqual(capturedOpts.timeout, 10000);
        assert(String(capturedOpts.data.draw_token || '').startsWith('draw_'));
        assert.strictEqual(capturedOpts.data.expected_last_type, -1);
        assert.strictEqual(capturedOpts.data.expected_last_id, 0);

        h.context.SwitchTimerMode(0);
        capturedOpts.success({ ok: true, data: { type: 0, id: 77, html: makeProblemHtml(77, 0) } });
        const st = h.context.ResponderDisplay.state.DisplayState;
        assert.strictEqual(st.CurrentProblemID, 0, 'late response must NOT mount problem in new mode');
        assert.strictEqual(h.getEl('problemarea').style.display, 'none');
        assert.strictEqual(st.LastProblemID, 77, 'server drawn ID still preserved for reshow');
    }

    // 5) M7 & L9: HTTP 409 competition paused locks display read-only; Notyf escapes HTML; btn1 disabled at 10000
    {
        const h = createHarness({ Teams: ['A', 'B'], scores: [9999, 0], team_keys: [0, 1] });
        h.context.setteambuttons(0);
        assert.strictEqual(h.getEl('btn10').disabled, false);
        h.context.scores[0] = 10000;
        h.context.setteambuttons(0);
        assert.strictEqual(h.getEl('btn10').disabled, true, 'btn1 must disable at upper score bound 10000');

        h.context.ResponderDisplay.ui.notifyError('<img src=x onerror=alert(1)>');
        assert(h.notyfErrors.some((m) => m.includes('&lt;img') && !m.includes('<img')));

        h.context.$.ajax = function (opts) {
            if (typeof opts.error === 'function') {
                opts.error({ status: 409, responseJSON: { ok: false, error: "competition isn't ongoing" } });
            }
        };
        h.context.scores[1] = 0;
        h.context.score_add(1);
        assert.strictEqual(h.context.scores[1], 0, 'score rolled back on 409');
        assert.strictEqual(h.context.ResponderDisplay.state.DisplayState.isReadOnlyPaused, true);
        assert.strictEqual(h.getEl('nextproblem').disabled, true);
    }
}

async function testTimerDeadlineResyncInterleavingWithFixedClock() {
    const base = 1700000000000;
    {
        // Reviewer repro: pageshow/visibilitychange resync followed by delayed interval tick must not double-deduct
        const h = createHarness({}, { initialNowMs: base });
        const ctx = h.context;
        ctx.IsAutoScoring = 0;
        ctx.ResponderTimerMode = 0;
        ctx.defaultTime = 10;
        ctx.Interval_setTime(10);

        ctx.Interval_Start();
        assert.strictEqual(ctx.DisplayState.timerDeadlineMs, base + 10000);
        assert.strictEqual(ctx.Seconds, 10);

        h.setNow(base + 1100);
        ctx.Interval_Counting();
        assert.strictEqual(ctx.Seconds, 9);

        h.setNow(base + 2050);
        h.fireWindowEvent('pageshow');
        assert.strictEqual(ctx.Seconds, 8);

        h.setNow(base + 2100);
        ctx.Interval_Counting();
        assert.strictEqual(ctx.Seconds, 8, 'delayed tick after pageshow must keep 8s (7.90s left), not 7s');

        // Repeat with visibilitychange (!hidden vs hidden) interleaving
        h.setNow(base + 4020);
        ctx.document.hidden = true;
        h.fireDocEvent('visibilitychange');
        assert.strictEqual(ctx.Seconds, 8, 'hidden visibilitychange must not resync');
        ctx.document.hidden = false;
        h.fireDocEvent('visibilitychange');
        assert.strictEqual(ctx.Seconds, 6);

        h.setNow(base + 4080);
        ctx.Interval_Counting();
        assert.strictEqual(ctx.Seconds, 6, 'delayed tick after visibilitychange must not double-deduct');

        // Second pageshow + delayed tick interleaving
        h.setNow(base + 6010);
        h.fireWindowEvent('pageshow');
        assert.strictEqual(ctx.Seconds, 4);
        h.setNow(base + 6090);
        ctx.Interval_Counting();
        assert.strictEqual(ctx.Seconds, 4);

        // Just before deadline (100ms left): must remain 1s and running (no early finish)
        h.setNow(base + 9900);
        ctx.Interval_Counting();
        assert.strictEqual(ctx.Seconds, 1);
        assert.strictEqual(ctx.IsStarted, 1);
        assert.strictEqual(h.getEl('NowTime').innerHTML, '00:01');

        // At exact deadline: reaches 0 and completes cleanly
        h.setNow(base + 10000);
        ctx.Interval_Counting();
        assert.strictEqual(ctx.Seconds, 0);
        assert.strictEqual(ctx.IsStarted, 0);
        assert.strictEqual(ctx.DisplayState.timerDeadlineMs, 0);
    }

    {
        // Responder buzz-in window (IntervalMode = 3) with visibilitychange + delayed tick before deadline
        const h = createHarness({ Teams: ['A', 'B'], scores: [0, 0], team_keys: [0, 1] }, { initialNowMs: base });
        h.setAjaxHandler((opts) => {
            if (opts.url.startsWith('/main/competition/display/problem')) {
                return { ok: true, error: '', data: { type: 0, id: 401, html: makeProblemHtml(401, 0) } };
            }
            return { ok: true, error: '', data: {} };
        });
        const ctx = h.context;
        ctx.IsAutoScoring = 1;
        ctx.ResponderTimerMode = 1;
        ctx.DefaultType = 0;
        ctx.timeBefore = 0;
        ctx.timeResponding = 5;
        ctx.timeAfter = 10;
        ctx.IsAutoNextInfo = 0;

        ctx.buttonNextProblem();
        await ctx.sessionSyncChain;
        assert.strictEqual(ctx.Responding, 1);
        assert.strictEqual(ctx.IntervalMode, 3);
        assert.strictEqual(ctx.Seconds, 5);
        assert.strictEqual(ctx.DisplayState.timerDeadlineMs, base + 5000);

        h.setNow(base + 2020);
        ctx.document.hidden = false;
        h.fireDocEvent('visibilitychange');
        assert.strictEqual(ctx.Seconds, 3);

        h.setNow(base + 2080);
        ctx.Interval_Counting();
        assert.strictEqual(ctx.Seconds, 3);
        assert.strictEqual(ctx.Responding, 1);

        h.setNow(base + 4900);
        ctx.Interval_Counting();
        assert.strictEqual(ctx.Seconds, 1);
        assert.strictEqual(ctx.Responding, 1);

        h.setNow(base + 5000);
        ctx.Interval_Counting();
        assert.strictEqual(ctx.Seconds, 0);
        assert.strictEqual(ctx.Responding, 0);
        assert.strictEqual(h.getEl('NowInfo').innerHTML, '等待开始');
    }

    {
        // Without active timerDeadlineMs, Interval_Counting falls back cleanly to step-by-step decrement
        const h = createHarness({}, { initialNowMs: base });
        const ctx = h.context;
        ctx.IsAutoScoring = 0;
        ctx.ResponderTimerMode = 0;
        ctx.defaultTime = 15;
        ctx.IntervalMode = 0;
        ctx.DisplayState.timerDeadlineMs = 0;
        ctx.IsStarted = 1;
        ctx.Interval_setTime(3);

        ctx.Interval_Counting();
        assert.strictEqual(ctx.Seconds, 2);
        ctx.Interval_Counting();
        assert.strictEqual(ctx.Seconds, 1);
        ctx.Interval_Counting();
        assert.strictEqual(ctx.Seconds, 0);
        assert.strictEqual(ctx.IsStarted, 0);
    }
}

async function testIssue58StemAudioLifecycleAndLightbox() {
    function makeMockAudio(rejectPlay) {
        const listeners = {};
        const a = {
            id: 'stemAudio',
            src: '/main/problems/media/abc.wav',
            paused: true,
            currentTime: 0,
            duration: 30,
            readyState: 1,
            playCount: 0,
            pauseCount: 0,
            loadCount: 0,
            removedSrc: false,
            addEventListener(type, fn) {
                if (!listeners[type]) listeners[type] = [];
                listeners[type].push(fn);
            },
            emit(type) {
                for (const fn of listeners[type] || []) fn({});
            },
            play() {
                a.playCount++;
                if (rejectPlay) {
                    return Promise.reject(new Error('Autoplay blocked'));
                }
                a.paused = false;
                return Promise.resolve();
            },
            pause() {
                a.pauseCount++;
                a.paused = true;
            },
            removeAttribute(name) {
                if (name === 'src') { a.src = ''; a.removedSrc = true; }
            },
            load() {
                a.loadCount++;
            }
        };
        return a;
    }

    function seedMediaElements(h, audioEl) {
        const map = h.elements;
        map.set('stemAudio', audioEl);
        ['stemAudioToggle', 'stemAudioReplay', 'stemAudioSeek', 'stemAudioTime', 'stemAudioAlert'].forEach((id) => {
            if (!map.has(id)) {
                map.set(id, {
                    id, innerHTML: '', textContent: '', value: '0', style: { display: 'none' },
                    addEventListener() {}, getAttribute() { return null; }, setAttribute() {}
                });
            }
        });
    }

    // 1. New draw auto-plays once, handles clip end reset, buzz-in pauses without reset, ShowAnswer stops & resets
    const h = createHarness({
        Teams: ['A', 'B'],
        scores: [0, 0],
        team_keys: [0, 1],
        has_initial_session: false
    });
    const audio1 = makeMockAudio(false);
    seedMediaElements(h, audio1);
    const html1 = '<div id="problemMeta" data-type="0" data-id="1" data-audio-start="2" data-audio-end="10" hidden></div>';
    h.context.ResponderDisplay.flow.completeDrawnProblemPresentation(html1, 0);
    await Promise.resolve();
    assert.strictEqual(audio1.playCount, 1);
    assert.strictEqual(audio1.currentTime, 2);

    // Simulate playback reaching clip end -> auto-stop & reset to start (2)
    audio1.currentTime = 10.5;
    audio1.paused = false;
    audio1.emit('timeupdate');
    assert.strictEqual(audio1.paused, true);
    assert.strictEqual(audio1.currentTime, 2);

    // Buzz-in calls playRing -> pauses audio preserving currentTime (5.5)
    audio1.paused = false;
    audio1.currentTime = 5.5;
    h.context.ResponderDisplay.ui.playRing();
    assert.strictEqual(audio1.paused, true);
    assert.strictEqual(audio1.currentTime, 5.5);

    // ShowAnswer stops & resets currentTime to clip start (2)
    audio1.paused = false;
    h.context.ShowAnswer();
    assert.strictEqual(audio1.paused, true);
    assert.strictEqual(audio1.currentTime, 2);

    // setReadOnlyPaused(true) stops audio
    audio1.paused = false;
    audio1.currentTime = 4;
    h.context.ResponderDisplay.ui.setReadOnlyPaused(true);
    assert.strictEqual(audio1.paused, true);
    assert.strictEqual(audio1.currentTime, 2);

    // 2. Autoplay rejected shows visible alert banner
    const h2 = createHarness({ Teams: ['A', 'B'], scores: [0, 0], team_keys: [0, 1], has_initial_session: false });
    const audioBlocked = makeMockAudio(true);
    seedMediaElements(h2, audioBlocked);
    h2.context.ResponderDisplay.flow.completeDrawnProblemPresentation(
        '<div id="problemMeta" data-type="0" data-id="2" data-audio-start="0" data-audio-end="0" hidden></div>', 0);
    await new Promise((r) => setTimeout(r, 0));
    const alertEl = h2.elements.get('stemAudioAlert');
    assert.strictEqual(alertEl.style.display, 'block');
    assert.ok(alertEl.textContent.length > 0);

    // 3. Session restore does NOT auto-play
    const h3 = createHarness({
        Teams: ['A', 'B'],
        scores: [0, 0],
        team_keys: [0, 1],
        has_initial_session: true,
        initial_problem_html: '<div id="problemMeta" data-type="0" data-id="1" data-audio-start="0" data-audio-end="0" hidden></div>',
        initial_session: { current_type: 0, current_id: 1, problem_number: 1, info_id: 0, show_answer: false }
    });
    const audioRestored = makeMockAudio(false);
    seedMediaElements(h3, audioRestored);
    h3.context.ResponderDisplay.sync.restoreSessionOnLoad();
    await Promise.resolve();
    assert.strictEqual(audioRestored.playCount, 0);

    // 4. applyRenderedProblem with autoPlay:false (reshow) clears previous src and does NOT auto-play
    const prevAudio = makeMockAudio(false);
    seedMediaElements(h3, prevAudio);
    h3.context.ResponderDisplay.ui.initStemAudioForProblem({ autoPlay: false });
    h3.context.ResponderDisplay.flow.applyRenderedProblem(
        '<div id="problemMeta" data-type="0" data-id="1" data-audio-start="0" data-audio-end="0" hidden></div>', 0, { autoPlay: false });
    assert.strictEqual(prevAudio.removedSrc, true);
    assert.strictEqual(prevAudio.playCount, 0);

    // 5. Lightbox blocks team buzz-in keys and closes on Escape; audio bar focus blocks buzz-in
    h.context.ResponderDisplay.ui.setReadOnlyPaused(false);
    h.context.DisplayState.Responding = 1;
    h.context.DisplayState.SelectedTeam = 0;
    h.context.ResponderDisplay.ui.openMediaLightbox('/main/problems/media/x.png', 'zoom');
    assert.strictEqual(h.context.ResponderDisplay.ui.isMediaLightboxOpen(), true);
    await h.context.ResponderDisplay.flow.handleKeyDown({ keyCode: 65, target: { tagName: 'DIV' } });
    assert.strictEqual(h.context.DisplayState.SelectedTeam, 0);
    await h.context.ResponderDisplay.flow.handleKeyDown({ keyCode: 27, key: 'Escape', target: { tagName: 'DIV' } });
    assert.strictEqual(h.context.ResponderDisplay.ui.isMediaLightboxOpen(), false);
    // Space/Enter inside audio bar are ignored, while team buzzer keys still fire (e.g. after clicking Play/Replay/Seek)
    await h.context.ResponderDisplay.flow.handleKeyDown({
        keyCode: 32,
        key: ' ',
        target: { tagName: 'BUTTON', closest: (sel) => (sel === '.quiz-audio-bar' ? {} : null) }
    });
    assert.strictEqual(h.context.DisplayState.SelectedTeam, 0);
    await h.context.ResponderDisplay.flow.handleKeyDown({
        keyCode: 65,
        key: 'a',
        target: { tagName: 'BUTTON', closest: (sel) => (sel === '.quiz-audio-bar' ? {} : null) }
    });
    assert.strictEqual(h.context.DisplayState.SelectedTeam, 1);

    // Seeking audio bar with autoPlay=true and audio_start>0 waits for loadedmetadata before playing when readyState === 0
    h.context.DisplayState.SelectedTeam = 0;
    const delayedAudio = makeMockAudio(false);
    delayedAudio.readyState = 0;
    seedMediaElements(h, delayedAudio);
    h.elements.set('problemMeta', {
        getAttribute(name) {
            if (name === 'data-audio-start') return '5';
            if (name === 'data-audio-end') return '10';
            return null;
        }
    });
    h.context.ResponderDisplay.ui.initStemAudioForProblem({ autoPlay: true });
    assert.strictEqual(delayedAudio.playCount, 0);
    delayedAudio.emit('loadedmetadata');
    assert.strictEqual(delayedAudio.playCount, 1);
    assert.strictEqual(delayedAudio.currentTime, 5);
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
    await testIssue46RoundFlowModeAndSortingBugs();
    await testIssue47DrawScoringKeysTimerAndForms();
    await testCodeReviewFixesPart5();
    await testAuditFixesH4M1ToM8L9();
    await testTimerDeadlineResyncInterleavingWithFixedClock();
    await testIssue58StemAudioLifecycleAndLightbox();
    console.log('All JS display flow tests passed.');
})().catch((err) => {
    console.error(err);
    process.exit(1);
});
