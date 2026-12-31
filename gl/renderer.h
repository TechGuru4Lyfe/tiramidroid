// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdint.h>
#include <vector>

struct ANativeWindow;

/** Starts listening on a Unix socket for the engine's graphics pipes. False: this phone's driver cannot do it. */
bool tira_start(const char* socketPath, int w, int h, int dpi, int fps);
/** Where to show the guest's screen, or nullptr. Returns once the old window is no longer in use. */
void tira_window(ANativeWindow* w);
uint32_t tira_frames();
void tira_stop();
/** The picture on the guest's screen, for tests and screenshots. */
bool tira_snapshot(std::vector<uint8_t>& rgba, int& w, int& h);
