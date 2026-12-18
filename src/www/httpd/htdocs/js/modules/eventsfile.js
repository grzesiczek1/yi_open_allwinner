var APP = APP || {};

function getUrlVar(key) {
    var hash;
    var hashes = window.location.href.slice(window.location.href.indexOf('?') + 1).split('&');
    for (var i = 0; i < hashes.length; i++) {
        hash = hashes[i].split('=');
        if (hash[0] == key)
            return hash[1];
    }
    return '';
}

APP.eventsfile = (function($) {

    /* records of the folder (cgi-bin/eventsfile.sh), shown again when the filter changes */
    var records = [];

    function init() {
        var filter = sessionStorage.getItem("eventsfile-filter");

        /* the filter survives the reload after a delete and the other folders */
        if (filter !== null && $('#event-filter option[value="' + filter + '"]').length) $('#event-filter').val(filter);
        updateEventsFilePage();
        registerEventHandler();
    }

    function registerEventHandler() {
        $(document).on("click", '.button-delete', function(e) {
            deleteFile();
        });
        $(document).on("click", '.button-play', function(e) {
            playFile();
        });
        $(document).on("change", '#event-filter', function(e) {
            sessionStorage.setItem("eventsfile-filter", $(this).val());
            showRecords();
        });
    }

    function deleteFile() {
        $.ajax({
            type: "GET",
            url: 'cgi-bin/eventsfiledel.sh?file=' + event.target.id.substring(14),
            dataType: "json",
            success: function(response) {
                window.location.reload();
            },
            error: function(response) {
                console.log('error', response);
            }
        });
    }

    function playFile() {
        var videoPlayer = $('#video');
        videoPlayer.attr('src', event.target.id.substring(12));
        videoPlayer.show();
        $(window).scrollTop(0);
    }

    function updateEventsFilePage() {
        $.ajax({
            type: "GET",
            url: 'cgi-bin/eventsfile.sh?dirname=' + getUrlVar('dirname'),
            dataType: "json",
            success: function(data) {
                document.getElementById("title-container").innerHTML = data.date + " - Select event";
                records = data.records;
                showRecords();
            },
            error: function(response) {
                console.log('error', response);
            }
        });
    }

    /* the table of the records of the event chosen in #event-filter ("" = all): the first
       letter of the name is the event (the second is D for the first file, C for the next ones) */
    function showRecords() {
        var filter = $('#event-filter').val();
        var dir = getUrlVar('dirname');
        var shown = 0;
        var html = "<table class=\"u-full-width padded-table\"><tbody>";

        html += "<tr><td><b>Description</b></td>";
        html += "<td><b>Thumbnail</b></td>";
        html += "<td><b>File name</b></td>";
        html += "<td><b>Play/Delete</b></td></tr>";
        for (var i = 0; i < records.length; i++) {
            var record = records[i];
            if (filter != "" && record.code.charAt(0) != filter.charAt(0)) continue;
            shown++;
            html += "<tr><td>" + "Time: " + record.time + "<br/>" +
                "Duration: " + record.duration + "<br/>" +
                "Event: " + record.event + "</td>";
            if (record.thumbfilename != "") {
                html += "<td><a href=\"record/" + dir + "/" + record.thumbfilename + "\">";
                html += "<img src=\"record/" + dir + "/" + record.thumbfilename + "\" width=\"100\"></a></td>";
            } else {
                html += "<td>No preview</td>";
            }
            html += "<td><a href=\"record/" + dir + "/" + record.filename + "\">" + record.filename + "</a></td>";
            html += "<td><input class=\"button-primary button-play\" type=\"button\" id=\"button-play-" + "record/" + dir + "/" + record.filename + "\" value=\"Play\"/><br/>";
            html += "<input class=\"button-primary button-delete\" type=\"button\" id=\"button-delete-" + dir + "/" + record.filename + "\" value=\"Delete\"/></td></tr>";
        }
        if (shown == 0) {
            html += "<tr><td>" + (records.length == 0 ? "No events in this folder" : "No events of this type in this folder") + "</td><td></td></tr>";
        }
        html += "</tbody></table>";
        document.getElementById("table-container").innerHTML = html;
    }

    return {
        init: init
    };

})(jQuery);