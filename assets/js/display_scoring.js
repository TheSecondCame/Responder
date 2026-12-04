// display_scoring.js : 实时比分调整、自动计分与队伍排序

(function (global) {
    "use strict";

    var RD = global.ResponderDisplay = global.ResponderDisplay || {};

    function postScoreUpdate(Team, Score) {
        global.$.ajax({
            type: 'post',
            url: "/main/competition/display/scores?guid=" + encodeURIComponent(global.competition_guid) + "&team=" + global.team_keys[Team] + "&score=" + Score,
            async: true,
            dataType: 'json',
            data: '',
            success: function (res) {
                var parsed = RD.state.parseApiResponse(res);
                if (!parsed || !parsed.ok) {
                    RD.ui.notifyError("尝试更新分数时出错，服务器未能保存最新的分数。");
                }
            },
            error: function () {
                RD.ui.notifyError("尝试更新分数时出错，服务器未能保存最新的分数。请检查网络连接并重试。");
            }
        });
    }

    function score_add_custom(Team, Value) {
        var doc = global.document;
        var scores = global.scores;
        if (scores[Team] == -1) return;

        if (scores[Team] + Value < 0) {
            Value = -scores[Team];
        }

        scores[Team] += Value;
        doc.getElementById("teamscore" + Team).innerHTML = scores[Team];
        doc.getElementById('btn2' + Team).disabled = (scores[Team] == 0);
        postScoreUpdate(Team, scores[Team]);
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
        if (!doc) return;

        if (scores[Team] == 0) {
            doc.getElementById('btn1' + Team).disabled = false;
            doc.getElementById('btn2' + Team).disabled = true;
        } else if (scores[Team] == -1) {
            doc.getElementById('btn1' + Team).disabled = true;
            doc.getElementById('btn2' + Team).disabled = true;
            doc.getElementById("teamscore" + Team).innerHTML = '-';
        } else {
            doc.getElementById('btn1' + Team).disabled = false;
            doc.getElementById('btn2' + Team).disabled = false;
        }
    }

    function initTeamButtons() {
        var teams = global.Teams || [];
        for (var i = 0; i < teams.length; i++) {
            setteambuttons(i);
        }
    }

    function score_edit(Team) {
        var doc = global.document;
        var teams = global.Teams;
        var scores = global.scores;
        var currentScore = scores[Team];

        global.Swal.fire({
            title: teams[Team] + " 分数设置",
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
                var score = parseInt(scoreInput.value, 10);

                if (isEliminated) {
                    score = -1;
                    scoreInput.value = 0;
                    scoreInput.disabled = true;
                } else {
                    scoreInput.disabled = false;
                }
                return { score: score, eliminated: isEliminated };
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
                scores[Team] = score;
                setteambuttons(Team);
                doc.getElementById("teamscore" + Team).innerHTML = eliminated ? '-' : score;
                postScoreUpdate(Team, scores[Team]);
            }
        });
    }

    function autoScoring_Correct() {
        var state = RD.state.DisplayState;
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
