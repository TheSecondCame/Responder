// display_sync.js : 会话快照持久化、刷新恢复与退出比赛流程

(function (global) {
    "use strict";

    var RD = global.ResponderDisplay = global.ResponderDisplay || {};

    function initClockOffset() {
        var state = RD.state.DisplayState;
        var clientNowSec = Math.floor(Date.now() / 1000);
        if (typeof global.server_now === 'number' && global.server_now > 0) {
            state.serverClockOffsetSec = global.server_now - clientNowSec;
        } else {
            state.serverClockOffsetSec = 0;
        }
    }

    function getEstimatedServerNowSec() {
        var state = RD.state.DisplayState;
        return Math.floor(Date.now() / 1000) + (state.serverClockOffsetSec || 0);
    }

    function syncSession(extraParams) {
        var state = RD.state.DisplayState;
        if (state.isRestoringSession || state.isEndingCompetition || state.isReadOnlyPaused) {
            return;
        }
        var payload = {
            guid: global.competition_guid,
            state: JSON.stringify(RD.state.collectSessionState())
        };
        if (extraParams) {
            Object.assign(payload, extraParams);
        }
        state.sessionSyncChain = state.sessionSyncChain.then(function () {
            if (state.isEndingCompetition || state.hasAuthRedirected || state.isReadOnlyPaused) {
                return;
            }
            return global.$.ajax({
                type: 'post',
                url: "/main/competition/display/session",
                data: payload,
                timeout: 10000,
                dataType: 'json',
                success: function (res) {
                    var parsed = RD.state.parseApiResponse(res);
                    if (parsed && parsed.ok === false) {
                        state.sessionSyncFailureCount++;
                        if (parsed.error === "competition isn't ongoing") {
                            if (RD.ui && typeof RD.ui.setReadOnlyPaused === 'function') {
                                RD.ui.setReadOnlyPaused(true);
                            }
                            if (RD.timer && typeof RD.timer.clearCountdownState === 'function') {
                                RD.timer.clearCountdownState();
                            }
                            if (RD.flow && typeof RD.flow.stopAutoNextInfoTimer === 'function') {
                                RD.flow.stopAutoNextInfoTimer();
                            }
                            if (!state.hasShownSessionSyncError) {
                                state.hasShownSessionSyncError = true;
                                RD.ui.notifyError("比赛已被暂停或结束，当前进度无法继续同步到服务器。");
                            }
                        }
                    } else {
                        state.sessionSyncFailureCount = 0;
                        state.hasShownSessionSyncError = false;
                    }
                },
                error: function (xhr) {
                    if (RD.state && typeof RD.state.handleApiAuthFailure === 'function' && RD.state.handleApiAuthFailure(xhr)) {
                        return;
                    }
                    state.sessionSyncFailureCount++;
                    var parsed = RD.state.parseApiResponse(xhr);
                    if (xhr && xhr.status === 409 && parsed && parsed.error === "competition isn't ongoing") {
                        if (RD.ui && typeof RD.ui.setReadOnlyPaused === 'function') {
                            RD.ui.setReadOnlyPaused(true);
                        }
                        if (RD.timer && typeof RD.timer.clearCountdownState === 'function') {
                            RD.timer.clearCountdownState();
                        }
                        if (RD.flow && typeof RD.flow.stopAutoNextInfoTimer === 'function') {
                            RD.flow.stopAutoNextInfoTimer();
                        }
                        if (!state.hasShownSessionSyncError) {
                            state.hasShownSessionSyncError = true;
                            RD.ui.notifyError("比赛已被暂停或结束，当前进度无法继续同步到服务器。");
                        }
                        return;
                    }
                    if (global.console && typeof global.console.warn === 'function') {
                        global.console.warn('[syncSession] failed:', parsed || (xhr && xhr.status));
                    }
                    if (state.sessionSyncFailureCount >= 3 && !state.hasShownSessionSyncError) {
                        state.hasShownSessionSyncError = true;
                        RD.ui.notifyError("会话进度同步连续失败，请检查服务器连接。");
                    }
                }
            }).catch(function () {
                // Prevent broken promise chain so later sync attempts continue
            });
        });
    }

    function applyTeamOrder(order) {
        var teamKeys = global.team_keys;
        if (!Array.isArray(order) || !Array.isArray(teamKeys) || order.length !== teamKeys.length) {
            return;
        }
        var keyToIndex = {};
        for (var i = 0; i < teamKeys.length; i++) {
            keyToIndex[teamKeys[i]] = i;
        }
        var indices = [];
        for (var j = 0; j < order.length; j++) {
            var idx = keyToIndex[order[j]];
            if (idx === undefined) {
                return;
            }
            indices.push(idx);
        }
        if (RD.state.applyTeamPermutation(indices, { preserveSelectionIndices: true })) {
            RD.ui.refreshTeamTableDisplay();
        }
    }

    function restoreConfigAndProgress(s) {
        var state = RD.state.DisplayState;
        var teams = global.Teams || [];

        state.timeBefore = (typeof s.time_before === 'number') ? s.time_before : state.timeBefore;
        state.timeResponding = (typeof s.time_responding === 'number' && s.time_responding >= 0) ? s.time_responding : state.timeResponding;
        state.timeAfter = (typeof s.time_after === 'number') ? s.time_after : state.timeAfter;
        state.defaultTime = (typeof s.default_time === 'number' && s.default_time > 0) ? s.default_time : state.defaultTime;
        state.IsAutoScoring = s.auto_scoring ? 1 : 0;
        state.IsAutoComplexity = s.auto_complexity ? 1 : 0;
        state.IsWinnerTakesAll = s.winner_takes_all ? 1 : 0;
        state.IsEarlyResponderWarning = s.early_responder_warning ? 1 : 0;
        state.EarlyResponderWarningTriggerCount = (typeof s.early_warning_trigger_count === 'number') ? s.early_warning_trigger_count : state.EarlyResponderWarningTriggerCount;
        state.EarlyResponderWarningSubValue = (typeof s.early_warning_sub_value === 'number') ? s.early_warning_sub_value : state.EarlyResponderWarningSubValue;
        state.autoAddValue = (typeof s.auto_add_value === 'number') ? s.auto_add_value : state.autoAddValue;
        state.autoSubValue = (typeof s.auto_sub_value === 'number') ? s.auto_sub_value : state.autoSubValue;
        state.TargetComplexity = (typeof s.target_complexity === 'number') ? s.target_complexity : 0;

        state.DefaultType = (typeof s.default_type === 'number' && s.default_type >= 0 && s.default_type <= 2) ? s.default_type : 0;
        RD.ui.updateQuestionTypeUI(state.DefaultType);

        state.ProblemID = (typeof s.problem_number === 'number') ? s.problem_number : 0;
        state.InfoID = (typeof s.info_id === 'number') ? s.info_id : 0;
        state.IsAutoNextInfo = (typeof s.auto_next_info === 'boolean') ? (s.auto_next_info ? 1 : 0) : 1;
        state.AutoNextInfoInterval = (typeof s.auto_next_info_interval === 'number' && s.auto_next_info_interval >= 1) ? Math.floor(s.auto_next_info_interval) : 10;
        RD.ui.updateAutoNextInfoUI();
        state.IsShowAnswer = s.show_answer ? 1 : 0;
        state.IsDiscarded = s.discarded ? 1 : 0;

        state.Round_Count = (typeof s.round_count === 'number') ? s.round_count : 0;
        state.Round_Team = (typeof s.round_team === 'number') ? s.round_team : teams.length;
        state.Round_Team_Cnt = (typeof s.round_team_cnt === 'number') ? s.round_team_cnt : 0;
        state.Team_Problems_Count = (typeof s.team_problems_count === 'number') ? s.team_problems_count : 0;
        state.RoundAnswering = s.round_answering ? 1 : 0;
        state.IsRoundDelayed = s.round_delayed ? 1 : 0;
        state.SelectedTeam = (typeof s.selected_team === 'number') ? s.selected_team : 0;

        applyTeamOrder(s.team_order);
        if (Array.isArray(s.early_warning_counts) && s.early_warning_counts.length === teams.length) {
            state.EarlyWarningCount = s.early_warning_counts.slice();
        }
    }

    function restoreModeAndProblemView(s, mode) {
        var doc = global.document;
        var state = RD.state.DisplayState;
        var teams = global.Teams || [];

        RD.ui.applyModeLayout(mode);

        if (mode === "responder") {
            if (s.responding) {
                doc.getElementById('NowInfo').innerHTML = "抢答中...";
            } else if (state.SelectedTeam > 0 && state.SelectedTeam <= teams.length) {
                doc.getElementById('NowInfo').textContent = teams[state.SelectedTeam - 1];
            } else {
                doc.getElementById('NowInfo').innerHTML = "等待开始";
            }
        } else if (mode === "round") {
            if (state.SelectedTeam > 0 && state.SelectedTeam <= teams.length) {
                doc.getElementById('NowInfo').textContent = teams[state.SelectedTeam - 1];
                if (state.IsWinnerTakesAll == 0) {
                    doc.getElementById('RoundInfo').innerHTML = "第" + state.Round_Count + "轮，第" + state.Round_Team_Cnt + "位次";
                } else {
                    var qOrd = state.RoundAnswering ? Math.max(1, state.Team_Problems_Count) : (state.Team_Problems_Count + 1);
                    doc.getElementById('RoundInfo').innerHTML = "第" + state.Round_Team_Cnt + "位次，第" + qOrd + "题";
                }
            } else {
                doc.getElementById('NowInfo').innerHTML = "等待开始";
                doc.getElementById('RoundInfo').innerHTML = "切换下一题以自动开始轮答";
            }
        }

        if (typeof global.initial_problem_html === 'string' && global.initial_problem_html.length > 0 && s.current_id > 0) {
            RD.flow.applyRenderedProblem(global.initial_problem_html, s.current_type, {
                problemNumber: state.ProblemID,
                infoId: state.InfoID,
                showAnswer: state.IsShowAnswer == 1,
                discarded: state.IsDiscarded == 1,
                autoPlay: false
            });

            if (s.confirm_pending && state.IsAutoScoring == 1 && state.SelectedTeam > 0 && state.SelectedTeam <= teams.length && state.IsDiscarded == 0) {
                state.isConfirmPending = true;
                RD.ui.showAnswerConfirmToast(teams[state.SelectedTeam - 1]);
            }
        }

        var hasUnsavedLatestDraw = false;
        if (typeof global.last_problem_type === 'number' && global.last_problem_type >= 0 && global.last_problem_type <= 2
            && typeof global.last_problem_id === 'number' && global.last_problem_id > 0
            && (global.last_problem_id !== s.current_id || global.last_problem_type !== s.current_type)) {
            state.LastProblemType = global.last_problem_type;
            state.LastProblemID = global.last_problem_id;
            hasUnsavedLatestDraw = true;
            state.pendingUnsavedDraw = {
                type: global.last_problem_type,
                id: global.last_problem_id,
                autoScoring: state.IsAutoScoring == 1,
                responderTimerMode: state.ResponderTimerMode,
                roundFlowActive: (mode === "round" && !!s.round_flow_running && state.RoundAnswering == 0)
            };
            RD.ui.updateReshowButton();
        }
        return hasUnsavedLatestDraw;
    }

    function restoreRunningFlowsAndTimerUi(s, isPaused) {
        var doc = global.document;
        var state = RD.state.DisplayState;
        state.IsResponderFlowRunning = s.responder_flow_running ? 1 : 0;
        state.IsRoundFlowRunning = s.round_flow_running ? 1 : 0;
        state.EarlyResponding = s.early_responding ? 1 : 0;
        state.Responding = s.responding ? 1 : 0;

        if (state.IsResponderFlowRunning == 1) {
            RD.ui.setResponderControlsActive(true);
        }
        if (state.IsRoundFlowRunning == 1) {
            RD.ui.setRoundControlsActive(true);
        }

        state.IntervalMode = (typeof s.timer_mode === 'number') ? s.timer_mode : 0;
        doc.getElementById("IntervalSet").disabled = true;
        doc.getElementById("IntervalStop").disabled = false;
        doc.getElementById('IntervalStart').innerHTML = isPaused ? "<i class='bi bi-play-fill'>" : "<i class='bi bi-pause-fill'>";
        state.IsStarted = 1;
        state.IsPaused = isPaused ? 1 : 0;
    }

    function restoreTimerAndFlow(s, mode, hasUnsavedLatestDraw) {
        var state = RD.state.DisplayState;
        var nowSec = getEstimatedServerNowSec();

        if (s.timer_started_at > 0 && !s.timer_paused) {
            var elapsed = Math.max(0, nowSec - s.timer_started_at);
            var remaining = (s.timer_duration || 0) - elapsed;
            if (remaining > 0) {
                restoreRunningFlowsAndTimerUi(s, false);
                RD.timer.Interval_setTime(remaining);
                if (typeof RD.timer.setTimerDeadlineFromSeconds === 'function') {
                    RD.timer.setTimerDeadlineFromSeconds(remaining);
                }
                state.IntervalID = global.setInterval(RD.timer.Interval_Counting, 1000);
                RD.ui.notifySuccess("已恢复当前题目与计时（剩余 " + remaining + " 秒）");
            } else if (hasUnsavedLatestDraw && mode === "round" && s.round_flow_running && state.RoundAnswering == 0) {
                state.IsResponderFlowRunning = 0;
                state.IsRoundFlowRunning = 1;
                state.Responding = 0;
                state.EarlyResponding = 0;
                state.IsStarted = 0;
                state.IsPaused = 0;
                state.IntervalMode = 0;
                RD.ui.setRoundControlsActive(true);
                RD.timer.Interval_setTime(state.timeBefore);
            } else {
                state.IsResponderFlowRunning = 0;
                state.IsRoundFlowRunning = 0;
                state.Responding = 0;
                state.EarlyResponding = 0;
                state.IsStarted = 0;
                state.IsPaused = 0;
                state.IntervalMode = 0;
                if (mode === "responder" && s.responding && global.document) {
                    global.document.getElementById('NowInfo').innerHTML = "等待开始";
                }
                if (mode === "round" && s.round_flow_running && state.RoundAnswering == 0) {
                    RD.flow.RoundDelay();
                }
                RD.timer.Interval_setTime(mode === "timer" ? state.defaultTime : state.timeBefore);
                RD.ui.notifyError("计时已中断，可重新开始");
                return false;
            }
            return true;
        }

        if (s.timer_paused && s.timer_remaining > 0) {
            restoreRunningFlowsAndTimerUi(s, true);
            RD.timer.Interval_setTime(s.timer_remaining);
            if (RD.ui && typeof RD.ui.setFlowResumeVisible === 'function'
                && (mode === "responder" || mode === "round")) {
                RD.ui.setFlowResumeVisible(true);
            }
            RD.ui.notifySuccess("已恢复当前状态（计时已暂停，可点击继续或重新开始）");
            return true;
        }

        var respWindow = Math.max(0, parseInt(state.timeResponding, 10) || 0);
        if (mode === "responder" && s.responding && respWindow === 0) {
            state.IsResponderFlowRunning = 1;
            state.Responding = 1;
            state.EarlyResponding = 0;
            RD.ui.setResponderControlsActive(true);
            RD.timer.Interval_setTime(state.timeBefore);
            RD.ui.notifySuccess("已恢复当前题目与抢答状态");
            return true;
        }

        RD.timer.Interval_setTime(mode === "timer" ? state.defaultTime : state.timeBefore);
        if (hasUnsavedLatestDraw && mode === "round" && s.round_flow_running && state.RoundAnswering == 0) {
            state.IsRoundFlowRunning = 1;
            RD.ui.setRoundControlsActive(true);
            return false;
        } else if (s.round_flow_running || s.responder_flow_running) {
            if (mode === "round" && state.RoundAnswering == 0) {
                RD.flow.RoundDelay();
            }
            RD.ui.notifyError("计时已中断，可重新开始");
            return false;
        } else if (s.current_id > 0) {
            RD.ui.notifySuccess("已恢复当前题目与轮次进度");
        }
        return true;
    }

    function restoreSessionOnLoad() {
        var state = RD.state.DisplayState;
        initClockOffset();
        RD.ui.updateReshowButton();
        if (typeof global.has_initial_session === 'undefined' || !global.has_initial_session || typeof global.initial_session !== 'object' || global.initial_session === null) {
            state.hasRestoredSession = true;
            return;
        }

        var s = global.initial_session;
        var mode = (s.mode === "round" || s.mode === "timer" || s.mode === "responder") ? s.mode : "responder";
        var hasUnsavedLatestDraw = false;
        var shouldResumeAutoInfo = false;

        state.isRestoringSession = true;
        try {
            restoreConfigAndProgress(s);
            state.ResponderTimerMode = (mode === "responder") ? 1 : 0;
            hasUnsavedLatestDraw = restoreModeAndProblemView(s, mode);
            shouldResumeAutoInfo = restoreTimerAndFlow(s, mode, hasUnsavedLatestDraw);
            if (shouldResumeAutoInfo && RD.flow && typeof RD.flow.startAutoNextInfoForCurrentProblem === 'function') {
                RD.flow.startAutoNextInfoForCurrentProblem({ skipSync: true });
            }
            RD.ui.updateDisplayVisualState();
        } finally {
            state.isRestoringSession = false;
            state.hasRestoredSession = true;
        }

        if (hasUnsavedLatestDraw) {
            RD.ui.notifyError("检测到上一道已抽取的题目未能写入快照，可点击「重新显示上一题」重试。");
        }

        var nowSec = getEstimatedServerNowSec();
        var timerExpired = s.timer_started_at > 0 && !s.timer_paused && (s.timer_duration - Math.max(0, nowSec - s.timer_started_at)) <= 0;
        var activeInfiniteResponder = (mode === "responder" && s.responding && Math.max(0, parseInt(state.timeResponding, 10) || 0) === 0);
        var orphanedFlow = (s.round_flow_running || s.responder_flow_running)
            && !(s.timer_started_at > 0 && !s.timer_paused)
            && !(s.timer_paused && s.timer_remaining > 0)
            && !activeInfiniteResponder;
        if (!(hasUnsavedLatestDraw && mode === "round" && s.round_flow_running && state.RoundAnswering == 0)
            && (timerExpired || orphanedFlow)) {
            syncSession({ timer_action: 'stop' });
        }
    }

    function submitEndCompetition(actionValue) {
        var state = RD.state.DisplayState;
        if (state.isEndingCompetition) {
            return;
        }
        state.isEndingCompetition = true;
        state.flowEpoch = (state.flowEpoch || 0) + 1;
        if (RD.flow && typeof RD.flow.abortInFlightDrawRequests === 'function') {
            RD.flow.abortInFlightDrawRequests();
        }

        if (RD.ui && typeof RD.ui.stopStemAudio === 'function') {
            RD.ui.stopStemAudio();
        }
        function sendEndRequest() {
            global.$.ajax({
                type: 'post',
                url: "/main/competition/display/enddisplay?guid=" + encodeURIComponent(global.competition_guid) + "&action=" + actionValue,
                async: true,
                timeout: 10000,
                dataType: 'json',
                data: '',
                success: function (res) {
                    var parsed = RD.state.parseApiResponse(res);
                    if (!parsed || !parsed.ok) {
                        state.isEndingCompetition = false;
                        RD.ui.notifyError((parsed && parsed.error) ? parsed.error : "尝试退出比赛时出现意外错误。");
                        return;
                    }
                    if (typeof RD.ui.exitFullscreen === 'function') {
                        RD.ui.exitFullscreen();
                    }
                    if (RD.flow && typeof RD.flow.stopAutoNextInfoTimer === 'function') {
                        RD.flow.stopAutoNextInfoTimer();
                    }
                    global.onbeforeunload = undefined;
                    global.location.href = "/main/competition/detail?guid=" + encodeURIComponent(global.competition_guid);
                },
                error: function (xhr) {
                    if (RD.state && typeof RD.state.handleApiAuthFailure === 'function' && RD.state.handleApiAuthFailure(xhr)) {
                        return;
                    }
                    var parsed = RD.state.parseApiResponse(xhr);
                    state.isEndingCompetition = false;
                    RD.ui.notifyError((parsed && parsed.error) ? ("尝试退出比赛时出错：" + parsed.error) : "尝试退出比赛时出错。请检查网络连接并重试。");
                }
            });
        }

        var syncWait = Promise.resolve(state.sessionSyncChain).catch(function () { });
        var scoreWait = (RD.scoring && typeof RD.scoring.waitForPendingScores === 'function')
            ? RD.scoring.waitForPendingScores()
            : Promise.resolve();
        Promise.all([syncWait, scoreWait]).then(sendEndRequest);
    }

    function EndCompetition() {
        global.Swal.fire({
            title: "退出比赛",
            text: "请选择暂停比赛（保留进度以便稍后继续）或结束比赛。",
            icon: "warning",
            showConfirmButton: true,
            showDenyButton: true,
            showCancelButton: true,
            confirmButtonText: "暂停比赛",
            denyButtonText: "结束比赛",
            cancelButtonText: "取消"
        }).then(function (choice) {
            if (!choice) return;
            if (choice.isConfirmed) {
                submitEndCompetition(0);
                return;
            }
            if (choice.isDenied) {
                global.Swal.fire({
                    title: "确认结束比赛？",
                    text: "结束后将锁定当前比分并生成最终排名。",
                    icon: "warning",
                    showCancelButton: true,
                    confirmButtonText: "确认结束",
                    cancelButtonText: "返回"
                }).then(function (confirmFinish) {
                    if (confirmFinish && confirmFinish.isConfirmed) {
                        submitEndCompetition(1);
                    }
                });
            }
        });
    }

    function handleBeforeUnload(e) {
        var evt = global.event || e;
        if (evt) {
            evt.returnValue = "离开当前页面会导致正在进行的比赛中断且丢失进度";
        }
    }

    function sendUnloadBeacon() {
        var state = RD.state.DisplayState;
        if (!state.hasRestoredSession || state.isRestoringSession || state.isEndingCompetition
            || state.isReadOnlyPaused || state.hasAuthRedirected
            || !global.navigator || !global.navigator.sendBeacon) {
            return;
        }
        var params = new global.URLSearchParams();
        params.set('guid', global.competition_guid);
        params.set('state', JSON.stringify(RD.state.collectSessionState()));
        if (state.IsStarted && state.IsPaused) {
            params.set('timer_action', 'pause');
            params.set('timer_remaining', String(state.Seconds));
            params.set('timer_mode', String(state.IntervalMode));
        }
        global.navigator.sendBeacon('/main/competition/display/session', params);
    }

    RD.sync = {
        syncSession: syncSession,
        applyTeamOrder: applyTeamOrder,
        restoreSessionOnLoad: restoreSessionOnLoad,
        submitEndCompetition: submitEndCompetition,
        EndCompetition: EndCompetition,
        handleBeforeUnload: handleBeforeUnload,
        sendUnloadBeacon: sendUnloadBeacon
    };
})(window);
