/* Binary fixtures on stdin from image_tests.py. Exercise exact input lengths
 * so that ASan also catches reads just past a truncated file. */
#include "../../lib/image/image.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned cases, mutations;
static uint32_t seed = 0x1492a3b9u;

static uint32_t random_word(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static void fuzz(const unsigned char* data, size_t n, int mutate)
{
    unsigned char* copy = malloc(n ? n : 1);
    assert(copy);
    memcpy(copy, data, n);
    if (mutate && n)
    {
        unsigned times = 1 + random_word() % 6;
        while (times--)
        {
            copy[random_word() % n] ^= 1u << (random_word() % 8);
        }
    }
    image im;
    if (!image_decode(&im, copy, n))
    {
        assert(im.pixels && im.cols && im.rows && im.cols * im.rows <= IMAGE_PIXEL_LIMIT);
        for (int i = 0; i < 6 && im.delay_ms; i++)
        {
            if (image_next(&im) <= 0)
            {
                break;
            }
        }
    }
    image_free(&im);
    free(copy);
    mutations++;
}

static unsigned word(void)
{
    unsigned char p[4];
    assert(fread(p, 1, 4, stdin) == 4);
    return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3];
}

int main(void)
{
    image im;
    assert(image_decode(&im, "", IMAGE_FILE_LIMIT + 1));
    assert(image_probe("P3 notes", 8) == IMAGE_UNKNOWN && image_probe("P3\n# x", 6) == IMAGE_PNM);
    for (;;)
    {
        unsigned n = word();
        if (!n)
        {
            break;
        }
        unsigned w = word(), h = word(), orientation = word(), step = word(), frames = word(), mutate = word();
        unsigned char* data = malloc(n);
        assert(data && fread(data, 1, n, stdin) == n);
        if (frames == UINT32_MAX)
        {
            fuzz(data, n, 0);
            free(data);
            continue;
        }
        int error = image_decode(&im, data, n);
        cases++;
        if (!!error != !frames)
        {
            fprintf(stderr, "fixture %u: decode=%d, expected %u frames\n", cases, error, frames);
        }
        assert(!!error == !frames);
        for (unsigned f = 0; f < frames; f++)
        {
            if (f)
            {
                assert(image_next(&im) == 1);
            }
            assert(im.width == w && im.height == h && im.orientation == orientation && im.step == step);
            assert(im.cols == (w + step - 1) / step && im.rows == (h + step - 1) / step);
            assert(im.delay_ms == word());
            unsigned checks = word();
            for (unsigned i = 0; i < checks; i++)
            {
                unsigned index = word(), expected = word();
                assert(index < im.cols * im.rows);
                if (im.pixels[index] != expected)
                {
                    fprintf(
                        stderr,
                        "fixture %u pixel %u: %08x expected %08x\n",
                        cases,
                        index,
                        im.pixels[index],
                        expected
                    );
                }
                assert(im.pixels[index] == expected);
            }
        }
        if (frames && !im.delay_ms)
        {
            assert(!image_next(&im));
        }
        image_free(&im);
        if (mutate)
        {
            for (unsigned i = 0; i < n; i += 1 + n / 64)
            {
                fuzz(data, i, 0);
            }
            for (unsigned i = 0; i < mutate; i++)
            {
                fuzz(data, n, 1);
            }
        }
        free(data);
    }
    unsigned char garbage[512];
    for (unsigned i = 0; i < 2048; i++)
    {
        for (size_t j = 0; j < sizeof(garbage); j++)
        {
            garbage[j] = random_word();
        }
        fuzz(garbage, random_word() % sizeof(garbage), 1);
    }
    printf("image: %u fixtures, %u fuzz cases\n", cases, mutations);
    return 0;
}
