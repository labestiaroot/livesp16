/*
 * SPDX-License-Identifier: MIT
 *
 * org.sixteen.screen/2 — a CLAP plug-in's own body screen on an SP16:LIVE PLUGIN track.
 *
 * Version 2 of the "org.sixteen.screen/1" extension of PR #16 (hdslave), changed as the v2 plan (§10.2) asks:
 *   - every struct starts with its size and version, so later versions can add fields;
 *   - the host redraws only when the plug-in asks (request_redraw) or an input changed something, instead of
 *     calling render every frame, and throttles redraws while the audio load is high;
 *   - render reports dirty rectangles, so the host uploads and blits only what changed;
 *   - the canvas size is configurable: the plug-in states what it prefers, the host chooses within its limits and
 *     tells the plug-in in on_open;
 *   - the knobs() callback is gone: the six encoders follow the CLAP remote-controls extension (pages of 8; slots
 *     1–6 on the encoders, 7–8 with SHIFT), the host's fallback pager over the parameters otherwise.
 * The plug-in never gets clap.gui on the unit.
 *
 * Pixels: 32-bit 0xAARRGGBB, straight alpha (opaque = 0xFFRRGGBB), rows `stride` pixels apart. All plug-in calls of
 * this extension are on the host's main (UI) thread; request_redraw may be called from any thread.
 */
#ifndef SIXTEEN_SCREEN_H
#define SIXTEEN_SCREEN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SIXTEEN_EXT_SCREEN "org.sixteen.screen/2"
#define SIXTEEN_EXT_SCREEN_HOST "org.sixteen.screen-host/2"
#define SIXTEEN_SCREEN_VERSION 2u

/* The host's default and largest canvas (the SP-16 body area below the status row and the context bar). */
#define SIXTEEN_SCREEN_DEFAULT_WIDTH 780
#define SIXTEEN_SCREEN_DEFAULT_HEIGHT 285
#define SIXTEEN_SCREEN_MAX_DIRTY 16

enum sixteen_touch_phase
{
    SIXTEEN_TOUCH_DOWN = 0,
    SIXTEEN_TOUCH_MOVE = 1,
    SIXTEEN_TOUCH_UP = 2
};

typedef struct sixteen_screen_rect
{
    int16_t x, y;
    uint16_t width, height;
} sixteen_screen_rect_t;

typedef struct sixteen_screen_surface
{
    uint32_t struct_size; /* sizeof(sixteen_screen_surface_t) as the host knows it */
    uint32_t version;     /* SIXTEEN_SCREEN_VERSION */
    uint32_t* pixels;     /* at least stride * height pixels; kept by the host between calls */
    uint16_t width, height;
    uint16_t stride;      /* pixels per row (>= width) */
    uint16_t reserved;
    uint32_t now_ms;      /* monotonic host UI time */
} sixteen_screen_surface_t;

typedef struct sixteen_plugin_screen
{
    uint32_t struct_size; /* sizeof(sixteen_plugin_screen_t) as the plug-in knows it */
    uint32_t version;     /* SIXTEEN_SCREEN_VERSION */

    /* The canvas the plug-in would like (the host clamps it to its limits). May be NULL: the host's default. */
    bool (*preferred_size)(const void* clap_plugin, uint16_t* width, uint16_t* height);

    /* The page opens with a canvas of width x height / closes. May be NULL. */
    void (*on_open)(const void* clap_plugin, uint16_t width, uint16_t height);
    void (*on_close)(const void* clap_plugin);

    /*
     * Draws into surface->pixels. force_full: paint everything (first frame, resize, lost surface) and report one
     * rectangle covering the canvas. Otherwise paint what changed and list it in dirty[0 .. max_dirty); more changes
     * than max_dirty: report one rectangle covering them all. Returns the number of rectangles (0 = unchanged).
     */
    uint32_t (*render)(const void* clap_plugin, const sixteen_screen_surface_t* surface, bool force_full,
                       sixteen_screen_rect_t* dirty, uint32_t max_dirty);

    /* Input in canvas pixels. Return true when consumed (the host then renders on its next frame). May be NULL. */
    bool (*touch)(const void* clap_plugin, int32_t phase, int32_t x, int32_t y);
    bool (*selector_turn)(const void* clap_plugin, int32_t delta);
    bool (*selector_push)(const void* clap_plugin);
} sixteen_plugin_screen_t;

typedef struct sixteen_host_screen
{
    uint32_t struct_size;
    uint32_t version;
    /* The picture changed: render on the next UI frame (coalesced, throttled under audio load). Any thread. */
    void (*request_redraw)(const void* clap_host);
} sixteen_host_screen_t;

#ifdef __cplusplus
}
#endif

#endif /* SIXTEEN_SCREEN_H */
