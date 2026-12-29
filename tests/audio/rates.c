/* Compare absolute positions to the streaming phase at many cut points. */
#include "../../lib/audio/client.c"

#include <assert.h>

static int16_t sample(unsigned index)
{
    return (int16_t)((int)((index * 77) % 65536) - 32768);
}

static void rate(unsigned hz)
{
    struct audio_stream stream = {.rate = hz, .channels = 1};
    const unsigned count = hz * 3 + 29;
    unsigned output = 0;
    for (unsigned i = 0; i <= count; i++)
    {
        int16_t v = sample(i);
        if (i < count)
        {
            assert(!audio_write(&stream, &v, 1));
        }
        else if (stream.have)
        {
            assert(!interval(&stream, stream.last));
        }
        if (hz == 48000 && !i)
        {
            assert(stream.used == 4);
        }
        for (unsigned pos = 0; pos < stream.used; pos += 4)
        {
            uint64_t source = (uint64_t)output++ * hz;
            unsigned index = source / 48000;
            int phase = source % 48000;
            assert(index < count);
            int expected =
                (sample(index) * (48000 - phase) + sample(index + 1 < count ? index + 1 : index) * phase) / 48000;
            assert(audio_sample(stream.data + pos) == expected && audio_sample(stream.data + pos + 2) == expected);
        }
        stream.used = 0;
    }
    assert(output == ((uint64_t)count * 48000 + hz - 1) / hz);
}

int main(void)
{
    unsigned rates[] = {8000, 11025, 22050, 32000, 44100, 48000, 88200, 96000, 192000};
    for (unsigned i = 0; i < sizeof rates / sizeof rates[0]; i++)
    {
        rate(rates[i]);
    }
    assert(!audio_open("bad", 0, 1) && !audio_open("bad", 48000, 3));
    unsetenv(AUDIO_CHANNEL);
    assert(!audio_key(113, 1));
    assert(!setenv(AUDIO_CHANNEL, "-1", 1));
    assert(audio_key(113, 1) && audio_key(114, 1) && audio_key(115, 1) && !audio_key(116, 1));
    return 0;
}
