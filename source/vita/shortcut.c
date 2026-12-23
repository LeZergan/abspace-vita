#include "vita/shortcut.h"

#include <stdlib.h>
#include <string.h>
#include <psp2/apputil.h>

#include "utils/logger.h"

static int tapped;

void shortcut_set(int n) { tapped = n; }

void shortcut_poll(void) {
    static const char *const words[] = { "-continue", "-boss", "-surprise", "-map", "-ice" };
    SceAppUtilAppEventParam event;
    memset(&event, 0, sizeof(event));
    if (sceAppUtilReceiveAppEvent(&event) < 0 || event.type != 0x05) return;     // LiveArea
    char text[2048];
    memset(text, 0, sizeof(text));
    if (sceAppUtilAppEventParseLiveArea(&event, text) < 0) return;
    text[sizeof(text) - 1] = 0;
    for (int i = 0; i < 5; i++)
        if (strstr(text, words[i])) tapped = i + 1;
    l_info("LiveArea: \"%s\" -> %d", text, tapped);
}

int shortcut_take(void) {
    int n = tapped;
    tapped = 0;
    return n;
}
