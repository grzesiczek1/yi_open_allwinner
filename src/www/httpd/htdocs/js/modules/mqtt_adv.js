var APP = APP || {};

APP.mqtt_adv = (function($) {

    var PAGE = "mqtt_advertise";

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
