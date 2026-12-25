#pragma once

#include <stdint.h>

namespace blekbd {
namespace internal {

inline const char* addrTypeStr(uint8_t type) {
    switch (type) {
        case 0:  return "PUBLIC";
        case 1:  return "RANDOM";
        case 2:  return "PUBLIC_ID";
        case 3:  return "RANDOM_ID";
        default: return "UNKNOWN";
    }
}

inline const char* reportTypeStr(int repType) {
    switch (repType) {
        case 1:  return "Input";
        case 2:  return "Output";
        case 3:  return "Feature";
        default: return "Unknown";
    }
}

inline const char* disconnectReasonStr(int reason) {
    // NimBLE host HCI errors are typically 0x200 + HCI error code
    int hci = (reason >= 0x200 && reason < 0x300) ? (reason & 0xFF) : reason;
    switch (hci) {
        case 0x05: return "Auth Failure";
        case 0x08: return "Connection Timeout";
        case 0x13: return "Remote User Terminated";
        case 0x14: return "Remote Low Resources";
        case 0x15: return "Remote Power Off";
        case 0x16: return "Local Host Terminated";
        case 0x1A: return "Unsupported Remote Feature";
        case 0x3B: return "Unacceptable Conn Params";
        case 0x3D: return "MIC Failure (Bad Key)";
        case 0x3E: return "Conn Failed to Establish";
        default:   return (reason == 14) ? "Host Timeout" : "Other";
    }
}

} // namespace internal
} // namespace blekbd
