# Mesure de vitesse du coeur (decembre 2026)

Banc d'essai : `tools/bench_cpu.c` (boucle MIPS de 11 instructions : 1 lecture, 1 ecriture, ALU, 1 branchement avec delai),
execute par `psx_machine_step()` sur un PC x86 (Release, -O2).

| Mesure | Resultat |
|---|---|
| Vitesse sur le PC de test | environ 9 millions d'instructions PS1 par seconde |
| Cout par instruction PS1 (valgrind/callgrind) | environ 1 430 instructions x86 |
| Repartition | planification des cycles 22 %, decodage/execution 18 %, timers 11 %, bus/memoire 11 %, DMA 9 % |
| Vitesse necessaire (PS1 reelle) | environ 33,8 millions de cycles par seconde |

Conclusion : le coeur modelise chaque cycle de bus, de DMA et de timer a chaque instruction. C'est utile pour verifier
le comportement, mais environ 50 fois trop lourd pour la Dreamcast (SH-4 a 200 a 240 MHz). Meme sur le PC de test il ne tient pas le temps reel.

Pistes (ordre conseille) : (1) separer le chemin rapide de l'interpreteur (periph avances par lots, pas a chaque instruction),
(2) tables de pages pour la memoire, (3) recompilateur dynamique MIPS -> SH-4, (4) GPU sur le PowerVR.
Les mesures sont reproductibles : `cmake --build build --target bench_cpu && ./build/bench_cpu 20000000`.

## Mode rapide (psx_fast_run) — mesure

Boucle de 11 instructions MIPS, x86, Release :
- coeur precis (psx_machine_step) : 8,2 M instr/s
- mode rapide (psx_fast_run)      : 58,7 M instr/s  (x7)

Equivalence : tests/test_fast_cpu.c compare l'etat (registres, HI/LO, PC, RAM) apres 3000 instructions aleatoires,
400 fois, entre les deux coeurs : identique. Ce test a revele que le coeur precis ignorait ADD et SUB
(instructions R3000A reelles), maintenant ajoutees avec exception Overflow.
Limite : mesure sur PC. Sur SH4 (200 MHz) le gain relatif est attendu comparable mais la vitesse absolue
reste a mesurer ; le besoin est ~34 M instr/s.

## Mesures dans Flycast (25 decembre 2026)

Demos libres PSYQo + BIOS libre OpenBIOS (pcsx-redux, licence MIT), Flycast a 200 MHz. L'ancien compteur "vitesse" affichait 4 fois
moins que la realite (une image affichee = 4 pas de 10 ms) ; il utilise maintenant le temps PS1 reel.

| Scene | 16 decembre | 25 decembre |
|---|---|---|
| Ecran du BIOS (800 ms de PS1) | 23 300 ms (3 %) | 2 200 ms (36 %) |
| cube 3D | - | 99 % |
| Snake (disque reel, BIOS SCPH1001), en partie, son actif | - | 99 a 100 % |
| Snake, menu | - | 100 % (processeur occupe a 46 %) |
| Snake, chargement | - | 60 a 66 % (attente du disque : 0 %, lecture en avance) |
| tetris (ecran titre) | arret de l'emulation | 63 % |
| theiere eclairee (GTE, ~500 triangles) | arret de l'emulation | 48 % |
| tore (calcul pur sur le processeur) | - | 34 % |
| life3d (jusqu'a ~1000 triangles) | arret de l'emulation | 59 % |

Banc sans Dreamcast : `tools/jit_boot.sh bios.bin GAME.CUE GAME.BIN 8 2` (qemu-sh4 ; DEFS=-DJIT_MMIO_HIST ou -DJIT_DEBUG_HIST pour le detail).
Capture des triangles : `hw_dump bios.bin 9 1 image.ppm GAME.CUE GAME.BIN`.

## Premiers jeux du commerce (BIOS SCPH-1001, Flycast à 200 MHz)

| Jeu | Situation | Vitesse |
|---|---|---|
| Tomb Raider (version allégée) | Lara immobile dans les Grottes | 63 à 72 % |
| Crash Bandicoot 2 | logos | 25 à 84 % |
| Crash Bandicoot 2 | écran titre | 29 % |
| Tekken 3 (version allégée) | présentation des combattants | 29 à 47 % |
| Snake | en jeu | 99 % |

Ce qui a le plus compté pour Crash Bandicoot 2 :

- code traduit surveillé au mot près : le jeu range une variable entre deux fonctions, et tout le code était retraduit 8 000 fois par seconde ;
- tampon de code de 3 Mio : le jeu utilise environ 4 500 blocs par seconde, ils ne tenaient pas dans 1 Mio ;
- timer 2 : le diviseur par 8 (sources 2 et 3) était ignoré, d'où huit fois trop d'interruptions ;
- sauts par registre (retours de fonction) enchaînés dans le code généré ; LWL/LWR/SWL/SWR traduits.

Profil restant (écran titre de Crash 2) : code généré 28 %, répartiteur 16 %, accès à la mémoire rapide et aux registres 11 %, GTE 14 %.

### Suite (nuit du 25 decembre 2026)

| Jeu | Avant | Apres |
|---|---|---|
| Tomb Raider, Lara immobile dans les Grottes | 63 a 72 % | 100 % |
| Tekken 3, presentation et combats de demonstration | environ 30 % | 45 a 61 % |
| Crash Bandicoot 2, ecran titre | 29 % | 42 a 48 % |
| Crash Bandicoot 2, logos (fin de l'intro) | 25 a 40 % | 47 a 65 % |
| Demo life3d | 59 % | 84 % |
| Snake | 99 % | 99 % |

- Attentes a dependances : une boucle dont la sortie ne depend de rien de ce qu'elle modifie ne peut etre arretee que par une interruption.
  Tekken 3 attend l'image suivante en remuant un generateur aleatoire : 43 % du temps.
- Cache de registres par bloc (r4-r7), constantes connues a la traduction, sorties de bloc plus courtes.
- Polygones envoyes directement a la liste, quadrilateres en une seule bande ; GTE en 32 bits, verifie contre la version complete.

## 26 decembre 2026 : ecrans partiellement redessines, memoire rapide predite

Mesures dans Flycast (SH-4 a 200 MHz, profil par echantillonnage) :

| Scene | Avant | Apres |
|---|---|---|
| Tekken 3, vrai combat (mode arcade) | 32 % | 43-46 % |
| Tekken 3, choix du personnage | image incomplete | image complete, 99-100 % |
| Tomb Raider, en jeu | 99-100 % | 99-100 % |
| Crash Bandicoot 2, titre | 42-48 % | 45-47 % |

- Une image que le jeu ne redessine qu'en partie garde ce que la nouvelle ne recouvre pas (grille de cases de 64x16 pixels).
- Une texture remplacee en VRAM pendant qu'une image fixe reste affichee n'est plus relue.
- Le JIT teste d'abord la memoire rapide (scratchpad) quand le registre de base la vise au moment de la traduction.
- Dans le choix du personnage, les points blancs derriere la grille sont le texte « PLAYER SELECT » vu a travers : le rendu logiciel exact donne la meme image.

### 26 decembre 2026 (suite)

| Scene | Avant | Apres |
|---|---|---|
| Tekken 3, vrai combat | 42-46 % selon le decor | 50-55 % |
| Crash Bandicoot 2, titre | 45-46 % | 56 % |
| Crash Bandicoot 2, niveau de demonstration | 49-58 % | 59-73 % |

- Jeux a 60 images par seconde en retard : une image sur deux n'est pas preparee (elle n'aurait pas eu le temps d'etre montree).
- Horloge paresseuse : `machine_quiet` calcule le prochain evenement ; d'ici la, avancer le temps est une addition. Memoire PS1 identique au bit
  pres a l'ancienne methode sur 40 a 60 s de six jeux.
- RTPS/RTPT par le FPU (FTRV), profondeur exacte ; ecart d'une unite sur environ 1 % des coordonnees (`tools/gte_fpu_check.sh`).
- MFC0/MTC0/RFE sans le coeur precis ; effacements d'ecran deja en place non refaits.
- Corrige : une commande GTE sur laquelle tombe une interruption s'execute quand meme (polygones absents pendant une image).

## Compilateur dynamique, deuxieme generation (26 decembre)

Mesure (qemu, bloc par bloc : `-DJIT_DEBUG_COST` avec `tools/jit_boot.c`) : 7,1 instructions SH4 par instruction PS1 avant, environ 3,6 apres.

- Les blocs traversent les sauts connus et les branches vers l'avant (sortie de cote) : 16 instructions en moyenne au lieu de 6.
- Cache de cinq registres a ecriture differee : un resultat ecrase avant la sortie n'est jamais range en memoire.
- Un seul controle d'adresse pour tous les acces proches faits par un meme registre ; l'acces lui-meme tient ensuite en une ou deux instructions.
- Un seul controle « y a-t-il du code traduit ici ? » pour un groupe d'ecritures.
- Code PS1 reecrit : seuls les blocs touches sont refaits, au lieu de vider tout le tampon.

Meme jour : code des polygones recopie par genre (texture, Gouraud, 3 ou 4 sommets), sommets hors ecran ou derriere la camera gardes dans le FPU,
DPCS/DPCT/INTPL en 32 bits, decoupe seulement contre les bords depasses, lectures 0xa0xxxxxx sans passer par le C.

Mesures chronometrees (option `t` de `/cd/OPT.TXT` : temps PS1 et temps reel sur le port serie, donc memes scenes comparees) :

| Scene (Flycast, 200 MHz) | version 7a95f6d | maintenant |
|---|---|---|
| Crash Bandicoot 2, ecran titre | 56 % | 65-67 % |
| Crash Bandicoot 2, niveau de demonstration | 63-64 % | 67-72 % |
| Tekken 3, vrai combat (decor tire au hasard) | 48-55 % | 52-60 % |

La version cbc909e avait un defaut : LWC2 hors de la RAM principale appelait l'aide des ecritures, et les combattants de Tekken 3 disparaissaient.
Les vitesses mesurees sur elle pour ce jeu ne valent rien. `GTE=1` dans le test differentiel couvre maintenant toutes les instructions du GTE.

Tomb Raider place sa pile dans la derniere copie de la RAM (0x807fxxxx) : le compilateur l'accepte maintenant directement (`guard_mask`). En jeu : 99-100 %.

Verification : `tools/test_jit_qemu.sh` compare le JIT au coeur precis sur des programmes aleatoires, maintenant aussi en mode allege (celui des jeux).

## Reglages par jeu et sorties de bloc (26 decembre, suite)

- `src/system/tweaks.c` : le numero du disque (SYSTEM.CNF) choisit de petites retouches, retrouvees par la forme du code et jamais par une adresse
  seule. Tekken 3 : le raccourcissement facultatif de la chaine de dessin pendant l'attente du VBlank n'est plus appele (environ 30 000 instructions par image).
- Ecritures dans les registres, MFC0, MTC0 et RFE faites dans les blocs traduits : un quart de retours au dispatcher en moins.
- Adresses de la memoire rapide mieux devinees (`likely_scratch`).
- Mesures reproductibles : `/cd/PLAY.TXT` (boutons au temps PS1) et options `t` (chronometre) et `r` (sans reglages par jeu) de `/cd/OPT.TXT`.

| Scene (Flycast, 200 MHz) | avant | apres |
|---|---|---|
| Tekken 3, vrai combat (l'adversaire et le decor changent) | 52-60 % | 63-66 % (58-61 % sans le reglage propre au jeu) |
| Crash Bandicoot 2, ecran titre | 65-67 % | 69-70 % |
| Crash Bandicoot 2, niveau de demonstration | 67 % (debut) | 70 % (debut) |
| Tomb Raider, en jeu | 99-100 % | 99-100 % |


## Crash Bandicoot 2 : attente d'image reconnue (26 decembre, fin)

La boucle d'attente du retour d'image de Sony existe en plusieurs variantes selon la version du SDK. Celle de Crash Bandicoot 2 est maintenant reconnue et sautee.
Flycast, meme scene : ecran titre 69 -> 71 %, debut du niveau 70 -> 76 %. Images identiques. Aucun autre travail inutile n'a ete trouve dans ce jeu.

## Tekken 3 et calcul 3D (26 decembre, soir)

Flycast, combat aux entrees identiques, tranches de 5 s de temps PS1 (58, 63, 68 s) : 67,6 / 69,4 / 63,0 % -> 73,9 / 76,9 / 69,7 %.
Crash Bandicoot 2 : titre 71 -> 73 %, niveau 76 % (inchange).

- GTE : lignes de matrice par MAC.W (exact sur 64 bits), RTPT en une passe, une fonction par forme de MVMVA. Cycles mesures dans Flycast par commande :
  RTPT 510 -> 353, MVMVA 184 -> 78, NCCS 414 -> 276, GPF 227 -> 116.
- Listes de polygones envoyees droit a psx_gpu_hw_poly tant qu'elles ne contiennent que cela.
- Table des sauts par registre : 1024 -> 4096 cases.
- Essaye et abandonne : lots de 3 x 1024 cycles (Tekken 3 perd 3 points, les attentes sont reconnues plus tard).

qemu-sh4 8.2 execute mal MAC.W : cette voie n'est compilee que pour la Dreamcast (DREAMPSX_KOS) et a ete verifiee dans Flycast avec tests/test_gte_reference.c.

## Tekken 3 : routine de dessin native (26 decembre, nuit)

La routine 0x80036cac de Tekken 3 (SLUS-00402), qui projette, eclaire et range chaque piece de personnage et de decor, prenait la moitie du temps du code
traduit. Elle est ecrite en C dans `src/system/native.c` et reconnue par l'empreinte de tout son code ; ailleurs, ou si ce code change, le traducteur s'en charge.
Flycast, meme suite de touches, tranches de 5 s de temps PS1 (58, 63, 68, 73 s) : 73,9 / 76,9 / 69,7 / 77,1 % -> 81,9 / 86,9 / 76,8 / 88,0 %.
Le combat ne se deroule pas exactement pareil d'une version a l'autre (la routine s'execute d'un bloc, les interruptions passent un peu plus tard).

Verification : `tools/native_compare.c` execute chaque appel des deux facons et compare registres, memoire, memoire rapide, GTE et duree.

Corrige au passage : une image a piste unique sans ses videos (Tekken 3 en CHD) finissait sur un ecran noir apres l'ecran titre. La lecture de donnees au-dela de la
fin tombait dans les pistes muettes ajoutees pour la musique et echouait sans fin. Test : `tests/test_cdrom.c`.

## Saccades en combat (26 decembre, fin de soiree)

Tekken 3, coups varies en continu : le tampon de code traduit (3 Mio) debordait toutes les 15 a 28 s de temps PS1 ; il etait vide puis retraduit d'un coup (gel de 0,6 s environ).
- Code froid interprete pendant JIT_WARMUP (8) passages, arrete aux vraies fins de bloc, avant d'etre traduit. Tampon : 3 -> 4,25 Mio ; cache du disque : 1 Mio -> 512 Kio.
  Plus aucun vidage en 100 s de combat. Crash Bandicoot 2, niveau : 76 -> 82 %, titre 73 -> 74 %.
- hw_settle : empreinte de tous les sommets (fin de manche de Tekken 3 : 310 -> 119 ms).
- CHD : codes correcteurs non recalcules (DREAMPSX_CHD_NO_ECC), attentes 25 a 45 % plus courtes. La somme de controle des blocs n'est alors plus verifiee.
- Option `t` de `/cd/OPT.TXT` : `L` = attente du disque, `G` = pas de plus de 40 ms, avec sa cause probable.

## Crash Bandicoot 2 natif, et derniers gels de Tekken 3 (27 decembre)

- `src/system/native_crash2.c` : boucles des personnages (0x8003e3dc), du decor (0x8004204c) et de la pluie (0x80045060) de Crash 2 (SCUS-94154), comparees a l'original
  par `tools/native_compare.c` sur des extraits du titre et du niveau : aucune difference. RTPT : les sommets hors ecran ou trop proches restent sur la voie rapide.
  Flycast 200 MHz : titre 74 -> 88 %, niveau (fin de la demo) 82 -> 89 %, debut de la demo inchange (81 %).
- Tampon de code plein : seul le plus ancien huitieme est libere (`next_segment`), au lieu de tout vider. Pire cas mesure : 116 ms, contre plus de 500.
- Liste de dessin qui boucle sur elle-meme (Tekken 3, coup final) : 65 536 paquets suivis avant l'abandon, soit 0,3 s par image. Boucle reconnue et coupee
  (`src/bus/dma.c`). L'origine de la boucle n'est pas expliquee : elle apparait aussi avec le coeur exact.
- Longue partie de Tekken 3 (62 a 340 s de temps PS1), a-coups de plus de 100 ms hors disque : 12 -> 2 (maximum 319 -> 170 ms).
