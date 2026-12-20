// display_flow.js : 抢答/轮答流转、键盘判定、题目设置、抽题与重显

(function (global) {
    "use strict";

    var RD = global.ResponderDisplay = global.ResponderDisplay || {};
    var activeProblemXhr = null;
    var activeComplexityXhr = null;

    function abortInFlightDrawRequests() {
        if (activeComplexityXhr && typeof activeComplexityXhr.abort === 'function') {
            activeComplexityXhr.abort();
        }
        activeComplexityXhr = null;
        if (activeProblemXhr && typeof activeProblemXhr.abort === 'function') {
            activeProblemXhr.abort();
        }
        activeProblemXhr = null;
    }

    function areAllTeamsEliminated() {
        var teams = global.Teams || [];
        var scores = global.scores || [];
        if (teams.length === 0) return true;
        for (var i = 0; i < teams.length; i++) {
            if (scores[i] != -1) {
                return false;
            }
        }
        return true;
    }

    function IsRoundFinished() {
        var state = RD.state.DisplayState;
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

    function RoundDelay() {
        var state = RD.state.DisplayState;
        var teams = global.Teams || [];
        if (state.IsRoundDelayed == 1) {
            return;
        }
        if (state.Round_Team > 1) {
            state.Round_Team--;
            state.Round_Team_Cnt--;
        } else {
            state.Round_Team = teams.length;
            state.Round_Count--;
        }
        state.IsRoundDelayed = 1;
    }

    function RoundFlow() {
        var doc = global.document;
        var state = RD.state.DisplayState;
        var teams = global.Teams || [];
        var scores = global.scores || [];

        if (state.IsRoundFlowRunning == 1) {
            state.flowEpoch = (state.flowEpoch || 0) + 1;
            RD.timer.Interval_Stop();
            RD.timer.Interval_setTime(state.timeBefore);
            if (state.RoundAnswering == 0 && !state.pendingUnsavedDraw) {
                RoundDelay();
            }
            RD.ui.setRoundControlsActive(false);
            state.IsRoundFlowRunning = 0;
            var saBtn = doc.getElementById('showanswer');
            if (saBtn && state.CurrentProblemID > 0 && state.IsShowAnswer == 0) {
                saBtn.disabled = false;
            }
            RD.sync.syncSession({ timer_action: 'stop' });
            return;
        }

        if (state.IsRoundDelayed == 0) {
            state.Team_Problems_Count = 0;
        }

        state.IsRoundFlowRunning = 1;
        state.SelectedTeam = 0;
        state.RoundAnswering = 0;
        state.IsRoundDelayed = 0;

        if (areAllTeamsEliminated()) {
            RD.ui.notifyError("所有队伍都被淘汰，无法开始轮答。");
            state.IsRoundFlowRunning = 0;
            return;
        }

        if (IsRoundFinished()) {
            state.Round_Count++;
            state.Round_Team = 1;
            state.Round_Team_Cnt = 1;
        } else {
            state.Round_Team++;
            state.Round_Team_Cnt++;
        }
        while (state.Round_Team <= teams.length && scores[state.Round_Team - 1] == -1) {
            state.Round_Team++;
        }

        state.SelectedTeam = state.Round_Team;
        doc.getElementById('NowInfo').textContent = teams[state.SelectedTeam - 1];
        if (state.IsWinnerTakesAll == 0) {
            doc.getElementById('RoundInfo').innerHTML = "第" + state.Round_Count + "轮，第" + state.Round_Team_Cnt + "位次";
        } else {
            doc.getElementById('RoundInfo').innerHTML = "第" + state.Round_Team_Cnt + "位次，第" + (state.Team_Problems_Count + 1) + "题";
        }
        RD.ui.updateDisplayVisualState();
        RD.ui.hideAllScoringToasts();
        RD.ui.setRoundControlsActive(true);

        if (state.timeBefore != 0) {
            var showAnsBtn = doc.getElementById('showanswer');
            if (showAnsBtn) showAnsBtn.disabled = true;
            state.IntervalMode = 2;
            RD.timer.Interval_setTime(state.timeBefore);
            RD.timer.Interval_Start();
        } else {
            Problem(state.DefaultType);
        }
    }

    function buttonSwitchRoundFlow() {
        if (RD.state.DisplayState.IsRoundFlowRunning == 1) {
            RoundFlow();
        } else {
            buttonNextProblem();
        }
    }

    function ResponderFlow() {
        var doc = global.document;
        var state = RD.state.DisplayState;
        state.EarlyResponding = 0;

        if (state.IsResponderFlowRunning == 1) {
            state.flowEpoch = (state.flowEpoch || 0) + 1;
            abortInFlightDrawRequests();
            if (state.Responding == 1) {
                SwitchResponder();
                RD.timer.Interval_setTime(state.timeBefore);
                state.SelectedTeam = 0;
            } else {
                RD.timer.Interval_Stop();
                RD.ui.setResponderControlsActive(false);
            }
            stopAutoNextInfoTimer();
            state.IsResponderFlowRunning = 0;
            RD.ui.updateDisplayVisualState();
            RD.sync.syncSession({ timer_action: 'stop' });
            return;
        }

        state.SelectedTeam = 0;
        state.IsResponderFlowRunning = 1;
        if (state.timeBefore != 0) {
            doc.getElementById('NowInfo').innerHTML = "等待开始";
            state.IntervalMode = 1;
            RD.timer.Interval_setTime(state.timeBefore);
            state.EarlyResponding = 1;
            startAutoNextInfoForCurrentProblem({ skipSync: true });
            RD.timer.Interval_Start();
            RD.ui.setResponderControlsActive(true);
        } else {
            SwitchResponder();
        }
        RD.ui.updateDisplayVisualState();
    }

    function SwitchResponder() {
        var doc = global.document;
        var state = RD.state.DisplayState;
        state.SelectedTeam = 0;
        state.EarlyResponding = 0;

        if (state.Responding == 1) {
            doc.getElementById('NowInfo').innerHTML = "等待开始";
            RD.ui.setResponderControlsActive(false);
            state.Responding = 0;
            stopAutoNextInfoTimer();
            if (state.IsStarted == 1 || state.IntervalMode == 3) {
                RD.timer.clearCountdownState();
            }
            RD.ui.updateDisplayVisualState();
            RD.sync.syncSession({ timer_action: 'stop' });
            return;
        }

        doc.getElementById('NowInfo').innerHTML = "抢答中...";
        RD.ui.setResponderControlsActive(true);
        state.Responding = 1;
        startAutoNextInfoForCurrentProblem({ skipSync: true, keepRunningTimer: true });

        var respWindow = Math.max(0, parseInt(state.timeResponding, 10) || 0);
        if (respWindow > 0) {
            RD.timer.clearCountdownState();
            state.IntervalMode = 3;
            RD.timer.Interval_setTime(respWindow);
            RD.timer.Interval_Start();
            return;
        }

        RD.ui.updateDisplayVisualState();
        RD.sync.syncSession({ timer_action: 'stop' });
    }

    function findTeamByKeyCode(keynum) {
        var teams = global.Teams || [];
        var keys = global.team_keys || [];
        if (keynum < 65 || keynum > 64 + teams.length) {
            return 0;
        }
        var matched = 0;
        for (var i = 0; i < teams.length; i++) {
            if (keynum - 65 == keys[i]) {
                matched = i + 1;
            }
        }
        return matched;
    }

    function shouldIgnoreKeyEvent(evt) {
        if (!evt) return false;
        if (evt.ctrlKey || evt.altKey || evt.metaKey) return true;
        if (RD.ui && typeof RD.ui.isMediaLightboxOpen === 'function' && RD.ui.isMediaLightboxOpen()) {
            return true;
        }
        var doc = global.document;
        var target = evt.target || (doc && doc.activeElement) || null;
        var keynumForIgnore = evt ? (evt.keyCode || evt.which || 0) : 0;
        var isTeamBuzzerKey = (keynumForIgnore > 0 && findTeamByKeyCode(keynumForIgnore) > 0);
        if (target && target.tagName) {
            var tag = String(target.tagName).toUpperCase();
            var inAudioBar = (typeof target.closest === 'function' && !!target.closest('.quiz-audio-bar'));
            var isAudioSeekRange = (tag === 'INPUT' && inAudioBar && String(target.type || '').toLowerCase() === 'range');
            if ((tag === 'INPUT' && !(isAudioSeekRange && isTeamBuzzerKey)) || tag === 'TEXTAREA' || tag === 'SELECT' || tag === 'AUDIO' || target.isContentEditable) {
                return true;
            }
        }
        if (target && typeof target.closest === 'function' && target.closest('.quiz-audio-bar')) {
            if (!isTeamBuzzerKey) {
                return true;
            }
        }
        if (global.Swal && typeof global.Swal.isVisible === 'function' && global.Swal.isVisible()) {
            return true;
        }
        if (doc && typeof doc.querySelector === 'function') {
            var openSwal = doc.querySelector('.swal2-container');
            var openModal = doc.querySelector('.modal.show');
            if ((openSwal && openSwal !== doc.documentElement) || (openModal && openModal !== doc.documentElement)) {
                return true;
            }
        }
        return false;
    }

    async function handleKeyDown(e) {
        var doc = global.document;
        var state = RD.state.DisplayState;
        var teams = global.Teams || [];
        var scores = global.scores || [];
        var evt = e || global.event;
        var keynum = evt ? (evt.keyCode || evt.which || 0) : 0;
        if (RD.ui && typeof RD.ui.isMediaLightboxOpen === 'function' && RD.ui.isMediaLightboxOpen()) {
            if (keynum === 27 || (evt && evt.key === 'Escape')) {
                RD.ui.closeMediaLightbox();
            }
            return;
        }
        if (shouldIgnoreKeyEvent(evt)) return;

        if (state.IsEarlyResponderWarning == 1 && state.IsAutoScoring == 1
            && state.IsResponderFlowRunning == 1 && state.EarlyResponding == 1) {
            var earlyTeam = findTeamByKeyCode(keynum);
            if (earlyTeam == 0 || scores[earlyTeam - 1] == -1) return;

            ResponderFlow();
            state.EarlyWarningCount[earlyTeam - 1]++;

            var triggerCount = state.EarlyResponderWarningTriggerCount;
            var subValue = state.EarlyResponderWarningSubValue;
            var warningInfo = "队伍 " + teams[earlyTeam - 1] + " 提早抢答 "
                + state.EarlyWarningCount[earlyTeam - 1]
                + (triggerCount == 0 || subValue == 0 ? "" : "/" + triggerCount) + " 次。";

            if (triggerCount != 0 && subValue != 0) {
                if (state.EarlyWarningCount[earlyTeam - 1] >= triggerCount) {
                    state.EarlyWarningCount[earlyTeam - 1] %= triggerCount;
                    warningInfo += "已自动扣除 " + subValue + " 分。";
                    RD.scoring.score_add_custom(earlyTeam - 1, -subValue);
                } else {
                    warningInfo += "请不要提早抢答，否则将扣分处理。";
                }
            }
            RD.sync.syncSession();
            await RD.ui.showAutoCloseWarningSwal(warningInfo, "提早抢答警告");
            if (!state.isEndingCompetition
                && state.IsAutoScoring == 1
                && state.ResponderTimerMode == 1
                && state.IsResponderFlowRunning == 0
                && state.IsStarted == 0
                && state.IsPaused == 0) {
                ResponderFlow();
            }
            return;
        }

        if (state.Responding == 0) return;

        state.SelectedTeam = findTeamByKeyCode(keynum);
        if (state.SelectedTeam == 0) return;

        if (scores[state.SelectedTeam - 1] == -1) {
            state.SelectedTeam = 0;
            return;
        }

        state.Responding = 0;
        stopAutoNextInfoTimer();
        doc.getElementById('NowInfo').textContent = teams[state.SelectedTeam - 1];
        RD.ui.updateDisplayVisualState();
        RD.ui.playRing();

        if (state.timeAfter != 0) {
            RD.timer.clearCountdownState();
            state.IntervalMode = 0;
            RD.timer.Interval_setTime(state.timeAfter);
            RD.timer.Interval_Start();
        } else {
            if (state.IsStarted == 1 || state.IntervalMode == 3) {
                RD.timer.clearCountdownState();
                RD.timer.Interval_setTime(state.timeBefore);
            }
            RD.ui.setResponderControlsActive(false);
            state.IsResponderFlowRunning = 0;
            RD.sync.syncSession({ timer_action: 'stop' });
        }
    }

    function buttonSwitchTimerMode() {
        var state = RD.state.DisplayState;
        var teams = global.Teams || [];
        function proceedModeSwitch() {
            if (state.IsAutoScoring == 1 && state.ResponderTimerMode == 0
                && (state.IsRoundFlowRunning == 1 || IsRoundFinished() == false)) {
                global.Swal.fire({
                    title: "切换到抢答模式",
                    text: "本轮轮答还未结束，切换至抢答将强制结束本轮轮答，是否继续？",
                    icon: "warning",
                    showCancelButton: true,
                    confirmButtonText: "确定",
                    cancelButtonText: "取消"
                }).then(function (switchMode) {
                    if (switchMode && switchMode.isConfirmed) {
                        if (state.IsRoundFlowRunning == 1) {
                            RoundFlow();
                        }
                        state.Round_Team = teams.length;
                        SwitchTimerMode(!state.ResponderTimerMode);
                        RD.sync.syncSession({ timer_action: 'stop' });
                    }
                });
                return;
            }

            SwitchTimerMode(!state.ResponderTimerMode);
            RD.sync.syncSession({ timer_action: 'stop' });
        }

        if (state.isConfirmPending) {
            global.Swal.fire({
                title: "存在待确认计分",
                text: "当前题目尚未完成加减分确认，切换模式将放弃待确认判定，是否继续？",
                icon: "warning",
                showCancelButton: true,
                confirmButtonText: "继续切换",
                cancelButtonText: "取消"
            }).then(function (confirmSwitch) {
                if (confirmSwitch && confirmSwitch.isConfirmed) {
                    state.isConfirmPending = false;
                    RD.ui.hideAllScoringToasts();
                    proceedModeSwitch();
                }
            });
            return;
        }
        proceedModeSwitch();
    }

    function SwitchTimerMode(ID) {
        var doc = global.document;
        var state = RD.state.DisplayState;
        state.flowEpoch = (state.flowEpoch || 0) + 1;
        abortInFlightDrawRequests();
        state.SelectedTeam = 0;
        state.pendingUnsavedDraw = null;
        state.isConfirmPending = false;
        RD.ui.hideAllScoringToasts();

        if (ID == 0) {
            if (state.IsResponderFlowRunning == 1) ResponderFlow();
            doc.getElementById('NowInfo').innerHTML = "等待开始";

            if (state.IsAutoScoring == 1) {
                RD.ui.applyModeLayout('round');
                doc.getElementById('RoundInfo').innerHTML = "切换下一题以自动开始轮答";
                state.IsRoundDelayed = 1;
                state.Team_Problems_Count = 0;

                if (state.IsWinnerTakesAll == 1) {
                    RD.scoring.sortTeamsByScoresDesc();
                } else {
                    RD.scoring.sortTeamsByKeyAsc();
                }
            } else {
                state.IsRoundDelayed = 0;
                state.Team_Problems_Count = 0;
                RD.ui.applyModeLayout('timer');
                RD.timer.Interval_setTime(state.defaultTime);
                RD.scoring.sortTeamsByKeyAsc();
            }
        } else {
            state.IsRoundDelayed = 0;
            state.Team_Problems_Count = 0;
            RD.timer.Interval_Stop();
            if (state.IsRoundFlowRunning == 1) RoundFlow();
            doc.getElementById('NowInfo').innerHTML = "等待开始";
            RD.ui.applyModeLayout('responder');
            RD.timer.Interval_setTime(state.timeBefore);
            RD.scoring.sortTeamsByKeyAsc();
        }
        state.ResponderTimerMode = state.ResponderTimerMode ? 0 : 1;
        RD.ui.updateDisplayVisualState();
    }

    function isRoundSettingsLocked() {
        var state = RD.state.DisplayState;
        return state.IsAutoScoring == 1 && state.ResponderTimerMode == 0
            && (state.IsRoundFlowRunning == 1 || !IsRoundFinished());
    }

    function buildSetResponderHtml() {
        var state = RD.state.DisplayState;
        var roundLocked = isRoundSettingsLocked();
        var autoOn = state.IsAutoScoring == 1;
        var earlyOn = autoOn && state.IsEarlyResponderWarning == 1;

        return '<div class="container-fluid text-start"><div class="row g-3">' +
            '<div class="col-12 col-md-6 border-end">' +
            '<div class="mb-3"><label class="form-label fw-semibold">抢答/轮答前倒计时</label>' +
            '<div class="input-group"><input id="swal-time-before" type="number" class="form-control" min="0" step="1" placeholder="填0则无该倒计时" value="' + state.timeBefore + '">' +
            '<span class="input-group-text">秒</span></div></div>' +
            '<div class="mb-3"><label class="form-label fw-semibold">可抢答倒计时</label>' +
            '<div class="input-group"><input id="swal-time-responding" type="number" class="form-control" min="0" step="1" placeholder="填0则不限时" value="' + state.timeResponding + '">' +
            '<span class="input-group-text">秒</span></div></div>' +
            '<div class="mb-2"><label class="form-label fw-semibold">抢答/轮答后答题时间</label>' +
            '<div class="input-group"><input id="swal-time-after" type="number" class="form-control" min="0" step="1" placeholder="填0则无该倒计时" value="' + state.timeAfter + '">' +
            '<span class="input-group-text">秒</span></div></div>' +
            '<div class="form-check form-switch mb-3">' +
            '<input class="form-check-input" type="checkbox" id="swal-early-responder-warning" ' + (state.IsEarlyResponderWarning == 1 ? 'checked' : '') + ' ' + (autoOn ? '' : 'disabled') + '>' +
            '<label class="form-check-label fw-semibold" for="swal-early-responder-warning">提早抢答时警告</label></div>' +
            '<div class="mb-3"><label class="form-label fw-semibold">触发自动扣分警告次数</label>' +
            '<div class="input-group"><input id="swal-early-responder-warning-count" type="number" class="form-control" min="0" step="1" placeholder="填0则不自动扣分" value="' + state.EarlyResponderWarningTriggerCount + '" ' + (earlyOn ? '' : 'disabled') + '>' +
            '<span class="input-group-text">次</span></div></div>' +
            '<div class="mb-2"><label class="form-label fw-semibold">提早抢答扣分分值</label>' +
            '<div class="input-group"><input id="swal-early-responder-warning-sub" type="number" class="form-control" min="0" step="1" placeholder="填0则不自动扣分" value="' + state.EarlyResponderWarningSubValue + '" ' + (earlyOn ? '' : 'disabled') + '>' +
            '<span class="input-group-text">分</span></div></div>' +
            '</div>' +
            '<div class="col-12 col-md-6 ps-md-3">' +
            '<div class="form-check form-switch mb-3">' +
            '<input class="form-check-input" type="checkbox" id="swal-auto-scoring" ' + (autoOn ? 'checked' : '') + '>' +
            '<label class="form-check-label fw-semibold" for="swal-auto-scoring">开启自动计分</label></div>' +
            '<div class="form-check form-switch mb-3">' +
            '<input class="form-check-input" type="checkbox" id="swal-auto-complexity" ' + (state.IsAutoComplexity == 1 ? 'checked' : '') + ' ' + (roundLocked ? 'disabled' : '') + '>' +
            '<label class="form-check-label fw-semibold" for="swal-auto-complexity">同一轮轮答分配相同难度的题目</label></div>' +
            '<div class="form-check form-switch mb-3">' +
            '<input class="form-check-input" type="checkbox" id="swal-winner-takes-all" ' + (state.IsWinnerTakesAll == 1 ? 'checked' : '') + ' ' + (roundLocked ? 'disabled' : '') + '>' +
            '<label class="form-check-label fw-semibold" for="swal-winner-takes-all">轮答使用赢者通吃模式</label></div>' +
            '<div class="mb-3"><label class="form-label fw-semibold">自动加分分值</label>' +
            '<div class="input-group"><input id="swal-auto-add" type="number" class="form-control" min="0" step="1" value="' + state.autoAddValue + '">' +
            '<span class="input-group-text">分</span></div></div>' +
            '<div class="mb-2"><label class="form-label fw-semibold">自动扣分分值</label>' +
            '<div class="input-group"><input id="swal-auto-sub" type="number" class="form-control" min="0" step="1" value="' + state.autoSubValue + '">' +
            '<span class="input-group-text">分</span></div></div>' +
            '</div></div></div>';
    }

    function wireSetResponderDialog() {
        var doc = global.document;
        var autoScoringToggle = doc.getElementById('swal-auto-scoring');
        var earlyWarningToggle = doc.getElementById('swal-early-responder-warning');
        var autoComplexityToggle = doc.getElementById('swal-auto-complexity');
        var winnerTakesAllToggle = doc.getElementById('swal-winner-takes-all');
        var autoAddInput = doc.getElementById('swal-auto-add');
        var autoSubInput = doc.getElementById('swal-auto-sub');
        var earlyCountInput = doc.getElementById('swal-early-responder-warning-count');
        var earlySubInput = doc.getElementById('swal-early-responder-warning-sub');
        var roundLocked = isRoundSettingsLocked();

        function syncEarlyInputs() {
            var autoScoringDisabled = !autoScoringToggle.checked;
            var earlyWarningEnabled = autoScoringToggle.checked && earlyWarningToggle.checked;
            earlyWarningToggle.disabled = autoScoringDisabled;
            earlyCountInput.disabled = !earlyWarningEnabled;
            earlySubInput.disabled = !earlyWarningEnabled;
        }

        function syncAutoScoringInputs() {
            var disabled = !autoScoringToggle.checked;
            autoComplexityToggle.disabled = disabled || roundLocked;
            winnerTakesAllToggle.disabled = disabled || roundLocked;
            autoAddInput.disabled = disabled;
            autoSubInput.disabled = disabled;
            syncEarlyInputs();
        }

        autoScoringToggle.addEventListener('change', syncAutoScoringInputs);
        earlyWarningToggle.addEventListener('change', syncEarlyInputs);
        syncAutoScoringInputs();
    }

    function parseStrictNonNegativeInt(raw) {
        var s = String(raw == null ? '' : raw).trim();
        if (!/^\d+$/.test(s)) return null;
        var n = Number(s);
        return Number.isInteger(n) ? n : null;
    }

    function validateSetResponderForm() {
        var doc = global.document;
        var beforeRaw = doc.getElementById('swal-time-before').value;
        var respondingRaw = doc.getElementById('swal-time-responding').value;
        var afterRaw = doc.getElementById('swal-time-after').value;
        var autoScoringEnabled = doc.getElementById('swal-auto-scoring').checked;
        var earlyWarningEnabled = doc.getElementById('swal-early-responder-warning').checked;
        var autoComplexityEnabled = doc.getElementById('swal-auto-complexity').checked;
        var winnerTakesAllEnabled = doc.getElementById('swal-winner-takes-all').checked;
        var addRaw = doc.getElementById('swal-auto-add').value;
        var subRaw = doc.getElementById('swal-auto-sub').value;
        var earlyCountRaw = doc.getElementById('swal-early-responder-warning-count').value;
        var earlySubRaw = doc.getElementById('swal-early-responder-warning-sub').value;

        var before = parseStrictNonNegativeInt(beforeRaw);
        var respondingTime = parseStrictNonNegativeInt(respondingRaw);
        var after = parseStrictNonNegativeInt(afterRaw);
        var addValue = parseStrictNonNegativeInt(addRaw);
        var subValue = parseStrictNonNegativeInt(subRaw);
        var earlyCount = parseStrictNonNegativeInt(earlyCountRaw);
        var earlySubValue = parseStrictNonNegativeInt(earlySubRaw);

        if (before === null || before > 3600) {
            global.Swal.showValidationMessage('请输入 0~3600 之间的整数“抢答/轮答前倒计时”');
            return false;
        }
        if (respondingTime === null || respondingTime > 3600) {
            global.Swal.showValidationMessage('请输入 0~3600 之间的整数“可抢答倒计时”');
            return false;
        }
        if (after === null || after > 86400) {
            global.Swal.showValidationMessage('请输入 0~86400 之间的整数“抢答/轮答后答题时间”');
            return false;
        }
        if (autoScoringEnabled && (addValue === null || addValue > 10000)) {
            global.Swal.showValidationMessage('请输入 0~10000 之间的整数“自动加分分值”');
            return false;
        }
        if (autoScoringEnabled && (subValue === null || subValue > 10000)) {
            global.Swal.showValidationMessage('请输入 0~10000 之间的整数“自动扣分分值”');
            return false;
        }
        if (autoScoringEnabled && earlyWarningEnabled && (earlyCount === null || earlyCount > 100)) {
            global.Swal.showValidationMessage('请输入 0~100 之间的整数“触发自动扣分抢答次数”');
            return false;
        }
        if (autoScoringEnabled && earlyWarningEnabled && (earlySubValue === null || earlySubValue > 10000)) {
            global.Swal.showValidationMessage('请输入 0~10000 之间的整数“提早抢答扣分分值”');
            return false;
        }

        return {
            before: before,
            respondingTime: respondingTime,
            after: after,
            autoScoring: autoScoringEnabled ? 1 : 0,
            earlyResponderWarning: earlyWarningEnabled && autoScoringEnabled ? 1 : 0,
            autoComplexity: autoComplexityEnabled ? 1 : 0,
            winnerTakesAll: winnerTakesAllEnabled ? 1 : 0,
            addValue: addValue !== null ? addValue : 0,
            subValue: subValue !== null ? subValue : 0,
            earlyResponderWarningCount: earlyCount !== null ? earlyCount : 0,
            earlyResponderWarningSubValue: earlySubValue !== null ? earlySubValue : 0
        };
    }

    function applyResponderSettings(values) {
        var state = RD.state.DisplayState;
        var teams = global.Teams || [];
        var roundLocked = isRoundSettingsLocked();

        if (state.isConfirmPending) {
            RD.ui.notifyError("请先点击“是”或“否”完成当前题目的自动计分确认，再修改设置。");
            return;
        }

        if (state.IsAutoScoring != values.autoScoring
            && state.IsAutoScoring == 1 && state.ResponderTimerMode == 0
            && (state.IsRoundFlowRunning == 1 || IsRoundFinished() == false)) {
            global.Swal.fire({
                title: '切换自动计分设置',
                text: '本轮轮答还未结束，关闭自动计分将强制结束本轮轮答，是否继续？',
                icon: 'warning',
                showCancelButton: true,
                confirmButtonText: '确定',
                cancelButtonText: '取消'
            }).then(function (switchAutoScoring) {
                if (!switchAutoScoring || !switchAutoScoring.isConfirmed) {
                    return;
                }
                if (state.IsRoundFlowRunning == 1) {
                    RoundFlow();
                }
                state.Round_Team = teams.length;

                state.timeBefore = values.before;
                state.timeResponding = values.respondingTime;
                state.timeAfter = values.after;
                state.IsAutoScoring = values.autoScoring;
                state.IsEarlyResponderWarning = values.earlyResponderWarning;
                state.IsAutoComplexity = values.autoComplexity;
                state.IsWinnerTakesAll = values.winnerTakesAll;

                if (state.IsAutoScoring == 1) {
                    state.autoAddValue = values.addValue;
                    state.autoSubValue = values.subValue;
                    state.EarlyResponderWarningTriggerCount = values.earlyResponderWarningCount;
                    state.EarlyResponderWarningSubValue = values.earlyResponderWarningSubValue;
                }
                SwitchTimerMode(state.ResponderTimerMode);
                state.ResponderTimerMode = state.ResponderTimerMode ? 0 : 1;
                RD.ui.hideAllScoringToasts();
                RD.ui.showToast('manualScoringHint');
                RD.sync.syncSession({ timer_action: 'stop' });
            });
            return;
        }

        state.timeBefore = values.before;
        state.timeResponding = values.respondingTime;
        state.timeAfter = values.after;
        state.IsEarlyResponderWarning = values.earlyResponderWarning;
        if (!roundLocked) {
            state.IsAutoComplexity = values.autoComplexity;
            state.IsWinnerTakesAll = values.winnerTakesAll;
        }

        if (state.ResponderTimerMode == 0 && !roundLocked) {
            if (state.IsWinnerTakesAll == 1) {
                RD.scoring.sortTeamsByScoresDesc();
            } else {
                RD.scoring.sortTeamsByKeyAsc();
            }
        }

        if (state.IsAutoScoring != values.autoScoring) {
            state.IsAutoScoring = values.autoScoring;
            SwitchTimerMode(state.ResponderTimerMode);
            state.ResponderTimerMode = state.ResponderTimerMode ? 0 : 1;
            RD.ui.hideToast('confirmAns');
            RD.ui.hideToast('correctAns');
            RD.ui.hideToast('incorrectAns');
            if (state.IsAutoScoring == 0) {
                RD.ui.hideToast('autoScoringHint');
                RD.ui.showToast('manualScoringHint');
            } else {
                RD.ui.hideToast('manualScoringHint');
                RD.ui.showToast('autoScoringHint');
            }
        }
        if (state.IsAutoScoring == 1) {
            state.autoAddValue = values.addValue;
            state.autoSubValue = values.subValue;
            state.EarlyResponderWarningTriggerCount = values.earlyResponderWarningCount;
            state.EarlyResponderWarningSubValue = values.earlyResponderWarningSubValue;
        }
        if (state.IsStarted == 0 && state.IsResponderFlowRunning == 0 && state.IsRoundFlowRunning == 0) {
            var isTimerMode = (state.IsAutoScoring == 0 && state.ResponderTimerMode == 0);
            RD.timer.Interval_setTime(isTimerMode ? state.defaultTime : state.timeBefore);
        }
        RD.sync.syncSession();
    }

    function SetResponder() {
        global.Swal.fire({
            title: '抢答/轮答设置',
            html: buildSetResponderHtml(),
            focusConfirm: false,
            showCancelButton: true,
            confirmButtonText: '确定',
            cancelButtonText: '取消',
            didOpen: wireSetResponderDialog,
            preConfirm: validateSetResponderForm
        }).then(function (result) {
            if (result && result.isConfirmed && result.value) {
                applyResponderSettings(result.value);
            }
        });
    }

    function applyRenderedProblem(html, type, opts) {
        var doc = global.document;
        var state = RD.state.DisplayState;
        opts = opts || {};

        var area = doc.getElementById('dymproblemarea');
        if (RD.ui && typeof RD.ui.closeMediaLightbox === 'function') {
            RD.ui.closeMediaLightbox();
        }
        if (RD.ui && typeof RD.ui.stopStemAudio === 'function') {
            RD.ui.stopStemAudio({ clearSrc: true });
        }
        area.style.display = "none";
        area.innerHTML = html;
        if (!area.__rdMediaZoomBound && typeof area.addEventListener === 'function') {
            area.__rdMediaZoomBound = true;
            area.addEventListener('click', function (ev) {
                var target = ev && ev.target;
                if (!target) return;
                var cls = String(target.className || '');
                if (cls.indexOf('js-media-zoom') >= 0 && target.src && RD.ui && typeof RD.ui.openMediaLightbox === 'function') {
                    RD.ui.openMediaLightbox(target.src, target.alt || '放大图片');
                }
            });
        }

        var meta = doc.getElementById('problemMeta');
        if (meta) {
            var metaType = parseInt(meta.getAttribute('data-type'), 10);
            var metaId = parseInt(meta.getAttribute('data-id'), 10);
            if ((type === undefined || type === null || type < 0) && !isNaN(metaType)) {
                type = metaType;
            }
            if (!isNaN(metaType) && metaType >= 0 && metaType <= 2) {
                state.LastProblemType = metaType;
            }
            if (!isNaN(metaId) && metaId > 0) {
                state.LastProblemID = metaId;
                state.CurrentProblemID = metaId;
            }
        }
        if (type !== undefined && type !== null && type >= 0 && type <= 2) {
            state.CurrentProblemType = type;
            state.LastProblemType = type;
        }
        RD.ui.updateReshowButton();

        var showAnswer = !!opts.showAnswer;
        state.IsShowAnswer = showAnswer ? 1 : 0;
        state.IsDiscarded = opts.discarded ? 1 : 0;
        doc.getElementById('ansarea').style.display = showAnswer ? "block" : "none";
        doc.getElementById('showanswer').disabled = showAnswer;

        if (typeof opts.problemNumber === 'number') {
            state.ProblemID = opts.problemNumber;
        }
        var titleBadge = doc.getElementById('problemtitle');
        titleBadge.innerHTML = "第" + state.ProblemID + "题";
        titleBadge.style.display = "inline-block";

        var slotDisplay = (state.CurrentProblemType != 0) ? "none" : "block";
        doc.getElementById('d1area').style.display = slotDisplay;
        doc.getElementById('d2area').style.display = slotDisplay;
        doc.getElementById('d3area').style.display = slotDisplay;
        doc.getElementById('d4area').style.display = slotDisplay;

        if (state.CurrentProblemType != 2) {
            doc.getElementById('ta').innerHTML = "A.";
            doc.getElementById('tb').innerHTML = "B.";
            doc.getElementById('tc').innerHTML = "C.";
            doc.getElementById('td').innerHTML = "D.";
            doc.getElementById('nextinfo').disabled = true;
        } else {
            doc.getElementById('ta').innerHTML = "信息 1";
            doc.getElementById('tb').innerHTML = "信息 2";
            doc.getElementById('tc').innerHTML = "信息 3";
            doc.getElementById('td').innerHTML = "信息 4";

            var restoredInfoId = (typeof opts.infoId === 'number') ? Math.max(0, Math.min(4, opts.infoId)) : 0;
            if (showAnswer) {
                restoredInfoId = 4;
            }
            state.InfoID = restoredInfoId;
            for (var k = 1; k <= restoredInfoId; k++) {
                doc.getElementById('d' + k + 'area').style.display = "block";
            }
            doc.getElementById('nextinfo').disabled = (state.InfoID >= 4 || showAnswer);
        }

        area.style.display = "block";
        doc.getElementById('waitingarea').style.display = "none";
        doc.getElementById('problemarea').style.display = "block";

        if (RD.ui && typeof RD.ui.initStemAudioForProblem === 'function') {
            RD.ui.initStemAudioForProblem({ autoPlay: !!opts.autoPlay && !showAnswer });
        }
    }

    function completeDrawnProblemPresentation(res, type, flowOptions) {
        var doc = global.document;
        var state = RD.state.DisplayState;
        var teams = global.Teams || [];
        flowOptions = flowOptions || {};

        if (flowOptions.roundFlowActive && state.IsAutoScoring == 1 && state.ResponderTimerMode == 0 && state.IsRoundFlowRunning == 0) {
            state.IsRoundFlowRunning = 1;
            RD.ui.setRoundControlsActive(true);
            if (state.SelectedTeam > 0 && state.SelectedTeam <= teams.length) {
                doc.getElementById('NowInfo').textContent = teams[state.SelectedTeam - 1];
            }
        }

        if (state.IsAutoScoring == 0 || state.IsRoundFlowRunning == 0) {
            RD.timer.resetResponderAndTimer();
        }
        RD.ui.hideAllScoringToasts();

        if (state.IsAutoScoring == 1 && state.IsRoundFlowRunning == 1 && state.IsWinnerTakesAll == 1) {
            state.Team_Problems_Count++;
        }

        state.isConfirmPending = false;
        applyRenderedProblem(res, type, {
            problemNumber: state.ProblemID + 1,
            infoId: 0,
            showAnswer: false,
            discarded: false,
            autoPlay: true
        });

        if (state.IsAutoScoring == 1) {
            if (state.ResponderTimerMode == 1) {
                ResponderFlow();
            } else {
                if (state.IsRoundFlowRunning == 0) return;
                state.RoundAnswering = 1;
                startAutoNextInfoForCurrentProblem({ skipSync: true });
                if (state.timeAfter != 0) {
                    state.IntervalMode = 0;
                    RD.timer.Interval_setTime(state.timeAfter);
                    RD.timer.Interval_Start();
                } else {
                    stopAutoNextInfoTimer();
                    RD.ui.setRoundControlsActive(false);
                    state.IsRoundFlowRunning = 0;
                    RD.sync.syncSession({ timer_action: 'stop' });
                }
            }
        } else {
            startAutoNextInfoForCurrentProblem({ skipSync: true });
            RD.sync.syncSession();
        }
    }

    function reshowLastProblem() {
        var doc = global.document;
        var state = RD.state.DisplayState;
        if (state.isDrawing || state.isReadOnlyPaused) {
            return;
        }
        var reshowEpoch = state.flowEpoch || 0;
        state.isDrawing = true;
        if (RD.ui && typeof RD.ui.setDrawControlsBusy === 'function') {
            RD.ui.setDrawControlsBusy(true);
        }
        function finishReshowLock() {
            state.isDrawing = false;
            if (RD.ui && typeof RD.ui.setDrawControlsBusy === 'function') {
                RD.ui.setDrawControlsBusy(false);
            }
        }

        var query = "/main/competition/display/problem?guid=" + encodeURIComponent(global.competition_guid) + "&reshow=1";
        if (state.LastProblemType >= 0 && state.LastProblemID > 0) {
            query += "&type=" + state.LastProblemType + "&id=" + state.LastProblemID;
        }
        function handleReshowError(rawOrXhr) {
            var parsed = RD.state.parseApiResponse(rawOrXhr);
            if (rawOrXhr && rawOrXhr.status === 409 && parsed && parsed.error === "competition isn't ongoing") {
                if (RD.ui && typeof RD.ui.setReadOnlyPaused === 'function') {
                    RD.ui.setReadOnlyPaused(true);
                }
                RD.ui.notifyError("比赛已被暂停或结束，无法操作题目。");
                return;
            }
            if (RD.state.parseSessionSaveFailure(rawOrXhr)) {
                RD.ui.notifyError("会话快照保存失败，请检查磁盘或权限后再次点击「重新显示上一题」重试（不会消耗新题）。");
            } else {
                RD.ui.notifyError("没有可重新显示的上一题。");
            }
        }

        activeProblemXhr = global.$.ajax({
            type: 'post',
            url: query,
            async: true,
            timeout: 10000,
            dataType: 'json',
            data: '',
            success: function (res) {
                activeProblemXhr = null;
                finishReshowLock();
                if (state.isEndingCompetition || (state.flowEpoch || 0) !== reshowEpoch || state.isReadOnlyPaused) {
                    return;
                }
                var parsed = RD.state.parseApiResponse(res);
                if (!parsed || !parsed.ok || !parsed.data || typeof parsed.data.html !== 'string') {
                    handleReshowError(parsed || res);
                    return;
                }
                var html = parsed.data.html;
                var unsavedDraw = state.pendingUnsavedDraw;
                if (unsavedDraw) {
                    state.pendingUnsavedDraw = null;
                    var retryType = (typeof unsavedDraw.type === 'number' && unsavedDraw.type >= 0 && unsavedDraw.type <= 2)
                        ? unsavedDraw.type
                        : null;
                    completeDrawnProblemPresentation(html, retryType, { roundFlowActive: !!unsavedDraw.roundFlowActive });
                    RD.ui.notifySuccess("已重新显示上一题（未消耗新题）");
                    return;
                }
                var wasWaiting = (doc.getElementById('problemarea').style.display === "none");
                var isSwitchingToUnsaved = (state.LastProblemID > 0 && (state.LastProblemID !== state.CurrentProblemID || state.LastProblemType !== state.CurrentProblemType));
                if (wasWaiting || isSwitchingToUnsaved) {
                    applyRenderedProblem(html, null, {
                        problemNumber: Math.max(1, state.ProblemID),
                        infoId: 0,
                        showAnswer: false,
                        discarded: false,
                        autoPlay: false
                    });
                    state.isConfirmPending = false;
                    startAutoNextInfoForCurrentProblem({ skipSync: true });
                    RD.sync.syncSession();
                } else {
                    applyRenderedProblem(html, null, {
                        problemNumber: Math.max(1, state.ProblemID),
                        infoId: state.InfoID,
                        showAnswer: state.IsShowAnswer == 1,
                        discarded: state.IsDiscarded == 1,
                        autoPlay: false
                    });
                }
                RD.ui.notifySuccess("已重新显示上一题（未消耗新题）");
            },
            error: function (xhr) {
                activeProblemXhr = null;
                finishReshowLock();
                if (xhr && xhr.statusText === 'abort') {
                    return;
                }
                if (RD.state && typeof RD.state.handleApiAuthFailure === 'function' && RD.state.handleApiAuthFailure(xhr)) {
                    return;
                }
                if (state.isEndingCompetition || (state.flowEpoch || 0) !== reshowEpoch || state.isReadOnlyPaused) {
                    return;
                }
                var parsed = RD.state.parseApiResponse(xhr);
                if (parsed) {
                    handleReshowError(xhr);
                } else {
                    RD.ui.notifyError("尝试重新显示上一题时出错。请检查网络连接并重试。");
                }
            }
        });
    }

    function RequestTargetComplexity(Type, callback) {
        var ans = "0";
        var handled = false;
        function done(val) {
            if (handled) return;
            handled = true;
            if (typeof callback === 'function') {
                callback(val);
            }
        }
        activeComplexityXhr = global.$.ajax({
            type: 'post',
            url: "/main/competition/display/problem?requestcomplexity=1&guid=" + encodeURIComponent(global.competition_guid) + "&type=" + Type,
            async: true,
            timeout: 10000,
            dataType: 'json',
            data: '',
            success: function (res) {
                activeComplexityXhr = null;
                var parsed = RD.state.parseApiResponse(res);
                if (parsed && parsed.ok && parsed.data && parsed.data.complexity !== undefined) {
                    ans = String(parsed.data.complexity);
                }
                done(ans);
            },
            error: function (xhr) {
                activeComplexityXhr = null;
                if (RD.state && typeof RD.state.handleApiAuthFailure === 'function' && RD.state.handleApiAuthFailure(xhr)) {
                    return;
                }
                done("0");
            }
        });
        return ans;
    }

    function Problem(Type) {
        var state = RD.state.DisplayState;
        if (state.isDrawing || state.isReadOnlyPaused) {
            return;
        }
        var drawEpoch = state.flowEpoch || 0;
        var drawToken = "draw_" + Date.now() + "_" + Math.random().toString(36).slice(2, 10);
        state.isDrawing = true;
        if (RD.ui && typeof RD.ui.setDrawControlsBusy === 'function') {
            RD.ui.setDrawControlsBusy(true);
        }

        function finishDrawLock() {
            state.isDrawing = false;
            if (RD.ui && typeof RD.ui.setDrawControlsBusy === 'function') {
                RD.ui.setDrawControlsBusy(false);
            }
        }

        function handleDrawFailure(rawOrXhr) {
            var parsed = RD.state.parseApiResponse(rawOrXhr);
            if (rawOrXhr && rawOrXhr.status === 409 && parsed && parsed.error === "competition isn't ongoing") {
                if (RD.ui && typeof RD.ui.setReadOnlyPaused === 'function') {
                    RD.ui.setReadOnlyPaused(true);
                }
                RD.ui.notifyError("比赛已被暂停或结束，无法继续抽题。");
                return;
            }
            if (rawOrXhr && rawOrXhr.status === 409 && parsed && parsed.error === "stale_display_state") {
                if (parsed.data && typeof parsed.data.actual_type === 'number' && typeof parsed.data.actual_id === 'number') {
                    RD.state.updateSavedProblemHint(parsed.data.actual_type, parsed.data.actual_id);
                }
                RD.ui.notifyError("服务器题目状态已更新（可能已在其他窗口操作），请刷新或点击「重新显示上一题」。");
                if (state.IsAutoScoring == 1 && state.IsRoundFlowRunning == 1) {
                    RoundFlow();
                }
                return;
            }
            if (RD.state.parseSessionSaveFailure(rawOrXhr)) {
                state.pendingUnsavedDraw = {
                    type: (state.LastProblemType >= 0 && state.LastProblemType <= 2) ? state.LastProblemType : Type,
                    id: state.LastProblemID,
                    autoScoring: state.IsAutoScoring == 1,
                    responderTimerMode: state.ResponderTimerMode,
                    roundFlowActive: (state.IsAutoScoring == 1 && state.IsRoundFlowRunning == 1)
                };
                RD.ui.notifyError("题目已抽取但会话快照保存失败，请勿重复抽题；请排查后点击「重新显示上一题」重试。");
            } else {
                RD.ui.notifyError("尝试拉取题目时出错。请检查是否剩余足够的题目。");
                if (state.IsAutoScoring == 1 && state.IsRoundFlowRunning == 1) {
                    RoundFlow();
                }
            }
        }

        function dispatchDraw() {
            if (state.isEndingCompetition || (state.flowEpoch || 0) !== drawEpoch || state.isReadOnlyPaused) {
                finishDrawLock();
                return;
            }
            var prospectiveState = RD.state.collectSessionState();
            prospectiveState.problem_number = state.ProblemID + 1;
            if (state.IsAutoScoring == 1 && state.IsRoundFlowRunning == 1 && state.IsWinnerTakesAll == 1) {
                prospectiveState.team_problems_count = state.Team_Problems_Count + 1;
            }
            if (state.IsAutoScoring == 1 && state.ResponderTimerMode == 0 && state.IsRoundFlowRunning == 1) {
                prospectiveState.round_answering = true;
            }
            prospectiveState.info_id = 0;
            prospectiveState.show_answer = false;
            prospectiveState.discarded = false;
            prospectiveState.confirm_pending = false;

            var reqData = {
                state: JSON.stringify(prospectiveState),
                draw_token: drawToken,
                expected_last_type: state.LastProblemType,
                expected_last_id: state.LastProblemID
            };

            activeProblemXhr = global.$.ajax({
                type: 'post',
                url: "/main/competition/display/problem?guid=" + global.competition_guid + "&type=" + Type
                    + ((state.IsAutoScoring == 1 && state.IsAutoComplexity == 1 && state.IsRoundFlowRunning == 1
                        && (state.IsWinnerTakesAll == 1 ? state.Team_Problems_Count == 0 : true))
                        ? "&complexity=" + state.TargetComplexity : ""),
                async: true,
                timeout: 10000,
                dataType: 'json',
                data: reqData,
                success: function (res) {
                    activeProblemXhr = null;
                    finishDrawLock();
                    var parsed = RD.state.parseApiResponse(res);
                    if (state.isEndingCompetition || (state.flowEpoch || 0) !== drawEpoch || state.isReadOnlyPaused) {
                        if (parsed && parsed.ok && parsed.data && typeof parsed.data.id === 'number') {
                            RD.state.updateSavedProblemHint(Type, parsed.data.id);
                        }
                        return;
                    }
                    if (!parsed || !parsed.ok || !parsed.data || typeof parsed.data.html !== 'string') {
                        handleDrawFailure(parsed || res);
                        return;
                    }
                    state.pendingUnsavedDraw = null;
                    completeDrawnProblemPresentation(parsed.data.html, Type);
                },
                error: function (xhr) {
                    activeProblemXhr = null;
                    finishDrawLock();
                    if (xhr && xhr.statusText === 'abort') {
                        return;
                    }
                    if (RD.state && typeof RD.state.handleApiAuthFailure === 'function' && RD.state.handleApiAuthFailure(xhr)) {
                        return;
                    }
                    if (state.isEndingCompetition || (state.flowEpoch || 0) !== drawEpoch || state.isReadOnlyPaused) {
                        return;
                    }
                    var parsed = RD.state.parseApiResponse(xhr);
                    if (parsed) {
                        handleDrawFailure(xhr);
                    } else {
                        RD.ui.notifyError("尝试拉取题目时出错。请检查网络连接并重试。");
                        if (state.IsAutoScoring == 1 && state.IsRoundFlowRunning == 1) {
                            RoundFlow();
                        }
                    }
                }
            });
        }

        if (state.IsAutoScoring == 1 && state.IsAutoComplexity == 1
            && state.IsRoundFlowRunning == 1
            && state.Round_Team_Cnt == 1
            && (state.IsWinnerTakesAll == 1 ? state.Team_Problems_Count == 0 : true)) {
            RequestTargetComplexity(Type, function (complexity) {
                if (state.isEndingCompetition || (state.flowEpoch || 0) !== drawEpoch || state.IsRoundFlowRunning != 1 || state.isReadOnlyPaused) {
                    finishDrawLock();
                    return;
                }
                state.TargetComplexity = complexity;
                dispatchDraw();
            });
        } else {
            dispatchDraw();
        }
    }

    function advanceNextProblem() {
        var state = RD.state.DisplayState;
        if (state.ResponderTimerMode == 0 && state.IsAutoScoring == 1) {
            RoundFlow();
        } else {
            Problem(state.DefaultType);
        }
    }

    function buttonNextProblem() {
        var state = RD.state.DisplayState;
        if (state.isDrawing) {
            return;
        }
        function checkAnswerAndAdvance() {
            if (state.IsShowAnswer == 0) {
                global.Swal.fire({
                    title: "切换下一题",
                    text: "当前题目还未展示答案，是否继续？",
                    icon: "warning",
                    showCancelButton: true,
                    confirmButtonText: "确定",
                    cancelButtonText: "取消"
                }).then(function (nextProblem) {
                    if (nextProblem && nextProblem.isConfirmed) {
                        advanceNextProblem();
                    }
                });
            } else {
                advanceNextProblem();
            }
        }
        if (state.isConfirmPending) {
            global.Swal.fire({
                title: "尚有待确认的自动计分",
                text: "当前题目尚未点击“是”或“否”确认加减分，直接切换下一题将放弃本次自动计分，是否继续？",
                icon: "warning",
                showCancelButton: true,
                confirmButtonText: "确认跳过并下一题",
                cancelButtonText: "返回确认"
            }).then(function (confirmSkip) {
                if (confirmSkip && confirmSkip.isConfirmed) {
                    state.isConfirmPending = false;
                    RD.ui.hideToast('confirmAns');
                    advanceNextProblem();
                }
            });
            return;
        }
        checkAnswerAndAdvance();
    }

    function ShowAnswer() {
        var doc = global.document;
        var state = RD.state.DisplayState;
        var teams = global.Teams || [];
        var wasRoundWaitingBeforeQuestion = (state.IsAutoScoring == 1 && state.ResponderTimerMode == 0
            && state.IsRoundFlowRunning == 1 && state.RoundAnswering == 0);

        if (state.IsResponderFlowRunning == 1) {
            ResponderFlow();
        }
        if (state.IsRoundFlowRunning == 1 && state.IsAutoScoring == 1) {
            RoundFlow();
        }

        stopAutoNextInfoTimer();
        if (RD.ui && typeof RD.ui.stopStemAudio === 'function') {
            RD.ui.stopStemAudio();
        }
        if ((state.CurrentProblemType >= 0 ? state.CurrentProblemType : state.DefaultType) == 2) {
            while (state.InfoID < 4) {
                ShowNextInfo({ skipSync: true });
            }
        }

        state.IsShowAnswer = 1;
        doc.getElementById('ansarea').style.display = "block";
        doc.getElementById('showanswer').disabled = true;

        state.isConfirmPending = false;
        if (state.IsAutoScoring == 1 && state.SelectedTeam != 0) {
            if (state.IsDiscarded == 1 || wasRoundWaitingBeforeQuestion || state.CurrentProblemID <= 0) {
                RD.sync.syncSession();
                return;
            }
            state.isConfirmPending = true;
            RD.ui.showAnswerConfirmToast(teams[state.SelectedTeam - 1]);
        }
        RD.sync.syncSession();
    }

    function stopAutoNextInfoTimer() {
        var state = RD.state.DisplayState;
        if (state.AutoInfoTimerID !== undefined) {
            global.clearInterval(state.AutoInfoTimerID);
            state.AutoInfoTimerID = undefined;
        }
        state.AutoInfoElapsed = 0;
    }

    function canAutoNextInfoRun() {
        var state = RD.state.DisplayState;
        var activeType = (state.CurrentProblemType >= 0) ? state.CurrentProblemType : -1;
        if (state.IsAutoNextInfo != 1 || activeType != 2 || state.CurrentProblemID <= 0) {
            return false;
        }
        if (state.IsShowAnswer == 1 || state.IsDiscarded == 1 || state.InfoID >= 4) {
            return false;
        }
        if (state.IsAutoScoring == 1 && state.ResponderTimerMode == 1) {
            return state.IsResponderFlowRunning == 1 && state.SelectedTeam == 0;
        }
        return true;
    }

    function autoNextInfoTick() {
        var state = RD.state.DisplayState;
        if (!canAutoNextInfoRun()) {
            stopAutoNextInfoTimer();
            return;
        }
        if (state.IsPaused == 1) {
            return;
        }
        state.AutoInfoElapsed++;
        var intervalSec = Math.max(1, parseInt(state.AutoNextInfoInterval, 10) || 10);
        if (state.AutoInfoElapsed >= intervalSec) {
            state.AutoInfoElapsed = 0;
            ShowNextInfo();
            if (state.InfoID >= 4) {
                stopAutoNextInfoTimer();
            }
        }
    }

    function startAutoNextInfoForCurrentProblem(opts) {
        var state = RD.state.DisplayState;
        if (!(opts && opts.keepRunningTimer)) {
            stopAutoNextInfoTimer();
        }
        if (!canAutoNextInfoRun()) {
            stopAutoNextInfoTimer();
            return false;
        }
        if (state.InfoID == 0) {
            ShowNextInfo(opts);
        }
        if (state.InfoID >= 4) {
            stopAutoNextInfoTimer();
            return true;
        }
        if (state.AutoInfoTimerID !== undefined) {
            return true;
        }
        state.AutoInfoElapsed = 0;
        state.AutoInfoTimerID = global.setInterval(autoNextInfoTick, 1000);
        return true;
    }

    function ShowNextInfo(opts) {
        var doc = global.document;
        var state = RD.state.DisplayState;
        if (state.InfoID >= 4) {
            stopAutoNextInfoTimer();
            return;
        }
        state.InfoID++;
        state.AutoInfoElapsed = 0;
        doc.getElementById('d' + state.InfoID + 'area').style.display = "block";
        if (state.InfoID == 4) {
            doc.getElementById('nextinfo').disabled = true;
            stopAutoNextInfoTimer();
        }
        if (!(opts && opts.skipSync)) {
            RD.sync.syncSession();
        }
    }

    function bindQuestionSettingsEvents() {
        var doc = global.document;
        var state = RD.state.DisplayState;
        if (!doc) return;

        var resetBtn = doc.getElementById('resetCurrentQuestion');
        if (resetBtn) {
            resetBtn.addEventListener('click', function () {
                global.Swal.fire({
                    title: "重置题号",
                    text: "确实要重置当前的题号从第1题开始重新计算吗？此操作不可逆。",
                    icon: "warning",
                    showCancelButton: true,
                    confirmButtonText: "确定",
                    cancelButtonText: "取消"
                }).then(function (reset) {
                    if (reset && reset.isConfirmed) {
                        state.ProblemID = 0;
                        RD.sync.syncSession();
                        RD.ui.notifySuccess("成功重置了题号，接下来的题目将重新从第1题开始编号。");
                    }
                });
            });
        }

        var discardBtn = doc.getElementById('discardCurrentQuestion');
        if (discardBtn) {
            discardBtn.addEventListener('click', function () {
                if (state.CurrentProblemID <= 0) {
                    RD.ui.notifyError("当前没有可弃用的题目。");
                    return;
                }
                if (state.IsDiscarded == 1) {
                    RD.ui.notifyError("当前题目已经被弃用。");
                    return;
                }
                if (state.IsAutoScoring == 1 && state.ResponderTimerMode == 0 && state.IsRoundDelayed == 1) {
                    RD.ui.notifyError("已经进入了本轮下一位次答题，上一位次的题目无法再弃用。");
                    return;
                }

                global.Swal.fire({
                    title: "弃用当前题目",
                    text: "确实要弃用当前显示的题目吗？这将使本题不计入当前题号"
                        + (state.IsAutoScoring == 1 && state.ResponderTimerMode == 0 ? "，且下一题将仍由当前队伍作答" : "") + "。",
                    icon: "warning",
                    showCancelButton: true,
                    confirmButtonText: "确定",
                    cancelButtonText: "取消"
                }).then(function (discard) {
                    if (!discard || !discard.isConfirmed) return;
                    if (state.IsResponderFlowRunning == 1) {
                        ResponderFlow();
                    }
                    if (state.ProblemID > 0) {
                        state.ProblemID--;
                    }
                    if (state.IsAutoScoring == 1 && state.ResponderTimerMode == 0 && state.IsWinnerTakesAll == 1) {
                        if (state.Team_Problems_Count > 0) {
                            state.Team_Problems_Count--;
                        }
                    }
                    state.IsDiscarded = 1;
                    state.IsShowAnswer = 1;
                    state.isConfirmPending = false;
                    stopAutoNextInfoTimer();
                    RD.ui.hideToast('confirmAns');

                    if (state.IsAutoScoring == 1 && state.ResponderTimerMode == 0) {
                        RoundDelay();
                        RD.sync.syncSession();
                        RD.ui.notifySuccess("成功弃用了当前题目，且下一题将仍由当前队伍作答。");
                    } else {
                        RD.sync.syncSession();
                        RD.ui.notifySuccess("成功弃用了当前题目。");
                    }
                });
            });
        }

        doc.querySelectorAll('input[name="questionType"]').forEach(function (radio) {
            radio.addEventListener('change', function () {
                if (state.IsAutoScoring == 1 && state.ResponderTimerMode == 0 && IsRoundFinished() == false) {
                    RD.ui.notifyError("本轮轮答还未结束，无法切换题目类型。");
                    return;
                }
                if (doc.getElementById('radioChoice').checked) {
                    state.DefaultType = 0;
                    doc.getElementById('nextproblem').innerHTML = "下一选择题";
                } else if (doc.getElementById('radioFillIn').checked) {
                    state.DefaultType = 1;
                    doc.getElementById('nextproblem').innerHTML = "下一填空题";
                } else if (doc.getElementById('radioInfo').checked) {
                    state.DefaultType = 2;
                    doc.getElementById('nextproblem').innerHTML = "下一信息题";
                }
                RD.sync.syncSession();
            });
        });

        var autoNextInfoToggle = doc.getElementById('autoNextInfoToggle');
        if (autoNextInfoToggle) {
            autoNextInfoToggle.addEventListener('change', function () {
                state.IsAutoNextInfo = autoNextInfoToggle.checked ? 1 : 0;
                RD.ui.updateAutoNextInfoUI();
                if (state.IsAutoNextInfo == 1) {
                    startAutoNextInfoForCurrentProblem({ skipSync: true });
                } else {
                    stopAutoNextInfoTimer();
                }
                RD.sync.syncSession();
            });
        }

        var autoNextInfoIntervalInput = doc.getElementById('autoNextInfoIntervalInput');
        if (autoNextInfoIntervalInput) {
            autoNextInfoIntervalInput.addEventListener('change', function () {
                var raw = String(autoNextInfoIntervalInput.value == null ? '' : autoNextInfoIntervalInput.value).trim();
                var parsed = Number(raw);
                if (!/^\d+$/.test(raw) || !Number.isInteger(parsed) || parsed < 1 || parsed > 3600) {
                    RD.ui.notifyError("自动显示下一信息的间隔秒数必须为 1 到 3600 之间的整数。");
                    autoNextInfoIntervalInput.value = String(state.AutoNextInfoInterval);
                    return;
                }
                state.AutoNextInfoInterval = parsed;
                state.AutoInfoElapsed = 0;
                RD.sync.syncSession();
            });
        }

        if (typeof global.$ === 'function') {
            global.$('#modalQuestionSettings').on('show.bs.modal', function () {
                var lockType = (state.IsAutoScoring == 1 && state.ResponderTimerMode == 0 && IsRoundFinished() == false);
                doc.getElementById('radioChoice').disabled = lockType;
                doc.getElementById('radioFillIn').disabled = lockType;
                doc.getElementById('radioInfo').disabled = lockType;
                doc.getElementById('questionTypeError').style.display = lockType ? "block" : "none";
                RD.ui.updateAutoNextInfoUI();
            });
        }
    }

    RD.flow = {
        IsRoundFinished: IsRoundFinished,
        RoundDelay: RoundDelay,
        RoundFlow: RoundFlow,
        buttonSwitchRoundFlow: buttonSwitchRoundFlow,
        ResponderFlow: ResponderFlow,
        SwitchResponder: SwitchResponder,
        handleKeyDown: handleKeyDown,
        buttonSwitchTimerMode: buttonSwitchTimerMode,
        SwitchTimerMode: SwitchTimerMode,
        SetResponder: SetResponder,
        applyRenderedProblem: applyRenderedProblem,
        completeDrawnProblemPresentation: completeDrawnProblemPresentation,
        reshowLastProblem: reshowLastProblem,
        RequestTargetComplexity: RequestTargetComplexity,
        Problem: Problem,
        buttonNextProblem: buttonNextProblem,
        ShowAnswer: ShowAnswer,
        ShowNextInfo: ShowNextInfo,
        startAutoNextInfoForCurrentProblem: startAutoNextInfoForCurrentProblem,
        stopAutoNextInfoTimer: stopAutoNextInfoTimer,
        abortInFlightDrawRequests: abortInFlightDrawRequests,
        bindQuestionSettingsEvents: bindQuestionSettingsEvents
    };
})(window);
