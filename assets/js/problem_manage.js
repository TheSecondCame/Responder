(function () {
    "use strict";

    function syncFileRequirement() {
        var action = document.querySelector('input[name="action"]:checked');
        var fileInput = document.getElementById('problemFile');
        if (!fileInput) return;
        var needFile = action && action.value !== 'dedup';
        fileInput.disabled = !needFile;
        fileInput.required = needFile;
    }

    var radios = document.querySelectorAll('input[name="action"]');
    for (var i = 0; i < radios.length; i++) {
        radios[i].addEventListener('change', syncFileRequirement);
    }
    syncFileRequirement();

    var restoreForm = document.getElementById('restoreBackupForm');
    if (restoreForm) {
        restoreForm.addEventListener('submit', function (e) {
            if (typeof Swal !== 'undefined' && typeof Swal.fire === 'function') {
                e.preventDefault();
                Swal.fire({
                    title: '确认从备份恢复题库？',
                    text: '将使用最新有效备份替换当前题库（如存在未结束或已抽题的比赛将被拦截）。',
                    icon: 'warning',
                    showCancelButton: true,
                    confirmButtonText: '确认恢复',
                    cancelButtonText: '取消'
                }).then(function (res) {
                    if (res && res.isConfirmed) {
                        restoreForm.submit();
                    }
                });
            }
        });
    }
})();
