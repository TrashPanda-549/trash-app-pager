// A function of the device. Register one in the APPS table at the bottom of main.cpp and it shows up
// on the main menu. Backspace steps back one page at a time: it calls back() first, and only returns
// to the main menu (calling leave()) once back() reports there's no page left to step out of.
#pragma once
#include <Arduino.h>

struct App {
    const char *name;      // menu title in capitals, up to about 14 characters
    const char *tagline;   // one line under the title on the detail panel
    const char *desc;      // a few lines of description (wraps in a 206 px column)
    void (*enter)();       // load your screen and start
    void (*leave)();       // stop and release things; the menu comes back afterwards
    // Called every pass of loop() while the app is active:
    //   key   - the key pressed this pass, or 0
    //   wheel - scroll wheel clicks since the last pass (positive = clockwise)
    //   press - true on the pass the wheel button was pressed
    void (*loop)(char key, int wheel, bool press);
    // Called when Backspace is pressed. If your app has sub-pages (a detail view, a locked-on
    // target), step back one and return true. Return false once you're at the app's own top page,
    // so the menu takes over. An app with only one page can just return false always.
    bool (*back)();
};
