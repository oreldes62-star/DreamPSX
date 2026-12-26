#ifndef DREAMPSX_MENU_H
#define DREAMPSX_MENU_H
#include "storage.h"
#include "dreampsx/machine.h"

typedef enum { PAUSE_RESUME, PAUSE_RESTART, PAUSE_QUIT } PauseChoice;

bool menu_init(void);                                      /* apres hwpvr_init */
const GameEntry *menu_choose_game(void);                   /* liste des jeux ; revient quand un jeu est choisi */
void menu_loading(const char *title);                      /* une image « ouverture de ... » */
void menu_message(const char *title, const char *text);    /* attend un bouton */
PauseChoice menu_pause(PsxMachine *m, const char *title);  /* par-dessus le jeu */
void menu_notice(const char *text, bool warn, unsigned ms); /* petit message en bas de l'image, le jeu continue ; NULL : l'effacer */
void menu_notice_poll(void);                               /* a chaque pas du jeu : l'efface a temps */
uint32_t menu_pad(void);                                   /* boutons KallistiOS, stick converti en croix */
#endif
