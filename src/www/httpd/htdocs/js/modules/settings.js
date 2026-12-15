var APP = APP || {};

/*
 * Settings of a page (cgi-bin/get_configs.sh?page=..., set_configs.sh?page=...):
 * the elements with data-key="KEY" (names of system.json, as detect.sound.threshold)
 * show and change the key. Checkbox: true/false. data-type="number": a number.
 * data-type="time": seconds of the day shown as HH:MM. Anything else: text.
 * The camera checks every value (etc/settings_keys.json): the keys not saved are
 * listed in the status. Nothing is saved before the page has its values (the empty
 * fields would overwrite the settings): the save buttons stay disabled until then.
 */
APP.settings = (function($) {

    var SAVE_BUTTONS = '#button-save, #button-save-cruise';
    var loaded = {};

    function elems(root) {
        return $(root || document).find('[data-key]');
    }

    function pad2(n) {
        return (n < 10 ? "0" : "") + n;
    }

    function show(root, values) {
        elems(root).each(function() {
            var el = $(this);
            var key = el.attr('data-key');
            if (!values.hasOwnProperty(key))
                return;
            var v = values[key];
            if (el.is(':checkbox')) {
                el.prop('checked', v === true);
            } else if (el.attr('data-type') == "time") {
                var s = parseInt(v, 10) || 0;
                if (s >= 86400)
                    el.prop('value', "24:00");
                else
                    el.prop('value', pad2(Math.floor(s / 3600)) + ":" + pad2(Math.floor(s / 60) % 60));
            } else {
                el.prop('value', (v === null || v === undefined) ? "" : String(v));
            }
        });
    }

    function collect(root) {
        var configs = {};
        elems(root).each(function() {
            var el = $(this);
            var key = el.attr('data-key');
            var type = el.attr('data-type');
            var v;
            if (el.is(':checkbox')) {
                v = el.prop('checked');
            } else if (type == "time") {
                var m = /^(\d{1,2}):(\d{2})$/.exec(el.prop('value'));
                v = m ? parseInt(m[1], 10) * 3600 + parseInt(m[2], 10) * 60 : el.prop('value');
            } else if (type == "number") {
                v = el.prop('value').replace(",", ".");
                if (v !== "" && !isNaN(Number(v)))
                    v = Number(v);
            } else {
                v = el.prop('value');
            }
            configs[key] = v;
        });
        return configs;
    }

    // load(page, done): fill the page; done(values) after
    function load(page, done) {
        var loadingStatusElem = $('#loading-status');
        loadingStatusElem.text("Loading...");
        loaded[page] = false;
        $(SAVE_BUTTONS).prop('disabled', true);

        $.ajax({
            type: "GET",
            url: 'cgi-bin/get_configs.sh?page=' + page,
            dataType: "json",
            success: function(values) {
                if (values.error) {
                    loadingStatusElem.text("Error while loading");
                    return;
                }
                loadingStatusElem.fadeOut(500);
                show(null, values);
                loaded[page] = true;
                $(SAVE_BUTTONS).prop('disabled', false);
                if (done)
                    done(values);
            },
            error: function(response) {
                loadingStatusElem.text("Error while loading");
                console.log('error', response);
            }
        });
    }

    // save(page, root, statusElem, done): save the keys of the elements under root
    function save(page, root, statusElem, done) {
        statusElem = $(statusElem || '#save-status');
        if (!loaded[page]) {
            statusElem.text("Not saved: the settings are not loaded yet");
            return;
        }
        var configs = collect(root);
        statusElem.text("Saving...");

        $.ajax({
            type: "POST",
            url: 'cgi-bin/set_configs.sh?page=' + page,
            data: JSON.stringify(configs),
            dataType: "json",
            success: function(response) {
                if (!response || response.error !== "false") {
                    statusElem.text("Error while saving");
                    return;
                }
                if (response.rejected && response.rejected.length)
                    statusElem.text("Not saved (value not valid): " + response.rejected.join(", "));
                else
                    statusElem.text("Saved");
                // show what the camera saved
                $.ajax({
                    type: "GET",
                    url: 'cgi-bin/get_configs.sh?page=' + page,
                    dataType: "json",
                    success: function(values) {
                        show(root, values);
                        if (done)
                            done(values);
                    }
                });
            },
            error: function(response) {
                statusElem.text("Error while saving");
                console.log('error', response);
            }
        });
    }

    return {
        load: load,
        save: save,
        show: show,
        collect: collect
    };

})(jQuery);
