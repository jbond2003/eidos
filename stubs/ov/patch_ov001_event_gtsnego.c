/*
 * patches: src/game/ov001/event_gtsnego.c EVENT_GTSNEGO_Entry
 *
 * GTS Negotiations without online play (sdk/online.c, EIDOS_ONLINE=OFF, the Xbox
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

extern void *EVENT_GTSNEGO_Create(void *gameSystem, void *arg);

void *EVENT_GTSNEGO_Entry(void *gameSystem, void *arg)
{
    if (bw_online_closed())
        return GAME_EVENT_Create(gameSystem, 0, online_closed_main, 4);
    return EVENT_GTSNEGO_Create(gameSystem, arg);
}
