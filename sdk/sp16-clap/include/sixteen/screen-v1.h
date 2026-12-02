/*
 * SPDX-License-Identifier: MIT
 *
 * org.sixteen.screen/1 — the plug-in's own body screen of PR #16 (hdslave), frozen. Hosts accept it beside
 * org.sixteen.screen/2 (sixteen/screen.h, the version new plug-ins use), so plug-ins built for version 1 keep working
 * without a rebuild; a plug-in that offers both is hosted through version 2.
 *
 * This is PR #16's EmbeddedScreenExt.h with its C names suffixed _V1 / _v1, so one translation unit can include it
 * next to sixteen/screen.h. The extension id, the struct layouts and every call are the original ones: a plug-in
 * built with the original header is binary compatible.
 *
 * A CLAP plug-in may return a pointer to `sixteen_plugin_screen_v1_t` from
 * `plugin->get_extension(plugin, SIXTEEN_EXT_SCREEN_V1)` to draw its own body canvas inside the host's standard screen
 * chrome (the status row on top, the context bar below it, and the 6-column knob strip at the bottom).
 *
 * Canvas geometry:
 *   - Fixed 780 x 285 physical pixels.
 *   - Pixel format: 32-bit little-endian 0xAARRGGBB (straight alpha, opaque = 0xFFRRGGBB).
 *   - All calls happen on the UI / message thread; never on the audio thread.
 *
 * Controls owned by the plug-in while its page is open:
 *   - Touchscreen down / move / up inside the 780 x 285 body canvas (0..779 x 0..284).
 *   - Main selector encoder turn & push.
 *   - The active 6-knob bank returned by `knobs(...)`: the host shows those 6 CLAP parameters in its 6-column knob
 *     strip and routes the encoder turns to them.
 *
 * Unlike version 2 there is no host extension and no dirty rectangles: while the page is open the host calls render
 * at its frame rate and the plug-in answers whether anything changed.
 */
#ifndef SIXTEEN_SCREEN_V1_H
#define SIXTEEN_SCREEN_V1_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define SIXTEEN_EXT_SCREEN_V1 "org.sixteen.screen/1"

#define SIXTEEN_SCREEN_V1_WIDTH 780
#define SIXTEEN_SCREEN_V1_HEIGHT 285
#define SIXTEEN_SCREEN_V1_KNOB_COUNT 6
#define SIXTEEN_SCREEN_V1_TAB_NAME_SIZE 24

/* Sentinel for an unbound / empty knob column in `knobs(...)` (matches CLAP_INVALID_ID). */
#define SIXTEEN_SCREEN_V1_INVALID_PARAM_ID ((uint32_t)0xFFFFFFFFu)

    enum sixteen_touch_phase_v1
    {
        SIXTEEN_TOUCH_V1_DOWN = 0,
        SIXTEEN_TOUCH_V1_MOVE = 1,
        SIXTEEN_TOUCH_V1_UP = 2
    };

    typedef struct sixteen_screen_surface_v1
    {
        uint32_t* pixels; /* 0xAARRGGBB, at least stride * height pixels */
        uint16_t width;   /* SIXTEEN_SCREEN_V1_WIDTH (780) */
        uint16_t height;  /* SIXTEEN_SCREEN_V1_HEIGHT (285) */
        uint16_t stride;  /* row stride in pixels (>= width) */
        uint32_t now_ms;  /* monotonic host UI time in milliseconds */
    } sixteen_screen_surface_v1_t;

    typedef struct sixteen_plugin_screen_v1
    {
        /* Optional lifecycle hooks when the plug-in page opens / closes on screen. May be NULL. */
        void (*on_open)(const void* clap_plugin);
        void (*on_close)(const void* clap_plugin);

        /*
         * Render the 780 x 285 body into `surface->pixels`.
         * Return true if any pixel changed (the host bumps its blit serial and redraws the body rect); return false if
         * the surface is unchanged since the last render (the host skips the texture upload and redraw). The host keeps
         * the surface pixels between calls while the page stays open. `force_full = true` requires the plug-in to paint
         * the complete surface.
         */
        bool (*render)(const void* clap_plugin, const sixteen_screen_surface_v1_t* surface, bool force_full);

        /* Touch input in body-local physical pixels (x in 0..779, y in 0..284). Return true if consumed / state
         * changed. May be NULL. */
        bool (*touch)(const void* clap_plugin, int32_t phase, int32_t x, int32_t y);

        /* Main selector rotary turn (`delta` detents, positive = clockwise) and push. Return true if consumed / state
         * changed. May be NULL. */
        bool (*selector_turn)(const void* clap_plugin, int32_t delta);
        bool (*selector_push)(const void* clap_plugin);

        /*
         * Report the 6 CLAP parameter IDs currently bound to hardware knobs 1..6 and the strip tab title
         * (NUL-terminated, max SIXTEEN_SCREEN_V1_TAB_NAME_SIZE bytes including NUL). Fill unused columns with
         * SIXTEEN_SCREEN_V1_INVALID_PARAM_ID. Return true to override the host's default 6-per-page CLAP parameter
         * pager. May be NULL.
         */
        bool (*knobs)(const void* clap_plugin, uint32_t out_param_ids[SIXTEEN_SCREEN_V1_KNOB_COUNT],
                      char out_tab[SIXTEEN_SCREEN_V1_TAB_NAME_SIZE]);
    } sixteen_plugin_screen_v1_t;

#ifdef __cplusplus
}
#endif

#endif /* SIXTEEN_SCREEN_V1_H */
