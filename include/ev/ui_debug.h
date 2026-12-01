#pragma once
#ifndef UI_DEBUG_H0D9E7E43C082A305F5275CFF7E1296F4
#define UI_DEBUG_H0D9E7E43C082A305F5275CFF7E1296F4

#include <windows.h>
#include <cstdint>

namespace ev::ui::debug {

std::uint16_t Start(HWND main_hwnd, std::uint16_t port);

void Stop();

bool IsRunning();

}

#endif UI_DEBUG_H0D9E7E43C082A305F5275CFF7E1296F4
