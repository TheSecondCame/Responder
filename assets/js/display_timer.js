// display_timer.js : 倒计时引擎、格式化、时间输入与状态重置

(function (global) {
    "use strict";

    var RD = global.ResponderDisplay = global.ResponderDisplay || {};

    function Sec2Time(Second) {
        var Ans = "";
        if (Second < 60) {
            Ans = "00:";
        } else {
            var Minute = parseInt(Second / 60, 10);
            if (Minute < 10) {
                Ans = "0";
            }
            Ans += Minute + ":";
            Second %= 60;
        }
        if (Second < 10) {
            Ans += "0";
        }
        Ans += Second;
        return Ans;
    }

    function Interval_setTime(Time) {
        var state = RD.state.DisplayState;
        state.Seconds = Time;
        var nowTimeEl = global.document ? global.document.getElementById("NowTime") : null;
        if (nowTimeEl) {
            nowTimeEl.innerHTML = Sec2Time(Time);
        }
        RD.ui.updateDisplayVisualState();
    }

    function setTimerDeadlineFromSeconds(seconds) {
        var state = RD.state.DisplayState;
        state.timerDeadlineMs = Date.now() + Math.max(0, Number(seconds) || 0) * 1000;
    }

    function clearFinishDelayTimer() {
        var state = RD.state.DisplayState;
        if (state.timerFinishDelayId) {
            global.clearTimeout(state.timerFinishDelayId);
            state.timerFinishDelayId = 0;
        }
    }

    function Interval_Start() {
        var doc = global.document;
        var state = RD.state.DisplayState;
        if (!state.IsStarted) {
            if (!(state.Seconds > 0)) {
                return;
            }
            clearFinishDelayTimer();
            if (RD.ui && typeof RD.ui.setFlowResumeVisible === 'function') {
                RD.ui.setFlowResumeVisible(false);
            }
            global.clearInterval(state.IntervalID);
            doc.getElementById("IntervalSet").disabled = true;
            doc.getElementById("IntervalStop").disabled = false;
            doc.getElementById('IntervalStart').innerHTML = "<i class='bi bi-pause-fill'>";
            doc.getElementById('IntervalStart').setAttribute('aria-label', '暂停计时');

            setTimerDeadlineFromSeconds(state.Seconds);
            state.IntervalID = global.setInterval(Interval_Counting, 1000);
            state.IsStarted = 1;
            RD.ui.updateDisplayVisualState();
            RD.sync.syncSession({ timer_action: 'start', timer_duration: state.Seconds, timer_mode: state.IntervalMode });
            return;
        }

        clearFinishDelayTimer();
        if (RD.ui && typeof RD.ui.setFlowResumeVisible === 'function') {
            RD.ui.setFlowResumeVisible(false);
        }
        if (!state.IsPaused) {
            global.clearInterval(state.IntervalID);
            state.timerDeadlineMs = 0;
            doc.getElementById('IntervalStart').innerHTML = "<i class='bi bi-play-fill'>";
            doc.getElementById('IntervalStart').setAttribute('aria-label', '继续计时');
            state.IsPaused = 1;
            RD.ui.updateDisplayVisualState();
            RD.sync.syncSession({ timer_action: 'pause', timer_remaining: state.Seconds, timer_mode: state.IntervalMode });
        } else {
            global.clearInterval(state.IntervalID);
            setTimerDeadlineFromSeconds(state.Seconds);
            state.IntervalID = global.setInterval(Interval_Counting, 1000);
            doc.getElementById('IntervalStart').innerHTML = "<i class='bi bi-pause-fill'>";
            doc.getElementById('IntervalStart').setAttribute('aria-label', '暂停计时');
            state.IsPaused = 0;
            RD.ui.updateDisplayVisualState();
            RD.sync.syncSession({ timer_action: 'start', timer_duration: state.Seconds, timer_mode: state.IntervalMode });
        }
    }

    function clearCountdownState() {
        var doc = global.document;
        var state = RD.state.DisplayState;
        clearFinishDelayTimer();
        if (RD.ui && typeof RD.ui.setFlowResumeVisible === 'function') {
            RD.ui.setFlowResumeVisible(false);
        }
        global.clearInterval(state.IntervalID);
        state.IsPaused = 0;
        state.IsStarted = 0;
        state.IntervalMode = 0;
        state.timerDeadlineMs = 0;
        if (doc) {
            doc.getElementById("IntervalStart").disabled = false;
            doc.getElementById("IntervalSet").disabled = false;
            doc.getElementById("IntervalStop").disabled = true;
            doc.getElementById('IntervalStart').innerHTML = "<i class='bi bi-play-fill'>";
            doc.getElementById('IntervalStart').setAttribute('aria-label', '开始计时');
        }
    }

    function Interval_Stop() {
        var state = RD.state.DisplayState;
        clearCountdownState();
        if (RD.flow && typeof RD.flow.stopAutoNextInfoTimer === 'function') {
            RD.flow.stopAutoNextInfoTimer();
        }
        Interval_setTime(state.defaultTime);
        if (state.IsResponderFlowRunning == 1 || state.IsRoundFlowRunning == 1) {
            Interval_setTime(state.timeBefore);
        }
        RD.ui.updateDisplayVisualState();
        RD.sync.syncSession({ timer_action: 'stop' });
    }

    function Interval_Finish() {
        var doc = global.document;
        var state = RD.state.DisplayState;
        state.timerFinishDelayId = 0;
        Interval_setTime(state.defaultTime);
        doc.getElementById("IntervalStart").disabled = false;
        doc.getElementById("IntervalSet").disabled = false;
    }

    function resumePausedFlowTimer() {
        var state = RD.state.DisplayState;
        if (state.IsStarted != 1 || state.IsPaused != 1 || !(state.Seconds > 0)) {
            if (RD.ui && typeof RD.ui.setFlowResumeVisible === 'function') {
                RD.ui.setFlowResumeVisible(false);
            }
            return;
        }
        Interval_Start();
        if (state.CurrentProblemType == 2 && state.IsAutoNextInfo == 1
            && RD.flow && typeof RD.flow.startAutoNextInfoForCurrentProblem === 'function') {
            RD.flow.startAutoNextInfoForCurrentProblem({ skipSync: true });
        }
    }

    function handleTimerZero() {
        var doc = global.document;
        var state = RD.state.DisplayState;

        if (state.IntervalMode == 0) {
            if (RD.flow && typeof RD.flow.stopAutoNextInfoTimer === 'function') {
                RD.flow.stopAutoNextInfoTimer();
            }
            RD.ui.playTimer();
            if (state.IsResponderFlowRunning == 1) {
                RD.ui.setResponderControlsActive(false);
                doc.getElementById("IntervalStart").disabled = false;
                doc.getElementById("IntervalSet").disabled = false;
                state.IsResponderFlowRunning = 0;
            } else if (state.IsRoundFlowRunning == 1) {
                RD.ui.setRoundControlsActive(false);
                doc.getElementById("IntervalStart").disabled = false;
                doc.getElementById("IntervalSet").disabled = false;
                state.IsRoundFlowRunning = 0;
            } else {
                if (doc) {
                    doc.getElementById("IntervalSet").disabled = false;
                }
                state.timerFinishDelayId = global.setTimeout(Interval_Finish, 3000);
            }
            RD.sync.syncSession({ timer_action: 'stop' });
            return;
        }

        if (state.IntervalMode == 1) {
            doc.getElementById("IntervalStart").disabled = false;
            doc.getElementById("IntervalSet").disabled = false;
            state.IntervalMode = 0;
            RD.flow.SwitchResponder();
            return;
        }

        if (state.IntervalMode == 2) {
            doc.getElementById("IntervalStart").disabled = false;
            doc.getElementById("IntervalSet").disabled = false;
            state.IntervalMode = 0;
            RD.flow.Problem(state.DefaultType);
            return;
        }

        if (state.IntervalMode == 3) {
            if (RD.flow && typeof RD.flow.stopAutoNextInfoTimer === 'function') {
                RD.flow.stopAutoNextInfoTimer();
            }
            RD.ui.playTimer();
            state.Responding = 0;
            state.IsResponderFlowRunning = 0;
            state.IntervalMode = 0;
            doc.getElementById('NowInfo').innerHTML = "等待开始";
            RD.ui.setResponderControlsActive(false);
            doc.getElementById("IntervalStart").disabled = false;
            doc.getElementById("IntervalSet").disabled = false;
            RD.ui.updateDisplayVisualState();
            RD.sync.syncSession({ timer_action: 'stop' });
        }
    }

    function completeTimerZero() {
        var doc = global.document;
        var state = RD.state.DisplayState;
        global.clearInterval(state.IntervalID);
        state.IsPaused = 0;
        state.IsStarted = 0;
        state.timerDeadlineMs = 0;
        if (doc) {
            doc.getElementById('IntervalStart').innerHTML = "<i class='bi bi-play-fill'>";
            doc.getElementById('IntervalStart').setAttribute('aria-label', '开始计时');
            doc.getElementById("IntervalStop").disabled = true;
        }
        RD.ui.updateDisplayVisualState();
        handleTimerZero();
    }

    function Interval_Counting() {
        var doc = global.document;
        var state = RD.state.DisplayState;
        var byStep = state.Seconds - 1;
        var byDeadline = (typeof state.timerDeadlineMs === 'number' && state.timerDeadlineMs > 0)
            ? Math.ceil((state.timerDeadlineMs - Date.now()) / 1000)
            : byStep;
        state.Seconds = Math.max(0, Math.min(byStep, byDeadline));
        doc.getElementById("NowTime").innerHTML = Sec2Time(state.Seconds);
        RD.ui.updateDisplayVisualState();

        if (state.Seconds <= 0) {
            completeTimerZero();
        }
    }

    function resyncCountdownFromDeadline() {
        var doc = global.document;
        var state = RD.state.DisplayState;
        if (state.IsStarted != 1 || state.IsPaused != 0 || !(typeof state.timerDeadlineMs === 'number' && state.timerDeadlineMs > 0)) {
            return;
        }
        state.Seconds = Math.max(0, Math.ceil((state.timerDeadlineMs - Date.now()) / 1000));
        if (doc) {
            doc.getElementById("NowTime").innerHTML = Sec2Time(state.Seconds);
        }
        RD.ui.updateDisplayVisualState();
        if (state.Seconds <= 0) {
            completeTimerZero();
        }
    }

    function bindVisibilityResync() {
        var doc = global.document;
        if (doc && typeof doc.addEventListener === 'function') {
            doc.addEventListener('visibilitychange', function () {
                if (!doc.hidden) {
                    resyncCountdownFromDeadline();
                }
            });
        }
        if (typeof global.addEventListener === 'function') {
            global.addEventListener('pageshow', resyncCountdownFromDeadline);
        }
    }
    bindVisibilityResync();

    function showSecondInput() {
        var state = RD.state.DisplayState;
        clearFinishDelayTimer();
        global.Swal.fire({
            title: '设置倒计时（秒）',
            input: 'number',
            inputLabel: '请输入秒数',
            inputAttributes: {
                min: 1,
                step: 1
            },
            inputValue: state.defaultTime,
            showCancelButton: true,
            confirmButtonText: '确定',
            cancelButtonText: '取消',
            inputValidator: function (value) {
                var raw = String(value == null ? '' : value).trim();
                var n = Number(raw);
                if (!/^\d+$/.test(raw) || !Number.isInteger(n) || n < 1 || n > 36000) {
                    return '请输入 1 到 36000 之间的整数秒数';
                }
            }
        }).then(function (result) {
            if (result && result.isConfirmed) {
                clearFinishDelayTimer();
                var seconds = Number(String(result.value).trim());
                state.defaultTime = seconds;
                Interval_setTime(seconds);
                RD.sync.syncSession();
            }
        });
    }

    function resetResponderAndTimer() {
        var doc = global.document;
        var state = RD.state.DisplayState;
        state.SelectedTeam = 0;
        state.Responding = 0;
        state.EarlyResponding = 0;
        state.IsResponderFlowRunning = 0;

        doc.getElementById('NowInfo').innerHTML = "等待开始";
        RD.ui.setResponderControlsActive(false);

        Interval_Stop();
        if (state.ResponderTimerMode == 1) {
            Interval_setTime(state.timeBefore);
        }
        RD.ui.updateDisplayVisualState();
    }

    RD.timer = {
        Sec2Time: Sec2Time,
        Interval_setTime: Interval_setTime,
        Interval_Start: Interval_Start,
        clearCountdownState: clearCountdownState,
        Interval_Stop: Interval_Stop,
        Interval_Finish: Interval_Finish,
        Interval_Counting: Interval_Counting,
        setTimerDeadlineFromSeconds: setTimerDeadlineFromSeconds,
        resyncCountdownFromDeadline: resyncCountdownFromDeadline,
        showSecondInput: showSecondInput,
        resetResponderAndTimer: resetResponderAndTimer,
        resumePausedFlowTimer: resumePausedFlowTimer
    };
})(window);
