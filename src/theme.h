#pragma once

// Palette and metrics. Everything below is in DIP (96 dpi base); Direct2D
// scales to the real DPI, so sizes stay constant across monitors.

#include <d2d1.h>

namespace th {

inline constexpr D2D1_COLOR_F col(unsigned hex, float a = 1.0f) {
    return D2D1_COLOR_F{
        ((hex >> 16) & 0xFF) / 255.0f,
        ((hex >> 8) & 0xFF) / 255.0f,
        (hex & 0xFF) / 255.0f,
        a,
    };
}

constexpr unsigned BG_HEX = 0x0F0C1B;
constexpr unsigned SURFACE_HEX = 0x171227;
constexpr unsigned SURFACE2_HEX = 0x1F1836;
constexpr unsigned SURFACE3_HEX = 0x251D40;
constexpr unsigned BORDER_HEX = 0x2D2450;
constexpr unsigned TEXT_HEX = 0xEDEAF7;
constexpr unsigned MUTED_HEX = 0x9A91B8;
constexpr unsigned ACCENT_HEX = 0x8B5CF6;
constexpr unsigned ACCENT_SOFT_HEX = 0xA78BFA;
constexpr unsigned INFO_HEX = 0x22D3EE;
constexpr unsigned OK_HEX = 0x34D399;
constexpr unsigned WARN_HEX = 0xF59E0B;
constexpr unsigned DANGER_HEX = 0xF87171;

inline constexpr float HEADER_H = 86.0f;
inline constexpr float FOOTER_H = 32.0f;
inline constexpr float MARGIN = 20.0f;
inline constexpr float LIST_W = 420.0f;
inline constexpr float GAP = 16.0f;
inline constexpr float CARD_H = 96.0f;
inline constexpr float CARD_GAP = 10.0f;
inline constexpr float RADIUS = 14.0f;
inline constexpr float PAD = 24.0f;

}  // namespace th
