#include "luafuncs_wordwrap.h"

#include <ovarray.h>
#include <ovbase.h>
#include <ovnum.h>
#include <ovutil/str.h>
#include <ovutil/win32.h>

#include <float.h>
#include <lauxlib.h>
#include <math.h>
#include <ovthreads.h>
#include <wchar.h>

#include "aviutl.h"
#include "ginza_monitor.h"
#include "i18n.h"
#include "luautil.h"

#include "kerning/kerning.h"

#include "wordwrap/aviutl_text.h"
#include "wordwrap/aviutl_text_ex.h"
#include "wordwrap/canvas.h"
#include "wordwrap/cyrb64.h"
#include "wordwrap/ginza.h"
#include "wordwrap/ginza_marker.h"
#include "wordwrap/glyph.h"
#include "wordwrap/line_reader.h"
#include "wordwrap/rule.h"
#include "wordwrap/text_cache.h"

static struct kerning_context *g_kerning_ctx = NULL;

enum ginza_model_kind {
  gmk_standard,
  gmk_electra,
  gmk_bert_large,
  gmk_max,
};

static wchar_t const *const g_ginza_server_names[gmk_max] = {
    L"ginza_server.py",
    L"ginza_server_electra.py",
    L"ginza_server_bert_large.py",
};

static wchar_t const *const g_ginza_model_names[gmk_max] = {
    L"ja_ginza",
    L"ja_ginza_electra",
    L"ja_ginza_bert_large",
};

static char const *const g_ginza_model_names_utf8[gmk_max] = {
    "ja_ginza",
    "ja_ginza_electra",
    "ja_ginza_bert_large",
};

static struct ginza_client *g_ginza_clients[gmk_max] = {0};
static struct ginza_options g_ginza_options[gmk_max];
static bool g_ginza_options_initialized = false;
static struct str g_ginza_model_utf8[gmk_max] = {0};
static bool g_ginza_external_owner = false;
static mtx_t g_ginza_api_mtx;
static bool g_ginza_api_mtx_initialized = false;

static bool ginza_kind_is_installed(enum ginza_model_kind kind, wchar_t const **reason,
                                    enum psdtoolkit_ginza_monitor_state *install_state);

void ginza_wordwrap_initialize(void) {
  if (!g_ginza_api_mtx_initialized) {
    mtx_init(&g_ginza_api_mtx, mtx_recursive);
    g_ginza_api_mtx_initialized = true;
  }
}

// 複数のLuaステートが同じDLLグローバルにアクセスしても競合しないよう、
// 公開APIの呼び出しを再帰mutexで直列化する。
static void lock_ginza_api(void) {
  if (g_ginza_api_mtx_initialized) {
    mtx_lock(&g_ginza_api_mtx);
  }
}

static void unlock_ginza_api(void) {
  if (g_ginza_api_mtx_initialized) {
    mtx_unlock(&g_ginza_api_mtx);
  }
}

static void ensure_ginza_options(void) {
  if (!g_ginza_options_initialized) {
    for (int kind = 0; kind < gmk_max; ++kind) {
      ginza_options_init(&g_ginza_options[kind]);
      eignore(scpy(&g_ginza_options[kind].server, g_ginza_server_names[kind]));
      eignore(scpy(&g_ginza_options[kind].model, g_ginza_model_names[kind]));
    }
    g_ginza_options[gmk_electra].timeout_ms = 2000;
    g_ginza_options[gmk_electra].preload = false;
    g_ginza_options[gmk_bert_large].timeout_ms = 5000;
    g_ginza_options[gmk_bert_large].preload = false;
    g_ginza_options_initialized = true;
  }
}

NODISCARD static error ensure_ginza_client_for(enum ginza_model_kind const kind) {
  ensure_ginza_options();
  if (kind < gmk_standard || kind >= gmk_max) {
    return errg(err_invalid_arugment);
  }
  struct ginza_client **const slot = &g_ginza_clients[kind];
  struct ginza_options const *const opt = &g_ginza_options[kind];
  if (!*slot) {
    error err = ginza_client_create(slot);
    if (efailed(err)) {
      return err;
    }
    // 起動は、インストール確認を行った呼び出し側で明示的に行う。
    struct ginza_options config = *opt;
    config.preload = false;
    err = ginza_client_configure(*slot, &config);
    if (efailed(err)) {
      return err;
    }
  }
  return eok();
}

NODISCARD static error ensure_ginza_client(void) { return ensure_ginza_client_for(gmk_standard); }

void ginza_preload(void) {
  lock_ginza_api();
  wchar_t value[8] = {0};
  DWORD const len = GetEnvironmentVariableW(L"PSDTOOLKIT_GINZA_PRELOAD", value, 8);
  if (len == 1 && value[0] == L'0') {
    goto cleanup;
  }
  error err = ensure_ginza_client();
  if (efailed(err)) {
    efree(&err);
    goto cleanup;
  }
  if (ginza_kind_is_installed(gmk_standard, NULL, NULL)) {
    err = ginza_client_preload(g_ginza_clients[gmk_standard]);
    if (efailed(err)) {
      efree(&err);
    }
  }
  for (enum ginza_model_kind kind = gmk_electra; kind < gmk_max; ++kind) {
    if (!g_ginza_options[kind].preload) {
      continue;
    }
    if (!ginza_kind_is_installed(kind, NULL, NULL)) {
      continue;
    }
    err = ensure_ginza_client_for(kind);
    if (efailed(err)) {
      efree(&err);
      continue;
    }
    err = ginza_client_preload(g_ginza_clients[kind]);
    if (efailed(err)) {
      efree(&err);
    }
  }
cleanup:
  unlock_ginza_api();
}

static void unescape_number_refs(struct wstr *const text) {
  wchar_t const *const end = text->ptr + text->len;
  wchar_t const *src = text->ptr;
  wchar_t *dst = text->ptr;
  struct aviutl_text_tag tag = {0};
  struct aviutl_text_tag_numcharref numref = {0};
  while (src < end) {
    if (*src == L'&' && aviutl_text_parse_tag(text->ptr, text->len, (size_t)(src - text->ptr), &tag) &&
        tag.type == aviutl_text_tag_type_numcharref) {
      aviutl_text_get_numcharref(text->ptr, &tag, &numref);
      if (numref.ch < 0x80) {
        *dst++ = (wchar_t)numref.ch;
        src += tag.len;
        continue;
      }
    }
    *dst++ = *src++;
  }
  text->len = (size_t)(dst - text->ptr);
}

static void measure_glyph(struct canvas *canvas,
                          enum glyph_type const typ,
                          int const flags,
                          wchar_t const ch,
                          size_t const pos,
                          size_t const len,
                          bool const monospace,
                          bool const high_resolution,
                          struct glyph *const g) {
  GLYPHMETRICS gm;
  if (!canvas_get_metrics(canvas, ch, &gm, monospace, high_resolution)) {
    gm = (GLYPHMETRICS){0};
  }
  *g = (struct glyph){
      .typ = typ,
      .flags = flags,
      .pos = pos,
      .len = len,
      .u =
          {
              .glyph =
                  {
                      .ch = ch,
                      .BlackBoxX = (int16_t)gm.gmBlackBoxX,
                      .ptGlyphOriginX = (int16_t)gm.gmptGlyphOrigin.x,
                      .CellIncX = (int16_t)gm.gmCellIncX,
                  },
          },
  };
}

NODISCARD static error add_kerning(struct canvas *canvas,
                                   bool const high_resolution,
                                   struct kerning_style const *const ks,
                                   wchar_t const ch,
                                   size_t const pos,
                                   struct glyph *const g) {
  struct point distance = {0};
  error err = kerning_calculate_distance(g_kerning_ctx, ks, canvas->dc, ch, &distance);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  if (high_resolution) {
    distance.x *= .5;
    distance.y *= .5;
  }
  *g = (struct glyph){
      .typ = gt_kerning,
      .pos = pos,
      .len = 0,
      .u =
          {
              .kerning =
                  {
                      .x = (int16_t)(round(distance.x)),
                      .y = (int16_t)(round(distance.y)),
                  },
          },
  };
cleanup:
  return err;
}

NODISCARD static error create_glyph_metrics_list(wchar_t const *const text,
                                                 size_t const text_len,
                                                 bool const monospace,
                                                 bool const high_resolution,
                                                 struct canvas *canvas,
                                                 LOGFONTW *const initial_font,
                                                 struct glyph **const g) {
  if (!text || !canvas || !g || *g) {
    return errg(err_invalid_arugment);
  }
  if (text_len == 0) {
    *g = NULL;
    return eok();
  }

  struct glyph *glyphs = NULL;
  size_t glyphs_len = text_len;
  error err = canvas_set_initial_font(canvas, initial_font, high_resolution);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }

  err = OV_ARRAY_GROW(&glyphs, glyphs_len);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }

  LONG const initial_unit = -canvas->initial_font->lfHeight / (high_resolution ? 2 : 1);
  size_t gpos = 0;
  int flags = 0;
  bool nobr = false;

  bool kerning = false;
  struct kerning_style ks = {0};

  struct aviutl_text_tag tag = {0};
  struct aviutl_text_ex_tag tag_ex = {0};
  for (size_t i = 0; i < text_len; ++i) {
    if (text[i] == L'\n') {
      glyphs[gpos++] = (struct glyph){
          .typ = gt_break,
          .pos = i,
          .len = 1,
      };
      if (kerning) {
        kerning_reset(g_kerning_ctx);
      }
      continue;
    }
    if ((text[i] == L'<' || text[i] == L'&') && aviutl_text_parse_tag(text, text_len, i, &tag)) {
      switch (tag.type) {
      case aviutl_text_tag_type_numcharref:
        goto measure_glyph;
      case aviutl_text_tag_type_font: {
        struct aviutl_text_tag_font font;
        aviutl_text_get_font(text, &tag, &font);
        err = canvas_set_font_params(canvas, font.name, font.size, font.bold, font.italic, high_resolution);
        if (efailed(err)) {
          err = ethru(err);
          goto cleanup;
        }
        if (kerning && g_kerning_ctx) {
          err = kerning_update_font(g_kerning_ctx, canvas->dc);
          if (efailed(err)) {
            err = ethru(err);
            goto cleanup;
          }
        }
      } break;
      case aviutl_text_tag_type_position: {
        if (kerning) {
          struct aviutl_text_tag_position position;
          aviutl_text_get_position(text, &tag, &position);
          if (position.x_type == aviutl_text_tag_position_type_absolute) {
            kerning_reset(g_kerning_ctx);
          }
        }
      } break;
      case aviutl_text_tag_type_unknown:
      case aviutl_text_tag_type_color:
      case aviutl_text_tag_type_speed:
      case aviutl_text_tag_type_wait:
      case aviutl_text_tag_type_clear:
      case aviutl_text_tag_type_script:
        break;
      }
      glyphs[gpos++] = (struct glyph){
          .typ = gt_tag,
          .pos = i,
          .len = tag.len,
          .u =
              {
                  .tag =
                      {
                          .type = tag.type,
                      },
              },
      };
      i += tag.len - 1;
      continue;
    }
    if (text[i] == L'<' && aviutl_text_ex_parse_tag(text, text_len, i, &tag_ex)) {
      switch (tag_ex.type) {
      case aviutl_text_ex_tag_type_font: {
        struct aviutl_text_ex_tag_font font;
        aviutl_text_ex_get_font(text, &tag_ex, &font);
        size_t const font_size = tag_ex.value_len[0] > 0 ? (size_t)(font.size * (double)(initial_unit) * .01 + .5) : 0;
        err = canvas_set_font_params(canvas, font.name, font_size, font.bold, font.italic, high_resolution);
        if (efailed(err)) {
          err = ethru(err);
          goto cleanup;
        }
        if (kerning && g_kerning_ctx) {
          err = kerning_update_font(g_kerning_ctx, canvas->dc);
          if (efailed(err)) {
            err = ethru(err);
            goto cleanup;
          }
        }
      } break;
      case aviutl_text_ex_tag_type_position: {
        if (kerning) {
          struct aviutl_text_ex_tag_position position;
          aviutl_text_ex_get_position(text, &tag_ex, &position);
          if (position.x_type == aviutl_text_ex_tag_position_type_absolute) {
            kerning_reset(g_kerning_ctx);
          }
        }
      } break;
      case aviutl_text_ex_tag_type_wbr:
        flags |= gt_breakable_by_wbr;
        break;
      case aviutl_text_ex_tag_type_nobr:
        nobr = true;
        break;
      case aviutl_text_ex_tag_type_nobr_close:
        nobr = false;
        flags &= ~gt_not_breakable_by_nobr;
        break;
      case aviutl_text_ex_tag_type_kerning: {
        struct aviutl_text_ex_tag_kerning kern;
        aviutl_text_ex_get_kerning(text, &tag_ex, &kern);
        ks.distance = kern.distance * .01;
        ks.margin = kern.margin;
        switch (kern.method) {
        case aviutl_text_ex_tag_kerning_method_convexhull:
          ks.method = dfnm_convex_hull;
          break;
        case aviutl_text_ex_tag_kerning_method_box:
          ks.method = dfnm_box;
          break;
        case aviutl_text_ex_tag_kerning_method_unknown:
          ks.method = dfnm_convex_hull;
          break;
        }
        ks.margin_unit = (double)(canvas->current_font_text_metric.tmHeight) * .01;
        kerning = true;
        if (g_kerning_ctx) {
          kerning_reset(g_kerning_ctx);
        } else {
          err = kerning_context_create(&g_kerning_ctx);
          if (efailed(err)) {
            err = ethru(err);
            goto cleanup;
          }
        }
        err = kerning_update_font(g_kerning_ctx, canvas->dc);
        if (efailed(err)) {
          err = ethru(err);
          goto cleanup;
        }
      } break;
      case aviutl_text_ex_tag_type_kerning_close:
        kerning = false;
        break;
      case aviutl_text_ex_tag_type_unknown:
        break;
      }
      glyphs[gpos++] = (struct glyph){
          .typ = gt_tag_ex,
          .pos = i,
          .len = tag_ex.len,
          .u =
              {
                  .tag_ex =
                      {
                          .type = tag_ex.type,
                          .initial_unit = (int16_t)-canvas->initial_font->lfHeight, // lfHeightをそのまま使用する
                          .current_unit =
                              (int16_t)(canvas->current_font_text_metric.tmHeight / (high_resolution ? 2 : 1)),
                      },
              },
      };
      i += tag_ex.len - 1;
      continue;
    }
  measure_glyph: {
    enum glyph_type gt;
    wchar_t ch;
    size_t pos;
    size_t len;
    if (tag.type == aviutl_text_tag_type_numcharref) {
      i += tag.len - 1;
      tag.type = aviutl_text_tag_type_unknown;
      gt = gt_glyph_numref;
      struct aviutl_text_tag_numcharref ncr;
      aviutl_text_get_numcharref(text, &tag, &ncr);
      ch = ncr.ch;
      pos = tag.pos;
      len = tag.len;
    } else {
      gt = gt_glyph;
      ch = text[i];
      pos = i;
      len = 1;
    }
    if (kerning) {
      err = add_kerning(canvas, high_resolution, &ks, ch, i, &glyphs[gpos]);
      if (efailed(err)) {
        err = ethru(err);
        goto cleanup;
      }
      if (glyphs[gpos].u.kerning.x != 0 || glyphs[gpos].u.kerning.y != 0) {
        ++gpos;
        err = OV_ARRAY_GROW(&glyphs, ++glyphs_len);
        if (efailed(err)) {
          err = ethru(err);
          goto cleanup;
        }
      }
    }
    measure_glyph(canvas, gt, flags, ch, pos, len, monospace, high_resolution, &glyphs[gpos++]);
  }
    if (efailed(err)) {
      err = ethru(err);
      goto cleanup;
    }
    flags &= ~gt_breakable_by_wbr;
    if (nobr) {
      flags |= gt_not_breakable_by_nobr;
    }
  }
  OV_ARRAY_SET_LENGTH(glyphs, gpos);
  *g = glyphs;
  glyphs = NULL;
cleanup:
  if (glyphs) {
    OV_ARRAY_DESTROY(&glyphs);
  }
  return err;
}

enum wordwrap_mode {
  wwm_disabled,
  wwm_norule,
  wwm_rule,
  wwm_budoux,
  wwm_ginza,
  wwm_ginza_electra,
  wwm_ginza_bert_large,
  wwm_max,
};

static enum wordwrap_mode int_to_wordwrap_mode(int const v) {
  switch (v) {
  case wwm_disabled:
  case wwm_norule:
  case wwm_rule:
  case wwm_budoux:
    return (enum wordwrap_mode)v;
  case WORDWRAP_MODE_GINZA:
    return wwm_ginza;
  case WORDWRAP_MODE_GINZA_ELECTRA:
    return wwm_ginza_electra;
  case WORDWRAP_MODE_GINZA_BERT_LARGE:
    return wwm_ginza_bert_large;
  default:
    return wwm_norule;
  }
}

static enum ginza_model_kind wordwrap_mode_to_ginza_kind(enum wordwrap_mode const mode) {
  switch (mode) {
  case wwm_ginza:
    return gmk_standard;
  case wwm_ginza_electra:
    return gmk_electra;
  case wwm_ginza_bert_large:
    return gmk_bert_large;
  default:
    return gmk_max;
  }
}

static void apply_ginza_mode_defaults(enum wordwrap_mode const mode,
                                      uint32_t *const timeout_ms,
                                      int *const fallback,
                                      bool *const force_break) {
  ensure_ginza_options();
  enum ginza_model_kind const kind = wordwrap_mode_to_ginza_kind(mode);
  if (kind >= gmk_max) {
    return;
  }
  *timeout_ms = g_ginza_options[kind].timeout_ms ? g_ginza_options[kind].timeout_ms : 150;
  *fallback = g_ginza_options[kind].fallback;
  *force_break = g_ginza_options[kind].force_break;
}

static int wordwrap_mode_to_rule(enum wordwrap_mode const mode) {
  switch (mode) {
  case wwm_norule:
    return br_surrogate_low;
  case wwm_rule:
    return br_no_first_line_char | br_no_last_line_char | br_no_break_char | br_surrogate_low | br_signed_number |
           br_ascii_word;
  case wwm_budoux:
    return br_no_first_line_char | br_no_last_line_char | br_no_break_char | br_surrogate_low | br_signed_number |
           br_ascii_word | br_non_ascii_word | br_budoux;
  case wwm_ginza:
  case wwm_ginza_electra:
  case wwm_ginza_bert_large:
    return br_no_first_line_char | br_no_last_line_char | br_no_break_char | br_surrogate_low | br_signed_number |
           br_ascii_word | br_non_ascii_word | br_ginza;
  case wwm_disabled:
  case wwm_max:
    return 0;
  }
  return 0;
}

static inline int imax(int const a, int const b) { return a > b ? a : b; }
static inline int imin(int const a, int const b) { return a < b ? a : b; }
static inline double dmax(double const a, double const b) { return a > b ? a : b; }
static inline double dmin(double const a, double const b) { return a < b ? a : b; }
// static inline size_t zumax(size_t const a, size_t const b) { return a > b ? a : b; }
static inline size_t zumin(size_t const a, size_t const b) { return a < b ? a : b; }

struct wordwrap_settings {
  LOGFONTW initial_font;
  double adjust_last;
  double max_width;
  double no_wrap_width;
  double balance_ratio;
  enum wordwrap_mode mode;
  int letter_spacing;
  uint32_t ginza_timeout_ms;
  int ginza_fallback;
  bool monospace;
  bool high_resolution;
  bool ginza_force_break;
  bool ginza_ready;
};

static void read_exedit_params(wchar_t *const fontname,
                               size_t *const size,
                               bool *const bold,
                               bool *const italic,
                               int *const letter_spacing,
                               bool *const vertical,
                               bool *const monospace,
                               bool *const high_resolution) {
  FILTER const *filterp = NULL;
  if (!aviutl_exedit_get_text_filter(&filterp) || !filterp) {
    return;
  }
  if (filterp->ex_data_size < 64) {
    // ex_data_sizeが小さすぎる
    return;
  }
  if (filterp->track_n < 1) {
    // track_nが小さすぎる
    return;
  }
  if (filterp->check_n < 5) {
    // check_nが小さすぎる
    return;
  }
  if (!filterp->track || !filterp->check || !filterp->ex_data_ptr) {
    return;
  }

  *size = (size_t)filterp->track[0];

  BOOL const *check_values = filterp->check;
  *bold = check_values[3] != FALSE;
  *italic = check_values[4] != FALSE;

  int8_t const *const ex_data_ptr = filterp->ex_data_ptr;
  *monospace = ex_data_ptr[3] & 1;
  int const align = ex_data_ptr[4];
  *vertical = 9 <= align && align <= 17;
  *letter_spacing = (int)ex_data_ptr[5];
  *high_resolution = ex_data_ptr[7] & 1;

  char const *const mbcs_font_name = (char const *)&ex_data_ptr[16];
  size_t const font_avail = (size_t)filterp->ex_data_size - 16;
  size_t const font_max = zumin(font_avail, LF_FACESIZE);
  size_t mbcs_len = 0;
  while (mbcs_len < font_max && mbcs_font_name[mbcs_len] != '\0') {
    ++mbcs_len;
  }
  int const wn = MultiByteToWideChar(CP_ACP, 0, mbcs_font_name, (int)mbcs_len, fontname, LF_FACESIZE);
  if (wn > 0) {
    size_t const end = (size_t)wn < LF_FACESIZE ? (size_t)wn : LF_FACESIZE - 1;
    fontname[end] = L'\0';
  }
}

static double
read_lua_number_field(lua_State *const L, int const table_index, char const *const key, double const default_value) {
  if (!L) {
    return default_value;
  }
  double value = default_value;
  lua_getfield(L, table_index, key);
  if (lua_isnumber(L, -1)) {
    value = (double)lua_tonumber(L, -1);
  }
  lua_pop(L, 1);
  return value;
}

/**
 * @brief Luaスタックから設定情報を読み取り、initial_fontとwwsに反映する。
 *
 * @param L Luaステートへのポインタ。NULLの場合もある。
 * @param table_index Luaスタック上のテーブルのインデックス。
 * @param wws更新先のwordwrap設定。
 * @returnエラー情報を返す。
 */
NODISCARD static error
initialize_params(lua_State *const L, int const table_index, struct wordwrap_settings *const wws) {
  error err = eok();
  struct wstr name = {0};

  enum wordwrap_mode mode = wwm_norule;

  wchar_t font_name[LF_FACESIZE] = L"MS UI Gothic";
  size_t font_size = 9;
  bool font_bold = false;
  bool font_italic = false;

  double max_width = 800.;
  double no_wrap_width = 0.;
  double balance_ratio = 100.;
  double adjust_last = 0.;
  int letter_spacing = 0;
  bool vertical = false;
  bool monospace = false;
  bool high_resolution = false;

  ensure_ginza_options();
  uint32_t ginza_timeout_ms = g_ginza_options[gmk_standard].timeout_ms ? g_ginza_options[gmk_standard].timeout_ms : 150;
  int ginza_fallback = g_ginza_options[gmk_standard].fallback;
  bool ginza_force_break = g_ginza_options[gmk_standard].force_break;

  read_exedit_params(
      font_name, &font_size, &font_bold, &font_italic, &letter_spacing, &vertical, &monospace, &high_resolution);

  if (L) {
    if (lua_istable(L, table_index)) {
      lua_getfield(L, table_index, "font");
      if (!lua_isnil(L, -1)) {
        size_t mbcs_name_len;
        char const *const mbcs_name = lua_tolstring(L, -1, &mbcs_name_len);
        if (mbcs_name && mbcs_name_len > 0) {
          err = from_mbcs(&(struct str const){.ptr = ov_deconster_(mbcs_name), .len = mbcs_name_len}, &name);
          if (efailed(err)) {
            err = ethru(err);
            goto cleanup;
          }
          size_t const n = zumin(name.len, LF_FACESIZE - 1);
          wcsncpy(font_name, name.ptr, n);
          font_name[n] = L'\0';
        }
      }

      lua_getfield(L, table_index, "size");
      if (!lua_isnil(L, -1)) {
        size_t const v = (size_t)(lua_tointeger(L, -1));
        if (v != 0) {
          font_size = v;
        }
      }

      lua_getfield(L, table_index, "bold");
      if (!lua_isnil(L, -1)) {
        font_bold = lua_toboolean(L, -1) ? true : false;
      }

      lua_getfield(L, table_index, "italic");
      if (!lua_isnil(L, -1)) {
        font_italic = lua_toboolean(L, -1) ? true : false;
      }

      lua_getfield(L, table_index, "width");
      if (!lua_isnil(L, -1)) {
        double const v = lua_tonumber(L, -1);
        if (v > 0) {
          max_width = v;
        }
      }

      no_wrap_width = read_lua_number_field(L, table_index, "no_wrap_width", no_wrap_width);
      balance_ratio = read_lua_number_field(L, table_index, "balance_ratio", balance_ratio);

      lua_getfield(L, table_index, "mode");
      if (!lua_isnil(L, -1)) {
        mode = int_to_wordwrap_mode(lua_tointeger(L, -1));
      }
      apply_ginza_mode_defaults(mode, &ginza_timeout_ms, &ginza_fallback, &ginza_force_break);

      lua_getfield(L, table_index, "spacing");
      if (!lua_isnil(L, -1)) {
        int const v = lua_tointeger(L, -1);
        if (v != INT_MAX) {
          letter_spacing = imax(-100, imin(100, v));
        }
      }

      lua_getfield(L, table_index, "vertical");
      if (!lua_isnil(L, -1)) {
        vertical = lua_toboolean(L, -1) ? true : false;
      }

      lua_getfield(L, table_index, "monospace");
      if (!lua_isnil(L, -1)) {
        monospace = lua_toboolean(L, -1) ? true : false;
      }

      lua_getfield(L, table_index, "high_resolution");
      if (!lua_isnil(L, -1)) {
        high_resolution = lua_toboolean(L, -1) ? true : false;
      }

      lua_getfield(L, table_index, "adjust_last");
      if (!lua_isnil(L, -1)) {
        double const v = lua_tonumber(L, -1);
        if (v > 0) {
          adjust_last = dmax(0., dmin(1., v));
        }
      }

      lua_getfield(L, table_index, "ginza");
      if (lua_istable(L, -1)) {
        lua_getfield(L, -1, "timeout_ms");
        if (lua_isnumber(L, -1)) {
          int const v = (int)lua_tointeger(L, -1);
          ginza_timeout_ms = (uint32_t)imax(10, imin(5000, v));
        }
        lua_pop(L, 1);

        lua_getfield(L, -1, "fallback");
        if (lua_isnumber(L, -1)) {
          int const v = (int)lua_tointeger(L, -1);
          if (v >= -1 && v <= 3) {
            ginza_fallback = v;
          }
        }
        lua_pop(L, 1);

        lua_getfield(L, -1, "force_break");
        if (!lua_isnil(L, -1)) {
          ginza_force_break = lua_toboolean(L, -1) ? true : false;
        }
        lua_pop(L, 1);
      }
      lua_pop(L, 1);

      lua_pop(L, 9);
    } else if (lua_isnumber(L, table_index)) {
      mode = int_to_wordwrap_mode(lua_tointeger(L, table_index));
      apply_ginza_mode_defaults(mode, &ginza_timeout_ms, &ginza_fallback, &ginza_force_break);
    } else {
      err = emsg_i18n(err_type_generic, err_invalid_arugment, gettext("invalid argument type."));
      goto cleanup;
    }
  }

  if (no_wrap_width < 0.) {
    no_wrap_width = 0.;
  }
  if (no_wrap_width > max_width) {
    no_wrap_width = max_width;
  }
  balance_ratio = dmax(0., dmin(100., balance_ratio));

  *wws = (struct wordwrap_settings){
      .initial_font =
          {
              .lfHeight = -(LONG)font_size,
              .lfWidth = 0,
              .lfEscapement = 0,
              .lfOrientation = 0,
              .lfWeight = font_bold ? FW_BOLD : FW_NORMAL,
              .lfItalic = font_italic ? TRUE : FALSE,
              .lfUnderline = FALSE,
              .lfStrikeOut = FALSE,
              .lfCharSet = DEFAULT_CHARSET,
              .lfOutPrecision = OUT_DEFAULT_PRECIS,
              .lfClipPrecision = CLIP_DEFAULT_PRECIS,
              .lfQuality = DEFAULT_QUALITY,
              .lfPitchAndFamily = DEFAULT_PITCH,
          },
      .mode = mode,
      .max_width = max_width,
      .no_wrap_width = no_wrap_width,
      .balance_ratio = balance_ratio,
      .letter_spacing = letter_spacing,
      .ginza_timeout_ms = ginza_timeout_ms,
      .ginza_fallback = ginza_fallback,
      .monospace = monospace,
      .high_resolution = high_resolution,
      .ginza_force_break = ginza_force_break,
      .ginza_ready = false,
      .adjust_last = adjust_last,
  };
  if (vertical) {
    wws->initial_font.lfFaceName[0] = '@';
    memcpy(wws->initial_font.lfFaceName + 1, font_name, sizeof(wws->initial_font.lfFaceName) - 1);
  } else {
    memcpy(wws->initial_font.lfFaceName, font_name, sizeof(wws->initial_font.lfFaceName));
  }
cleanup:
  if (name.ptr) {
    eignore(sfree(&name));
  }
  return err;
}

static uint64_t calc_hash(struct wordwrap_settings const *const wws,
                          char const *const text,
                          size_t const text_len,
                          char const *const model_name,
                          size_t const model_name_len,
                          char const *const ginza_model,
                          size_t const ginza_model_len) {
  struct cyrb64 ctx = {0};
  _Static_assert(sizeof(struct wordwrap_settings) % 4 == 0,
                 "Size of struct wordwrap_settings must be a multiple of 4.");
  cyrb64_init(&ctx, 0x68f6bc15);
  cyrb64_update(&ctx, (uint32_t const *)wws, sizeof(struct wordwrap_settings) / 4);
  uint32_t const ginza_protocol_version = 1;
  cyrb64_update(&ctx, &ginza_protocol_version, 1);
  if (text_len > 0) {
    size_t const n = text_len / 4;
    cyrb64_update(&ctx, (void const *)text, n);
    size_t const n4 = n * 4;
    if (n4 < text_len) {
      uint8_t buf[4] = {0};
      memcpy(buf, text + n4, text_len - n4);
      cyrb64_update(&ctx, (void const *)buf, 1);
    }
  }
  if (model_name_len > 0) {
    size_t const n = model_name_len / 4;
    cyrb64_update(&ctx, (void const *)model_name, n);
    size_t const n4 = n * 4;
    if (n4 < model_name_len) {
      uint8_t buf[4] = {0};
      memcpy(buf, model_name + n4, model_name_len - n4);
      cyrb64_update(&ctx, (void const *)buf, 1);
    }
  }
  if (ginza_model_len > 0) {
    size_t const n = ginza_model_len / 4;
    cyrb64_update(&ctx, (void const *)ginza_model, n);
    size_t const n4 = n * 4;
    if (n4 < ginza_model_len) {
      uint8_t buf[4] = {0};
      memcpy(buf, ginza_model + n4, ginza_model_len - n4);
      cyrb64_update(&ctx, (void const *)buf, 1);
    }
  }
  return cyrb64_final(&ctx);
}

NODISCARD static error write_text(struct wstr const *const src,
                                  struct glyph *glyphs,
                                  size_t const linehead,
                                  size_t const end,
                                  struct wstr *const text) {
  error err = eok();
  size_t copypos = linehead, nch = 0;
  for (size_t gpos = linehead; gpos < end; ++gpos) {
    struct glyph const *const g = &glyphs[gpos];
    switch (g->typ) {
    case gt_glyph:
    case gt_glyph_numref:
    case gt_break:
    case gt_tag:
      nch += g->len;
      break;
    case gt_kerning: {
      if (g->u.kerning.x == 0 && g->u.kerning.y == 0) {
        break;
      }
      err = sncat(text, src->ptr + glyphs[copypos].pos, nch);
      if (efailed(err)) {
        err = ethru(err);
        goto cleanup;
      }
      wchar_t num[32], buf[32];
      buf[0] = L'\0';
      wcscat(buf, L"<p");
      if (g->u.kerning.x >= 0) {
        wcscat(buf, L"+");
      }
      wcscat(buf, ov_itoa_wchar(g->u.kerning.x, num));
      wcscat(buf, L",");
      if (g->u.kerning.y >= 0) {
        wcscat(buf, L"+");
      }
      wcscat(buf, ov_itoa_wchar(g->u.kerning.y, num));
      wcscat(buf, L">");
      err = scat(text, buf);
      if (efailed(err)) {
        err = ethru(err);
        goto cleanup;
      }
      copypos = gpos + 1;
      nch = 0;
    } break;
    case gt_tag_ex: {
      err = sncat(text, src->ptr + glyphs[copypos].pos, nch);
      if (efailed(err)) {
        err = ethru(err);
        goto cleanup;
      }
      if (g->u.tag_ex.type == aviutl_text_ex_tag_type_position) {
        struct aviutl_text_ex_tag tag_ex;
        struct aviutl_text_ex_tag_position tag_pos;
        aviutl_text_ex_parse_tag(src->ptr, src->len, g->pos, &tag_ex);
        aviutl_text_ex_get_position(src->ptr, &tag_ex, &tag_pos);
        wchar_t num[64], buf[256];
        buf[0] = L'\0';
        wcscat(buf, L"<p");
        if (tag_pos.x_type == aviutl_text_ex_tag_position_type_relative && tag_pos.x >= 0) {
          wcscat(buf, L"+");
        }
        double const current_unit = (double)(g->u.tag_ex.current_unit) * .01;
        wcscat(buf, ov_ftoa_wchar(tag_pos.x * current_unit, 2, L'.', num));
        wcscat(buf, L",");
        if (tag_pos.y_type == aviutl_text_ex_tag_position_type_relative && tag_pos.y >= 0) {
          wcscat(buf, L"+");
        }
        wcscat(buf, ov_ftoa_wchar(tag_pos.y * current_unit, 2, L'.', num));
        if (tag_ex.value_len[2] > 0) {
          wcscat(buf, L",");
          if (tag_pos.z_type == aviutl_text_ex_tag_position_type_relative && tag_pos.z >= 0) {
            wcscat(buf, L"+");
          }
          wcscat(buf, ov_ftoa_wchar(tag_pos.z * current_unit, 2, L'.', num));
        }
        wcscat(buf, L">");
        err = scat(text, buf);
        if (efailed(err)) {
          err = ethru(err);
          goto cleanup;
        }
      } else if (g->u.tag_ex.type == aviutl_text_ex_tag_type_font) {
        struct aviutl_text_ex_tag tag_ex;
        struct aviutl_text_ex_tag_font tag_font;
        aviutl_text_ex_parse_tag(src->ptr, src->len, g->pos, &tag_ex);
        aviutl_text_ex_get_font(src->ptr, &tag_ex, &tag_font);
        wchar_t num[32], buf[128];
        buf[0] = L'\0';
        wcscat(buf, L"<s");
        if (tag_ex.value_len[0] > 0) {
          double const initial_unit = (double)(g->u.tag_ex.initial_unit);
          wcscat(buf, ov_itoa_wchar((int64_t)(tag_font.size * initial_unit * .01 + .5), num));
        }
        if (tag_ex.value_len[1] + tag_ex.value_len[2] > 0) {
          wcscat(buf, L",");
          wcsncat(buf, tag_font.name, tag_ex.value_len[1]);
          if (tag_ex.value_len[2] > 0) {
            wcscat(buf, L",");
            if (tag_font.bold) {
              wcscat(buf, L"B");
            }
            if (tag_font.italic) {
              wcscat(buf, L"I");
            }
          }
        }
        wcscat(buf, L">");
        err = scat(text, buf);
        if (efailed(err)) {
          err = ethru(err);
          goto cleanup;
        }
      }
      copypos = gpos + 1;
      nch = 0;
    } break;
    }
  }
  if (nch) {
    err = sncat(text, src->ptr + glyphs[copypos].pos, nch);
    if (efailed(err)) {
      err = ethru(err);
      goto cleanup;
    }
  }
cleanup:
  return err;
}

static double calc_line_width_range(struct wstr const *const text,
                                    struct glyph const *const glyphs,
                                    size_t const start,
                                    size_t const end,
                                    struct wordwrap_settings const *const wws) {
  double x = 0;
  double x_min = INT_MAX;
  double x_max = INT_MIN;
  bool any = false;

  size_t const num_glyphs = OV_ARRAY_LENGTH(glyphs);
  size_t const last = end < num_glyphs ? end : num_glyphs;
  for (size_t gpos = start; gpos < last; ++gpos) {
    struct glyph const *const g = &glyphs[gpos];
    if (g->typ == gt_break) {
      break;
    }
    if (g->typ == gt_kerning) {
      x += g->u.kerning.x;
      continue;
    }
    if (g->typ == gt_tag) {
      // "position" 以外のタグは描画位置に影響しないため無視できる。
      if (g->u.tag.type != aviutl_text_tag_type_position) {
        continue;
      }
      struct aviutl_text_tag tag;
      struct aviutl_text_tag_position tag_pos;
      aviutl_text_parse_tag(text->ptr, text->len, g->pos, &tag);
      aviutl_text_get_position(text->ptr, &tag, &tag_pos);
      if (tag_pos.x_type == aviutl_text_tag_position_type_absolute) {
        break;
      }
      x += tag_pos.x;
      continue;
    }
    if (g->typ == gt_tag_ex) {
      if (g->u.tag_ex.type != aviutl_text_ex_tag_type_position) {
        continue;
      }
      struct aviutl_text_ex_tag tag_ex;
      struct aviutl_text_ex_tag_position tag_ex_pos;
      aviutl_text_ex_parse_tag(text->ptr, text->len, g->pos, &tag_ex);
      aviutl_text_ex_get_position(text->ptr, &tag_ex, &tag_ex_pos);
      if (tag_ex_pos.x_type == aviutl_text_ex_tag_position_type_absolute) {
        break;
      }
      x += tag_ex_pos.x * (double)(g->u.tag_ex.current_unit) * .01;
      continue;
    }
    any = true;
    x_min = dmin(x_min, x + (double)(g->u.glyph.ptGlyphOriginX));
    x_max = dmax(x_max, x + (double)(g->u.glyph.ptGlyphOriginX + g->u.glyph.BlackBoxX));
    x += (double)(g->u.glyph.CellIncX + wws->letter_spacing);
  }
  return any ? x_max - x_min : 0.;
}

static double calc_current_line_width(struct wstr const *const text,
                                      struct line_reader const *const lr,
                                      struct wordwrap_settings const *const wws) {
  return calc_line_width_range(text, lr->glyphs, lr->linehead, OV_ARRAY_LENGTH(lr->glyphs), wws);
}

static double calc_max_width(struct wstr const *const text,
                             struct line_reader const *const lr,
                             struct wordwrap_settings const *const wws) {
  if (wws->adjust_last <= 0) {
    return wws->max_width;
  }
  double const current_line_width = calc_current_line_width(text, lr, wws);
  if (wws->max_width >= current_line_width) {
    return wws->max_width;
  }
  double const adjust_width = (wws->adjust_last + 1.) * wws->max_width;
  if (adjust_width >= current_line_width) {
    return current_line_width * (1. - wws->adjust_last);
  }
  return wws->max_width;
}

struct wrap_result {
  struct wstr text;
  size_t line_count;
  size_t content_line_count;
  double min_width;
  double max_width;
  bool analyzed;
  bool no_wrap;
};

static void wrap_result_free(struct wrap_result *const r) {
  if (!r) {
    return;
  }
  eignore(sfree(&r->text));
  *r = (struct wrap_result){0};
}

static double wrap_result_ratio(struct wrap_result const *const r) {
  if (r->content_line_count < 2 || r->max_width <= 0.) {
    return -1.;
  }
  return r->min_width / r->max_width;
}

static bool wrap_result_is_better(struct wrap_result const *const candidate, struct wrap_result const *const best) {
  double const cr = wrap_result_ratio(candidate);
  double const br = wrap_result_ratio(best);
  return cr > br + 1e-9;
}

static bool wrap_result_meets_balance(struct wrap_result const *const r, double const balance_ratio) {
  double const threshold = (100. - balance_ratio) * .01;
  return wrap_result_ratio(r) + 1e-9 >= threshold;
}

static void wrap_result_record_line(struct wrap_result *const r, double const width) {
  ++r->line_count;
  if (width > 0.) {
    ++r->content_line_count;
    r->min_width = dmin(r->min_width, width);
    r->max_width = dmax(r->max_width, width);
  }
}

static bool is_absolute_position(struct wstr const *const text, struct glyph const *const g) {
  if (g->typ == gt_tag && g->u.tag.type == aviutl_text_tag_type_position) {
    struct aviutl_text_tag tag;
    struct aviutl_text_tag_position pos;
    if (!aviutl_text_parse_tag(text->ptr, text->len, g->pos, &tag)) {
      return false;
    }
    aviutl_text_get_position(text->ptr, &tag, &pos);
    return pos.x_type == aviutl_text_tag_position_type_absolute;
  }
  if (g->typ == gt_tag_ex && g->u.tag_ex.type == aviutl_text_ex_tag_type_position) {
    struct aviutl_text_ex_tag tag_ex;
    struct aviutl_text_ex_tag_position pos;
    if (!aviutl_text_ex_parse_tag(text->ptr, text->len, g->pos, &tag_ex)) {
      return false;
    }
    aviutl_text_ex_get_position(text->ptr, &tag_ex, &pos);
    return pos.x_type == aviutl_text_ex_tag_position_type_absolute;
  }
  return false;
}

static bool get_visible_range(struct glyph const *const glyphs,
                              size_t const num_glyphs,
                              size_t *const first_visible,
                              size_t *const last_visible) {
  size_t first = SIZE_MAX;
  size_t last = SIZE_MAX;
  for (size_t i = 0; i < num_glyphs; ++i) {
    if (glyphs[i].typ == gt_glyph || glyphs[i].typ == gt_glyph_numref) {
      if (first == SIZE_MAX) {
        first = i;
      }
      last = i;
    }
  }
  if (first_visible) {
    *first_visible = first;
  }
  if (last_visible) {
    *last_visible = last;
  }
  return first != SIZE_MAX;
}

static bool has_fixed_break(struct wstr const *const text, struct glyph const *const glyphs, size_t const num_glyphs) {
  size_t first_visible = 0;
  size_t last_visible = 0;
  if (!get_visible_range(glyphs, num_glyphs, &first_visible, &last_visible)) {
    return false;
  }
  for (size_t i = 0; i < num_glyphs; ++i) {
    // 可視文字の外側にある改行は「テキスト全体を1行として扱う」ことの妨げにならない。
    if ((glyphs[i].typ == gt_break || is_absolute_position(text, &glyphs[i])) && first_visible < i &&
        i < last_visible) {
      return true;
    }
  }
  return false;
}

NODISCARD static error wrap_text(struct wstr const *const text,
                                 struct glyph *const glyphs,
                                 size_t const num_glyphs,
                                 struct wordwrap_settings const *const wws,
                                 enum wordwrap_mode const effective_mode,
                                 bool const ginza_mode,
                                 bool const ginza_ready,
                                 struct ginza_client *const ginza,
                                 double const max_width_override,
                                 bool const stop_after_first_break,
                                 bool *const ginza_analyzed,
                                 bool *const ginza_no_wrap,
                                 struct wrap_result *const out) {
  error err;
  struct wordwrap_settings local = *wws;
  local.max_width = max_width_override;
  struct wstr processed = {0};
  *out = (struct wrap_result){
      .min_width = DBL_MAX,
      .max_width = 0.,
  };

  err = sgrow(&processed, text->len);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }

  int const rule = wordwrap_mode_to_rule(effective_mode);
  if (!rule) {
    err = emsg_i18nf(
        err_type_generic, err_unexpected, NSTR("%d"), gettext("%1$d is invalid word wrap mode."), effective_mode);
    goto cleanup;
  }

  struct line_reader lr = {.glyphs = glyphs, .linehead = 0};
  size_t gpos = 0;
  double x = 0;
  double x_min = INT_MAX;
  double x_max = INT_MIN;
  double max_width = *ginza_no_wrap ? DBL_MAX : calc_max_width(text, &lr, &local);
  while (gpos < num_glyphs) {
    struct glyph const *const g = &glyphs[gpos];
    if (g->typ == gt_break) {
      err = write_text(text, glyphs, lr.linehead, gpos + 1, &processed);
      if (efailed(err)) {
        err = ethru(err);
        goto cleanup;
      }
      wrap_result_record_line(out, calc_line_width_range(text, glyphs, lr.linehead, gpos, &local));
      x = 0;
      x_min = INT_MAX;
      x_max = INT_MIN;
      lr.linehead = ++gpos;
      max_width = *ginza_no_wrap ? DBL_MAX : calc_max_width(text, &lr, &local);
      continue;
    }
    if (g->typ == gt_kerning) {
      x += g->u.kerning.x;
      ++gpos;
      continue;
    }
    if (g->typ == gt_tag) {
      if (g->u.tag.type != aviutl_text_tag_type_position) {
        ++gpos;
        continue;
      }
      struct aviutl_text_tag tag;
      struct aviutl_text_tag_position tag_pos;
      aviutl_text_parse_tag(text->ptr, text->len, g->pos, &tag);
      aviutl_text_get_position(text->ptr, &tag, &tag_pos);
      if (tag_pos.x_type == aviutl_text_tag_position_type_absolute) {
        err = write_text(text, glyphs, lr.linehead, gpos + 1, &processed);
        if (efailed(err)) {
          err = ethru(err);
          goto cleanup;
        }
        wrap_result_record_line(out, calc_line_width_range(text, glyphs, lr.linehead, gpos, &local));
        x = 0;
        x_min = INT_MAX;
        x_max = INT_MIN;
        lr.linehead = ++gpos;
        max_width = *ginza_no_wrap ? DBL_MAX : calc_max_width(text, &lr, &local);
        continue;
      }
      x += tag_pos.x;
      ++gpos;
      continue;
    }
    if (g->typ == gt_tag_ex) {
      if (g->u.tag_ex.type != aviutl_text_ex_tag_type_position) {
        ++gpos;
        continue;
      }
      struct aviutl_text_ex_tag tag_ex;
      struct aviutl_text_ex_tag_position tag_ex_pos;
      aviutl_text_ex_parse_tag(text->ptr, text->len, g->pos, &tag_ex);
      aviutl_text_ex_get_position(text->ptr, &tag_ex, &tag_ex_pos);
      if (tag_ex_pos.x_type == aviutl_text_ex_tag_position_type_absolute) {
        err = write_text(text, glyphs, lr.linehead, gpos + 1, &processed);
        if (efailed(err)) {
          err = ethru(err);
          goto cleanup;
        }
        wrap_result_record_line(out, calc_line_width_range(text, glyphs, lr.linehead, gpos, &local));
        x = 0;
        x_min = INT_MAX;
        x_max = INT_MIN;
        lr.linehead = ++gpos;
        max_width = *ginza_no_wrap ? DBL_MAX : calc_max_width(text, &lr, &local);
        continue;
      }
      x += tag_ex_pos.x * (double)(g->u.tag_ex.current_unit) * .01;
      ++gpos;
      continue;
    }
    x_min = dmin(x_min, x + (double)(g->u.glyph.ptGlyphOriginX));
    x_max = dmax(x_max, x + (double)(g->u.glyph.ptGlyphOriginX + g->u.glyph.BlackBoxX));
    x += (double)(g->u.glyph.CellIncX + wws->letter_spacing);

    if (x_max - x_min <= max_width) {
      ++gpos;
      continue;
    }

    if (ginza_mode && ginza_ready && !*ginza_analyzed && ginza) {
      bool analyzed = false;
      error gerr = ginza_write_markers(text, glyphs, num_glyphs, ginza, wws->ginza_timeout_ms, &analyzed);
      if (efailed(gerr)) {
        efree(&gerr);
        *ginza_no_wrap = true;
        max_width = DBL_MAX;
        ++gpos;
        continue;
      }
      *ginza_analyzed = analyzed;
    }

    size_t break_gpos = line_reader_find_breakable(&lr, gpos, rule);
    if (break_gpos == SIZE_MAX) {
      // <nobr> 区間の内側では強制改行しない。
      // 区間の先頭文字にはフラグが付かないが、その直前は区間外なので改行できる。
      if (ginza_mode && wws->ginza_force_break && gpos > lr.linehead &&
          !(glyphs[gpos].flags & gt_not_breakable_by_nobr)) {
        break_gpos = gpos;
      } else {
        ++gpos;
        continue;
      }
    }

    wrap_result_record_line(out, calc_line_width_range(text, glyphs, lr.linehead, break_gpos, &local));
    err = write_text(text, glyphs, lr.linehead, break_gpos, &processed);
    if (efailed(err)) {
      err = ethru(err);
      goto cleanup;
    }
    err = scat(&processed, L"\n");
    if (efailed(err)) {
      err = ethru(err);
      goto cleanup;
    }
    gpos = break_gpos;
    while (gpos < num_glyphs) {
      if (glyphs[gpos].typ == gt_kerning || glyphs[gpos].typ == gt_tag || glyphs[gpos].typ == gt_tag_ex) {
        ++gpos;
        continue;
      }
      if (glyphs[gpos].u.glyph.ch == L' ') {
        ++gpos;
        continue;
      }
      break;
    }
    lr.linehead = gpos;
    x = 0;
    x_min = INT_MAX;
    x_max = INT_MIN;
    if (stop_after_first_break) {
      local.max_width = DBL_MAX;
    }
    max_width = *ginza_no_wrap ? DBL_MAX : calc_max_width(text, &lr, &local);
  }
  if (lr.linehead < num_glyphs) {
    err = write_text(text, glyphs, lr.linehead, num_glyphs, &processed);
    if (efailed(err)) {
      err = ethru(err);
      goto cleanup;
    }
    wrap_result_record_line(out, calc_line_width_range(text, glyphs, lr.linehead, num_glyphs, &local));
  }

  out->text = processed;
  processed = (struct wstr){0};
  out->analyzed = *ginza_analyzed;
  out->no_wrap = *ginza_no_wrap;
  return eok();

cleanup:
  eignore(sfree(&processed));
  wrap_result_free(out);
  return err;
}

static void read_lua_wstring_field(lua_State *L, int const table_index, char const *const key, struct wstr *dest) {
  lua_getfield(L, table_index, key);
  if (lua_isstring(L, -1)) {
    size_t len = 0;
    char const *const s = lua_tolstring(L, -1, &len);
    if (s) {
      struct wstr tmp = {0};
      error err = eok();
      if (len) {
        err = from_mbcs(&(struct str const){.ptr = ov_deconster_(s), .len = len}, &tmp);
      }
      if (efailed(err)) {
        efree(&err);
        eignore(sfree(&tmp));
      } else {
        eignore(sfree(dest));
        *dest = tmp;
      }
    }
  }
  lua_pop(L, 1);
}

static void read_lua_int_field(lua_State *L, int const table_index, char const *const key, int *dest) {
  lua_getfield(L, table_index, key);
  if (lua_isnumber(L, -1)) {
    *dest = (int)lua_tointeger(L, -1);
  }
  lua_pop(L, 1);
}

static void read_lua_bool_field(lua_State *L, int const table_index, char const *const key, bool *dest) {
  lua_getfield(L, table_index, key);
  if (!lua_isnil(L, -1)) {
    *dest = lua_toboolean(L, -1) ? true : false;
  }
  lua_pop(L, 1);
}

struct ginza_option_keys {
  char const *server;
  char const *model;
  char const *timeout_ms;
  char const *fallback;
  char const *threads;
  char const *force_break;
  char const *preload;
};

static struct ginza_option_keys const g_ginza_option_keys[gmk_max] = {
    {
        "server",
        "model",
        "timeout_ms",
        "fallback",
        "threads",
        "force_break",
        "preload",
    },
    {
        "electra_server",
        "electra_model",
        "electra_timeout_ms",
        "electra_fallback",
        "electra_threads",
        "electra_force_break",
        "electra_preload",
    },
    {
        "bert_large_server",
        "bert_large_model",
        "bert_large_timeout_ms",
        "bert_large_fallback",
        "bert_large_threads",
        "bert_large_force_break",
        "bert_large_preload",
    },
};

// Lua APIはエラー時にlongjmpするため、GiNZA APIのロック区間をlua_pcallで保護する。
// 実装はCのerrorを返し、ロックを解放してから元の呼び出し元でLuaエラーを送出する。
typedef error (*ginza_lua_body_fn)(lua_State *L, int *nresults);

struct ginza_protected_call {
  ginza_lua_body_fn body;
  char const *funcname;
  error err;
  int nresults;
};

static int ginza_protected_call_thunk(lua_State *L) {
  struct ginza_protected_call *const call = lua_touserdata(L, lua_upvalueindex(1));
  call->nresults = 0;
  call->err = call->body(L, &call->nresults);
  if (efailed(call->err)) {
    return 0;
  }
  return call->nresults;
}

static int call_ginza_lua_body(lua_State *L,
                               ginza_lua_body_fn const body,
                               int const max_args,
                               char const *const funcname) {
  int const num_args = lua_gettop(L);
  // thunk経由で実装が参照する引数だけを複製する（余分な引数は実装に渡さない）。
  int const copied_args = num_args > max_args ? max_args : num_args;
  struct ginza_protected_call call = {.body = body, .funcname = funcname, .err = eok(), .nresults = 0};

  lua_pushlightuserdata(L, &call);
  lua_pushcclosure(L, ginza_protected_call_thunk, 1);
  for (int i = 1; i <= copied_args; ++i) {
    lua_pushvalue(L, i);
  }

  lock_ginza_api();
  int const status = lua_pcall(L, copied_args, LUA_MULTRET, 0);
  unlock_ginza_api();

  if (status != 0) {
    return lua_error(L);
  }
  if (efailed(call.err)) {
    return luafn_err_(L, call.err, call.funcname);
  }
  return call.nresults;
}

static error luafn_setginzaoptions_impl(lua_State *L, int *const nresults) {
  (void)nresults;
  ensure_ginza_options();
  if (!lua_istable(L, 1)) {
    return eok();
  }

  struct ginza_options opts[gmk_max] = {0};
  int copied = 0;
  for (int kind = 0; kind < gmk_max; ++kind) {
    error copy_err = ginza_options_copy(&opts[kind], &g_ginza_options[kind]);
    if (efailed(copy_err)) {
      for (int i = 0; i < copied; ++i) {
        ginza_options_free(&opts[i]);
      }
      return copy_err;
    }
    ++copied;
  }

  for (int kind = 0; kind < gmk_max; ++kind) {
    struct ginza_options *const opt = &opts[kind];
    struct ginza_option_keys const *const keys = &g_ginza_option_keys[kind];
    read_lua_wstring_field(L, 1, keys->server, &opt->server);
    read_lua_wstring_field(L, 1, keys->model, &opt->model);
    int timeout_ms = (int)opt->timeout_ms;
    read_lua_int_field(L, 1, keys->timeout_ms, &timeout_ms);
    read_lua_int_field(L, 1, keys->fallback, &opt->fallback);
    read_lua_int_field(L, 1, keys->threads, &opt->threads);
    read_lua_bool_field(L, 1, keys->force_break, &opt->force_break);
    read_lua_bool_field(L, 1, keys->preload, &opt->preload);

    opt->timeout_ms = (uint32_t)imax(10, imin(5000, timeout_ms));
    opt->threads = imax(0, imin(64, opt->threads));
    if (opt->fallback < -1 || opt->fallback > 3) {
      opt->fallback = 0;
    }
  }

  for (int kind = 0; kind < gmk_max; ++kind) {
    ginza_options_free(&g_ginza_options[kind]);
    g_ginza_options[kind] = opts[kind];
    opts[kind] = (struct ginza_options){0};
  }

  for (int kind = 0; kind < gmk_max; ++kind) {
    eignore(sfree(&g_ginza_model_utf8[kind]));
    if (g_ginza_options[kind].model.ptr && g_ginza_options[kind].model.len) {
      error err = to_utf8(&g_ginza_options[kind].model, &g_ginza_model_utf8[kind]);
      if (efailed(err)) {
        efree(&err);
      }
    }
  }

  // 設定を適用する場合は、サーバーやモデルの切り替えの有無にかかわらず、
  // 以前の折り返し結果を再利用しないようキャッシュをクリアする。
  text_cache_clear();

  error err = ensure_ginza_client();
  if (efailed(err)) {
    return err;
  }
  for (int kind = 0; kind < gmk_max; ++kind) {
    if (kind != gmk_standard && !g_ginza_clients[kind]) {
      continue;
    }
    struct ginza_options config = g_ginza_options[kind];
    config.preload = false;
    err = ginza_client_configure(g_ginza_clients[kind], &config);
    if (efailed(err)) {
      return err;
    }
  }
  for (int kind = 0; kind < gmk_max; ++kind) {
    if (!g_ginza_options[kind].preload) {
      continue;
    }
    if (kind != gmk_standard && !g_ginza_clients[kind]) {
      continue;
    }
    if (!ginza_kind_is_installed((enum ginza_model_kind)kind, NULL, NULL)) {
      continue;
    }
    err = ginza_client_preload(g_ginza_clients[kind]);
    if (efailed(err)) {
      return err;
    }
  }
  return eok();
}

int luafn_setginzaoptions(lua_State *L) {
  return call_ginza_lua_body(L, luafn_setginzaoptions_impl, 1, "luafn_setginzaoptions_impl");
}

static error luafn_wordwrap_impl(lua_State *L, int *const nresults) {
  error err = eok();
  struct wstr text = {0};
  struct wordwrap_settings wws;
  struct canvas *canvas = NULL;
  struct glyph *glyphs = NULL;
  struct wrap_result chosen = {0};
  struct str result = {0};
  bool ginza_mode = false;
  bool ginza_ready = false;
  bool ginza_no_wrap = false;
  bool ginza_analyzed = false;

  int const num_params = lua_gettop(L);
  if (num_params < 1) {
    err = emsg_i18n(err_type_generic, err_invalid_arugment, gettext("too few arguments."));
    goto cleanup;
  }

  size_t text_mbcs_len = 0;
  char const *const text_mbcs = lua_tolstring(L, 1, &text_mbcs_len);
  if (!text_mbcs) {
    err = emsg_i18n(err_type_generic, err_invalid_arugment, gettext("text is not a string type."));
    goto cleanup;
  }

  err = initialize_params(num_params >= 2 ? L : NULL, 2, &wws);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }

  if (wws.mode == wwm_disabled) {
    lua_pushvalue(L, 1);
    goto cleanup;
  }

  enum wordwrap_mode const effective_mode = wws.mode;
  enum ginza_model_kind const kind = wordwrap_mode_to_ginza_kind(effective_mode);
  ginza_mode = kind < gmk_max;
  struct ginza_client *ginza = ginza_mode ? g_ginza_clients[kind] : NULL;
  if (ginza_mode) {
    error gerr = ensure_ginza_client_for(kind);
    if (efailed(gerr)) {
      efree(&gerr);
    }
    ginza = g_ginza_clients[kind];
    if (ginza) {
      ginza_ready = ginza_client_is_ready(ginza);
      if (!ginza_ready) {
        wchar_t const *install_reason = NULL;
        if (!ginza_kind_is_installed(kind, &install_reason, NULL)) {
          ginza_client_set_last_error(ginza, install_reason ? install_reason : L"GiNZA helper is not installed");
        } else {
          error perr = ginza_client_preload(ginza);
          if (efailed(perr)) {
            efree(&perr);
          }
          ginza_ready = ginza_client_is_ready(ginza);
        }
      }
    }
    if (!ginza_ready) {
      ginza_no_wrap = true;
    }
  }
  wws.ginza_ready = ginza_ready;

  char const *model_name = "ja";
  size_t model_name_len = strlen(model_name);

  enum ginza_model_kind const hash_kind = ginza_mode ? kind : gmk_standard;
  struct str const *const ginza_model_str = &g_ginza_model_utf8[hash_kind];
  char const *const ginza_model =
      ginza_model_str->ptr && ginza_model_str->len ? ginza_model_str->ptr : g_ginza_model_names_utf8[hash_kind];
  size_t const ginza_model_len =
      ginza_model_str->ptr && ginza_model_str->len ? ginza_model_str->len : strlen(g_ginza_model_names_utf8[hash_kind]);
  uint64_t const hash =
      calc_hash(&wws, text_mbcs, text_mbcs_len, model_name, model_name_len, ginza_model, ginza_model_len);
#ifdef WW_DEBUG
  {
    wchar_t buf[128] = {0};
    wsprintfW(buf, L"hash: %08x %08x", (int)((hash >> 32) & 0xffffffff), (int)(hash & 0xffffffff));
    OutputDebugStringW(buf);
  }
#endif
  struct text_cache *cache = text_cache_get(hash);
  if (cache->hash == hash) {
    ginza_analyzed = true;
    lua_pushlstring(L, cache->text.ptr, cache->text.len);
    goto cleanup;
  }

  err = from_mbcs(&(struct str const){.ptr = ov_deconster_(text_mbcs), .len = text_mbcs_len}, &text);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }

  // ExEditは &#60;s&#62; のようなタグに対応している。
  unescape_number_refs(&text);

  err = canvas_create(&canvas);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }

  // 改行位置にかかわらず各文字の幅は変わらず、最終的には全文字分の幅が必要なため、まず全文字の幅を取得する。
  err = create_glyph_metrics_list(
      text.ptr, text.len, wws.monospace, wws.high_resolution, canvas, &wws.initial_font, &glyphs);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }

#ifdef WW_DEBUG
  glyph_dump(glyphs);
#endif

  size_t const num_glyphs = OV_ARRAY_LENGTH(glyphs);
  bool used_no_wrap = false;

  // no_wrap_width: width内に収まる単一行テキストを、no_wrap_width付近で1回だけ改行する。
  if (wws.no_wrap_width > 0. && wws.no_wrap_width < wws.max_width && !ginza_no_wrap &&
      !has_fixed_break(&text, glyphs, num_glyphs)) {
    size_t first_visible = 0;
    size_t last_visible = 0;
    double total_width = 0.;
    if (get_visible_range(glyphs, num_glyphs, &first_visible, &last_visible)) {
      total_width = calc_line_width_range(&text, glyphs, first_visible, last_visible + 1, &wws);
    }
    if (total_width <= wws.max_width && total_width > wws.no_wrap_width) {
      struct wrap_result base = {0};
      err = wrap_text(&text,
                      glyphs,
                      num_glyphs,
                      &wws,
                      effective_mode,
                      ginza_mode,
                      ginza_ready,
                      ginza,
                      wws.no_wrap_width,
                      true,
                      &ginza_analyzed,
                      &ginza_no_wrap,
                      &base);
      if (efailed(err)) {
        err = ethru(err);
        goto cleanup;
      }
      if (!base.no_wrap && base.content_line_count == 2) {
        chosen = base;
        used_no_wrap = true;

        // no_wrap_widthの改行位置は初期値にすぎない。
        // balance_ratioが有効ならwidthまで改行位置を動かして行幅を揃える。
        if (wws.balance_ratio < 100. && total_width > wws.no_wrap_width + 1. &&
            !wrap_result_meets_balance(&chosen, wws.balance_ratio)) {
          double const lower = wws.no_wrap_width;
          double const upper = total_width;
          int const steps = 64;
          struct wrap_result best = {0};
          bool best_set = false;
          bool found = false;
          for (int i = 1; i < steps; ++i) {
            double const w = lower + (upper - lower) * (double)i / (double)steps;
            struct wrap_result cand = {0};
            err = wrap_text(&text,
                            glyphs,
                            num_glyphs,
                            &wws,
                            effective_mode,
                            ginza_mode,
                            ginza_ready,
                            ginza,
                            w,
                            true,
                            &ginza_analyzed,
                            &ginza_no_wrap,
                            &cand);
            if (efailed(err)) {
              wrap_result_free(&cand);
              wrap_result_free(&best);
              err = ethru(err);
              goto cleanup;
            }
            if (!cand.no_wrap && cand.content_line_count == 2) {
              if (wrap_result_meets_balance(&cand, wws.balance_ratio)) {
                wrap_result_free(&chosen);
                chosen = cand;
                found = true;
                break;
              }
              if (wrap_result_is_better(&cand, &chosen) && (!best_set || wrap_result_is_better(&cand, &best))) {
                wrap_result_free(&best);
                best = cand;
                best_set = true;
              } else {
                wrap_result_free(&cand);
              }
            } else {
              wrap_result_free(&cand);
            }
            if (ginza_no_wrap) {
              break;
            }
          }
          if (!found && best_set) {
            wrap_result_free(&chosen);
            chosen = best;
            best = (struct wrap_result){0};
          }
          wrap_result_free(&best);
        }
      } else {
        wrap_result_free(&base);
      }
    }
  }

  if (!used_no_wrap) {
    err = wrap_text(&text,
                    glyphs,
                    num_glyphs,
                    &wws,
                    effective_mode,
                    ginza_mode,
                    ginza_ready,
                    ginza,
                    wws.max_width,
                    false,
                    &ginza_analyzed,
                    &ginza_no_wrap,
                    &chosen);
    if (efailed(err)) {
      err = ethru(err);
      goto cleanup;
    }

    size_t const baseline_line_count = chosen.content_line_count;
    if (wws.balance_ratio < 100. && baseline_line_count >= 2 && !chosen.no_wrap &&
        !wrap_result_meets_balance(&chosen, wws.balance_ratio)) {
      struct wrap_result best = {0};
      bool best_set = false;
      bool found = false;
      double found_width = 0.;
      double last_fail_width = wws.max_width;
      int line_increase_count = 0;
      for (int i = 1; i <= 40 && !ginza_no_wrap; ++i) {
        double const w = wws.max_width * (1. - (double)i * .02);
        if (w <= 1.) {
          break;
        }
        struct wrap_result cand = {0};
        err = wrap_text(&text,
                        glyphs,
                        num_glyphs,
                        &wws,
                        effective_mode,
                        ginza_mode,
                        ginza_ready,
                        ginza,
                        w,
                        false,
                        &ginza_analyzed,
                        &ginza_no_wrap,
                        &cand);
        if (efailed(err)) {
          wrap_result_free(&cand);
          wrap_result_free(&best);
          err = ethru(err);
          goto cleanup;
        }
        if (cand.content_line_count <= baseline_line_count) {
          line_increase_count = 0;
          if (wrap_result_meets_balance(&cand, wws.balance_ratio)) {
            wrap_result_free(&chosen);
            chosen = cand;
            found = true;
            found_width = w;
            break;
          }
          if (wrap_result_is_better(&cand, &chosen) && (!best_set || wrap_result_is_better(&cand, &best))) {
            wrap_result_free(&best);
            best = cand;
            best_set = true;
          } else {
            wrap_result_free(&cand);
          }
          last_fail_width = w;
        } else {
          wrap_result_free(&cand);
          last_fail_width = w;
          if (++line_increase_count >= 3) {
            break;
          }
        }
      }

      if (found) {
        // 目標を満たす最も広い幅に戻し、必要以上に揃えないようにする。
        double lo = found_width;
        double hi = last_fail_width;
        for (int iter = 0; iter < 8 && hi - lo > .5 && !ginza_no_wrap; ++iter) {
          double const mid = (lo + hi) * .5;
          struct wrap_result cand = {0};
          err = wrap_text(&text,
                          glyphs,
                          num_glyphs,
                          &wws,
                          effective_mode,
                          ginza_mode,
                          ginza_ready,
                          ginza,
                          mid,
                          false,
                          &ginza_analyzed,
                          &ginza_no_wrap,
                          &cand);
          if (efailed(err)) {
            wrap_result_free(&cand);
            wrap_result_free(&best);
            err = ethru(err);
            goto cleanup;
          }
          if (cand.content_line_count <= baseline_line_count && wrap_result_meets_balance(&cand, wws.balance_ratio)) {
            lo = mid;
            wrap_result_free(&chosen);
            chosen = cand;
          } else {
            wrap_result_free(&cand);
            hi = mid;
          }
        }
      } else if (best_set) {
        wrap_result_free(&chosen);
        chosen = best;
        best = (struct wrap_result){0};
      }
      wrap_result_free(&best);
    }
  }

#ifdef WW_DEBUG
  OutputDebugStringW(chosen.text.ptr);
#endif

  err = to_mbcs(&chosen.text, &result);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  bool const cacheable = !chosen.no_wrap && !ginza_no_wrap;
  if (cacheable) {
    cache->hash = hash;
    eignore(sfree(&cache->text));
    cache->text = result;
    result = (struct str){0};
    lua_pushlstring(L, cache->text.ptr, cache->text.len);
  } else {
    lua_pushlstring(L, result.ptr ? result.ptr : "", result.len);
  }
cleanup:
  if (result.ptr) {
    eignore(sfree(&result));
  }
  wrap_result_free(&chosen);
  if (canvas) {
    canvas_destroy(&canvas);
  }
  if (glyphs) {
    OV_ARRAY_DESTROY(&glyphs);
  }
  if (text.ptr) {
    eignore(sfree(&text));
  }
  if (efailed(err)) {
    return err;
  }
  // GiNZAモードでは、折り返しが不要なため文節解析を省略した場合も、GiNZAがREADYなら
  // 成功として返す。GiNZAがREADYでない場合と解析に失敗した場合にのみfalseを返し、
  // Lua側でフォールバック処理へ移行できるようにする（非GiNZAモードでは常にfalse）。
  lua_pushboolean(L, ginza_analyzed || (ginza_mode && ginza_ready && !ginza_no_wrap));
  *nresults = 2;
  return eok();
}

int luafn_wordwrap(lua_State *L) {
  return call_ginza_lua_body(L, luafn_wordwrap_impl, 2, "luafn_wordwrap_impl");
}

bool ginza_wordwrap_is_ready(void) {
  lock_ginza_api();
  bool const ready = g_ginza_clients[gmk_standard] && ginza_client_is_ready(g_ginza_clients[gmk_standard]);
  unlock_ginza_api();
  return ready;
}

bool ginza_wordwrap_is_ready_mode(int const mode) {
  enum ginza_model_kind kind = gmk_standard;
  if (mode == WORDWRAP_MODE_GINZA_ELECTRA) {
    kind = gmk_electra;
  } else if (mode == WORDWRAP_MODE_GINZA_BERT_LARGE) {
    kind = gmk_bert_large;
  }
  if (kind == gmk_standard) {
    return ginza_wordwrap_is_ready();
  }
  lock_ginza_api();
  bool const ready = g_ginza_clients[kind] && ginza_client_is_ready(g_ginza_clients[kind]);
  unlock_ginza_api();
  return ready;
}

void ginza_wordwrap_last_error(struct wstr *const dest) {
  if (!dest) {
    return;
  }
  lock_ginza_api();
  if (g_ginza_clients[gmk_standard]) {
    ginza_client_last_error(g_ginza_clients[gmk_standard], dest);
  }
  unlock_ginza_api();
}

void ginza_wordwrap_last_error_mode(int const mode, struct wstr *const dest) {
  if (!dest) {
    return;
  }
  enum ginza_model_kind kind = gmk_standard;
  if (mode == WORDWRAP_MODE_GINZA_ELECTRA) {
    kind = gmk_electra;
  } else if (mode == WORDWRAP_MODE_GINZA_BERT_LARGE) {
    kind = gmk_bert_large;
  }
  lock_ginza_api();
  struct ginza_client *const client = g_ginza_clients[kind];
  if (client) {
    ginza_client_last_error(client, dest);
  }
  unlock_ginza_api();
}

static bool path_is_file(wchar_t const *const path) {
  if (!path || !path[0]) {
    return false;
  }
  DWORD const attr = GetFileAttributesW(path);
  return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static bool path_is_dir(wchar_t const *const path) {
  if (!path || !path[0]) {
    return false;
  }
  DWORD const attr = GetFileAttributesW(path);
  return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

static void strip_file_name_local(struct wstr *const path) {
  if (!path || !path->ptr) {
    return;
  }
  wchar_t *p = wcsrchr(path->ptr, L'\\');
  if (!p) {
    p = wcsrchr(path->ptr, L'/');
  }
  if (p) {
    *p = L'\0';
    path->len = (size_t)(p - path->ptr);
  }
}

static bool model_dir_has_config(struct wstr const *const ginza_dir, struct wstr const *const model) {
  if (!model || !model->ptr || model->len == 0) {
    return false;
  }
  bool const absolute = model->ptr[0] == L'\\' || model->ptr[0] == L'/' ||
                        (model->len >= 2 && model->ptr[1] == L':');
  struct wstr candidate = {0};
  bool ok = false;
  error err;
  if (absolute) {
    err = scpy(&candidate, model->ptr);
    if (efailed(err)) {
      goto cleanup;
    }
    if (!path_is_dir(candidate.ptr)) {
      goto cleanup;
    }
  } else {
    err = scpym(&candidate, ginza_dir->ptr, L"\\", model->ptr);
    if (efailed(err)) {
      goto cleanup;
    }
    if (!path_is_dir(candidate.ptr)) {
      eignore(sfree(&candidate));
      err = scpym(&candidate, ginza_dir->ptr, L"\\models\\", model->ptr);
      if (efailed(err)) {
        goto cleanup;
      }
      if (!path_is_dir(candidate.ptr)) {
        goto cleanup;
      }
    }
  }
  err = scat(&candidate, L"\\config.cfg");
  if (efailed(err)) {
    goto cleanup;
  }
  ok = path_is_file(candidate.ptr);
cleanup:
  if (efailed(err)) {
    efree(&err);
  }
  eignore(sfree(&candidate));
  return ok;
}

// Hugging Face Hubの標準キャッシュに高精度モデルのTransformerデータが配置されているか確認する。
// キャッシュ先は %USERPROFILE%\.cache\huggingface\hubで、huggingface_hubのスナップショット構造に合わせる。
static bool hf_snapshot_model_installed(wchar_t const *const repo, wchar_t const *const revision) {
  if (!repo || !revision) {
    return false;
  }
  wchar_t profile[4096] = {0};
  DWORD const len =
      GetEnvironmentVariableW(L"USERPROFILE", profile, (DWORD)(sizeof(profile) / sizeof(profile[0])));
  if (len == 0 || len >= sizeof(profile) / sizeof(profile[0])) {
    return false;
  }
  struct wstr path = {0};
  bool ok = false;
  error err = scpym(&path, profile, L"\\.cache\\huggingface\\hub\\", repo, L"\\snapshots\\", revision,
                    L"\\model.safetensors");
  if (efailed(err)) {
    efree(&err);
  } else {
    ok = path_is_file(path.ptr);
  }
  eignore(sfree(&path));
  return ok;
}

// 導入チェックの失敗理由と、GiNZA Monitor用の状態区分を同時に設定する。
static void set_install_result(wchar_t const **reason, enum psdtoolkit_ginza_monitor_state *install_state,
                               wchar_t const *text, enum psdtoolkit_ginza_monitor_state state) {
  if (reason) {
    *reason = text;
  }
  if (install_state) {
    *install_state = state;
  }
}

static bool ginza_kind_is_installed(enum ginza_model_kind const kind, wchar_t const **reason,
                                    enum psdtoolkit_ginza_monitor_state *install_state) {
  if (reason) {
    *reason = NULL;
  }
  if (install_state) {
    *install_state = psdtoolkit_ginza_monitor_not_installed;
  }
  if (kind < gmk_standard || kind >= gmk_max) {
    return false;
  }
  struct ginza_options const *const opt = &g_ginza_options[kind];
  if (!opt->server.ptr || !opt->server.len) {
    set_install_result(reason, install_state, L"GiNZA helper is not installed",
                       psdtoolkit_ginza_monitor_not_installed);
    return false;
  }

  struct wstr ginza_dir = {0};
  struct wstr server = {0};
  struct wstr dir = {0};
  struct wstr path = {0};
  bool ok = false;
  error err = ginza_get_install_dir(&ginza_dir);
  if (efailed(err)) {
    goto cleanup;
  }
  bool const server_absolute = opt->server.ptr[0] == L'\\' || opt->server.ptr[0] == L'/' ||
                               (opt->server.len >= 2 && opt->server.ptr[1] == L':');
  if (server_absolute) {
    err = scpy(&server, opt->server.ptr);
  } else {
    err = scpym(&server, ginza_dir.ptr, L"\\", opt->server.ptr);
  }
  if (efailed(err)) {
    goto cleanup;
  }
  if (!path_is_file(server.ptr)) {
    set_install_result(reason, install_state, L"GiNZA helper is not installed",
                       psdtoolkit_ginza_monitor_not_installed);
    goto cleanup;
  }
  err = scpy(&dir, server.ptr);
  if (efailed(err)) {
    goto cleanup;
  }
  strip_file_name_local(&dir);

  wchar_t const *site_packages = L"site-packages";
  wchar_t const *hf_repo = NULL;
  wchar_t const *hf_revision = NULL;
  wchar_t const *missing_runtime = L"GiNZA runtime is not installed";
  switch (kind) {
  case gmk_standard:
    site_packages = L"site-packages";
    break;
  case gmk_electra:
    site_packages = L"site-packages-electra";
    // リポジトリ名とリビジョンはsrc/ginza/hf-electra.jsonと一致させる。
    hf_repo = L"models--megagonlabs--transformers-ud-japanese-electra-base-ginza-v5.3";
    hf_revision = L"5858be1efff32fcac88a6d2e3747df129c9dfe4a";
    missing_runtime = L"GiNZA Electra runtime is not installed";
    break;
  case gmk_bert_large:
    site_packages = L"site-packages-bert-large";
    // リポジトリ名とリビジョンはsrc/ginza/hf-bert-large.jsonと一致させる。
    hf_repo = L"models--megagonlabs--transformers-ud-japanese-bert-large-ginza";
    hf_revision = L"7683285d102ba2098cf5f2641388cd69c7406241";
    missing_runtime = L"GiNZA BERT Large runtime is not installed";
    break;
  default:
    goto cleanup;
  }

  err = scpym(&path, dir.ptr, L"\\runtime\\python.exe");
  if (efailed(err)) {
    goto cleanup;
  }
  if (!path_is_file(path.ptr)) {
    set_install_result(reason, install_state, L"GiNZA runtime is not installed",
                       psdtoolkit_ginza_monitor_runtime_missing);
    goto cleanup;
  }
  eignore(sfree(&path));

  err = scpym(&path, dir.ptr, L"\\", site_packages);
  if (efailed(err)) {
    goto cleanup;
  }
  if (!path_is_dir(path.ptr)) {
    set_install_result(reason, install_state, missing_runtime, psdtoolkit_ginza_monitor_runtime_missing);
    goto cleanup;
  }
  eignore(sfree(&path));

  if (hf_repo) {
    if (!hf_snapshot_model_installed(hf_repo, hf_revision)) {
      set_install_result(reason, install_state, L"GiNZA transformer data is not installed",
                         psdtoolkit_ginza_monitor_transformer_missing);
      goto cleanup;
    }
  }

  if (!model_dir_has_config(&dir, &opt->model)) {
    set_install_result(reason, install_state, L"GiNZA model files are not installed",
                       psdtoolkit_ginza_monitor_model_missing);
    goto cleanup;
  }
  ok = true;
cleanup:
  if (efailed(err)) {
    efree(&err);
  }
  eignore(sfree(&path));
  eignore(sfree(&dir));
  eignore(sfree(&server));
  eignore(sfree(&ginza_dir));
  return ok;
}

void ginza_wordwrap_warmup(unsigned int const flags) {
  lock_ginza_api();
  ensure_ginza_options();
  for (int kind = 0; kind < gmk_max; ++kind) {
    if ((flags & (1u << kind)) == 0) {
      continue;
    }
    if (!ginza_kind_is_installed((enum ginza_model_kind)kind, NULL, NULL)) {
      continue;
    }
    error err = ensure_ginza_client_for((enum ginza_model_kind)kind);
    if (efailed(err)) {
      efree(&err);
      continue;
    }
    err = ginza_client_preload(g_ginza_clients[kind]);
    if (efailed(err)) {
      efree(&err);
    }
  }
  unlock_ginza_api();
}

void ginza_wordwrap_set_external_owner(void) {
  lock_ginza_api();
  g_ginza_external_owner = true;
  unlock_ginza_api();
}

bool ginza_wordwrap_is_external_owner(void) {
  lock_ginza_api();
  bool const external = g_ginza_external_owner;
  unlock_ginza_api();
  return external;
}

// ginza_stateをGiNZA Monitor用の状態へ変換する。
static int monitor_state_from_client_state(enum ginza_state state) {
  switch (state) {
  case ginza_state_starting:
    return psdtoolkit_ginza_monitor_starting;
  case ginza_state_ready:
    return psdtoolkit_ginza_monitor_ready;
  case ginza_state_failed:
    return psdtoolkit_ginza_monitor_failed;
  case ginza_state_stopped:
  default:
    return psdtoolkit_ginza_monitor_stopped;
  }
}

void ginza_monitor_get(int kind, struct psdtoolkit_ginza_monitor_info *info) {
  if (!info) {
    return;
  }
  *info = (struct psdtoolkit_ginza_monitor_info){0};
  if (kind < gmk_standard || kind >= gmk_max) {
    return;
  }
  lock_ginza_api();
  // インストールチェックは設定(server/model)を参照するため、未初期化なら既定値を用意する。
  ensure_ginza_options();
  enum psdtoolkit_ginza_monitor_state install_state = psdtoolkit_ginza_monitor_not_installed;
  if (!ginza_kind_is_installed((enum ginza_model_kind)kind, NULL, &install_state)) {
    info->state = (int)install_state;
    unlock_ginza_api();
    return;
  }
  struct ginza_client *const client = g_ginza_clients[kind];
  if (!client) {
    // 導入済みでも、ウォームアップや折り返し処理が走るまでクライアントは作られない。
    info->state = psdtoolkit_ginza_monitor_stopped;
    unlock_ginza_api();
    return;
  }
  info->state = monitor_state_from_client_state(ginza_client_state(client));
  if (info->state == psdtoolkit_ginza_monitor_ready) {
    ginza_client_versions(client, info->active_model, sizeof(info->active_model) / sizeof(info->active_model[0]),
                          info->ginza_version, sizeof(info->ginza_version) / sizeof(info->ginza_version[0]),
                          info->spacy_version, sizeof(info->spacy_version) / sizeof(info->spacy_version[0]));
  } else if (info->state == psdtoolkit_ginza_monitor_failed) {
    struct wstr message = {0};
    ginza_client_last_error(client, &message);
    if (message.ptr && message.len) {
      // 固定バッファに収まるよう切り詰めてコピーする。
      size_t cap = sizeof(info->last_error) / sizeof(info->last_error[0]) - 1;
      size_t len = message.len < cap ? message.len : cap;
      wmemcpy(info->last_error, message.ptr, len);
      info->last_error[len] = L'\0';
    }
    eignore(sfree(&message));
  }
  unlock_ginza_api();
}

void cleanup_wordwrap(void) {
  lock_ginza_api();
  for (int kind = 0; kind < gmk_max; ++kind) {
    if (g_ginza_clients[kind]) {
      ginza_client_destroy(&g_ginza_clients[kind]);
    }
    eignore(sfree(&g_ginza_model_utf8[kind]));
  }
  if (g_ginza_options_initialized) {
    for (int kind = 0; kind < gmk_max; ++kind) {
      ginza_options_free(&g_ginza_options[kind]);
    }
    g_ginza_options_initialized = false;
  }
  if (g_kerning_ctx) {
    kerning_context_destroy(&g_kerning_ctx);
  }
  text_cache_cleanup();
  unlock_ginza_api();
}
