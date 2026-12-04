// display_state.js : 比赛大屏集中式状态机、会话序列化与 API 响应解析

(function (global) {
    "use strict";

    var RD = global.ResponderDisplay = global.ResponderDisplay || {};

    function createInitialState() {
        var teamCount = Array.isArray(global.Teams) ? global.Teams.length : 0;
        var lastType = (typeof global.last_problem_type !== 'undefined') ? global.last_problem_type : -1;
        var lastId = (typeof global.last_problem_id !== 'undefined') ? global.last_problem_id : 0;

        return {
            // 自动计分模块状态
            IsAutoScoring: 1,
            SelectedTeam: 0,
            autoAddValue: 1,
            autoSubValue: 1,
            IsEarlyResponderWarning: 1,
            EarlyResponderWarningTriggerCount: 3,
            EarlyResponderWarningSubValue: 1,
            EarlyWarningCount: new Array(teamCount).fill(0),
            IsAutoComplexity: 1,
            TargetComplexity: 0,

            // 倒计时与抢答/轮答流转状态
            Seconds: 15,
            defaultTime: 15,
            IntervalMode: 0,
            IntervalID: undefined,
            IsPaused: 0,
            IsStarted: 0,
            ResponderTimerMode: 1,
            timeBefore: 3,
            timeResponding: 15,
            timeAfter: 15,
            IsResponderFlowRunning: 0,
            IsRoundFlowRunning: 0,
            IsWinnerTakesAll: 1,
            IsRoundDelayed: 0,
            RoundAnswering: 0,
            Round_Count: 0,
            Round_Team: teamCount,
            Round_Team_Cnt: 0,
            Team_Problems_Count: 0,
            Responding: 0,
            EarlyResponding: 0,

            // 题面与抽题状态
            ProblemID: 0,
            InfoID: 0,
            IsAutoNextInfo: 1,
            AutoNextInfoInterval: 10,
            AutoInfoTimerID: undefined,
            AutoInfoElapsed: 0,
            DefaultType: 0,
            CurrentProblemType: -1,
            CurrentProblemID: 0,
            LastProblemType: lastType,
            LastProblemID: lastId,
            pendingUnsavedDraw: null,
            IsDiscarded: 0,
            IsShowAnswer: 1,

            // 同步与退出标记
            isDrawing: false,
            timerDeadlineMs: 0,
            serverClockOffsetSec: 0,
            hasShownSessionSyncError: false,
            sessionSyncFailureCount: 0,
            isRestoringSession: false,
            hasRestoredSession: false,
            isConfirmPending: false,
            isEndingCompetition: false,
            hasAuthRedirected: false,
            isReadOnlyPaused: false,
            flowEpoch: 0,
            timerFinishDelayId: 0,
            sessionSyncChain: Promise.resolve()
        };
    }

    var state = createInitialState();
    global.DisplayState = state;

    function bindWindowProxies(targetState) {
        Object.keys(targetState).forEach(function (key) {
            var desc = Object.getOwnPropertyDescriptor(global, key);
            if (desc && !desc.configurable) {
                return;
            }
            Object.defineProperty(global, key, {
                configurable: true,
                enumerable: true,
                get: function () {
                    return targetState[key];
                },
                set: function (val) {
                    targetState[key] = val;
                }
            });
        });
    }
    bindWindowProxies(state);

    function resetState() {
        var fresh = createInitialState();
        Object.keys(fresh).forEach(function (key) {
            state[key] = fresh[key];
        });
        return state;
    }

    function isCurrentRoundFinished() {
        var teams = global.Teams || [];
        var scores = global.scores || [];
        if (teams.length === 0 || state.Round_Team >= teams.length) {
            return true;
        }
        for (var i = Math.max(1, state.Round_Team + 1); i <= teams.length; i++) {
            if (scores[i - 1] != -1) {
                return false;
            }
        }
        return true;
    }

    function applyTeamPermutation(indices, opts) {
        var teams = global.Teams;
        var scores = global.scores;
        var teamKeys = global.team_keys;
        if (!Array.isArray(teams) || !Array.isArray(scores) || !Array.isArray(teamKeys)) {
            return false;
        }
        var oldLen = teams.length;
        var wasRoundFinished = isCurrentRoundFinished();
        var oldSelectedTeam = state.SelectedTeam;
        var oldRoundTeam = state.Round_Team;

        var newTeams = [];
        var newScores = [];
        var newTeamKeys = [];
        var newEarlyWarningCount = [];

        for (var i = 0; i < indices.length; i++) {
            var idx = indices[i];
            newTeams.push(teams[idx]);
            newScores.push(scores[idx]);
            newTeamKeys.push(teamKeys[idx]);
            newEarlyWarningCount.push(idx < state.EarlyWarningCount.length ? state.EarlyWarningCount[idx] : 0);
        }

        teams.length = 0;
        teams.push.apply(teams, newTeams);
        scores.length = 0;
        scores.push.apply(scores, newScores);
        teamKeys.length = 0;
        teamKeys.push.apply(teamKeys, newTeamKeys);
        state.EarlyWarningCount.length = 0;
        state.EarlyWarningCount.push.apply(state.EarlyWarningCount, newEarlyWarningCount);

        if (!(opts && opts.preserveSelectionIndices)) {
            if (oldSelectedTeam >= 1 && oldSelectedTeam <= oldLen) {
                var mappedSel = indices.indexOf(oldSelectedTeam - 1);
                if (mappedSel >= 0) {
                    state.SelectedTeam = mappedSel + 1;
                }
            }
            if (!wasRoundFinished || state.IsRoundFlowRunning == 1) {
                if (oldRoundTeam >= 1 && oldRoundTeam <= oldLen) {
                    var mappedRound = indices.indexOf(oldRoundTeam - 1);
                    if (mappedRound >= 0) {
                        state.Round_Team = mappedRound + 1;
                    }
                }
            } else {
                state.Round_Team = teams.length;
            }
        }
        return true;
    }

    function getCurrentModeString() {
        if (state.ResponderTimerMode == 1) {
            return "responder";
        }
        return state.IsAutoScoring == 1 ? "round" : "timer";
    }

    function collectSessionState() {
        var teamKeys = Array.isArray(global.team_keys) ? global.team_keys.slice() : [];
        return {
            round_team: state.Round_Team,
            round_team_cnt: state.Round_Team_Cnt,
            round_count: state.Round_Count,
            team_problems_count: state.Team_Problems_Count,
            round_answering: state.RoundAnswering == 1,
            round_delayed: state.IsRoundDelayed == 1,
            round_flow_running: state.IsRoundFlowRunning == 1,
            responder_flow_running: state.IsResponderFlowRunning == 1,
            responding: state.Responding == 1,
            early_responding: state.EarlyResponding == 1,
            selected_team: state.SelectedTeam,
            mode: getCurrentModeString(),
            auto_scoring: state.IsAutoScoring == 1,
            auto_complexity: state.IsAutoComplexity == 1,
            winner_takes_all: state.IsWinnerTakesAll == 1,
            early_responder_warning: state.IsEarlyResponderWarning == 1,
            early_warning_trigger_count: state.EarlyResponderWarningTriggerCount,
            early_warning_sub_value: state.EarlyResponderWarningSubValue,
            early_warning_counts: state.EarlyWarningCount.slice(),
            auto_add_value: state.autoAddValue,
            auto_sub_value: state.autoSubValue,
            time_before: state.timeBefore,
            time_responding: state.timeResponding,
            time_after: state.timeAfter,
            default_time: state.defaultTime,
            target_complexity: Number(state.TargetComplexity) || 0,
            problem_number: state.ProblemID,
            info_id: state.InfoID,
            auto_next_info: state.IsAutoNextInfo == 1,
            auto_next_info_interval: Math.max(1, parseInt(state.AutoNextInfoInterval, 10) || 10),
            show_answer: state.IsShowAnswer == 1,
            discarded: state.IsDiscarded == 1,
            confirm_pending: state.isConfirmPending,
            default_type: state.DefaultType,
            team_order: teamKeys
        };
    }

    function parseApiResponse(rawOrXhr) {
        if (rawOrXhr && typeof rawOrXhr === 'object' && typeof rawOrXhr.ok === 'boolean') {
            return rawOrXhr;
        }
        if (rawOrXhr && typeof rawOrXhr.responseJSON === 'object' && rawOrXhr.responseJSON !== null) {
            return rawOrXhr.responseJSON;
        }
        var text = (rawOrXhr && typeof rawOrXhr.responseText === 'string') ? rawOrXhr.responseText : rawOrXhr;
        if (typeof text === 'string' && text.length > 0) {
            try {
                return JSON.parse(text);
            } catch (e) {
                return null;
            }
        }
        return null;
    }

    function updateSavedProblemHint(typeVal, idVal) {
        if (!isNaN(typeVal) && typeVal >= 0 && typeVal <= 2 && !isNaN(idVal) && idVal > 0) {
            state.LastProblemType = typeVal;
            state.LastProblemID = idVal;
            if (RD.ui && typeof RD.ui.updateReshowButton === 'function') {
                RD.ui.updateReshowButton();
            }
        }
    }

    function parseSessionSaveFailure(rawOrXhr) {
        var parsed = parseApiResponse(rawOrXhr);
        if (parsed && parsed.ok === false && parsed.error === "session_save_failed") {
            var failedType = parsed.data ? parseInt(parsed.data.type, 10) : NaN;
            var failedId = parsed.data ? parseInt(parsed.data.id, 10) : NaN;
            updateSavedProblemHint(failedType, failedId);
            return true;
        }
        var prefix = "fail : session_save_failed|";
        if (typeof rawOrXhr !== 'string' || rawOrXhr.indexOf(prefix) !== 0) {
            return false;
        }
        var parts = rawOrXhr.substring(prefix.length).split("|");
        var legType = parseInt(parts[0], 10);
        var legId = parseInt(parts[1], 10);
        updateSavedProblemHint(legType, legId);
        return true;
    }

    function handleApiAuthFailure(rawOrXhr) {
        var status = (rawOrXhr && typeof rawOrXhr.status === 'number') ? rawOrXhr.status : 0;
        if (status === 401) {
            if (!state.hasAuthRedirected) {
                state.hasAuthRedirected = true;
                state.isEndingCompetition = true;
                state.flowEpoch = (state.flowEpoch || 0) + 1;
                if (RD.flow && typeof RD.flow.abortInFlightDrawRequests === 'function') {
                    RD.flow.abortInFlightDrawRequests();
                }
                if (RD.timer && typeof RD.timer.clearCountdownState === 'function') {
                    RD.timer.clearCountdownState();
                }
                if (RD.flow && typeof RD.flow.stopAutoNextInfoTimer === 'function') {
                    RD.flow.stopAutoNextInfoTimer();
                }
                global.onbeforeunload = undefined;
                if (RD.ui && typeof RD.ui.notifyError === 'function') {
                    RD.ui.notifyError("登录状态已失效，即将返回登录页。");
                }
                if (global.location) {
                    global.location.href = "/start";
                }
            }
            return true;
        }
        if (status === 403) {
            if (RD.ui && typeof RD.ui.notifyError === 'function') {
                RD.ui.notifyError("操作被安全策略拒绝（403），请刷新页面后重试。");
            }
            return true;
        }
        return false;
    }

    RD.state = {
        DisplayState: state,
        createInitialState: createInitialState,
        resetState: resetState,
        applyTeamPermutation: applyTeamPermutation,
        getCurrentModeString: getCurrentModeString,
        collectSessionState: collectSessionState,
        parseApiResponse: parseApiResponse,
        parseSessionSaveFailure: parseSessionSaveFailure,
        updateSavedProblemHint: updateSavedProblemHint,
        handleApiAuthFailure: handleApiAuthFailure
    };
})(window);
