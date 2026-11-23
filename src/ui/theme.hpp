#pragma once

#include <d2d1.h>

#include "ui/terminal.hpp"

namespace ui {

inline D2D1_COLOR_F rgb(unsigned r, unsigned g, unsigned b, float a = 1.0f) {
    return D2D1::ColorF(static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f,
                        static_cast<float>(b) / 255.0f, a);
}

struct Theme {
    bool dark = false;
    D2D1_COLOR_F bg = rgb(247, 248, 250);
    D2D1_COLOR_F surface = rgb(255, 255, 255);
    D2D1_COLOR_F surfaceAlt = rgb(249, 250, 252);
    D2D1_COLOR_F input = rgb(245, 247, 250);
    D2D1_COLOR_F border = rgb(226, 230, 237);
    D2D1_COLOR_F borderStrong = rgb(210, 216, 226);
    D2D1_COLOR_F text = rgb(28, 32, 40);
    D2D1_COLOR_F subtext = rgb(132, 140, 154);
    D2D1_COLOR_F faint = rgb(168, 176, 190);
    D2D1_COLOR_F accent = rgb(45, 120, 245);
    D2D1_COLOR_F accentHover = rgb(66, 138, 255);
    D2D1_COLOR_F accentSoft = rgb(232, 240, 254);
    D2D1_COLOR_F onAccent = rgb(255, 255, 255);
    D2D1_COLOR_F hover = rgb(240, 244, 251);
    D2D1_COLOR_F danger = rgb(226, 74, 74);
    D2D1_COLOR_F dangerHover = rgb(236, 92, 92);
    D2D1_COLOR_F dangerSoft = rgb(253, 236, 236);
    D2D1_COLOR_F dangerBorder = rgb(246, 200, 200);
    D2D1_COLOR_F success = rgb(28, 168, 98);
    D2D1_COLOR_F warning = rgb(230, 160, 40);
    D2D1_COLOR_F overlay = D2D1::ColorF(0.05f, 0.07f, 0.10f, 0.34f);
    D2D1_COLOR_F toast = D2D1::ColorF(0.10f, 0.12f, 0.16f, 0.95f);
    D2D1_COLOR_F codeBg = rgb(246, 248, 252);
    D2D1_COLOR_F codeBorder = rgb(226, 230, 237);
    D2D1_COLOR_F codeKeyword = rgb(0, 82, 191);
    D2D1_COLOR_F codeString = rgb(166, 51, 26);
    D2D1_COLOR_F codeComment = rgb(0, 128, 0);
    D2D1_COLOR_F codeNumber = rgb(26, 128, 89);
    D2D1_COLOR_F link = rgb(45, 120, 245);
    D2D1_COLOR_F linkVisited = rgb(186, 82, 44);
    D2D1_COLOR_F focusRing = rgb(255, 255, 255);
    D2D1_COLOR_F windowCloseHover = rgb(232, 17, 35);
    D2D1_COLOR_F windowCloseText = rgb(255, 255, 255);
    TerminalPalette terminal{};
};

}  // namespace ui
