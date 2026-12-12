#include "klippulse.h"

// ---------------- Global Instances & State ----------------
ModeStyle multiModeStyles[MODE_COUNT];
ModeStyle singleModeStyles[MODE_COUNT];
CRGB leds[MAX_LEDS];
ESP8266WebServer webServer(80);
DNSServer dnsServer;
WebSocketsClient wsClient;
PulseConfig cfg;
PrinterTelemetry printer;

unsigned long lastStateBlinkMs = 0;
unsigned long lastDisconnectBlinkMs = 0;
bool stateBlinkPhase = false;
bool disconnectBlinkPhase = false;
unsigned long lastWsRetryMs = 0;
unsigned long ledTestUntilMs = 0;
String ledTestState = "all";

unsigned long modePreviewUntilMs = 0;
int previewModeIdx = -1;
ModeStyle previewStyle;

bool restartScheduled = false;
unsigned long restartAtMs = 0;
unsigned long simStartMs = 0;

// ---------------- Mode & LED Count Helpers ----------------
uint16_t normalizeLedCount(int raw) {
  if (raw <= 1) return 1;
  // Normalize 2..5 LEDs to 1 so small counts map cleanly to Single-LED mode.
  if (raw >= 2 && raw < (int)MIN_MULTI_LEDS) return 1;
  if (raw > (int)MAX_LEDS) return MAX_LEDS;
  return (uint16_t)raw;
}

bool isSingleLedCount(uint16_t count) {
  return normalizeLedCount((int)count) == 1;
}

bool isSingleLedMode() {
  return isSingleLedCount(cfg.ledCount);
}

String sanitizeAnimForMode(const String& anim, bool singleLed) {
  String lower = anim;
  lower.toLowerCase();
  if (singleLed) {
    if (lower == "steady" || lower == "pulse" || lower == "blink") {
      return lower;
    }
    return "pulse";
  }
  if (lower == "steady" || lower == "pulse" || lower == "blink" ||
      lower == "wigwag" || lower == "flow" || lower == "scan") {
    return lower;
  }
  return "steady";
}

ModeStyle* stylesForSingleLed(bool singleLed) {
  return singleLed ? singleModeStyles : multiModeStyles;
}

const ModeStyle* stylesForSingleLedConst(bool singleLed) {
  return singleLed ? singleModeStyles : multiModeStyles;
}

ModeStyle* activeModeStyles() {
  return stylesForSingleLed(isSingleLedMode());
}

const ModeStyle* activeModeStylesConst() {
  return stylesForSingleLedConst(isSingleLedMode());
}

void resetDefaultMultiModeStyles() {
  multiModeStyles[0] = ModeStyle{"idle",       "Idle",                 "pulse",  CRGB(255, 255, 255), 25, 0, DEFAULT_SCAN_WIDTH};
  multiModeStyles[1] = ModeStyle{"heating",    "Heating",              "flow",   CRGB(255, 130, 0),   55, 0, DEFAULT_SCAN_WIDTH};
  multiModeStyles[2] = ModeStyle{"cooling",    "Cooling",              "pulse",  CRGB(0, 185, 255),   25, 0, DEFAULT_SCAN_WIDTH};
  multiModeStyles[3] = ModeStyle{"printing",   "Printing",             "steady", CRGB(255, 255, 255), 50, 0, DEFAULT_SCAN_WIDTH};
  multiModeStyles[4] = ModeStyle{"paused",     "Paused",               "pulse",  CRGB(255, 175, 0),   40, 0, DEFAULT_SCAN_WIDTH};
  multiModeStyles[5] = ModeStyle{"complete",   "Complete",             "steady", CRGB(0, 255, 0),     50, DEFAULT_COMPLETE_HOLD_SEC, DEFAULT_SCAN_WIDTH};
  multiModeStyles[6] = ModeStyle{"error",      "Error",                "pulse",  CRGB(255, 0, 0),     75, 0, DEFAULT_SCAN_WIDTH};
  multiModeStyles[7] = ModeStyle{"wifi_conn",  "Wi-Fi Connecting",     "wigwag", CRGB(255, 175, 0),   45, 0, DEFAULT_SCAN_WIDTH};
  multiModeStyles[8] = ModeStyle{"mr_conn",    "Moonraker Connecting", "wigwag", CRGB(20, 130, 255),  45, 0, DEFAULT_SCAN_WIDTH};
  multiModeStyles[9] = ModeStyle{"restarting", "Restarting",           "wigwag", CRGB(170, 0, 255),   55, 0, DEFAULT_SCAN_WIDTH};
}

void resetDefaultSingleModeStyles() {
  singleModeStyles[0] = ModeStyle{"idle",       "Idle",                 "pulse",  CRGB(255, 255, 255), 20, 0, 1};
  singleModeStyles[1] = ModeStyle{"heating",    "Heating",              "steady", CRGB(255, 130, 0),   50, 0, 1};
  singleModeStyles[2] = ModeStyle{"cooling",    "Cooling",              "pulse",  CRGB(0, 185, 255),   30, 0, 1};
  singleModeStyles[3] = ModeStyle{"printing",   "Printing",             "steady", CRGB(255, 255, 255), 50, 0, 1};
  singleModeStyles[4] = ModeStyle{"paused",     "Paused",               "pulse",  CRGB(255, 130, 0),   45, 0, 1};
  singleModeStyles[5] = ModeStyle{"complete",   "Complete",             "steady", CRGB(0, 255, 0),     50, DEFAULT_COMPLETE_HOLD_SEC, 1};
  singleModeStyles[6] = ModeStyle{"error",      "Error",                "blink",  CRGB(255, 0, 0),     85, 0, 1};
  singleModeStyles[7] = ModeStyle{"wifi_conn",  "Wi-Fi Connecting",     "blink",  CRGB(0, 185, 255),   55, 0, 1};
  singleModeStyles[8] = ModeStyle{"mr_conn",    "Moonraker Connecting", "blink",  CRGB(0, 185, 255),   80, 0, 1};
  singleModeStyles[9] = ModeStyle{"restarting", "Restarting",           "pulse",  CRGB(170, 0, 255),   70, 0, 1};
}

void resetAllDefaultModeStyles() {
  resetDefaultMultiModeStyles();
  resetDefaultSingleModeStyles();
}

void scheduleRestart(unsigned long delayMs) {
  restartScheduled = true;
  restartAtMs = millis() + delayMs;
}

uint8_t clampPreviewSecs(int secs) {
  return (uint8_t)constrain(secs, (int)MIN_PREVIEW_SECS, (int)MAX_PREVIEW_SECS);
}

uint16_t clampHoldSecs(int secs) {
  return (uint16_t)constrain(secs, 0, (int)MAX_COMPLETE_HOLD_SEC);
}

uint8_t clampScanWidth(int w) {
  return (uint8_t)constrain(w, (int)MIN_SCAN_WIDTH, (int)MAX_SCAN_WIDTH);
}

float clampCoolThreshold(float val) {
  if (isnan(val)) return DEFAULT_HOTEND_COOLING_MIN_C;
  return constrain(val, MIN_COOLING_THRESHOLD_C, MAX_COOLING_THRESHOLD_C);
}

bool hasMoonrakerHost() {
  String trimmed = cfg.moonrakerHost;
  trimmed.trim();
  return trimmed.length() > 0;
}

bool shouldSimulateTelemetry() {
  return !cfg.apMode && (WiFi.status() == WL_CONNECTED) && cfg.simEnabled;
}

int findModeIndexByKeyInSet(const ModeStyle* set, const String& key) {
  for (uint8_t i = 0; i < MODE_COUNT; ++i) {
    if (key == set[i].key) return (int)i;
  }
  return -1;
}

int findModeIndexByKey(const String& key) {
  return findModeIndexByKeyInSet(activeModeStylesConst(), key);
}

String sanitizeAnim(const String& anim) {
  return sanitizeAnimForMode(anim, isSingleLedMode());
}

CRGB parseHexColor(const String& hex, const CRGB& fallback) {
  String s = hex;
  s.trim();
  if (s.startsWith("#")) s.remove(0, 1);
  if (s.length() != 6) return fallback;
  char* endPtr = nullptr;
  long val = strtol(s.c_str(), &endPtr, 16);
  // Reject partial hex strings so trailing non-hex characters are not silently ignored.
  if (endPtr == nullptr || *endPtr != '\0') return fallback;
  return CRGB((uint8_t)((val >> 16) & 0xFF),
              (uint8_t)((val >> 8) & 0xFF),
              (uint8_t)(val & 0xFF));
}

String toHexColor(const CRGB& c) {
  char buf[8];
  snprintf(buf, sizeof(buf), "#%02x%02x%02x", c.r, c.g, c.b);
  return String(buf);
}

String capitalizeText(const char* raw) {
  String s(raw);
  s.trim();
  bool capNext = true;
  for (size_t i = 0; i < s.length(); ++i) {
    char c = s[i];
    if (c == ' ' || c == '-' || c == '/') {
      capNext = true;
    } else if (capNext) {
      s.setCharAt(i, (char)toupper((unsigned char)c));
      capNext = false;
    }
  }
  return s;
}

String serializeModeStylesSetJson(const ModeStyle* set, bool singleLed) {
  String stylesJson = "[";
  for (uint8_t i = 0; i < MODE_COUNT; ++i) {
    if (i > 0) stylesJson += ",";
    String capLabel = capitalizeText(set[i].label);
    String safeAnim = sanitizeAnimForMode(set[i].anim, singleLed);
    stylesJson += "{\"key\":\"";
    stylesJson += set[i].key;
    stylesJson += "\",\"label\":\"";
    stylesJson += capLabel;
    stylesJson += "\",\"anim\":\"";
    stylesJson += safeAnim;
    stylesJson += "\",\"color\":\"";
    stylesJson += toHexColor(set[i].color);
    stylesJson += "\",\"speed\":";
    stylesJson += String(set[i].speed);
    stylesJson += ",\"hold_sec\":";
    stylesJson += String(set[i].holdSec);
    stylesJson += ",\"scan_width\":";
    stylesJson += String(singleLed ? 1 : set[i].scanWidth);
    stylesJson += "}";
  }
  stylesJson += "]";
  return stylesJson;
}

String serializeModeStylesJson() {
  bool singleLed = isSingleLedMode();
  return serializeModeStylesSetJson(stylesForSingleLedConst(singleLed), singleLed);
}

String getConnectionMode() {
  if (cfg.apMode) return F("Setup AP");
  if (WiFi.status() != WL_CONNECTED) return F("Wi-Fi Connecting");
  if (cfg.simEnabled) return F("Simulator Active");
  if (!hasMoonrakerHost()) return F("Moonraker Disabled");
  if (!printer.wsConnected) return F("Moonraker Connecting");
  return F("Connected");
}

String makeFanLabel(const char* objName) {
  String s(objName);
  if (s == "fan") return F("Part Fan");
  if (s.startsWith("fan_generic ")) {
    String sub = s.substring(12);
    sub.replace('_', ' ');
    return capitalizeText(sub.c_str());
  }
  if (s.startsWith("controller_fan ")) {
    String sub = s.substring(15);
    sub.replace('_', ' ');
    return capitalizeText(sub.c_str());
  }
  return s;
}

// ---------------- Printer & Thermal Logic ----------------
void resetExtrudersToDefault() {
  printer.activeExtruderName = "extruder";
  printer.hasToolchanger = false;
  printer.toolchangerStatus = "ready";
  printer.activeToolNumber = 0;
  printer.toolCount = 0;
  for (uint8_t i = 0; i < MAX_TOOLS; ++i) {
    printer.tools[i].objName = "";
    printer.tools[i].extruderName = "";
    printer.tools[i].mounted = false;
  }
  printer.extruderCount = 1;
  printer.extruders[0].name = "extruder";
  printer.extruders[0].dockSensorName = "";
  printer.extruders[0].hasDockSensor = false;
  printer.extruders[0].docked = false;
  printer.extruders[0].temp = 0.0f;
  printer.extruders[0].target = 0.0f;
  for (uint8_t i = 1; i < MAX_EXTRUDERS; ++i) {
    printer.extruders[i].name = "";
    printer.extruders[i].dockSensorName = "";
    printer.extruders[i].hasDockSensor = false;
    printer.extruders[i].docked = false;
    printer.extruders[i].temp = 0.0f;
    printer.extruders[i].target = 0.0f;
  }
  printer.fanCount = 0;
  for (uint8_t i = 0; i < MAX_FANS; ++i) {
    printer.fans[i].objName = "";
    printer.fans[i].label = "";
    printer.fans[i].speed = 0.0f;
    printer.fans[i].rpm = -1;
    printer.fans[i].hasRpm = false;
  }
  printer.hasChamber = false;
  printer.chamberObjName = "";
  printer.chamberTemp = 0.0f;
  printer.chamberTarget = 0.0f;
}

int findExtruderIndex(const char* objName) {
  for (uint8_t i = 0; i < printer.extruderCount; ++i) {
    if (printer.extruders[i].name == objName) {
      return (int)i;
    }
  }
  return -1;
}

int findToolIndex(const char* objName) {
  for (uint8_t i = 0; i < printer.toolCount; ++i) {
    if (printer.tools[i].objName == objName) {
      return (int)i;
    }
  }
  return -1;
}

uint8_t resolveActiveExtruderIndex() {
  if (printer.hasToolchanger && printer.activeToolNumber >= 0 && printer.activeToolNumber < (int)printer.toolCount) {
    const String& mappedExt = printer.tools[printer.activeToolNumber].extruderName;
    if (mappedExt.length() > 0) {
      int mappedIdx = findExtruderIndex(mappedExt.c_str());
      if (mappedIdx >= 0 && mappedIdx < (int)printer.extruderCount) {
        return (uint8_t)mappedIdx;
      }
    }
  }
  int idx = findExtruderIndex(printer.activeExtruderName.c_str());
  if (idx >= 0 && idx < (int)printer.extruderCount) {
    return (uint8_t)idx;
  }
  return 0;
}

float effectiveHotendCoolMinC(bool hasChamber, float chamberTemp) {
  float thresh = cfg.hotendCoolMinC;
  // Raise the cooling cutoff above ambient chamber heat so soak temperatures don't stay stuck in Cooling.
  if (hasChamber && chamberTemp > cfg.chamberCoolMinC) {
    thresh = max(thresh, chamberTemp + CHAMBER_SOAK_MARGIN_C);
  }
  return thresh;
}

float effectiveBedCoolMinC(bool hasChamber, float chamberTemp) {
  float thresh = cfg.bedCoolMinC;
  if (hasChamber && chamberTemp > cfg.chamberCoolMinC) {
    thresh = max(thresh, chamberTemp + CHAMBER_SOAK_MARGIN_C);
  }
  return thresh;
}

float dynamicBedHeatingDeadbandC(float bedTarget, float fallbackTargetC) {
  float effectiveTarget = (bedTarget > 1.0f) ? bedTarget : fallbackTargetC;
  if (effectiveTarget <= 1.0f) {
    return HEATING_DEADBAND_C;
  }
  float scaled = effectiveTarget * BED_DEADBAND_TARGET_RATIO;
  return constrain(scaled, MIN_DYNAMIC_BED_DEADBAND_C, MAX_DYNAMIC_BED_DEADBAND_C);
}

bool isSingleExtruderHeating(const ExtruderState& ext) {
  return ext.target > 1.0f && ext.temp < (ext.target - HEATING_DEADBAND_C);
}

bool isSingleExtruderCooling(const ExtruderState& ext, bool hasChamber, float chamberTemp) {
  return ext.target <= 1.0f && ext.temp > effectiveHotendCoolMinC(hasChamber, chamberTemp);
}

bool isAnyExtruderHeating(const ExtruderState* exts, uint8_t count) {
  for (uint8_t i = 0; i < count; ++i) {
    if (isSingleExtruderHeating(exts[i])) {
      return true;
    }
  }
  return false;
}

bool isBedHeating(float bedTemp, float bedTarget, float fallbackTargetC) {
  if (bedTarget <= 1.0f) return false;
  float deadband = dynamicBedHeatingDeadbandC(bedTarget, fallbackTargetC);
  return bedTemp < (bedTarget - deadband);
}

bool isChamberHeating(bool hasChamber, float chamberTemp, float chamberTarget) {
  return hasChamber && chamberTarget > 1.0f && chamberTemp < (chamberTarget - HEATING_DEADBAND_C);
}

bool isActiveChamberHeatingForPrint(bool hasChamber, float chamberTemp, float chamberTarget, float progressVal) {
  if (!isChamberHeating(hasChamber, chamberTemp, chamberTarget)) return false;
  // Passive chambers often lag behind target mid-print; treat as active heating only during initial preheat.
  return progressVal <= CHAMBER_PREHEAT_MAX_PROGRESS;
}

bool isAnyExtruderCooling(const ExtruderState* exts, uint8_t count, bool hasChamber, float chamberTemp) {
  for (uint8_t i = 0; i < count; ++i) {
    if (isSingleExtruderCooling(exts[i], hasChamber, chamberTemp)) {
      return true;
    }
  }
  return false;
}

bool isBedCooling(float bedTemp, float bedTarget, bool hasChamber, float chamberTemp) {
  return bedTarget <= 1.0f && bedTemp > effectiveBedCoolMinC(hasChamber, chamberTemp);
}

bool isChamberCooling(bool hasChamber, float chamberTemp, float chamberTarget) {
  return hasChamber && chamberTarget <= 1.0f && chamberTemp > cfg.chamberCoolMinC;
}

bool updateDebouncedColdPrep(unsigned long nowMs, bool isPrinting, const ExtruderState& activeExt, float firstLayerExtrTemp) {
  if (!isPrinting) {
    printer.coldPrepActive = false;
    printer.coldCandidateSinceMs = 0;
    printer.warmCandidateSinceMs = 0;
    return false;
  }

  float expectedPrintTemp = (activeExt.target > 1.0f) ? activeExt.target : firstLayerExtrTemp;
  if (expectedPrintTemp < MIN_PRINT_NOZZLE_TEMP_C) {
    printer.coldPrepActive = false;
    printer.coldCandidateSinceMs = 0;
    printer.warmCandidateSinceMs = 0;
    return false;
  }

  bool rawCold = activeExt.temp < (expectedPrintTemp - COLD_PREP_ENTER_DELTA_C);
  bool rawWarm = activeExt.temp >= (expectedPrintTemp - COLD_PREP_CLEAR_DELTA_C);

  if (rawCold) {
    printer.warmCandidateSinceMs = 0;
    if (printer.coldCandidateSinceMs == 0) {
      printer.coldCandidateSinceMs = nowMs;
    } else if (!printer.coldPrepActive && (nowMs - printer.coldCandidateSinceMs) >= COLD_PREP_DEBOUNCE_MS) {
      printer.coldPrepActive = true;
    }
  } else if (rawWarm) {
    printer.coldCandidateSinceMs = 0;
    if (printer.warmCandidateSinceMs == 0) {
      printer.warmCandidateSinceMs = nowMs;
    } else if (printer.coldPrepActive && (nowMs - printer.warmCandidateSinceMs) >= COLD_PREP_DEBOUNCE_MS) {
      printer.coldPrepActive = false;
    }
  } else {
    printer.coldCandidateSinceMs = 0;
    printer.warmCandidateSinceMs = 0;
  }

  return printer.coldPrepActive;
}

String extruderLabel(uint8_t index, uint8_t count) {
  return (count <= 1) ? String(F("Extruder")) : (F("T") + String(index));
}

String formatTempPair(float temp, float target) {
  return String(temp, 1) + F(" / ") + String(target, 0) + F(" °C");
}

String formatMultiSourceBadge(const char* prefix, bool extFlag, bool bedFlag, bool chamberFlag) {
  String items[3];
  uint8_t n = 0;
  if (extFlag) items[n++] = F("Hotend");
  if (bedFlag) items[n++] = F("Bed");
  if (chamberFlag) items[n++] = F("Chamber");
  if (n == 0) return F("");

  String out = String(prefix) + F(": ") + items[0];
  if (n == 2) {
    out += F(" & ") + items[1];
  } else if (n == 3) {
    out += F(", ") + items[1] + F(" & ") + items[2];
  }
  return out;
}

String testLabelForMode(const String& mode) {
  if (mode == "all") return F("All (RGB)");
  int idx = findModeIndexByKey(mode);
  if (idx >= 0) return String(activeModeStylesConst()[idx].label);
  return F("Idle");
}

EffectiveTelemetry computeEffectiveTelemetry(unsigned long nowMs) {
  EffectiveTelemetry out;
  out.extruderCount = max<uint8_t>(1, min<uint8_t>(printer.extruderCount, MAX_EXTRUDERS));
  for (uint8_t i = 0; i < out.extruderCount; ++i) {
    out.extruders[i] = printer.extruders[i];
  }
  out.fanCount = min<uint8_t>(printer.fanCount, MAX_FANS);
  for (uint8_t i = 0; i < out.fanCount; ++i) {
    out.fans[i] = printer.fans[i];
  }
  out.activeExtruderIdx = min<uint8_t>(resolveActiveExtruderIndex(), (uint8_t)(out.extruderCount - 1));
  out.hasToolchanger = printer.hasToolchanger;
  out.activeToolNumber = printer.activeToolNumber;
  out.activeToolDocked = out.extruders[out.activeExtruderIdx].hasDockSensor &&
                         out.extruders[out.activeExtruderIdx].docked;
  out.toolChanging = (printer.hasToolchanger &&
                      (printer.toolchangerStatus == "changing" || printer.activeToolNumber < 0)) ||
                     out.activeToolDocked;
  out.progress = constrain(printer.progress, 0.0f, 1.0f);
  out.bedTemp = printer.bedTemp;
  out.bedTarget = printer.bedTarget;
  out.firstLayerBedTemp = printer.firstLayerBedTemp;
  out.firstLayerExtrTemp = printer.firstLayerExtrTemp;
  out.hasChamber = printer.hasChamber;
  out.chamberTemp = printer.chamberTemp;
  out.chamberTarget = printer.chamberTarget;
  out.printState = printer.printState;

  if (shouldSimulateTelemetry()) {
    out.simulated = true;
    out.firstLayerBedTemp = 0.0f;
    out.firstLayerExtrTemp = 210.0f;
    out.extruderCount = 2;
    out.extruders[0].name = "extruder";
    out.extruders[0].hasDockSensor = true;
    out.extruders[1].name = "extruder1";
    out.extruders[1].hasDockSensor = true;
    out.hasToolchanger = true;
    out.activeToolNumber = 0;
    out.activeExtruderIdx = 0;
    out.toolChanging = false;
    out.activeToolDocked = false;
    out.hasChamber = true;
    out.fanCount = 2;
    out.fans[0] = FanState{"fan", "Part Fan", 0.75f, 4200, true};
    out.fans[1] = FanState{"controller_fan chamber_fan1", "Chamber Fan1", 0.50f, 2100, true};

    unsigned long phase = (nowMs - simStartMs) % SIM_CYCLE_MS;
    float tNorm = (float)phase / (float)SIM_CYCLE_MS;

    if (tNorm < 0.15f) {
      float k = tNorm / 0.15f;
      out.printState = "printing";
      out.progress = 0.0f;
      out.extruders[0].docked = false;
      out.extruders[1].docked = true;
      out.extruders[0].target = 210.0f;
      out.extruders[0].temp = 24.0f + k * 184.0f;
      out.extruders[1].target = 150.0f;
      out.extruders[1].temp = 23.5f + k * 126.5f;
      out.bedTarget = 60.0f;
      out.bedTemp = 22.0f + k * 37.0f;
      out.chamberTarget = 45.0f;
      out.chamberTemp = 23.0f + k * 20.0f;
      out.fans[0].speed = 0.20f;
      out.fans[0].rpm = 1100;
      out.fans[1].speed = 0.60f;
      out.fans[1].rpm = 2500;
      out.ledMode = F("Heating");
    } else if (tNorm < 0.50f) {
      float k = (tNorm - 0.15f) / 0.35f;
      out.printState = "printing";
      out.progress = k * 0.72f;
      out.extruders[0].docked = false;
      out.extruders[1].docked = true;
      out.extruders[0].target = 210.0f;
      out.extruders[0].temp = 209.2f + sinf(k * 18.0f) * 1.4f;
      out.extruders[1].target = 150.0f;
      out.extruders[1].temp = 150.0f + sinf(k * 10.0f) * 0.8f;
      out.bedTarget = 60.0f;
      out.bedTemp = 59.8f + cosf(k * 12.0f) * 0.5f;
      out.chamberTarget = 45.0f;
      out.chamberTemp = 44.8f + sinf(k * 10.0f) * 0.4f;
      out.fans[0].speed = 0.80f;
      out.fans[0].rpm = 4480;
      out.fans[1].speed = 0.45f;
      out.fans[1].rpm = 1890;
      out.ledMode = (isSingleExtruderHeating(out.extruders[out.activeExtruderIdx]) ||
                     isActiveChamberHeatingForPrint(out.hasChamber, out.chamberTemp, out.chamberTarget, out.progress))
                    ? F("Heating") : F("Printing");
    } else if (tNorm < 0.60f) {
      out.printState = "paused";
      out.progress = 0.72f;
      out.extruders[0].docked = false;
      out.extruders[1].docked = true;
      out.extruders[0].target = 210.0f;
      out.extruders[0].temp = 210.0f;
      out.extruders[1].target = 150.0f;
      out.extruders[1].temp = 150.0f;
      out.bedTarget = 60.0f;
      out.bedTemp = 60.0f;
      out.chamberTarget = 45.0f;
      out.chamberTemp = 45.0f;
      out.fans[0].speed = 0.10f;
      out.fans[0].rpm = 560;
      out.ledMode = F("Paused");
    } else if (tNorm < 0.78f) {
      float k = (tNorm - 0.60f) / 0.18f;
      out.printState = "printing";
      out.progress = 0.72f + k * 0.28f;
      out.activeToolNumber = 1;
      out.activeExtruderIdx = 1;
      out.extruders[0].docked = true;
      out.extruders[1].docked = (k < 0.12f);
      out.activeToolDocked = out.extruders[1].docked;
      out.toolChanging = (k < 0.15f) || out.activeToolDocked;
      out.extruders[0].target = 150.0f;
      out.extruders[0].temp = max(150.0f, 210.0f - k * 140.0f);
      out.extruders[1].target = 205.0f;
      out.extruders[1].temp = min(205.0f, 150.0f + k * 165.0f);
      out.bedTarget = 60.0f;
      out.bedTemp = 60.0f;
      out.chamberTarget = 45.0f;
      out.chamberTemp = 45.0f;
      bool activeWarming = isSingleExtruderHeating(out.extruders[out.activeExtruderIdx]);
      out.ledMode = (out.toolChanging || activeWarming) ? F("Heating") : F("Printing");
    } else if (tNorm < 0.82f) {
      float k = (tNorm - 0.78f) / 0.04f;
      out.printState = "complete";
      out.progress = 1.0f;
      out.activeToolNumber = 1;
      out.activeExtruderIdx = 1;
      out.extruders[0].docked = true;
      out.extruders[1].docked = false;
      out.extruders[0].target = 0.0f;
      out.extruders[0].temp = 150.0f - k * 10.0f;
      out.extruders[1].target = 0.0f;
      out.extruders[1].temp = 205.0f - k * 25.0f;
      out.bedTarget = 0.0f;
      out.bedTemp = 60.0f - k * 5.0f;
      out.chamberTarget = 0.0f;
      out.chamberTemp = 45.0f - k * 3.0f;
      out.ledMode = F("Complete");
    } else if (tNorm < 0.88f) {
      float k = (tNorm - 0.82f) / 0.06f;
      out.printState = "complete";
      out.progress = 1.0f;
      out.extruders[0].docked = true;
      out.extruders[1].docked = false;
      out.extruders[0].target = 0.0f;
      out.extruders[0].temp = max(24.0f, 140.0f - k * 116.0f);
      out.extruders[1].target = 0.0f;
      out.extruders[1].temp = 180.0f - k * 125.0f;
      out.bedTarget = 0.0f;
      out.bedTemp = 55.0f - k * 14.0f;
      out.chamberTarget = 0.0f;
      out.chamberTemp = 42.0f - k * 6.0f;
      out.fans[0].speed = 1.0f;
      out.fans[0].rpm = 5600;
      out.ledMode = F("Cooling");
    } else if (tNorm < 0.92f) {
      float k = (tNorm - 0.88f) / 0.04f;
      out.printState = "error";
      out.progress = 1.0f;
      out.extruders[0].target = 0.0f;
      out.extruders[0].temp = 24.0f;
      out.extruders[1].target = 0.0f;
      out.extruders[1].temp = 55.0f - k * 15.0f;
      out.bedTarget = 0.0f;
      out.bedTemp = 41.0f - k * 8.0f;
      out.chamberTarget = 0.0f;
      out.chamberTemp = 36.0f - k * 6.0f;
      out.ledMode = F("Error");
    } else if (tNorm < 0.96f) {
      float k = (tNorm - 0.92f) / 0.04f;
      out.printState = "restarting";
      out.progress = 0.0f;
      out.extruders[0].target = 0.0f;
      out.extruders[0].temp = 24.0f;
      out.extruders[1].target = 0.0f;
      out.extruders[1].temp = 40.0f - k * 8.0f;
      out.bedTarget = 0.0f;
      out.bedTemp = 33.0f - k * 5.0f;
      out.chamberTarget = 0.0f;
      out.chamberTemp = 30.0f - k * 4.0f;
      out.ledMode = F("Restarting");
    } else {
      float k = (tNorm - 0.96f) / 0.04f;
      out.printState = "standby";
      out.progress = 0.0f;
      out.extruders[0].target = 0.0f;
      out.extruders[0].temp = 24.0f;
      out.extruders[1].target = 0.0f;
      out.extruders[1].temp = max(24.0f, 32.0f - k * 8.0f);
      out.bedTarget = 0.0f;
      out.bedTemp = max(22.0f, 28.0f - k * 6.0f);
      out.chamberTarget = 0.0f;
      out.chamberTemp = max(23.0f, 26.0f - k * 3.0f);
      out.fans[0].speed = 0.0f;
      out.fans[0].rpm = 0;
      out.fans[1].speed = 0.0f;
      out.fans[1].rpm = 0;
      out.ledMode = F("Idle");
    }

    if (nowMs < ledTestUntilMs) {
      out.ledMode = testLabelForMode(ledTestState);
    }
    return out;
  }

  if (nowMs < ledTestUntilMs) {
    out.ledMode = testLabelForMode(ledTestState);
    return out;
  }
  if (cfg.apMode) {
    out.ledMode = F("Idle");
    return out;
  }
  if (WiFi.status() != WL_CONNECTED) {
    out.ledMode = F("Paused");
    return out;
  }
  if (!hasMoonrakerHost() || !printer.wsConnected) {
    out.ledMode = F("Idle");
    return out;
  }

  const ModeStyle* curStyles = activeModeStylesConst();
  bool isPrinting = (printer.printState == "printing");
  const ExtruderState& activeExt = out.extruders[out.activeExtruderIdx];
  bool activeExtHeat = isSingleExtruderHeating(activeExt);
  bool bedHeat = isBedHeating(out.bedTemp, out.bedTarget, out.firstLayerBedTemp);
  bool chamberHeat = isActiveChamberHeatingForPrint(out.hasChamber, out.chamberTemp, out.chamberTarget, out.progress);
  bool coldPrep = updateDebouncedColdPrep(nowMs, isPrinting, activeExt, out.firstLayerExtrTemp);
  bool extCool = isAnyExtruderCooling(out.extruders, out.extruderCount, out.hasChamber, out.chamberTemp);
  bool bedCool = isBedCooling(out.bedTemp, out.bedTarget, out.hasChamber, out.chamberTemp);
  bool chamberCool = isChamberCooling(out.hasChamber, out.chamberTemp, out.chamberTarget);

  unsigned long completeHoldMs = (unsigned long)curStyles[5].holdSec * 1000UL;
  bool inCompleteHold = (printer.printState == "complete") &&
                        (completeHoldMs > 0UL) &&
                        ((nowMs - printer.completeSinceMs) < completeHoldMs);

  float extThresh = effectiveHotendCoolMinC(out.hasChamber, out.chamberTemp);
  float bedThresh = effectiveBedCoolMinC(out.hasChamber, out.chamberTemp);
  bool allHeatersOffAndCold = (out.bedTarget <= 1.0f && out.bedTemp <= bedThresh) &&
                              (!out.hasChamber || (out.chamberTarget <= 1.0f && out.chamberTemp <= cfg.chamberCoolMinC));
  for (uint8_t i = 0; i < out.extruderCount; ++i) {
    if (out.extruders[i].target > 1.0f || out.extruders[i].temp > extThresh) {
      allHeatersOffAndCold = false;
      break;
    }
  }
  if (!inCompleteHold && allHeatersOffAndCold) {
    printer.postPrintCooling = false;
  }

  bool inRestartGrace = printer.klippyRestarting &&
                        (printer.klippyRestartSinceMs > 0UL) &&
                        ((nowMs - printer.klippyRestartSinceMs) < KLIPPY_RESTART_GRACE_MS);

  if (printer.printState == "error" || (printer.klippyState == "error" && !inRestartGrace)) {
    out.ledMode = F("Error");
  } else if (inRestartGrace) {
    out.ledMode = F("Restarting");
  } else if (isPrinting && (activeExtHeat || bedHeat || chamberHeat || coldPrep || out.toolChanging)) {
    out.ledMode = F("Heating");
  } else if (isPrinting) {
    out.ledMode = F("Printing");
  } else if (printer.printState == "paused") {
    out.ledMode = F("Paused");
  } else if (inCompleteHold) {
    out.ledMode = F("Complete");
  } else if (printer.postPrintCooling && (extCool || bedCool || chamberCool)) {
    out.ledMode = F("Cooling");
  } else {
    out.ledMode = F("Idle");
  }
  return out;
}

void initLedStrip() {
  uint16_t count = normalizeLedCount((int)cfg.ledCount);
  cfg.ledCount = count;
  if (cfg.colorOrder == "RGB") {
    FastLED.addLeds<WS2812B, LED_PIN, RGB>(leds, count);
  } else {
    FastLED.addLeds<WS2812B, LED_PIN, GRB>(leds, count);
  }
  FastLED.setBrightness(cfg.brightness);
}

// ---------------- Config Persistence ----------------
void loadModeSetFromJson(JsonObject modesObj, ModeStyle* set, bool singleLed, uint16_t fallbackHoldSec) {
  set[5].holdSec = fallbackHoldSec;
  if (modesObj.isNull()) return;
  for (uint8_t i = 0; i < MODE_COUNT; ++i) {
    const char* k = set[i].key;
    if (modesObj[k].is<JsonObject>()) {
      JsonObject m = modesObj[k].as<JsonObject>();
      if (!m["anim"].isNull()) set[i].anim = sanitizeAnimForMode(m["anim"].as<String>(), singleLed);
      if (!m["color"].isNull()) set[i].color = parseHexColor(m["color"].as<String>(), set[i].color);
      if (!m["speed"].isNull()) set[i].speed = (uint8_t)constrain(m["speed"].as<int>(), 1, 100);
      if (strcmp(k, "complete") == 0 && !m["hold_sec"].isNull()) {
        set[i].holdSec = clampHoldSecs(m["hold_sec"].as<int>());
      }
      if (!m["scan_width"].isNull()) {
        set[i].scanWidth = singleLed ? 1 : clampScanWidth(m["scan_width"].as<int>());
      }
    }
    set[i].anim = sanitizeAnimForMode(set[i].anim, singleLed);
    if (singleLed) set[i].scanWidth = 1;
  }
}

void writeModeSetToJson(JsonObject modesObj, const ModeStyle* set, bool singleLed) {
  for (uint8_t i = 0; i < MODE_COUNT; ++i) {
    JsonObject m = modesObj[set[i].key].to<JsonObject>();
    m["anim"] = sanitizeAnimForMode(set[i].anim, singleLed);
    m["color"] = toHexColor(set[i].color);
    m["speed"] = set[i].speed;
    if (strcmp(set[i].key, "complete") == 0) {
      m["hold_sec"] = set[i].holdSec;
    }
    m["scan_width"] = singleLed ? 1 : set[i].scanWidth;
  }
}

bool loadConfig() {
  if (!LittleFS.begin()) {
    Serial.println(F("[KlipPulse] LittleFS mount failed"));
    return false;
  }
  if (!LittleFS.exists(CONFIG_PATH)) {
    Serial.println(F("[KlipPulse] No config file found; starting Setup AP"));
    return false;
  }
  File f = LittleFS.open(CONFIG_PATH, "r");
  if (!f) {
    Serial.println(F("[KlipPulse] Failed to open config file"));
    return false;
  }

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, f);
  f.close();
  if (err) {
    Serial.printf("[KlipPulse] Config JSON error: %s\n", err.c_str());
    return false;
  }

  cfg.wifiSsid = doc["wifi_ssid"] | "";
  cfg.wifiPass = doc["wifi_pass"] | "";
  cfg.moonrakerHost = doc["moonraker_host"] | "";
  cfg.moonrakerPort = doc["moonraker_port"] | 7125;
  cfg.ledCount = normalizeLedCount((int)(doc["led_count"] | DEFAULT_LEDS));
  cfg.brightness = doc["brightness"] | 128;
  cfg.colorOrder = doc["color_order"] | "GRB";
  cfg.hotendCoolMinC = clampCoolThreshold(doc["hotend_cool_min_c"] | DEFAULT_HOTEND_COOLING_MIN_C);
  cfg.bedCoolMinC = clampCoolThreshold(doc["bed_cool_min_c"] | DEFAULT_BED_COOLING_MIN_C);
  cfg.chamberCoolMinC = clampCoolThreshold(doc["chamber_cool_min_c"] | DEFAULT_CHAMBER_COOLING_MIN_C);

  uint16_t legacyHoldSec = clampHoldSecs((int)(doc["complete_hold_sec"] | DEFAULT_COMPLETE_HOLD_SEC));

  // Migrate pre-v1.9 configs that stored a single "modes" map into modes_multi.
  if (doc["modes_multi"].is<JsonObject>()) {
    loadModeSetFromJson(doc["modes_multi"].as<JsonObject>(), multiModeStyles, false, legacyHoldSec);
  } else if (doc["modes"].is<JsonObject>()) {
    loadModeSetFromJson(doc["modes"].as<JsonObject>(), multiModeStyles, false, legacyHoldSec);
  } else {
    multiModeStyles[5].holdSec = legacyHoldSec;
  }

  if (doc["modes_single"].is<JsonObject>()) {
    loadModeSetFromJson(doc["modes_single"].as<JsonObject>(), singleModeStyles, true, legacyHoldSec);
  } else {
    singleModeStyles[5].holdSec = legacyHoldSec;
  }

  Serial.printf("[KlipPulse] Loaded config (SSID=%s, LEDs=%u [%s], Order=%s, Cool=%.0f/%.0f/%.0fC)\n",
                cfg.wifiSsid.c_str(), cfg.ledCount, isSingleLedMode() ? "Single" : "Multi",
                cfg.colorOrder.c_str(), cfg.hotendCoolMinC, cfg.bedCoolMinC, cfg.chamberCoolMinC);
  return cfg.wifiSsid.length() > 0;
}

bool saveConfig() {
  if (!LittleFS.begin()) {
    return false;
  }
  File f = LittleFS.open(CONFIG_PATH, "w");
  if (!f) {
    return false;
  }

  cfg.ledCount = normalizeLedCount((int)cfg.ledCount);

  JsonDocument doc;
  doc["wifi_ssid"] = cfg.wifiSsid;
  doc["wifi_pass"] = cfg.wifiPass;
  doc["moonraker_host"] = cfg.moonrakerHost;
  doc["moonraker_port"] = cfg.moonrakerPort;
  doc["led_count"] = cfg.ledCount;
  doc["brightness"] = cfg.brightness;
  doc["color_order"] = cfg.colorOrder;
  doc["hotend_cool_min_c"] = cfg.hotendCoolMinC;
  doc["bed_cool_min_c"] = cfg.bedCoolMinC;
  doc["chamber_cool_min_c"] = cfg.chamberCoolMinC;

  writeModeSetToJson(doc["modes_multi"].to<JsonObject>(), multiModeStyles, false);
  writeModeSetToJson(doc["modes_single"].to<JsonObject>(), singleModeStyles, true);
  // Keep top-level "modes" populated for backward compatibility with older tooling.
  writeModeSetToJson(doc["modes"].to<JsonObject>(), activeModeStylesConst(), isSingleLedMode());

  serializeJson(doc, f);
  f.close();
  FastLED.setBrightness(cfg.brightness);
  Serial.println(F("[KlipPulse] Saved config to LittleFS"));
  return true;
}

String htmlEscape(const String& s) {
  String out;
  out.reserve(s.length() + 8);
  for (size_t i = 0; i < s.length(); ++i) {
    char c = s[i];
    if (c == '&') out += F("&amp;");
    else if (c == '<') out += F("&lt;");
    else if (c == '>') out += F("&gt;");
    else if (c == '"') out += F("&quot;");
    else if (c == '\'') out += F("&#39;");
    else out += c;
  }
  return out;
}

// ---------------- LED Renderer ----------------
CRGB scaleColor(const CRGB& base, uint8_t wave) {
  return CRGB(scale8(base.r, wave), scale8(base.g, wave), scale8(base.b, wave));
}

void clearActiveLeds() {
  fill_solid(leds, cfg.ledCount, CRGB::Black);
}

void renderStyleRange(const ModeStyle& style, uint16_t startIdx, uint16_t spanLen, unsigned long nowMs, bool singleLed) {
  uint16_t n = cfg.ledCount;
  if (n == 0 || spanLen == 0 || startIdx >= n) return;
  uint16_t endIdx = min<uint16_t>(n, startIdx + spanLen);
  uint16_t len = endIdx - startIdx;
  if (len == 0) return;

  uint8_t spd = constrain(style.speed, (uint8_t)1, (uint8_t)100);
  const CRGB& col = style.color;
  String anim = sanitizeAnimForMode(style.anim, singleLed);

  if (anim == "steady") {
    for (uint16_t i = startIdx; i < endIdx; ++i) {
      leds[i] = col;
    }
    return;
  }

  if (anim == "pulse") {
    uint8_t bpm = map(spd, 1, 100, 8, 65);
    uint8_t wave = beatsin8(bpm, 22, 255);
    CRGB c = scaleColor(col, wave);
    for (uint16_t i = startIdx; i < endIdx; ++i) {
      leds[i] = c;
    }
    return;
  }

  if (anim == "blink") {
    unsigned long halfPeriod = map(spd, 1, 100, 750, 90);
    bool on = ((nowMs / halfPeriod) % 2) == 0;
    CRGB c = on ? col : CRGB::Black;
    for (uint16_t i = startIdx; i < endIdx; ++i) {
      leds[i] = c;
    }
    return;
  }

  if (anim == "wigwag") {
    uint8_t bpm = map(spd, 1, 100, 10, 75);
    uint8_t oddLvl = beatsin8(bpm, 10, 255);
    // Invert oddLvl across [10..255] so alternating LEDs stay out of phase with a non-zero floor.
    uint8_t evenLvl = 265 - oddLvl;
    if (evenLvl < 10) evenLvl = 10;

    CRGB oddCol = scaleColor(col, oddLvl);
    CRGB evenCol = scaleColor(col, evenLvl);
    for (uint16_t i = startIdx; i < endIdx; ++i) {
      leds[i] = ((i % 2) == 0) ? oddCol : evenCol;
    }
    return;
  }

  if (anim == "scan") {
    uint8_t width = constrain(style.scanWidth, (uint8_t)MIN_SCAN_WIDTH, (uint8_t)MAX_SCAN_WIDTH);
    if (width > len) width = (uint8_t)len;

    if (len <= 1) {
      leds[startIdx] = col;
      return;
    }

    float freqHz = 0.25f + ((float)spd / 100.0f) * 2.35f;
    float t = (float)nowMs / 1000.0f;
    float phase = t * freqHz;
    // Fold phase onto a [0..2) sawtooth so |half - 1| forms a continuous triangle wave.
    float half = fmodf(phase + 1.0f, 2.0f);
    float tri = fabsf(half - 1.0f);
    float headPos = tri * (float)(len - 1);
    int dir = (half < 1.0f) ? 1 : -1;

    constexpr float QUICK_FADE_SPAN = 3.0f;
    for (uint16_t k = 0; k < len; ++k) {
      float trailDist = (headPos - (float)k) * (float)dir;
      float lvl = 0.0f;

      if (trailDist >= 0.0f && trailDist < (float)width) {
        float frac = trailDist / (float)max<uint8_t>(1, width);
        lvl = 1.0f - frac * 0.22f;
      } else if (trailDist >= (float)width && trailDist < (float)width + QUICK_FADE_SPAN) {
        float over = (trailDist - (float)width) / QUICK_FADE_SPAN;
        float inv = 1.0f - over;
        lvl = 0.55f * (inv * inv);
        if (lvl < 0.02f) lvl = 0.0f;
      }

      uint8_t b8 = (uint8_t)constrain((int)roundf(lvl * 255.0f), 0, 255);
      leds[startIdx + k] = scaleColor(col, b8);
    }
    return;
  }

  // "flow"
  unsigned long stepMs = map(spd, 1, 100, 320, 35);
  int pos = (int)((nowMs / stepMs) % len);
  for (uint16_t k = 0; k < len; ++k) {
    int dist = (k - pos + len) % len;
    uint8_t lvl = (dist == 0) ? 255 : (dist == 1 ? 150 : (dist == 2 ? 75 : 30));
    leds[startIdx + k] = scaleColor(col, lvl);
  }
}

void drawModeStyle(const String& modeKey, const ModeStyle& style, float progressVal, unsigned long nowMs, bool singleLed) {
  uint16_t n = cfg.ledCount;
  clearActiveLeds();
  if (n == 0) return;

  if (!singleLed && modeKey == "printing") {
    float clamped = constrain(progressVal, 0.0f, 1.0f);
    uint16_t litCount = (uint16_t)roundf(clamped * n);
    // Show at least 1 lit LED as soon as progress > 0 so early print percentages remain visible.
    if (clamped > 0.0f && litCount < 1) litCount = 1;
    if (litCount > n) litCount = n;

    for (uint16_t i = litCount; i < n; ++i) {
      leds[i] = CRGB(12, 14, 18);
    }
    renderStyleRange(style, 0, litCount, nowMs, false);
    return;
  }

  renderStyleRange(style, 0, n, nowMs, singleLed);
}

void renderLeds(unsigned long nowMs) {
  if (nowMs - lastStateBlinkMs >= STATE_BLINK_MS) {
    lastStateBlinkMs = nowMs;
    stateBlinkPhase = !stateBlinkPhase;
  }
  if (nowMs - lastDisconnectBlinkMs >= DISCONNECT_BLINK_MS) {
    lastDisconnectBlinkMs = nowMs;
    disconnectBlinkPhase = !disconnectBlinkPhase;
  }

  bool singleLed = isSingleLedMode();
  const ModeStyle* curStyles = stylesForSingleLedConst(singleLed);

  EffectiveTelemetry tel = computeEffectiveTelemetry(nowMs);
  printer.activeLedMode = tel.ledMode;

  if (nowMs < modePreviewUntilMs && previewModeIdx >= 0 && previewModeIdx < MODE_COUNT) {
    float p = (strcmp(curStyles[previewModeIdx].key, "printing") == 0) ? 0.5f : tel.progress;
    drawModeStyle(curStyles[previewModeIdx].key, previewStyle, p, nowMs, singleLed);
    FastLED.show();
    return;
  }

  if (nowMs < ledTestUntilMs) {
    if (ledTestState == "all") {
      clearActiveLeds();
      uint8_t stage = (nowMs / 400) % 3;
      CRGB testColor = (stage == 0) ? CRGB::Red : (stage == 1 ? CRGB::Green : CRGB::Blue);
      fill_solid(leds, cfg.ledCount, testColor);
      FastLED.show();
      return;
    }
    int idx = findModeIndexByKey(ledTestState);
    if (idx >= 0) {
      float p = (ledTestState == "printing") ? 0.65f : tel.progress;
      drawModeStyle(ledTestState, curStyles[idx], p, nowMs, singleLed);
      FastLED.show();
      return;
    }
  }

  if (cfg.apMode) {
    if (singleLed) {
      drawModeStyle("mr_conn", curStyles[8], tel.progress, nowMs, true);
    } else {
      clearActiveLeds();
      unsigned long stepMs = 160;
      int pos = (int)((nowMs / stepMs) % max<uint16_t>(1, cfg.ledCount));
      for (uint16_t i = 0; i < cfg.ledCount; ++i) {
        int dist = (i - pos + cfg.ledCount) % cfg.ledCount;
        uint8_t lvl = (dist == 0) ? 255 : (dist == 1 ? 150 : (dist == 2 ? 75 : 30));
        leds[i] = scaleColor(curStyles[8].color, lvl);
      }
    }
    FastLED.show();
    return;
  }

  if (WiFi.status() != WL_CONNECTED) {
    drawModeStyle("wifi_conn", curStyles[7], tel.progress, nowMs, singleLed);
    FastLED.show();
    return;
  }

  if (!cfg.simEnabled && hasMoonrakerHost() && !printer.wsConnected) {
    drawModeStyle("mr_conn", curStyles[8], tel.progress, nowMs, singleLed);
    FastLED.show();
    return;
  }

  if (tel.ledMode == "Error") {
    drawModeStyle("error", curStyles[6], tel.progress, nowMs, singleLed);
  } else if (tel.ledMode == "Restarting") {
    drawModeStyle("restarting", curStyles[9], tel.progress, nowMs, singleLed);
  } else if (tel.ledMode == "Heating") {
    drawModeStyle("heating", curStyles[1], tel.progress, nowMs, singleLed);
  } else if (tel.ledMode == "Printing") {
    drawModeStyle("printing", curStyles[3], tel.progress, nowMs, singleLed);
  } else if (tel.ledMode == "Paused") {
    drawModeStyle("paused", curStyles[4], tel.progress, nowMs, singleLed);
  } else if (tel.ledMode == "Complete") {
    drawModeStyle("complete", curStyles[5], tel.progress, nowMs, singleLed);
  } else if (tel.ledMode == "Cooling") {
    drawModeStyle("cooling", curStyles[2], tel.progress, nowMs, singleLed);
  } else {
    drawModeStyle("idle", curStyles[0], tel.progress, nowMs, singleLed);
  }

  FastLED.show();
}

// ---------------- Web Portal Handlers ----------------
void handleFavicon() {
  static const char FAVICON_SVG[] PROGMEM =
    "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 64 64' width='64' height='64'>"
    "<rect width='64' height='64' rx='14' fill='#0f1117' stroke='#2a3140' stroke-width='3'/>"
    "<circle cx='20' cy='32' r='7' fill='#00ff00'/>"
    "<circle cx='32' cy='32' r='7' fill='#ff8200'/>"
    "<circle cx='44' cy='32' r='7' fill='#ff0000'/>"
    "</svg>";
  webServer.send_P(200, "image/svg+xml", FAVICON_SVG);
}

void handleRoot() {
  unsigned long nowMs = millis();
  EffectiveTelemetry tel = computeEffectiveTelemetry(nowMs);
  printer.activeLedMode = tel.ledMode;

  String connMode = getConnectionMode();
  String statusBadge;
  if (cfg.apMode) {
    statusBadge = F("<span class='badge warn' id='connBadge'>Setup AP Mode</span>");
  } else if (WiFi.status() != WL_CONNECTED) {
    statusBadge = F("<span class='badge warn' id='connBadge'>Wi-Fi Connecting</span>");
  } else if (cfg.simEnabled) {
    statusBadge = F("<span class='badge warn' id='connBadge'>Simulator Active</span>");
  } else if (!hasMoonrakerHost()) {
    statusBadge = F("<span class='badge ok' id='connBadge'>Standalone (No Moonraker)</span>");
  } else if (printer.wsConnected) {
    statusBadge = F("<span class='badge ok' id='connBadge'>Moonraker Connected</span>");
  } else {
    statusBadge = F("<span class='badge err' id='connBadge'>Moonraker Disconnected</span>");
  }

  bool activeExtHeat = isSingleExtruderHeating(tel.extruders[tel.activeExtruderIdx]);
  bool bedHeat = isBedHeating(tel.bedTemp, tel.bedTarget, tel.firstLayerBedTemp);
  bool chamberHeat = isActiveChamberHeatingForPrint(tel.hasChamber, tel.chamberTemp, tel.chamberTarget, tel.progress);
  bool anyHeat = activeExtHeat || bedHeat || chamberHeat || tel.toolChanging ||
                 ((printer.printState == "printing") && printer.coldPrepActive);
  bool bedCool = !bedHeat && isBedCooling(tel.bedTemp, tel.bedTarget, tel.hasChamber, tel.chamberTemp);
  bool extCool = isAnyExtruderCooling(tel.extruders, tel.extruderCount, tel.hasChamber, tel.chamberTemp);
  bool chamberCool = !chamberHeat && isChamberCooling(tel.hasChamber, tel.chamberTemp, tel.chamberTarget);

  String heatText = formatMultiSourceBadge("Heating", activeExtHeat || tel.toolChanging || ((printer.printState == "printing") && printer.coldPrepActive), bedHeat, chamberHeat);
  String coolText = formatMultiSourceBadge("Cooling", extCool, bedCool, chamberCool);

  String bedCardClass = F("stat");
  if (bedHeat) bedCardClass += F(" stat-heat");
  else if (bedCool) bedCardClass += F(" stat-cool");

  // Stream in chunks to stay well under ESP8266 heap fragmentation peaks.
  webServer.setContentLength(CONTENT_LENGTH_UNKNOWN);
  webServer.send(200, "text/html", "");

  // Chunk 1: Head & Wide Responsive CSS
  webServer.sendContent(F("<!doctype html><html><head><meta charset='utf-8'>"
            "<meta name='viewport' content='width=device-width,initial-scale=1'>"
            "<link rel='icon' type='image/svg+xml' href='/favicon.svg'>"
            "<title>KlipPulse "));
  webServer.sendContent(String(FW_VERSION));
  webServer.sendContent(F(" Setup</title><style>"
            ":root{--bg:#0f1117;--card:#181c25;--border:#2a3140;--text:#e6edf3;--muted:#8b949e;--accent:#00ff00;--ok:#00ff00;--err:#ff0000;--cool:#00b9ff;--heat:#ff8200}"
            "*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--text);font:15px/1.45 -apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,sans-serif;padding:1.25rem}"
            ".wrap{max-width:960px;margin:0 auto}.hdr{display:flex;justify-content:space-between;align-items:flex-start;gap:.75rem;margin-bottom:1rem}"
            ".brand{display:flex;align-items:flex-start;gap:.6rem;min-width:0}"
            ".brand-icon{width:24px;height:24px;flex-shrink:0;display:block;margin-top:2px}"
            ".title-row{display:flex;align-items:baseline;gap:.45rem}"
            "h1{font-size:1.35rem;line-height:1.15;margin:0;letter-spacing:.3px}"
            ".ver{font-size:.75rem;color:var(--muted);font-weight:600}"
            ".sub{color:var(--muted);font-size:.82rem;line-height:1.25;margin:.22rem 0 0}"
            ".badge{font-size:.75rem;padding:.25rem .6rem;border-radius:999px;font-weight:600;white-space:nowrap}"
            ".ok{background:rgba(0,255,0,.14);color:#5cff5c;border:1px solid rgba(0,255,0,.4)}"
            ".warn{background:rgba(255,175,0,.18);color:#ffc64d;border:1px solid rgba(255,175,0,.45)}"
            ".err{background:rgba(255,0,0,.16);color:#ff6b6b;border:1px solid rgba(255,0,0,.45)}"
            ".heat{background:rgba(255,130,0,.18);color:#ff9e3d;border:1px solid rgba(255,130,0,.45)}"
            ".cool{background:rgba(0,185,255,.16);color:#5cd2ff;border:1px solid rgba(0,185,255,.45)}"
            ".card{background:var(--card);border:1px solid var(--border);border-radius:12px;padding:1.1rem;margin-bottom:1rem}"
            ".card-hdr{display:flex;justify-content:space-between;align-items:center;gap:.5rem;flex-wrap:wrap;margin-bottom:.85rem}"
            ".card-title-wrap{display:flex;align-items:center;gap:.45rem}"
            ".card h2{font-size:.95rem;text-transform:uppercase;letter-spacing:.06em;color:var(--muted);margin:0 0 .75rem}"
            ".card-hdr h2{margin-bottom:0}"
            ".sec-bar{display:flex;align-items:center;gap:.35rem}"
            ".sec-lbl{font-size:.75rem;color:var(--muted);font-weight:600;text-transform:uppercase;letter-spacing:.04em}"
            ".sec-inp{width:3.4rem;padding:.28rem .4rem;border-radius:6px;border:1px solid var(--border);background:#0d1016;color:var(--text);font-size:.82rem;text-align:center;font-variant-numeric:tabular-nums}"
            ".sim-tag{font-size:.72rem;color:#ffc64d;font-weight:600}"
            ".badges-row{display:flex;gap:.4rem;flex-wrap:wrap}"
            ".telem-grid{display:grid;grid-template-columns:repeat(4,minmax(0,1fr));gap:.65rem}"
            ".ext-grid{display:grid;grid-template-columns:repeat(4,minmax(0,1fr));gap:.65rem;margin-top:.65rem}"
            ".fan-grid{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:.65rem;margin-top:.65rem}"
            ".cfg-split{display:grid;grid-template-columns:1fr 1fr;gap:1rem}"
            ".stat{background:#0d1016;border:1px solid var(--border);border-radius:8px;padding:.65rem .75rem}"
            ".stat-heat{border-color:rgba(255,130,0,.65);background:rgba(255,130,0,.11)}"
            ".stat-heat .stat-k{color:#ff9e3d}"
            ".stat-cool{border-color:rgba(0,185,255,.65);background:rgba(255,130,0,0) rgba(0,185,255,.10)}"
            ".stat-cool .stat-k{color:#5cd2ff}"
            ".stat-k{font-size:.75rem;color:var(--muted);text-transform:uppercase;letter-spacing:.04em;display:flex;align-items:center;justify-content:space-between;gap:.3rem}"
            ".stat-k-left{display:inline-flex;align-items:center;gap:.35rem}"
            ".joint-ico{width:28px;height:28px;flex-shrink:0;display:inline-block;vertical-align:middle}"
            ".act-dot{width:7px;height:7px;border-radius:999px;background:#5cff5c;display:inline-block;box-shadow:0 0 6px rgba(92,255,92,.7)}"
            ".stat-v{font-size:1.02rem;font-weight:700;margin-top:.15rem;font-variant-numeric:tabular-nums}"
            ".stat-sub{font-size:.76rem;color:var(--muted);margin-top:.1rem;font-variant-numeric:tabular-nums}"
            "label{display:block;font-size:.85rem;font-weight:600;margin:.7rem 0 .3rem}label:first-child{margin-top:0}"
            ".sub-lbl{font-size:.75rem;color:var(--muted);font-weight:600;margin:.2rem 0 .25rem}"
            "input,select{width:100%;padding:.55rem .7rem;border-radius:8px;border:1px solid var(--border);background:#0d1016;color:var(--text);font-size:.95rem}"
            "input:focus,select:focus{outline:none;border-color:var(--accent)}"
            ".row{display:flex;gap:.6rem}.row>*{flex:1}.row-btn{display:flex;gap:.5rem;align-items:center}"
            ".row-btn input{flex:1}.btn{display:inline-flex;justify-content:center;align-items:center;padding:.55rem .7rem;border-radius:8px;border:1px solid var(--border);background:#212734;color:var(--text);font-weight:600;cursor:pointer;font-size:.84rem;white-space:nowrap;text-decoration:none}"
            ".btn:hover:not(:disabled){border-color:#444d5e}"
            ".btn:disabled{opacity:.42;cursor:not-allowed;background:#1a1e28;border-color:var(--border);color:var(--muted)}"
            ".btn-primary{background:var(--accent);border-color:var(--accent);color:#051105;width:100%;padding:.72rem;font-size:1rem;margin-bottom:1.15rem}"
            ".btn-primary:disabled{background:#222834;border-color:var(--border);color:var(--muted)}"
            ".btn-sim-on{border-color:rgba(255,175,0,.55);background:rgba(255,175,0,.16);color:#ffc64d}"
            ".btn-danger{color:#ff6b6b;border-color:rgba(255,0,0,.4);background:rgba(255,0,0,.1)}"
            ".range-row{display:flex;align-items:center;gap:.75rem}.range-row input{flex:1;padding:0}.val{min-width:2.5rem;text-align:right;font-variant-numeric:tabular-nums;color:var(--muted)}"
            ".test-grid{display:grid;grid-template-columns:repeat(10,minmax(0,1fr));gap:.45rem}"
            ".test-grid .btn{padding:.52rem .18rem;font-size:.7rem;letter-spacing:-.02em}"
            ".actions{display:grid;grid-template-columns:repeat(5,minmax(0,1fr));gap:.6rem;margin-top:.6rem}"
            "#msg{margin-top:.75rem;font-size:.85rem;color:#5cff5c;min-height:1.2em}"
            "@media (max-width:740px){.telem-grid,.ext-grid{grid-template-columns:repeat(2,minmax(0,1fr))}.fan-grid{grid-template-columns:repeat(2,minmax(0,1fr))}.cfg-split{grid-template-columns:1fr}.test-grid{grid-template-columns:repeat(5,minmax(0,1fr))}.actions{grid-template-columns:repeat(2,minmax(0,1fr))}.actions .btn-wide{grid-column:1 / -1}}"
            "</style></head><body><div class='wrap'><div class='hdr'>"
            "<div class='brand'><img src='/favicon.svg' class='brand-icon' alt=''>"
            "<div><div class='title-row'><h1>KlipPulse</h1><span class='ver'>"));
  webServer.sendContent(String(FW_VERSION));
  webServer.sendContent(F("</span></div>"
            "<div class='sub'>Configurable LED Klipper Status Beacon</div></div></div>"));
  webServer.sendContent(statusBadge);

  // Chunk 2: Telemetry, Two-Column Config, State Tests & Actions
  webServer.sendContent(F("</div><div class='card'><div class='card-hdr'><div class='card-title-wrap'><h2>Live Printer Telemetry</h2>"
            "<span class='sim-tag' id='simTag' style='display:"));
  webServer.sendContent(tel.simulated ? F("inline") : F("none"));
  webServer.sendContent(F("'>(Simulated)</span></div><div class='badges-row'>"));

  if (anyHeat && heatText.length() > 0) {
    webServer.sendContent(F("<span class='badge heat' id='heatBadge'>") + htmlEscape(heatText) + F("</span>"));
  } else {
    webServer.sendContent(F("<span class='badge heat' id='heatBadge' style='display:none'></span>"));
  }
  if (coolText.length() > 0) {
    webServer.sendContent(F("<span class='badge cool' id='coolBadge'>") + htmlEscape(coolText) + F("</span>"));
  } else {
    webServer.sendContent(F("<span class='badge cool' id='coolBadge' style='display:none'></span>"));
  }

  webServer.sendContent(F("</div></div><div class='telem-grid'>"
            "<div class='stat'><div class='stat-k'><span class='stat-k-left'>Connection</span></div><div class='stat-v' id='tConn'>") +
            htmlEscape(connMode) +
            F("</div></div>"
            "<div class='stat'><div class='stat-k'><span class='stat-k-left'>Active LED Mode</span></div><div class='stat-v' id='tMode'>") +
            htmlEscape(tel.ledMode) +
            F("</div></div>"
            "<div class='stat'><div class='stat-k'><span class='stat-k-left'>Print Progress</span></div><div class='stat-v' id='tProg'>") +
            String((int)roundf(tel.progress * 100.0f)) +
            F("%</div></div>"
            "<div class='") + bedCardClass +
            F("' id='tBedCard'><div class='stat-k'><span class='stat-k-left'>Bed Temp</span></div><div class='stat-v' id='tBed'>") +
            String(tel.bedTemp, 1) + F(" / ") + String(tel.bedTarget, 0) + F(" °C</div></div></div>"
            "<div class='ext-grid' id='extCards'></div>"
            "<div class='fan-grid' id='fanCards'></div></div>"
            "<form id='cfgForm' method='POST' action='/save' onsubmit='return submitSave(event)'>"
            "<div class='cfg-split'>"
            "<div class='card' style='margin-bottom:0'><h2>Wi-Fi Network</h2>"
            "<label>SSID</label><div class='row-btn'><input id='ssid' name='ssid' value='") +
            htmlEscape(cfg.wifiSsid) +
            F("' oninput='syncRebootDirty()' required><button type='button' class='btn' onclick='scanWifi()'>Scan</button></div>"
            "<select id='ssidList' style='display:none;margin-top:.45rem' onchange='document.getElementById(\"ssid\").value=this.value;syncRebootDirty()'></select>"
            "<label>Password</label><div class='row-btn'><input id='pw' type='password' name='pass' value='") +
            htmlEscape(cfg.wifiPass) +
            F("' placeholder='Leave blank for open network' oninput='syncRebootDirty()'>"
            "<button type='button' class='btn' id='pwBtn' onclick='togglePw()'>Show</button></div>"
            "<h2 style='margin-top:1.1rem'>Moonraker Connection</h2><div class='row'>"
            "<div style='flex:2'><label>Host / IP (Optional)</label><input id='hostInp' name='host' placeholder='e.g. mainsailos.local' value='") +
            htmlEscape(cfg.moonrakerHost) +
            F("' oninput='syncRebootDirty()'></div><div><label>Port</label><input id='portInp' type='number' min='1' max='65535' name='port' value='") +
            String(cfg.moonrakerPort) +
            F("' oninput='syncRebootDirty()'></div></div></div>"
            "<div class='card' style='margin-bottom:0'><h2>LED Strip &amp; Thermal Settings</h2><div class='row'>"
            "<div><label>LED Count</label><input id='ledsInp' type='number' min='1' max='") + String(MAX_LEDS) +
            F("' name='leds' value='") + String(normalizeLedCount((int)cfg.ledCount)) +
            F("' oninput='onLedsInput(this)' onchange='onLedsCommit(this)'></div><div><label>Color Order</label><select id='orderSel' name='order' onchange='syncRebootDirty()'>"
            "<option value='GRB'") + (cfg.colorOrder != "RGB" ? F(" selected") : F("")) +
            F(">GRB (WS2812B / SK6812)</option><option value='RGB'") + (cfg.colorOrder == "RGB" ? F(" selected") : F("")) +
            F(">RGB (WS2811)</option></select></div></div>"
            "<label>Brightness</label><div class='range-row'><input id='brightInp' type='range' min='5' max='255' name='bright' value='") +
            String(cfg.brightness) +
            F("' oninput='onBrightInput(this.value)' onchange='commitBrightness(this.value)'>"
            "<span class='val' id='bVal'>") + String(cfg.brightness) +
            F("</span></div>"
            "<label>Cooling Thresholds (°C)</label><div class='row'>"
            "<div><div class='sub-lbl'>Hotend</div><input id='coolHotInp' type='number' min='20' max='150' value='") +
            String((int)roundf(cfg.hotendCoolMinC)) +
            F("' onchange='commitCoolThresholds()'></div>"
            "<div><div class='sub-lbl'>Bed</div><input id='coolBedInp' type='number' min='20' max='150' value='") +
            String((int)roundf(cfg.bedCoolMinC)) +
            F("' onchange='commitCoolThresholds()'></div>"
            "<div><div class='sub-lbl'>Chamber</div><input id='coolChmInp' type='number' min='20' max='150' value='") +
            String((int)roundf(cfg.chamberCoolMinC)) +
            F("' onchange='commitCoolThresholds()'></div></div></div></div>"
            "<button type='submit' id='saveRebootBtn' class='btn btn-primary' style='margin-top:1rem' disabled>Save &amp; Reboot</button></form>"
            "<div class='card'><div class='card-hdr'><h2>State Preview Tests</h2>"
            "<div class='sec-bar'><span class='sec-lbl'>Sec</span>"
            "<input id='testSecs' class='sec-inp' type='number' min='5' max='30' value='5' onchange='clampSecsInput(this)'></div></div>"
            "<div class='test-grid'>"
            "<button type='button' class='btn' onclick='testState(\"all\")'>All (RGB)</button>"
            "<button type='button' class='btn' onclick='testState(\"idle\")'>Idle</button>"
            "<button type='button' class='btn' onclick='testState(\"heating\")'>Heating</button>"
            "<button type='button' class='btn' onclick='testState(\"cooling\")'>Cooling</button>"
            "<button type='button' class='btn' onclick='testState(\"printing\")'>Printing</button>"
            "<button type='button' class='btn' onclick='testState(\"paused\")'>Paused</button>"
            "<button type='button' class='btn' onclick='testState(\"complete\")'>Complete</button>"
            "<button type='button' class='btn' onclick='testState(\"error\")'>Error</button>"
            "<button type='button' class='btn' onclick='testState(\"restarting\")'>Restarting</button>"
            "<button type='button' class='btn' onclick='testState(\"wifi_conn\")'>Wi-Fi</button>"
            "</div></div>"
            "<div class='actions'>"
            "<button type='button' class='btn") + (cfg.simEnabled ? F(" btn-sim-on") : F("")) +
            F("' id='simBtn' onclick='toggleSimulator()'>Simulator: ") +
            (cfg.simEnabled ? F("On") : F("Off")) +
            F("</button>"
            "<button type='button' class='btn' onclick='refreshTelemetry()'>Refresh Status</button>"
            "<button type='button' class='btn' onclick='rebootDevice()'>Reboot</button>"
            "<button type='button' class='btn btn-danger' onclick='resetCfg()'>Factory Reset</button>"
            "<a class='btn btn-wide' href='/modes'>Mode Styles</a></div>"
            "<div id='msg'>Select a button above to test the state display.</div></div>"));

  // Chunk 3: JavaScript & Parking Cradle Tool Module SVG
  webServer.sendContent(F("<script>"
            "let pollTimer=setInterval(refreshTelemetry,1000);let rebootPollTimer=null;let testMsgTimer=null;"
            "const TEST_PROMPT='Select a button above to test the state display.';"
            "const TEST_NAMES={all:'All (RGB)',idle:'Idle',heating:'Heating',cooling:'Cooling',printing:'Printing',paused:'Paused',complete:'Complete',error:'Error',restarting:'Restarting',wifi_conn:'Wi-Fi connecting',mr_conn:'Moonraker connecting'};"
            "const INIT_REBOOT_CFG={ssid:document.getElementById('ssid').value,pass:document.getElementById('pw').value,"
            "host:document.getElementById('hostInp').value.trim(),port:document.getElementById('portInp').value,"
            "leds:document.getElementById('ledsInp').value,order:document.getElementById('orderSel').value};"
            "let prevLeds=parseInt(INIT_REBOOT_CFG.leds,10)||6;"
            "function normalizeUiLedCount(v){if(isNaN(v)||v<=1)return 1;if(v>=2&&v<=5)return 1;if(v>120)return 120;return v;}"
            "function hasRebootChanges(){return document.getElementById('ssid').value!==INIT_REBOOT_CFG.ssid||"
            "document.getElementById('pw').value!==INIT_REBOOT_CFG.pass||"
            "document.getElementById('hostInp').value.trim()!==INIT_REBOOT_CFG.host||"
            "document.getElementById('portInp').value!==INIT_REBOOT_CFG.port||"
            "document.getElementById('ledsInp').value!==INIT_REBOOT_CFG.leds||"
            "document.getElementById('orderSel').value!==INIT_REBOOT_CFG.order;}"
            "function syncRebootDirty(){document.getElementById('saveRebootBtn').disabled=!hasRebootChanges();}"
            "function onLedsInput(inp){const raw=inp.value.trim();if(raw===''){syncRebootDirty();return;}"
            "let v=parseInt(raw,10);if(isNaN(v)){syncRebootDirty();return;}"
            "if(prevLeds>=6&&v===5){v=1;inp.value='1';}"
            "else if(prevLeds===1&&v===2){v=6;inp.value='6';}"
            "if(v===1||v>=6)prevLeds=v;syncRebootDirty();}"
            "function onLedsCommit(inp){const v=normalizeUiLedCount(parseInt(inp.value,10));inp.value=String(v);prevLeds=v;syncRebootDirty();}"
            "function onBrightInput(v){document.getElementById('bVal').textContent=v;}"
            "async function commitBrightness(v){const m=document.getElementById('msg');"
            "try{const r=await fetch('/live-config',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},"
            "body:new URLSearchParams({bright:String(v)}).toString()});"
            "if(r.ok)m.textContent='Brightness updated ('+v+').';}catch(e){}}"
            "function clampCoolInput(inp){let v=parseInt(inp.value,10);if(isNaN(v)||v<20)v=20;if(v>150)v=150;inp.value=String(v);return v;}"
            "async function commitCoolThresholds(){const m=document.getElementById('msg');"
            "const h=clampCoolInput(document.getElementById('coolHotInp'));"
            "const b=clampCoolInput(document.getElementById('coolBedInp'));"
            "const c=clampCoolInput(document.getElementById('coolChmInp'));"
            "try{const r=await fetch('/live-config',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},"
            "body:new URLSearchParams({cool_hotend:String(h),cool_bed:String(b),cool_chamber:String(c)}).toString()});"
            "if(r.ok){m.textContent='Cooling thresholds updated (Hotend '+h+'°C, Bed '+b+'°C, Chamber '+c+'°C).';refreshTelemetry();}}catch(e){}}"
            "function clampSecsInput(inp){let v=parseInt(inp.value,10);if(isNaN(v)||v<5)v=5;if(v>30)v=30;inp.value=String(v);return v;}"
            "function getTestSecs(){return clampSecsInput(document.getElementById('testSecs'));}"
            "function togglePw(){const i=document.getElementById('pw'),b=document.getElementById('pwBtn');"
            "const show=i.type==='password';i.type=show?'text':'password';b.textContent=show?'Hide':'Show';}"
            "function setThermalBadge(id,isExt,isBed,isChm,prefix){const b=document.getElementById(id);if(!b)return;"
            "const parts=[];if(isExt)parts.push('Hotend');if(isBed)parts.push('Bed');if(isChm)parts.push('Chamber');"
            "let txt='';if(parts.length===1)txt=prefix+': '+parts[0];"
            "else if(parts.length===2)txt=prefix+': '+parts[0]+' & '+parts[1];"
            "else if(parts.length===3)txt=prefix+': '+parts[0]+', '+parts[1]+' & '+parts[2];"
            "b.textContent=txt;b.style.display=txt?'inline-block':'none';}"
            "function fingerJointSvg(docked){"
            "if(docked){return '<svg class=\"joint-ico\" viewBox=\"0 0 28 28\" title=\"Docked (parked in cradle)\">'"
            "+'<path d=\"M13 3h2v2h-2V3zm-3 3h8v7h-2v2h-4v-2h-2V6zm3 1.5a1.5 1.5 0 1 0 0 3 1.5 1.5 0 0 0 0-3z\" fill=\"#8b949e\"/>'"
            "+'<path d=\"M5 13h4v4h10v-4h4v9a2 2 0 0 1-2 2H7a2 2 0 0 1-2-2v-9z\" fill=\"#6c7585\"/>'"
            "+'</svg>';}"
            "return '<svg class=\"joint-ico\" viewBox=\"0 0 28 28\" title=\"Undocked (mounted / active)\">'"
            "+'<path d=\"M13 1h2v2h-2V1zm-3 3h8v7h-2v2h-4v-2h-2V4zm3 1.5a1.5 1.5 0 1 0 0 3 1.5 1.5 0 0 0 0-3z\" fill=\"#5cff5c\"/>'"
            "+'<path d=\"M14 14.5l-2.5 2.5h1.7V20h1.6v-3h1.7L14 14.5z\" fill=\"#5cff5c\"/>'"
            "+'<path d=\"M5 18h4v3h10v-3h4v6a2 2 0 0 1-2 2H7a2 2 0 0 1-2-2v-6z\" fill=\"#6c7585\"/>'"
            "+'</svg>';}"
            "function updateConnBadge(d){const b=document.getElementById('connBadge');if(!b)return;"
            "b.className='badge';"
            "if(d.connection==='Setup AP'||d.connection==='Wi-Fi Connecting'){b.classList.add('warn');b.textContent=d.connection+' Mode';}"
            "else if(d.sim_enabled){b.classList.add('warn');b.textContent='Simulator Active';}"
            "else if(d.connection==='Moonraker Disabled'){b.classList.add('ok');b.textContent='Standalone (No Moonraker)';}"
            "else if(d.ws_connected){b.classList.add('ok');b.textContent='Moonraker Connected';}"
            "else{b.classList.add('err');b.textContent='Moonraker Disconnected';}}"
            "function updateSimButton(enabled){const btn=document.getElementById('simBtn');"
            "if(btn){btn.textContent='Simulator: '+(enabled?'On':'Off');btn.className='btn'+(enabled?' btn-sim-on':'');}}"
            "function updateBedCard(d){const c=document.getElementById('tBedCard');if(!c)return;"
            "c.className='stat'+(d.bed_heating?' stat-heat':(d.bed_cooling?' stat-cool':''));}"
            "function renderHeaterCards(d){const wrap=document.getElementById('extCards');if(!wrap)return;"
            "const multi=(Number(d.extruder_count)||1)>1;"
            "const items=Array.isArray(d.extruders)&&d.extruders.length?d.extruders.slice():[{label:'Extruder',temp:0,target:0,heating:false,cooling:false,active:true,docked:false}];"
            "if(d.has_chamber){items.push({label:'Chamber',temp:d.chamber_temp,target:d.chamber_target,heating:!!d.chamber_heating,cooling:!!d.chamber_cooling,isChamber:true});}"
            "wrap.innerHTML=items.map(e=>{const cls=e.heating?' stat-heat':(e.cooling?' stat-cool':'');"
            "const dot=(multi&&e.active)?'<span class=\"act-dot\" title=\"Active extruder\"></span>':'';"
            "const joint=(multi&&!e.isChamber)?fingerJointSvg(!!e.docked):'';"
            "const tVal=Number(e.temp);const gVal=Number(e.target);"
            "return '<div class=\"stat'+cls+'\"><div class=\"stat-k\"><span class=\"stat-k-left\">'+(e.label||'')+dot+'</span>'+joint+'</div>'"
            "+'<div class=\"stat-v\">'+(isNaN(tVal)?'0.0':tVal.toFixed(1))+' / '+(isNaN(gVal)?'0':Math.round(gVal))+' °C</div></div>';}).join('');}"
            "function renderFanCards(d){const wrap=document.getElementById('fanCards');if(!wrap)return;"
            "const fans=Array.isArray(d.fans)?d.fans:[];"
            "if(!fans.length){wrap.style.display='none';wrap.innerHTML='';return;}"
            "wrap.style.display='grid';"
            "wrap.innerHTML=fans.map(f=>{const pct=Math.round((Number(f.speed)||0)*100);"
            "const rpmVal=Number(f.rpm);"
            "const mainTxt=f.has_rpm?(rpmVal+' RPM'):(pct+'%');"
            "const subTxt=f.has_rpm?('PWM '+pct+'%'):'No tach RPM';"
            "return '<div class=\"stat\"><div class=\"stat-k\"><span class=\"stat-k-left\">'+(f.label||'')+'</span></div>'"
            "+'<div class=\"stat-v\">'+mainTxt+'</div><div class=\"stat-sub\">'+subTxt+'</div></div>';}).join('');}"
            "async function refreshTelemetry(){try{const r=await fetch('/status',{cache:'no-store'});if(!r.ok)return;const d=await r.json();"
            "document.getElementById('tConn').textContent=d.connection;"
            "document.getElementById('tMode').textContent=d.led_mode;"
            "document.getElementById('tProg').textContent=Math.round(d.progress*100)+'%';"
            "document.getElementById('tBed').textContent=d.bed_temp.toFixed(1)+' / '+Math.round(d.bed_target)+' °C';"
            "const sim=document.getElementById('simTag');if(sim)sim.style.display=d.simulated?'inline':'none';"
            "updateSimButton(d.sim_enabled);updateBedCard(d);renderHeaterCards(d);renderFanCards(d);updateConnBadge(d);"
            "setThermalBadge('heatBadge',!!d.active_hotend_heating||!!d.cold_prep_active||!!d.tool_changing||!!d.active_tool_docked,!!d.bed_heating,!!d.chamber_heating,'Heating');"
            "setThermalBadge('coolBadge',!!d.hotend_cooling,!!d.bed_cooling,!!d.chamber_cooling,'Cooling');}catch(e){console.error('Telemetry refresh failed:',e);}}"
            "async function toggleSimulator(){const m=document.getElementById('msg');"
            "try{const r=await fetch('/sim',{method:'POST'});if(!r.ok)return;const d=await r.json();"
            "updateSimButton(d.sim_enabled);"
            "m.textContent=d.sim_enabled?'Telemetry simulator enabled (session only).':'Telemetry simulator disabled (session only).';"
            "refreshTelemetry();}catch(e){m.textContent='Failed to toggle simulator.';}}"
            "function startRebootReload(label){clearInterval(pollTimer);if(rebootPollTimer)clearInterval(rebootPollTimer);"
            "const m=document.getElementById('msg');m.textContent=label+' Waiting for device to come back...';"
            "window.scrollTo({top:document.body.scrollHeight,behavior:'smooth'});"
            "let sawDown=false;const started=Date.now();"
            "setTimeout(()=>{rebootPollTimer=setInterval(async()=>{"
            "if(Date.now()-started>60000){clearInterval(rebootPollTimer);m.textContent='Reboot taking longer than expected. Reload manually.';return;}"
            "try{const r=await fetch('/status',{cache:'no-store',signal:AbortSignal.timeout?AbortSignal.timeout(1200):undefined});"
            "if(r.ok&&sawDown){clearInterval(rebootPollTimer);location.replace('/');}"
            "}catch(e){sawDown=true;}},1500);},900);}"
            "async function submitSave(ev){ev.preventDefault();if(!hasRebootChanges())return false;"
            "const inp=document.getElementById('ledsInp');inp.value=String(normalizeUiLedCount(parseInt(inp.value,10)));"
            "const f=document.getElementById('cfgForm');"
            "const body=new URLSearchParams(new FormData(f));"
            "try{await fetch('/save',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:body.toString()});}"
            "catch(e){}startRebootReload('Saving & rebooting KlipPulse.');return false;}"
            "async function scanWifi(){const m=document.getElementById('msg'),s=document.getElementById('ssidList');"
            "m.textContent='Scanning Wi-Fi...';try{const r=await fetch('/scan');const list=await r.json();"
            "s.innerHTML='<option value=\"\">-- Select scanned network --</option>';"
            "list.forEach(n=>{const o=document.createElement('option');o.value=n.ssid;o.textContent=n.ssid+' ('+n.rssi+' dBm)';s.appendChild(o)});"
            "s.style.display='block';m.textContent='Found '+list.length+' networks.';}catch(e){m.textContent='Scan failed.';}}"
            "async function testState(st){const m=document.getElementById('msg');const label=TEST_NAMES[st]||st;const secs=getTestSecs();"
            "if(testMsgTimer)clearTimeout(testMsgTimer);"
            "await fetch('/test?state='+encodeURIComponent(st)+'&secs='+encodeURIComponent(secs));"
            "m.textContent='Testing state: '+label+' ('+secs+'s)...';refreshTelemetry();"
            "testMsgTimer=setTimeout(()=>{if(m.textContent.startsWith('Testing state: '))m.textContent=TEST_PROMPT;},secs*1000);}"
            "async function rebootDevice(){try{await fetch('/reboot',{method:'POST'});}catch(e){}"
            "startRebootReload('Rebooting KlipPulse.');}"
            "async function resetCfg(){if(!confirm('Erase saved config and reboot into Setup AP?'))return;"
            "try{await fetch('/reset',{method:'POST'});}catch(e){}"
            "startRebootReload('Erasing config & rebooting into Setup AP.');}"
            "refreshTelemetry();"
            "</script></body></html>"));
  webServer.sendContent("");
}

void handleModesPage() {
  bool singleLed = isSingleLedMode();
  const ModeStyle* curSet = stylesForSingleLedConst(singleLed);

  String modeOpts;
  for (uint8_t i = 0; i < MODE_COUNT; ++i) {
    String capLabel = capitalizeText(curSet[i].label);
    modeOpts += F("<option value='");
    modeOpts += curSet[i].key;
    modeOpts += F("'>");
    modeOpts += htmlEscape(capLabel);
    modeOpts += F("</option>");
  }

  String stylesJson = serializeModeStylesSetJson(curSet, singleLed);

  webServer.setContentLength(CONTENT_LENGTH_UNKNOWN);
  webServer.send(200, "text/html", "");

  // Chunk 1: Head, CSS & Live Strip Preview Card
  webServer.sendContent(F("<!doctype html><html><head><meta charset='utf-8'>"
            "<meta name='viewport' content='width=device-width,initial-scale=1'>"
            "<link rel='icon' type='image/svg+xml' href='/favicon.svg'>"
            "<title>KlipPulse "));
  webServer.sendContent(String(FW_VERSION));
  webServer.sendContent(F(" Mode Styles</title><style>"
            ":root{--bg:#0f1117;--card:#181c25;--border:#2a3140;--text:#e6edf3;--muted:#8b949e;--accent:#00ff00}"
            "*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--text);font:15px/1.45 -apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,sans-serif;padding:1.25rem}"
            ".wrap{max-width:520px;margin:0 auto}.hdr{display:flex;justify-content:space-between;align-items:center;gap:.5rem;margin-bottom:1rem}"
            ".title-wrap{display:flex;align-items:center;gap:.5rem;flex-wrap:wrap}"
            "h1{font-size:1.35rem;margin:0}.sub{color:var(--muted);font-size:.85rem;margin:.2rem 0 0}"
            ".pill{font-size:.72rem;padding:.2rem .55rem;border-radius:999px;font-weight:600;background:rgba(0,255,0,.14);color:#5cff5c;border:1px solid rgba(0,255,0,.4)}"
            ".card{background:var(--card);border:1px solid var(--border);border-radius:12px;padding:1.1rem;margin-bottom:1rem}"
            ".card h2{font-size:.92rem;text-transform:uppercase;letter-spacing:.06em;color:var(--muted);margin:0 0 .75rem}"
            "label{display:block;font-size:.85rem;font-weight:600;margin:.7rem 0 .3rem}label:first-child{margin-top:0}"
            "select,input[type='color'],input[type='number']{width:100%;padding:.5rem .65rem;border-radius:8px;border:1px solid var(--border);background:#0d1016;color:var(--text);font-size:.95rem}"
            "input[type='color']{height:40px;padding:.2rem;cursor:pointer}"
            ".row{display:flex;gap:.65rem}.row>*{flex:1}"
            ".range-row{display:flex;align-items:center;gap:.75rem}.range-row input{flex:1;padding:0}.val{min-width:2.6rem;text-align:right;font-variant-numeric:tabular-nums;color:var(--muted)}"
            ".strip-box{background:#0b0e14;border:1px solid var(--border);border-radius:10px;padding:.55rem}"
            ".strip-bar{display:flex;width:100%;height:34px;border-radius:7px;overflow:hidden;background:#0d1016;border:1px solid rgba(255,255,255,.08)}"
            ".led-seg{flex:1 1 0;min-width:0;height:100%;background:#111}"
            ".hint{font-size:.8rem;color:var(--muted);margin-top:.55rem}"
            ".preview-row{display:flex;gap:.55rem;align-items:center;margin-top:.85rem}"
            ".preview-row .btn{flex:1;padding:.58rem .75rem}"
            ".sec-wrap{display:flex;align-items:center;gap:.35rem}"
            ".sec-lbl{font-size:.78rem;color:var(--muted);font-weight:600}"
            ".sec-inp{width:3.6rem !important;padding:.5rem .35rem !important;text-align:center;font-size:.88rem !important;font-variant-numeric:tabular-nums}"
            ".footer-actions{display:flex;gap:.6rem}.footer-actions .btn{flex:1;padding:.68rem .5rem;font-size:.9rem}"
            ".btn{display:inline-flex;justify-content:center;align-items:center;padding:.55rem .8rem;border-radius:8px;border:1px solid var(--border);background:#212734;color:var(--text);font-weight:600;cursor:pointer;font-size:.88rem;text-decoration:none;white-space:nowrap}"
            ".btn:hover{border-color:#444d5e}"
            ".btn-danger{color:#ff6b6b;border-color:rgba(255,0,0,.4);background:rgba(255,0,0,.1)}"
            "#msg{margin-top:.75rem;font-size:.85rem;color:#5cff5c;min-height:1.2em}"
            "</style></head><body><div class='wrap'><div class='hdr'><div><div class='title-wrap'><h1>Mode Animations</h1>"
            "<span class='pill'>") +
            (singleLed ? String(F("Single LED (1)")) : (String(F("Multi-LED (")) + String(cfg.ledCount) + F(")"))) +
            F("</span></div><div class='sub'>Per-state animation, color &amp; speed</div></div>"
            "<a class='btn' href='/'>Back</a></div>"
            "<div class='card'><h2>Live ") + (singleLed ? F("LED") : F("Strip")) +
            F(" Preview</h2><div class='strip-box'><div class='strip-bar' id='stripBar'></div></div>"
            "<div class='hint' id='vizHint'></div></div>"));

  // Chunk 2: Mode Settings Card & Footer Buttons
  webServer.sendContent(F("<div class='card'><h2>Mode Settings</h2>"
            "<label>State Mode</label><select id='modeSel' onchange='onModeChange()'>") + modeOpts +
            F("</select>"
            "<div class='row'><div><label>Animation</label><select id='animSel' onchange='onStyleEdit()'>") +
            (singleLed
              ? F("<option value='steady'>Solid</option><option value='pulse'>Pulse</option><option value='blink'>Blink</option>")
              : F("<option value='steady'>Steady</option><option value='pulse'>Pulse</option><option value='blink'>Blink</option><option value='wigwag'>Wigwag</option><option value='flow'>Flow</option><option value='scan'>Scan</option>")) +
            F("</select></div>"
            "<div><label>Color</label><input id='colorInp' type='color' value='#ffffff' oninput='onStyleEdit()'></div></div>"
            "<label>Speed</label><div class='range-row'><input id='speedInp' type='range' min='1' max='100' value='50' oninput='onSpeedEdit()'>"
            "<span class='val' id='speedVal'>50</span></div>"
            "<div id='scanWrap' style='display:none'><label>Scan LEDs</label>"
            "<input id='scanInp' type='number' min='") + String(MIN_SCAN_WIDTH) +
            F("' max='") + String(MAX_SCAN_WIDTH) +
            F("' value='") + String(DEFAULT_SCAN_WIDTH) +
            F("' onchange='onScanEdit()'></div>"
            "<div id='holdWrap' style='display:none'><label>Hold (Sec)</label>"
            "<input id='holdInp' type='number' min='0' max='") + String(MAX_COMPLETE_HOLD_SEC) +
            F("' value='30' onchange='onHoldEdit()'></div>"
            "<div class='preview-row'><button type='button' class='btn' onclick='pushHardwarePreview(true)'>Preview</button>"
            "<div class='sec-wrap'><span class='sec-lbl'>Sec</span>"
            "<input id='prevSecs' class='sec-inp' type='number' min='5' max='30' value='5' onchange='clampSecsInput(this)'></div></div></div>"
            "<div class='footer-actions'>"
            "<button type='button' class='btn btn-danger' onclick='resetDefaultModes()'>Reset Defaults</button>"
            "<a class='btn' href='/'>Back</a></div><div id='msg'></div></div>"));

  // Chunk 3: Inline Constants & Script Logic
  webServer.sendContent(F("<script>"
            "window.addEventListener('error',function(e){const m=document.getElementById('msg');if(m){m.style.color='#ff6b6b';m.textContent='UI error: '+(e.message||'script error');}});"
            "const SINGLE_LED=") + String(singleLed ? "true" : "false") +
            F(";const LED_COUNT=") + String(normalizeLedCount((int)cfg.ledCount)) +
            F(";const BRIGHTNESS=") + String(cfg.brightness) +
            F(";const MAX_HOLD=") + String(MAX_COMPLETE_HOLD_SEC) +
            F(";const MIN_SCAN=") + String(MIN_SCAN_WIDTH) +
            F(";const MAX_SCAN=") + String(MAX_SCAN_WIDTH) +
            F(";const DEF_SCAN=") + String(DEFAULT_SCAN_WIDTH) +
            F(";let styles=") + stylesJson +
            F(";let lastHwPreviewSent=0;let lastCommitSent=0;let commitTimer=null;"
            "const ANIM_LABELS={steady:SINGLE_LED?'Solid':'Steady',pulse:'Pulse',blink:'Blink',wigwag:'Wigwag',flow:'Flow',scan:'Scan'};"
            "function animLabel(a){return ANIM_LABELS[a]||(a?a.charAt(0).toUpperCase()+a.slice(1):'Steady');}"
            "function sanitizeAnim(a){if(!SINGLE_LED)return a||'steady';return(a==='steady'||a==='pulse'||a==='blink')?a:'pulse';}"
            "function clampSecsInput(inp){let v=parseInt(inp.value,10);if(isNaN(v)||v<5)v=5;if(v>30)v=30;inp.value=String(v);return v;}"
            "function clampHoldVal(raw){let v=parseInt(raw,10);if(isNaN(v)||v<0)v=0;if(v>MAX_HOLD)v=MAX_HOLD;return v;}"
            "function clampScanVal(raw){let v=parseInt(raw,10);if(isNaN(v))v=DEF_SCAN;if(v<MIN_SCAN)v=MIN_SCAN;if(v>MAX_SCAN)v=MAX_SCAN;return v;}"
            "function getPreviewSecs(){return clampSecsInput(document.getElementById('prevSecs'));}"
            "function hexToRgb(h){const n=parseInt(String(h||'').replace('#',''),16);if(isNaN(n))return[255,255,255];return[(n>>16)&255,(n>>8)&255,n&255];}"
            "function buildSegments(){const bar=document.getElementById('stripBar');if(!bar)return;bar.innerHTML='';"
            "const n=SINGLE_LED?1:Math.max(6,Math.min(120,Number(LED_COUNT)||6));"
            "for(let i=0;i<n;i++){const seg=document.createElement('div');seg.className='led-seg';seg.id='seg_'+i;bar.appendChild(seg);}}"
            "function getCurrent(){if(!Array.isArray(styles)||!styles.length)return{key:'idle',label:'Idle',anim:'pulse',color:'#ffffff',speed:20,hold_sec:0,scan_width:SINGLE_LED?1:DEF_SCAN};"
            "const k=document.getElementById('modeSel').value;const s=styles.find(x=>x.key===k)||styles[0];s.anim=sanitizeAnim(s.anim);return s;}"
            "function updateHint(){const s=getCurrent();const h=document.getElementById('vizHint');if(!h)return;"
            "if(SINGLE_LED){h.textContent='Single LED mode: '+s.label+' ('+animLabel(s.anim)+', speed '+s.speed+').';return;}"
            "const n=Math.max(6,Math.min(120,Number(LED_COUNT)||6));"
            "if(s.key==='printing'){h.textContent='Printing preview shows 50% progress (first '+Math.max(1,Math.round(n*0.5))+' of '+n+' LEDs active).';}"
            "else if(s.anim==='scan'){const sw=clampScanVal(s.scan_width);h.textContent='Scan ('+sw+' LED'+(sw===1?'':'s')+') sweeping back & forth across '+n+' LEDs.';}"
            "else{h.textContent='Showing '+s.label+' ('+animLabel(s.anim)+') scaled across '+n+' LEDs.';}}"
            "function syncControls(){const s=getCurrent();"
            "document.getElementById('animSel').value=sanitizeAnim(s.anim);"
            "document.getElementById('colorInp').value=s.color||'#ffffff';"
            "document.getElementById('speedInp').value=s.speed||50;"
            "document.getElementById('speedVal').textContent=String(s.speed||50);"
            "const sw=document.getElementById('scanWrap'),si=document.getElementById('scanInp');"
            "if(sw&&si){if(!SINGLE_LED&&s.anim==='scan'){sw.style.display='block';si.value=String(clampScanVal(s.scan_width));}else{sw.style.display='none';}}"
            "const hw=document.getElementById('holdWrap'),hi=document.getElementById('holdInp');"
            "if(hw&&hi){if(s.key==='complete'){hw.style.display='block';hi.value=String(clampHoldVal(s.hold_sec));}else{hw.style.display='none';}}"
            "updateHint();}"
            "async function commitModeNow(s){const m=document.getElementById('msg');if(m)m.style.color='#5cff5c';lastCommitSent=Date.now();"
            "const a=sanitizeAnim(s.anim);const sw=SINGLE_LED?1:clampScanVal(s.scan_width);"
            "const params={mode:s.key,anim:a,color:s.color,speed:String(s.speed),scan_width:String(sw)};"
            "if(s.key==='complete'){params.hold_sec=String(clampHoldVal(s.hold_sec));}"
            "try{const r=await fetch('/commit-mode',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:new URLSearchParams(params).toString()});"
            "if(m)m.textContent=r.ok?(s.label+' updated ('+animLabel(a)+', speed '+s.speed+(!SINGLE_LED&&a==='scan'?', scan '+sw+' LEDs':'')+(s.key==='complete'?', hold '+clampHoldVal(s.hold_sec)+'s':'')+').'):'Failed to update mode.';}catch(e){if(m)m.textContent='Failed to update mode.';}}"
            "function scheduleModeCommit(s){if(commitTimer)clearTimeout(commitTimer);const elapsed=Date.now()-lastCommitSent;"
            "if(elapsed>=220){commitModeNow(s);}else{commitTimer=setTimeout(()=>commitModeNow(s),220-elapsed);}}"
            "function onModeChange(){const s=getCurrent();syncControls();commitModeNow(s);pushHardwarePreview(true);}"
            "function onSpeedEdit(){const s=getCurrent();s.speed=Number(document.getElementById('speedInp').value);"
            "document.getElementById('speedVal').textContent=String(s.speed);updateHint();scheduleModeCommit(s);pushHardwarePreview(false);}"
            "function onStyleEdit(){const s=getCurrent();s.anim=sanitizeAnim(document.getElementById('animSel').value);"
            "s.color=document.getElementById('colorInp').value;syncControls();scheduleModeCommit(s);pushHardwarePreview(true);}"
            "function onScanEdit(){const s=getCurrent();const si=document.getElementById('scanInp');"
            "const v=clampScanVal(si.value);si.value=String(v);s.scan_width=v;updateHint();commitModeNow(s);pushHardwarePreview(true);}"
            "function onHoldEdit(){const s=getCurrent();if(s.key!=='complete')return;const hi=document.getElementById('holdInp');"
            "const v=clampHoldVal(hi.value);hi.value=String(v);s.hold_sec=v;commitModeNow(s);}"
            "async function pushHardwarePreview(force){const now=Date.now();if(!force&&now-lastHwPreviewSent<180)return;lastHwPreviewSent=now;"
            "const s=getCurrent();const a=sanitizeAnim(s.anim);const secs=getPreviewSecs();const sw=SINGLE_LED?1:clampScanVal(s.scan_width);"
            "try{await fetch('/preview-mode',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},"
            "body:new URLSearchParams({mode:s.key,anim:a,color:s.color,speed:String(s.speed),scan_width:String(sw),secs:String(secs)}).toString()});}catch(e){}}"
            "async function resetDefaultModes(){const lbl=SINGLE_LED?'single-LED':'multi-LED';"
            "if(!confirm('Reset all '+lbl+' mode animations, colors, and speeds to defaults?'))return;"
            "const m=document.getElementById('msg');try{const r=await fetch('/reset-modes',{method:'POST'});if(!r.ok){if(m)m.textContent='Reset failed.';return;}"
            "const data=await r.json();if(Array.isArray(data.modes)){styles=data.modes;}syncControls();pushHardwarePreview(true);"
            "if(m)m.textContent=(SINGLE_LED?'Single-LED':'Multi-LED')+' mode styles reset to defaults.';}catch(e){if(m)m.textContent='Reset failed.';}}"
            "function renderViz(now){const s=getCurrent();const a=sanitizeAnim(s.anim);const [r,g,b]=hexToRgb(s.color);"
            "const n=SINGLE_LED?1:Math.max(6,Math.min(120,Number(LED_COUNT)||6));"
            "const bScale=Math.max(0.02,Math.min(1,(Number(BRIGHTNESS)||128)/255));"
            "const span=(!SINGLE_LED&&s.key==='printing')?Math.min(n,Math.max(1,Math.round(n*0.5))):n;"
            "const spd=Math.max(1,Math.min(100,Number(s.speed)||50));"
            "let levels=new Array(n).fill(0);for(let i=span;i<n;i++)levels[i]=0.05;"
            "if(a==='steady'){for(let i=0;i<span;i++)levels[i]=1;}"
            "else if(a==='pulse'){const hz=0.14+(spd/100)*0.95;const w=0.12+0.88*(0.5-0.5*Math.cos(2*Math.PI*hz*(now/1000)));for(let i=0;i<span;i++)levels[i]=w;}"
            "else if(a==='blink'){const half=750-(spd/100)*660;const on=(Math.floor(now/half)%2)===0;for(let i=0;i<span;i++)levels[i]=on?1:0;}"
            "else if(a==='wigwag'){const hz=0.18+(spd/100)*1.05;const odd=0.06+0.94*(0.5-0.5*Math.cos(2*Math.PI*hz*(now/1000)));"
            "const even=Math.max(0.06,1.06-odd);for(let i=0;i<span;i++)levels[i]=(i%2===0)?odd:even;}"
            "else if(a==='scan'){const sw=Math.min(span,clampScanVal(s.scan_width));if(span<=1){levels[0]=1;}else{"
            "const hz=0.25+(spd/100)*2.35;const phase=(now/1000)*hz;const half=(((phase+1)%2)+2)%2;const tri=Math.abs(half-1);"
            "const headPos=tri*(span-1);const dir=(half<1)?1:-1;const fadeSpan=3;"
            "for(let k=0;k<span;k++){const trail=(headPos-k)*dir;"
            "if(trail>=0&&trail<sw){levels[k]=1.0-(trail/Math.max(1,sw))*0.22;}"
            "else if(trail>=sw&&trail<sw+fadeSpan){const over=(trail-sw)/fadeSpan;const inv=1-over;const v=0.55*inv*inv;levels[k]=v>=0.02?v:0;}}}}"
            "else if(a==='flow'){const step=320-(spd/100)*285;const pos=Math.floor(now/step)%Math.max(1,span);"
            "for(let k=0;k<span;k++){const d=(k-pos+span)%span;levels[k]=(d===0)?1:(d===1?0.58:(d===2?0.28:0.11));}}"
            "for(let i=0;i<n;i++){const seg=document.getElementById('seg_'+i);if(!seg)continue;"
            "const lv=levels[i]*bScale;const rr=Math.round(r*lv),gg=Math.round(g*lv),bb=Math.round(b*lv);"
            "seg.style.background='rgb('+rr+','+gg+','+bb+')';}"
            "requestAnimationFrame(renderViz);}"
            "buildSegments();syncControls();pushHardwarePreview(true);requestAnimationFrame(renderViz);"
            "</script></body></html>"));
  webServer.sendContent("");
}

void handlePreviewMode() {
  bool singleLed = isSingleLedMode();
  const ModeStyle* curSet = stylesForSingleLedConst(singleLed);

  String modeKey = webServer.hasArg("mode") ? webServer.arg("mode") : "idle";
  int idx = findModeIndexByKeyInSet(curSet, modeKey);
  if (idx < 0) idx = 0;

  previewModeIdx = idx;
  previewStyle = curSet[idx];
  if (webServer.hasArg("anim")) previewStyle.anim = sanitizeAnimForMode(webServer.arg("anim"), singleLed);
  if (webServer.hasArg("color")) previewStyle.color = parseHexColor(webServer.arg("color"), previewStyle.color);
  if (webServer.hasArg("speed")) previewStyle.speed = (uint8_t)constrain(webServer.arg("speed").toInt(), 1, 100);
  if (webServer.hasArg("scan_width")) {
    previewStyle.scanWidth = singleLed ? 1 : clampScanWidth(webServer.arg("scan_width").toInt());
  }

  uint8_t secs = DEFAULT_PREVIEW_SECS;
  if (webServer.hasArg("secs")) secs = clampPreviewSecs(webServer.arg("secs").toInt());
  modePreviewUntilMs = millis() + ((unsigned long)secs * 1000UL);

  webServer.send(200, "text/plain", "OK");
}

void handleCommitMode() {
  bool singleLed = isSingleLedMode();
  ModeStyle* curSet = stylesForSingleLed(singleLed);

  String modeKey = webServer.hasArg("mode") ? webServer.arg("mode") : "";
  int idx = findModeIndexByKeyInSet(curSet, modeKey);
  if (idx < 0) {
    webServer.send(400, "text/plain", "Unknown mode");
    return;
  }

  if (webServer.hasArg("anim")) curSet[idx].anim = sanitizeAnimForMode(webServer.arg("anim"), singleLed);
  if (webServer.hasArg("color")) curSet[idx].color = parseHexColor(webServer.arg("color"), curSet[idx].color);
  if (webServer.hasArg("speed")) curSet[idx].speed = (uint8_t)constrain(webServer.arg("speed").toInt(), 1, 100);
  if (idx == 5 && webServer.hasArg("hold_sec")) {
    curSet[idx].holdSec = clampHoldSecs(webServer.arg("hold_sec").toInt());
  }
  if (webServer.hasArg("scan_width")) {
    curSet[idx].scanWidth = singleLed ? 1 : clampScanWidth(webServer.arg("scan_width").toInt());
  }

  if (!saveConfig()) {
    webServer.send(500, "text/plain", "Commit failed");
    return;
  }
  webServer.send(200, "text/plain", "OK");
}

void handleLiveConfig() {
  bool updated = false;
  if (webServer.hasArg("bright")) {
    uint8_t nextBright = (uint8_t)constrain(webServer.arg("bright").toInt(), 5, 255);
    if (nextBright != cfg.brightness) {
      cfg.brightness = nextBright;
      updated = true;
    }
  }
  if (webServer.hasArg("cool_hotend")) {
    float nextHot = clampCoolThreshold(webServer.arg("cool_hotend").toFloat());
    if (fabsf(nextHot - cfg.hotendCoolMinC) > 0.05f) {
      cfg.hotendCoolMinC = nextHot;
      updated = true;
    }
  }
  if (webServer.hasArg("cool_bed")) {
    float nextBed = clampCoolThreshold(webServer.arg("cool_bed").toFloat());
    if (fabsf(nextBed - cfg.bedCoolMinC) > 0.05f) {
      cfg.bedCoolMinC = nextBed;
      updated = true;
    }
  }
  if (webServer.hasArg("cool_chamber")) {
    float nextChm = clampCoolThreshold(webServer.arg("cool_chamber").toFloat());
    if (fabsf(nextChm - cfg.chamberCoolMinC) > 0.05f) {
      cfg.chamberCoolMinC = nextChm;
      updated = true;
    }
  }
  if (updated && !saveConfig()) {
    webServer.send(500, "text/plain", "Save failed");
    return;
  }
  FastLED.setBrightness(cfg.brightness);
  webServer.send(200, "text/plain", "OK");
}

void handleResetModes() {
  bool singleLed = isSingleLedMode();
  if (singleLed) {
    resetDefaultSingleModeStyles();
  } else {
    resetDefaultMultiModeStyles();
  }
  if (!saveConfig()) {
    webServer.send(500, "text/plain", "Reset failed");
    return;
  }
  String payload = "{\"modes\":" + serializeModeStylesSetJson(stylesForSingleLedConst(singleLed), singleLed) + "}";
  webServer.send(200, "application/json", payload);
}

void handleStatus() {
  unsigned long nowMs = millis();
  EffectiveTelemetry tel = computeEffectiveTelemetry(nowMs);
  printer.activeLedMode = tel.ledMode;
  bool singleLed = isSingleLedMode();
  const ModeStyle* curStyles = stylesForSingleLedConst(singleLed);

  bool activeExtHeat = isSingleExtruderHeating(tel.extruders[tel.activeExtruderIdx]);
  bool anyExtHeat = isAnyExtruderHeating(tel.extruders, tel.extruderCount);
  bool bedHeat = isBedHeating(tel.bedTemp, tel.bedTarget, tel.firstLayerBedTemp);
  bool chamberHeat = isActiveChamberHeatingForPrint(tel.hasChamber, tel.chamberTemp, tel.chamberTarget, tel.progress);
  bool extCool = isAnyExtruderCooling(tel.extruders, tel.extruderCount, tel.hasChamber, tel.chamberTemp);
  bool bedCool = isBedCooling(tel.bedTemp, tel.bedTarget, tel.hasChamber, tel.chamberTemp);
  bool chamberCool = isChamberCooling(tel.hasChamber, tel.chamberTemp, tel.chamberTarget);

  JsonDocument doc;
  doc["version"] = FW_VERSION;
  doc["connection"] = getConnectionMode();
  doc["sim_enabled"] = cfg.simEnabled;
  doc["simulated"] = tel.simulated;
  doc["ws_connected"] = printer.wsConnected;
  doc["klippy_state"] = printer.klippyState;
  doc["klippy_restarting"] = printer.klippyRestarting;
  doc["print_state"] = tel.printState;
  doc["has_toolchanger"] = tel.hasToolchanger;
  doc["tool_count"] = printer.toolCount;
  doc["tool_changing"] = tel.toolChanging;
  doc["active_tool_docked"] = tel.activeToolDocked;
  doc["active_tool_number"] = tel.activeToolNumber;
  doc["active_extruder"] = tel.extruders[tel.activeExtruderIdx].name;
  doc["cold_prep_active"] = (tel.printState == "printing") && printer.coldPrepActive;
  doc["first_layer_extr_temp"] = printer.firstLayerExtrTemp;
  doc["first_layer_bed_temp"] = printer.firstLayerBedTemp;
  doc["bed_heating_deadband_c"] = dynamicBedHeatingDeadbandC(tel.bedTarget, tel.firstLayerBedTemp);
  doc["post_print_cooling"] = printer.postPrintCooling;
  doc["complete_hold_sec"] = curStyles[5].holdSec;
  doc["cool_hotend_min_c"] = cfg.hotendCoolMinC;
  doc["cool_bed_min_c"] = cfg.bedCoolMinC;
  doc["cool_chamber_min_c"] = cfg.chamberCoolMinC;
  doc["eff_cool_hotend_min_c"] = effectiveHotendCoolMinC(tel.hasChamber, tel.chamberTemp);
  doc["eff_cool_bed_min_c"] = effectiveBedCoolMinC(tel.hasChamber, tel.chamberTemp);
  doc["led_mode"] = tel.ledMode;
  doc["progress"] = tel.progress;
  doc["led_count"] = cfg.ledCount;
  doc["single_led"] = singleLed;
  doc["extruder_count"] = tel.extruderCount;
  doc["extruder_temp"] = tel.extruders[tel.activeExtruderIdx].temp;
  doc["extruder_target"] = tel.extruders[tel.activeExtruderIdx].target;

  JsonArray extsArr = doc["extruders"].to<JsonArray>();
  for (uint8_t i = 0; i < tel.extruderCount; ++i) {
    bool isAct = (i == tel.activeExtruderIdx);
    bool h = isSingleExtruderHeating(tel.extruders[i]) ||
             (isAct && (tel.printState == "printing") && printer.coldPrepActive);
    bool c = !h && isSingleExtruderCooling(tel.extruders[i], tel.hasChamber, tel.chamberTemp);
    JsonObject eObj = extsArr.add<JsonObject>();
    eObj["name"] = tel.extruders[i].name;
    eObj["label"] = extruderLabel(i, tel.extruderCount);
    eObj["active"] = isAct;
    eObj["has_dock_sensor"] = tel.extruders[i].hasDockSensor;
    eObj["docked"] = tel.extruders[i].docked;
    eObj["temp"] = tel.extruders[i].temp;
    eObj["target"] = tel.extruders[i].target;
    eObj["heating"] = h;
    eObj["cooling"] = c;
  }

  JsonArray fansArr = doc["fans"].to<JsonArray>();
  for (uint8_t i = 0; i < tel.fanCount; ++i) {
    JsonObject fObj = fansArr.add<JsonObject>();
    fObj["name"] = tel.fans[i].objName;
    fObj["label"] = tel.fans[i].label;
    fObj["speed"] = tel.fans[i].speed;
    fObj["has_rpm"] = tel.fans[i].hasRpm;
    fObj["rpm"] = tel.fans[i].hasRpm ? tel.fans[i].rpm : 0;
  }

  doc["bed_temp"] = tel.bedTemp;
  doc["bed_target"] = tel.bedTarget;
  doc["has_chamber"] = tel.hasChamber;
  doc["chamber_temp"] = tel.chamberTemp;
  doc["chamber_target"] = tel.chamberTarget;
  doc["active_hotend_heating"] = activeExtHeat;
  doc["hotend_heating"] = anyExtHeat;
  doc["bed_heating"] = bedHeat;
  doc["chamber_heating"] = chamberHeat;
  doc["hotend_cooling"] = extCool;
  doc["bed_cooling"] = bedCool;
  doc["chamber_cooling"] = chamberCool;

  String out;
  serializeJson(doc, out);
  webServer.send(200, "application/json", out);
}

void handleSimToggle() {
  if (webServer.hasArg("enabled")) {
    String v = webServer.arg("enabled");
    cfg.simEnabled = (v == "1" || v == "true" || v == "on");
  } else {
    cfg.simEnabled = !cfg.simEnabled;
  }
  if (cfg.simEnabled) {
    simStartMs = millis();
  }
  Serial.printf("[KlipPulse] Simulator toggled %s (session only)\n", cfg.simEnabled ? "ON" : "OFF");

  JsonDocument doc;
  doc["sim_enabled"] = cfg.simEnabled;
  String out;
  serializeJson(doc, out);
  webServer.send(200, "application/json", out);
}

void handleScan() {
  int n = WiFi.scanNetworks();
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  for (int i = 0; i < n; ++i) {
    String ssid = WiFi.SSID(i);
    if (ssid.length() == 0) continue;
    JsonObject obj = arr.add<JsonObject>();
    obj["ssid"] = ssid;
    obj["rssi"] = WiFi.RSSI(i);
  }
  WiFi.scanDelete();
  String out;
  serializeJson(doc, out);
  webServer.send(200, "application/json", out);
}

void handleTest() {
  String st = webServer.hasArg("state") ? webServer.arg("state") : "all";
  if (st != "all" && findModeIndexByKey(st) < 0) {
    st = "all";
  }
  uint8_t secs = DEFAULT_PREVIEW_SECS;
  if (webServer.hasArg("secs")) secs = clampPreviewSecs(webServer.arg("secs").toInt());
  ledTestState = st;
  ledTestUntilMs = millis() + ((unsigned long)secs * 1000UL);
  webServer.send(200, "text/plain", "OK");
}

void handleSave() {
  bool rebootChanged = false;

  String nextSsid = webServer.hasArg("ssid") ? webServer.arg("ssid") : cfg.wifiSsid;
  String nextPass = webServer.hasArg("pass") ? webServer.arg("pass") : cfg.wifiPass;
  String nextHost = webServer.hasArg("host") ? webServer.arg("host") : cfg.moonrakerHost;
  nextHost.trim();

  uint16_t nextPort = cfg.moonrakerPort;
  if (webServer.hasArg("port")) {
    int p = webServer.arg("port").toInt();
    if (p > 0 && p <= 65535) nextPort = (uint16_t)p;
  }

  uint16_t nextLeds = normalizeLedCount((int)cfg.ledCount);
  if (webServer.hasArg("leds")) {
    nextLeds = normalizeLedCount(webServer.arg("leds").toInt());
  }

  uint8_t nextBright = cfg.brightness;
  if (webServer.hasArg("bright")) {
    int b = webServer.arg("bright").toInt();
    nextBright = (uint8_t)constrain(b, 5, 255);
  }

  String nextOrder = cfg.colorOrder;
  if (webServer.hasArg("order")) {
    nextOrder = (webServer.arg("order") == "RGB") ? "RGB" : "GRB";
  }

  if (nextSsid != cfg.wifiSsid || nextPass != cfg.wifiPass ||
      nextHost != cfg.moonrakerHost || nextPort != cfg.moonrakerPort ||
      nextLeds != cfg.ledCount || nextOrder != cfg.colorOrder) {
    rebootChanged = true;
  }

  if (rebootChanged) {
    cfg.wifiSsid = nextSsid;
    cfg.wifiPass = nextPass;
    cfg.moonrakerHost = nextHost;
    cfg.moonrakerPort = nextPort;
    cfg.ledCount = nextLeds;
    cfg.brightness = nextBright;
    cfg.colorOrder = nextOrder;
    saveConfig();
  }

  Serial.printf("[KlipPulse] /save requested (rebootChanged=%s, leds=%u); rebooting...\n",
                rebootChanged ? "true" : "false", cfg.ledCount);
  String page = F("<!doctype html><html><body style='background:#0f1117;color:#e6edf3;font-family:sans-serif;padding:2rem'>"
                   "<h3>Configuration saved.</h3><p>Rebooting KlipPulse...</p></body></html>");

  webServer.send(200, "text/html", page);
  scheduleRestart(400);
}

void handleReboot() {
  Serial.println(F("[KlipPulse] /reboot requested; rebooting..."));
  webServer.send(200, "text/plain", "Rebooting");
  scheduleRestart(300);
}

void handleReset() {
  Serial.println(F("[KlipPulse] /reset requested; erasing config..."));
  if (LittleFS.begin() && LittleFS.exists(CONFIG_PATH)) {
    LittleFS.remove(CONFIG_PATH);
  }
  webServer.send(200, "text/plain", "Resetting");
  scheduleRestart(350);
}

void registerWebRoutes() {
  webServer.on("/", HTTP_GET, handleRoot);
  webServer.on("/modes", HTTP_GET, handleModesPage);
  webServer.on("/preview-mode", HTTP_POST, handlePreviewMode);
  webServer.on("/commit-mode", HTTP_POST, handleCommitMode);
  webServer.on("/live-config", HTTP_POST, handleLiveConfig);
  webServer.on("/reset-modes", HTTP_POST, handleResetModes);
  webServer.on("/favicon.svg", HTTP_GET, handleFavicon);
  webServer.on("/status", HTTP_GET, handleStatus);
  webServer.on("/sim", HTTP_POST, handleSimToggle);
  webServer.on("/scan", HTTP_GET, handleScan);
  webServer.on("/test", HTTP_GET, handleTest);
  webServer.on("/save", HTTP_POST, handleSave);
  webServer.on("/reboot", HTTP_POST, handleReboot);
  webServer.on("/reset", HTTP_POST, handleReset);
  webServer.onNotFound([]() {
    if (cfg.apMode) {
      webServer.sendHeader(F("Location"), F("http://192.168.4.1/"), true);
      webServer.send(302, F("text/plain"), "");
      return;
    }
    webServer.send(404, F("text/plain"), F("Not found"));
  });
  webServer.begin();
}

void startConfigPortal() {
  cfg.apMode = true;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(AP_SSID);  // Open AP with no password
  dnsServer.start(DNS_PORT, "*", WiFi.softAPIP());
  registerWebRoutes();
  Serial.printf("[KlipPulse] Setup AP '%s' active at %s\n", AP_SSID, WiFi.softAPIP().toString().c_str());
}

// ---------------- Moonraker Status Handling ----------------
void subscribeMoonraker() {
  JsonDocument doc;
  doc["jsonrpc"] = "2.0";
  doc["method"] = "printer.objects.subscribe";
  doc["id"] = 2;

  JsonObject objs = doc["params"]["objects"].to<JsonObject>();
  JsonArray psFields = objs["print_stats"].to<JsonArray>();
  psFields.add("state");
  psFields.add("filename");

  JsonArray sdFields = objs["virtual_sdcard"].to<JsonArray>();
  sdFields.add("progress");

  JsonArray thFields = objs["toolhead"].to<JsonArray>();
  thFields.add("extruder");

  if (printer.hasToolchanger) {
    JsonArray tcFields = objs["toolchanger"].to<JsonArray>();
    tcFields.add("status");
    tcFields.add("tool_number");
  }

  for (uint8_t i = 0; i < printer.toolCount; ++i) {
    JsonArray tFields = objs[printer.tools[i].objName].to<JsonArray>();
    tFields.add("mounted");
    tFields.add("extruder");
  }

  for (uint8_t i = 0; i < printer.extruderCount; ++i) {
    JsonArray extFields = objs[printer.extruders[i].name].to<JsonArray>();
    extFields.add("temperature");
    extFields.add("target");
    if (printer.extruders[i].hasDockSensor && printer.extruders[i].dockSensorName.length() > 0) {
      JsonArray dockFields = objs[printer.extruders[i].dockSensorName].to<JsonArray>();
      dockFields.add("filament_detected");
    }
  }

  for (uint8_t i = 0; i < printer.fanCount; ++i) {
    JsonArray fanFields = objs[printer.fans[i].objName].to<JsonArray>();
    fanFields.add("speed");
    fanFields.add("rpm");
  }

  JsonArray bedFields = objs["heater_bed"].to<JsonArray>();
  bedFields.add("temperature");
  bedFields.add("target");

  if (printer.hasChamber && printer.chamberObjName.length() > 0) {
    JsonArray chmFields = objs[printer.chamberObjName].to<JsonArray>();
    chmFields.add("temperature");
    chmFields.add("target");
  }

  String payload;
  serializeJson(doc, payload);
  wsClient.sendTXT(payload);
}

void requestPrinterObjectsList() {
  const char* listCmd = R"({"jsonrpc":"2.0","method":"printer.objects.list","id":1})";
  wsClient.sendTXT(listCmd);
}

void requestPrinterInfo() {
  const char* infoCmd = R"({"jsonrpc":"2.0","method":"printer.info","id":4})";
  wsClient.sendTXT(infoCmd);
}

void requestFileMetadataIfNeeded() {
  if (!printer.wsConnected) return;
  if (printer.printState != "printing") return;
  if (printer.printFilename.length() == 0) return;
  if (printer.printFilename == printer.metadataQueriedFilename) return;

  printer.metadataQueriedFilename = printer.printFilename;
  JsonDocument doc;
  doc["jsonrpc"] = "2.0";
  doc["method"] = "server.files.metadata";
  doc["id"] = 3;
  doc["params"]["filename"] = printer.printFilename;

  String payload;
  serializeJson(doc, payload);
  wsClient.sendTXT(payload);
  Serial.printf("[KlipPulse] Requested metadata for '%s'\n", printer.printFilename.c_str());
}

void parseDiscoveredHeaters(JsonArray objectsArr) {
  resetExtrudersToDefault();
  uint8_t found = 0;
  uint8_t foundTools = 0;
  uint8_t foundFans = 0;

  for (JsonVariant v : objectsArr) {
    const char* name = v.as<const char*>();
    if (!name) continue;
    if (strcmp(name, "extruder") == 0) {
      printer.extruders[0].name = "extruder";
      found = 1;
      break;
    }
  }

  for (JsonVariant v : objectsArr) {
    const char* name = v.as<const char*>();
    if (!name) continue;
    if (strcmp(name, "toolchanger") == 0) {
      printer.hasToolchanger = true;
    } else if (foundTools < MAX_TOOLS && strncmp(name, "tool ", 5) == 0) {
      if (findToolIndex(name) < 0) {
        printer.tools[foundTools].objName = name;
        foundTools++;
      }
    }
    if (found < MAX_EXTRUDERS && strncmp(name, "extruder", 8) == 0 && strcmp(name, "extruder") != 0) {
      if (findExtruderIndex(name) < 0) {
        printer.extruders[found].name = name;
        found++;
      }
    }
    if (foundFans < MAX_FANS) {
      if (strcmp(name, "fan") == 0 ||
          strncmp(name, "fan_generic ", 12) == 0 ||
          strncmp(name, "controller_fan ", 15) == 0) {
        printer.fans[foundFans].objName = name;
        printer.fans[foundFans].label = makeFanLabel(name);
        foundFans++;
      }
    }
    if (!printer.hasChamber) {
      if (strcmp(name, "heater_generic chamber") == 0 || strcmp(name, "chamber") == 0) {
        printer.hasChamber = true;
        printer.chamberObjName = name;
      } else {
        String lowerName(name);
        lowerName.toLowerCase();
        if (lowerName.startsWith("heater_generic ") && lowerName.indexOf("chamber") >= 0) {
          printer.hasChamber = true;
          printer.chamberObjName = name;
        }
      }
    }
  }

  printer.toolCount = foundTools;
  printer.fanCount = foundFans;
  if (found > 0) {
    printer.extruderCount = found;
  }

  // Match filament_switch_sensor docked<idx> to discovered extruders
  for (uint8_t i = 0; i < printer.extruderCount; ++i) {
    String expectedDock = String(F("filament_switch_sensor docked")) + String(i);
    for (JsonVariant v : objectsArr) {
      const char* name = v.as<const char*>();
      if (name && expectedDock == name) {
        printer.extruders[i].hasDockSensor = true;
        printer.extruders[i].dockSensorName = expectedDock;
        break;
      }
    }
  }

  Serial.printf("[KlipPulse] Discovered %u extruder(s), %u fan(s), toolchanger=%s (%u tools), chamber=%s\n",
                printer.extruderCount, printer.fanCount, printer.hasToolchanger ? "yes" : "no",
                printer.toolCount, printer.hasChamber ? printer.chamberObjName.c_str() : "none");
}

void applyStatusDelta(JsonObject status) {
  if (status["toolchanger"].is<JsonObject>()) {
    JsonObject tc = status["toolchanger"];
    if (!tc["status"].isNull()) {
      String nextStatus = tc["status"].as<String>();
      nextStatus.trim();
      nextStatus.toLowerCase();
      if (nextStatus.length() > 0) {
        printer.toolchangerStatus = nextStatus;
      }
    }
    if (!tc["tool_number"].isNull()) {
      int nextTool = tc["tool_number"].as<int>();
      if (nextTool != printer.activeToolNumber) {
        printer.activeToolNumber = nextTool;
        printer.coldCandidateSinceMs = 0;
        printer.warmCandidateSinceMs = 0;
      }
    }
  }

  for (uint8_t i = 0; i < printer.toolCount; ++i) {
    const String& tObjName = printer.tools[i].objName;
    if (status[tObjName].is<JsonObject>()) {
      JsonObject tObj = status[tObjName];
      if (!tObj["mounted"].isNull()) {
        printer.tools[i].mounted = tObj["mounted"].as<bool>();
      }
      if (!tObj["extruder"].isNull()) {
        String mappedExt = tObj["extruder"].as<String>();
        mappedExt.trim();
        if (mappedExt.length() > 0) {
          printer.tools[i].extruderName = mappedExt;
        }
      }
    }
  }

  if (status["toolhead"].is<JsonObject>()) {
    JsonObject th = status["toolhead"];
    if (!th["extruder"].isNull()) {
      String nextExt = th["extruder"].as<String>();
      nextExt.trim();
      if (nextExt.length() > 0 && nextExt != printer.activeExtruderName) {
        printer.activeExtruderName = nextExt;
        printer.coldCandidateSinceMs = 0;
        printer.warmCandidateSinceMs = 0;
      }
    }
  }

  if (status["print_stats"].is<JsonObject>()) {
    JsonObject ps = status["print_stats"];
    if (!ps["filename"].isNull()) {
      String nextFile = ps["filename"].as<String>();
      if (nextFile != printer.printFilename) {
        printer.printFilename = nextFile;
        printer.metadataQueriedFilename = "";
        printer.firstLayerExtrTemp = 0.0f;
        printer.firstLayerBedTemp = 0.0f;
      }
    }
    if (!ps["state"].isNull()) {
      String nextState = ps["state"].as<String>();
      if (nextState == "complete" && printer.lastPrintState != "complete") {
        printer.completeSinceMs = millis();
      }
      if (printer.lastPrintState == "printing" && nextState != "printing") {
        printer.postPrintCooling = true;
      }
      if (nextState == "printing") {
        printer.postPrintCooling = false;
      }
      if (nextState != "printing") {
        printer.coldPrepActive = false;
        printer.coldCandidateSinceMs = 0;
        printer.warmCandidateSinceMs = 0;
      }
      if (nextState == "standby") {
        printer.metadataQueriedFilename = "";
        printer.firstLayerExtrTemp = 0.0f;
        printer.firstLayerBedTemp = 0.0f;
      }
      printer.printState = nextState;
      printer.lastPrintState = nextState;
    }
  }
  if (status["virtual_sdcard"].is<JsonObject>()) {
    JsonObject sd = status["virtual_sdcard"];
    if (!sd["progress"].isNull()) printer.progress = sd["progress"].as<float>();
  }

  for (uint8_t i = 0; i < printer.extruderCount; ++i) {
    const String& extName = printer.extruders[i].name;
    if (status[extName].is<JsonObject>()) {
      JsonObject ext = status[extName];
      if (!ext["temperature"].isNull()) printer.extruders[i].temp = ext["temperature"].as<float>();
      if (!ext["target"].isNull()) printer.extruders[i].target = ext["target"].as<float>();
    }
    if (printer.extruders[i].hasDockSensor && printer.extruders[i].dockSensorName.length() > 0 &&
        status[printer.extruders[i].dockSensorName].is<JsonObject>()) {
      JsonObject dockObj = status[printer.extruders[i].dockSensorName];
      if (!dockObj["filament_detected"].isNull()) {
        printer.extruders[i].docked = dockObj["filament_detected"].as<bool>();
      }
    }
  }

  for (uint8_t i = 0; i < printer.fanCount; ++i) {
    const String& fName = printer.fans[i].objName;
    if (status[fName].is<JsonObject>()) {
      JsonObject fObj = status[fName];
      if (!fObj["speed"].isNull()) {
        printer.fans[i].speed = fObj["speed"].as<float>();
      }
      if (!fObj["rpm"].isNull()) {
        printer.fans[i].rpm = fObj["rpm"].as<int>();
        printer.fans[i].hasRpm = true;
      }
    }
  }

  if (status["heater_bed"].is<JsonObject>()) {
    JsonObject bed = status["heater_bed"];
    if (!bed["temperature"].isNull()) printer.bedTemp = bed["temperature"].as<float>();
    if (!bed["target"].isNull()) printer.bedTarget = bed["target"].as<float>();
  }

  if (printer.hasChamber && printer.chamberObjName.length() > 0 && status[printer.chamberObjName].is<JsonObject>()) {
    JsonObject chm = status[printer.chamberObjName];
    if (!chm["temperature"].isNull()) printer.chamberTemp = chm["temperature"].as<float>();
    if (!chm["target"].isNull()) printer.chamberTarget = chm["target"].as<float>();
  }

  requestFileMetadataIfNeeded();
}

void onWsEvent(WStype_t type, uint8_t* payload, size_t length) {
  switch (type) {
    case WStype_DISCONNECTED:
      printer.wsConnected = false;
      Serial.println(F("[KlipPulse] Moonraker WebSocket disconnected"));
      break;
    case WStype_CONNECTED:
      printer.wsConnected = true;
      Serial.println(F("[KlipPulse] Moonraker WebSocket connected"));
      requestPrinterInfo();
      requestPrinterObjectsList();
      break;
    case WStype_TEXT: {
      JsonDocument doc;
      if (deserializeJson(doc, payload, length)) {
        return;
      }
      if (doc["id"] == 1 && doc["result"]["objects"].is<JsonArray>()) {
        parseDiscoveredHeaters(doc["result"]["objects"].as<JsonArray>());
        subscribeMoonraker();
      } else if (doc["id"] == 2 && doc["result"]["status"].is<JsonObject>()) {
        applyStatusDelta(doc["result"]["status"].as<JsonObject>());
      } else if (doc["id"] == 3 && doc["result"].is<JsonObject>()) {
        JsonObject meta = doc["result"].as<JsonObject>();
        if (!meta["first_layer_extr_temp"].isNull()) {
          printer.firstLayerExtrTemp = meta["first_layer_extr_temp"].as<float>();
          Serial.printf("[KlipPulse] First layer extruder temp: %.1f C\n", printer.firstLayerExtrTemp);
        }
        if (!meta["first_layer_bed_temp"].isNull()) {
          printer.firstLayerBedTemp = meta["first_layer_bed_temp"].as<float>();
          Serial.printf("[KlipPulse] First layer bed temp: %.1f C\n", printer.firstLayerBedTemp);
        }
      } else if (doc["id"] == 4 && doc["result"].is<JsonObject>()) {
        const char* st = doc["result"]["state"] | "";
        if (strcmp(st, "ready") == 0) {
          printer.klippyState = "ready";
          printer.klippyRestarting = false;
          printer.klippyRestartSinceMs = 0;
        } else if (strcmp(st, "startup") == 0) {
          printer.klippyState = "error";
          printer.klippyRestarting = true;
          if (printer.klippyRestartSinceMs == 0) printer.klippyRestartSinceMs = millis();
        } else if (strcmp(st, "shutdown") == 0 || strcmp(st, "error") == 0) {
          printer.klippyState = "error";
          printer.klippyRestarting = false;
        }
      } else if (doc["method"] == "notify_status_update" && doc["params"].is<JsonArray>()) {
        if (doc["params"][0].is<JsonObject>()) {
          applyStatusDelta(doc["params"][0].as<JsonObject>());
        }
      } else if (doc["method"] == "notify_klippy_ready") {
        printer.klippyState = "ready";
        printer.klippyRestarting = false;
        printer.klippyRestartSinceMs = 0;
        requestPrinterObjectsList();
      } else if (doc["method"] == "notify_klippy_shutdown" || doc["method"] == "notify_klippy_disconnected") {
        printer.klippyState = "error";
        printer.klippyRestarting = true;
        if (printer.klippyRestartSinceMs == 0) {
          printer.klippyRestartSinceMs = millis();
        }
      }
      break;
    }
    default:
      break;
  }
}

void setup() {
  Serial.begin(115200);
  Serial.printf("\n[KlipPulse] Booting %s\n", FW_VERSION);
  resetAllDefaultModeStyles();
  resetExtrudersToDefault();
  bool hasConfig = loadConfig();
  initLedStrip();
  clearActiveLeds();
  FastLED.show();

  if (!hasConfig) {
    startConfigPortal();
    return;
  }

  WiFi.mode(WIFI_STA);
  WiFi.begin(cfg.wifiSsid.c_str(), cfg.wifiPass.c_str());
  Serial.printf("[KlipPulse] Connecting to Wi-Fi '%s'\n", cfg.wifiSsid.c_str());

  unsigned long startAttempt = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - startAttempt < 15000) {
    renderLeds(millis());
    delay(100);
  }

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println(F("[KlipPulse] Wi-Fi connect timed out; falling back to Setup AP"));
    startConfigPortal();
    return;
  }

  Serial.printf("[KlipPulse] Wi-Fi connected; IP=%s\n", WiFi.localIP().toString().c_str());

  if (MDNS.begin("klippulse")) {
    MDNS.addService("http", "tcp", 80);
  }
  registerWebRoutes();

  ArduinoOTA.setHostname("klippulse");
  ArduinoOTA.begin();

  if (hasMoonrakerHost()) {
    Serial.printf("[KlipPulse] Connecting to Moonraker %s:%u\n", cfg.moonrakerHost.c_str(), cfg.moonrakerPort);
    wsClient.begin(cfg.moonrakerHost.c_str(), cfg.moonrakerPort, "/websocket");
    wsClient.setExtraHeaders("Origin: http://klippulse.local");
    wsClient.onEvent(onWsEvent);
    wsClient.setReconnectInterval(3000);
  } else {
    printer.wsConnected = false;
    Serial.println(F("[KlipPulse] Moonraker host blank"));
  }
}

void loop() {
  unsigned long nowMs = millis();

  // Signed subtraction handles unsigned 32-bit millis() wrap-around cleanly.
  if (restartScheduled && (long)(nowMs - restartAtMs) >= 0) {
    ESP.restart();
  }

  if (cfg.apMode) {
    dnsServer.processNextRequest();
    webServer.handleClient();
    renderLeds(nowMs);
    return;
  }

  MDNS.update();
  webServer.handleClient();
  ArduinoOTA.handle();
  if (hasMoonrakerHost()) {
    wsClient.loop();
  }

  if (WiFi.status() != WL_CONNECTED && nowMs - lastWsRetryMs > 10000) {
    lastWsRetryMs = nowMs;
    WiFi.reconnect();
  }

  renderLeds(nowMs);
}
