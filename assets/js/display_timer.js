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

    function Interval_Start() {
        var doc = global.document;
        var state = RD.state.DisplayState;
        if (!state.IsStarted) {
            global.clearInterval(state.IntervalID);
            doc.getElementById("IntervalSet").disabled = true;
            doc.getElementById("IntervalStop").disabled = false;
            doc.getElementById('IntervalStart').innerHTML = "<i class='bi bi-pause-fill'>";

            state.IntervalID = global.setInterval(Interval_Counting, 1000);
            state.IsStarted = 1;
            RD.ui.updateDisplayVisualState();
            RD.sync.syncSession({ timer_action: 'start', timer_duration: state.Seconds, timer_mode: state.IntervalMode });
            return;
        }

        if (!state.IsPaused) {
            global.clearInterval(state.IntervalID);
            doc.getElementById('IntervalStart').innerHTML = "<i class='bi bi-play-fill'>";
            state.IsPaused = 1;
            RD.ui.updateDisplayVisualState();
            RD.sync.syncSession({ timer_action: 'pause', timer_remaining: state.Seconds, timer_mode: state.IntervalMode });
        } else {
            global.clearInterval(state.IntervalID);
            state.IntervalID = global.setInterval(Interval_Counting, 1000);
            doc.getElementById('IntervalStart').innerHTML = "<i class='bi bi-pause-fill'>";
            state.IsPaused = 0;
            RD.ui.updateDisplayVisualState();
            RD.sync.syncSession({ timer_action: 'start', timer_duration: state.Seconds, timer_mode: state.IntervalMode });
        }
    }

    function clearCountdownState() {
        var doc = global.document;
        var state = RD.state.DisplayState;
        global.clearInterval(state.IntervalID);
        state.IsPaused = 0;
        state.IsStarted = 0;
        state.IntervalMode = 0;
        if (doc) {
            doc.getElementById("IntervalStart").disabled = false;
            doc.getElementById("IntervalSet").disabled = false;
            doc.getElementById("IntervalStop").disabled = true;
            doc.getElementById('IntervalStart').innerHTML = "<i class='bi bi-play-fill'>";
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
        Interval_setTime(state.defaultTime);
        doc.getElementById("IntervalStart").disabled = false;
        doc.getElementById("IntervalSet").disabled = false;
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
                global.setTimeout(Interval_Finish, 3000);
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

    function Interval_Counting() {
        var doc = global.document;
        var state = RD.state.DisplayState;
        state.Seconds--;
        doc.getElementById("NowTime").innerHTML = Sec2Time(state.Seconds);
        RD.ui.updateDisplayVisualState();

        if (state.Seconds == 0) {
            global.clearInterval(state.IntervalID);
            state.IsPaused = 0;
            state.IsStarted = 0;
            doc.getElementById('IntervalStart').innerHTML = "<i class='bi bi-play-fill'>";
            doc.getElementById("IntervalStop").disabled = true;
            RD.ui.updateDisplayVisualState();
            handleTimerZero();
        }
    }

    function showSecondInput() {
        var state = RD.state.DisplayState;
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
                if (!value || value <= 0) {
                    return '请输入大于 0 的秒数';
                }
            }
        }).then(function (result) {
            if (result && result.isConfirmed) {
                var seconds = parseInt(result.value, 10);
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
        showSecondInput: showSecondInput,
        resetResponderAndTimer: resetResponderAndTimer
    };
})(window);
