// competition_display.js : Responder 比赛大屏模块装配与生命周期薄入口

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

(function (global) {
    "use strict";

    var RD = global.ResponderDisplay;
    if (!RD || !RD.state || !RD.ui || !RD.sync || !RD.timer || !RD.scoring || !RD.flow) {
        throw new Error('ResponderDisplay modules are not fully loaded.');
    }

    var PUBLIC_EXPORTS = [
        [RD.state, ['createInitialState', 'getCurrentModeString', 'collectSessionState', 'parseApiResponse', 'parseSessionSaveFailure']],
        [RD.ui, ['synchronization', 'isFullScreenActive', 'requestFullScreen', 'exitFullscreen', 'toggleFullScreen', 'syncFullscreenButton', 'updateDisplayVisualState', 'updateReshowButton', 'updateAutoNextInfoUI', 'refreshTeamTableDisplay', 'showAutoCloseWarningSwal']],
        [RD.sync, ['syncSession', 'applyTeamOrder', 'restoreSessionOnLoad', 'submitEndCompetition', 'EndCompetition']],
        [RD.timer, ['Sec2Time', 'Interval_setTime', 'Interval_Start', 'Interval_Stop', 'Interval_Finish', 'Interval_Counting', 'showSecondInput', 'resetResponderAndTimer', 'resumePausedFlowTimer']],
        [RD.scoring, ['postScoreUpdate', 'score_add_custom', 'score_add', 'score_sub', 'setteambuttons', 'score_edit', 'autoScoring_Correct', 'autoScoring_Incorrect', 'sortTeamsByScoresDesc', 'sortTeamsByKeyAsc']],
        [RD.flow, ['IsRoundFinished', 'RoundDelay', 'RoundFlow', 'buttonSwitchRoundFlow', 'ResponderFlow', 'SwitchResponder', 'buttonSwitchTimerMode', 'SwitchTimerMode', 'SetResponder', 'applyRenderedProblem', 'completeDrawnProblemPresentation', 'reshowLastProblem', 'RequestTargetComplexity', 'Problem', 'buttonNextProblem', 'ShowAnswer', 'ShowNextInfo', 'startAutoNextInfoForCurrentProblem', 'stopAutoNextInfoTimer']]
    ];

    PUBLIC_EXPORTS.forEach(function (entry) {
        var mod = entry[0];
        var names = entry[1];
        names.forEach(function (name) {
            if (typeof mod[name] === 'function') {
                global[name] = mod[name];
            }
        });
    });

    global.onbeforeunload = RD.sync.handleBeforeUnload;

    if (global.document) {
        global.document.onkeydown = RD.flow.handleKeyDown;
        global.document.addEventListener('DOMContentLoaded', function () {
            RD.ui.initUI();
            RD.ui.synchronization();
            RD.scoring.initTeamButtons();
            RD.ui.updateAutoNextInfoUI();
            RD.flow.bindQuestionSettingsEvents();
            RD.sync.restoreSessionOnLoad();
            RD.ui.updateDisplayVisualState();
            RD.ui.promptInitialFullscreen();
        });
    }

    if (typeof global.addEventListener === 'function') {
        global.addEventListener('pagehide', RD.sync.sendUnloadBeacon);
    }
})(window);
