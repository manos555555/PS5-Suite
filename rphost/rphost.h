// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// Shared by the two halves of rphost: main.c drives the console's picture,
// play.c gives it to the players.
#pragma once
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>
#include "words.h"

extern const words_t *g_words;      // the console's language

// ---- main.c ----------------------------------------------------------------
void say(const char *fmt, ...);
void announce(const char *fmt, ...);   // a notification on the console's screen
long long now_ms(void);
int __real_connect(int s, const struct sockaddr *name, socklen_t len);
void random_bytes(void *p, size_t n);

// what the players send and ask; main.c passes it on to the session
void engine_owner_input(uint32_t buttons, int16_t lx, int16_t ly, int16_t rx, int16_t ry,
                        uint8_t l2, uint8_t r2);
void engine_want_key_picture(void);
int engine_has_picture(void);

// ---- play.c ----------------------------------------------------------------
int play_start(const char *owner_code, const char *friend_code);
int play_wanted(void);                 // somebody is there to watch
void play_picture(const uint8_t *sample, size_t size);
void play_sound(const int16_t *pcm, int frames);   // 48 kHz stereo
void play_new_session(void);           // old pictures mean nothing any more
int play_players(void);
void play_stop(void);
