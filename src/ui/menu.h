/* In-game settings menu (F1 / pad Back+Start): the test menu's game assignments and the port's own options,
 * drawn over the paused game. */
#ifndef MENU_H
#define MENU_H
#include <windows.h>

void menu_init(const char *port_ini);    /* loads the port options */
/* the picture shape and internal resolution: the saved ones, or --aspect / --res when given (in and out) */
void menu_video(float *aspect, int *res, int aspect_given, int res_given);
/* Call once a frame after the game's input: when F1 / Back+Start is pressed, runs the menu until it is
 * closed (the game is paused meanwhile); redraw() shows the last game frame, the menu is drawn on top. */
void menu_poll(HWND hwnd, HDC dc, void (*redraw)(int win_w, int win_h));

#endif
