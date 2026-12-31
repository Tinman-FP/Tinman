#include "PrinterWebViewCamera.hpp"

#include "PrinterWebViewAuth.hpp"

#include <cstddef>
#include <map>
#include <string>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>

namespace Slic3r {
namespace GUI {

std::string normalize_prusa_camera_url(std::string url)
{
    boost::algorithm::trim(url);
    if (url.empty())
        return {};
    if (!boost::algorithm::istarts_with(url, "rtsp://") &&
        !boost::algorithm::istarts_with(url, "rtsps://"))
        url = "rtsp://" + url;

    const size_t authority = url.find("://") + 3;
    if (url.find('/', authority) == std::string::npos)
        url += "/live";
    return url;
}

PrusaCameraDiscovery choose_discovered_prusa_camera(const std::vector<std::string>&          rtsp_hosts,
                                                    const std::map<std::string, std::string>& saved_cameras,
                                                    const std::string&                        printer_host)
{
    PrusaCameraDiscovery discovery;
    std::string          choice;
    for (const std::string& host : rtsp_hosts) {
        bool this_printer  = false;
        bool other_printer = false;
        for (const auto& [saved_printer, camera_url] : saved_cameras) {
            if (!camera_url.empty() && boost::algorithm::iequals(printer_url_authority(camera_url).host, host))
                (saved_printer == printer_host ? this_printer : other_printer) = true;
        }
        if (other_printer && !this_printer) {
            ++discovery.other_printers;
        } else {
            ++discovery.available;
            choice = host;
        }
    }
    if (discovery.available == 1)
        discovery.url = normalize_prusa_camera_url(choice);
    return discovery;
}

std::string seeker_camera_page_script()
{
    // Besides "enabled", the entry needs the slash after "webcam", without which the printer answers with a redirect
    // and the page stays on "Connecting", and the adaptive mode, the one that shows in WebKit.
    // The listener is added first, so the page's own handler reads the corrected data.
    return R"JS((function () {
    'use strict';
    if (window.tinmanSeekerCamera || !window.WebSocket) return;
    window.tinmanSeekerCamera = true;
    const correct = function (message) {
        const lists = [message.result].concat(message.method === 'notify_webcams_changed' ? message.params : []);
        for (const list of lists) {
            if (!list || !Array.isArray(list.webcams)) continue;
            for (const camera of list.webcams) {
                if (camera.name !== 'fibreseek_camera') continue;
                camera.enabled = true;
                for (const key of ['stream_url', 'snapshot_url'])
                    if (typeof camera[key] === 'string') camera[key] = camera[key].replace(/^\/webcam\?/, '/webcam/?');
                if (camera.service === 'mjpegstreamer') camera.service = 'mjpegstreamer-adaptive';
            }
        }
    };
    window.WebSocket = class extends window.WebSocket {
        constructor(...args) {
            super(...args);
            this.addEventListener('message', function (event) {
                if (typeof event.data !== 'string' || !event.data.includes('fibreseek_camera')) return;
                try {
                    const data = JSON.parse(event.data);
                    for (const message of Array.isArray(data) ? data : [data]) correct(message);
                    Object.defineProperty(event, 'data', { value: JSON.stringify(data) });
                } catch (error) {
                    console.warn('Tinman could not read the camera list', error);
                }
            });
        }
    };
})();)JS";
}

} // namespace GUI
} // namespace Slic3r
