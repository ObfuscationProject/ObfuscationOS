#include <audio/audio.h>
#include <gui/appkit.h>

/* Run the blocking mixer calls off the UI thread. */
static int play(void* user)
{
    (void)user;
    struct audio_stream* stream = audio_open("sound", 48000, 1);
    if (!stream)
    {
        return 1;
    }
    int16_t samples[4800];
    for (int i = 0; i < 4800; ++i)
    {
        samples[i] = (int16_t)((i % 96 - 48) * (4800 - i) / 64);
    }
    if (audio_write(stream, samples, 4800))
    {
        audio_drop(stream);
        return 1;
    }
    return audio_drain(stream);
}

static void finished(ak_app* app, int result, void* user)
{
    (void)app;
    ak_set_text(user, result ? "Sound unavailable. Check the desktop mixer." : "Playback complete");
}

int main(void)
{
    ak_app* app = NULL;
    ak_view* status;
    int error = ak_create(&app, "org.example.sound", NULL);
    if (!error)
    {
        error = ak_add(app, AK_LABEL, (ak_rect){16, 16, 380, 32}, "Playing...", NULL, NULL, &status);
    }
    if (!error)
    {
        error = ak_background(app, play, finished, status);
    }
    if (!error)
    {
        error = ak_run(app, "Sound", 412, 64);
    }
    ak_destroy(app);
    return !!error;
}
