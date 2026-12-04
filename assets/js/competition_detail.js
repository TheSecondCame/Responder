(function () {
    "use strict";

    function parseApiJson(rawOrXhr) {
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

    function postCompetitionAction(url, onSuccess) {
        $.ajax({
            type: 'post',
            url: url,
            dataType: 'json',
            data: '',
            success: function (res) {
                var parsed = parseApiJson(res);
                if (parsed && parsed.ok) {
                    onSuccess(parsed);
                } else {
                    Swal.fire({
                        title: "操作失败",
                        text: (parsed && parsed.error) ? parsed.error : "服务器返回未知错误",
                        icon: "error"
                    });
                }
            },
            error: function (xhr) {
                var parsed = parseApiJson(xhr);
                if (parsed && parsed.error) {
                    Swal.fire({ title: "操作失败", text: parsed.error, icon: "error" });
                } else {
                    Swal.fire({ title: "网络错误", text: "请求失败，请检查网络连接。", icon: "error" });
                }
            }
        });
    }

    window.StartCompetition = function () {
        postCompetitionAction('/main/competition/display/start?guid=' + encodeURIComponent(detailGuid), function () {
            window.location.href = '/main/competition/display?guid=' + encodeURIComponent(detailGuid);
        });
    };

    window.PauseCompetition = function () {
        Swal.fire({
            title: "暂停比赛",
            text: "确定要将比赛「" + detailName + "」设为暂停中吗？",
            icon: "warning",
            showCancelButton: true,
            confirmButtonText: "确定暂停",
            cancelButtonText: "取消"
        }).then(function (result) {
            if (result && result.isConfirmed) {
                postCompetitionAction('/main/competition/display/pause?guid=' + encodeURIComponent(detailGuid), function () {
                    window.location.reload();
                });
            }
        });
    };

    window.ResumeCompetition = function (target, openDisplay) {
        postCompetitionAction('/main/competition/display/resume?guid=' + encodeURIComponent(detailGuid) + '&target=' + encodeURIComponent(target || 'ongoing'), function () {
            if (openDisplay) {
                window.location.href = '/main/competition/display?guid=' + encodeURIComponent(detailGuid);
            } else {
                window.location.reload();
            }
        });
    };

    window.ConfirmRestoreCompetition = function (target, openDisplay) {
        Swal.fire({
            title: "确认恢复比赛？",
            text: "即将把已结束的比赛「" + detailName + "」恢复为" + (target === 'paused' ? "「暂停中」" : "「进行中」并进入大屏") + "。",
            icon: "warning",
            showCancelButton: true,
            confirmButtonText: "确认恢复",
            cancelButtonText: "取消"
        }).then(function (result) {
            if (result && result.isConfirmed) {
                window.ResumeCompetition(target, openDisplay);
            }
        });
    };

    window.FinishCompetition = function () {
        Swal.fire({
            title: "结束比赛",
            text: "确定要结束比赛「" + detailName + "」并生成最终排名吗？",
            icon: "warning",
            showCancelButton: true,
            confirmButtonColor: "#dc2626",
            confirmButtonText: "下一步",
            cancelButtonText: "取消"
        }).then(function (step1) {
            if (!step1 || !step1.isConfirmed) return;
            Swal.fire({
                title: "再次确认结束比赛？",
                text: "结束后比赛将锁定比分；如误操作可在详情页点击「恢复比赛」。",
                icon: "warning",
                showCancelButton: true,
                confirmButtonColor: "#dc2626",
                confirmButtonText: "确认结束",
                cancelButtonText: "返回"
            }).then(function (step2) {
                if (!step2 || !step2.isConfirmed) return;
                postCompetitionAction('/main/competition/display/finish?guid=' + encodeURIComponent(detailGuid), function () {
                    window.location.reload();
                });
            });
        });
    };

    window.CopyCompetition = function () {
        Swal.fire({
            title: "复制为新比赛",
            text: "将按「" + detailName + "」的队伍与题量配置创建一个新的未开赛比赛（分数与已抽题目将重置）。",
            icon: "info",
            showCancelButton: true,
            confirmButtonText: "确定复制",
            cancelButtonText: "取消"
        }).then(function (result) {
            if (!result || !result.isConfirmed) return;
            postCompetitionAction('/main/competition/copy?guid=' + encodeURIComponent(detailGuid), function (res) {
                var newGuid = (res.data && res.data.guid) ? res.data.guid : '';
                window.location.href = '/main/competition/detail?guid=' + encodeURIComponent(newGuid);
            });
        });
    };

    window.DeleteCompetition = function () {
        var returnProblems = document.getElementById('returnProblemsCheck').checked ? '1' : '0';
        postCompetitionAction('/main/competition/delete?guid=' + encodeURIComponent(detailGuid) + '&return_problems=' + returnProblems, function () {
            window.location.href = "/main";
        });
    };
})();
