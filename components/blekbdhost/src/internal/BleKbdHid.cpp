#include "BleKbdHid.h"

namespace {

// US layout HID Usage ID (0x04 - 0x38) -> ASCII lookup tables
const char KEYMAP_NORMAL[] = {
    0, 0, 0, 0,
    'a','b','c','d','e','f','g','h','i','j','k','l','m',
    'n','o','p','q','r','s','t','u','v','w','x','y','z',
    '1','2','3','4','5','6','7','8','9','0',
    '\n', 0x1B, '\b', '\t', ' ', '-', '=', '[', ']', '\\',
    '#', ';', '\'', '`', ',', '.', '/'
};

const char KEYMAP_SHIFT[] = {
    0, 0, 0, 0,
    'A','B','C','D','E','F','G','H','I','J','K','L','M',
    'N','O','P','Q','R','S','T','U','V','W','X','Y','Z',
    '!','@','#','$','%','^','&','*','(',')',
    '\n', 0x1B, '\b', '\t', ' ', '_', '+', '{', '}', '|',
    '~', ':', '"', '~', '<', '>', '?'
};

// JIS layout HID Usage ID (0x04 - 0x38) -> ASCII lookup tables
const char JIS_KEYMAP_NORMAL[] = {
    0, 0, 0, 0,
    'a','b','c','d','e','f','g','h','i','j','k','l','m',
    'n','o','p','q','r','s','t','u','v','w','x','y','z',
    '1','2','3','4','5','6','7','8','9','0',
    '\n', 0x1B, '\b', '\t', ' ', '-', '^', '@', '[', ']',
    ']', ';', ':', 0, ',', '.', '/'
};

const char JIS_KEYMAP_SHIFT[] = {
    0, 0, 0, 0,
    'A','B','C','D','E','F','G','H','I','J','K','L','M',
    'N','O','P','Q','R','S','T','U','V','W','X','Y','Z',
    '!','"','#','$','%','&','\'','(',')', 0,
    '\n', 0x1B, '\b', '\t', ' ', '=', '~', '`', '{', '}',
    '}', '+', '*', 0, '<', '>', '?'
};

} // namespace

namespace blekbd {
namespace internal {

using KeyEvent   = BleKbdHost::KeyEvent;
using SpecialKey = BleKbdHost::SpecialKey;
using Layout     = BleKbdHost::Layout;

ConsumerBitmapInfo parseConsumerBitmapFromReportMap(const uint8_t* data, size_t len) {
    ConsumerBitmapInfo out;
    if (!data || len == 0) return out;

    uint32_t usagePage = 0;
    uint32_t reportSize = 0;
    uint32_t reportCount = 0;
    int currentReportId = 0;
    uint32_t currentBitOffset = 0;
    uint32_t bitmapTotalBits = 0;

    uint16_t localUsages[32] = {0};
    size_t localUsageCount = 0;
    uint32_t usageMin = 0;
    uint32_t usageMax = 0;
    bool hasUsageRange = false;

    auto clearLocal = [&]() {
        localUsageCount = 0;
        usageMin = 0;
        usageMax = 0;
        hasUsageRange = false;
    };

    size_t i = 0;
    while (i < len) {
        uint8_t b = data[i];
        if (b == 0xFE) {
            if (i + 1 >= len) break;
            size_t dataLen = data[i + 1];
            i += 3 + dataLen;
            continue;
        }

        uint8_t sizeCode = b & 0x03;
        size_t itemLen = (sizeCode == 3) ? 4 : sizeCode;
        if (i + 1 + itemLen > len) break;

        uint32_t uval = 0;
        for (size_t k = 0; k < itemLen; k++) {
            uval |= static_cast<uint32_t>(data[i + 1 + k]) << (8 * k);
        }

        switch (b & 0xFC) {
            // Global items
            case 0x04: // Usage Page
                usagePage = uval;
                break;
            case 0x74: // Report Size
                reportSize = uval;
                break;
            case 0x84: // Report ID
                if (static_cast<int>(uval) != currentReportId) {
                    currentReportId = static_cast<int>(uval);
                    currentBitOffset = 0;
                }
                break;
            case 0x94: // Report Count
                reportCount = uval;
                break;

            // Local items
            case 0x08: // Usage
                if (localUsageCount < 32) {
                    localUsages[localUsageCount++] = static_cast<uint16_t>(uval & 0xFFFF);
                }
                break;
            case 0x18: // Usage Minimum
                usageMin = uval & 0xFFFF;
                hasUsageRange = true;
                break;
            case 0x28: // Usage Maximum
                usageMax = uval & 0xFFFF;
                hasUsageRange = true;
                break;

            // Main items
            case 0x80: { // Input
                bool isConst = (uval & 0x01) != 0;
                bool isVar   = (uval & 0x02) != 0;
                bool isRel   = (uval & 0x04) != 0;

                if (usagePage == 0x000C && !isConst && !isRel) {
                    if (isVar && reportSize == 1) {
                        if (out.reportId < 0) {
                            out.reportId = currentReportId;
                        }
                        if (currentReportId == out.reportId) {
                            for (uint32_t bit = 0; bit < reportCount; bit++) {
                                uint32_t dstBit = currentBitOffset + bit;
                                if (dstBit >= 32) break;
                                uint16_t u = 0;
                                if (localUsageCount > 0) {
                                    size_t idx = (bit < localUsageCount) ? bit : (localUsageCount - 1);
                                    u = localUsages[idx];
                                } else if (hasUsageRange) {
                                    uint32_t cand = usageMin + bit;
                                    u = static_cast<uint16_t>((cand <= usageMax) ? cand : usageMax);
                                }
                                out.usages[dstBit] = u;
                                if (dstBit + 1 > out.usageCount) {
                                    out.usageCount = dstBit + 1;
                                }
                            }
                        }
                    } else if (!isVar && reportSize >= 8) {
                        out.hasArrayConsumer = true;
                    }
                }

                currentBitOffset += reportCount * reportSize;
                if (out.reportId >= 0 && currentReportId == out.reportId) {
                    bitmapTotalBits = currentBitOffset;
                }
                clearLocal();
                break;
            }
            case 0x90: // Output
            case 0xB0: // Feature
            case 0xA0: // Collection
            case 0xC0: // End Collection
                clearLocal();
                break;
        }

        i += 1 + itemLen;
    }

    if (out.reportId >= 0 && bitmapTotalBits > 0) {
        out.byteLen = (bitmapTotalBits + 7) / 8;
    }
    return out;
}

KeyEvent decodeConsumer(uint16_t usage) {
    KeyEvent ev{0, 0, 0, SpecialKey::None, usage, true};
    switch (usage) {
        case 0x0030: ev.special = SpecialKey::Power;            break;
        case 0x006F: ev.special = SpecialKey::BrightnessUp;     break;
        case 0x0070: ev.special = SpecialKey::BrightnessDown;   break;
        case 0x00B5: ev.special = SpecialKey::MediaNext;        break;
        case 0x00B6: ev.special = SpecialKey::MediaPrev;        break;
        case 0x00B7: ev.special = SpecialKey::MediaStop;        break;
        case 0x00CD: ev.special = SpecialKey::MediaPlayPause;   break;
        case 0x00E2: ev.special = SpecialKey::VolumeMute;       break;
        case 0x00E9: ev.special = SpecialKey::VolumeUp;         break;
        case 0x00EA: ev.special = SpecialKey::VolumeDown;       break;
        case 0x0192: ev.special = SpecialKey::Calculator;       break;
        case 0x0221: ev.special = SpecialKey::AcSearch;         break;
        case 0x0223: ev.special = SpecialKey::AcHome;           break;
        case 0x0224: ev.special = SpecialKey::AcBack;           break;
        case 0x0225: ev.special = SpecialKey::AcForward;        break;
        case 0x029F: ev.special = SpecialKey::AcShowAllWindows; break;
    }
    return ev;
}

KeyEvent makeConsumerRelease(uint16_t usage) {
    KeyEvent ev = decodeConsumer(usage);
    ev.pressed = false;
    ev.ascii = 0;
    return ev;
}

KeyEvent decodeKey(uint8_t modifier, uint8_t keycode, Layout curLayout, bool isNumLock) {
    KeyEvent ev{0, keycode, modifier, SpecialKey::None, 0, true};

    switch (keycode) {
        case 0x28: ev.special = SpecialKey::Enter;       ev.ascii = '\n'; return ev;
        case 0x29: ev.special = SpecialKey::Escape;                       return ev;
        case 0x2A: ev.special = SpecialKey::Backspace;   ev.ascii = '\b'; return ev;
        case 0x2B: ev.special = SpecialKey::Tab;         ev.ascii = '\t'; return ev;
        case 0x39: ev.special = SpecialKey::CapsLock;                     return ev;
        case 0x3A: ev.special = SpecialKey::F1;                           return ev;
        case 0x3B: ev.special = SpecialKey::F2;                           return ev;
        case 0x3C: ev.special = SpecialKey::F3;                           return ev;
        case 0x3D: ev.special = SpecialKey::F4;                           return ev;
        case 0x3E: ev.special = SpecialKey::F5;                           return ev;
        case 0x3F: ev.special = SpecialKey::F6;                           return ev;
        case 0x40: ev.special = SpecialKey::F7;                           return ev;
        case 0x41: ev.special = SpecialKey::F8;                           return ev;
        case 0x42: ev.special = SpecialKey::F9;                           return ev;
        case 0x43: ev.special = SpecialKey::F10;                          return ev;
        case 0x44: ev.special = SpecialKey::F11;                          return ev;
        case 0x45: ev.special = SpecialKey::F12;                          return ev;
        case 0x46: ev.special = SpecialKey::PrintScreen;                  return ev;
        case 0x47: ev.special = SpecialKey::ScrollLock;                   return ev;
        case 0x48: ev.special = SpecialKey::Pause;                        return ev;
        case 0x49: ev.special = SpecialKey::Insert;                       return ev;
        case 0x4A: ev.special = SpecialKey::Home;                         return ev;
        case 0x4B: ev.special = SpecialKey::PageUp;                       return ev;
        case 0x4C: ev.special = SpecialKey::Delete;                       return ev;
        case 0x4D: ev.special = SpecialKey::End;                          return ev;
        case 0x4E: ev.special = SpecialKey::PageDown;                     return ev;
        case 0x4F: ev.special = SpecialKey::Right;                        return ev;
        case 0x50: ev.special = SpecialKey::Left;                         return ev;
        case 0x51: ev.special = SpecialKey::Down;                         return ev;
        case 0x52: ev.special = SpecialKey::Up;                           return ev;
        // Keypad (0x53..0x63, 0x67)
        case 0x53: ev.special = SpecialKey::NumLock;                      return ev;
        case 0x54: ev.ascii = '/';                                        return ev;
        case 0x55: ev.ascii = '*';                                        return ev;
        case 0x56: ev.ascii = '-';                                        return ev;
        case 0x57: ev.ascii = '+';                                        return ev;
        case 0x58: ev.special = SpecialKey::Enter;       ev.ascii = '\n'; return ev;
        case 0x59: if (isNumLock) ev.ascii = '1'; else ev.special = SpecialKey::End;      return ev;
        case 0x5A: if (isNumLock) ev.ascii = '2'; else ev.special = SpecialKey::Down;     return ev;
        case 0x5B: if (isNumLock) ev.ascii = '3'; else ev.special = SpecialKey::PageDown; return ev;
        case 0x5C: if (isNumLock) ev.ascii = '4'; else ev.special = SpecialKey::Left;     return ev;
        case 0x5D: if (isNumLock) ev.ascii = '5';                                         return ev;
        case 0x5E: if (isNumLock) ev.ascii = '6'; else ev.special = SpecialKey::Right;    return ev;
        case 0x5F: if (isNumLock) ev.ascii = '7'; else ev.special = SpecialKey::Home;     return ev;
        case 0x60: if (isNumLock) ev.ascii = '8'; else ev.special = SpecialKey::Up;       return ev;
        case 0x61: if (isNumLock) ev.ascii = '9'; else ev.special = SpecialKey::PageUp;   return ev;
        case 0x62: if (isNumLock) ev.ascii = '0'; else ev.special = SpecialKey::Insert;   return ev;
        case 0x63: if (isNumLock) ev.ascii = '.'; else ev.special = SpecialKey::Delete;   return ev;
        case 0x67: ev.ascii = '=';                                        return ev;
        // Japanese / IME keys
        case 0x88: ev.special = SpecialKey::KatakanaHiragana;             return ev;
        case 0x8A: ev.special = SpecialKey::Henkan;                       return ev;
        case 0x8B: ev.special = SpecialKey::Muhenkan;                     return ev;
        case 0x90: ev.special = SpecialKey::Kana;                         return ev;
        case 0x91: ev.special = SpecialKey::Eisu;                         return ev;
    }

    bool shift = (modifier & 0x22) != 0;

    if (curLayout == Layout::JIS) {
        if (keycode == 0x35) {
            ev.special = SpecialKey::HankakuZenkaku;
            return ev;
        }
        // JIS-specific keys: International1 (0x87 = Ro), International3 (0x89 = Yen)
        if (keycode == 0x87) {
            ev.ascii = shift ? '_' : '\\';
            return ev;
        }
        if (keycode == 0x89) {
            ev.ascii = shift ? '|' : '\\';
            return ev;
        }
        if (keycode < sizeof(JIS_KEYMAP_NORMAL)) {
            ev.ascii = shift ? JIS_KEYMAP_SHIFT[keycode] : JIS_KEYMAP_NORMAL[keycode];
        }
        return ev;
    }

    if (keycode < sizeof(KEYMAP_NORMAL)) {
        ev.ascii = shift ? KEYMAP_SHIFT[keycode] : KEYMAP_NORMAL[keycode];
    }
    return ev;
}

KeyEvent makeKeyRelease(uint8_t modifier, uint8_t keycode, Layout curLayout, bool isNumLock) {
    KeyEvent ev = decodeKey(modifier, keycode, curLayout, isNumLock);
    ev.pressed = false;
    ev.ascii = 0;
    return ev;
}

} // namespace internal
} // namespace blekbd
