// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// Flat C API shim over libchiaki for embedding into the PS5 Suite managed app.
// Owns: session, ffmpeg decoder, YUV->BGRA conversion, controller state.
// Exposes only opaque pointers + flat structs so C# P/Invoke stays trivial.

#include <chiaki/session.h>
#include <chiaki/controller.h>
#include <chiaki/log.h>
#include <chiaki/common.h>
#include <chiaki/thread.h>
#include <chiaki/audio.h>
#include <chiaki/audioreceiver.h>

// PC_NO_DECODE: controller-only build (Android). No ffmpeg, no opus, no video.
#ifndef PC_NO_DECODE
#define PC_NO_DECODE 0
#endif
#if !PC_NO_DECODE
#include <chiaki/ffmpegdecoder.h>
#include <chiaki/opusdecoder.h>
#include <libswscale/swscale.h>
#include <libavutil/pixfmt.h>
#endif

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define PC_EXPORT __declspec(dllexport)
#else
#define PC_EXPORT __attribute__((visibility("default")))
#endif

typedef void (*pc_log_cb)(int level, const char *msg, void *user);
typedef void (*pc_event_cb)(int type, int reason, const char *msg, void *user);
typedef void (*pc_audio_cb)(const uint8_t *pcm, int size_bytes, int rate, int channels, void *user);
typedef void (*pc_frame_cb)(void *user);
// Raw video sample (annex-b units) for builds without an ffmpeg decode path;
// the managed side feeds these to a platform decoder (Android MediaCodec).
// Return nonzero when the sample was accepted for processing.
typedef int (*pc_video_cb)(const uint8_t *buf, int size, int lost, int recovered, void *user);

typedef struct pc_config_t
{
	const char *host;            // utf8, chiaki copies via getaddrinfo during init
	uint8_t regist_key[16];
	uint8_t morning[16];
	uint8_t account_id[8];
	int32_t codec;               // 0 h264 / 1 h265 / 2 h265 hdr
	uint32_t width, height, max_fps, bitrate;
	int32_t auto_downgrade;
	int32_t disable_av;          // 1 -> CHIAKI_AUDIO_VIDEO_DISABLED (controller only)
	int32_t disable_audio;       // 1 -> drop audio at takion (video-only session)
} PCConfig;

typedef struct pc_ctx_t
{
	ChiakiSession session;
	ChiakiLog log;
	ChiakiControllerState ctrl_state;
#if !PC_NO_DECODE
	ChiakiFfmpegDecoder dec;
	int dec_ok;
	struct SwsContext *sws;
	ChiakiOpusDecoder opus_dec;
	int opus_ok;
#endif
	int audio_rate, audio_channels;
	int8_t touch_id;             // the finger on the touchpad, -1 = none
	// motor strengths, left<<8 | right: from rumble messages, from DualSense
	// haptics, and what was last reported
	uint16_t rumble_now, haptic_now, rumble_sent;

	pc_event_cb event_cb;  void *event_user;
	pc_audio_cb audio_cb;  void *audio_user;
	pc_frame_cb frame_cb;  void *frame_user;
	pc_video_cb video_cb;  void *video_user;
	volatile int want_idr;   // a key picture was asked for
} PCCtx;

// ---- log --------------------------------------------------------------

static pc_log_cb g_log_cb;
static void *g_log_user;
static ChiakiLog g_log;

static void pc_log_forward(ChiakiLogLevel level, const char *msg, void *user)
{
	(void)user;
	if(g_log_cb)
		g_log_cb((int)level, msg, g_log_user);
}

PC_EXPORT void pc_set_log_cb(pc_log_cb cb, void *user)
{
	g_log_cb = cb;
	g_log_user = user;
}

PC_EXPORT int pc_init(void)
{
	chiaki_log_init(&g_log, CHIAKI_LOG_ERROR | CHIAKI_LOG_WARNING | CHIAKI_LOG_INFO, pc_log_forward, NULL);
	return (int)chiaki_lib_init();
}

// ---- events ------------------------------------------------------------

// Reports the motor strengths as a rumble event (reason = left<<8 | right),
// only when they change.
static void pc_report_rumble(PCCtx *c)
{
	uint16_t a = c->rumble_now, b = c->haptic_now;
	uint16_t left = (a >> 8) > (b >> 8) ? (a >> 8) : (b >> 8);
	uint16_t right = (a & 0xff) > (b & 0xff) ? (a & 0xff) : (b & 0xff);
	uint16_t packed = (uint16_t)((left << 8) | right);
	if(packed == c->rumble_sent || !c->event_cb)
		return;
	c->rumble_sent = packed;
	c->event_cb((int)CHIAKI_EVENT_RUMBLE, (int)packed, NULL, c->event_user);
}

// PS5 games shake a DualSense with sound: stereo 16-bit samples. A controller
// or a phone only has motors, so each packet becomes two strengths (the way
// chiaki-ng's own window does it).
static void pc_haptics_fwd(uint8_t *buf, size_t buf_size, void *user)
{
	PCCtx *c = user;
	size_t frames = buf_size / 4;
	if(!frames)
		return;
	uint32_t sum_l = 0, sum_r = 0;
	for(size_t i = 0; i < frames; i++)
	{
		int16_t l = (int16_t)(buf[4 * i] | (buf[4 * i + 1] << 8));
		int16_t r = (int16_t)(buf[4 * i + 2] | (buf[4 * i + 3] << 8));
		sum_l += (uint32_t)(l < 0 ? -(int)l : l);
		sum_r += (uint32_t)(r < 0 ? -(int)r : r);
	}
	uint32_t left = sum_l * 2 / (uint32_t)frames, right = sum_r * 2 / (uint32_t)frames;
	// below this it is noise, not something to feel
	left = left > 100 ? left >> 8 : 0;
	right = right > 100 ? right >> 8 : 0;
	if(left > 0xff) left = 0xff;
	if(right > 0xff) right = 0xff;
	c->haptic_now = (uint16_t)((left << 8) | right);
	pc_report_rumble(c);
}

static void pc_event_fwd(ChiakiEvent *ev, void *user)
{
	PCCtx *c = user;
	if(!c->event_cb)
		return;
	if(ev->type == CHIAKI_EVENT_RUMBLE)
	{
		c->rumble_now = (uint16_t)((ev->rumble.left << 8) | ev->rumble.right);
		pc_report_rumble(c);
		return;
	}
	int type = (int)ev->type;
	int reason = 0;
	const char *msg = NULL;
	if(ev->type == CHIAKI_EVENT_QUIT)
	{
		reason = (int)ev->quit.reason;
		msg = ev->quit.reason_str;
		if(!msg || !*msg)
			msg = chiaki_quit_reason_string(ev->quit.reason);
	}
	else if(ev->type == CHIAKI_EVENT_KEYBOARD_OPEN || ev->type == CHIAKI_EVENT_KEYBOARD_TEXT_CHANGE)
	{
		msg = ev->keyboard.text_str;
	}
	else if(ev->type == CHIAKI_EVENT_NICKNAME_RECEIVED)
	{
		msg = ev->server_nickname;
	}
	c->event_cb(type, reason, msg, c->event_user);
}

// ---- audio -------------------------------------------------------------

// Sent from the thread that delivers pictures: there the connection is certainly
// open. Asked from outside on a stream that has ended, it would crash.
static void pc_send_wanted_idr(PCCtx *c)
{
	if(!c->want_idr)
		return;
	c->want_idr = 0;
	chiaki_session_request_idr(&c->session);
}

#if !PC_NO_DECODE
static void pc_audio_settings(uint32_t channels, uint32_t rate, void *user)
{
	PCCtx *c = user;
	c->audio_channels = (int)channels;
	c->audio_rate = (int)rate;
}

// opus decoder delivers decoded s16 PCM: buf has samples_count frames,
// interleaved across audio_channels.
static void pc_audio_pcm_fwd(int16_t *buf, size_t samples_count, void *user)
{
	PCCtx *c = user;
	if(c->audio_cb)
		c->audio_cb((const uint8_t *)buf,
			(int)(samples_count * (size_t)c->audio_channels * sizeof(int16_t)),
			c->audio_rate, c->audio_channels, c->audio_user);
}

// ---- video -------------------------------------------------------------

static void pc_frame_avail(ChiakiFfmpegDecoder *decoder, void *user)
{
	(void)decoder;
	PCCtx *c = user;
	if(c->frame_cb)
		c->frame_cb(c->frame_user);
}

// The coded picture goes to whoever asked for it too (sharing the stream with
// other players), then to the decoder as before.
static bool pc_video_sample_tee(uint8_t *buf, size_t buf_size, int32_t frames_lost, bool recovered, void *user)
{
	PCCtx *c = user;
	pc_send_wanted_idr(c);
	if(c->video_cb)
		c->video_cb(buf, (int)buf_size, frames_lost, recovered ? 1 : 0, c->video_user);
	return chiaki_ffmpeg_decoder_video_sample_cb(buf, buf_size, frames_lost, recovered, &c->dec);
}
#endif // !PC_NO_DECODE

#if PC_NO_DECODE
static bool pc_video_sample_fwd(uint8_t *buf, size_t buf_size, int32_t frames_lost, bool recovered, void *user)
{
	PCCtx *c = user;
	pc_send_wanted_idr(c);
	if(!c->video_cb)
		return true; // no consumer — report success so frames register as refs
	return c->video_cb(buf, (int)buf_size, frames_lost, recovered ? 1 : 0, c->video_user) != 0;
}

// Opus frames arrive undecoded in this build — forward them raw to managed
// which decodes through the platform codec (Android MediaCodec).
static void pc_audio_hdr_fwd(ChiakiAudioHeader *h, void *user)
{
	PCCtx *c = user;
	c->audio_rate = (int)h->rate;
	c->audio_channels = h->channels;
	CHIAKI_LOGI(&c->log, "audio hdr fwd: rate=%u ch=%u frame=%u", h->rate, h->channels, h->frame_size);
}
static void pc_audio_frame_fwd(uint8_t *buf, size_t buf_size, void *user)
{
	PCCtx *c = user;
	{ static int n; if(n < 3 || n % 500 == 0) CHIAKI_LOGI(&c->log, "audio frame fwd #%d size=%zu", n, buf_size); n++; }
	if(c->audio_cb)
		c->audio_cb(buf, (int)buf_size,
			c->audio_rate ? c->audio_rate : 48000,
			c->audio_channels ? c->audio_channels : 2, c->audio_user);
}
#endif

// ---- session -----------------------------------------------------------

static void pc_display_status(void *user, bool blocked)
{
	PCCtx *ctx = user;
	CHIAKI_LOGI(&ctx->log, "Remote Play display %s", blocked ? "unavailable" : "available");
}

PC_EXPORT void *pc_create(const PCConfig *cfg)
{
	if(!cfg || !cfg->host)
		return NULL;

	PCCtx *c = calloc(1, sizeof(PCCtx));
	if(!c)
		return NULL;
	c->log = g_log;

	ChiakiConnectInfo ci;
	memset(&ci, 0, sizeof(ci));
	ci.ps5 = true;
	ci.host = cfg->host;   // chiaki copies via getaddrinfo during init
	memcpy(ci.regist_key, cfg->regist_key, CHIAKI_SESSION_AUTH_SIZE);
	memcpy(ci.morning, cfg->morning, 0x10);
	memcpy(ci.psn_account_id, cfg->account_id, CHIAKI_PSN_ACCOUNT_ID_SIZE);
	ci.video_profile.width = cfg->width;
	ci.video_profile.height = cfg->height;
	ci.video_profile.max_fps = cfg->max_fps;
	ci.video_profile.bitrate = cfg->bitrate;
	ci.video_profile.codec = (ChiakiCodec)cfg->codec;
	ci.video_profile_auto_downgrade = cfg->auto_downgrade != 0;
	ci.enable_keyboard = true;
	ci.enable_dualsense = true;
	ci.audio_video_disabled = cfg->disable_av
		? CHIAKI_AUDIO_VIDEO_DISABLED
		: (cfg->disable_audio ? CHIAKI_AUDIO_DISABLED : CHIAKI_NONE_DISABLED);
	ci.auto_regist = false;
	ci.packet_loss_max = 0.05;
	ci.enable_idr_on_fec_failure = false;

	if(chiaki_session_init(&c->session, &ci, &c->log) != CHIAKI_ERR_SUCCESS)
	{
		free(c);
		return NULL;
	}

#if !PC_NO_DECODE
	if(!cfg->disable_av)
	{
		if(chiaki_ffmpeg_decoder_init(&c->dec, &c->log, (ChiakiCodec)cfg->codec,
			(unsigned int)cfg->max_fps, NULL, NULL, pc_frame_avail, c) == CHIAKI_ERR_SUCCESS)
		{
			c->dec_ok = 1;
			chiaki_session_set_video_sample_cb(&c->session, pc_video_sample_tee, c);
		}

		c->audio_rate = 48000;
		c->audio_channels = 2;
		chiaki_opus_decoder_init(&c->opus_dec, &c->log);
		c->opus_ok = 1;
		chiaki_opus_decoder_set_cb(&c->opus_dec, pc_audio_settings, pc_audio_pcm_fwd, c);
		ChiakiAudioSink sink;
		chiaki_opus_decoder_get_sink(&c->opus_dec, &sink);
		chiaki_session_set_audio_sink(&c->session, &sink);
	}
#else
	if(!cfg->disable_av)
	{
		chiaki_session_set_video_sample_cb(&c->session, pc_video_sample_fwd, c);
		if(!cfg->disable_audio)
		{
			ChiakiAudioSink sink;
			sink.user = c;
			sink.header_cb = pc_audio_hdr_fwd;
			sink.frame_cb = pc_audio_frame_fwd;
			chiaki_session_set_audio_sink(&c->session, &sink);
			c->audio_rate = 48000;
			c->audio_channels = 2;
		}
	}
#endif

	ChiakiCtrlDisplaySink display = { .user = c, .cantdisplay_cb = pc_display_status };
	chiaki_session_ctrl_set_display_sink(&c->session, &display);

	ChiakiAudioSink haptics;
	haptics.user = c;
	haptics.header_cb = NULL;
	haptics.frame_cb = pc_haptics_fwd;
	chiaki_session_set_haptics_sink(&c->session, &haptics);

	chiaki_session_set_event_cb(&c->session, pc_event_fwd, c);
	c->touch_id = -1;
	chiaki_controller_state_set_idle(&c->ctrl_state);
	return c;
}

PC_EXPORT void pc_set_cbs(void *v, pc_event_cb ev, void *ev_user,
	pc_audio_cb au, void *au_user, pc_frame_cb fr, void *fr_user)
{
	PCCtx *c = v;
	c->event_cb = ev;  c->event_user = ev_user;
	c->audio_cb = au;  c->audio_user = au_user;
	c->frame_cb = fr;  c->frame_user = fr_user;
}

// Raw annex-b video samples, invoked with disable_av=0.
PC_EXPORT void pc_set_video_cb(void *v, pc_video_cb cb, void *user)
{
	PCCtx *c = v;
	c->video_cb = cb;
	c->video_user = user;
}

PC_EXPORT int pc_start(void *v)   { return (int)chiaki_session_start(&((PCCtx*)v)->session); }
PC_EXPORT int pc_stop(void *v)    { return (int)chiaki_session_stop(&((PCCtx*)v)->session); }
PC_EXPORT int pc_join(void *v)    { return (int)chiaki_session_join(&((PCCtx*)v)->session); }

PC_EXPORT void pc_free(void *v)
{
	PCCtx *c = v;
	if(!c) return;
#if !PC_NO_DECODE
	if(c->dec_ok)
		chiaki_ffmpeg_decoder_fini(&c->dec);
	if(c->opus_ok)
		chiaki_opus_decoder_fini(&c->opus_dec);
	if(c->sws)
		sws_freeContext(c->sws);
#endif
	chiaki_session_fini(&c->session);
	free(c);
}

// Pull latest decoded frame as BGRA into caller buffer.
// Returns 1 and fills w/h/pts on success, 0 when no frame available.
PC_EXPORT int pc_pull_bgra(void *v, uint8_t *dst, int dst_stride,
	int *out_w, int *out_h, double *out_pts)
{
#if PC_NO_DECODE
	(void)v; (void)dst; (void)dst_stride; (void)out_w; (void)out_h; (void)out_pts;
	return 0;
#else
	PCCtx *c = v;
	if(!c || !c->dec_ok)
		return 0;

	int32_t frames_lost = 0;
	ChiakiFfmpegFrame f = chiaki_ffmpeg_decoder_pull_frame(&c->dec, &frames_lost);
	AVFrame *avf = f.frame;
	if(!avf || !avf->data[0])
		return 0;

	int w = avf->width, h = avf->height;
	struct SwsContext *sws = sws_getCachedContext(c->sws,
		w, h, (enum AVPixelFormat)avf->format,
		w, h, AV_PIX_FMT_BGRA,
		SWS_BILINEAR, NULL, NULL, NULL);
	if(!sws)
	{
		av_frame_free(&avf);
		return 0;
	}
	c->sws = sws;

	uint8_t *dst_planes[4] = { dst, NULL, NULL, NULL };
	int dst_strides[4] = { dst_stride, 0, 0, 0 };
	sws_scale(sws, (const uint8_t * const *)avf->data, avf->linesize,
		0, h, dst_planes, dst_strides);

	if(out_w) *out_w = w;
	if(out_h) *out_h = h;
	if(out_pts) *out_pts = f.pts;
	av_frame_free(&avf);
	return 1;
#endif
}

// ---- a decoder on its own ------------------------------------------------
// For a player who receives somebody else's picture: no session, just annex-b
// samples in and BGRA out.

#if !PC_NO_DECODE
typedef struct pc_dec_t
{
	ChiakiFfmpegDecoder dec;
	struct SwsContext *sws;
	uint8_t *in;
	size_t in_cap;
} PCDec;

static void pc_dec_frame_ready(ChiakiFfmpegDecoder *decoder, void *user)
{
	(void)decoder;
	(void)user;
}
#endif

PC_EXPORT void *pc_dec_create(int codec)
{
#if PC_NO_DECODE
	(void)codec;
	return NULL;
#else
	PCDec *d = calloc(1, sizeof(PCDec));
	if(!d)
		return NULL;
	if(chiaki_ffmpeg_decoder_init(&d->dec, &g_log, (ChiakiCodec)codec, 60, NULL, NULL,
		pc_dec_frame_ready, NULL) != CHIAKI_ERR_SUCCESS)
	{
		free(d);
		return NULL;
	}
	return d;
#endif
}

PC_EXPORT int pc_dec_push(void *v, const uint8_t *buf, int size)
{
#if PC_NO_DECODE
	(void)v; (void)buf; (void)size;
	return 0;
#else
	PCDec *d = v;
	if(!d || size <= 0)
		return 0;
	// the decoder reads past the end: give it zeroed room
	if((size_t)size + 64 > d->in_cap)
	{
		uint8_t *bigger = realloc(d->in, (size_t)size + 64);
		if(!bigger)
			return 0;
		d->in = bigger;
		d->in_cap = (size_t)size + 64;
	}
	memcpy(d->in, buf, (size_t)size);
	memset(d->in + size, 0, 64);
	return chiaki_ffmpeg_decoder_video_sample_cb(d->in, (size_t)size, 0, false, &d->dec) ? 1 : 0;
#endif
}

PC_EXPORT int pc_dec_pull_bgra(void *v, uint8_t *dst, int dst_stride, int dst_height,
	int *out_w, int *out_h)
{
#if PC_NO_DECODE
	(void)v; (void)dst; (void)dst_stride; (void)dst_height; (void)out_w; (void)out_h;
	return 0;
#else
	PCDec *d = v;
	if(!d)
		return 0;
	int32_t lost = 0;
	ChiakiFfmpegFrame f = chiaki_ffmpeg_decoder_pull_frame(&d->dec, &lost);
	AVFrame *avf = f.frame;
	if(!avf)
		return 0;
	int w = avf->width, h = avf->height;
	struct SwsContext *sws = NULL;
	if(avf->data[0] && w * 4 <= dst_stride && h <= dst_height)
		sws = sws_getCachedContext(d->sws, w, h, (enum AVPixelFormat)avf->format,
			w, h, AV_PIX_FMT_BGRA, SWS_BILINEAR, NULL, NULL, NULL);
	if(!sws)
	{
		av_frame_free(&avf);
		return 0;
	}
	d->sws = sws;
	uint8_t *planes[4] = { dst, NULL, NULL, NULL };
	int strides[4] = { dst_stride, 0, 0, 0 };
	sws_scale(sws, (const uint8_t * const *)avf->data, avf->linesize, 0, h, planes, strides);
	if(out_w) *out_w = w;
	if(out_h) *out_h = h;
	av_frame_free(&avf);
	return 1;
#endif
}

PC_EXPORT void pc_dec_free(void *v)
{
#if !PC_NO_DECODE
	PCDec *d = v;
	if(!d)
		return;
	chiaki_ffmpeg_decoder_fini(&d->dec);
	if(d->sws)
		sws_freeContext(d->sws);
	free(d->in);
	free(d);
#else
	(void)v;
#endif
}

// ---- input ---------------------------------------------------------------

PC_EXPORT void pc_set_controller(void *v, uint32_t buttons,
	int16_t lx, int16_t ly, int16_t rx, int16_t ry, uint8_t l2, uint8_t r2)
{
	PCCtx *c = v;
	c->ctrl_state.buttons = buttons;
	c->ctrl_state.left_x = lx;
	c->ctrl_state.left_y = ly;
	c->ctrl_state.right_x = rx;
	c->ctrl_state.right_y = ry;
	c->ctrl_state.l2_state = l2;
	c->ctrl_state.r2_state = r2;
	chiaki_session_set_controller_state(&c->session, &c->ctrl_state);
}

// One finger on the touchpad, x 0..1920 and y 0..942; down = 0 lifts it.
// Games tell the left half of the pad from the right one by this.
PC_EXPORT void pc_set_touch(void *v, int down, uint16_t x, uint16_t y)
{
	PCCtx *c = v;
	if(down)
	{
		if(c->touch_id < 0)
			c->touch_id = chiaki_controller_state_start_touch(&c->ctrl_state, x, y);
		else
			chiaki_controller_state_set_touch_pos(&c->ctrl_state, (uint8_t)c->touch_id, x, y);
	}
	else if(c->touch_id >= 0)
	{
		chiaki_controller_state_stop_touch(&c->ctrl_state, (uint8_t)c->touch_id);
		c->touch_id = -1;
	}
	chiaki_session_set_controller_state(&c->session, &c->ctrl_state);
}

PC_EXPORT int pc_set_login_pin(void *v, const char *pin)
{
	return (int)chiaki_session_set_login_pin(&((PCCtx*)v)->session,
		(const uint8_t *)pin, pin ? strlen(pin) : 0);
}

PC_EXPORT int pc_go_home(void *v)        { return (int)chiaki_session_go_home(&((PCCtx*)v)->session); }
PC_EXPORT int pc_goto_bed(void *v)       { return (int)chiaki_session_goto_bed(&((PCCtx*)v)->session); }
PC_EXPORT int pc_keyboard_text(void *v, const char *t)  { return (int)chiaki_session_keyboard_set_text(&((PCCtx*)v)->session, t); }
PC_EXPORT int pc_keyboard_accept(void *v) { return (int)chiaki_session_keyboard_accept(&((PCCtx*)v)->session); }
PC_EXPORT int pc_keyboard_reject(void *v) { return (int)chiaki_session_keyboard_reject(&((PCCtx*)v)->session); }
PC_EXPORT int pc_request_idr(void *v)     { ((PCCtx*)v)->want_idr = 1; return 0; }
