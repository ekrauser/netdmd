#include "portal.h"

#include <DNSServer.h>
#include <ESP8266WebServer.h>
#include <ESP8266WiFi.h>

#include "netif_esp/protocol.h"
#include "radio.h"

namespace {

ESP8266WebServer server(80);
DNSServer dns;

// Network names come from the air: anybody nearby chooses them.
String html_escape(const String& in) {
  String out;
  out.reserve(in.length() + 8);
  for (size_t i = 0; i < in.length(); ++i) {
    const char c = in[i];
    switch (c) {
      case '&': out += F("&amp;"); break;
      case '<': out += F("&lt;"); break;
      case '>': out += F("&gt;"); break;
      case '"': out += F("&quot;"); break;
      case '\'': out += F("&#39;"); break;
      default: out += c;
    }
  }
  return out;
}

}  // namespace

void Portal::set_active(bool on) {
  if (on == active_) return;
  active_ = on;
  if (on) {
    start();
  } else {
    stop();
  }
}

void Portal::start() {
  uint8_t mac[6];
  WiFi.softAPmacAddress(mac);
  char name[24];
  snprintf(name, sizeof(name), "netdmd-setup-%02X%02X", mac[4], mac[5]);
  WiFi.mode(WIFI_AP_STA);  // the station part is what scans for networks
  WiFi.softAP(name);
  // Every name resolves to the module, so a phone opens the page by itself.
  dns.setErrorReplyCode(DNSReplyCode::NoError);
  dns.start(53, "*", WiFi.softAPIP());
  if (!routes_set_) {
    // Once: the server keeps every handler it is given.
    routes_set_ = true;
    server.on("/", HTTP_GET, [this]() { handle_root(); });
    server.on("/save", HTTP_POST, [this]() { handle_save(); });
    server.onNotFound([]() {
      server.sendHeader(F("Location"), String(F("http://")) + WiFi.softAPIP().toString() + F("/"));
      server.send(302, F("text/plain"), "");
    });
  }
  server.begin();
  WiFi.scanNetworksAsync([](int) {}, false);
}

void Portal::stop() {
  server.stop();
  dns.stop();
  WiFi.scanDelete();
  // Takes the access point away and leaves the station as it is: on if the
  // board wants the radio, off if the board has gone quiet meanwhile.
  WiFi.softAPdisconnect(true);
}

void Portal::poll() {
  if (!active_) return;
  dns.processNextRequest();
  server.handleClient();
}

void Portal::send_page(const String& message) {
  String page;
  page.reserve(1400);
  page += F("<!doctype html><html><head><meta charset=\"utf-8\">"
            "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
            "<title>netdmd WiFi setup</title></head><body>"
            "<h1>netdmd WiFi setup</h1>");
  if (message.length() != 0) {
    page += F("<p><b>");
    page += message;
    page += F("</b></p>");
  }
  page += F("<form method=\"post\" action=\"/save\">"
            "<p><label>Network name<br>"
            "<input name=\"ssid\" maxlength=\"32\" list=\"nets\" required></label></p>"
            "<datalist id=\"nets\">");
  const int found = WiFi.scanComplete();
  for (int i = 0; i < found && i < 20; ++i) {
    page += F("<option value=\"");
    page += html_escape(WiFi.SSID(i));
    page += F("\">");
  }
  page += F("</datalist>"
            "<p><label>Passphrase (empty for an open network)<br>"
            "<input name=\"pass\" type=\"password\" maxlength=\"64\"></label></p>"
            "<p><button type=\"submit\">Save</button></p></form>"
            "<p>The display joins this network when its network cable is "
            "unplugged.</p></body></html>");
  server.send(200, F("text/html"), page);
}

void Portal::handle_root() {
  if (WiFi.scanComplete() == WIFI_SCAN_FAILED) {
    WiFi.scanNetworksAsync([](int) {}, false);
  }
  send_page(String());
}

void Portal::handle_save() {
  netif_esp::Credentials c;
  const String ssid = server.arg(F("ssid"));
  const String pass = server.arg(F("pass"));
  if (!netif_esp::make_credentials(ssid.c_str(), pass.c_str(), true, &c)) {
    send_page(F("Not saved: the name must be 1 to 32 characters and the "
                "passphrase empty or 8 to 64 characters."));
    return;
  }
  server.send(200, F("text/html"),
              F("<!doctype html><html><head><meta charset=\"utf-8\">"
                "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
                "</head><body><h1>Saved</h1><p>The display is joining the "
                "network. This setup network now goes away.</p></body></html>"));
  radio_.apply_later(c, millis());
  c = netif_esp::Credentials{};
}
