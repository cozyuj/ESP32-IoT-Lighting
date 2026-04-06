#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>

static const int BUTTON_PIN = 18;
static const int RED_PIN = 21;
static const int GREEN_PIN = 22;
static const int BLUE_PIN = 23;

static const int RED_CH = 0;
static const int GREEN_CH = 1;
static const int BLUE_CH = 2;
static const int PWM_FREQ = 5000;
static const int PWM_RESOLUTION = 8;

static const unsigned long DEBOUNCE_MS = 40;
static const unsigned long LONG_PRESS_RECONFIG_MS = 3000;
static const unsigned long LONG_PRESS_RESET_MS = 8000;
static const unsigned long WIFI_CONNECT_TIMEOUT_MS = 15000;
static const unsigned long CONNECT_RETRY_INTERVAL_MS = 10000;

static const unsigned long CONFIG_BLINK_INTERVAL_MS = 1000;
static const unsigned long CONNECT_BLINK_INTERVAL_MS = 300;

static const char* AP_SSID = "Test Lighting - AP";
static const char* AP_PASSWORD = "12345678";

Preferences preferences;
WebServer server(80);

enum DeviceState {
  CONFIG_MODE = 0,
  CONNECTING,
  NORMAL_MODE,
  RECONFIG_REQUESTED
};

enum ButtonEvent {
  BUTTON_EVENT_NONE = 0,
  BUTTON_EVENT_SHORT_PRESS,
  BUTTON_EVENT_LONG_PRESS_3S,
  BUTTON_EVENT_LONG_PRESS_8S
};

enum LightLevel {
  LIGHT_OFF = 0,
  LIGHT_LEVEL_1,
  LIGHT_LEVEL_2,
  LIGHT_LEVEL_3
};

DeviceState currentState = CONFIG_MODE;
LightLevel currentLightLevel = LIGHT_OFF;

bool apStarted = false;
bool serverStarted = false;

bool buttonLastReading = HIGH;
bool buttonStableState = HIGH;
bool buttonPressed = false;
unsigned long lastDebounceTime = 0;
unsigned long pressStartTime = 0;

String savedSsid = "";
String savedPassword = "";

bool testConnectionPassed = false;
String testedSsid = "";
String testedPassword = "";

String wifiStatusMessage = "Idle";

unsigned long stateEnteredAt = 0;
unsigned long lastConnectAttemptAt = 0;
unsigned long lastLedPatternAt = 0;
bool ledBlinkOn = false;

void logDebug(const String& message) {
  Serial.println("[DEBUG] " + message);
}

void logValue(const String& label, const String& value) {
  Serial.println("[DEBUG] " + label + ": " + value);
}

void logValue(const String& label, int value) {
  Serial.println("[DEBUG] " + label + ": " + String(value));
}

void logValue(const String& label, unsigned long value) {
  Serial.println("[DEBUG] " + label + ": " + String(value));
}

String stateToString(DeviceState state) {
  switch (state) {
    case CONFIG_MODE:
      return "CONFIG_MODE";
    case CONNECTING:
      return "CONNECTING";
    case NORMAL_MODE:
      return "NORMAL_MODE";
    case RECONFIG_REQUESTED:
      return "RECONFIG_REQUESTED";
    default:
      return "UNKNOWN";
  }
}

String lightLevelToString(LightLevel level) {
  switch (level) {
    case LIGHT_OFF:
      return "OFF";
    case LIGHT_LEVEL_1:
      return "LEVEL_1";
    case LIGHT_LEVEL_2:
      return "LEVEL_2";
    case LIGHT_LEVEL_3:
      return "LEVEL_3";
    default:
      return "UNKNOWN";
  }
}

void setRedOnly(int duty) {
  ledcWrite(RED_CH, duty);
  ledcWrite(GREEN_CH, 0);
  ledcWrite(BLUE_CH, 0);
}

void setWhiteLevel(int duty) {
  ledcWrite(RED_CH, duty);
  ledcWrite(GREEN_CH, duty);
  ledcWrite(BLUE_CH, duty);
}

void applyLightLevel() {
  if (currentState != NORMAL_MODE) {
    return;
  }

  switch (currentLightLevel) {
    case LIGHT_OFF:
      setWhiteLevel(0);
      break;
    case LIGHT_LEVEL_1:
      setWhiteLevel(85);
      break;
    case LIGHT_LEVEL_2:
      setWhiteLevel(170);
      break;
    case LIGHT_LEVEL_3:
      setWhiteLevel(255);
      break;
  }

  logValue("Applied light level", lightLevelToString(currentLightLevel));
}

void advanceLightLevel() {
  switch (currentLightLevel) {
    case LIGHT_OFF:
      currentLightLevel = LIGHT_LEVEL_1;
      break;
    case LIGHT_LEVEL_1:
      currentLightLevel = LIGHT_LEVEL_2;
      break;
    case LIGHT_LEVEL_2:
      currentLightLevel = LIGHT_LEVEL_3;
      break;
    case LIGHT_LEVEL_3:
      currentLightLevel = LIGHT_OFF;
      break;
  }

  logDebug("Short press light change");
  logValue("Current light", lightLevelToString(currentLightLevel));
  applyLightLevel();
}

void loadWifiCredentials() {
  preferences.begin("wifi-config", true);
  savedSsid = preferences.getString("ssid", "");
  savedPassword = preferences.getString("password", "");
  preferences.end();

  logValue("Loaded SSID", savedSsid.length() > 0 ? savedSsid : "(empty)");
}

void saveWifiCredentials(const String& ssid, const String& password) {
  preferences.begin("wifi-config", false);
  preferences.putString("ssid", ssid);
  preferences.putString("password", password);
  preferences.end();

  savedSsid = ssid;
  savedPassword = password;

  logDebug("Saved Wi-Fi credentials");
  logValue("Saved SSID", ssid);
}

void clearWifiCredentials() {
  preferences.begin("wifi-config", false);
  preferences.clear();
  preferences.end();

  savedSsid = "";
  savedPassword = "";

  logDebug("Cleared Wi-Fi credentials");
}

void resetTestState() {
  testConnectionPassed = false;
  testedSsid = "";
  testedPassword = "";
  logDebug("Reset test connection state");
}

bool is24GHzChannel(int channel) {
  return channel >= 1 && channel <= 14;
}

void setupWebServer();

void startConfigServices() {
  WiFi.mode(WIFI_AP_STA);

  if (!apStarted) {
    WiFi.softAP(AP_SSID, AP_PASSWORD);
    apStarted = true;
    logDebug("AP started");
    logValue("AP SSID", AP_SSID);
    logValue("AP IP", WiFi.softAPIP().toString());
  }

  if (!serverStarted) {
    server.begin();
    serverStarted = true;
    logDebug("Web server started");
  }
}

void stopConfigServices() {
  if (serverStarted) {
    server.stop();
    serverStarted = false;
    logDebug("Web server stopped");
  }

  if (apStarted) {
    WiFi.softAPdisconnect(true);
    apStarted = false;
    logDebug("AP stopped");
  }
}

void setState(DeviceState nextState) {
  if (currentState == nextState) {
    return;
  }

  logDebug("State transition");
  logValue("From", stateToString(currentState));
  logValue("To", stateToString(nextState));

  currentState = nextState;
  stateEnteredAt = millis();
  lastLedPatternAt = millis();
  ledBlinkOn = false;
}

bool connectStaBlocking(const String& ssid, const String& password) {
  if (ssid.length() == 0) {
    logDebug("STA connect skipped: empty SSID");
    return false;
  }

  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), password.c_str());

  logDebug("STA connect start");
  logValue("Target SSID", ssid);

  unsigned long start = millis();
  while (millis() - start < WIFI_CONNECT_TIMEOUT_MS) {
    if (WiFi.status() == WL_CONNECTED) {
      logDebug("STA connect success");
      logValue("IP", WiFi.localIP().toString());
      return true;
    }
    delay(250);
  }

  logDebug("STA connect failed");
  return false;
}

bool testConnectBlocking(const String& ssid, const String& password) {
  if (ssid.length() == 0) {
    logDebug("Test connect skipped: empty SSID");
    return false;
  }

  WiFi.mode(WIFI_AP_STA);
  if (apStarted) {
    WiFi.softAP(AP_SSID, AP_PASSWORD);
  }
  WiFi.begin(ssid.c_str(), password.c_str());

  logDebug("Test connection start");
  logValue("Test SSID", ssid);

  unsigned long start = millis();
  while (millis() - start < WIFI_CONNECT_TIMEOUT_MS) {
    if (WiFi.status() == WL_CONNECTED) {
      logDebug("Test connection success");
      logValue("Test IP", WiFi.localIP().toString());
      return true;
    }
    delay(250);
  }

  logDebug("Test connection failed");
  return false;
}

void restoreSavedWifiAfterFailedTest() {
  if (savedSsid.length() == 0) {
    logDebug("No saved Wi-Fi to restore");
    return;
  }

  WiFi.mode(WIFI_AP_STA);
  if (apStarted) {
    WiFi.softAP(AP_SSID, AP_PASSWORD);
  }
  WiFi.begin(savedSsid.c_str(), savedPassword.c_str());

  logValue("Restoring saved SSID", savedSsid);

  unsigned long start = millis();
  while (millis() - start < 8000) {
    if (WiFi.status() == WL_CONNECTED) {
      logDebug("Saved Wi-Fi restored");
      return;
    }
    delay(250);
  }

  logDebug("Saved Wi-Fi restore failed");
}

void updateStatusMessage() {
  switch (currentState) {
    case CONFIG_MODE:
      wifiStatusMessage = "Config mode active";
      break;
    case CONNECTING:
      wifiStatusMessage = "Connecting to saved Wi-Fi";
      break;
    case NORMAL_MODE:
      wifiStatusMessage = WiFi.status() == WL_CONNECTED
        ? "Connected to " + WiFi.SSID() + " / IP: " + WiFi.localIP().toString()
        : "Normal mode";
      break;
    case RECONFIG_REQUESTED:
      wifiStatusMessage = "Reconfiguration requested";
      break;
  }
}

String htmlEscape(const String& input) {
  String out = input;
  out.replace("&", "&amp;");
  out.replace("<", "&lt;");
  out.replace(">", "&gt;");
  out.replace("\"", "&quot;");
  out.replace("'", "&#39;");
  return out;
}

String buildWifiOptionsHtml() {
  String options;
  int networkCount = WiFi.scanNetworks(false, true);

  logValue("Scanned network count", networkCount);

  if (networkCount <= 0) {
    return "<option value=''>No 2.4GHz Wi-Fi found</option>";
  }

  for (int i = 0; i < networkCount; i++) {
    int channel = WiFi.channel(i);
    String ssid = WiFi.SSID(i);
    int rssi = WiFi.RSSI(i);

    logValue("Scan SSID", ssid.length() > 0 ? ssid : "(hidden)");
    logValue("Scan channel", channel);
    logValue("Scan RSSI", rssi);

    if (!is24GHzChannel(channel)) {
      continue;
    }

    if (ssid.length() == 0) {
      continue;
    }

    options += "<option value='";
    options += htmlEscape(ssid);
    options += "'>";
    options += htmlEscape(ssid);
    options += " / CH ";
    options += String(channel);
    options += " / RSSI ";
    options += String(rssi);
    options += "</option>";
  }

  if (options.length() == 0) {
    options = "<option value=''>No visible 2.4GHz Wi-Fi found</option>";
  }

  return options;
}

String buildPage(const String& notice) {
  String currentSta = WiFi.status() == WL_CONNECTED ? WiFi.SSID() : "-";
  String saveDisabled = testConnectionPassed ? "" : "disabled";

  String html = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
  <meta charset="utf-8">
  <title>Test Lighting Setup</title>
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <style>
    body { margin: 0; padding: 18px; background: #f3f4f6; font-family: Arial, sans-serif; color: #111827; }
    .card { max-width: 520px; margin: 0 auto; background: #ffffff; border-radius: 14px; padding: 20px; box-shadow: 0 10px 28px rgba(0,0,0,0.08); }
    h1 { margin: 0 0 10px; font-size: 24px; }
    p { margin: 0 0 12px; line-height: 1.5; font-size: 14px; }
    .status { margin-top: 8px; font-size: 13px; color: #374151; }
    .notice { margin-top: 14px; padding: 12px; background: #eff6ff; border-radius: 10px; font-size: 13px; }
    label { display: block; margin-top: 16px; margin-bottom: 6px; font-weight: bold; }
    select, input { width: 100%; box-sizing: border-box; padding: 12px; border: 1px solid #d1d5db; border-radius: 8px; font-size: 14px; }
    .row { display: flex; gap: 10px; margin-top: 14px; }
    button { flex: 1; padding: 12px; border: 0; border-radius: 8px; cursor: pointer; font-size: 14px; }
    .primary { background: #2563eb; color: white; }
    .secondary { background: #e5e7eb; color: #111827; }
    .success { background: #059669; color: white; }
    .muted { background: #9ca3af; color: white; }
    .hint { margin-top: 14px; font-size: 12px; color: #6b7280; line-height: 1.6; }
  </style>
</head>
<body>
  <div class="card">
    <h1>Wi-Fi Setup</h1>
    <p>2.4GHz Wi-Fi only. If hidden, enter SSID manually.</p>

    <div class="status">Current State: )rawliteral";

  html += htmlEscape(stateToString(currentState));

  html += R"rawliteral(</div>
    <div class="status">Current STA: )rawliteral";

  html += htmlEscape(currentSta);

  html += R"rawliteral(</div>
    <div class="status">Status: )rawliteral";

  html += htmlEscape(wifiStatusMessage);

  html += R"rawliteral(</div>
    <div class="notice">)rawliteral";

  html += htmlEscape(notice);

  html += R"rawliteral(</div>

    <form method="POST" action="/test">
      <label for="ssidSelect">Visible Wi-Fi List</label>
      <select id="ssidSelect" onchange="useVisibleWifi()">
)rawliteral";

  html += buildWifiOptionsHtml();

  html += R"rawliteral(
      </select>

      <div class="row">
        <button class="secondary" type="button" onclick="enableHiddenMode()">Hidden Wi-Fi</button>
        <button class="secondary" type="button" onclick="useVisibleWifi()">Use Selected Wi-Fi</button>
      </div>

      <label for="ssidInput">SSID</label>
      <input id="ssidInput" name="ssid" type="text" placeholder="Enter SSID">

      <label for="passwordInput">Password</label>
      <input id="passwordInput" name="password" type="password" placeholder="Enter password">

      <div class="row">
        <button class="primary" type="submit">Test Connection</button>
      </div>
    </form>

    <form method="POST" action="/save" onsubmit="prepareSave()">
      <input type="hidden" name="ssid" id="saveSsid">
      <input type="hidden" name="password" id="savePassword">
      <div class="row">
        <button class="success )rawliteral";

  html += testConnectionPassed ? "" : "muted";

  html += R"rawliteral(" type="submit" )rawliteral";

  html += saveDisabled;

  html += R"rawliteral(>Save</button>
      </div>
    </form>

    <form method="GET" action="/scan">
      <div class="row">
        <button class="secondary" type="submit">Rescan</button>
      </div>
    </form>

    <div class="hint">
      Short press: Light step change<br>
      Hold 3s: Re-enter config mode<br>
      Hold 8s: Clear saved Wi-Fi and enter config mode
    </div>
  </div>

  <script>
    function enableHiddenMode() {
      document.getElementById('ssidInput').value = '';
      document.getElementById('ssidInput').focus();
    }

    function useVisibleWifi() {
      const select = document.getElementById('ssidSelect');
      document.getElementById('ssidInput').value = select.value;
    }

    function prepareSave() {
      document.getElementById('saveSsid').value = document.getElementById('ssidInput').value;
      document.getElementById('savePassword').value = document.getElementById('passwordInput').value;
    }

    useVisibleWifi();
  </script>
</body>
</html>
)rawliteral";

  return html;
}

void handleRoot() {
  logDebug("HTTP GET /");
  server.send(200, "text/html; charset=utf-8", buildPage("Select Wi-Fi, test connection, then save."));
}

void handleScan() {
  logDebug("HTTP GET /scan");
  resetTestState();
  server.send(200, "text/html; charset=utf-8", buildPage("Rescan complete."));
}

void handleTest() {
  logDebug("HTTP POST /test");

  String ssid = server.arg("ssid");
  String password = server.arg("password");
  ssid.trim();
  password.trim();

  logValue("Test SSID", ssid);
  logValue("Password length", password.length());

  resetTestState();

  if (ssid.length() == 0) {
    server.send(400, "text/html; charset=utf-8", buildPage("SSID is required."));
    return;
  }

  bool connected = testConnectBlocking(ssid, password);

  if (connected) {
    testConnectionPassed = true;
    testedSsid = ssid;
    testedPassword = password;
    wifiStatusMessage = "Test success. Press Save to apply.";
    server.send(200, "text/html; charset=utf-8", buildPage("Test succeeded. Press Save to store credentials."));
    return;
  }

  wifiStatusMessage = "Test failed. Check SSID/password.";
  restoreSavedWifiAfterFailedTest();
  server.send(200, "text/html; charset=utf-8", buildPage("Test failed. Check SSID/password and retry."));
}

void handleSave() {
  logDebug("HTTP POST /save");

  String ssid = server.arg("ssid");
  String password = server.arg("password");
  ssid.trim();
  password.trim();

  if (!testConnectionPassed || ssid != testedSsid || password != testedPassword) {
    logDebug("Save rejected: test validation failed");
    server.send(400, "text/html; charset=utf-8", buildPage("Save requires a successful test with same SSID/password."));
    return;
  }

  saveWifiCredentials(ssid, password);
  resetTestState();
  setState(CONNECTING);

  server.send(200, "text/html; charset=utf-8", "<html><body><h3>Saved.</h3><p>Device is switching to connecting mode.</p></body></html>");
}

void setupWebServer() {
  server.on("/", HTTP_GET, handleRoot);
  server.on("/scan", HTTP_GET, handleScan);
  server.on("/test", HTTP_POST, handleTest);
  server.on("/save", HTTP_POST, handleSave);
  logDebug("Web routes registered");
}

ButtonEvent pollButtonEvent() {
  ButtonEvent event = BUTTON_EVENT_NONE;
  bool reading = digitalRead(BUTTON_PIN);

  if (reading != buttonLastReading) {
    lastDebounceTime = millis();
  }

  if ((millis() - lastDebounceTime) > DEBOUNCE_MS) {
    if (reading != buttonStableState) {
      buttonStableState = reading;

      if (buttonStableState == LOW) {
        buttonPressed = true;
        pressStartTime = millis();
        logDebug("Button pressed");
      } else if (buttonPressed) {
        unsigned long pressDuration = millis() - pressStartTime;
        buttonPressed = false;

        logDebug("Button released");
        logValue("Press duration", pressDuration);

        if (pressDuration >= LONG_PRESS_RESET_MS) {
          event = BUTTON_EVENT_LONG_PRESS_8S;
        } else if (pressDuration >= LONG_PRESS_RECONFIG_MS) {
          event = BUTTON_EVENT_LONG_PRESS_3S;
        } else {
          event = BUTTON_EVENT_SHORT_PRESS;
        }
      }
    }
  }

  buttonLastReading = reading;
  return event;
}

void handleButtonEvent(ButtonEvent event) {
  switch (event) {
    case BUTTON_EVENT_SHORT_PRESS:
      logDebug("Event: SHORT_PRESS");
      if (currentState == NORMAL_MODE) {
        advanceLightLevel();
      }
      break;
    case BUTTON_EVENT_LONG_PRESS_3S:
      logDebug("Event: LONG_PRESS_3S");
      setState(RECONFIG_REQUESTED);
      break;
    case BUTTON_EVENT_LONG_PRESS_8S:
      logDebug("Event: LONG_PRESS_8S");
      clearWifiCredentials();
      resetTestState();
      WiFi.disconnect(true, true);
      setState(CONFIG_MODE);
      break;
    case BUTTON_EVENT_NONE:
    default:
      break;
  }
}

void updateLedPattern() {
  unsigned long now = millis();

  switch (currentState) {
    case CONFIG_MODE:
    case RECONFIG_REQUESTED:
      if (now - lastLedPatternAt >= CONFIG_BLINK_INTERVAL_MS) {
        lastLedPatternAt = now;
        ledBlinkOn = !ledBlinkOn;
        setRedOnly(ledBlinkOn ? 255 : 0);
      }
      break;

    case CONNECTING:
      if (now - lastLedPatternAt >= CONNECT_BLINK_INTERVAL_MS) {
        lastLedPatternAt = now;
        ledBlinkOn = !ledBlinkOn;
        setRedOnly(ledBlinkOn ? 255 : 0);
      }
      break;

    case NORMAL_MODE:
      applyLightLevel();
      break;
  }
}

void enterConfigMode() {
  logDebug("Entering CONFIG_MODE");
  startConfigServices();
  updateStatusMessage();
}

void enterConnectingMode() {
  logDebug("Entering CONNECTING");
  stopConfigServices();
  updateStatusMessage();
}

void enterNormalMode() {
  logDebug("Entering NORMAL_MODE");
  stopConfigServices();
  WiFi.mode(WIFI_STA);
  updateStatusMessage();
  applyLightLevel();
}

void tryConnectingSavedWifi() {
  loadWifiCredentials();

  if (savedSsid.length() == 0) {
    logDebug("No saved Wi-Fi, move to CONFIG_MODE");
    setState(CONFIG_MODE);
    return;
  }

  bool connected = connectStaBlocking(savedSsid, savedPassword);

  if (connected) {
    setState(NORMAL_MODE);
  } else {
    setState(CONFIG_MODE);
  }
}

void processStateMachine() {
  switch (currentState) {
    case CONFIG_MODE:
      if (!apStarted || !serverStarted) {
        enterConfigMode();
      }
      break;

    case CONNECTING:
      if (apStarted || serverStarted) {
        enterConnectingMode();
      }

      if (lastConnectAttemptAt == 0 || millis() - lastConnectAttemptAt >= CONNECT_RETRY_INTERVAL_MS) {
        lastConnectAttemptAt = millis();
        tryConnectingSavedWifi();
      }
      break;

    case NORMAL_MODE:
      if (apStarted || serverStarted) {
        enterNormalMode();
      }

      if (WiFi.status() != WL_CONNECTED && millis() - lastConnectAttemptAt >= CONNECT_RETRY_INTERVAL_MS) {
        logDebug("Wi-Fi disconnected in NORMAL_MODE, retry connect");
        lastConnectAttemptAt = millis();
        setState(CONNECTING);
      }
      break;

    case RECONFIG_REQUESTED:
      logDebug("Processing RECONFIG_REQUESTED -> CONFIG_MODE");
      setState(CONFIG_MODE);
      break;
  }
}

void setup() {
  Serial.begin(115200);
  delay(500);

  logDebug("System boot");
  logValue("Button pin", BUTTON_PIN);
  logValue("R pin", RED_PIN);
  logValue("G pin", GREEN_PIN);
  logValue("B pin", BLUE_PIN);

  pinMode(BUTTON_PIN, INPUT_PULLUP);

  ledcSetup(RED_CH, PWM_FREQ, PWM_RESOLUTION);
  ledcSetup(GREEN_CH, PWM_FREQ, PWM_RESOLUTION);
  ledcSetup(BLUE_CH, PWM_FREQ, PWM_RESOLUTION);

  ledcAttachPin(RED_PIN, RED_CH);
  ledcAttachPin(GREEN_PIN, GREEN_CH);
  ledcAttachPin(BLUE_PIN, BLUE_CH);

  setWhiteLevel(0);

  setupWebServer();
  loadWifiCredentials();

  if (savedSsid.length() > 0) {
    setState(CONNECTING);
  } else {
    setState(CONFIG_MODE);
  }

  updateStatusMessage();
}

void loop() {
  ButtonEvent event = pollButtonEvent();
  handleButtonEvent(event);
  processStateMachine();

  if (serverStarted) {
    server.handleClient();
  }

  updateLedPattern();
  delay(10);
}
