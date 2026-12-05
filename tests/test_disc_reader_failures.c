#include "dreampsx/disc_image.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    const uint8_t *bytes;
    size_t size;
    size_t calls;
    size_t last_offset;
    size_t last_length;
    bool fail;
} Reader;

static bool tracked_read(void *context, size_t offset,
                         void *destination, size_t length)
{
    Reader *reader = (Reader *)context;
    ++reader->calls;
    reader->last_offset = offset;
    reader->last_length = length;
    if (reader->fail || offset > reader->size ||
        length > reader->size - offset)
        return false;
    memcpy(destination, reader->bytes + offset, length);
    return true;
}

int main(void)
{
    static uint8_t image[3u * 2048u];
    uint8_t output[PSX_DISC_SECTOR_DATA_SIZE];
    const char cue[] =
        "FILE \"stream.bin\" BINARY\n"
        "TRACK 01 MODE1/2048\n"
        "INDEX 01 00:00:01\n";
    Reader reader = { image, sizeof(image), 0u, 0u, 0u, false };
    PsxDiscImage disc;

    memset(image, 0x5a, sizeof(image));
    assert(psx_disc_mount_cue_reader(&disc, cue, sizeof(cue) - 1u,
                                     sizeof(image), tracked_read, &reader));
    assert(disc.source == NULL);
    assert(disc.first_sector == 1u && disc.sector_count == 2u);

    assert(psx_disc_read_sector(&disc, 0u, output));
    assert(reader.calls == 1u);
    assert(reader.last_offset == 2048u && reader.last_length == 2048u);
    assert(output[0] == 0x5au && output[2047] == 0x5au);

    reader.fail = true;
    memset(output, 0xa5, sizeof(output));
    assert(!psx_disc_read_sector(&disc, 1u, output));
    assert(reader.calls == 2u);
    /* A failed backing read must not publish partially initialized data. */
    for (size_t i = 0u; i < sizeof(output); ++i)
        assert(output[i] == 0xa5u);

    reader.fail = false;
    assert(!psx_disc_read_sector(&disc, 2u, output));
    assert(reader.calls == 2u); /* Out-of-range LBA never reaches storage. */

    psx_disc_unmount(&disc);
    assert(!psx_disc_read_sector(&disc, 0u, output));
    puts("disc reader failure and bounds tests passed");
    return 0;
}
