// What the console's own notifications say, in the console's language.
// The same ten languages as the app; any other gets English.

#pragma once

#include <stddef.h>

int sceSystemServiceParamGetInt(int param, int *value);

typedef struct {
    const char *ready;          // your code, friend code (12 letters, shown 4-4-4)
    const char *joined;         // name
    const char *joined_as;      // name, player number
    const char *player;         // name, player number
    const char *left;           // name
    const char *lost;           // name
    const char *nameless;
} words_t;

#define CODES_FMT(a, b) a ": %.4s-%.4s-%.4s\n" b ": %.4s-%.4s-%.4s"

enum { W_EN, W_EL, W_DE, W_ES, W_FR, W_IT, W_JA, W_PT, W_RU, W_ZH };

static const words_t WORDS[] = {
    [W_EN] = { "PS5 Suite - play from anywhere is ready\n" CODES_FMT("Your code", "Friend code"),
               "Connected: %s", "Connected: %s (player %d)", "%s: player %d",
               "Left: %s", "Connection lost: %s", "no name" },
    [W_EL] = { "PS5 Suite - το παιχνίδι από μακριά είναι έτοιμο\n" CODES_FMT("Ο κωδικός σας", "Κωδικός φίλου"),
               "Συνδέθηκε: %s", "Συνδέθηκε: %s (παίκτης %d)", "%s: παίκτης %d",
               "Έφυγε: %s", "Χάθηκε η σύνδεση: %s", "χωρίς όνομα" },
    [W_DE] = { "PS5 Suite - Spielen von überall ist bereit\n" CODES_FMT("Dein Code", "Code für Freunde"),
               "Verbunden: %s", "Verbunden: %s (Spieler %d)", "%s: Spieler %d",
               "Gegangen: %s", "Verbindung verloren: %s", "ohne Namen" },
    [W_ES] = { "PS5 Suite - ya se puede jugar desde cualquier lugar\n" CODES_FMT("Tu código", "Código de amigo"),
               "Conectado: %s", "Conectado: %s (jugador %d)", "%s: jugador %d",
               "Se ha ido: %s", "Conexión perdida: %s", "sin nombre" },
    [W_FR] = { "PS5 Suite - le jeu à distance est prêt\n" CODES_FMT("Votre code", "Code ami"),
               "Connecté : %s", "Connecté : %s (joueur %d)", "%s : joueur %d",
               "Parti : %s", "Connexion perdue : %s", "sans nom" },
    [W_IT] = { "PS5 Suite - il gioco a distanza è pronto\n" CODES_FMT("Il tuo codice", "Codice amico"),
               "Connesso: %s", "Connesso: %s (giocatore %d)", "%s: giocatore %d",
               "Uscito: %s", "Connessione persa: %s", "senza nome" },
    [W_JA] = { "PS5 Suite - どこからでも遊べます\n" CODES_FMT("あなたのコード", "フレンドのコード"),
               "接続しました: %s", "接続しました: %s (プレイヤー%d)", "%s: プレイヤー%d",
               "退出しました: %s", "接続が切れました: %s", "名前なし" },
    [W_PT] = { "PS5 Suite - já dá para jogar de qualquer lugar\n" CODES_FMT("Seu código", "Código do amigo"),
               "Conectado: %s", "Conectado: %s (jogador %d)", "%s: jogador %d",
               "Saiu: %s", "Conexão perdida: %s", "sem nome" },
    [W_RU] = { "PS5 Suite - можно играть откуда угодно\n" CODES_FMT("Ваш код", "Код для друга"),
               "Подключился: %s", "Подключился: %s (игрок %d)", "%s: игрок %d",
               "Вышел: %s", "Связь потеряна: %s", "без имени" },
    [W_ZH] = { "PS5 Suite - 现在可以随时随地游玩\n" CODES_FMT("你的代码", "好友代码"),
               "已连接:%s", "已连接:%s(玩家 %d)", "%s:玩家 %d",
               "已离开:%s", "连接已断开:%s", "无名" },
};

// the console's language setting, as the system numbers it
static inline int console_language(void) {
    int value = -1;
    return sceSystemServiceParamGetInt(1, &value) == 0 ? value : -1;
}

static inline const words_t *words_for(int language) {
    switch (language) {
    case 0:           return &WORDS[W_JA];
    case 2: case 22:  return &WORDS[W_FR];
    case 3: case 20:  return &WORDS[W_ES];
    case 4:           return &WORDS[W_DE];
    case 5:           return &WORDS[W_IT];
    case 7: case 17:  return &WORDS[W_PT];
    case 8:           return &WORDS[W_RU];
    case 11:          return &WORDS[W_ZH];
    case 25:          return &WORDS[W_EL];
    default:          return &WORDS[W_EN];
    }
}
