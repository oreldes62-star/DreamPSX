/* DreamPSX : la compression Zstandard des CHD (option rare de chdman) n'est pas embarquee. Un tel fichier est refuse proprement a l'ouverture. */
#ifndef DREAMPSX_ZSTD_SHIM_H
#define DREAMPSX_ZSTD_SHIM_H
#include <stddef.h>
typedef struct { int unused; } ZSTD_DStream;
typedef struct { const void *src; size_t size, pos; } ZSTD_inBuffer;
typedef struct { void *dst; size_t size, pos; } ZSTD_outBuffer;
static inline ZSTD_DStream *ZSTD_createDStream(void) { return NULL; }
static inline size_t ZSTD_freeDStream(ZSTD_DStream *s) { (void)s; return 0u; }
static inline size_t ZSTD_initDStream(ZSTD_DStream *s) { (void)s; return (size_t)-1; }
static inline unsigned ZSTD_isError(size_t c) { return c == (size_t)-1; }
static inline size_t ZSTD_decompressStream(ZSTD_DStream *s, ZSTD_outBuffer *o, ZSTD_inBuffer *i) { (void)s; (void)o; (void)i; return (size_t)-1; }
#endif
