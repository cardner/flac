/* SPDX-License-Identifier: GPL-3.0-only
 *
 * FLAC for RepriseOS: plays .flac files in Apple's player.
 *
 * Apple's track sources make a demuxer for each track through the factory
 * FUN_08200064, which knows six formats by file extension. Both calls to it
 * are hooked (raw sites 0 and 1 in manifest.toml): for a path ending in
 * .flac the hook hands back our own demuxer object (demux.c), and every
 * other path goes on to Apple's factory.
 *
 * Settings gets one row, FLAC, after Sound Check: in Settings > Sound when
 * the Sound Menu extension runs, as the audio extensions do. It opens:
 *   - FLAC Playback, On or Off. Off sends .flac paths on to Apple's factory,
 *     which refuses them, so the player skips them. A track already open
 *     plays on; the switch applies from the next track. Unlike turning the
 *     whole extension off in Settings > Extensions, it is safe while a FLAC
 *     track plays, since the code stays loaded.
 *   - Statistics: what the player has asked of the hook and the demuxer
 *     since the iPod started, for bug reports.
 * A development build (make SELFTEST=1) adds Self-Test (selftest.c). */

#include "osos-2.0.5.h"
#include "rv_api.h"
#include "rv_libc.h"
#include "rv_menus.h"
#include "rv_ui.h"

#include "demux.h"
#include "flacsrc.h"
#include "selftest.h"

#define ROW_BYTES 64

/* Setting keys; 0 is the core's enabled flag. */
enum { KEY_PLAYBACK = 1 };

static rv_extension_handle self;

/* The hook runs on the player's task, where settings are not read: a copy
 * kept by setting_changed on the UI task. */
static volatile uint8_t playback_on = 1;

/* ---- The hook ------------------------------------------------------------ */

/* At both factory call sites: FUN_08200064(owner, path, &demuxer) returns 0
 * with the new object stored, or 1. It runs on the player's task. */
static uint32_t factory_hook(uint32_t owner, const char *path, void **out, const void *next)
{
    demux_stats.factory_calls++;
    if (!playback_on || !demux_is_flac_path(path))
        return rv_hook_next(next, owner, (uint32_t)(uintptr_t)path, (uint32_t)(uintptr_t)out, 0,
                            0, 0);
    struct flac_demux *d = flac_demux_create();
    if (!d)
        return 1;
    *out = d;
    return 0;
}

static const struct rv_hook hooks[] = {
    RV_HOOK_FILTER(RV_RAW_SITE(0), factory_hook),
    RV_HOOK_FILTER(RV_RAW_SITE(1), factory_hook),
};

/* ---- Settings ------------------------------------------------------------ */

static const struct rv_setting settings[] = {
    RV_SETTING_BOOL(KEY_PLAYBACK, "FLAC Playback", 1),
};

static void setting_changed(uint16_t key)
{
    if (key == KEY_PLAYBACK || key == RV_SETTING_KEY_ALL)
        playback_on = rv_setting_get_int(self, KEY_PLAYBACK) != 0;
}

/* ---- Statistics ---------------------------------------------------------- */

const char *flac_open_error_text(uint32_t error)
{
    switch (-(int)error) {
    case 0: return "none";
    case FLACX_ERR_IO: return "file error";
    case FLACX_ERR_NOT_FLAC: return "not FLAC";
    case FLACX_ERR_UNSUPPORTED: return "unsupported";
    case FLACX_ERR_NO_MEMORY: return "no memory";
    default: return "error";
    }
}

enum { STAT_FACTORY, STAT_CREATED, STAT_OPENED, STAT_FAILED, STAT_READS, STAT_ENDS, STAT_SEEKS,
       STAT_LONGEST, STAT_COUNT };

static char stat_text[STAT_COUNT][ROW_BYTES];

static uint32_t stats_count(const struct rv_context *ctx)
{
    (void)ctx;
    return STAT_COUNT;
}

static const char *stats_row(const struct rv_context *ctx, uint32_t index, const char **detail)
{
    (void)ctx;
    const struct demux_stats *s = &demux_stats;
    char *t = stat_text[index];
    *detail = NULL;
    switch (index) {
    case STAT_FACTORY:
        rv_format(t, ROW_BYTES, "Tracks opened %u", (unsigned)s->factory_calls);
        break;
    case STAT_CREATED:
        rv_format(t, ROW_BYTES, "FLAC objects %u, live %u", (unsigned)s->created,
                  (unsigned)s->live);
        break;
    case STAT_OPENED:
        rv_format(t, ROW_BYTES, "FLAC opened %u, last %u Hz", (unsigned)s->opened,
                  (unsigned)s->last_rate);
        break;
    case STAT_FAILED:
        rv_format(t, ROW_BYTES, "Open failed %u (%s)", (unsigned)s->open_failed,
                  flac_open_error_text(s->last_open_error));
        break;
    case STAT_READS:
        rv_format(t, ROW_BYTES, "Reads %u, packets %u", (unsigned)s->reads, (unsigned)s->packets);
        break;
    case STAT_ENDS:
        rv_format(t, ROW_BYTES, "Ends %u, aborts %u, errors %u", (unsigned)s->ends,
                  (unsigned)s->aborts, (unsigned)s->errors);
        break;
    case STAT_SEEKS:
        rv_format(t, ROW_BYTES, "Seeks %u", (unsigned)s->seeks);
        break;
    case STAT_LONGEST:
        rv_format(t, ROW_BYTES, "Longest read %u ms", (unsigned)(s->read_us_max / 1000));
        break;
    }
    return t;
}

/* ---- Menus --------------------------------------------------------------- */

static const struct rv_row flac_rows[] = {
    RV_ROW_SETTING("FLAC Playback", KEY_PLAYBACK),
    RV_ROW_PUSH("Statistics", "stats"),
    SELFTEST_ROWS
};

static const struct rv_screen screens[] = {
    RV_SCREEN_LIST("flac", "FLAC", flac_rows),
    RV_SCREEN_DYNAMIC_LIST("stats", "Statistics", stats_count, stats_row),
    SELFTEST_SCREENS
};

static const struct rv_menu_entry entries[] = {
    RV_MENU_ENTRY(RV_MENU_SETTINGS, RV_SETTINGS_SOUND_CHECK, RV_ROW_PUSH("FLAC", "flac"),
                  .pane = RV_PANE(.caption_setting = KEY_PLAYBACK),
                  .host = "sound-menu", .host_screen = "sound", .host_after = "sound-check"),
};

static void unload(void)
{
#ifdef FLAC_SELFTEST
    selftest_unload();
#endif
}

static const struct rv_descriptor extension = {
    .size = sizeof extension, RV_HOOKS(hooks), RV_SETTINGS(settings), RV_SCREENS(screens),
    RV_ENTRIES(entries), .unload = unload, .setting_changed = setting_changed,
};

const struct rv_descriptor *rv_module_entry(rv_extension_handle handle)
{
    self = handle;
#ifdef FLAC_SELFTEST
    selftest_init(handle);
#endif
    return &extension;
}
