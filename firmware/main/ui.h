#pragma once

/*
 * Local UI: status LED, button, touch and screens (whatever the board has).
 * Menus are generated from the settings registry; edits go through
 * settings_commit like every other connector.
 */
void ui_start(void);

/* Make the node easy to spot: LED blinks white, the screen flashes. */
void ui_identify(int seconds);

/* Short message on the screen (no-op without one). */
void ui_toast(const char *msg);
