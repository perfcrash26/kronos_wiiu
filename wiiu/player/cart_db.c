/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U player; see yabause/COPYING) */
/* Kronos Wii U player: the RAM cartridge a game needs, by the product number in the disc header.
 * The list is the RAM cartridge part of Kronos's own game database (yabause/src/utils/src/db.c), which the core
 * applies by itself as well (yinit.auto_cart); here it is for the "Auto" line of the per-game setting and the log.
 * Its notes: SNK games were developed for the 1 MB cartridge, the others are fine with the 4 MB one. ROM cartridge
 * games (King of Fighters '95, Ultraman) are not supported here. */
#include <string.h>
#include "player_int.h"

static const struct { const char *id, *cart, *name; } db[] = {
	{ "T-3105G", "1M_ram", "Real Bout Garou Densetsu" },
	{ "T-3119G", "1M_ram", "Real Bout Garou Densetsu Special" },
	{ "T-3116G", "1M_ram", "Samurai Spirits - Amakusa Kourin" },
	{ "T-3104G", "1M_ram", "Samurai Spirits - Zankurou Musouken" },
	{ "T-3108G", "1M_ram", "The King of Fighters '96" },
	{ "T-3121G", "1M_ram", "The King of Fighters '97" },
	{ "T-1515G", "1M_ram", "Waku Waku 7" },
	{ "T-3111G", "1M_ram", "Metal Slug" },
	{ "GS-9107", "1M_ram", "Fighter's History Dynamite" },
	{ "T-1521G", "4M_ram", "Astra Superstars" },
	{ "T-9904G", "4M_ram", "Magical Night Dreams - Cotton 2" },
	{ "T-1217G", "4M_ram", "Cyberbots - Fullmetal Madness" },
	{ "T-1245G", "4M_ram", "Dungeons & Dragons Collection - Shadow over Mystara" },
	{ "T-1248G", "4M_ram", "Final Fight Revenge" },
	{ "T-20109G", "4M_ram", "Friends: Seishun no Kagayaki" },
	{ "T-14411G", "4M_ram", "Groove On Fight: Gouketsuji Ichizoku 3" },
	{ "T-1214H", "4M_ram", "Marvel Super Heroes" },
	{ "T-1238G", "4M_ram", "Marvel Super Heroes vs. Street Fighter" },
	{ "T-22205G", "4M_ram", "Noel 3" },
	{ "T-20114G", "4M_ram", "Pia Carrot e Youkoso!! 2" },
	{ "T-1230G", "4M_ram", "Pocket Fighter" },
	{ "T-1246G", "4M_ram", "Street Fighter Alpha 3" },
	{ "T-16510G", "4M_ram", "Super Real Mahjong P7" },
	{ "T-1229G", "4M_ram", "Vampire Savior" },
	{ "T-1226G", "4M_ram", "X-Men vs. Street Fighter" },
};

/* none / 1M_ram / 4M_ram for a product number ("none" if the game is not in the list) */
const char *cart_db_lookup(const char *product, const char **name)
{
	unsigned i;
	for (i = 0; i < sizeof(db) / sizeof(db[0]); i++)
		if (!strcmp(product, db[i].id)) {
			if (name)
				*name = db[i].name;
			return db[i].cart;
		}
	if (name)
		*name = NULL;
	return "none";
}
