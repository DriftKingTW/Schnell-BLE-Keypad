#pragma once

#include <Arduino.h>

// Reply to the READ_INFO serial command: what the configuration tool shows
// about the keypad. `battery` is null until the first reading (above 100).
String deviceInfoJson(int battery, byte layoutIndex, const String &layoutTitle);
