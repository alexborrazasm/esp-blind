#include "network.h"
#include "blind.h"
#include "display.h"
#include <Preferences.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>        // captive-portal-style redirect while on the AP
#include <PubSubClient.h>     // knolleary/PubSubClient: MQTT client
#include <ArduinoOTA.h>       // flash new firmware over WiFi, no USB cable needed
#include <esp_system.h>       // esp_random(), for the login session token

#define DEVICE_NAME          "esp-blind"
#define HA_NODE              "motorline_blinds"  // device id in Home Assistant
#define ADMIN_USER           "admin"

// Catchy default, meant to be changed: see the admin page. Same password for
// both the setup AP and the admin login, so there's only one thing to write
// down off the box.
#define DEFAULT_PASS "EspBlind2026!"

static Preferences netPrefs;
static WiFiClient wifiClient;
static PubSubClient mqtt(wifiClient);
static WebServer webAdmin(80);
static DNSServer dnsServer;
static bool apActive = false;   // true only while the fallback setup AP is on

static char cfgHostname[33]  = "";   // empty here: filled with a MAC-based default on first load
static char cfgSsid[33]      = "";
static char cfgSsidPass[65]  = "";
static char cfgMqttHost[64]  = "";
static char cfgMqttPort[6]   = "1883";
static char cfgMqttUser[32]  = "";
static char cfgMqttPass[32]  = "";
static char cfgApPass[32]    = DEFAULT_PASS;
static char cfgAdminPass[32] = DEFAULT_PASS;
static char cfgOtaPass[32]   = DEFAULT_PASS;

// Last 3 bytes of the chip's MAC, as 6 hex digits: makes the default device
// name unique per board, so two of these on the same network don't collide
// (same idea as the "ESP_XXXXXX" default Espressif itself uses).
static String shortMac() {
  uint64_t mac = ESP.getEfuseMac();
  char buf[7];
  snprintf(buf, sizeof(buf), "%06llX", (unsigned long long)(mac & 0xFFFFFFULL));
  return String(buf);
}

static void loadNetworkConfig() {
  netPrefs.begin("netcfg", true);
  netPrefs.getString("hostname", cfgHostname, sizeof(cfgHostname));
  netPrefs.getString("wifi_ssid", cfgSsid, sizeof(cfgSsid));
  netPrefs.getString("wifi_pass", cfgSsidPass, sizeof(cfgSsidPass));
  netPrefs.getString("mqtt_host", cfgMqttHost, sizeof(cfgMqttHost));
  netPrefs.getString("mqtt_port", cfgMqttPort, sizeof(cfgMqttPort));
  netPrefs.getString("mqtt_user", cfgMqttUser, sizeof(cfgMqttUser));
  netPrefs.getString("mqtt_pass", cfgMqttPass, sizeof(cfgMqttPass));
  netPrefs.getString("ap_pass",   cfgApPass,   sizeof(cfgApPass));
  netPrefs.getString("admin_pass", cfgAdminPass, sizeof(cfgAdminPass));
  netPrefs.getString("ota_pass", cfgOtaPass, sizeof(cfgOtaPass));
  netPrefs.end();
  if (cfgHostname[0] == 0) {
    (String(DEVICE_NAME "-") + shortMac()).toCharArray(cfgHostname, sizeof(cfgHostname));
  }
  if (cfgMqttPort[0] == 0) strcpy(cfgMqttPort, "1883");
  if (strlen(cfgApPass) < 8) strcpy(cfgApPass, DEFAULT_PASS);   // WPA2 needs >=8 chars
  if (cfgAdminPass[0] == 0) strcpy(cfgAdminPass, DEFAULT_PASS);
  if (cfgOtaPass[0] == 0) strcpy(cfgOtaPass, DEFAULT_PASS);
}

static void saveNetworkConfig() {
  netPrefs.begin("netcfg", false);
  netPrefs.putString("hostname", cfgHostname);
  netPrefs.putString("wifi_ssid", cfgSsid);
  netPrefs.putString("wifi_pass", cfgSsidPass);
  netPrefs.putString("mqtt_host", cfgMqttHost);
  netPrefs.putString("mqtt_port", cfgMqttPort);
  netPrefs.putString("mqtt_user", cfgMqttUser);
  netPrefs.putString("mqtt_pass", cfgMqttPass);
  netPrefs.putString("ap_pass", cfgApPass);
  netPrefs.putString("admin_pass", cfgAdminPass);
  netPrefs.putString("ota_pass", cfgOtaPass);
  netPrefs.end();
}

// Unique MQTT client id, from the device name + the ESP32's MAC address.
static String deviceId() {
  uint64_t mac = ESP.getEfuseMac();
  char buf[13];
  snprintf(buf, sizeof(buf), "%012llX", mac);
  return String(cfgHostname) + "-" + buf;
}

// ---- MQTT topics ----
// esp-blind/<hostname>/<cmnd|stat|tele>/... - a fixed product prefix so every
// device of this kind groups together in a broker's topic tree, then the
// device's own hostname to tell instances apart (change the hostname on the
// settings page and the topics move with it - one name, not two to keep in
// sync). The device index goes on the *command name* (open1, close2...),
// not as its own path segment, and every command's outcome lands on one
// shared stat/.../RESULT, not one topic per channel.
static String topicRoot()            { return String("esp-blind/") + cfgHostname + "/"; }
static String shutterCmndTopic(const char *verb, int n) { return topicRoot() + "cmnd/" + verb + n; }
static String resultTopic()          { return topicRoot() + "stat/RESULT"; }
static String teleLwtTopic()         { return topicRoot() + "tele/LWT"; }
static String teleStateTopic()       { return topicRoot() + "tele/STATE"; }

// Home Assistant MQTT discovery for every configured channel. There is no
// single combined command topic (no "cover" domain, which needs one), so
// each channel becomes 3 plain "button" entities, one per real command
// topic - a 1:1 mapping, no translation layer in between.
static void publishDiscoveryButton(int n, const char *verb, const char *label,
                                    const String &dispId, const String &lwt) {
  String configTopic = String("homeassistant/button/") + HA_NODE + "/p" + n + "_" + verb + "/config";
  String payload = String("{")
    + "\"name\":\"" + getLabel(n) + " " + label + "\","
    + "\"unique_id\":\"" + HA_NODE + "_p" + n + "_" + verb + "\","
    + "\"command_topic\":\"" + shutterCmndTopic(verb, n) + "\","
    + "\"availability_topic\":\"" + lwt + "\","
    + "\"payload_available\":\"Online\",\"payload_not_available\":\"Offline\","
    + "\"device\":{\"identifiers\":[\"" + dispId + "\"],"
    + "\"name\":\"Motorline blinds\","
    + "\"model\":\"ESP32 + CC1101 (KeeLoq/HCS200 bridge)\","
    + "\"manufacturer\":\"DIY\"}"
    + "}";
  mqtt.publish(configTopic.c_str(), payload.c_str(), true);   // retain=true
}

static void publishDiscovery() {
  String dispId = deviceId();
  String lwt = teleLwtTopic();
  for (int n = 0; n < MAX_CHANNELS; n++) {
    if (!hasIdentity(n)) continue;
    publishDiscoveryButton(n, "open",  "Open",  dispId, lwt);
    publishDiscoveryButton(n, "close", "Close", dispId, lwt);
    publishDiscoveryButton(n, "pause", "Stop",  dispId, lwt);
  }
}

// Timed auto-stop: open/close can carry a number of seconds as the payload,
// and the blind gets a "pause" automatically once that time is up, for a
// partial move instead of a full open/close. One pending timer per blind; a
// new command on the same blind replaces it.
struct PendingStop { bool active; unsigned long dueAt; };
static PendingStop pendingStops[MAX_CHANNELS] = {};

// Separate from the command topic, like Tasmota's stat/.../RESULT: a small
// JSON confirming what was actually done, not mixed into the command itself.
// The value is the same shape as the command that caused it (e.g.
// "close2"), not a "Shutter2" cover-style key - there's nothing new to learn.
static void publishResult(int n, const String &action) {
  String payload = "{\"info\":\"" + action + n + "\"}";
  mqtt.publish(resultTopic().c_str(), payload.c_str());
}

// Shared by MQTT commands and the web "manual test" buttons.
static void executeCommand(int n, const String &action, double seconds) {
  if (n < 0 || n >= MAX_CHANNELS) return;
  Serial.printf("-> P%d %s\n", n, action.c_str());
  triggerAction(n, action);

  pendingStops[n].active = false;   // a new command always cancels any pending auto-stop
  if (seconds > 0 && (action == "open" || action == "close")) {
    pendingStops[n].active = true;
    pendingStops[n].dueAt = millis() + (unsigned long)(seconds * 1000.0);
  }

  publishResult(n, action);
}

static void mqttCallback(char *topic, byte *payload, unsigned int len) {
  String t(topic);
  String msg; msg.reserve(len);
  for (unsigned int i = 0; i < len; i++) msg += (char)payload[i];
  msg.trim();

  for (int n = 0; n < MAX_CHANNELS; n++) {
    if (t == shutterCmndTopic("open", n))  { executeCommand(n, "open",  msg.length() ? msg.toFloat() : 0); return; }
    if (t == shutterCmndTopic("close", n)) { executeCommand(n, "close", msg.length() ? msg.toFloat() : 0); return; }
    if (t == shutterCmndTopic("pause", n)) { executeCommand(n, "pause", 0); return; }   // payload always ignored
  }
}

// Fires any auto-stop whose time is up; call this every networkLoop()
// regardless of MQTT connectivity, so the physical stop still happens even
// if the broker connection drops mid-timer (only the RESULT publish would be lost).
static void checkAutoStop() {
  for (int n = 0; n < MAX_CHANNELS; n++) {
    if (pendingStops[n].active && (long)(millis() - pendingStops[n].dueAt) >= 0) {
      pendingStops[n].active = false;
      Serial.printf("MQTT: auto-stop P%d after timed move\n", n);
      triggerAction(n, "pause");
      publishResult(n, "pause");
    }
  }
}

static void reconnectMqtt() {
  if (mqtt.connected()) return;
  if (cfgMqttHost[0] == 0) return;   // no broker configured: don't bother retrying
  static unsigned long lastAttempt = 0;
  if (millis() - lastAttempt < 5000) return;
  lastAttempt = millis();

  mqtt.setServer(cfgMqttHost, atoi(cfgMqttPort));
  String clientId = deviceId();
  String lwt = teleLwtTopic();
  bool ok;
  if (cfgMqttUser[0]) {
    ok = mqtt.connect(clientId.c_str(), cfgMqttUser, cfgMqttPass, lwt.c_str(), 1, true, "Offline");
  } else {
    ok = mqtt.connect(clientId.c_str(), lwt.c_str(), 1, true, "Offline");
  }
  if (ok) {
    Serial.println(F("MQTT connected."));
    mqtt.publish(lwt.c_str(), "Online", true);
    String state = String("{\"IPAddress\":\"") + WiFi.localIP().toString() + "\"}";
    mqtt.publish(teleStateTopic().c_str(), state.c_str(), true);   // Tasmota-style telemetry
    for (int n = 0; n < MAX_CHANNELS; n++) {
      if (!hasIdentity(n)) continue;
      mqtt.subscribe(shutterCmndTopic("open", n).c_str());
      mqtt.subscribe(shutterCmndTopic("close", n).c_str());
      mqtt.subscribe(shutterCmndTopic("pause", n).c_str());
    }
    publishDiscovery();
  } else {
    Serial.printf("MQTT connection to %s:%s failed (rc=%d)\n", cfgMqttHost, cfgMqttPort, mqtt.state());
  }
}

// ---- Always-on settings web page, Tasmota-style ----
// Reachable at all times on the AP's IP (192.168.4.1) when the fallback AP
// is up, and/or on the home-network IP once connected. One page for
// everything: device name, WiFi, MQTT broker, counters, manual test
// buttons, AP setup password, admin password. There is no serial command
// interface: every control path goes through here or through MQTT.

// Plain login form + session cookie instead of HTTP Basic Auth: the mini
// browser phones/laptops use for the captive portal ("Sign in to network")
// can't handle the classic browser-level auth popup and just errors out on
// a 401. A normal HTML form that POSTs credentials works fine there, same
// as it does for a real router's captive sign-in page.
static String sessionToken = "";   // empty = nobody logged in; reset on reboot (every save reboots anyway)

static bool isAuthenticatedByCookie() {
  if (sessionToken.length() == 0) return false;
  if (!webAdmin.hasHeader("Cookie")) return false;
  return webAdmin.header("Cookie").indexOf("sid=" + sessionToken) != -1;
}

// Every dynamic value (device name, SSID, passwords, ...) goes through this
// before landing in the page: without it, a value containing a quote or an
// ampersand would corrupt the HTML (and silently break saving that very
// field, exactly what happened before this existed).
static String escapeHtml(const String &s) {
  String out; out.reserve(s.length());
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    switch (c) {
      case '&':  out += "&amp;";  break;
      case '<':  out += "&lt;";   break;
      case '>':  out += "&gt;";   break;
      case '"':  out += "&quot;"; break;
      case '\'': out += "&#39;";  break;
      default:   out += c;
    }
  }
  return out;
}

// Tasmota-ish look: blue header bar, white rounded cards, big full-width
// fields/buttons, small status dots. Everything inline, no separate files:
// it's one small page, not worth a build step.
static const char ADMIN_CSS[] PROGMEM =
  ":root{color-scheme:light dark}"
  "body{font-family:Helvetica,Arial,sans-serif;background:#f2f2f2;margin:0;color:#333}"
  ".wrap{max-width:420px;margin:0 auto;padding-bottom:30px}"
  "h1{background:#1fa3ec;color:#fff;margin:0;padding:18px 16px;font-size:1.3em;text-align:center;font-weight:600}"
  ".card{background:#fff;margin:14px;padding:14px 18px;border-radius:8px;box-shadow:0 1px 4px rgba(0,0,0,.15)}"
  ".status p{margin:4px 0;font-size:0.9em}"
  ".dot{display:inline-block;width:9px;height:9px;border-radius:50%;margin-right:6px}"
  ".dot.ok{background:#2ecc71}.dot.bad{background:#e74c3c}"
  "fieldset{border:none;padding:0;margin:0 0 16px}"
  "legend{font-weight:600;color:#1fa3ec;padding:0;margin-bottom:6px;font-size:0.95em}"
  "label{display:block;font-size:0.8em;color:#777;margin-top:8px}"
  "input{width:100%;box-sizing:border-box;padding:9px;margin-top:3px;border:1px solid #ccc;"
  "border-radius:5px;font-size:1em;background:#fff;color:#333}"
  ".hint{font-size:0.78em;color:#999;margin:4px 0 0}"
  "button{width:100%;background:#1fa3ec;color:#fff;border:none;padding:13px;border-radius:5px;"
  "font-size:1.05em;margin-top:8px;cursor:pointer}"
  "button:active{background:#0f8cd4}"
  "button.danger{background:#e74c3c}button.danger:active{background:#c0392b}"
  ".pwd{position:relative}"
  ".pwd input{padding-right:38px}"
  ".pwd .eye{position:absolute;right:2px;top:3px;width:34px;height:34px;margin:0;padding:8px;"
  "background:none;border:none;color:#777}"
  ".pwd .eye:active{background:none}"
  ".counters{display:flex;gap:8px}"
  ".counters div{flex:1}"
  ".counters label{text-align:center}"
  ".counters input{text-align:center}"
  ".identity{margin:8px 0;padding-bottom:8px;border-bottom:1px solid #eee}"
  ".identity label{display:block;font-size:0.85em;color:#999;margin-bottom:3px}"
  ".identity input{font-family:monospace;font-size:0.82em;margin-top:4px}"
  ".identity input[name^=label]{font-family:inherit}"
  ".identity .row{display:flex;gap:4px}"
  ".identity .row input{width:0;flex:1;margin-top:0}"
  "@media(prefers-color-scheme:dark){.identity{border-bottom-color:#333}}"
  ".testrow{display:flex;align-items:center;gap:6px;margin:8px 0}"
  ".testrow span{flex:0 0 64px;font-size:0.85em;color:#777}"
  ".testrow form{flex:1;margin:0}"
  ".mini{width:100%;padding:8px;font-size:0.82em;margin-top:0;background:#1fa3ec}"
  ".mini.pause{background:#e67e22}"
  ".mini.resync{background:#8e44ad;flex:0 0 70px}"
  ".secinput{flex:0 0 52px;width:52px;padding:8px 4px;margin:0;text-align:center;font-size:0.82em}"
  ".apitem{padding:9px 4px;border-bottom:1px solid #eee;font-size:0.9em;cursor:pointer;"
  "display:flex;justify-content:space-between}"
  ".apitem:last-child{border-bottom:none}"
  ".apitem .rssi{color:#999;font-size:0.85em}"
  "#toast{position:fixed;left:50%;bottom:-60px;transform:translateX(-50%);z-index:999;"
  "background:#333;color:#fff;padding:10px 20px;border-radius:20px;font-size:0.88em;"
  "opacity:0;transition:bottom .25s,opacity .25s;box-shadow:0 2px 10px rgba(0,0,0,.35);"
  "max-width:85%;text-align:center}"
  "#toast.show{bottom:24px;opacity:1}"
  "@media(prefers-color-scheme:dark){"
  "body{background:#121212;color:#ddd}"
  ".card{background:#1e1e1e;box-shadow:0 1px 4px rgba(0,0,0,.5)}"
  "label{color:#999}.hint{color:#777}.testrow span{color:#999}"
  "legend{color:#4dc3ff}"
  "input{background:#2a2a2a;color:#eee;border-color:#444}"
  "h1{background:#146a99}"
  "button{background:#146a99}button:active{background:#0e527a}"
  "button.danger{background:#a33a2f}button.danger:active{background:#822e25}"
  ".pwd .eye{color:#999}"
  "#toast{background:#000;box-shadow:0 2px 10px rgba(0,0,0,.6)}"
  ".apitem{border-bottom-color:#333}"
  "}";

// Plain, minimal eye / eye-slash icons (outline style, inherits the
// surrounding text color via currentColor) for the password-reveal toggle.
static const char ICON_EYE[] PROGMEM =
  "<svg viewBox='0 0 24 24' width='18' height='18' fill='none' stroke='currentColor' "
  "stroke-width='2' stroke-linecap='round' stroke-linejoin='round'>"
  "<path d='M1 12s4-7 11-7 11 7 11 7-4 7-11 7-11-7-11-7z'/><circle cx='12' cy='12' r='3'/></svg>";

// Toggles a password field between hidden (dots) and visible, swapping the
// button's icon between the two SVGs above.
static const char PASSWORD_TOGGLE_JS[] PROGMEM =
  "var ICON_EYE=\"<svg viewBox='0 0 24 24' width='18' height='18' fill='none' stroke='currentColor' "
  "stroke-width='2' stroke-linecap='round' stroke-linejoin='round'>"
  "<path d='M1 12s4-7 11-7 11 7 11 7-4 7-11 7-11-7-11-7z'/><circle cx='12' cy='12' r='3'/></svg>\";"
  "var ICON_EYE_OFF=\"<svg viewBox='0 0 24 24' width='18' height='18' fill='none' stroke='currentColor' "
  "stroke-width='2' stroke-linecap='round' stroke-linejoin='round'>"
  "<path d='M17.94 17.94A10.94 10.94 0 0 1 12 19c-7 0-11-7-11-7a21.8 21.8 0 0 1 5.06-5.94'/>"
  "<path d='M9.9 4.24A10.4 10.4 0 0 1 12 4c7 0 11 7 11 7a21.8 21.8 0 0 1-2.16 3.19'/>"
  "<path d='M14.12 14.12a3 3 0 1 1-4.24-4.24'/><line x1='1' y1='1' x2='23' y2='23'/></svg>\";"
  "function togglePassword(id,btn){"
  "var input=document.getElementById(id);"
  "var show=input.type==='password';"
  "input.type=show?'text':'password';"
  "btn.innerHTML=show?ICON_EYE_OFF:ICON_EYE;"
  "}"
  "function selectSsid(el){"
  "document.getElementById('wifi_ssid').value=el.dataset.ssid;"
  "document.getElementById('wifi_pass').focus();"
  "}"
  "function showToast(msg){"
  "var t=document.getElementById('toast');"
  "if(!t){t=document.createElement('div');t.id='toast';document.body.appendChild(t);}"
  "t.textContent=msg;t.className='show';"
  "clearTimeout(t._timer);"
  "t._timer=setTimeout(function(){t.className='';},1800);"
  "}"
  "function sendTest(form,ev){"
  "ev.preventDefault();"
  "var fd=new FormData(form);"
  "var row=form.closest('.testrow');"
  "var sec=row?row.querySelector('.secinput'):null;"
  "var act=fd.get('act');"
  "if(sec&&sec.value&&(act==='open'||act==='close'))fd.set('seconds',sec.value);"
  "if(act==='resync_open'||act==='resync_close')showToast('Resync sweep running, ~65s...');"
  "fetch('/test',{method:'POST',body:fd})"
  ".then(function(r){return r.text();}).then(showToast)"
  ".catch(function(){showToast('Request failed.');});"
  "return false;"
  "}";

static void handleLoginForm(bool error) {
  String html = "<!DOCTYPE html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>" + escapeHtml(cfgHostname) + "</title><style>" + String(ADMIN_CSS) + "</style></head>"
    "<body><div class=wrap>"
    "<h1>" + escapeHtml(cfgHostname) + "</h1>"
    "<div class=card><form method='POST' action='/login'>";
  if (error) html += "<p style='color:#e74c3c;margin-top:0'>Wrong user or password.</p>";
  html +=
    "<label>User</label><input name='user' value='" ADMIN_USER "'>"
    "<label>Password</label><input type='password' name='pass'>"
    "<button type='submit'>Log in</button>"
    "</form></div>"
    "</div></body></html>";
  webAdmin.send(200, "text/html", html);
}

static void handleLoginSubmit() {
  if (webAdmin.arg("user") == ADMIN_USER && webAdmin.arg("pass") == cfgAdminPass) {
    sessionToken = String((uint32_t)esp_random(), HEX) + String((uint32_t)esp_random(), HEX);
    webAdmin.sendHeader("Set-Cookie", "sid=" + sessionToken + "; Path=/");
    webAdmin.sendHeader("Location", "/", true);
    webAdmin.send(302, "text/plain", "");
  } else {
    handleLoginForm(true);
  }
}

// A password field pre-filled with its real current value (hidden behind
// dots, like any password field), plus a small eye button to reveal it.
static String passwordField(const String &id, const String &currentValue) {
  return "<div class='pwd'><input type='password' id='" + id + "' name='" + id +
         "' value='" + escapeHtml(currentValue) + "'>"
         "<button type='button' class='eye' onclick=\"togglePassword('" + id + "',this)\">" +
         String(ICON_EYE) + "</button></div>";
}

static void redirectHome() {
  webAdmin.sendHeader("Location", "/", true);
  webAdmin.send(302, "text/plain", "");
}

// Tasmota-style "scan and pick from a list" instead of typing the SSID
// blind: a plain WiFi.scanNetworks() call (no extra library needed), kept
// around until the next scan or reboot so the settings page can list it.
struct ScanResult { String ssid; int rssi; bool secure; };
static ScanResult scanResults[15];
static int scanResultCount = 0;
static bool scanDone = false;

static void handleScan() {
  if (!isAuthenticatedByCookie()) { redirectHome(); return; }
  // Blocking scan (a couple of seconds): simplest option, and acceptable
  // here since it only runs when the user explicitly asks for it from the
  // settings page. MQTT and the rest of the web UI just wait it out.
  int found = WiFi.scanNetworks(false, false);
  scanResultCount = 0;
  for (int i = 0; i < found && scanResultCount < 15; i++) {
    bool duplicate = false;
    for (int j = 0; j < scanResultCount; j++) {
      if (scanResults[j].ssid == WiFi.SSID(i)) { duplicate = true; break; }
    }
    if (duplicate) continue;
    scanResults[scanResultCount].ssid = WiFi.SSID(i);
    scanResults[scanResultCount].rssi = WiFi.RSSI(i);
    scanResults[scanResultCount].secure = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
    scanResultCount++;
  }
  for (int i = 0; i < scanResultCount; i++)       // simple sort, strongest signal first
    for (int j = i + 1; j < scanResultCount; j++)
      if (scanResults[j].rssi > scanResults[i].rssi) { ScanResult tmp = scanResults[i]; scanResults[i] = scanResults[j]; scanResults[j] = tmp; }
  WiFi.scanDelete();
  scanDone = true;
  redirectHome();
}

static void handleAdminRoot() {
  bool wifiOk = WiFi.status() == WL_CONNECTED;
  bool mqttOk = mqtt.connected();

  String testButtons;
  for (int n = 0; n < MAX_CHANNELS; n++) {
    if (!hasIdentity(n)) continue;
    testButtons += "<div class='testrow'><span>" + escapeHtml(getLabel(n)) + "</span>"
      "<form method='POST' action='/test' onsubmit='return sendTest(this,event)'><input type=hidden name=n value='" + n + "'>"
      "<input type=hidden name=act value='open'><button class='mini'>Open</button></form>"
      "<form method='POST' action='/test' onsubmit='return sendTest(this,event)'><input type=hidden name=n value='" + n + "'>"
      "<input type=hidden name=act value='close'><button class='mini'>Close</button></form>"
      "<input type=number class='secinput' placeholder='sec' min=0 max=120 step=0.1>"
      "<form method='POST' action='/test' onsubmit='return sendTest(this,event)'><input type=hidden name=n value='" + n + "'>"
      "<input type=hidden name=act value='pause'><button class='mini pause'>Pause</button></form>"
      "</div>";
  }
  if (testButtons.length() == 0) testButtons = "<p class=hint>No channels configured yet.</p>";

  String counterInputs, resyncButtons;
  for (int g = 0; g < MAX_GROUPS; g++) {
    char hex[8]; snprintf(hex, sizeof(hex), "0x%04X", readCounter(g));
    counterInputs += "<div><label>Group " + String(g) + "</label>"
      "<input name='counter" + String(g) + "' value='" + String(hex) + "'></div>";

    int channel = firstChannelInGroup(g);
    if (channel < 0) continue;   // nothing configured in this group yet: nothing to resync
    resyncButtons += "<div class='testrow'><span>Group " + String(g) + "</span>"
      "<form method='POST' action='/test' onsubmit='return sendTest(this,event)'>"
      "<input type=hidden name=n value='" + channel + "'><input type=hidden name=act value='resync_close'>"
      "<button class='mini resync'>Resync</button></form></div>";
  }
  if (resyncButtons.length() == 0) resyncButtons = "<p class=hint>No channels configured yet.</p>";

  String identityInputs;
  for (int n = 0; n < MAX_CHANNELS; n++) {
    char sHex[12], kHex[20];
    snprintf(sHex, sizeof(sHex), "0x%07lX", (unsigned long)getSerial(n));
    snprintf(kHex, sizeof(kHex), "0x%016llX", (unsigned long long)getKey(n));
    identityInputs += "<div class='identity'><label>Channel " + String(n) + "</label>"
      "<input name='label" + String(n) + "' placeholder='label, e.g. Living room blind' value='" +
      (hasIdentity(n) ? escapeHtml(getLabel(n)) : String("")) + "'>"
      "<div class=row>"
      "<input name='serial" + String(n) + "' placeholder='serial (hex)' value='" +
      (hasIdentity(n) ? String(sHex) : String("")) + "'>"
      "<input name='key" + String(n) + "' placeholder='device key (hex)' value='" +
      (hasIdentity(n) ? String(kHex) : String("")) + "'>"
      "<input name='group" + String(n) + "' type=number min=0 max='" + (MAX_GROUPS - 1) +
      "' placeholder='group' value='" + (hasIdentity(n) ? String(getGroup(n)) : String("")) + "'>"
      "</div></div>";
  }

  String networkList;
  if (scanResultCount > 0) {
    for (int i = 0; i < scanResultCount; i++) {
      networkList += "<div class='apitem' data-ssid='" + escapeHtml(scanResults[i].ssid) +
        "' onclick='selectSsid(this)'>" + escapeHtml(scanResults[i].ssid) +
        "<span class='rssi'>" + String(scanResults[i].rssi) + " dBm" +
        (scanResults[i].secure ? "" : " &middot; open") + "</span></div>";
    }
  } else if (scanDone) {
    networkList = "<p class=hint>No networks found.</p>";
  }

  String html = "<!DOCTYPE html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>" + escapeHtml(cfgHostname) + "</title><style>" + String(ADMIN_CSS) + "</style>"
    "<script>" + String(PASSWORD_TOGGLE_JS) + "</script></head>"
    "<body><div class=wrap>"
    "<h1>" + escapeHtml(cfgHostname) + "</h1>"
    "<div class='card status'>"
    "<p><span class='dot " + (apActive ? "ok" : "bad") + "'></span>AP: " +
      (apActive ? (escapeHtml(cfgHostname) + " &middot; " + WiFi.softAPIP().toString()) : String("off")) + "</p>"
    "<p><span class='dot " + (wifiOk ? "ok" : "bad") + "'></span>WiFi: " +
      (wifiOk ? ("connected &middot; " + WiFi.localIP().toString()) : String("not connected")) + "</p>"
    "<p><span class='dot " + (mqttOk ? "ok" : "bad") + "'></span>MQTT: " +
      (mqttOk ? "connected" : "not connected") + "</p>"
    "</div>"

    "<div class=card><form method='POST' action='/save'>"
    "<fieldset><legend>Device name</legend>"
    "<input name='hostname' value='" + escapeHtml(cfgHostname) + "'>"
    "<p class=hint>Used as the AP name, the network hostname and the MQTT client id. "
    "Takes effect after the reboot.</p>"
    "</fieldset>"
    "<fieldset><legend>Home WiFi network</legend>"
    "<label>SSID</label><input id='wifi_ssid' name='wifi_ssid' value='" + escapeHtml(cfgSsid) + "'>"
    "<button type='submit' formaction='/scan' formmethod='POST'>Scan WiFi networks</button>"
    + networkList +
    "<label>Password</label>" + passwordField("wifi_pass", cfgSsidPass) +
    "</fieldset>"
    "<fieldset><legend>MQTT broker</legend>"
    "<label>Host</label><input name='mqtt_host' value='" + escapeHtml(cfgMqttHost) + "'>"
    "<label>Port</label><input name='mqtt_port' value='" + escapeHtml(cfgMqttPort) + "'>"
    "<label>User</label><input name='mqtt_user' value='" + escapeHtml(cfgMqttUser) + "'>"
    "<label>Password</label>" + passwordField("mqtt_pass", cfgMqttPass) +
    "<p class=hint>Topics: esp-blind/" + escapeHtml(cfgHostname) + "/cmnd/open0..3 and close0..3 "
    "(payload empty, or seconds for a timed move), pause0..3 (payload always ignored). "
    "Results on esp-blind/" + escapeHtml(cfgHostname) + "/stat/RESULT. Availability on esp-blind/" + escapeHtml(cfgHostname) + "/tele/LWT. "
    "Home Assistant gets one button per command. Renaming the device (above) moves these topics too.</p>"
    "</fieldset>"
    "<fieldset><legend>Setup AP password</legend>"
    "<label>Network \"" + escapeHtml(cfgHostname) + "\" (min. 8 chars)</label>" +
    passwordField("ap_pass", cfgApPass) +
    "</fieldset>"
    "<fieldset><legend>Admin page password</legend>" +
    passwordField("admin_pass", cfgAdminPass) +
    "</fieldset>"
    "<fieldset><legend>OTA update password</legend>"
    "<p class=hint>Lets you flash new firmware over WiFi from PlatformIO "
    "(Upload Port &gt; network), no USB cable needed once it's mounted somewhere.</p>" +
    passwordField("ota_pass", cfgOtaPass) +
    "</fieldset>"
    "<button type='submit'>Save &amp; reboot</button>"
    "</form></div>"

    "<div class=card><form method='POST' action='/identities'>"
    "<fieldset><legend>Remote identities</legend>" + identityInputs +
    "<p class=hint>KeeLoq serial number + device key per channel, from your own remote. "
    "Left blank, that channel refuses to transmit.</p>"
    "</fieldset>"
    "<button type='submit'>Save identities</button>"
    "</form></div>"

    "<div class=card><form method='POST' action='/counters'>"
    "<fieldset><legend>Rolling-code counters</legend>"
    "<div class=counters>" + counterInputs + "</div>"
    "<p class=hint>One counter per group - channels in the same group (same physical remote) "
    "share it, just like a real remote does across its own buttons. Edit by hand only if you "
    "know the receivers' exact current value.</p>"
    "</fieldset>"
    "<button type='submit'>Save counters</button>"
    "</form>"
    "<fieldset style='margin-top:16px'><legend>Resync a group</legend>" + resyncButtons +
    "<p class=hint>If a group's counter has fallen behind (e.g. someone used that remote "
    "while this was off), sweep a wide range to find the receivers' window again. Slow on "
    "purpose (~65s) and moves the blind while it searches.</p>"
    "</fieldset>"
    "</div>"

    "<div class=card>"
    "<fieldset><legend>Manual test (no MQTT needed)</legend>" + testButtons + "</fieldset>"
    "</div>"

    "<div class=card><form method='POST' action='/reset' "
    "onsubmit=\"return confirm('Erase saved WiFi + MQTT + passwords and reboot?')\">"
    "<fieldset><legend>Factory reset</legend>"
    "<p class=hint>Erases WiFi, MQTT and all passwords, then reboots into the setup AP.</p>"
    "</fieldset>"
    "<button type='submit' class='danger'>Reset network settings</button>"
    "</form></div>"

    "</div></body></html>";
  webAdmin.send(200, "text/html", html);
}

static void handleRoot() {
  if (isAuthenticatedByCookie()) handleAdminRoot();
  else handleLoginForm(false);
}

static void handleAdminSave() {
  if (!isAuthenticatedByCookie()) { redirectHome(); return; }
  if (webAdmin.hasArg("hostname") && webAdmin.arg("hostname").length())
    webAdmin.arg("hostname").toCharArray(cfgHostname, sizeof(cfgHostname));
  if (webAdmin.hasArg("wifi_ssid")) webAdmin.arg("wifi_ssid").toCharArray(cfgSsid, sizeof(cfgSsid));
  if (webAdmin.hasArg("wifi_pass") && webAdmin.arg("wifi_pass").length())
    webAdmin.arg("wifi_pass").toCharArray(cfgSsidPass, sizeof(cfgSsidPass));
  if (webAdmin.hasArg("mqtt_host")) webAdmin.arg("mqtt_host").toCharArray(cfgMqttHost, sizeof(cfgMqttHost));
  if (webAdmin.hasArg("mqtt_port")) webAdmin.arg("mqtt_port").toCharArray(cfgMqttPort, sizeof(cfgMqttPort));
  if (webAdmin.hasArg("mqtt_user")) webAdmin.arg("mqtt_user").toCharArray(cfgMqttUser, sizeof(cfgMqttUser));
  if (webAdmin.hasArg("mqtt_pass") && webAdmin.arg("mqtt_pass").length())
    webAdmin.arg("mqtt_pass").toCharArray(cfgMqttPass, sizeof(cfgMqttPass));
  if (webAdmin.hasArg("ap_pass") && webAdmin.arg("ap_pass").length())
    webAdmin.arg("ap_pass").toCharArray(cfgApPass, sizeof(cfgApPass));
  if (webAdmin.hasArg("admin_pass") && webAdmin.arg("admin_pass").length())
    webAdmin.arg("admin_pass").toCharArray(cfgAdminPass, sizeof(cfgAdminPass));
  if (webAdmin.hasArg("ota_pass") && webAdmin.arg("ota_pass").length())
    webAdmin.arg("ota_pass").toCharArray(cfgOtaPass, sizeof(cfgOtaPass));
  saveNetworkConfig();
  webAdmin.send(200, "text/html", "<p>Saved. Rebooting...</p>");
  delay(300);
  ESP.restart();
}

static void handleCounters() {
  if (!isAuthenticatedByCookie()) { redirectHome(); return; }
  for (int g = 0; g < MAX_GROUPS; g++) {
    String arg = "counter" + String(g);
    if (webAdmin.hasArg(arg) && webAdmin.arg(arg).length()) {
      uint16_t v = (uint16_t)strtoul(webAdmin.arg(arg).c_str(), nullptr, 0);
      saveCounter(g, v);
      Serial.printf("Group %d counter set to 0x%04X (via web)\n", g, v);
    }
  }
  redirectHome();
}

// Label + serial number + device key + group per channel, entered here
// instead of hardcoded: serial+key are enough to operate somebody's real
// blinds, so they live only in NVS, never in source that might get published.
static void handleIdentities() {
  if (!isAuthenticatedByCookie()) { redirectHome(); return; }
  for (int n = 0; n < MAX_CHANNELS; n++) {
    String sArg = "serial" + String(n), kArg = "key" + String(n),
           lArg = "label" + String(n), gArg = "group" + String(n);
    if (webAdmin.hasArg(sArg) && webAdmin.hasArg(kArg) &&
        webAdmin.arg(sArg).length() && webAdmin.arg(kArg).length()) {
      // Base 16, not 0: these are hex fields, and a leading "0" with no "0x"
      // (e.g. "0050169") would otherwise be misread as octal.
      uint32_t serialNumber = (uint32_t)strtoul(webAdmin.arg(sArg).c_str(), nullptr, 16);
      uint64_t key = strtoull(webAdmin.arg(kArg).c_str(), nullptr, 16);
      String label = webAdmin.hasArg(lArg) && webAdmin.arg(lArg).length() ? webAdmin.arg(lArg) : ("Channel " + String(n));
      int group = webAdmin.hasArg(gArg) && webAdmin.arg(gArg).length() ? webAdmin.arg(gArg).toInt() : 0;
      if (group < 0 || group >= MAX_GROUPS) group = 0;
      setIdentity(n, label, serialNumber, key, group);
      Serial.printf("[%d] identity set (via web): %s, serial 0x%07lX, group %d\n",
                    n, label.c_str(), (unsigned long)serialNumber, group);
    }
  }
  redirectHome();
}

// Runs a blind action straight from the settings page, no MQTT required:
// handy to test the RF side on its own.
static void handleTestAction() {
  if (!isAuthenticatedByCookie()) { redirectHome(); return; }
  int n = webAdmin.arg("n").toInt();
  String act = webAdmin.arg("act");

  if (act == "resync_open" || act == "resync_close") {
    if (n < 0 || n >= MAX_CHANNELS) { webAdmin.send(400, "text/plain", "bad request"); return; }
    String action = act == "resync_open" ? "open" : "close";
    forceResync(n, action);   // blocking, ~65s: sweeps 601 counters to find the receivers' window
    webAdmin.send(200, "text/plain", "Resync swept (601 frames)");
    return;
  }

  String action = act;
  if (n < 0 || n >= MAX_CHANNELS || (action != "open" && action != "close" && action != "pause")) {
    webAdmin.send(400, "text/plain", "bad request");
    return;
  }
  double seconds = 0;
  if ((action == "open" || action == "close") && webAdmin.hasArg("seconds"))
    seconds = webAdmin.arg("seconds").toFloat();
  executeCommand(n, action, seconds);
  String msg = "P" + String(n) + " " + action + " sent";
  if (seconds > 0) msg += " (" + String(seconds, 1) + "s)";
  webAdmin.send(200, "text/plain", msg);
}

static void handleReset() {
  if (!isAuthenticatedByCookie()) { redirectHome(); return; }
  webAdmin.send(200, "text/html", "<p>Erasing network settings. Rebooting...</p>");
  delay(300);
  netPrefs.begin("netcfg", false); netPrefs.clear(); netPrefs.end();
  ESP.restart();
}

// Phones/laptops detect a captive portal by requesting a well-known URL
// (e.g. Apple's captive.apple.com, Android's connectivitycheck.gstatic.com)
// right after joining a new WiFi network. Those requests land on us because
// of the DNS catch-all below, but with a Host header that isn't our own IP.
// Answering those with a 302 to our own IP is what makes the phone pop open
// its "Sign in to network" mini-browser automatically, like a real router.
static bool isCaptivePortalProbe() {
  if (!apActive) return false;   // nothing to redirect to if the AP isn't even up
  String host = webAdmin.hostHeader();
  if (host.length() == 0) return false;
  if (host == WiFi.softAPIP().toString()) return false;
  if (WiFi.status() == WL_CONNECTED && host == WiFi.localIP().toString()) return false;
  if (host == cfgHostname) return false;
  return true;
}

static void handleNotFound() {
  if (isCaptivePortalProbe()) {
    webAdmin.sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/", true);
    webAdmin.send(302, "text/plain", "");
    return;
  }
  handleRoot();   // any other unknown URL shows the login/settings page too
}

static void startAdminWeb() {
  static const char *headersToCollect[] = { "Cookie" };
  webAdmin.collectHeaders(headersToCollect, 1);
  webAdmin.on("/", handleRoot);
  webAdmin.on("/login", HTTP_POST, handleLoginSubmit);
  webAdmin.on("/save", HTTP_POST, handleAdminSave);
  webAdmin.on("/counters", HTTP_POST, handleCounters);
  webAdmin.on("/identities", HTTP_POST, handleIdentities);
  webAdmin.on("/scan", HTTP_POST, handleScan);
  webAdmin.on("/test", HTTP_POST, handleTestAction);
  webAdmin.on("/reset", HTTP_POST, handleReset);
  webAdmin.onNotFound(handleNotFound);
  webAdmin.begin();
  Serial.println(F("Settings page always on: http://<ip>/ (user 'admin')."));
}

// The AP is only a fallback, exactly like a real router's setup mode: it
// turns on when the home WiFi can't be reached, and off again the moment
// it reconnects. It's not meant to be on permanently.
static void enableAP() {
  if (apActive) return;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(cfgHostname, cfgApPass);
  dnsServer.start(53, "*", WiFi.softAPIP());
  apActive = true;
  Serial.printf("Setup AP '%s' up, IP: ", cfgHostname); Serial.println(WiFi.softAPIP());
}

static void disableAP() {
  if (!apActive) return;
  dnsServer.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  apActive = false;
  Serial.println(F("WiFi connected: closing the setup AP."));
}

void initNetwork() {
  loadNetworkConfig();
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(cfgHostname);

  if (cfgSsid[0]) {
    Serial.printf("WiFi: joining '%s'...\n", cfgSsid);
    WiFi.begin(cfgSsid, cfgSsidPass);
  } else {
    Serial.println(F("WiFi: no SSID saved yet, trying the chip's last remembered network..."));
    WiFi.begin();   // best effort: reuses whatever Wi-Fi config ESP-IDF still has in flash
  }
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 10000) delay(200);

  if (WiFi.status() == WL_CONNECTED) {
    WiFi.setSleep(false);   // avoid long WiFi-driven stalls that would wreck the TX timing
    Serial.print(F("WiFi OK, IP: ")); Serial.println(WiFi.localIP());
  } else {
    Serial.println(F("WiFi: could not connect, opening the setup AP..."));
    enableAP();
  }

  startAdminWeb();   // reachable on whichever IP(s) are up, AP and/or STA
  mqtt.setCallback(mqttCallback);
  reconnectMqtt();

  // Flashing over WiFi instead of a USB cable, handy once the board is
  // mounted somewhere out of reach. Works over the setup AP too, not just a
  // joined WiFi network.
  ArduinoOTA.setHostname(cfgHostname);
  ArduinoOTA.setPassword(cfgOtaPass);
  ArduinoOTA.onStart([]()  { Serial.println(F("OTA: update starting...")); });
  ArduinoOTA.onEnd([]()    { Serial.println(F("OTA: update done, rebooting.")); });
  ArduinoOTA.onError([](ota_error_t error) { Serial.printf("OTA: error %u\n", error); });
  ArduinoOTA.begin();
}

void networkLoop() {
  ArduinoOTA.handle();
  if (apActive) dnsServer.processNextRequest();
  webAdmin.handleClient();
  checkAutoStop();

  bool wifiOk = WiFi.status() == WL_CONNECTED;
  if (wifiOk) {
    if (apActive) disableAP();
    reconnectMqtt();
    mqtt.loop();
  } else {
    if (!apActive) enableAP();   // lost the connection: fall back to the setup AP
    if (cfgSsid[0]) {
      static unsigned long lastRetry = 0;
      if (millis() - lastRetry > 30000) {
        lastRetry = millis();
        WiFi.begin(cfgSsid, cfgSsidPass);
      }
    }
  }

  updateDisplay(cfgHostname, apActive, cfgHostname, cfgApPass,
                wifiOk, wifiOk ? WiFi.localIP().toString() : String(), mqtt.connected());
}
