#include <assert.h>

#include "../altscreen_render/vehicle_card.h"

static int parse_card(long long now, int limit, vehicle_card_t *card) {
    FILE *file = tmpfile();
    assert(file != NULL);
    fprintf(file, "5 10000 2 0 14 0 %d 0 0 0 0 0 0 0 0 0 -9999999\n", limit);
    rewind(file);
    int ok = vehicle_card_read(file, now, card);
    fclose(file);
    return ok;
}

int main(void) {
    vehicle_card_t card;
    assert(parse_card(15000, 20, &card));
    vehicle_card_layout_t layout = vehicle_card_layout(&card, 1440);
    assert(layout.yandex_limit == 20 && layout.width == 56 && layout.height == 56);
    assert(layout.x + layout.width / 2 == 1070 && layout.y + layout.height == 351);

    unsigned char pixels[56 * 56 * 4] = {0};
    vehicle_card_raster(pixels, &layout);
    assert(pixels[3] == 0);
    const unsigned char *rim = pixels + 4 * (2 * 56 + 28);
    assert(rim[0] == 235 && rim[1] == 49 && rim[2] == 34 && rim[3] == 255);
    const unsigned char *interior = pixels + 4 * (8 * 56 + 28);
    assert(interior[0] == 255 && interior[1] == 255 && interior[2] == 255 && interior[3] == 255);

    assert(!parse_card(15001, 20, &card));
    assert(!parse_card(9999, 20, &card));
    assert(!parse_card(10000, 0, &card));
    assert(!parse_card(10000, 200, &card));
    return 0;
}
