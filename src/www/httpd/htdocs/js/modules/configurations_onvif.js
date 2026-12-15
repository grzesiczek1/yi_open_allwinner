var APP = APP || {};

APP.configurations_onvif = (function($) {

    var PAGE = "onvif";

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
