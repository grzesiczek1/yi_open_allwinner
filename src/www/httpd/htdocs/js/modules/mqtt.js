var APP = APP || {};

APP.mqtt = (function($) {

    var PAGE = "mqtt";

    function init() {
        $(document).on("click", '#button-save', function(e) {
            APP.settings.save(PAGE, null, '#save-status');
        });
        APP.settings.load(PAGE);
    }

    return {
        init: init
    };

})(jQuery);
