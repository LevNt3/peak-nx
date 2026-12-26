/* bp_config.h -- <root>/config.txt, read at boot. MIT. */
#ifndef BP_CONFIG_H_USER
#define BP_CONFIG_H_USER
extern int bp_res_w, bp_res_h;          /* what the game renders at; the display scales it */
extern int peak_buttons_by_position;    /* 0: Switch A is the A the game shows; 1: Switch B is */
void bp_config_load(void);
void bp_config_sync_prefs(void);        /* after the preferences are loaded */
#endif
