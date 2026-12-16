/*
 * online.c -- the switch that closes the game's online services.
 *
 * A build with EIDOS_ONLINE=OFF (the Xbox 360's, docs/xbox360.md) has no
 * online play: the Nintendo Wi-Fi Connection screens (GTS, GTS
 * Negotiations, the Wi-Fi Club, Random Matchup, the Wi-Fi Battle Subway,
 * Game Sync) and the title menu's online rows are closed, and their
 * overlays are not compiled.  The environment variable EIDOS_NO_ONLINE=1
 * closes them in any build, to try the closed counters on a desktop.
 *
 * Callers: the event entries in stubs/ov/patch_ov00[0-7]_event_*.c and the
 * title menu's row list (stubs/ov/patch_ov088_STARTMENU_BuildRowList.c).
 */
#include <stdlib.h>

int bw_online_closed(void)
{
#if defined(EIDOS_NO_ONLINE) && EIDOS_NO_ONLINE
    return 1;
#else
    static int known = -1;
    if (known < 0) {
        const char *e = getenv("EIDOS_NO_ONLINE");
        known = e && e[0] && e[0] != '0';
    }
    return known;
#endif
}
