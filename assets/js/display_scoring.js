// display_scoring.js : 实时比分调整、自动计分与队伍排序

(function (global) {
    "use strict";

    var RD = global.ResponderDisplay = global.ResponderDisplay || {};
    var committedScores = {};
    var scoreQueue = [];
    var isScoreRequestInFlight = false;
    var scoreFlushWaiters = [];

    function notifyScoreWaitersIfIdle() {
        if (isScoreRequestInFlight || scoreQueue.length > 0) {
            return;
        }
        var waiters = scoreFlushWaiters.splice(0, scoreFlushWaiters.length);
        for (var i = 0; i < waiters.length; i++) {
            waiters[i]();
        }
    }

    function waitForPendingScores() {
        if (!isScoreRequestInFlight && scoreQueue.length === 0) {
            return Promise.resolve();
        }
        return new Promise(function (resolve) {
            scoreFlushWaiters.push(resolve);
        });
    }

    function findDisplayIndexByKey(teamKey) {
        var keys = global.team_keys;
        if (!Array.isArray(keys)) return -1;
        return keys.indexOf(teamKey);
    }

    function applyScoreToDisplay(teamIdx, scoreVal) {
        var doc = global.document;
        var scores = global.scores;
        if (!Array.isArray(scores) || teamIdx < 0 || teamIdx >= scores.length) return;
        scores[teamIdx] = scoreVal;
        if (doc) {
            var scoreCell = doc.getElementById("teamscore" + teamIdx);
            if (scoreCell) {
                scoreCell.innerHTML = (scoreVal == -1) ? '-' : scoreVal;
            }
            setteambuttons(teamIdx);
        }
    }

    function hasPendingScoreForKey(teamKey) {
        for (var i = 0; i < scoreQueue.length; i++) {
            if (scoreQueue[i].teamKey === teamKey) return true;
        }
        return false;
    }

    function rollbackScoreForKey(teamKey, fallbackScore) {
        var idx = findDisplayIndexByKey(teamKey);
        if (idx < 0) return;
        var targetRollback = Object.prototype.hasOwnProperty.call(committedScores, teamKey)
            ? committedScores[teamKey]
            : fallbackScore;
        applyScoreToDisplay(idx, targetRollback);
    }

    function flushScoreQueue() {
        if (isScoreRequestInFlight || scoreQueue.length === 0) {
            notifyScoreWaitersIfIdle();
            return;
        }
        var item = scoreQueue.shift();
        isScoreRequestInFlight = true;
        global.$.ajax({
            type: 'post',
            url: "/main/competition/display/scores?guid=" + encodeURIComponent(global.competition_guid) + "&team=" + item.teamKey + "&score=" + item.score,
            async: true,
            timeout: 10000,
            dataType: 'json',
            data: '',
            success: function (res) {
                var parsed = RD.state.parseApiResponse(res);
                if (!parsed || !parsed.ok) {
                    if (!hasPendingScoreForKey(item.teamKey)) {
                        rollbackScoreForKey(item.teamKey, item.prevScore);
                    }
                    RD.ui.notifyError("尝试更新分数时出错，服务器未能保存最新的分数，已恢复原分数。");
                } else {
                    committedScores[item.teamKey] = item.score;
                }
                isScoreRequestInFlight = false;
                flushScoreQueue();
            },
            error: function (xhr) {
                if (!hasPendingScoreForKey(item.teamKey)) {
                    rollbackScoreForKey(item.teamKey, item.prevScore);
                }
                if (RD.state && typeof RD.state.handleApiAuthFailure === 'function' && RD.state.handleApiAuthFailure(xhr)) {
                    scoreQueue = [];
                    isScoreRequestInFlight = false;
                    notifyScoreWaitersIfIdle();
                    return;
                }
                var parsed = RD.state.parseApiResponse(xhr);
                if (xhr && xhr.status === 409 && parsed && parsed.error === "competition isn't ongoing") {
                    scoreQueue.forEach(function (queued) {
                        rollbackScoreForKey(queued.teamKey, queued.prevScore);
                    });
                    scoreQueue = [];
                    if (RD.ui && typeof RD.ui.setReadOnlyPaused === 'function') {
                        RD.ui.setReadOnlyPaused(true);
                    }
                    RD.ui.notifyError("比赛已被暂停或结束，无法继续修改分数。");
                    isScoreRequestInFlight = false;
                    notifyScoreWaitersIfIdle();
                    return;
                }
                RD.ui.notifyError("尝试更新分数时出错，服务器未能保存最新的分数，已恢复原分数。请检查网络连接并重试。");
                isScoreRequestInFlight = false;
                flushScoreQueue();
            }
        });
    }

    function postScoreUpdate(Team, Score, prevScore) {
        var keys = global.team_keys || [];
        var teamKey = (Team >= 0 && Team < keys.length) ? keys[Team] : Team;
        if (!Object.prototype.hasOwnProperty.call(committedScores, teamKey)) {
            committedScores[teamKey] = (typeof prevScore === 'number') ? prevScore : Score;
        }
        scoreQueue.push({
            teamKey: teamKey,
            score: Score,
            prevScore: (typeof prevScore === 'number') ? prevScore : committedScores[teamKey]
        });
        flushScoreQueue();
    }

    function score_add_custom(Team, Value) {
        var doc = global.document;
        var scores = global.scores;
        if (scores[Team] == -1) return;

        var prevScore = scores[Team];
        if (scores[Team] + Value < 0) {
            Value = -scores[Team];
        } else if (scores[Team] + Value > 10000) {
            Value = 10000 - scores[Team];
        }

        scores[Team] += Value;
        doc.getElementById("teamscore" + Team).innerHTML = scores[Team];
        doc.getElementById('btn1' + Team).disabled = (scores[Team] >= 10000);
        doc.getElementById('btn2' + Team).disabled = (scores[Team] == 0);
        postScoreUpdate(Team, scores[Team], prevScore);
    }

    function score_add(Team) {
        score_add_custom(Team, 1);
    }

    function score_sub(Team) {
        if (global.scores[Team] > 0) {
            score_add_custom(Team, -1);
        }
    }

    function setteambuttons(Team) {
        var doc = global.document;
        var scores = global.scores;
        var state = RD.state && RD.state.DisplayState ? RD.state.DisplayState : {};
        if (!doc) return;
        if (state.isReadOnlyPaused) {
            doc.getElementById('btn1' + Team).disabled = true;
            doc.getElementById('btn2' + Team).disabled = true;
            if (doc.getElementById('btnEdit' + Team)) doc.getElementById('btnEdit' + Team).disabled = true;
            return;
        }

        if (scores[Team] == 0) {
            doc.getElementById('btn1' + Team).disabled = false;
            doc.getElementById('btn2' + Team).disabled = true;
        } else if (scores[Team] == -1) {
            doc.getElementById('btn1' + Team).disabled = true;
            doc.getElementById('btn2' + Team).disabled = true;
            doc.getElementById("teamscore" + Team).innerHTML = '-';
        } else {
            doc.getElementById('btn1' + Team).disabled = (scores[Team] >= 10000);
            doc.getElementById('btn2' + Team).disabled = false;
        }
    }

    function initTeamButtons() {
        var teams = global.Teams || [];
        var scores = global.scores || [];
        var keys = global.team_keys || [];
        committedScores = {};
        for (var i = 0; i < teams.length; i++) {
            var key = (i < keys.length) ? keys[i] : i;
            if (i < scores.length) {
                committedScores[key] = scores[i];
            }
            setteambuttons(i);
        }
    }

    function score_edit(Team) {
        var doc = global.document;
        var teams = global.Teams;
        var scores = global.scores;
        var currentScore = scores[Team];

        global.Swal.fire({
            titleText: teams[Team] + " 分数设置",
            html:
                '<div class="form-floating">' +
                '<input id="team-score" type="number" class="form-control" value="' + (currentScore == -1 ? 0 : currentScore) + '" min="0" ' + (currentScore == -1 ? 'disabled' : '') + '>' +
                '<label for="team-score">队伍分数</label>' +
                '</div>' +
                '<div class="form-check" style="text-align:left; margin-top: 10px">' +
                '<input type="checkbox" class="form-check-input" id="eliminated-toggle" ' + (currentScore == -1 ? 'checked' : '') + '>' +
                '<label class="form-check-label" for="eliminated-toggle">队伍已淘汰</label>' +
                '</div>',
            showCancelButton: true,
            confirmButtonText: '确定',
            cancelButtonText: '取消',
            preConfirm: function () {
                var scoreInput = doc.getElementById('team-score');
                var isEliminated = doc.getElementById('eliminated-toggle').checked;

                if (isEliminated) {
                    scoreInput.value = 0;
                    scoreInput.disabled = true;
                    return { score: -1, eliminated: true };
                }

                scoreInput.disabled = false;
                var raw = String(scoreInput.value || '').trim();
                if (!/^\d+$/.test(raw)) {
                    if (global.Swal && typeof global.Swal.showValidationMessage === 'function') {
                        global.Swal.showValidationMessage('请输入 0 到 10000 之间的非负整数分数；如需淘汰请勾选“队伍已淘汰”');
                    }
                    return false;
                }
                var score = Number(raw);
                if (!Number.isInteger(score) || score < 0 || score > 10000) {
                    if (global.Swal && typeof global.Swal.showValidationMessage === 'function') {
                        global.Swal.showValidationMessage('分数必须在 0 到 10000 之间');
                    }
                    return false;
                }
                return { score: score, eliminated: false };
            },
            willOpen: function () {
                var scoreInput = doc.getElementById('team-score');
                var toggle = doc.getElementById('eliminated-toggle');
                toggle.addEventListener('change', function () {
                    if (toggle.checked) {
                        scoreInput.value = 0;
                        scoreInput.disabled = true;
                    } else {
                        scoreInput.disabled = false;
                    }
                });
            }
        }).then(function (result) {
            if (result && result.isConfirmed) {
                var score = result.value.score;
                var eliminated = result.value.eliminated;
                var prevScore = scores[Team];
                scores[Team] = score;
                setteambuttons(Team);
                doc.getElementById("teamscore" + Team).innerHTML = eliminated ? '-' : score;
                postScoreUpdate(Team, scores[Team], prevScore);
            }
        });
    }

    function autoScoring_Correct() {
        var state = RD.state.DisplayState;
        if (!state.isConfirmPending) return;
        RD.ui.hideToast('confirmAns');
        state.isConfirmPending = false;

        if (state.IsAutoScoring == 0 || state.SelectedTeam == 0) return;

        score_add_custom(state.SelectedTeam - 1, state.autoAddValue);
        if (state.ResponderTimerMode == 0 && state.IsWinnerTakesAll == 1) {
            RD.flow.RoundDelay();
        }
        RD.sync.syncSession();
        RD.ui.showToast('correctAns');
    }

    function autoScoring_Incorrect() {
        var state = RD.state.DisplayState;
        if (!state.isConfirmPending) return;
        RD.ui.hideToast('confirmAns');
        state.isConfirmPending = false;

        if (state.IsAutoScoring == 0 || state.SelectedTeam == 0) return;

        score_add_custom(state.SelectedTeam - 1, -state.autoSubValue);
        RD.sync.syncSession();
        RD.ui.showToast('incorrectAns');
    }

    function reorderTeams(comparator) {
        var scores = global.scores || [];
        var teamKeys = global.team_keys || [];
        var earlyCounts = RD.state.DisplayState.EarlyWarningCount;
        var entries = [];

        for (var i = 0; i < scores.length; i++) {
            entries.push({
                index: i,
                score: scores[i],
                key: teamKeys[i],
                earlyWarningCount: i < earlyCounts.length ? earlyCounts[i] : 0
            });
        }

        entries.sort(comparator);

        var orderedIndices = [];
        for (var j = 0; j < entries.length; j++) {
            orderedIndices.push(entries[j].index);
        }
        if (RD.state.applyTeamPermutation(orderedIndices)) {
            RD.ui.refreshTeamTableDisplay();
        }
    }

    function sortTeamsByScoresDesc() {
        reorderTeams(function (a, b) {
            if (a.score === -1 && b.score !== -1) return 1;
            if (b.score === -1 && a.score !== -1) return -1;
            if (b.score !== a.score) {
                return b.score - a.score;
            }
            return a.key - b.key;
        });
    }

    function sortTeamsByKeyAsc() {
        reorderTeams(function (a, b) {
            if (a.key !== b.key) {
                return a.key - b.key;
            }
            if (a.score === -1 && b.score !== -1) return 1;
            if (b.score === -1 && a.score !== -1) return -1;
            return b.score - a.score;
        });
    }

    RD.scoring = {
        postScoreUpdate: postScoreUpdate,
        waitForPendingScores: waitForPendingScores,
        score_add_custom: score_add_custom,
        score_add: score_add,
        score_sub: score_sub,
        setteambuttons: setteambuttons,
        initTeamButtons: initTeamButtons,
        score_edit: score_edit,
        autoScoring_Correct: autoScoring_Correct,
        autoScoring_Incorrect: autoScoring_Incorrect,
        sortTeamsByScoresDesc: sortTeamsByScoresDesc,
        sortTeamsByKeyAsc: sortTeamsByKeyAsc
    };
})(window);
