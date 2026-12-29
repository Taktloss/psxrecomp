#include "launcher_disc_choice.h"

#include <string.h>

static char s_disc[1024];

void psx_launcher_disc_chosen(const char *path) {
    const size_t n = path ? strlen(path) : 0;
    if (n >= sizeof(s_disc)) {          /* half a path names another file */
        s_disc[0] = '\0';
        return;
    }
    if (n) memcpy(s_disc, path, n);
    s_disc[n] = '\0';
}

const char *psx_launcher_disc_choice(void) { return s_disc; }
