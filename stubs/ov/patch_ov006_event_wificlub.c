/*
 * patches: src/game/ov006/event_wificlub.c EVENT_WIFICLUB_Entry
 *
 * The Wi-Fi Club without online play (sdk/online.c, EIDOS_ONLINE=OFF, the Xbox
 * 360's build): the event ends at once, so the field stays as it was and
 * the counter's script goes on as after a cancelled connection. Its
 * screens' overlays are not compiled in such a build.
 *
 * With online play this is the matched function, unchanged.
 */

extern int bw_online_closed(void);
extern void *GAME_EVENT_Create(void *gameSystem, void *parent,
                               int (*func)(void *event, int *seq, void *work),
                               unsigned workSize);

static int online_closed_main(void *event, int *seq, void *work)
{
    (void)event;
    (void)seq;
    (void)work;
    return 1;
}

typedef struct Pair {
    void *fieldMap;
    int hideFieldObjects;
} Pair;

extern void *EVENT_WIFICLUB_Create(void *gameSystem, void *fieldMap, int hideFieldObjects);

void *EVENT_WIFICLUB_Entry(void *gameSystem, Pair *request)
{
    if (bw_online_closed())
        return GAME_EVENT_Create(gameSystem, 0, online_closed_main, 4);
    return EVENT_WIFICLUB_Create(gameSystem, request->fieldMap, request->hideFieldObjects);
}
