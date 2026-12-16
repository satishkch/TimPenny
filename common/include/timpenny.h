// TimPenny — shared naming. This is the ONLY place the product name lives.
// Firmware strings, USB descriptors, ESP-NOW device names and UI text must
// use these macros, so a rename is a one-line change.
#pragma once

#define PROJECT_NAME     "TimPenny"
#define PROJECT_TAGLINE  "Poor Dad's Drums"

#define STICK_NAME_L     "Tim"      // left mallet
#define STICK_NAME_R     "Penny"    // right mallet
#define HUB_NAME         "Hub"

#define DEVICE_NAME_STICK_L  PROJECT_NAME " " STICK_NAME_L
#define DEVICE_NAME_STICK_R  PROJECT_NAME " " STICK_NAME_R
#define DEVICE_NAME_HUB      PROJECT_NAME " " HUB_NAME

#define TP_STICK_ID_L  0
#define TP_STICK_ID_R  1

#define TP_FW_VERSION  "0.4.0"

// Drum set: set on the Hub, sent to both sticks in its beacon. Index = drum
// index, left to right. Default: two drums, G2 and C3 (then D3, E3).
#define TP_MAX_DRUMS            4
#define TP_MIN_DRUMS            2
#define TP_DEFAULT_N_DRUMS      2
#define TP_DEFAULT_DRUM_NOTES   {43, 48, 50, 52}
#define TP_NOTE_MIN             24      // C1
#define TP_NOTE_MAX             96      // C7
// Drum colours (RGB) on both screens: red, blue, green, yellow.
#define TP_DRUM_COLORS          {0xE0533D, 0x3D8BE0, 0x4CC27A, 0xD9B43A}

// General MIDI program 48 "Timpani" is sent as Program Change value 47.
#define TP_GM_PROGRAM_TIMPANI   47
#define TP_DEFAULT_MIDI_CHANNEL 1      // 1-16 as shown to users
