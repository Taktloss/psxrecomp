#include "launcher_disc_choice.h"

#include <stdio.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); return 1; } } while (0)

int main(void) {
    char path[] = "/discs/a.cue", longest[1024], too_long[1025];
    CHECK(!psx_launcher_disc_choice()[0]);
    psx_launcher_disc_chosen(path);
    path[7] = 'x';                                  /* a copy, not the caller's buffer */
    CHECK(!strcmp(psx_launcher_disc_choice(), "/discs/a.cue"));
    psx_launcher_disc_chosen(NULL);
    CHECK(!psx_launcher_disc_choice()[0]);
    memset(longest, 'a', sizeof longest - 1);
    longest[sizeof longest - 1] = 0;
    psx_launcher_disc_chosen(longest);
    CHECK(!strcmp(psx_launcher_disc_choice(), longest));
    memset(too_long, 'a', sizeof too_long - 1);
    too_long[sizeof too_long - 1] = 0;
    psx_launcher_disc_chosen(too_long);
    CHECK(!psx_launcher_disc_choice()[0]);
    return 0;
}
