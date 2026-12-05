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


static void test_mode2_form2_reader(void)
{
    static uint8_t image[2352u];
    uint8_t output[PSX_DISC_SECTOR_FORM2_DATA_SIZE];
    const char cue[] =
        "FILE \"xa-stream.bin\" BINARY\n"
        "TRACK 01 MODE2/2352\n"
        "INDEX 01 00:00:00\n";
    Reader reader = { image, sizeof(image), 0u, 0u, 0u, false };
    PsxDiscImage disc;
    PsxDiscXaSubheader subheader = { 0u, 0u, 0u, 0u };

    memset(image, 0, sizeof(image));
    for (size_t i = 1u; i <= 10u; ++i) image[i] = 0xffu;
    image[15] = 2u;
    image[16] = 3u; image[17] = 7u;
    image[18] = 0x24u; image[19] = 0x01u;
    memcpy(image + 20u, image + 16u, 4u);
    for (size_t i = 24u; i < sizeof(image); ++i)
        image[i] = (uint8_t)(i & 0xffu);

    assert(psx_disc_mount_cue_reader(&disc, cue, sizeof(cue) - 1u,
                                     sizeof(image), tracked_read, &reader));
    assert(psx_disc_read_sector_form2_ex(&disc, 0u, output, &subheader));
    assert(reader.calls == 1u);
    assert(reader.last_offset == 0u && reader.last_length == 2352u);
    assert(output[0] == image[24] && output[2323] == image[2347]);
    assert(subheader.file == 3u && subheader.channel == 7u);
    assert(subheader.submode == 0x24u && subheader.coding == 0x01u);

    /* Form 2 must not be exposed through the 2048-byte data-sector API. */
    assert(!psx_disc_read_sector(&disc, 0u, output));
    assert(reader.calls == 2u);

    reader.fail = true;
    memset(output, 0xa5, sizeof(output));
    subheader.file = 0x11u;
    subheader.channel = 0x22u;
    subheader.submode = 0x33u;
    subheader.coding = 0x44u;
    assert(!psx_disc_read_sector_form2_ex(&disc, 0u, output, &subheader));
    assert(reader.calls == 3u);
    for (size_t i = 0u; i < sizeof(output); ++i)
        assert(output[i] == 0xa5u);
    assert(subheader.file == 0x11u && subheader.channel == 0x22u);
    assert(subheader.submode == 0x33u && subheader.coding == 0x44u);
    psx_disc_unmount(&disc);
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
    test_mode2_form2_reader();
    puts("disc reader failure, bounds and XA Form 2 stream tests passed");
    return 0;
}
