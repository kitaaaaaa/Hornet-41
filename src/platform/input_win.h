#ifndef INPUT_WIN_H
#define INPUT_WIN_H
#include <windows.h>

void input_init(void);
void input_update(HWND window);   /* once per frame; reads keys only while the window has focus */

enum { NAV_UP = 1, NAV_DOWN = 2, NAV_LEFT = 4, NAV_RIGHT = 8, NAV_OK = 16, NAV_BACK = 32, NAV_MENU = 64 };
unsigned input_nav(HWND window);   /* settings menu buttons held: F1 or pad Back+Start = NAV_MENU */

#endif
