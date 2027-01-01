/* Single-ink tiles. Each row is twelve bits, leftmost pixel first. */
static const uint16_t* pictogram(uint32_t cp)
{
    static const uint16_t smile[] =
        {0x1f8, 0x606, 0x402, 0x894, 0x894, 0x801, 0x909, 0x891, 0x462, 0x402, 0x606, 0x1f8};
    static const uint16_t grin[] = {0x1f8, 0x606, 0x402, 0x894, 0x894, 0x801, 0xbfd, 0x909, 0x4f2, 0x462, 0x606, 0x1f8};
    static const uint16_t laugh[] =
        {0x1f8, 0x606, 0x402, 0x999, 0xa65, 0x801, 0x9f9, 0xd0b, 0x6f6, 0x462, 0x606, 0x1f8};
    static const uint16_t love[] = {0x1f8, 0x606, 0x402, 0xad5, 0xbdd, 0x909, 0x801, 0x909, 0x492, 0x462, 0x606, 0x1f8};
    static const uint16_t sad[] = {0x1f8, 0x606, 0x402, 0x891, 0x891, 0x805, 0x805, 0x861, 0x492, 0x402, 0x606, 0x1f8};
    static const uint16_t heart[] = {0, 0x306, 0x78f, 0xfff, 0xfff, 0x7fe, 0x7fe, 0x3fc, 0x1f8, 0xf0, 0x60, 0};
    static const uint16_t thumb[] = {0x60, 0x90, 0x90, 0x110, 0x21e, 0xe01, 0xa01, 0xa0e, 0xa02, 0xa0c, 0xa04, 0xff8};
    static const uint16_t fire[] = {0x80, 0xc0, 0xe0, 0x1e8, 0x1f8, 0x3fc, 0x7fe, 0x79e, 0x71e, 0x30c, 0x108, 0x90};
    static const uint16_t star[] = {0x60, 0x60, 0xf0, 0xf0, 0xfff, 0x7fe, 0x3fc, 0x1f8, 0x3fc, 0x39c, 0x30c, 0x204};
    static const uint16_t spark[] = {0x208, 0x71c, 0x208, 0x20, 0x20, 0x70, 0xf8, 0x3fe, 0xf8, 0x470, 0xe20, 0x420};
    static const uint16_t rocket[] = {0xf, 0x31, 0x41, 0x8d, 0x10a, 0x722, 0xa44, 0x488, 0x310, 0x928, 0x62c, 0xc20};
    static const uint16_t person[] = {0xf0, 0x108, 0x204, 0x204, 0x204, 0x108, 0xf0, 0, 0x3fc, 0x402, 0x801, 0xfff};
    static const uint16_t computer[] = {0, 0x7fe, 0x402, 0x502, 0x482, 0x53a, 0x402, 0x7fe, 0, 0xfff, 0x7fe, 0};
    static const uint16_t check[] = {0, 0, 0x003, 0x006, 0x00c, 0x018, 0xc30, 0x660, 0x3c0, 0x180, 0, 0};
    static const uint16_t party[] = {0x82, 0x24, 0x120, 0x202, 0x307, 0x288, 0x4c0, 0x460, 0x930, 0x998, 0xa7c, 0xf00};
    switch (cp)
    {
        case 0x1f642:
        case 0x1f60a:
        case 0x1f609:
        case 0x263a:
            return smile;
        case 0x1f600:
        case 0x1f601:
        case 0x1f603:
        case 0x1f604:
            return grin;
        case 0x1f602:
        case 0x1f923:
        case 0x1f606:
            return laugh;
        case 0x1f60d:
        case 0x1f970:
            return love;
        case 0x1f641:
        case 0x1f622:
        case 0x1f62d:
            return sad;
        case 0x2764:
        case 0x1f499:
        case 0x1f49a:
        case 0x1f49b:
        case 0x1f49c:
        case 0x1f5a4:
        case 0x1f90d:
        case 0x1f90e:
        case 0x1f9e1:
            return heart;
        case 0x1f44d:
            return thumb;
        case 0x1f525:
            return fire;
        case 0x2b50:
        case 0x1f31f:
            return star;
        case 0x2728:
            return spark;
        case 0x1f680:
            return rocket;
        case 0x1f468:
        case 0x1f469:
        case 0x1f9d1:
        case 0x1f467:
        case 0x1f466:
            return person;
        case 0x1f4bb:
            return computer;
        case 0x2705:
            return check;
        case 0x1f389:
            return party;
        default:
            return NULL;
    }
}

#define FLAG_BASE 0x110000u
#define KEY_BASE 0x110400u
#define TILE_FONT UINT16_MAX

/* Three by five miniature capitals, shared by country and scalar labels. */
static void tile_label(gui_canvas* canvas, int x, int y, int width, int height, uint32_t id, uint32_t rgb)
{
    static const uint16_t alphabet[] = {0x7b6f, 0x2c97, 0x73e7, 0x73cf, 0x5bc9, 0x79cf, 0x79ef, 0x7249, 0x7bef, 0x7bcf,
                                        0x2bed, 0x6bae, 0x7927, 0x6b6e, 0x79e7, 0x79e4, 0x796f, 0x5bed, 0x7497, 0x124e,
                                        0x5bad, 0x4927, 0x5fed, 0x5ffd, 0x7b6f, 0x7be4, 0x7b7b, 0x6bad, 0x79cf, 0x7492,
                                        0x5b6f, 0x5b6a, 0x5bfd, 0x5aad, 0x5a92, 0x72a7, 0x5f7d, 0x2fba};
    unsigned label[6];
    int digits;
    if (id >= KEY_BASE)
    {
        digits = 1;
        unsigned key = id - KEY_BASE;
        label[0] = key == '#' ? 36 : key == '*' ? 37 : key - '0';
    }
    else if (id >= FLAG_BASE)
    {
        digits = 2;
        label[0] = 10 + (id - FLAG_BASE) / 26;
        label[1] = 10 + (id - FLAG_BASE) % 26;
    }
    else
    {
        digits = id > 0xffff ? 6 : 4;
        for (int i = digits; i--; id >>= 4)
        {
            label[i] = id & 15;
        }
    }
    int cols = digits <= 2 ? digits : digits == 6 && width >= 13 ? 3 : 2;
    int rows = digits / cols;
    int sx = (width - 1) / (4 * cols), sy = (height - 1) / (6 * rows);
    int scale = sx < sy ? sx : sy;
    if (scale < 1)
    {
        scale = 1;
    }
    if (width >= (cols * 4 + 1) * scale)
    {
        gui_frame(canvas, x, y, width, height, scale, rgb);
    }
    else
    {
        /* A seven-pixel terminal column needs all seven for two digits. */
        gui_fill(canvas, x, y, width, 1, rgb);
        gui_fill(canvas, x, y + height - 1, width, 1, rgb);
    }
    x += (width - (cols * 4 - 1) * scale) / 2;
    y += (height - (rows * 6 - 1) * scale) / 2;
    for (int i = 0; i < digits; i++)
    {
        for (int bit = 0; bit < 15; bit++)
        {
            if (alphabet[label[i]] & (0x4000 >> bit))
            {
                gui_fill(
                    canvas,
                    x + (i % cols * 4 + bit % 3) * scale,
                    y + (i / cols * 6 + bit / 3) * scale,
                    scale,
                    scale,
                    rgb
                );
            }
        }
    }
}

static void draw_tile(gui_canvas* canvas, int x, int baseline, int width, int em, uint32_t id, uint32_t rgb)
{
    const uint16_t* rows = pictogram(id);
    if (!rows)
    {
        int h = em < 15 ? 15 : em;
        if (width < 13 && id > 0xffff && id < FLAG_BASE && h < 19)
        {
            h = 19;
        }
        tile_label(canvas, x, baseline - (h + em) / 2 + em / 6, width, h, id, rgb);
        return;
    }
    int size = width < em ? width : em;
    int top = baseline - size / 2 - em / 3;
    x += (width - size) / 2;
    for (int row = 0; row < size; row++)
    {
        unsigned bits = rows[(row * 12 + 6) / size];
        for (int col = 0; col < size; col++)
        {
            if (bits & (0x800 >> ((col * 12 + 6) / size)))
            {
                gui_fill(canvas, x + col, top + row, 1, 1, rgb);
            }
        }
    }
}
