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

## Sauvegardes PS1

Une carte mémoire PlayStation est toujours insérée dans le premier emplacement. Elle est propre à chaque jeu et gardée dans un fichier VMU nommé d'après le
numéro du disque (`SLUS00402.PS`). Seuls les blocs occupés y sont écrits, compressés (Tekken 3 : 8 blocs VMU).

- L'écriture commence 1,5 s après la dernière écriture du jeu, dans un fil à part ; un message l'annonce puis la confirme. Quitter ou recommencer un jeu attend la fin.
- Le fichier va sur la VMU qui le contient déjà, sinon sur la première qui a la place.
- Sans VMU, ou si elle est pleine, un message le dit, et le menu propose un second essai avant de quitter.
- Limites : un seul emplacement ; un jeu en plusieurs disques a une carte par disque ; une carte très remplie peut ne pas tenir sur une VMU (200 blocs).

Vérifié dans Flycast avec Tekken 3 : sauvegarde, arrêt complet, redémarrage, chargement ; et sans VMU. Crash Bandicoot 2 lit bien le répertoire de la carte.
Pas encore essayé sur une vraie Dreamcast.

## Images des jeux

Le menu montre une image par jeu, cherchée dans cet ordre :

1. une image du joueur à côté du jeu, de même nom (`Mon jeu.chd` et `Mon jeu.jpg`), ou `cover.jpg` dans le dossier du jeu. JPEG, PNG ou BMP, 600 pixels de côté au plus conseillés ;
2. une illustration originale de DreamPSX (Crash Bandicoot 2, Tekken 3, Tomb Raider), dessinée par `tools/make_covers.py`. Ce ne sont pas les jaquettes des jeux ;
3. un disque dont la couleur dépend du nom.

Les images sont décodées par stb_image (domaine public, `third_party/stb`).

## Tomb Raider : camera et cristal de sauvegarde

- La camera traversait les murs et les piliers. Cause : en sf = 0, IR doit saturer sur les 32 bits de MAC, pas sur le resultat complet ; les drapeaux de
  debordement etaient aussi mal places. Verifie contre un emulateur de reference (Beetle PSX) parti du meme etat memoire, puis fige par tests/test_gte_reference.c.
- Le cristal prend sa texture dans l'image affichee, qui n'existe pas dans la VRAM avec le rendu PowerVR. Il est dessine en verre bleu teinte (sans le reflet
  de la scene qu'il a sur PS1).
