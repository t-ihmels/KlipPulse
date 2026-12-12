#pragma once

#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266mDNS.h>
#include <DNSServer.h>
#include <ArduinoOTA.h>
#include <WebSocketsClient.h>
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <FastLED.h>
#include <math.h>

// ---------------- Firmware & Hardware Config ----------------
constexpr const char* FW_VERSION = "v1.9";
constexpr uint8_t LED_PIN = D4;        // GPIO2 on ESP8266 (D1 Mini)
constexpr uint16_t DEFAULT_LEDS = 6;
constexpr uint16_t MIN_MULTI_LEDS = 6;
constexpr uint16_t MAX_LEDS = 120;
constexpr uint8_t MAX_EXTRUDERS = 16;  // Upper buffer; actual count adapts dynamically from Moonraker
constexpr uint8_t MAX_TOOLS = 16;      // Upper buffer; actual count adapts dynamically from Moonraker
constexpr uint8_t MAX_FANS = 8;
constexpr uint8_t MODE_COUNT = 10;
constexpr uint8_t DNS_PORT = 53;
constexpr const char* CONFIG_PATH = "/klippulse_config.json";
constexpr const char* AP_SSID = "KlipPulse-Setup";

// ---------------- Timing & Thermal Thresholds ----------------
constexpr unsigned long STATE_BLINK_MS           = 350UL;
constexpr unsigned long DISCONNECT_BLINK_MS      = 160UL;
constexpr unsigned long KLIPPY_RESTART_GRACE_MS  = 30000UL; // Escalate to Error if Klippy stays down > 30s
constexpr unsigned long COLD_PREP_DEBOUNCE_MS    = 2000UL;  // Debounce before entering/exiting cold-nozzle prep
constexpr float DEFAULT_HOTEND_COOLING_MIN_C     = 50.0f;
constexpr float DEFAULT_BED_COOLING_MIN_C        = 40.0f;
constexpr float DEFAULT_CHAMBER_COOLING_MIN_C    = 35.0f;
constexpr float CHAMBER_SOAK_MARGIN_C            = 5.0f;
constexpr float CHAMBER_PREHEAT_MAX_PROGRESS     = 0.01f;  // Ignore chamber heat lag once progress > 1%
constexpr float MIN_COOLING_THRESHOLD_C          = 20.0f;
constexpr float MAX_COOLING_THRESHOLD_C          = 150.0f;
constexpr float HEATING_DEADBAND_C               = 2.0f;    // Trigger heating when temp < (target - 2°C)
constexpr float MIN_DYNAMIC_BED_DEADBAND_C       = 1.5f;
constexpr float MAX_DYNAMIC_BED_DEADBAND_C       = 5.0f;
constexpr float BED_DEADBAND_TARGET_RATIO        = 0.10f;   // 10% of bed target, clamped
constexpr float MIN_PRINT_NOZZLE_TEMP_C          = 170.0f;  // Minimum expected extrusion temp for prep check
constexpr float COLD_PREP_ENTER_DELTA_C          = 8.0f;    // Catches ~10°C anti-ooze probing offset
constexpr float COLD_PREP_CLEAR_DELTA_C          = 3.0f;    // Clears once within 3°C of expected print temp
constexpr uint16_t DEFAULT_COMPLETE_HOLD_SEC     = 30;
constexpr uint16_t MAX_COMPLETE_HOLD_SEC         = 300;
constexpr uint8_t DEFAULT_SCAN_WIDTH             = 2;
constexpr uint8_t MIN_SCAN_WIDTH                 = 1;
constexpr uint8_t MAX_SCAN_WIDTH                 = 16;
constexpr unsigned long SIM_CYCLE_MS               = 60000UL;
constexpr uint8_t MIN_PREVIEW_SECS               = 5;
constexpr uint8_t MAX_PREVIEW_SECS               = 30;
constexpr uint8_t DEFAULT_PREVIEW_SECS           = 5;

// ---------------- Mode Styles ----------------
struct ModeStyle {
  const char* key;
  const char* label;
  String anim;      // "steady", "pulse", "blink", "wigwag", "flow", "scan"
  CRGB color;
  uint8_t speed;    // 1 .. 100
  uint16_t holdSec; // Used by "complete" mode (0 .. MAX_COMPLETE_HOLD_SEC)
  uint8_t scanWidth;// Used by "scan" animation (MIN_SCAN_WIDTH .. MAX_SCAN_WIDTH)
};

// ---------------- Runtime Config ----------------
struct PulseConfig {
  String wifiSsid;
  String wifiPass;
  String moonrakerHost;             // Optional: blank disables Moonraker connection
  uint16_t moonrakerPort = 7125;
  uint16_t ledCount = DEFAULT_LEDS; // 1 or MIN_MULTI_LEDS .. MAX_LEDS (default 6)
  uint8_t brightness = 128;
  String colorOrder = "GRB";        // "GRB" (WS2812B/SK6812) or "RGB" (WS2811)
  float hotendCoolMinC = DEFAULT_HOTEND_COOLING_MIN_C;
  float bedCoolMinC = DEFAULT_BED_COOLING_MIN_C;
  float chamberCoolMinC = DEFAULT_CHAMBER_COOLING_MIN_C;
  bool simEnabled = false;          // Session-only telemetry simulator toggle
  bool apMode = false;
};

// ---------------- Extruder, Toolchanger, Fan & Printer State ----------------
struct ExtruderState {
  String name;                      // "extruder", "extruder1", ..., "extruder15"
  String dockSensorName;            // e.g. "filament_switch_sensor docked0"
  bool hasDockSensor = false;
  bool docked = false;              // true when dock switch reports filament_detected == true
  float temp = 0.0f;
  float target = 0.0f;
};

struct ToolObjState {
  String objName;                   // e.g. "tool T0" or "tool 0"
  String extruderName;              // e.g. "extruder"
  bool mounted = false;
};

struct FanState {
  String objName;                   // e.g. "fan", "fan_generic auxiliary_fan", "controller_fan chamber_fan1"
  String label;                     // Short display label
  float speed = 0.0f;               // 0.0 .. 1.0
  int rpm = -1;                     // >= 0 if Klipper reports rpm, -1 if unavailable
  bool hasRpm = false;
};

struct PrinterTelemetry {
  bool wsConnected = false;
  String klippyState = "connecting";
  bool klippyRestarting = false;
  unsigned long klippyRestartSinceMs = 0;
  String printState = "standby";
  String lastPrintState = "standby";
  String printFilename = "";
  String metadataQueriedFilename = "";
  float firstLayerExtrTemp = 0.0f;
  float firstLayerBedTemp = 0.0f;
  bool postPrintCooling = false;
  String activeLedMode = "Idle";
  unsigned long completeSinceMs = 0;
  float progress = 0.0f;            // 0.0 .. 1.0
  String activeExtruderName = "extruder";
  bool hasToolchanger = false;
  String toolchangerStatus = "ready";
  int activeToolNumber = 0;
  uint8_t toolCount = 0;
  ToolObjState tools[MAX_TOOLS];
  uint8_t extruderCount = 1;
  ExtruderState extruders[MAX_EXTRUDERS];
  uint8_t fanCount = 0;
  FanState fans[MAX_FANS];
  float bedTemp = 0.0f;
  float bedTarget = 0.0f;
  bool hasChamber = false;
  String chamberObjName = "";       // e.g. "heater_generic chamber" or "chamber"
  float chamberTemp = 0.0f;
  float chamberTarget = 0.0f;
  bool coldPrepActive = false;
  unsigned long coldCandidateSinceMs = 0;
  unsigned long warmCandidateSinceMs = 0;
};

struct EffectiveTelemetry {
  float progress = 0.0f;
  float bedTemp = 0.0f;
  float bedTarget = 0.0f;
  float firstLayerBedTemp = 0.0f;
  float firstLayerExtrTemp = 0.0f;
  bool hasChamber = false;
  float chamberTemp = 0.0f;
  float chamberTarget = 0.0f;
  bool hasToolchanger = false;
  bool toolChanging = false;
  bool activeToolDocked = false;
  int activeToolNumber = 0;
  uint8_t activeExtruderIdx = 0;
  uint8_t extruderCount = 1;
  ExtruderState extruders[MAX_EXTRUDERS];
  uint8_t fanCount = 0;
  FanState fans[MAX_FANS];
  String printState = "standby";
  String ledMode = "Idle";
  bool simulated = false;
};

// ---------------- Shared Globals (defined in src/main.cpp) ----------------
extern ModeStyle multiModeStyles[MODE_COUNT];
extern ModeStyle singleModeStyles[MODE_COUNT];
extern CRGB leds[MAX_LEDS];
extern ESP8266WebServer webServer;
extern DNSServer dnsServer;
extern WebSocketsClient wsClient;
extern PulseConfig cfg;
extern PrinterTelemetry printer;

extern unsigned long lastStateBlinkMs;
extern unsigned long lastDisconnectBlinkMs;
extern bool stateBlinkPhase;
extern bool disconnectBlinkPhase;
extern unsigned long lastWsRetryMs;
extern unsigned long ledTestUntilMs;
extern String ledTestState;

extern unsigned long modePreviewUntilMs;
extern int previewModeIdx;
extern ModeStyle previewStyle;

extern bool restartScheduled;
extern unsigned long restartAtMs;
extern unsigned long simStartMs;

// ---------------- Function Declarations ----------------
uint16_t normalizeLedCount(int raw);
bool isSingleLedCount(uint16_t count);
bool isSingleLedMode();
String sanitizeAnimForMode(const String& anim, bool singleLed);
ModeStyle* stylesForSingleLed(bool singleLed);
const ModeStyle* stylesForSingleLedConst(bool singleLed);
ModeStyle* activeModeStyles();
const ModeStyle* activeModeStylesConst();

void resetDefaultMultiModeStyles();
void resetDefaultSingleModeStyles();
void resetAllDefaultModeStyles();

void scheduleRestart(unsigned long delayMs);
uint8_t clampPreviewSecs(int secs);
uint16_t clampHoldSecs(int secs);
uint8_t clampScanWidth(int w);
float clampCoolThreshold(float val);
bool hasMoonrakerHost();
bool shouldSimulateTelemetry();

int findModeIndexByKeyInSet(const ModeStyle* set, const String& key);
int findModeIndexByKey(const String& key);
String sanitizeAnim(const String& anim);
CRGB parseHexColor(const String& hex, const CRGB& fallback);
String toHexColor(const CRGB& c);
String capitalizeText(const char* raw);
String serializeModeStylesSetJson(const ModeStyle* set, bool singleLed);
String serializeModeStylesJson();
String getConnectionMode();
String makeFanLabel(const char* objName);

void resetExtrudersToDefault();
int findExtruderIndex(const char* objName);
int findToolIndex(const char* objName);
uint8_t resolveActiveExtruderIndex();

float effectiveHotendCoolMinC(bool hasChamber, float chamberTemp);
float effectiveBedCoolMinC(bool hasChamber, float chamberTemp);
float dynamicBedHeatingDeadbandC(float bedTarget, float fallbackTargetC = 0.0f);
bool isSingleExtruderHeating(const ExtruderState& ext);
bool isSingleExtruderCooling(const ExtruderState& ext, bool hasChamber, float chamberTemp);
bool isAnyExtruderHeating(const ExtruderState* exts, uint8_t count);
bool isBedHeating(float bedTemp, float bedTarget, float fallbackTargetC = 0.0f);
bool isChamberHeating(bool hasChamber, float chamberTemp, float chamberTarget);
bool isActiveChamberHeatingForPrint(bool hasChamber, float chamberTemp, float chamberTarget, float progressVal);
bool isAnyExtruderCooling(const ExtruderState* exts, uint8_t count, bool hasChamber, float chamberTemp);
bool isBedCooling(float bedTemp, float bedTarget, bool hasChamber, float chamberTemp);
bool isChamberCooling(bool hasChamber, float chamberTemp, float chamberTarget);
bool updateDebouncedColdPrep(unsigned long nowMs, bool isPrinting, const ExtruderState& activeExt, float firstLayerExtrTemp);

String extruderLabel(uint8_t index, uint8_t count);
String formatTempPair(float temp, float target);
String formatMultiSourceBadge(const char* prefix, bool extFlag, bool bedFlag, bool chamberFlag);
String testLabelForMode(const String& mode);
EffectiveTelemetry computeEffectiveTelemetry(unsigned long nowMs);

void initLedStrip();
void loadModeSetFromJson(JsonObject modesObj, ModeStyle* set, bool singleLed, uint16_t fallbackHoldSec);
void writeModeSetToJson(JsonObject modesObj, const ModeStyle* set, bool singleLed);
bool loadConfig();
bool saveConfig();
String htmlEscape(const String& s);

CRGB scaleColor(const CRGB& base, uint8_t wave);
void clearActiveLeds();
void renderStyleRange(const ModeStyle& style, uint16_t startIdx, uint16_t spanLen, unsigned long nowMs, bool singleLed);
void drawModeStyle(const String& modeKey, const ModeStyle& style, float progressVal, unsigned long nowMs, bool singleLed);
void renderLeds(unsigned long nowMs);

void handleFavicon();
void handleRoot();
void handleModesPage();
void handlePreviewMode();
void handleCommitMode();
void handleLiveConfig();
void handleResetModes();
void handleStatus();
void handleSimToggle();
void handleScan();
void handleTest();
void handleSave();
void handleReboot();
void handleReset();
void registerWebRoutes();
void startConfigPortal();

void subscribeMoonraker();
void requestPrinterObjectsList();
void requestPrinterInfo();
void requestFileMetadataIfNeeded();
void parseDiscoveredHeaters(JsonArray objectsArr);
void applyStatusDelta(JsonObject status);
void onWsEvent(WStype_t type, uint8_t* payload, size_t length);

void setup();
void loop();
