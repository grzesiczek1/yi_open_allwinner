var APP = APP || {};

APP.camera = (function($) {

    var PAGE = "camera";

    function init() {
        registerEventHandler();
        APP.settings.load(PAGE, function() {
            showWatermarkRows();
            showWatermarkImage();
        });
        fetchStatus();
    }

    function registerEventHandler() {
        $(document).on("click", '#button-save', function(e) {
            APP.settings.save(PAGE, null, '#save-status', showWatermarkRows);
        });
        $(document).on("change", '#WATERMARK', function(e) {
            showWatermarkRows();
        });
        $(document).on("change", '#OSD_TIME_POSITION, #OSD_POSITION', function(e) {
            syncCorners();
        });
        $(document).on("change", '#watermark-file', function(e) {
            if (this.files && this.files.length) uploadWatermark(this.files[0]);
        });
    }

    // Rows of the watermark for the selected type
    function showWatermarkRows() {
        var type = $('#WATERMARK').prop('value');
        $('.watermark-row').toggle(type == "text" || type == "image");
        $('.watermark-text').toggle(type == "text");
        $('.watermark-image').toggle(type == "image");
        syncCorners();
    }

    // Date and time and watermark never in the same corner (avd_conf.sh rejects
    // it): the corner of one is disabled in the other. With the watermark off its
    // position is hidden: it moves to a free corner instead.
    function syncCorners() {
        var t = $('#OSD_TIME_POSITION'), w = $('#OSD_POSITION');
        var wmOn = $('#WATERMARK').prop('value') != "off";

        if (!wmOn && t.val() == w.val())
            w.val(w.find('option').filter(function() { return this.value != t.val(); }).first().val());
        t.find('option').prop('disabled', false);
        if (wmOn) t.find('option[value="' + w.val() + '"]').prop('disabled', true);
        w.find('option').prop('disabled', false).filter('[value="' + t.val() + '"]').prop('disabled', true);
    }

    // The uploaded image (cgi-bin/watermark.sh), if there is one
    function showWatermarkImage() {
        var img = new Image();
        img.onload = function() {
            $('#watermark-img').prop('src', img.src);
            $('#watermark-preview').show();
        };
        img.onerror = function() {
            $('#watermark-preview').hide();
        };
        img.src = 'cgi-bin/watermark.sh?t=' + new Date().getTime();
    }

    // Any image the browser can read -> PNG of at most 640x320 (the limit of
    // avd), transparency kept; then uploaded
    function uploadWatermark(file) {
        var statusElem = $('#watermark-status');
        var reader = new FileReader();

        statusElem.text("Converting...");
        reader.onerror = function() {
            statusElem.text("Can't read the file");
        };
        reader.onload = function() {
            var img = new Image();
            img.onerror = function() {
                statusElem.text("Not an image the browser can read");
            };
            img.onload = function() {
                var scale = Math.min(1, 640 / img.width, 320 / img.height);
                var w = Math.max(2, Math.round(img.width * scale));
                var h = Math.max(2, Math.round(img.height * scale));
                var canvas = document.createElement('canvas');
                canvas.width = w;
                canvas.height = h;
                canvas.getContext('2d').drawImage(img, 0, 0, w, h);
                canvas.toBlob(function(blob) {
                    if (!blob) {
                        statusElem.text("Conversion failed");
                        return;
                    }
                    statusElem.text("Uploading (" + w + "x" + h + ")...");
                    $.ajax({
                        type: "POST",
                        url: 'cgi-bin/watermark.sh',
                        data: blob,
                        processData: false,
                        contentType: 'image/png',
                        dataType: "json",
                        success: function(response) {
                            if (!response || response.error !== "false") {
                                statusElem.text("Upload failed" + (response && response.description ? ": " + response.description : ""));
                                return;
                            }
                            statusElem.text("Uploaded (" + w + "x" + h + ")");
                            showWatermarkImage();
                        },
                        error: function() {
                            statusElem.text("Upload failed");
                        }
                    });
                }, 'image/png');
            };
            img.src = reader.result;
        };
        reader.readAsDataURL(file);
    }

    // go2rtc only if installed; motion tracking only on the models with motors
    function fetchStatus() {
        $.ajax({
            type: "GET",
            url: 'cgi-bin/status.json',
            dataType: "json",
            success: function(data) {
                if (data["go2rtc"] == "no")
                    $("#RTSP_ALT option[value='go2rtc']").remove();
                var ptz_enabled = ["r30gb", "r35gb", "r37gb", "r40ga", "h51ga", "h52ga", "h60ga", "q321br_lsx", "qg311r", "b091qp"];
                $(".ptz").toggle(ptz_enabled.indexOf(data["model_suffix"] || "unknown") >= 0);
            },
            error: function(response) {
                console.log('error', response);
            }
        });
    }

    return {
        init: init
    };

})(jQuery);
