/*
 * Clean-room LV2 MIDI C ABI header (ISC License).
 */
#ifndef LV2_MIDI_H_INCLUDED
#define LV2_MIDI_H_INCLUDED

#define LV2_MIDI_URI    "http://lv2plug.in/ns/ext/midi"
#define LV2_MIDI_PREFIX LV2_MIDI_URI "#"

#define LV2_MIDI__MidiEvent LV2_MIDI_PREFIX "MidiEvent"

typedef enum LV2_MIDI_Message_Type {
    LV2_MIDI_MSG_INVALID        = 0,
    LV2_MIDI_MSG_NOTE_OFF       = 0x80,
    LV2_MIDI_MSG_NOTE_ON        = 0x90,
    LV2_MIDI_MSG_NOTE_PRESSURE  = 0xA0,
    LV2_MIDI_MSG_CONTROLLER     = 0xB0,
    LV2_MIDI_MSG_PGM_CHANGE     = 0xC0,
    LV2_MIDI_MSG_CHANNEL_PRESSURE = 0xD0,
    LV2_MIDI_MSG_BENDER         = 0xE0,
    LV2_MIDI_MSG_SYSTEM_EXCLUSIVE = 0xF0
} LV2_MIDI_Message_Type;

#endif /* LV2_MIDI_H_INCLUDED */
