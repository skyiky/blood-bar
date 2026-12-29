// Shared by the C helpers.
#pragma once
#ifndef UNICODE
#define UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2ipdef.h>
#include <windows.h>
#include <stdint.h>

#define TEXT_CAP 1024

typedef struct { uint8_t *px; int w, h; } Pixels; // premultiplied BGRA, top row first

void wide(const uint8_t *s, size_t n, wchar_t out[TEXT_CAP]);
uint64_t narrow(const wchar_t *w, uint8_t *out, size_t cap);
bool exe_of(HWND h, wchar_t out[TEXT_CAP]);
#define ASK_PROMPT 0u
#define ASK_APP (1u << 16) // plus its place in the low byte, and what was held in the next
void ask_bar(uint32_t what);
void tell_lookup(void);
void bar_volume(int32_t level, int32_t delta, uint32_t mute);
void show_taskbar(void);
void put_quiet_back(void);
void bar_notes_stop(void);
struct IShellItem;
Pixels item_pixels(struct IShellItem *item);
Pixels icon_pixels(HICON icon);
void fit(Pixels p, int size, uint8_t *out);
