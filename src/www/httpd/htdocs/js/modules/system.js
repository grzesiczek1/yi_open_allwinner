var APP = APP || {};

APP.system = (function($) {

    var PAGE = "system";

    function init() {
        $('#input-container').hide();
        registerEventHandler();
        APP.settings.load(PAGE);
        updateWiFiPage();
    }

    function registerEventHandler() {
        $(document).on("click", '#button-save', function(e) {
            var ip = $('[data-key="network.static_ip"]').prop('value');
            var mask = $('[data-key="network.static_mask"]').prop('value');
            if ((ip == "") != (mask == "")) {
                $('#save-status').text("Not saved: static IP address and subnet mask go together.");
                return;
            }
            APP.settings.save(PAGE, null, '#save-status');
        });
        $(document).on("click", '#button-save-wifi', function(e) {
            saveWiFi();
        });
        $(document).on("change", '#WIFI_ESSID', function(e) {
            toggleESSIDInput();
        });
    }

    // Wi-Fi: cgi-bin/wifi.sh (not in system.json)
    function saveWiFi() {
        var saveStatusElem;
        let configs = {};

        saveStatusElem = $('#save-wifi-status');
        saveStatusElem.text("Saving...");

        if ($('#WIFI_ESSID').prop('value') == "Other...") {
            configs["WIFI_ESSID"] = $('#WIFI_ESSID_MANUAL').prop('value')
        } else {
            configs["WIFI_ESSID"] = $('#WIFI_ESSID').prop('value');
        }
        configs["WIFI_PASSWORD"] = $('#WIFI_PASSWORD').prop('value');
        configs["WIFI_PASSWORD2"] = $('#WIFI_PASSWORD2').prop('value');

        // both passwords empty with a saved password: wifi.sh keeps the saved one
        var keep = wifiKeySaved && configs["WIFI_PASSWORD"] == "" && configs["WIFI_PASSWORD2"] == "";

        if (configs["WIFI_ESSID"] == "") {
            saveStatusElem.text("Not saved, essid is blank.");
        } else if (configs["WIFI_PASSWORD"] == "" && !keep) {
            saveStatusElem.text("Not saved, password is blank.");
        } else if (configs["WIFI_PASSWORD"] != configs["WIFI_PASSWORD2"]) {
            saveStatusElem.text("Not saved, passwords don't match.");
        } else {
            var configData = JSON.stringify(configs);
            var escapedConfigData = configData.replace(/\\/g, "\\")
                .replace(/\\"/g, '\\"');

            $.ajax({
                type: "POST",
                url: 'cgi-bin/wifi.sh?action=save',
                data: escapedConfigData,
                dataType: "json",
                success: function(response) {
                    if (!response || !response.error) {
                        saveStatusElem.text("Not saved, generic error.");
                    } else if (response.error == "true") {
                        saveStatusElem.text("Not saved, passwords don't match.");
                    } else {
                        saveStatusElem.text("Saved");
                    }
                },
                error: function(response) {
                    saveStatusElem.text("Error while saving");
                    console.log('error', response);
                }
            });
        }
    }

    // Saved configuration (wifi.sh?action=info): SSID, password set or not
    // (the password itself is never sent), etc/wpa_supplicant.conf present.
    var wifiSsid = "";
    var wifiKeySaved = false;

    function updateWiFiPage() {
        $.ajax({
            type: "GET",
            url: 'cgi-bin/wifi.sh?action=info',
            dataType: "json",
            success: function(data) {
                wifiSsid = data.ssid || "";
                wifiKeySaved = data.key === true;
                if (wifiSsid != "") {
                    $('#wifi-saved').empty().append(document.createTextNode("Saved network: "),
                        $('<span class="strong"></span>').text(wifiSsid), document.createTextNode("."));
                } else {
                    $('#wifi-saved').text("No network saved.");
                }
                if (wifiKeySaved) {
                    $('#WIFI_PASSWORD, #WIFI_PASSWORD2').attr('placeholder', '••••••••');
                    $('#wifi-key-saved').text("A password is saved: leave both fields blank to keep it.");
                }
                if (data.file === true) {
                    $('#wifi-saved').append($('<br/>'), $('<span class="strong"></span>')
                        .text("etc/wpa_supplicant.conf exists and is used instead of these settings."));
                }
                scanWiFi();
            },
            error: function(response) {
                console.log('error', response);
                scanWiFi();
            }
        });
    }

    // Networks seen by the camera; the saved one is selected (added if not seen)
    function scanWiFi() {
        $.ajax({
            type: "GET",
            url: 'cgi-bin/wifi.sh?action=scan',
            dataType: "json",
            success: function(data) {
                var sel = $('<select id="WIFI_ESSID"></select>');
                var found = false;
                for (var i = 0; i < data.wifi.length; i++) {
                    if (data.wifi[i].length > 0) {
                        sel.append($('<option></option>').attr('value', data.wifi[i]).text(data.wifi[i]));
                        if (data.wifi[i] == wifiSsid) found = true;
                    }
                }
                if (wifiSsid != "" && !found) {
                    sel.prepend($('<option></option>').attr('value', wifiSsid).text(wifiSsid + " (saved, not seen)"));
                }
                sel.append($('<option value="Other...">Other...</option>'));
                if (wifiSsid != "") sel.val(wifiSsid);
                $('#select-container').empty().append(sel);
            },
            error: function(response) {
                console.log('error', response);
            }
        });
    }

    function toggleESSIDInput() {
        if ($("#WIFI_ESSID option:selected").text() == "Other...") {
            $('#input-container').show();
        } else {
            $('#input-container').hide();
        }
    }

    return {
        init: init
    };

})(jQuery);
