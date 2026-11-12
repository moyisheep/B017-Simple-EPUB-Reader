#pragma once

#include "WindowBase.h"

LRESULT ViewWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

void redraw_func(const litehtml::position& redraw_boxes);

void register_view_class();
