/* Vorbis I. A packet never spans more than the fixed assembly budget. */
#include "internal.h"

enum
{
    MAX_N = 8192,
    HALF = MAX_N / 2,
    NODES = 262144,
    LOOKUPS = 524288,
    POINTS = 65
};

typedef struct book
{
    unsigned root, dim, entries, lookup, base, count, sequence;
    int32_t minimum, delta, lsp_min, lsp_delta;
} book;

typedef struct floor_config
{
    unsigned partitions, classes[31], dim[16], sub[16], master[16], multiplier, points, x[POINTS], order[POINTS];
    int books[16][8];
    unsigned poles, rate, bark, width, offset, count, list[16];
} floor_config;

typedef struct residue
{
    unsigned type, start, end, size, classes, phrase;
    int books[64][8];
} residue;

typedef struct mapping
{
    unsigned submaps, coupling, magnitude[256], mux[2], floor[16], residue[16];
} mapping;

typedef struct complex_value
{
    int32_t re, im;
} complex_value;

typedef struct ogg
{
    byte page[65307];
    unsigned serial, sequence, segment, offset, segments, last;
    uint64_t granule;
    int initialized, eos;
} ogg;

typedef struct vorbis
{
    ogg stream;
    byte packet[TAG_LIMIT];
    unsigned crc[256], sizes[2], previous, channels;
    book books[256];
    unsigned book_count, nodes, lookups;
    int tree[NODES][2];
    uint16_t values[LOOKUPS];
    floor_config floors[64];
    residue residues[64];
    mapping maps[64];
    unsigned modes, large[64], map[64];
    int32_t wave[2][MAX_N], tail[2][HALF], curve[2][HALF], sine[8193], window[2][HALF];
    complex_value fft[MAX_N];
    byte classification[2][MAX_N];
    unsigned holes;
    unsigned packets;
} vorbis;

static unsigned read_le(bits* b, unsigned n)
{
    if (n > b->end - b->at)
    {
        b->bad = 1;
        return 0;
    }
    unsigned x = 0, shift = 0;
    while (n)
    {
        unsigned left = 8 - b->at % 8, k = n < left ? n : left;
        x |= ((unsigned)(b->p[b->at / 8] >> (b->at % 8)) & ((1u << k) - 1)) << shift;
        b->at += k;
        n -= k;
        shift += k;
    }
    return x;
}

static unsigned ilog(unsigned x)
{
    unsigned n = 0;
    while (x)
    {
        n++;
        x >>= 1;
    }
    return n;
}

static int page(media* m, ogg* o)
{
    vorbis* v = m->state;
    byte* p = o->page;
    if (!fetch(m, m->pos, p, 27) || memcmp(p, "OggS", 4) || p[4] || !fetch(m, m->pos + 27, p + 27, p[26]))
    {
        return 0;
    }
    unsigned size = 27 + p[26], last = 0;
    for (unsigned i = 0; i < p[26]; i++)
    {
        size += p[27 + i];
        if (p[27 + i] != 255)
        {
            last = i + 1;
        }
    }
    unsigned header = 27 + p[26];
    if (!fetch(m, m->pos + header, p + header, size - header))
    {
        return 0;
    }
    unsigned crc = 0;
    for (unsigned i = 0; i < size; i++)
    {
        crc = (crc << 8) ^ v->crc[(crc >> 24) ^ (i >= 22 && i < 26 ? 0 : p[i])];
    }
    if (crc != le32(p + 22))
    {
        return 0;
    }
    unsigned serial = le32(p + 14), sequence = le32(p + 18);
    m->pos += size;
    if (o->initialized && serial != o->serial)
    {
        return -1;
    }
    if (o->initialized && sequence != o->sequence + 1)
    {
        v->holes++;
    }
    o->initialized = 1;
    o->serial = serial;
    o->sequence = sequence;
    o->segments = p[26];
    o->segment = 0;
    o->offset = 27 + p[26];
    o->last = last;
    o->granule = le32(p + 6) | ((uint64_t)le32(p + 10) << 32);
    o->eos = p[5] & 4;
    return 1;
}

static int packet(media* m, bits* b)
{
    vorbis* v = m->state;
    ogg* o = &v->stream;
    unsigned used = 0, skipped = 0;
    int discard = 0;
    for (unsigned pages = 0; pages < 1024; pages++)
    {
        if (o->segment == o->segments)
        {
            if (o->eos)
            {
                return 0;
            }
            int result;
            while (!(result = page(m, o)))
            {
                if (++m->pos >= m->size || ++skipped > FRAME_LIMIT)
                {
                    return 0;
                }
            }
            if (result < 0)
            {
                continue;
            }
            if (!(o->page[5] & 1))
            {
                discard = 0;
                used = 0;
            }
            else if (!used || skipped)
            {
                discard = 1;
            }
            if (!o->segments)
            {
                continue;
            }
        }
        while (o->segment < o->segments)
        {
            unsigned n = o->page[27 + o->segment++];
            if (n > TAG_LIMIT - used)
            {
                discard = 1;
            }
            if (!discard)
            {
                memcpy(v->packet + used, o->page + o->offset, n);
                used += n;
            }
            o->offset += n;
            if (n < 255)
            {
                if (!discard)
                {
                    *b = (bits){v->packet, 0, used * 8, 0};
                    return 1;
                }
                discard = 0;
                used = 0;
                v->holes++;
            }
        }
    }
    return 0;
}

/* Allocate the leftmost free prefix at or above each requested depth. */
static int insert(vorbis* v, int* available, unsigned length, unsigned symbol)
{
    unsigned depth = length;
    while (depth && !available[depth])
    {
        depth--;
    }
    if (!depth && !available[0])
    {
        return 0;
    }
    int slot = available[depth];
    available[depth] = 0;
    while (depth < length)
    {
        if (v->nodes >= NODES)
        {
            return 0;
        }
        int node = v->nodes++;
        v->tree[slot / 2][slot % 2] = node;
        slot = node * 2;
        available[++depth] = slot + 1;
    }
    v->tree[slot / 2][slot % 2] = -1 - (int)symbol;
    return 1;
}

static int32_t unpack_float(unsigned x, int fraction)
{
    int power = (int)(x >> 21 & 1023) - 788 + fraction;
    int64_t m = x & 2097151;
    if (power > 30)
    {
        return m ? (x >> 31 ? INT32_MIN : INT32_MAX) : 0;
    }
    if (power < -30)
    {
        return 0;
    }
    m = power >= 0 ? m << power : m >> -power;
    return clamp32(x >> 31 ? -m : m);
}

static unsigned radix(unsigned entries, unsigned dim)
{
    unsigned lo = 1, hi = entries + 1;
    while (hi > lo + 1)
    {
        unsigned k = (lo + hi) / 2;
        uint64_t value = 1;
        for (unsigned i = 0; i < dim && value <= entries; i++)
        {
            value *= k;
        }
        if (value <= entries)
        {
            lo = k;
        }
        else
        {
            hi = k;
        }
    }
    return lo;
}

static int read_book(vorbis* v, bits* b, book* c, unsigned* budget)
{
    if (read_le(b, 24) != 0x564342)
    {
        return 0;
    }
    c->dim = read_le(b, 16);
    c->entries = read_le(b, 24);
    if (!c->dim || c->dim > 256 || !c->entries || c->entries > *budget || v->nodes >= NODES)
    {
        return 0;
    }
    *budget -= c->entries;
    unsigned ordered = read_le(b, 1), sparse = ordered ? 0 : read_le(b, 1), length = ordered ? read_le(b, 5) + 1 : 0;
    int available[33] = {0};
    int parent = v->nodes++;
    available[0] = parent * 2;
    unsigned used = 0;
    for (unsigned i = 0; i < c->entries;)
    {
        if (sparse && !read_le(b, 1))
        {
            i++;
            continue;
        }
        unsigned n = ordered ? read_le(b, ilog(c->entries - i)) : 1;
        if (!ordered)
        {
            length = read_le(b, 5) + 1;
        }
        if (b->bad || length > 32 || n > c->entries - i)
        {
            return 0;
        }
        for (unsigned j = 0; j < n; j++)
        {
            if (!insert(v, available, length, i++))
            {
                return 0;
            }
        }
        used += n;
        length++;
    }
    if (!used)
    {
        return 0;
    }
    c->root = v->tree[parent][0];
    if (used == 1 && v->tree[c->root][0] < 0)
    {
        /* A book with one entry takes one bit, of either value. */
        v->tree[c->root][1] = v->tree[c->root][0];
    }
    c->lookup = read_le(b, 4);
    if (c->lookup > 2)
    {
        return 0;
    }
    if (c->lookup)
    {
        unsigned min = read_le(b, 32), delta = read_le(b, 32);
        c->minimum = unpack_float(min, 8);
        c->delta = unpack_float(delta, 8);
        c->lsp_min = unpack_float(min, 20);
        c->lsp_delta = unpack_float(delta, 20);
        unsigned width = 1 + read_le(b, 4);
        c->sequence = read_le(b, 1);
        c->count = c->lookup == 1 ? radix(c->entries, c->dim) : c->entries * c->dim;
        if (c->count > LOOKUPS - v->lookups)
        {
            return 0;
        }
        c->base = v->lookups;
        for (unsigned i = 0; i < c->count; i++)
        {
            v->values[v->lookups++] = read_le(b, width);
        }
    }
    return !b->bad;
}

static unsigned scalar(vorbis* v, bits* b, unsigned id)
{
    int node = v->books[id].root;
    while (node > 0 && !b->bad)
    {
        node = v->tree[node][read_le(b, 1)];
    }
    if (node >= 0 || b->bad)
    {
        b->bad = 1;
        return 0;
    }
    return -node - 1;
}

static int read_floor(vorbis* v, bits* b, floor_config* f)
{
    unsigned type = read_le(b, 16);
    if (!type)
    {
        f->poles = read_le(b, 8);
        f->rate = read_le(b, 16);
        f->bark = read_le(b, 16);
        f->width = read_le(b, 6);
        f->offset = read_le(b, 8);
        f->count = 1 + read_le(b, 4);
        for (unsigned i = 0; i < f->count; i++)
        {
            unsigned id = f->list[i] = read_le(b, 8);
            if (id >= v->book_count || !v->books[id].lookup)
            {
                return 0;
            }
        }
        return !b->bad && f->poles && f->rate && f->bark && f->width && f->width <= 32;
    }
    if (type != 1)
    {
        return 0;
    }
    f->partitions = read_le(b, 5);
    unsigned classes = 0;
    for (unsigned i = 0; i < f->partitions; i++)
    {
        unsigned c = f->classes[i] = read_le(b, 4);
        if (c >= classes)
        {
            classes = c + 1;
        }
    }
    for (unsigned i = 0; i < classes; i++)
    {
        f->dim[i] = read_le(b, 3) + 1;
        unsigned sub = f->sub[i] = read_le(b, 2);
        if (sub && (f->master[i] = read_le(b, 8)) >= v->book_count)
        {
            return 0;
        }
        for (unsigned j = 0; j < (1u << sub); j++)
        {
            unsigned code = read_le(b, 8);
            if (code > v->book_count)
            {
                return 0;
            }
            f->books[i][j] = (int)code - 1;
        }
    }
    f->multiplier = read_le(b, 2) + 1;
    unsigned width = read_le(b, 4);
    f->points = 2;
    f->x[1] = 1u << width;
    for (unsigned i = 0; i < f->partitions; i++)
    {
        for (unsigned j = 0; j < f->dim[f->classes[i]]; j++)
        {
            if (f->points >= POINTS)
            {
                return 0;
            }
            f->x[f->points++] = read_le(b, width);
        }
    }
    for (unsigned i = 0; i < f->points; i++)
    {
        unsigned j = i;
        while (j && f->x[f->order[j - 1]] > f->x[i])
        {
            f->order[j] = f->order[j - 1];
            j--;
        }
        if (j && f->x[f->order[j - 1]] == f->x[i])
        {
            return 0;
        }
        f->order[j] = i;
    }
    return !b->bad;
}

static int read_residue(vorbis* v, bits* b, residue* r)
{
    r->type = read_le(b, 16);
    r->start = read_le(b, 24);
    r->end = read_le(b, 24);
    r->size = 1 + read_le(b, 24);
    r->classes = 1 + read_le(b, 6);
    r->phrase = read_le(b, 8);
    if (r->type > 2 || r->phrase >= v->book_count)
    {
        return 0;
    }
    unsigned mask[64];
    for (unsigned i = 0; i < r->classes; i++)
    {
        mask[i] = read_le(b, 3);
        if (read_le(b, 1))
        {
            mask[i] += 8 * read_le(b, 5);
        }
    }
    for (unsigned i = 0; i < r->classes; i++)
    {
        for (unsigned pass = 0; pass < 8; pass++)
        {
            int id = mask[i] & (1u << pass) ? (int)read_le(b, 8) : -1;
            if (id >= 0 && ((unsigned)id >= v->book_count || !v->books[id].lookup))
            {
                return 0;
            }
            r->books[i][pass] = id;
        }
    }
    return !b->bad;
}

static int setup(vorbis* v, bits* b)
{
    unsigned budget = LOOKUPS;
    v->nodes = 1;
    v->book_count = read_le(b, 8) + 1;
    for (unsigned i = 0; i < v->book_count; i++)
    {
        if (!read_book(v, b, &v->books[i], &budget))
        {
            return 0;
        }
    }
    unsigned times = read_le(b, 6) + 1;
    for (unsigned i = 0; i < times; i++)
    {
        if (read_le(b, 16))
        {
            return 0;
        }
    }
    unsigned floors = read_le(b, 6) + 1;
    for (unsigned i = 0; i < floors; i++)
    {
        if (!read_floor(v, b, &v->floors[i]))
        {
            return 0;
        }
    }
    unsigned residues = read_le(b, 6) + 1;
    for (unsigned i = 0; i < residues; i++)
    {
        if (!read_residue(v, b, &v->residues[i]))
        {
            return 0;
        }
    }
    unsigned maps = read_le(b, 6) + 1;
    for (unsigned i = 0; i < maps; i++)
    {
        mapping* map = &v->maps[i];
        if (read_le(b, 16))
        {
            return 0;
        }
        map->submaps = read_le(b, 1) ? read_le(b, 4) + 1 : 1;
        map->coupling = read_le(b, 1) ? read_le(b, 8) + 1 : 0;
        for (unsigned j = 0; j < map->coupling; j++)
        {
            if (v->channels != 2)
            {
                return 0;
            }
            map->magnitude[j] = read_le(b, 1);
            if (map->magnitude[j] == read_le(b, 1))
            {
                return 0;
            }
        }
        if (read_le(b, 2))
        {
            return 0;
        }
        if (map->submaps > 1)
        {
            for (unsigned c = 0; c < v->channels; c++)
            {
                if ((map->mux[c] = read_le(b, 4)) >= map->submaps)
                {
                    return 0;
                }
            }
        }
        for (unsigned j = 0; j < map->submaps; j++)
        {
            read_le(b, 8);
            map->floor[j] = read_le(b, 8);
            map->residue[j] = read_le(b, 8);
            if (map->floor[j] >= floors || map->residue[j] >= residues)
            {
                return 0;
            }
        }
    }
    v->modes = 1 + read_le(b, 6);
    for (unsigned i = 0; i < v->modes; i++)
    {
        v->large[i] = read_le(b, 1);
        if (read_le(b, 32) || (v->map[i] = read_le(b, 8)) >= maps)
        {
            return 0;
        }
    }
    return read_le(b, 1) && !b->bad;
}

/* 140 dB in 256 equal steps, Q31. */
static const int32_t gain[256] = {
    229,        244,        259,        276,        294,        313,        334,        355,        378,
    403,        429,        457,        487,        518,        552,        588,        626,        667,
    710,        756,        806,        858,        914,        973,        1036,       1104,       1175,
    1252,       1333,       1420,       1512,       1610,       1715,       1826,       1945,       2072,
    2206,       2350,       2502,       2665,       2838,       3023,       3219,       3428,       3651,
    3888,       4141,       4410,       4696,       5002,       5327,       5673,       6042,       6434,
    6852,       7298,       7772,       8277,       8815,       9388,       9998,       10647,      11339,
    12076,      12861,      13697,      14587,      15535,      16544,      17619,      18764,      19984,
    21283,      22666,      24139,      25707,      27378,      29157,      31052,      33070,      35219,
    37507,      39945,      42541,      45305,      48249,      51385,      54724,      58281,      62068,
    66101,      70397,      74972,      79844,      85033,      90559,      96444,      102711,     109386,
    116494,     124065,     132127,     140714,     149858,     159597,     169968,     181014,     192777,
    205305,     218646,     232855,     247988,     264103,     281266,     299544,     319010,     339742,
    361820,     385333,     410374,     437042,     465444,     495691,     527904,     562210,     598746,
    637656,     679094,     723225,     770225,     820278,     873584,     930355,     990815,     1055203,
    1123776,    1196806,    1274581,    1357410,    1445622,    1539567,    1639617,    1746168,    1859644,
    1980494,    2109198,    2246266,    2392241,    2547702,    2713266,    2889589,    3077371,    3277356,
    3490337,    3717159,    3958721,    4215981,    4489959,    4781742,    5092486,    5423425,    5775869,
    6151218,    6550959,    6976677,    7430061,    7912908,    8427133,    8974776,    9558007,    10179141,
    10840639,   11545124,   12295392,   13094415,   13945364,   14851613,   15816754,   16844616,   17939274,
    19105069,   20346624,   21668863,   23077027,   24576703,   26173835,   27874759,   29686218,   31615395,
    33669942,   35858004,   38188260,   40669948,   43312910,   46127627,   49125260,   52317697,   55717595,
    59338439,   63194585,   67301325,   71674945,   76332786,   81293321,   86576219,   92202430,   98194263,
    104575480,  111371384,  118608924,  126316800,  134525578,  143267808,  152578157,  162493546,  173053292,
    184299270,  196276075,  209031201,  222615226,  237082018,  252488944,  268897098,  286371547,  304981584,
    324801006,  345908405,  368387483,  392327378,  417823022,  444975516,  473892533,  504688740,  537486258,
    572415144,  609613906,  649230053,  691420681,  736353093,  784205467,  835167557,  889441451,  947242369,
    1008799516, 1074356994, 1144174766, 1218529690, 1297716616, 1382049555, 1471862923, 1567512870, 1669378690,
    1777864325, 1893399968, 2016443768, 2147483647
};

static int render(vorbis* v, bits* b, floor_config* f, int32_t* curve, unsigned n)
{
    static const unsigned ranges[] = {256, 128, 86, 64};
    unsigned range = ranges[f->multiplier - 1], width = ilog(range - 1);
    if (!read_le(b, 1))
    {
        return 0;
    }
    unsigned y[POINTS], active[POINTS] = {1, 1};
    y[0] = read_le(b, width);
    y[1] = read_le(b, width);
    if (y[0] >= range || y[1] >= range)
    {
        b->bad = 1;
        return 0;
    }
    unsigned at = 2;
    for (unsigned i = 0; i < f->partitions; i++)
    {
        unsigned cl = f->classes[i], sub = f->sub[cl];
        unsigned code = sub ? scalar(v, b, f->master[cl]) : 0;
        for (unsigned j = 0; j < f->dim[cl]; j++)
        {
            int id = f->books[cl][code & ((1u << sub) - 1)];
            y[at++] = id < 0 ? 0 : scalar(v, b, id);
            code >>= sub;
        }
    }
    for (unsigned i = 2; i < at; i++)
    {
        unsigned low = 0, high = 1;
        for (unsigned j = 2; j < i; j++)
        {
            if (f->x[j] < f->x[i] && f->x[j] > f->x[low])
            {
                low = j;
            }
            if (f->x[j] > f->x[i] && f->x[j] < f->x[high])
            {
                high = j;
            }
        }
        int prediction =
            (int)y[low] + ((int)y[high] - (int)y[low]) * (int)(f->x[i] - f->x[low]) / (int)(f->x[high] - f->x[low]);
        int value = y[i], upper = (int)range - prediction;
        if (value)
        {
            active[low] = active[high] = active[i] = 1;
        }
        int result;
        if (value >= 2 * (upper < prediction ? upper : prediction))
        {
            result = upper > prediction ? value : ((int)range - 1 - value);
        }
        else
        {
            result = prediction + ((value & 1) ? -(value + 1) / 2 : value / 2);
        }
        if (result < 0 || result >= (int)range)
        {
            b->bad = 1;
            return 0;
        }
        y[i] = result;
    }
    unsigned x = 0;
    int level = y[0] * f->multiplier;
    for (unsigned j = 1; j < at && x < n; j++)
    {
        unsigned i = f->order[j];
        if (!active[i])
        {
            continue;
        }
        int next = y[i] * f->multiplier;
        unsigned end = f->x[i];
        for (unsigned k = x; k < end && k < n; k++)
        {
            curve[k] = gain[level + (next - level) * (int)(k - x) / (int)(end - x)];
        }
        level = next;
        x = end;
    }
    while (x < n)
    {
        curve[x++] = gain[level];
    }
    return 1;
}

static void partition(vorbis* v, bits* b, residue* r, book* c, int32_t** channels, unsigned count, unsigned offset)
{
    unsigned step = r->type ? 1 : r->size / c->dim;
    unsigned words = r->type ? (r->size + c->dim - 1) / c->dim : step;
    for (unsigned i = 0; i < words && !b->bad; i++)
    {
        unsigned code = scalar(v, b, c - v->books);
        if (b->bad)
        {
            return;
        }
        int32_t last = 0;
        for (unsigned j = 0; j < c->dim; j++)
        {
            unsigned pos = r->type ? i * c->dim + j : i + step * j;
            if (pos >= r->size)
            {
                break;
            }
            unsigned index = c->lookup == 1 ? code % c->count : code * c->dim + j;
            if (c->lookup == 1)
            {
                code /= c->count;
            }
            int64_t addition = (int64_t)c->minimum + last + (int64_t)v->values[c->base + index] * c->delta;
            if (c->sequence)
            {
                last = clamp32(addition);
            }
            pos += offset;
            int32_t* x = &channels[pos % count][pos / count];
            *x = clamp32(*x + addition);
        }
    }
}

static void residue_passes(
    vorbis* v,
    bits* b,
    residue* r,
    int32_t** channels,
    unsigned count,
    unsigned* use,
    unsigned n
)
{
    unsigned vectors = count, stride = 1;
    if (r->type == 2)
    {
        stride = count;
        n *= count;
        vectors = 1;
        use[0] |= count == 2 && use[1];
    }
    unsigned end = r->end < n ? r->end : n;
    if (r->start >= end)
    {
        return;
    }
    unsigned parts = (end - r->start) / r->size, dim = v->books[r->phrase].dim;
    for (unsigned pass = 0; pass < 8 && !b->bad; pass++)
    {
        for (unsigned i = 0; i < parts && !b->bad; i += dim)
        {
            if (!pass)
            {
                for (unsigned c = 0; c < vectors; c++)
                {
                    if (use[c])
                    {
                        unsigned symbol = scalar(v, b, r->phrase);
                        for (unsigned j = dim; j; j--)
                        {
                            if (i + j <= parts)
                            {
                                v->classification[c][i + j - 1] = symbol % r->classes;
                            }
                            symbol /= r->classes;
                        }
                    }
                }
            }
            for (unsigned j = i; j < i + dim && j < parts && !b->bad; j++)
            {
                for (unsigned c = 0; c < vectors; c++)
                {
                    if (use[c])
                    {
                        int id = r->books[v->classification[c][j]][pass];
                        if (id >= 0)
                        {
                            partition(v, b, r, &v->books[id], channels + c, stride, r->start + j * r->size);
                        }
                    }
                }
            }
        }
    }
}

static int32_t sine(vorbis* v, unsigned phase)
{
    unsigned x = phase & 16383;
    int32_t value = v->sine[x > 8192 ? 16384 - x : x];
    return phase & 16384 ? -value : value;
}

static void initialize(vorbis* v)
{
    int64_t s = 0, c = 1 << 30;
    for (int i = 0; i <= 8192; i++)
    {
        v->sine[i] = s;
        int64_t next = (s * 1073741804 + c * 205887 + (1 << 29)) >> 30;
        c = (c * 1073741804 - s * 205887 + (1 << 29)) >> 30;
        s = next;
    }
    for (int i = 0; i < 2; i++)
    {
        unsigned size = v->sizes[i];
        for (unsigned j = 0; j < size / 2; j++)
        {
            int64_t value = sine(v, (2 * j + 1) * (8192 / size));
            v->window[i][j] = sine(v, (value * value + (INT64_C(1) << 46)) >> 47);
        }
    }
}

static complex_value rotate(vorbis* v, complex_value z, unsigned phase)
{
    int64_t s = sine(v, phase), c = sine(v, phase + 8192);
    return (complex_value){clamp32((z.re * c - z.im * s) >> 30), clamp32((z.re * s + z.im * c) >> 30)};
}

/* A phase shift on either side of a zero-padded FFT gives the inverse MDCT. */
static void inverse(vorbis* v, int32_t* x, int32_t* curve, unsigned n)
{
    complex_value* a = v->fft;
    unsigned unit = 8192 / n;
    for (unsigned i = 0, j = 0; i < n; i++)
    {
        int32_t line = i < n / 2 ? clamp32(((int64_t)x[i] * curve[i]) >> 15) : 0;
        a[j] = rotate(v, (complex_value){line, 0}, 2 * i * unit);
        unsigned bit = n / 2;
        while (j & bit)
        {
            j ^= bit;
            bit >>= 1;
        }
        j |= bit;
    }
    for (unsigned size = 2; size <= n; size *= 2)
    {
        unsigned half = size / 2;
        for (unsigned i = 0; i < n; i += size)
        {
            for (unsigned j = 0; j < half; j++)
            {
                complex_value u = a[i + j], w = rotate(v, a[i + j + half], j * (32768 / size));
                a[i + j] = (complex_value){clamp32((int64_t)u.re + w.re), clamp32((int64_t)u.im + w.im)};
                a[i + j + half] = (complex_value){clamp32((int64_t)u.re - w.re), clamp32((int64_t)u.im - w.im)};
            }
        }
    }
    for (unsigned i = 0; i < n; i++)
    {
        unsigned k = i + n / 4;
        x[i] = rotate(v, a[k % n], (2 * k + 1) * unit).re;
    }
}

static unsigned angle(vorbis* v, unsigned slope)
{
    unsigned phase = 0;
    for (unsigned bit = 4096; bit; bit >>= 1)
    {
        unsigned a = phase + bit;
        if ((int64_t)sine(v, a) * 65536 < (int64_t)sine(v, 8192 + a) * slope)
        {
            phase = a;
        }
    }
    return phase;
}

static unsigned bark(vorbis* v, unsigned hz)
{
    return 1310 * angle(v, (uint64_t)hz * 4849664 / 100000) + 224 * angle(v, (uint64_t)hz * hz * 12124 / 10000000)
           + hz * 52;
}

static uint64_t root(uint64_t square)
{
    uint64_t r = 0;
    for (uint64_t bit = UINT64_C(1) << 31; bit; bit >>= 1)
    {
        if ((r + bit) * (r + bit) <= square)
        {
            r += bit;
        }
    }
    return r;
}

/* Floor zero uses a line spectral pair filter on the Bark scale. */
static int lsp(vorbis* v, bits* b, floor_config* f, int32_t* curve, unsigned n)
{
    unsigned amplitude = read_le(b, f->width);
    if (!amplitude)
    {
        return 0;
    }
    unsigned selection = read_le(b, ilog(f->count));
    if (selection >= f->count)
    {
        b->bad = 1;
        return 0;
    }
    unsigned id = f->list[selection];
    book* c = &v->books[id];
    int32_t poles[256], base = 0;
    for (unsigned i = 0; i < f->poles;)
    {
        unsigned code = scalar(v, b, id);
        if (b->bad)
        {
            return 0;
        }
        int32_t last = 0, x = 0;
        for (unsigned j = 0; j < c->dim && i < f->poles; j++)
        {
            unsigned k = c->lookup == 1 ? code % c->count : code * c->dim + j;
            if (c->lookup == 1)
            {
                code /= c->count;
            }
            int64_t value = (int64_t)c->lsp_min + last + (int64_t)c->lsp_delta * v->values[c->base + k];
            if (c->sequence)
            {
                last = clamp32(value);
            }
            x = clamp32(value + base);
            poles[i++] = sine(v, 8192 + (int)((int64_t)x * 5215 >> 20)) >> 10;
        }
        base = x;
    }
    uint64_t level = (uint64_t)amplitude * f->offset * 65536 / ((UINT64_C(1) << f->width) - 1);
    unsigned full = bark(v, f->rate / 2);
    if (!full)
    {
        return 0;
    }
    unsigned previous = UINT32_MAX;
    int32_t value = 0;
    for (unsigned i = 0; i < n; i++)
    {
        unsigned bin = (uint64_t)bark(v, f->rate * i / (2 * n)) * f->bark / full;
        if (bin >= f->bark)
        {
            bin = f->bark - 1;
        }
        if (bin != previous)
        {
            previous = bin;
            int64_t w = sine(v, 8192 + 16384 * bin / f->bark) >> 10;
            if (w > 1048576)
            {
                w = 1048576;
            }
            if (w < -1048576)
            {
                w = -1048576;
            }
            int64_t p = 1048576, q = 1048576;
            for (unsigned j = 0; j < f->poles; j++)
            {
                int64_t* factor = (j & 1) ? &p : &q;
                *factor = clamp32((*factor * (poles[j] - w)) >> 19);
            }
            uint64_t a = (uint64_t)(p * p) >> 20, d = (uint64_t)(q * q) >> 20;
            uint64_t square =
                f->poles & 1 ? a * (1048576 - (w * w >> 20)) + d * 262144 : (a * (1048576 - w) + d * (1048576 + w)) / 2;
            uint64_t magnitude = root(square);
            int64_t db = (magnitude ? (int64_t)(level * 1048576 / magnitude) : INT32_MAX) - (int64_t)f->offset * 65536;
            int64_t index = 255 * 65536 + db * 256 / 140;
            if (index <= 0)
            {
                value = 0;
            }
            else if (index >= 255 * 65536)
            {
                value = INT32_MAX;
            }
            else
            {
                int k = index >> 16;
                value = gain[k] + ((gain[k + 1] - gain[k]) * (index & 65535) >> 16);
            }
        }
        curve[i] = value;
    }
    return 1;
}

static int block(media* m, bits* b)
{
    vorbis* v = m->state;
    if (read_le(b, 1))
    {
        return -1;
    }
    unsigned mode = read_le(b, ilog(v->modes - 1));
    if (mode >= v->modes)
    {
        return -1;
    }
    unsigned large = v->large[mode], n = v->sizes[large], left = large ? read_le(b, 1) : 0,
             right = large ? read_le(b, 1) : 0;
    mapping* map = &v->maps[v->map[mode]];
    unsigned floor_on[2] = {0};
    memset(v->wave, 0, sizeof v->wave);
    for (unsigned c = 0; c < v->channels; c++)
    {
        floor_config* f = &v->floors[map->floor[map->mux[c]]];
        floor_on[c] = f->poles ? lsp(v, b, f, v->curve[c], n / 2) : render(v, b, f, v->curve[c], n / 2);
    }
    if (b->bad)
    {
        return -1;
    }
    for (unsigned sub = 0; sub < map->submaps; sub++)
    {
        int32_t* channels[2];
        unsigned count = 0, use[2] = {0};
        for (unsigned c = 0; c < v->channels; c++)
        {
            if (map->mux[c] == sub)
            {
                channels[count] = v->wave[c];
                use[count++] = floor_on[c] || (map->coupling && floor_on[1 - c]);
            }
        }
        if (count)
        {
            residue_passes(v, b, &v->residues[map->residue[sub]], channels, count, use, n / 2);
        }
    }
    for (unsigned i = map->coupling; i; i--)
    {
        int32_t* magnitude = v->wave[map->magnitude[i - 1]];
        int32_t* angle = v->wave[1 - map->magnitude[i - 1]];
        for (unsigned j = 0; j < n / 2; j++)
        {
            int64_t a = angle[j], mag = magnitude[j];
            angle[j] = clamp32(a > 0 ? (mag > 0 ? mag - a : mag + a) : mag);
            magnitude[j] = clamp32(a > 0 ? mag : (mag > 0 ? mag + a : mag - a));
        }
    }
    unsigned prev = v->previous, frames = prev ? (prev + n) / 4 : 0;
    for (unsigned c = 0; c < v->channels; c++)
    {
        int32_t* x = v->wave[c];
        if (floor_on[c])
        {
            inverse(v, x, v->curve[c], n);
        }
        else
        {
            memset(x, 0, n * sizeof *x);
        }
        for (unsigned side = 0; side < 2; side++)
        {
            unsigned which = side ? right : left, width = v->sizes[which] / 2, offset = n / 4 - width / 2;
            for (unsigned j = 0; j < offset + width; j++)
            {
                unsigned k = side ? n - 1 - j : j;
                x[k] = j < offset ? 0 : (int32_t)(((int64_t)x[k] * v->window[which][j - offset]) >> 30);
            }
        }
        for (unsigned j = 0; j < frames; j++)
        {
            int64_t y = j < prev / 2 ? v->tail[c][j] : 0;
            if (j + n / 2 >= frames)
            {
                y += x[j + n / 2 - frames];
            }
            m->pcm[2 * j + c] = clip((y + 256) >> 9);
        }
        memcpy(v->tail[c], x + n / 2, n / 2 * sizeof *x);
    }
    if (v->channels == 1)
    {
        for (unsigned j = 0; j < frames; j++)
        {
            m->pcm[2 * j + 1] = m->pcm[2 * j];
        }
    }
    v->previous = n;
    return frames;
}

static int decode(media* m)
{
    vorbis* v = m->state;
    bits b;
    for (unsigned i = 0; i < 64 && packet(m, &b); i++)
    {
        if (v->holes)
        {
            m->errors += v->holes;
            v->holes = 0;
            v->previous = 0;
            v->packets = 2;
            unsigned silence = v->sizes[1] / 2;
            if (v->stream.segment == v->stream.last && v->stream.granule > m->done - m->skip
                && v->stream.granule - (m->done - m->skip) <= BLOCK)
            {
                silence = v->stream.granule - (m->done - m->skip);
            }
            block(m, &b);
            memset(m->pcm, 0, silence * 4);
            return silence;
        }
        int n = block(m, &b);
        if (v->packets < 2 && ++v->packets == 2 && n > 0 && !v->stream.eos && v->stream.segment == v->stream.last)
        {
            uint64_t end = v->stream.granule;
            if (end < (unsigned)n)
            {
                memmove(m->pcm, m->pcm + 2 * (n - end), end * 4);
                n = end;
            }
        }
        if (n < 0)
        {
            n = v->previous / 2;
            memset(m->pcm, 0, n * 4);
            v->previous = 0;
            m->errors++;
        }
        if (n)
        {
            return n;
        }
    }
    return 0;
}

static uint64_t restart(media* m, uint64_t frame)
{
    vorbis* v = m->state;
    unsigned serial = v->stream.serial;
    v->previous = v->holes = v->packets = 0;
    ogg* o = &v->stream;
    uint64_t low = m->start, high = m->size, best = 0;
    /* The last complete packet of the preceding page primes overlap. */
    for (unsigned round = 0; round < 32 && low < high && frame; round++)
    {
        uint64_t mid = low + (high - low) / 2;
        m->pos = mid;
        o->initialized = 0;
        while (m->pos < high && m->pos - mid < 65307)
        {
            uint64_t at = m->pos;
            if (!page(m, o))
            {
                m->pos++;
                continue;
            }
            if (o->serial != serial || !o->granule || o->granule > frame || o->eos)
            {
                break;
            }
            low = m->pos;
            if (o->last)
            {
                unsigned first = o->last - 1;
                while (first && o->page[26 + first] == 255)
                {
                    first--;
                }
                if (first || !(o->page[5] & 1))
                {
                    best = at;
                }
            }
            break;
        }
        if (low <= mid)
        {
            high = mid;
        }
    }
    o->initialized = 0;
    v->holes = 0;
    if (best)
    {
        m->pos = best;
        if (page(m, o) > 0 && o->last && o->granule <= frame)
        {
            unsigned first = o->last - 1;
            while (first && o->page[26 + first] == 255)
            {
                first--;
            }
            while (o->segment < first)
            {
                o->offset += o->page[27 + o->segment++];
            }
            v->packets = 2;
            return frame - o->granule;
        }
    }
    memset(o, 0, sizeof *o);
    m->pos = 0;
    bits b;
    for (int i = 0; i < 3; i++)
    {
        if (!packet(m, &b))
        {
            m->pos = m->size;
            break;
        }
    }
    return frame;
}

int vorbis_open(media* m)
{
    vorbis* v = m->state = calloc(1, sizeof(vorbis));
    if (!v)
    {
        return 0;
    }
    for (unsigned i = 0; i < 256; i++)
    {
        unsigned x = i << 24;
        for (int j = 0; j < 8; j++)
        {
            x = (x << 1) ^ ((x >> 31) * 0x04c11db7u);
        }
        v->crc[i] = x;
    }
    for (int i = 0; i < 3; i++)
    {
        bits b;
        if (!packet(m, &b) || b.end < 56 || v->packet[0] != 1 + 2 * i || memcmp(v->packet + 1, "vorbis", 6))
        {
            return 0;
        }
        byte* p = v->packet + 7;
        if (!i)
        {
            if (b.end != 240 || le32(p) || !p[4] || p[4] > 2 || !(p[22] & 1))
            {
                return 0;
            }
            v->channels = m->info.channels = p[4];
            m->info.rate = le32(p + 5);
            v->sizes[0] = 1u << (p[21] & 15);
            v->sizes[1] = 1u << (p[21] >> 4);
            if (v->sizes[0] < 64 || v->sizes[1] > MAX_N || v->sizes[0] > v->sizes[1])
            {
                return 0;
            }
        }
        else if (i == 1)
        {
            comments(m, p, b.end / 8 - 7);
        }
        else
        {
            b.at = 56;
            if (!setup(v, &b))
            {
                return 0;
            }
        }
    }
    if (v->holes)
    {
        return 0;
    }
    uint64_t pos = m->start = m->pos;
    /* Inspect the final page without walking the packet stream. */
    ogg* last = calloc(1, sizeof *last);
    if (last)
    {
        m->pos = m->size > 65307 ? m->size - 65307 : 0;
        while (m->pos + 27 <= m->size)
        {
            if (!page(m, last))
            {
                m->pos++;
                continue;
            }
            if (last->serial == v->stream.serial && last->granule <= (UINT64_C(1) << 40))
            {
                m->info.frames = last->granule;
            }
        }
        free(last);
        m->pos = pos;
        v->holes = 0;
    }
    initialize(v);
    m->restart = restart;
    m->decode = decode;
    return 1;
}
