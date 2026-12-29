#ifndef PSX_LAUNCHER_DISC_CHOICE_H
#define PSX_LAUNCHER_DISC_CHOICE_H
/* The launcher hands its disc back on Play only. A game's own start menu can
 * name the disc the player settled on here, and the host then keeps it in
 * settings.toml on Quit too. Nothing named: Quit leaves the setting alone. */
#ifdef __cplusplus
extern "C" {
#endif
void psx_launcher_disc_chosen(const char *path);   /* NULL or "" takes it back */
const char *psx_launcher_disc_choice(void);        /* never NULL */
#ifdef __cplusplus
}
#endif
#endif
