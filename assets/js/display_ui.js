// display_ui.js : 比赛大屏提示、音频、时钟、全屏控制与视觉状态刷新

(function (global) {
    "use strict";

    var RD = global.ResponderDisplay = global.ResponderDisplay || {};
    var notyfInstance = null;
    var audioRing = null;
    var audioTimer = null;
    var clockIntervalId = null;
    var fullscreenListenersBound = false;
    var toasts = {
        confirmAns: null,
        correctAns: null,
        incorrectAns: null,
        autoScoringHint: null,
        manualScoringHint: null
    };

    var TOAST_IDS = {
        confirmAns: 'confirmAns',
        correctAns: 'correctAns',
        incorrectAns: 'incorrectAns',
        autoScoringHint: 'autoScoringHint',
        manualScoringHint: 'manualScoringHint'
    };

    function getNotyf() {
        if (!notyfInstance && typeof global.Notyf === 'function') {
            notyfInstance = new global.Notyf({
                duration: 2000,
                position: {
                    x: 'center',
                    y: 'bottom'
                }
            });
        }
        return notyfInstance;
    }

    function notifyError(msg) {
        var n = getNotyf();
        if (n && typeof n.error === 'function') {
            n.error(msg);
        }
    }

    function notifySuccess(msg) {
        var n = getNotyf();
        if (n && typeof n.success === 'function') {
            n.success(msg);
        }
    }

    function ensureAudio() {
        if (typeof global.Audio !== 'function') {
            return;
        }
        if (!audioRing) {
            audioRing = new global.Audio("/assets/sound/ring.wav");
        }
        if (!audioTimer) {
            audioTimer = new global.Audio("/assets/sound/timer.wav");
        }
    }

    function playRing() {
        ensureAudio();
        if (audioRing && typeof audioRing.play === 'function') {
            audioRing.play();
        }
    }

    function playTimer() {
        ensureAudio();
        if (audioTimer && typeof audioTimer.play === 'function') {
            audioTimer.play();
        }
    }

    function initToasts() {
        if (!global.bootstrap || typeof global.bootstrap.Toast !== 'function' || !global.document) {
            return;
        }
        Object.keys(TOAST_IDS).forEach(function (key) {
            var el = global.document.getElementById(TOAST_IDS[key]);
            if (el) {
                toasts[key] = new global.bootstrap.Toast(el);
            }
        });
    }

    function showToast(key) {
        var t = toasts[key];
        if (t && typeof t.show === 'function') {
            t.show();
        }
    }

    function hideToast(key) {
        var t = toasts[key];
        if (t && typeof t.hide === 'function') {
            t.hide();
        }
    }

    function hideAllScoringToasts() {
        hideToast('confirmAns');
        hideToast('correctAns');
        hideToast('incorrectAns');
        hideToast('autoScoringHint');
        hideToast('manualScoringHint');
    }

    function showAnswerConfirmToast(teamName) {
        var doc = global.document;
        var state = RD.state.DisplayState;
        if (!doc) return;
        var t1 = doc.getElementById('teamName_t1');
        var t2 = doc.getElementById('teamName_t2');
        var t3 = doc.getElementById('teamName_t3');
        if (t1) t1.textContent = teamName;
        if (t2) t2.textContent = teamName;
        if (t3) t3.textContent = teamName;

        var correctChange = doc.getElementById('correctScoreChange');
        var incorrectChange = doc.getElementById('incorrectScoreChange');
        if (correctChange) {
            correctChange.style.display = (state.autoAddValue > 0) ? "inline-block" : "none";
        }
        if (incorrectChange) {
            incorrectChange.style.display = (state.autoSubValue > 0) ? "inline-block" : "none";
        }
        showToast('confirmAns');
    }

    function synchronization() {
        var timeEl = global.document ? global.document.getElementById("time") : null;
        if (!timeEl) return;
        var curDate = new Date();
        var minutes = curDate.getMinutes();
        var minStr = minutes < 10 ? ("0" + minutes) : String(minutes);
        timeEl.innerHTML = "当前时间：" + curDate.getFullYear() + "/" + (curDate.getMonth() + 1) + "/" + curDate.getDate() + " " + curDate.getHours() + ":" + minStr;
    }

    function startClock() {
        if (!clockIntervalId && typeof global.setInterval === 'function') {
            clockIntervalId = global.setInterval(synchronization, 1000);
        }
    }

    function isFullScreenActive() {
        var doc = global.document;
        return !!(doc && (doc.fullscreenElement || doc.mozFullScreenElement || doc.webkitFullscreenElement));
    }

    function requestFullScreen(element) {
        var doc = global.document;
        if (!doc) return;
        var de = (element && doc.querySelector ? doc.querySelector(element) : null) || doc.documentElement;
        if (!de) return;
        if (de.requestFullscreen) {
            de.requestFullscreen();
        } else if (de.mozRequestFullScreen) {
            de.mozRequestFullScreen();
        } else if (de.webkitRequestFullScreen) {
            de.webkitRequestFullScreen();
        }
    }

    function exitFullscreen() {
        if (!isFullScreenActive()) return;
        var doc = global.document;
        if (doc.exitFullscreen) {
            doc.exitFullscreen();
        } else if (doc.mozCancelFullScreen) {
            doc.mozCancelFullScreen();
        } else if (doc.webkitCancelFullScreen) {
            doc.webkitCancelFullScreen();
        }
    }

    function toggleFullScreen() {
        if (isFullScreenActive()) {
            exitFullscreen();
        } else {
            requestFullScreen();
        }
    }

    function syncFullscreenButton() {
        var btn = global.document ? global.document.getElementById('fullscreenToggle') : null;
        if (!btn) return;
        var active = isFullScreenActive();
        btn.innerHTML = active
            ? '<i class="bi bi-fullscreen-exit"></i><span class="d-none d-sm-inline">退出全屏</span>'
            : '<i class="bi bi-arrows-fullscreen"></i><span class="d-none d-sm-inline">全屏</span>';
    }

    function initFullscreenListeners() {
        if (fullscreenListenersBound || !global.document || typeof global.document.addEventListener !== 'function') {
            return;
        }
        fullscreenListenersBound = true;
        global.document.addEventListener('fullscreenchange', syncFullscreenButton);
        global.document.addEventListener('webkitfullscreenchange', syncFullscreenButton);
    }

    function promptInitialFullscreen() {
        if (!global.Swal || typeof global.Swal.fire !== 'function') {
            return;
        }
        global.Swal.fire({
            title: "进入全屏投屏",
            text: "是否切换至全屏模式展示比赛大屏？",
            icon: "question",
            showCancelButton: true,
            confirmButtonText: "进入全屏",
            cancelButtonText: "暂不"
        }).then(function (Fullscreen) {
            if (Fullscreen && Fullscreen.isConfirmed) {
                requestFullScreen();
            }
            if (typeof global.has_initial_session === 'undefined' || !global.has_initial_session) {
                showToast('autoScoringHint');
            }
        });
    }

    function updateDisplayVisualState() {
        var doc = global.document;
        if (!doc) return;
        var state = RD.state.DisplayState;

        var responderBox = doc.getElementById('Responder1');
        if (responderBox) {
            var visualState = 'idle';
            if (state.SelectedTeam > 0) {
                visualState = 'locked';
            } else if (state.Responding == 1) {
                visualState = 'active';
            }
            responderBox.setAttribute('data-state', visualState);
        }

        var timerEl = doc.getElementById('Timer1');
        if (timerEl) {
            var urgent = (state.IsStarted == 1 && state.IsPaused == 0 && state.Seconds > 0 && state.Seconds <= 5);
            timerEl.setAttribute('data-urgent', urgent ? 'true' : 'false');
        }

        var rows = doc.querySelectorAll('.quiz-team-row');
        rows.forEach(function (row, idx) {
            row.classList.toggle('is-active-team', state.SelectedTeam === idx + 1);
        });
    }

    function updateReshowButton() {
        var doc = global.document;
        var state = RD.state.DisplayState;
        var btn = doc ? doc.getElementById('reshowproblem') : null;
        if (btn) {
            btn.disabled = !(state.LastProblemID > 0 && state.LastProblemType >= 0 && state.LastProblemType <= 2);
        }
    }

    function refreshTeamTableDisplay() {
        var doc = global.document;
        var teams = global.Teams || [];
        var scores = global.scores || [];
        if (!doc) return;

        var teamNameCells = doc.querySelectorAll('.quiz-team-name');
        var teamScoreCells = doc.querySelectorAll('.quiz-team-score');

        for (var i = 0; i < teams.length; i++) {
            if (teamNameCells[i]) {
                teamNameCells[i].textContent = teams[i];
            }
            if (teamScoreCells[i]) {
                teamScoreCells[i].innerHTML = scores[i] == -1 ? '-' : scores[i];
            }
            if (RD.scoring && typeof RD.scoring.setteambuttons === 'function') {
                RD.scoring.setteambuttons(i);
            }
        }
        updateDisplayVisualState();
    }

    async function showAutoCloseWarningSwal(warningText, warningTitle) {
        return await global.Swal.fire({
            title: warningTitle || '警告',
            text: warningText,
            icon: 'warning',
            timer: 3000,
            timerProgressBar: true,
            showConfirmButton: false,
            allowOutsideClick: false,
            allowEscapeKey: false
        });
    }

    function setResponderControlsActive(active) {
        var doc = global.document;
        if (!doc) return;
        var switcher = doc.getElementById('ResponderSwitcher');
        var settings = doc.getElementById('ResponderSettings');
        if (switcher) {
            switcher.innerHTML = active ? "<i class='bi bi-stop-fill'></i>" : "<i class='bi bi-play-fill'></i>";
            switcher.className = active ? "btn btn-danger btn-sm" : "btn btn-success btn-sm";
        }
        if (settings) {
            settings.disabled = !!active;
        }
    }

    function setRoundControlsActive(active) {
        var doc = global.document;
        if (!doc) return;
        var switcher = doc.getElementById('RoundSwitcher');
        if (switcher) {
            switcher.innerHTML = active ? "<i class='bi bi-stop-fill'></i>" : "<i class='bi bi-play-fill'></i>";
            switcher.className = active ? "btn btn-danger btn-sm" : "btn btn-success btn-sm";
        }
        doc.getElementById('RoundSettings').disabled = !!active;
        doc.getElementById('problemsettings').disabled = !!active;
        doc.getElementById('nextproblem').disabled = !!active;
    }

    function updateQuestionTypeUI(defaultType) {
        var doc = global.document;
        if (!doc) return;
        if (defaultType === 0) {
            doc.getElementById('radioChoice').checked = true;
            doc.getElementById('nextproblem').innerHTML = "下一选择题";
        } else if (defaultType === 1) {
            doc.getElementById('radioFillIn').checked = true;
            doc.getElementById('nextproblem').innerHTML = "下一填空题";
        } else if (defaultType === 2) {
            doc.getElementById('radioInfo').checked = true;
            doc.getElementById('nextproblem').innerHTML = "下一信息题";
        }
    }

    function updateAutoNextInfoUI() {
        var doc = global.document;
        var state = RD.state.DisplayState;
        if (!doc) return;
        var toggle = doc.getElementById('autoNextInfoToggle');
        var intervalInput = doc.getElementById('autoNextInfoIntervalInput');
        var enabled = state.IsAutoNextInfo == 1;
        if (toggle) {
            toggle.checked = enabled;
        }
        if (intervalInput) {
            intervalInput.value = String(state.AutoNextInfoInterval);
            intervalInput.disabled = !enabled;
        }
    }

    function applyModeLayout(mode) {
        var doc = global.document;
        var state = RD.state.DisplayState;
        if (!doc) return;

        var layouts = {
            responder: {
                title: "抢答",
                switchLabel: state.IsAutoScoring == 1 ? "切换轮答" : "切换计时",
                roundInfo: "none",
                responderBox: "grid",
                timerClass: "quiz-timer-main tabular-nums",
                responderControls: "flex",
                roundControls: "none",
                timerControls: "none"
            },
            round: {
                title: "轮答",
                switchLabel: "切换抢答",
                roundInfo: "block",
                responderBox: "grid",
                timerClass: "quiz-timer-main tabular-nums",
                responderControls: "none",
                roundControls: "flex",
                timerControls: "none"
            },
            timer: {
                title: "倒计时",
                switchLabel: "切换抢答",
                roundInfo: "none",
                responderBox: "none",
                timerClass: "quiz-timer-only-main tabular-nums",
                responderControls: "none",
                roundControls: "none",
                timerControls: "flex"
            }
        };
        var cfg = layouts[mode] || layouts.responder;
        doc.getElementById('timertitle').innerHTML = cfg.title;
        doc.getElementById('changetimermode').innerHTML = cfg.switchLabel;
        doc.getElementById('RoundInfo').style.display = cfg.roundInfo;
        doc.getElementById('Responder1').style.display = cfg.responderBox;
        doc.getElementById('Timer1').className = cfg.timerClass;
        doc.getElementById('ResponderControls').style.display = cfg.responderControls;
        doc.getElementById('RoundControls').style.display = cfg.roundControls;
        doc.getElementById('TimerControls').style.display = cfg.timerControls;
    }

    function initUI() {
        getNotyf();
        ensureAudio();
        initToasts();
        initFullscreenListeners();
        startClock();
    }

    RD.ui = {
        initUI: initUI,
        initToasts: initToasts,
        notifyError: notifyError,
        notifySuccess: notifySuccess,
        playRing: playRing,
        playTimer: playTimer,
        showToast: showToast,
        hideToast: hideToast,
        hideAllScoringToasts: hideAllScoringToasts,
        showAnswerConfirmToast: showAnswerConfirmToast,
        synchronization: synchronization,
        startClock: startClock,
        isFullScreenActive: isFullScreenActive,
        requestFullScreen: requestFullScreen,
        exitFullscreen: exitFullscreen,
        toggleFullScreen: toggleFullScreen,
        syncFullscreenButton: syncFullscreenButton,
        promptInitialFullscreen: promptInitialFullscreen,
        updateDisplayVisualState: updateDisplayVisualState,
        updateReshowButton: updateReshowButton,
        refreshTeamTableDisplay: refreshTeamTableDisplay,
        showAutoCloseWarningSwal: showAutoCloseWarningSwal,
        setResponderControlsActive: setResponderControlsActive,
        setRoundControlsActive: setRoundControlsActive,
        updateQuestionTypeUI: updateQuestionTypeUI,
        updateAutoNextInfoUI: updateAutoNextInfoUI,
        applyModeLayout: applyModeLayout
    };
})(window);
