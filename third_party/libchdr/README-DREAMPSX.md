libchdr (Romain Tisserand et contributeurs, licence BSD 3 clauses, voir `LICENSE.txt`), revision 5f82799, avec seulement ce qui sert a
**lire** un CHD : le decodeur LZMA (Igor Pavlov, domaine public), la partie decompression de zlib (licence zlib) et dr_flac (domaine public / MIT-0).

Differences avec l'original :
- `lzma_codec_init` calcule directement les proprietes LZMA au lieu de construire un encodeur complet (memoire trop juste sur Dreamcast) ;
- Zstandard est remplace par `shim/zstd.h` : un CHD compresse ainsi est refuse a l'ouverture.
