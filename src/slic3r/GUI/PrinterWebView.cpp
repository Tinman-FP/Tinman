#include "PrinterWebView.hpp"

#include "PrinterWebViewAuth.hpp"
#include "PrinterWebViewCamera.hpp"
#include "PrinterWebViewHandler.hpp"
#include "I18N.hpp"
#include "GUI.hpp"
#include "DeviceManager.hpp"
#include "DeviceCore/DevManager.h"
#include "MediaPlayCtrl.h"
#include "SkipObjectDialog.hpp"

#include "slic3r/GUI/PrinterWebView.hpp"
#include "slic3r/Utils/FibreSeekSendChecks.hpp"
#include "slic3r/Utils/Moonraker.hpp"
#include "slic3r/Utils/SkipObjects.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include "slic3r/GUI/wxMediaCtrl3.h"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include <slic3r/GUI/Widgets/WebView.hpp>
#include <slic3r/GUI/Widgets/WebViewHostDialog.hpp>

#include "libslic3r_version.h"
#include <libslic3r/PrintConfig.hpp>
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Preset.hpp"

#include <boost/algorithm/string.hpp>
#include <boost/asio.hpp>
#include <boost/log/trivial.hpp>
#include <boost/filesystem/path.hpp>

#include <nlohmann/json.hpp>

#include <wx/event.h>
#include <wx/panel.h>
#include <wx/gdicmn.h>
#include <wx/log.h>
#include <wx/msgdlg.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/textdlg.h>
#include <wx/toolbar.h>
#include <wx/uri.h>
#include <wx/utils.h>
#include <wx/webview.h>

#include <algorithm>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

class wxWindow;

#ifdef __linux__
#include <webkit2/webkit2.h>
#endif

namespace Slic3r {
namespace GUI {

namespace {

bool active_printer_is_seeker3()
{
    if (wxGetApp().preset_bundle == nullptr)
        return false;
    const auto* model = wxGetApp().preset_bundle->printers.get_edited_preset().config.option<ConfigOptionString>("printer_model");
    return model != nullptr && FibreSeekSend::is_seeker3_model(model->value);
}

bool active_printer_is_prusa()
{
    if (DeviceManager* device_manager = wxGetApp().getDeviceManager()) {
        if (MachineObject* machine = device_manager->get_selected_machine()) {
            const std::string identity = machine->get_dev_name() + " " + machine->printer_type + " " +
                                         machine->get_dev_id() + " " + machine->get_dev_ip();
            return boost::algorithm::icontains(identity, "prusa");
        }
    }

    if (wxGetApp().preset_bundle == nullptr)
        return false;

    const Preset& preset = wxGetApp().preset_bundle->printers.get_edited_preset();
    std::string identity = preset.name;
    for (const char* key : {"printer_model", "printer_settings_id", "printer_vendor"}) {
        if (preset.config.has(key))
            identity += " " + preset.config.opt_string(key);
    }
    return boost::algorithm::icontains(identity, "prusa");
}

std::string host_from_printer_url(const std::string& url) { return printer_url_authority(url).host; }

// Like the host type, a PrusaLink user and password come from the selected printer's connection,
// and they answer only that printer's own sign-in challenge.
PrinterWebViewCredentials active_printer_credentials()
{
    if (wxGetApp().preset_bundle == nullptr)
        return {};
    return printer_webview_credentials(wxGetApp().preset_bundle->printers.get_edited_preset().config);
}

std::string normalized_printer_endpoint(std::string url)
{
    boost::algorithm::trim(url);
    if (url.empty())
        return {};

    std::string scheme = "http";
    const size_t scheme_end = url.find("://");
    if (scheme_end != std::string::npos) {
        scheme = url.substr(0, scheme_end);
        url.erase(0, scheme_end + 3);
    }
    boost::algorithm::to_lower(scheme);

    const size_t authority_end = url.find_first_of("/?#");
    if (authority_end != std::string::npos)
        url.resize(authority_end);
    const size_t at = url.rfind('@');
    if (at != std::string::npos)
        url.erase(0, at + 1);
    boost::algorithm::to_lower(url);

    // Treat the implicit HTTP port and explicit default ports alike while
    // preserving non-default ports, which can identify a different service.
    if ((scheme == "http" && boost::algorithm::iends_with(url, ":80")) ||
        (scheme == "https" && boost::algorithm::iends_with(url, ":443")))
        url.erase(url.rfind(':'));

    return url.empty() ? std::string() : scheme + "://" + url;
}

bool is_legacy_router_path(std::string url)
{
    boost::algorithm::trim(url);
    const size_t scheme_end = url.find("://");
    const size_t path_start = url.find('/', scheme_end == std::string::npos ? 0 : scheme_end + 3);
    if (path_start == std::string::npos)
        return false;

    std::string path = url.substr(path_start);
    const size_t suffix = path.find_first_of("?#");
    if (suffix != std::string::npos)
        path.resize(suffix);
    boost::algorithm::to_lower(path);

    // These are Netgear/Orbi administration pages, never printer UI routes.
    // WKWebView can synthesize them on an IP-address origin even after its
    // network cache and website data have been rebuilt. If allowed, the
    // navigation suspends all active Mainsail/Moonraker WebSockets.
    return path == "/top.html" || path == "/accesscontrol_show.htm";
}

std::vector<std::string> discover_rtsp_hosts(const std::string& printer_host)
{
    boost::system::error_code ec;
    const auto printer_address = boost::asio::ip::address_v4::from_string(printer_host, ec);
    if (ec)
        return {};

    boost::asio::io_context io;
    std::mutex results_mutex;
    std::vector<std::string> results;
    const auto network = printer_address.to_ulong() & 0xffffff00UL;

    for (unsigned int suffix = 1; suffix < 255; ++suffix) {
        const auto address = boost::asio::ip::address_v4(network | suffix);
        auto socket = std::make_shared<boost::asio::ip::tcp::socket>(io);
        auto timer  = std::make_shared<boost::asio::steady_timer>(io);
        timer->expires_after(std::chrono::milliseconds(1200));
        timer->async_wait([socket](const boost::system::error_code& timer_error) {
            if (!timer_error) {
                boost::system::error_code ignored;
                socket->cancel(ignored);
            }
        });
        socket->async_connect(boost::asio::ip::tcp::endpoint(address, 554),
            [socket, timer, address, &results, &results_mutex](const boost::system::error_code& connect_error) {
                boost::system::error_code ignored;
                timer->cancel(ignored);
                socket->close(ignored);
                if (!connect_error) {
                    std::lock_guard<std::mutex> lock(results_mutex);
                    results.push_back(address.to_string());
                }
            });
    }

    io.run();
    std::sort(results.begin(), results.end());
    return results;
}

} // namespace

#ifdef __linux__
// Workaround for #7210: WebKitGTK crashes on vue-resize's hidden <object> probe used by
// older Fluidd/Mainsail pages. Swap that <object> for a <div> shim at appendChild time
// and bridge resize events through a fake contentDocument.defaultView so vue-resize keeps
// working. Workaround proposed by @VittC.
static void inject_vue_resize_workaround(wxWebView *webView)
{
    webView->AddUserScript(
        "(function() {"
        "  'use strict';"
        "  function isVueResizeObject(el) {"
        "    return el && el.tagName === 'OBJECT'"
        "        && el.type === 'text/html'"
        "        && el.getAttribute('aria-hidden') === 'true'"
        "        && el.getAttribute('tabindex') === '-1';"
        "  }"
        "  function isResizeObserverParent(p) {"
        "    return p && p.classList && p.classList.contains('resize-observer');"
        "  }"
        "  function makeShim(orig, parentForRO) {"
        "    var shim = document.createElement('div');"
        "    shim.setAttribute('aria-hidden', 'true');"
        "    shim.setAttribute('tabindex', '-1');"
        "    shim.style.display = 'none';"
        "    var fakeWin = document.createElement('div');"
        "    var ro = null;"
        "    var origRemoveEL = fakeWin.removeEventListener.bind(fakeWin);"
        "    fakeWin.removeEventListener = function(type, fn, opts) {"
        "      origRemoveEL(type, fn, opts);"
        "      if (type === 'resize' && ro) { ro.disconnect(); ro = null; }"
        "    };"
        "    Object.defineProperty(shim, 'contentDocument', {"
        "      configurable: true,"
        "      get: function() { return { defaultView: fakeWin }; }"
        "    });"
        "    Object.defineProperty(shim, 'contentWindow', {"
        "      configurable: true,"
        "      get: function() { return fakeWin; }"
        "    });"
        "    if (typeof orig.onload === 'function') { shim.onload = orig.onload; }"
        "    queueMicrotask(function() {"
        "      if (parentForRO && typeof ResizeObserver !== 'undefined') {"
        "        ro = new ResizeObserver(function() {"
        "          fakeWin.dispatchEvent(new Event('resize'));"
        "        });"
        "        ro.observe(parentForRO);"
        "      }"
        "      if (typeof shim.onload === 'function') {"
        "        try { shim.onload(new Event('load')); } catch (e) {}"
        "      }"
        "      shim.dispatchEvent(new Event('load'));"
        "    });"
        "    return shim;"
        "  }"
        "  var origAppend = Node.prototype.appendChild;"
        "  Node.prototype.appendChild = function(child) {"
        "    if (isResizeObserverParent(this) && isVueResizeObject(child)) {"
        "      return origAppend.call(this, makeShim(child, this));"
        "    }"
        "    return origAppend.call(this, child);"
        "  };"
        "  var origInsertBefore = Node.prototype.insertBefore;"
        "  Node.prototype.insertBefore = function(child, ref) {"
        "    if (isResizeObserverParent(this) && isVueResizeObject(child)) {"
        "      return origInsertBefore.call(this, makeShim(child, this), ref);"
        "    }"
        "    return origInsertBefore.call(this, child, ref);"
        "  };"
        "  console.log('[vr-fix] vue-resize WebKitGTK patch active');"
        "})();",
        wxWEBVIEW_INJECT_AT_DOCUMENT_START
    );
}
#endif

// The strings of the page shown when the printer has no connection set up
// (resources/web/orca/missing_connection.html), keyed by its data-i18n ids.
static void add_page_strings(wxWebView *webView)
{
    const nlohmann::json strings = {
        {"printer_connection", _u8L("Printer Connection")},
        {"printer_connection_setup", _u8L("Please set up your printer connection to view the device.")},
    };
    webView->AddUserScript(wxString::FromUTF8(WebViewHostDialog::localized_strings_script(strings)));
}

PrinterWebView::PrinterWebView(wxWindow *parent)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize)
    , m_browser(nullptr)
    , m_prusa_camera_panel(nullptr)
    , m_prusa_camera_title(nullptr)
    , m_prusa_camera_media(nullptr)
    , m_prusa_camera_player(nullptr)
    , m_prusa_camera_refresh(nullptr)
    , m_prusa_camera_settings(nullptr)
    , m_skip_panel(nullptr)
    , m_zoomFactor(100)
    , m_apikey()
    , m_apikey_sent(false)
    , m_url_deferred()
    , m_requested_endpoint()
    , m_handler(std::make_unique<PrinterWebViewHandler>(*this))
    , m_prusa_camera_token(std::make_shared<int>(0))
    , m_prusa_camera_generation(0)
 {

    wxBoxSizer* topsizer = new wxBoxSizer(wxVERTICAL);

    m_prusa_camera_panel = new wxPanel(this);
    m_prusa_camera_panel->SetBackgroundColour(*wxBLACK);
    wxBoxSizer* camera_sizer = new wxBoxSizer(wxVERTICAL);
    wxPanel* camera_header = new wxPanel(m_prusa_camera_panel);
    camera_header->SetBackgroundColour(*wxWHITE);
    wxBoxSizer* camera_header_sizer = new wxBoxSizer(wxHORIZONTAL);
    m_prusa_camera_title = new wxStaticText(camera_header, wxID_ANY, _L("Printer Camera"));
    m_prusa_camera_title->SetFont(wxGetApp().bold_font());
    m_prusa_camera_refresh = new Button(camera_header, "", "refresh", wxBORDER_NONE, 16);
    m_prusa_camera_refresh->SetToolTip(_L("Find camera"));
    m_prusa_camera_settings = new Button(camera_header, "", "settings", wxBORDER_NONE, 16);
    m_prusa_camera_settings->SetToolTip(_L("Camera address"));
    camera_header_sizer->Add(m_prusa_camera_title, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(12));
    camera_header_sizer->AddStretchSpacer();
    camera_header_sizer->Add(m_prusa_camera_refresh, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(4));
    camera_header_sizer->Add(m_prusa_camera_settings, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    camera_header->SetSizer(camera_header_sizer);

    m_prusa_camera_media = new wxMediaCtrl3(m_prusa_camera_panel);
    m_prusa_camera_media->SetMinSize(wxSize(-1, FromDIP(260)));
    m_prusa_camera_player = new MediaPlayCtrl(m_prusa_camera_panel, m_prusa_camera_media,
                                               wxDefaultPosition, wxSize(-1, FromDIP(40)));
    camera_sizer->Add(camera_header, 0, wxEXPAND);
    camera_sizer->Add(m_prusa_camera_media, 1, wxEXPAND);
    camera_sizer->Add(m_prusa_camera_player, 0, wxEXPAND);
    m_prusa_camera_panel->SetSizer(camera_sizer);
    m_prusa_camera_panel->Hide();

    m_prusa_camera_refresh->Bind(wxEVT_COMMAND_BUTTON_CLICKED, [this](wxCommandEvent&) {
        start_prusa_camera_discovery();
    });
    m_prusa_camera_settings->Bind(wxEVT_COMMAND_BUTTON_CLICKED, [this](wxCommandEvent&) {
        prompt_for_prusa_camera_url();
    });

    m_skip_panel = new wxPanel(this);
    m_skip_panel->SetBackgroundColour(*wxWHITE);
    auto* skip_button = new Button(m_skip_panel, _L("Skip Object"), "print_control_partskip", 0, 16);
    skip_button->SetStyle(ButtonStyle::Regular, ButtonType::Compact);
    skip_button->SetToolTip(_L("Leave out an object that failed, and go on printing the others"));
    skip_button->Bind(wxEVT_COMMAND_BUTTON_CLICKED, [this](wxCommandEvent&) { skip_object(); });
    auto* skip_sizer = new wxBoxSizer(wxHORIZONTAL);
    skip_sizer->AddStretchSpacer();
    skip_sizer->Add(skip_button, 0, wxALIGN_CENTER_VERTICAL | wxALL, FromDIP(5));
    m_skip_panel->SetSizer(skip_sizer);
    m_skip_panel->Hide();

      // Create the webview
    create_browser();
    m_reset_on_show = WebView::NeedsRecreateOnShow();

    SetSizer(topsizer);

    topsizer->Add(m_prusa_camera_panel, 0, wxEXPAND);
    topsizer->Add(m_skip_panel, 0, wxEXPAND);
    topsizer->Add(m_browser, wxSizerFlags().Expand().Proportion(1));

    // Log backend information
    /* m_browser->GetUserAgent() may lead crash
    if (wxGetApp().get_mode() == comDevelop) {
        wxLogMessage(wxWebView::GetBackendVersionInfo().ToString());
        wxLogMessage("Backend: %s Version: %s", m_browser->GetClassInfo()->GetClassName(),
            wxWebView::GetBackendVersionInfo().ToString());
        wxLogMessage("User Agent: %s", m_browser->GetUserAgent());
    }
    */

    //Connect the idle events
    Bind(wxEVT_CLOSE_WINDOW, &PrinterWebView::OnClose, this);

 }

PrinterWebView::~PrinterWebView()
{
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " Start";
    SetEvtHandlerEnabled(false);
    m_prusa_camera_token.reset();
    // Tinman: like StatusBasePanel, delete the player before its wxMediaCtrl3 sibling; child
    // destruction would destroy the media control first and the player's destructor uses it.
    delete m_prusa_camera_player;
    m_prusa_camera_player = nullptr;
    m_handler.reset();

    // Destroy the webview
    if(m_browser){
        m_browser->Destroy();
        m_browser = nullptr;
    }


    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " End";
}

void PrinterWebView::create_browser()
{
    m_browser = WebView::CreateWebView(this, "");
    add_page_strings(m_browser);

#ifdef __linux__
    inject_vue_resize_workaround(m_browser);

    auto cookiesPath = boost::filesystem::path(data_dir() + "/cache/cookies.db");
    auto wv = static_cast<WebKitWebView*>(m_browser->GetNativeBackend());
    auto wv_ctx = webkit_web_view_get_context(wv);
    auto cookieManager = webkit_web_context_get_cookie_manager(wv_ctx);
    webkit_cookie_manager_set_persistent_storage(cookieManager, cookiesPath.c_str(), WEBKIT_COOKIE_PERSISTENT_STORAGE_SQLITE);
#endif

    m_browser->Bind(wxEVT_WEBVIEW_ERROR, &PrinterWebView::OnError, this);
    m_browser->Bind(wxEVT_WEBVIEW_NAVIGATING, &PrinterWebView::OnNavigating, this);
    m_browser->Bind(wxEVT_WEBVIEW_LOADED, &PrinterWebView::OnLoaded, this);
    m_browser->Bind(wxEVT_WEBVIEW_NEWWINDOW, &PrinterWebView::OnNewWindow, this);
    m_browser->Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, &PrinterWebView::OnScriptMessage, this);
    // WebView2 has no native view to hook the printer's sign-in into until this event.
    m_browser->Bind(wxEVT_WEBVIEW_CREATED, [this](wxWebViewEvent& evt) {
        set_printer_webview_credentials(m_browser, m_credentials);
        evt.Skip();
    });
    update_mode();
}

void PrinterWebView::reset_browser()
{
    m_browser->Destroy(); // also removes it from the sizer
    create_browser();
    GetSizer()->Add(m_browser, wxSizerFlags().Expand().Proportion(1));
    Layout();

    // OnLoaded may have cleared m_url_deferred already, so requeue the last url for Show().
    m_apikey_sent  = false;
    m_url_loaded   = false;
    m_url_deferred = m_url;
    // Tinman: SendAPIKey() no longer reloads, so install the scripts and the sign-in on the new
    // view before Show() navigates it.
    SendAPIKey();
    set_printer_webview_credentials(m_browser, m_credentials);
}

// Same lookup as create_printer_webview_handler().
static PrintHostType active_host_type()
{
    if (wxGetApp().preset_bundle == nullptr)
        return htOctoPrint;
    return wxGetApp().preset_bundle->printers.get_edited_preset().config.option<ConfigOptionEnum<PrintHostType>>("host_type")->value;
}

void PrinterWebView::load_url(wxString& url, wxString apikey)
{
//    this->Show();
//    this->Raise();
    const PrintHostType host_type = active_host_type();
    const PrinterWebViewCredentials credentials = active_printer_credentials();
    update_prusa_camera_title();
    update_skip_panel();

    // Separate machine and status event paths may express the same address
    // with a scheme, trailing slash, or API key. Reloading for those duplicate
    // requests creates overlapping WebKit/Moonraker WebSockets and makes the
    // Device tab appear to reconnect continuously. Selecting the tab requests
    // the same page again too. A host type change selects another handler, so
    // it still reloads.
    const std::string endpoint = normalized_printer_endpoint(into_u8(url));
    if (!endpoint.empty() && endpoint == m_requested_endpoint && host_type == m_host_type) {
        // An empty credential on a duplicate event must not erase one already
        // installed. If a real credential arrives later, install it once and
        // perform the single reload required for WebView user scripts.
        const bool credential_changed = !apikey.IsEmpty() && apikey != m_apikey;
        if (credential_changed) {
            m_apikey = apikey;
            m_apikey_sent = false;
            SendAPIKey();
        }
        // Tinman: a new PrusaLink user or password signs the page in again.
        const bool sign_in_changed = credentials != m_credentials;
        if (sign_in_changed) {
            m_credentials = credentials;
            set_printer_webview_credentials(m_browser, m_credentials);
        }
        if (credential_changed || (sign_in_changed && !credentials.empty())) {
            if (IsShown())
                m_browser->Reload();
            else if (sign_in_changed && m_url_loaded)
                m_url_deferred = m_url;
        }
        BOOST_LOG_TRIVIAL(info) << "PrinterWebView ignored duplicate endpoint " << endpoint
                                << " (credential update=" << credential_changed
                                << ", sign-in update=" << sign_in_changed << ")";
        return;
    }

    BOOST_LOG_TRIVIAL(info) << "PrinterWebView loading endpoint " << endpoint
                            << " (credential present=" << !apikey.IsEmpty()
                            << ", digest sign-in=" << !credentials.empty() << ")";

    m_requested_endpoint = endpoint;
    m_url = url;
    m_apikey = apikey;
    m_host_type = host_type;
    m_apikey_sent = false;
    m_url_loaded = false;
    m_handler = create_printer_webview_handler(*this);
    m_url_deferred = url;
    update_prusa_camera(url);

    // Install request credentials before the first navigation. Installing the
    // user script from OnLoaded() requires another full WebView reload, which
    // suspends the live Mainsail WebSockets and briefly empties the dashboard.
    SendAPIKey();
    m_credentials = credentials;
    set_printer_webview_credentials(m_browser, m_credentials);

    // Orca: IsShownOnScreen(), not IsShown(): the idle prebuild builds this view inside the hidden
    // Device tab, and a new panel counts as shown, so the page and its camera stream would start
    // before the tab is opened. Show() loads the deferred page.
    if (this->IsShownOnScreen()) {
        m_browser->LoadURL(url);
        m_url_deferred.clear();
    }
    //m_browser->SetFocus();
    UpdateState();
}

void PrinterWebView::update_prusa_camera(const wxString& printer_url)
{
    m_prusa_printer_host = host_from_printer_url(into_u8(printer_url));
    // A saved blank address means the printer has no camera; only a printer with none saved is searched.
    std::string saved_url;
    const bool  saved = wxGetApp().app_config->get("prusa_camera", m_prusa_printer_host, saved_url);
    const bool is_prusa = active_printer_is_prusa() || !saved_url.empty();
    m_prusa_camera_panel->Show(is_prusa);
    if (!is_prusa) {
        ++m_prusa_camera_generation;
        m_prusa_camera_player->SetDirectStreamURL({}, {}, {});
        Layout();
        return;
    }

    if (saved)
        set_prusa_camera_url(saved_url, false);
    else
        start_prusa_camera_discovery();
    Layout();
}

void PrinterWebView::update_prusa_camera_title()
{
    // Tinman: the strip shows for every Prusa printer, so it names the selected printer's model.
    std::string model;
    if (wxGetApp().preset_bundle != nullptr) {
        const auto* option = wxGetApp().preset_bundle->printers.get_edited_preset().config.option<ConfigOptionString>("printer_model");
        if (option != nullptr)
            model = option->value;
    }
    const wxString title = model.empty() ? _L("Printer Camera") : wxString::Format(_L("%s Camera"), from_u8(model));
    if (m_prusa_camera_title->GetLabel() != title) {
        m_prusa_camera_title->SetLabel(title);
        m_prusa_camera_panel->Layout();
    }
}

void PrinterWebView::update_skip_panel()
{
    const bool show = wxGetApp().preset_bundle != nullptr &&
                      can_skip_objects(wxGetApp().preset_bundle->printers.get_edited_preset().config);
    if (m_skip_panel->IsShown() != show) {
        m_skip_panel->Show(show);
        Layout();
    }
}

void PrinterWebView::skip_object()
{
    const PresetBundle& bundle  = *wxGetApp().preset_bundle;
    Preset              printer = bundle.printers.get_edited_preset();
    if (!can_skip_objects(printer.config)) // Its connection has been changed since the page was loaded
        return update_skip_panel();
    const std::string name = bundle.physical_printers.has_selection() ? bundle.physical_printers.get_selected_printer_name() : printer.name;
    // The printer answers Moonraker's requests under the OctoPrint host type too.
    SkipObjectDialog(this, Moonraker(&printer.config), from_u8(name),
                     BoundingBoxf(printer.config.option<ConfigOptionPoints>("printable_area")->values))
        .ShowModal();
}

void PrinterWebView::set_prusa_camera_url(const std::string& camera_url, bool persist)
{
    const std::string normalized = normalize_prusa_camera_url(camera_url);
    m_prusa_camera_url = normalized;
    if (persist && !m_prusa_printer_host.empty()) {
        wxGetApp().app_config->set("prusa_camera", m_prusa_printer_host, normalized);
        wxGetApp().app_config->save();
    }

    const std::string identity = "prusa-camera:" + m_prusa_printer_host;
    m_prusa_camera_player->SetDirectStreamURL(normalized, identity,
        normalized.empty() ? _L("No camera set for this printer. Find camera or Camera address adds one.") : wxString());
}

void PrinterWebView::play_prusa_camera()
{
    // The player starts a stream only while it is on screen, so a camera set while the Device tab was
    // hidden (another printer selected from Prepare) starts here, once the tab shows. Same address,
    // same printer: SetDirectStreamURL only plays it if it isn't playing.
    if (m_prusa_camera_url.empty() || !m_prusa_camera_panel->IsShown() || !m_prusa_camera_panel->IsShownOnScreen())
        return;
    m_prusa_camera_player->SetDirectStreamURL(m_prusa_camera_url, "prusa-camera:" + m_prusa_printer_host, wxString());
}

void PrinterWebView::start_prusa_camera_discovery()
{
    if (m_prusa_printer_host.empty()) {
        set_prusa_camera_url({}, false);
        return;
    }

    const std::uint64_t generation = ++m_prusa_camera_generation;
    const std::string printer_host = m_prusa_printer_host;
    const std::weak_ptr<int> token = m_prusa_camera_token;
    m_prusa_camera_player->SetDirectStreamURL({}, "prusa-camera:" + printer_host,
                                               _L("Searching for Buddy3D camera..."));

    std::thread([this, token, generation, printer_host] {
        const std::vector<std::string> hosts = discover_rtsp_hosts(printer_host);
        if (token.expired())
            return;
        wxGetApp().CallAfter([this, token, generation, hosts] {
            if (token.expired() || generation != m_prusa_camera_generation)
                return;
            const AppConfig*           config = wxGetApp().app_config;
            const PrusaCameraDiscovery found  = choose_discovered_prusa_camera(hosts,
                config->has_section("prusa_camera") ? config->get_section("prusa_camera") : std::map<std::string, std::string>{},
                m_prusa_printer_host);
            if (!found.url.empty()) {
                set_prusa_camera_url(found.url, true);
            } else if (found.available > 1) {
                m_prusa_camera_player->SetDirectStreamURL({}, "prusa-camera:" + m_prusa_printer_host,
                    _L("Multiple camera streams found. Set the Buddy3D camera address."));
            } else if (found.other_printers > 0) {
                m_prusa_camera_player->SetDirectStreamURL({}, "prusa-camera:" + m_prusa_printer_host,
                    _L("Only other printers' cameras found. Set this printer's camera address."));
            } else {
                m_prusa_camera_player->SetDirectStreamURL({}, "prusa-camera:" + m_prusa_printer_host,
                    _L("Buddy3D stream not found. Enable Local RTSP in Prusa App, then refresh."));
            }
        });
    }).detach();
}

void PrinterWebView::prompt_for_prusa_camera_url()
{
    wxTextEntryDialog dialog(this,
        _L("Enter the Buddy3D Local RTSP address or camera IP address. Leave it blank if this printer has no camera."),
        m_prusa_camera_title->GetLabel(), from_u8(m_prusa_camera_url));
    if (dialog.ShowModal() != wxID_OK)
        return;

    const std::string normalized = normalize_prusa_camera_url(into_u8(dialog.GetValue()));
    if (!normalized.empty() && !boost::algorithm::istarts_with(normalized, "rtsp://") &&
        !boost::algorithm::istarts_with(normalized, "rtsps://")) {
        wxMessageBox(_L("Enter an RTSP address or camera IP address."), m_prusa_camera_title->GetLabel(),
                     wxOK | wxICON_WARNING, this);
        return;
    }
    ++m_prusa_camera_generation;
    set_prusa_camera_url(normalized, true);
}

bool PrinterWebView::Show(bool show)
{
    BOOST_LOG_TRIVIAL(info) << "PrinterWebView::Show(" << show << ")"
                            << " deferred=" << !m_url_deferred.empty()
                            << " previously_shown=" << IsShown();
    if (show && std::exchange(m_reset_on_show, false))
        reset_browser();
    if (show && !m_url_deferred.empty()) {
        wxString url = m_url_deferred;
        m_url_deferred.clear();
        m_browser->LoadURL(url);
    }
    const bool changed = wxPanel::Show(show);
    // After the tab's own show, when the strip is on screen.
    if (show)
        CallAfter([this] { play_prusa_camera(); });
    return changed;
}

void PrinterWebView::reload()
{
    BOOST_LOG_TRIVIAL(info) << "PrinterWebView::reload explicit reload";
    m_browser->Reload();
}

void PrinterWebView::reload_after_upload()
{
    // A hidden page, or one whose first load is still pending, is loaded fresh when shown.
    if (!IsShownOnScreen() || !m_url_loaded || !m_url_deferred.empty())
        return;
    BOOST_LOG_TRIVIAL(info) << "PrinterWebView reloading after an upload";
    m_browser->Reload();
}

void PrinterWebView::update_mode()
{
    m_browser->EnableAccessToDevTools(wxGetApp().app_config->get_bool("developer_mode"));
}

/**
 * Method that retrieves the current state from the web control and updates the
 * GUI the reflect this current state.
 */
void PrinterWebView::UpdateState() {
  // SetTitle(m_browser->GetCurrentTitle());

}

void PrinterWebView::OnClose(wxCloseEvent& evt)
{
    this->Hide();
}

void PrinterWebView::SendAPIKey()
{
    if (m_apikey_sent)
        return;
    m_apikey_sent   = true;
    wxString script;
    if (!m_apikey.IsEmpty()) {
        // Tinman: the key as a JSON string literal (ASCII only), so a quote, backslash or line
        // break in it can't end the string or change the script.
        script = wxString::Format(R"(
    // Check if window.fetch exists before overriding
    if (window.fetch) {
        const originalFetch = window.fetch;
        window.fetch = function(input, init = {}) {
            init.headers = init.headers || {};
            init.headers['X-API-Key'] = %s;
            return originalFetch(input, init);
        };
    }
)",
                                  wxString::FromUTF8(nlohmann::json(into_u8(m_apikey)).dump(-1, ' ', true)));
    }
    m_browser->RemoveAllUserScripts();
    
    // RemoveAllUserScripts causes WebView to forget about our script message handler, 
    // so re-add it here.
    m_browser->RemoveScriptMessageHandler("wx");
    // Mark before adding: on WKWebView the add yields in RunScript() after registering "wx",
    // and CreateWebView()'s deferred add, if it runs in that yield, would register it again.
    WebView::MarkScriptMessageHandlerAdded(m_browser);
    if (!m_browser->AddScriptMessageHandler("wx"))
        wxLogError("Could not add script message handler");

#ifdef __linux__
    // Re-inject the vue-resize/WebKitGTK workaround that RemoveAllUserScripts just cleared.
    inject_vue_resize_workaround(m_browser);
#endif
    add_page_strings(m_browser);
    if (active_printer_is_seeker3())
        m_browser->AddUserScript(wxString::FromUTF8(seeker_camera_page_script()));

    if (!script.IsEmpty())
        m_browser->AddUserScript(script);
}

void PrinterWebView::OnError(wxWebViewEvent &evt)
{
    auto e = "unknown error";
    switch (evt.GetInt()) {
      case wxWEBVIEW_NAV_ERR_CONNECTION:
        e = "wxWEBVIEW_NAV_ERR_CONNECTION";
        break;
      case wxWEBVIEW_NAV_ERR_CERTIFICATE:
        e = "wxWEBVIEW_NAV_ERR_CERTIFICATE";
        break;
      case wxWEBVIEW_NAV_ERR_AUTH:
        e = "wxWEBVIEW_NAV_ERR_AUTH";
        break;
      case wxWEBVIEW_NAV_ERR_SECURITY:
        e = "wxWEBVIEW_NAV_ERR_SECURITY";
        break;
      case wxWEBVIEW_NAV_ERR_NOT_FOUND:
        e = "wxWEBVIEW_NAV_ERR_NOT_FOUND";
        break;
      case wxWEBVIEW_NAV_ERR_REQUEST:
        e = "wxWEBVIEW_NAV_ERR_REQUEST";
        break;
      case wxWEBVIEW_NAV_ERR_USER_CANCELLED:
        e = "wxWEBVIEW_NAV_ERR_USER_CANCELLED";
        break;
      case wxWEBVIEW_NAV_ERR_OTHER:
        e = "wxWEBVIEW_NAV_ERR_OTHER";
        break;
      }
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(": error loading page %1% %2% %3% %4%") %evt.GetURL() %evt.GetTarget() %e %evt.GetString();
}

void PrinterWebView::OnNavigating(wxWebViewEvent& evt)
{
    const std::string url = into_u8(evt.GetURL());
    if (!m_requested_endpoint.empty() &&
        normalized_printer_endpoint(url) == m_requested_endpoint &&
        is_legacy_router_path(url)) {
        BOOST_LOG_TRIVIAL(warning) << "PrinterWebView blocked invalid legacy-router navigation " << url
                                   << " target=" << into_u8(evt.GetTarget());
        evt.Veto();
    }
}

void PrinterWebView::OnLoaded(wxWebViewEvent& evt)
{
    // The web view's initial empty document (about:blank on WebKit) is not the requested page.
    if (evt.GetURL().IsEmpty() || evt.GetURL() == "about:blank")
        return;
    BOOST_LOG_TRIVIAL(info) << "PrinterWebView::OnLoaded " << into_u8(evt.GetURL());
    //ORCA: url loaded successfully, safe to clear
    m_url_deferred.clear();
    m_url_loaded = true;
    SendAPIKey();
  
    if (m_handler != nullptr) {
        m_handler->on_loaded(evt);
        return;
    }
}

void PrinterWebView::OnNewWindow(wxWebViewEvent& evt)
{
  const wxString url = evt.GetURL();
  if (!url.empty())
    wxLaunchDefaultBrowser(url);
  evt.Veto();
}

void PrinterWebView::OnScriptMessage(wxWebViewEvent& evt)
{
  if (m_handler != nullptr)
    m_handler->on_script_message(evt);
}


} // GUI
} // Slic3r
