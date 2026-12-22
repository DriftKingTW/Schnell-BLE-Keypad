#include "device_info.h"

#include <ArduinoJson.h>

// Injected at build time from git (see scripts/version.py).
#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION "dev"
#endif

String deviceInfoJson(int battery, byte layoutIndex, const String &layoutTitle,
                      bool statsEnabled) {
    // The title is the only part of variable length; it is copied into the
    // document.
    DynamicJsonDocument doc(256 + layoutTitle.length());
    doc["firmware"] = FIRMWARE_VERSION;
    if (battery <= 100) {
        doc["battery"] = battery;
    } else {
        doc["battery"] = nullptr;
    }
    doc["layout"] = layoutIndex;
    doc["title"] = layoutTitle;
    doc["stats"] = statsEnabled;

    String json;
    serializeJson(doc, json);
    return json;
}
