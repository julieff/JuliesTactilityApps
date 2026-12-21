// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "App.h"

namespace auth {

/** Window manager callbacks. The user data is the App. */
void createWidgets(lv_obj_t* parent, void* userData);
void destroyWidgets(void* userData);

/** Rebuilds the window with the given page. Call it with the LVGL lock held. */
void showPage(App* app, Page page);

}
