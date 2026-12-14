#include "gfx/gfx_keys.h"

#include <stddef.h>

/* PC keyboard codes: scan code set 1, which Linux's evdev codes follow for
   the main block. Keys are named by where they are, not by what the layout
   prints on them, as the browser's KeyboardEvent.code does. */
static const char *const BASE[0x59] = {
    [0x01] = "escape", [0x02] = "1", [0x03] = "2", [0x04] = "3", [0x05] = "4",
    [0x06] = "5", [0x07] = "6", [0x08] = "7", [0x09] = "8", [0x0A] = "9", [0x0B] = "0",
    [0x0C] = "-", [0x0D] = "=", [0x0E] = "backspace", [0x0F] = "tab",
    [0x10] = "q", [0x11] = "w", [0x12] = "e", [0x13] = "r", [0x14] = "t", [0x15] = "y",
    [0x16] = "u", [0x17] = "i", [0x18] = "o", [0x19] = "p", [0x1A] = "[", [0x1B] = "]",
    [0x1C] = "enter", [0x1D] = "ctrl",
    [0x1E] = "a", [0x1F] = "s", [0x20] = "d", [0x21] = "f", [0x22] = "g", [0x23] = "h",
    [0x24] = "j", [0x25] = "k", [0x26] = "l", [0x27] = ";", [0x28] = "'", [0x29] = "`",
    [0x2A] = "shift", [0x2B] = "\\",
    [0x2C] = "z", [0x2D] = "x", [0x2E] = "c", [0x2F] = "v", [0x30] = "b", [0x31] = "n",
    [0x32] = "m", [0x33] = ",", [0x34] = ".", [0x35] = "/", [0x36] = "shift",
    [0x38] = "alt", [0x39] = "space", [0x3A] = "capslock",
    [0x3B] = "f1", [0x3C] = "f2", [0x3D] = "f3", [0x3E] = "f4", [0x3F] = "f5",
    [0x40] = "f6", [0x41] = "f7", [0x42] = "f8", [0x43] = "f9", [0x44] = "f10",
    /* the number pad: its digits are the digits */
    [0x47] = "7", [0x48] = "8", [0x49] = "9", [0x4B] = "4", [0x4C] = "5", [0x4D] = "6",
    [0x4F] = "1", [0x50] = "2", [0x51] = "3", [0x52] = "0",
    [0x57] = "f11", [0x58] = "f12",
};

const char *gfx_key_pc(unsigned code, int extended) {
    if (extended) {
        switch (code) {
        case 0x1C: return "enter";
        case 0x1D: return "ctrl";
        case 0x35: return "/";
        case 0x38: return "alt";
        case 0x47: return "home";
        case 0x48: return "up";
        case 0x49: return "pageup";
        case 0x4B: return "left";
        case 0x4D: return "right";
        case 0x4F: return "end";
        case 0x50: return "down";
        case 0x51: return "pagedown";
        case 0x52: return "insert";
        case 0x53: return "delete";
        case 0x5B: case 0x5C: return "meta";
        }
        return NULL;
    }
    return code < 0x59 ? BASE[code] : NULL;
}

/* evdev gives the extended keys codes of their own past the main block */
const char *gfx_key_evdev(unsigned code) {
    switch (code) {
    case 96:  return "enter";      /* KEY_KPENTER */
    case 97:  return "ctrl";       /* KEY_RIGHTCTRL */
    case 98:  return "/";          /* KEY_KPSLASH */
    case 100: return "alt";        /* KEY_RIGHTALT */
    case 102: return "home";
    case 103: return "up";
    case 104: return "pageup";
    case 105: return "left";
    case 106: return "right";
    case 107: return "end";
    case 108: return "down";
    case 109: return "pagedown";
    case 110: return "insert";
    case 111: return "delete";
    case 125: case 126: return "meta";
    }
    return gfx_key_pc(code, 0);
}
