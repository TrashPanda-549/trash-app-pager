// The page the Evil Twin app's captive portal serves to any client that associates and opens a browser.
//
// This is deliberately a plain, honest notice: it states that the AP is an authorized security test,
// has no login or password form, and collects nothing. The app demonstrates that clients will auto-
// associate with a familiar-looking open SSID and that a captive portal can reach them - it is not a
// credential-phishing tool.
#pragma once

static const char PORTAL_PAGE[] =
    "<!doctype html><html><head><meta name=viewport content=\"width=device-width,initial-scale=1\">"
    "<title>Network Test</title><style>"
    "body{font-family:sans-serif;background:#111;color:#eee;margin:0;padding:2em;text-align:center}"
    "h1{color:#0cf}.b{background:#1a1a1a;border:1px solid #333;border-radius:12px;padding:1.5em;max-width:30em;margin:2em auto}"
    "</style></head><body><div class=b>"
    "<h1>Authorized Security Test</h1>"
    "<p>This access point is part of an authorized security test. It is <b>not</b> a real network, "
    "has no sign-in, and collects no information.</p>"
    "<p>If you did not expect this, simply disconnect.</p>"
    "</div></body></html>";
