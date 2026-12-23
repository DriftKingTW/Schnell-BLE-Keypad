#pragma once

#include <Arduino.h>

// Key usage statistics, off until the user turns them on.
//
// Counts how often each shortcut reached the host, per layout: a key code
// together with the modifiers held at that moment (so Cmd+Z and Z are separate
// entries), macro triggers and encoder turns. Only totals are kept: no order,
// no times, and not what a macro types. They never leave the keypad except as
// the answer to a serial command, so over the USB cable.
//
// Counts live in RAM and are saved to SPIFFS at most every few minutes, and
// before deep sleep or a software restart, so flash wear stays low. The saved
// file is also what turns the statistics on: without it nothing is counted.
// Updating the firmware from the web replaces SPIFFS, which turns them off.
//
// Thread-safe: the matrix scan, the encoder tasks and the serial handler call
// in from different tasks.
namespace KeyStats {

// Position of a key that is not in the matrix.
const uint8_t kNoPosition = 255;

// Load saved counts, if any. Call once SPIFFS is mounted.
void begin();

bool enabled();
// Start counting from zero. Returns false if that could not be saved. Does
// nothing if already on.
bool enable();
// Stop counting and delete all counts, in RAM and on SPIFFS.
void disable();
// Delete all counts but keep counting. The counts get a new id, so that a
// reader does not take them for the old ones.
void reset();

// A key reached the host, at `position` in the matrix (row * COLS + column).
// Code 0 (unbound, FN) is ignored. Labels longer than 15 bytes are cut.
void keyDown(uint8_t layout, uint8_t position, uint8_t keyStroke,
             const String &label);
void keyUp(uint8_t keyStroke);
// An encoder moved by one detent.
void turn(uint8_t layout, uint8_t keyStroke, const String &label);
// A macro was triggered.
void macro(uint8_t layout, uint8_t position, uint8_t macroIndex);

// Save if anything changed and the interval has passed.
void flushIfDue();
// Save now if anything changed.
void flush();

// Counts as JSON, with layout titles and macro names from the key config.
String toJson();

}  // namespace KeyStats
