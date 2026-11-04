// Main menu: a top-level screen of categories, each drilling into its own list of apps.
// Both screens share the same look: rows on the left, the highlighted item's detail on the right.
#pragma once
#include "app.h"

struct MenuCategory {
    const char *name;         // row label and, once opened, the screen title
    const char *tagline;      // one line under the name in the detail panel
    const char *desc;         // a few lines, same style as App::desc
    const int  *appIndices;   // indices into the `apps` array passed to menuBuild
    int         appCount;
};

void menuBuild(const App *apps, int appCount, const MenuCategory *cats, int catCount);
void menuShow();   // loads the menu screen at whatever level/selection it was last left on
// Shows a short recolour-markup note on the detail panel (e.g. unread messages, or MeshCore not listening); an empty
// string clears it. Cheap to call every second.
void menuSetNote(const char *recolorText);
// Call every pass of loop() while the menu is showing. gps is a short status such as "FIX".
// Returns the index (into `apps`) of the app to open, or -1.
// battPct is the battery charge in percent (-1 = unknown); charging adds a '+'.
int  menuLoop(char key, int wheel, bool press, const char *gps, bool sdOk, int battPct = -1, bool charging = false);
