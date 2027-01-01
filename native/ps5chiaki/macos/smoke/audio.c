// Offline integration check against the pinned shim's session layout.
#include <chiaki/session.h>
#include <assert.h>
#include <stdio.h>
typedef struct {
    const char *host;
    uint8_t reg[16], morning[16], account[8];
    int32_t codec;
    uint32_t width, height, fps, bitrate;
    int32_t downgrade, disable_av, disable_audio;
} Config;
typedef void (*Audio)(const uint8_t *, int, int, int, void *);
typedef void (*Event)(int, int, const char *, void *);
extern int pc_init(void);
extern void *pc_create(const Config *);
extern void pc_set_cbs(void *, Event, void *, Audio, void *, void (*)(void *), void *);
extern void pc_free(void *);

static void check_audio(const uint8_t *pcm, int size, int rate, int channels, void *user)
{
    assert(pcm && size == 960 * 2 * 2 && rate == 48000 && channels == 2);
    ++*(int *)user;
}
int main(void)
{
    int calls = 0;
    Config cfg = {.host = "127.0.0.1", .width=1280, .height=720, .fps=60, .bitrate=10000};
    assert(pc_init() == 0);
    void *ctx = pc_create(&cfg);
    assert(ctx);
    pc_set_cbs(ctx, NULL, NULL, check_audio, &calls, NULL, NULL);
    // ChiakiSession is the first member of PCCtx in this revision.
    ChiakiAudioSink sink = ((ChiakiSession *)ctx)->audio_sink;
    ChiakiAudioHeader hdr = {.rate=48000, .channels=2, .bits=16, .frame_size=960};
    uint8_t silence[] = {0xf8, 0xff, 0xfe};
    sink.header_cb(&hdr, sink.user);
    sink.frame_cb(silence, sizeof silence, sink.user);
    assert(calls == 1);
    pc_free(ctx);
    puts("Opus packet decoded to 960 stereo PCM samples at 48 kHz.");
}
