#pragma once

#include <lualib.h>
#include <stdbool.h>

#include "ginza_monitor.h"

struct wstr;

// Luaから渡されるGiNZA用のwordwrapモード番号。
// 既存のPSDToolKitの将来のモード追加と衝突しないよう、11 / 12 / 13を使う。
#define WORDWRAP_MODE_GINZA 11
#define WORDWRAP_MODE_GINZA_ELECTRA 12
#define WORDWRAP_MODE_GINZA_BERT_LARGE 13

int luafn_wordwrap(lua_State *L);
int luafn_setginzaoptions(lua_State *L);
void ginza_wordwrap_initialize(void);
void ginza_preload(void);
void cleanup_wordwrap(void);
bool ginza_wordwrap_is_ready(void);
bool ginza_wordwrap_is_ready_mode(int mode);
void ginza_wordwrap_last_error(struct wstr *dest);
void ginza_wordwrap_last_error_mode(int mode, struct wstr *dest);
void ginza_wordwrap_warmup(unsigned int flags);
void ginza_wordwrap_set_external_owner(void);
bool ginza_wordwrap_is_external_owner(void);

// GiNZA Monitorウィンドウ用に、指定kindのサーバー状態をinfoへ格納する。
// kindは0=標準GiNZA、1=Electra、2=BERT Large。infoがNULLの場合は何もしない。
void ginza_monitor_get(int kind, struct psdtoolkit_ginza_monitor_info *info);
