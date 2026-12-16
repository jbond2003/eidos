/*
 * patches: src/game/ov002/event_wifibattlematch.c EVENT_WIFIBATTLEMATCH_Entry
 *
 * Random Matchup (Wi-Fi battles) without online play (sdk/online.c, EIDOS_ONLINE=OFF, the Xbox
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

typedef struct WifiBattleMatchRequest {
    void *fieldMap;
    int entryMode;
    int ratedFlag;
    int matchKind;
} WifiBattleMatchRequest;

extern void *EVENT_WIFIBATTLEMATCH_Create(void *gameSystem, void *fieldMap, int entryMode, int ratedFlag, int matchKind);

void *EVENT_WIFIBATTLEMATCH_Entry(void *gameSystem, WifiBattleMatchRequest *request)
{
    if (bw_online_closed())
        return GAME_EVENT_Create(gameSystem, 0, online_closed_main, 4);
    return EVENT_WIFIBATTLEMATCH_Create(gameSystem, request->fieldMap, request->entryMode, request->ratedFlag, request->matchKind);
}
