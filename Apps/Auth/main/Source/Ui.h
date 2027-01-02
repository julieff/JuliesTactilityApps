// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "App.h"

namespace auth {

/** Builds the current page in a new window. Call it with the LVGL lock held. */
void createWidgets(lv_obj_t* parent, App* app);

/** Rebuilds the window with the given page. Call it with the LVGL lock held. */
void showPage(App* app, Page page);

}
