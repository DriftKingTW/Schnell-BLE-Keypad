#include "key_stats.h"

#include <ArduinoJson.h>
#include <SPIFFS.h>

#include "config_store.h"

// Defined in main.cpp.
extern ConfigStore configStore;

namespace KeyStats {
namespace {

// Distinct entries kept. Events beyond this only add to `overflow`, so that a
// full table can be seen by the reader.
const size_t kCapacity = 256;
const unsigned long kFlushIntervalMs = 5UL * 60UL * 1000UL;
// A press this soon after a release of the same code is contact bounce.
// Matches SW_DEBOUNCE_MS in main.hpp.
const unsigned long kDebounceMs = 25;

const char *kPath = "/stats.bin";
const char *kTmpPath = "/stats.tmp";
const uint32_t kMagic = 0x5354534B;  // "KSTS"
const uint16_t kFormatVersion = 3;
const size_t kLabelSize = 16;  // incl. the terminating NUL

enum Kind : uint8_t { KIND_KEY = 0, KIND_MACRO = 1, KIND_TURN = 2 };
const char *kKindNames[] = {"key", "macro", "turn"};

struct Entry {
    uint8_t layout;
    uint8_t position;
    uint8_t mods;  // bit n set: modifier code 128 + n held
    uint8_t code;  // key code, or macro index for KIND_MACRO
    uint8_t kind;
    char label[kLabelSize];
    uint32_t count;
};

struct Header {
    uint32_t magic;
    uint16_t version;
    uint16_t count;
    uint32_t id;
    uint32_t overflow;
};

Entry entries[kCapacity];
size_t entryCount = 0;
uint32_t overflow = 0;
uint32_t runId = 0;

uint8_t heldMods = 0;
unsigned long lastUp[256] = {0};

bool on = false;
bool dirty = false;
unsigned long lastFlush = 0;

portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
// Serializes file access: a save on the timer must not bring back a file that
// disable() just deleted. Always taken before `lock`.
SemaphoreHandle_t fileMutex = nullptr;

bool isModifier(uint8_t code) { return code >= 128 && code <= 135; }

// Caller holds `lock`.
void record(uint8_t layout, uint8_t position, uint8_t mods, uint8_t code,
            Kind kind, const char *label) {
    dirty = true;
    for (size_t i = 0; i < entryCount; i++) {
        Entry &e = entries[i];
        if (e.layout == layout && e.position == position && e.mods == mods &&
            e.code == code && e.kind == kind && strcmp(e.label, label) == 0) {
            e.count++;
            return;
        }
    }
    if (entryCount == kCapacity) {
        overflow++;
        return;
    }
    Entry &e = entries[entryCount++];
    memset(&e, 0, sizeof(e));
    e.layout = layout;
    e.position = position;
    e.mods = mods;
    e.code = code;
    e.kind = kind;
    e.count = 1;
    strcpy(e.label, label);
}

// Copy a label into a fixed buffer, cut between characters if it is too long.
// Done before taking the spinlock: String access may allocate.
void toLabel(const String &from, char (&to)[kLabelSize]) {
    size_t length = from.length();
    if (length > kLabelSize - 1) {
        length = kLabelSize - 1;
        while (length > 0 && (from[length] & 0xC0) == 0x80) length--;
    }
    memcpy(to, from.c_str(), length);
    to[length] = '\0';
}

// Caller holds `lock`.
void clear() {
    entryCount = 0;
    overflow = 0;
    runId = esp_random();
    dirty = false;
    lastFlush = millis();
}

bool load(const char *path) {
    File f = SPIFFS.open(path, "r");
    if (!f) return false;
    Header h;
    size_t bytes = 0;
    bool ok = f.read((uint8_t *)&h, sizeof(h)) == sizeof(h) &&
              h.magic == kMagic && h.version == kFormatVersion &&
              h.count <= kCapacity;
    if (ok) {
        bytes = h.count * sizeof(Entry);
        ok = f.read((uint8_t *)entries, bytes) == bytes;
    }
    f.close();
    if (!ok) return false;
    entryCount = h.count;
    overflow = h.overflow;
    runId = h.id;
    return true;
}

// Caller holds `fileMutex`.
bool save() {
    // Snapshot under the lock, write outside it: SPIFFS writes take tens of
    // milliseconds, far too long to hold a spinlock.
    static Entry snapshot[kCapacity];
    Header h = {kMagic, kFormatVersion, 0, 0, 0};
    portENTER_CRITICAL(&lock);
    h.count = entryCount;
    h.id = runId;
    h.overflow = overflow;
    memcpy(snapshot, entries, entryCount * sizeof(Entry));
    dirty = false;
    lastFlush = millis();
    portEXIT_CRITICAL(&lock);

    // Write the new copy aside, then swap it in, so a power cut mid-write
    // never leaves only a truncated file.
    File f = SPIFFS.open(kTmpPath, "w");
    size_t bytes = h.count * sizeof(Entry);
    bool ok = f && f.write((const uint8_t *)&h, sizeof(h)) == sizeof(h) &&
              f.write((const uint8_t *)snapshot, bytes) == bytes;
    if (f) f.close();
    if (ok) {
        SPIFFS.remove(kPath);
        ok = SPIFFS.rename(kTmpPath, kPath);
    }
    if (!ok) {
        Serial.println("KeyStats: failed to save");
        portENTER_CRITICAL(&lock);
        dirty = true;  // retry on the next interval
        portEXIT_CRITICAL(&lock);
    }
    return ok;
}

// Caller holds `fileMutex`. The temp file goes first: alone it counts as saved.
void removeFiles() {
    SPIFFS.remove(kTmpPath);
    SPIFFS.remove(kPath);
}

}  // namespace

void begin() {
    if (!fileMutex) fileMutex = xSemaphoreCreateMutex();
    // A crash between removing the old file and renaming the new one leaves
    // only the temp file, which is complete at that point.
    bool loaded = load(kPath) || load(kTmpPath);
    portENTER_CRITICAL(&lock);
    if (!loaded) clear();
    lastFlush = millis();
    on = loaded;
    portEXIT_CRITICAL(&lock);
    Serial.printf("KeyStats: %s\n", loaded ? "on" : "off");
}

bool enabled() { return on; }

bool enable() {
    if (!fileMutex) return false;  // begin() has not run
    xSemaphoreTake(fileMutex, portMAX_DELAY);
    if (!on) {
        portENTER_CRITICAL(&lock);
        clear();
        portEXIT_CRITICAL(&lock);
        // Only on once the choice is saved.
        if (save()) {
            on = true;
        } else {
            removeFiles();
        }
    }
    bool result = on;
    xSemaphoreGive(fileMutex);
    return result;
}

void disable() {
    if (!fileMutex) return;
    xSemaphoreTake(fileMutex, portMAX_DELAY);
    portENTER_CRITICAL(&lock);
    on = false;
    clear();
    memset(entries, 0, sizeof(entries));
    portEXIT_CRITICAL(&lock);
    removeFiles();
    xSemaphoreGive(fileMutex);
}

void reset() {
    if (!fileMutex) return;
    xSemaphoreTake(fileMutex, portMAX_DELAY);
    if (on) {
        portENTER_CRITICAL(&lock);
        clear();
        portEXIT_CRITICAL(&lock);
        save();
    }
    xSemaphoreGive(fileMutex);
}

void keyDown(uint8_t layout, uint8_t position, uint8_t keyStroke,
             const String &label) {
    if (keyStroke == 0) return;
    char name[kLabelSize];
    toLabel(label, name);
    portENTER_CRITICAL(&lock);
    bool modifier = isModifier(keyStroke);
    if (on && millis() - lastUp[keyStroke] >= kDebounceMs) {
        record(layout, position, modifier ? 0 : heldMods, keyStroke, KIND_KEY,
               name);
    }
    if (modifier) heldMods |= 1 << (keyStroke - 128);
    portEXIT_CRITICAL(&lock);
}

void keyUp(uint8_t keyStroke) {
    if (keyStroke == 0) return;
    portENTER_CRITICAL(&lock);
    if (isModifier(keyStroke)) heldMods &= ~(1 << (keyStroke - 128));
    lastUp[keyStroke] = millis();
    portEXIT_CRITICAL(&lock);
}

void turn(uint8_t layout, uint8_t keyStroke, const String &label) {
    if (keyStroke == 0) return;
    char name[kLabelSize];
    toLabel(label, name);
    portENTER_CRITICAL(&lock);
    if (on) record(layout, kNoPosition, heldMods, keyStroke, KIND_TURN, name);
    portEXIT_CRITICAL(&lock);
}

void macro(uint8_t layout, uint8_t position, uint8_t macroIndex) {
    portENTER_CRITICAL(&lock);
    // Named from the config's macro list in toJson().
    if (on) record(layout, position, 0, macroIndex, KIND_MACRO, "");
    portEXIT_CRITICAL(&lock);
}

void flush() {
    if (!fileMutex) return;
    xSemaphoreTake(fileMutex, portMAX_DELAY);
    if (on && dirty) save();
    xSemaphoreGive(fileMutex);
}

void flushIfDue() {
    if (on && dirty && millis() - lastFlush >= kFlushIntervalMs) flush();
}

String toJson() {
    static Entry snapshot[kCapacity];
    portENTER_CRITICAL(&lock);
    bool isOn = on;
    size_t count = entryCount;
    uint32_t over = overflow;
    uint32_t id = runId;
    memcpy(snapshot, entries, count * sizeof(Entry));
    portEXIT_CRITICAL(&lock);

    // Each entry is a compact [layout, position, mods, code, kind, count,
    // label] array: its 7 values plus its own slot in the outer array. Strings
    // are stored by pointer: the snapshot outlives serializeJson() below.
    DynamicJsonDocument out(4096 + count * JSON_ARRAY_SIZE(8));
    out["version"] = kFormatVersion;
    out["enabled"] = isOn;
    if (isOn) {
        out["id"] = id;
        out["overflow"] = over;

        JsonDocument &config = configStore.doc();
        JsonArray layouts = out.createNestedArray("layouts");
        for (JsonVariantConst layout :
             config["keyConfig"].as<JsonArrayConst>()) {
            layouts.add(layout["title"].as<const char *>());
        }
        JsonArray macros = out.createNestedArray("macros");
        for (JsonVariantConst m : config["macros"].as<JsonArrayConst>()) {
            macros.add(m["name"].as<const char *>());
        }

        JsonArray rows = out.createNestedArray("entries");
        for (size_t i = 0; i < count; i++) {
            const Entry &e = snapshot[i];
            JsonArray row = rows.createNestedArray();
            row.add(e.layout);
            if (e.position == kNoPosition) {
                row.add(nullptr);
            } else {
                row.add(e.position);
            }
            row.add(e.mods);
            row.add(e.code);
            row.add(kKindNames[e.kind]);
            row.add(e.count);
            row.add((const char *)e.label);
        }
    }

    String json;
    serializeJson(out, json);
    return json;
}

}  // namespace KeyStats
