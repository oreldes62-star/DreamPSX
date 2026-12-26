# Menu et formats de jeux

Au demarrage, DreamPSX liste les jeux trouves sur le disque (`/cd`) et sur une carte SD (`/sd`, adaptateur sur le port serie), a la racine et jusqu'a
deux niveaux de dossiers. Le BIOS (`PSXBIOS.BIN` ou `SCPH*.BIN`, 512 Kio) se place a la racine ou dans un dossier `BIOS`. Il n'est pas fourni.

| Format | Remarques |
|---|---|
| CUE + BIN | un ou plusieurs BIN, silences (`PREGAP`) reconstitues |
| BIN / IMG seul | piste de donnees ; les musiques demandees sont muettes |
| ISO | 2048 octets par secteur, en-tetes reconstruits ; sans musique, videos et voix souvent abimees |
| CHD | version 5, LZMA / Deflate / FLAC ; pas Zstandard ni les CHD qui dependent d'un autre |

Commandes : dans un jeu, garder START enfonce 1,2 s ouvre le menu (reprendre, reglages, recommencer, retour a la liste). Y+START = SELECT.
Les reglages et le dernier jeu lance sont gardes sur la premiere VMU (`DREAMPSX.CFG`).

Code : `src/media/game_image.c` (portable, teste par `tests/test_game_image.c`), `platform/dreamcast/game-frontend/{storage,menu,main}.c`,
`third_party/libchdr`. La police du menu vient de `tools/make_menu_font.py`. `/cd/OPT.TXT` contenant `g` lance le premier jeu sans menu (tests).

Verifie dans Flycast, disque seulement. Carte SD et vraie console : pas encore essayees. Lire un CHD plutot qu'un BIN coute environ
2 points de vitesse pendant les videos de Tomb Raider (21 % contre 23 %).

## Vrai BIOS Dreamcast

Le BIOS integre de Flycast (HLE) cachait deux blocages, corriges le 26 decembre 2026 :

- KallistiOS attend sans fin une lecture en flux de moins de 32 octets : la fin d'une lecture passe par le cache de secteurs (`storage.c`) ;
- la police du BIOS reste verrouillee tant qu'un flux du lecteur est ouvert : elle est copiee en memoire au demarrage (`hw_pvr.c`).

Crash Bandicoot 2, Tekken 3, Tomb Raider et Snake demarrent dans Flycast avec un vrai BIOS. Pas encore essaye sur une console.
