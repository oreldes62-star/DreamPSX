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
