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
})();
