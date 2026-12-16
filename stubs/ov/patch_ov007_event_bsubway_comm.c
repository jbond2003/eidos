/*
 * patches: src/game/ov007/event_bsubway_comm.c EVENT_BSUBWAY_COMM_Start
 *
 * The Battle Subway's Wi-Fi train without online play (sdk/online.c, EIDOS_ONLINE=OFF, the Xbox
 * 360's build): the event ends at once, so the field stays as it was and
 * the counter's script goes on as after a cancelled connection.
 * The script gets 0, what the event writes when the Wi-Fi screen ends
 * with a nonzero result.  Its screens' overlays are not compiled in such
 * a build.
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

typedef struct BsubwayProcArgs {
    int value;
    int *resultPtr;
} BsubwayProcArgs;

extern void *EVENT_BSUBWAY_COMM_CreateEvent(void *gameSystem, int value, int *resultPtr);

void *EVENT_BSUBWAY_COMM_Start(void *gameSystem, void *arg)
{
    BsubwayProcArgs *args = arg;

    if (bw_online_closed()) {
        *(unsigned short *)args->resultPtr = 0;
        return GAME_EVENT_Create(gameSystem, 0, online_closed_main, 4);
    }
    return EVENT_BSUBWAY_COMM_CreateEvent(gameSystem, args->value, args->resultPtr);
}
