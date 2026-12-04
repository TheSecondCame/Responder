(function () {
    "use strict";

    var pinInput = document.getElementById("pin");
    if (pinInput) {
        pinInput.addEventListener("input", function () {
            var cleaned = this.value.replace(/\D+/g, "").slice(0, 6);
            if (this.value !== cleaned) {
                this.value = cleaned;
            }
        });
    }
})();
