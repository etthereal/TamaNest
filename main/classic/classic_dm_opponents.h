/* TamaNest 2026-12-08: the opponents for Rurounik's Digimon battle link (classic_dm_link.h).
 * His version of this file is a table of 8 states made by his dm_matrix.c from the original ROMs (each Digimon ROM
 * run from power-on with a fixed key script to the battle screen, as a Child of species 3 or 4). TamaNest does not
 * ship ROM-derived data, so the table is filled at run time from the player's own Digimon ROMs by the same script
 * (classic_game.c cls_dm_make; identical results checked on the Mac) and kept on the SD card. */
#ifndef TN_CLASSIC_DM_OPPONENTS_H
#define TN_CLASSIC_DM_OPPONENTS_H
static ep_state cl_dm_opponents[8];
#endif
