#include "ginza_marker.h"

#include <ovarray.h>
#include <ovutil/str.h>
#include <ovutil/win32.h>

#include <string.h>

#include "../error_ptk.h"
#include "aviutl_text.h"
#include "aviutl_text_ex.h"

struct ginza_line_data {
  struct wstr text;
  size_t *cp_to_glyph;
  size_t cp_count;
};

static bool is_high_surrogate(wchar_t const ch) { return 0xd800 <= ch && ch < 0xdc00; }

static bool is_low_surrogate(wchar_t const ch) { return 0xdc00 <= ch && ch < 0xe000; }

static void free_lines(struct ginza_line_data *lines) {
  if (!lines) {
    return;
  }
  size_t const n = OV_ARRAY_LENGTH(lines);
  for (size_t i = 0; i < n; ++i) {
    eignore(sfree(&lines[i].text));
    OV_ARRAY_DESTROY(&lines[i].cp_to_glyph);
  }
  OV_ARRAY_DESTROY(&lines);
}

NODISCARD static error append_line(struct ginza_line_data **lines) {
  struct ginza_line_data line = {0};
  return OV_ARRAY_PUSH(lines, line);
}

NODISCARD static error append_char(struct ginza_line_data *line, wchar_t const *ch, size_t ch_len, size_t glyph_index) {
  error err = OV_ARRAY_GROW(&line->cp_to_glyph, line->cp_count + 1);
  if (efailed(err)) {
    return ethru(err);
  }
  line->cp_to_glyph[line->cp_count++] = glyph_index;
  err = sgrow(&line->text, line->text.len + ch_len);
  if (efailed(err)) {
    return ethru(err);
  }
  memcpy(line->text.ptr + line->text.len, ch, ch_len * sizeof(wchar_t));
  line->text.len += ch_len;
  return eok();
}

NODISCARD static error append_visible_glyph(struct ginza_line_data **lines,
                                            struct glyph const *const glyphs,
                                            size_t num_glyphs,
                                            size_t *const i) {
  struct ginza_line_data *line = &(*lines)[OV_ARRAY_LENGTH(*lines) - 1];
  struct glyph const *const g = &glyphs[*i];
  if (g->typ == gt_glyph_numref) {
    wchar_t const ch = g->u.glyph.ch;
    return append_char(line, &ch, 1, *i);
  }

  wchar_t const ch = g->u.glyph.ch;
  if (is_high_surrogate(ch) && *i + 1 < num_glyphs && glyphs[*i + 1].typ == gt_glyph &&
      is_low_surrogate(glyphs[*i + 1].u.glyph.ch)) {
    wchar_t const pair[2] = {ch, glyphs[*i + 1].u.glyph.ch};
    error err = append_char(line, pair, 2, *i);
    if (efailed(err)) {
      return err;
    }
    ++*i;
    return eok();
  }
  if (is_high_surrogate(ch) || is_low_surrogate(ch)) {
    wchar_t const replacement = 0xfffd;
    return append_char(line, &replacement, 1, *i);
  }
  return append_char(line, &ch, 1, *i);
}

static bool is_absolute_position(struct wstr const *text, struct glyph const *g) {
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
    struct aviutl_text_ex_tag tag;
    struct aviutl_text_ex_tag_position pos;
    if (!aviutl_text_ex_parse_tag(text->ptr, text->len, g->pos, &tag)) {
      return false;
    }
    aviutl_text_ex_get_position(text->ptr, &tag, &pos);
    return pos.x_type == aviutl_text_ex_tag_position_type_absolute;
  }
  return false;
}

NODISCARD static error
build_lines(struct wstr const *text, struct glyph const *glyphs, size_t num_glyphs, struct ginza_line_data **lines) {
  error err = append_line(lines);
  if (efailed(err)) {
    return ethru(err);
  }
  for (size_t i = 0; i < num_glyphs; ++i) {
    struct glyph const *const g = &glyphs[i];
    if (g->typ == gt_break || is_absolute_position(text, g)) {
      err = append_line(lines);
      if (efailed(err)) {
        return ethru(err);
      }
      continue;
    }
    if (g->typ == gt_tag || g->typ == gt_tag_ex || g->typ == gt_kerning) {
      continue;
    }
    err = append_visible_glyph(lines, glyphs, num_glyphs, &i);
    if (efailed(err)) {
      return ethru(err);
    }
  }

  // 末尾の空行は送らない。
  size_t const n = OV_ARRAY_LENGTH(*lines);
  if (n > 1 && (*lines)[n - 1].text.len == 0) {
    eignore(sfree(&(*lines)[n - 1].text));
    OV_ARRAY_DESTROY(&(*lines)[n - 1].cp_to_glyph);
    OV_ARRAY_SET_LENGTH(*lines, n - 1);
  }
  return eok();
}

NODISCARD static error convert_lines(struct ginza_line_data *lines, struct str **utf8, size_t *line_count) {
  size_t const n = OV_ARRAY_LENGTH(lines);
  struct str *dest = NULL;
  error err = OV_ARRAY_GROW(&dest, n);
  if (efailed(err)) {
    return ethru(err);
  }
  OV_ARRAY_SET_LENGTH(dest, n);
  memset(dest, 0, n * sizeof(struct str));
  for (size_t i = 0; i < n; ++i) {
    if (lines[i].text.len > 0) {
      err = to_utf8(&lines[i].text, &dest[i]);
      if (efailed(err)) {
        err = ethru(err);
        for (size_t j = 0; j < i; ++j) {
          eignore(sfree(&dest[j]));
        }
        OV_ARRAY_DESTROY(&dest);
        return err;
      }
    }
  }
  *utf8 = dest;
  *line_count = n;
  return eok();
}

static void free_utf8(struct str *utf8) {
  if (!utf8) {
    return;
  }
  size_t const n = OV_ARRAY_LENGTH(utf8);
  for (size_t i = 0; i < n; ++i) {
    eignore(sfree(&utf8[i]));
  }
  OV_ARRAY_DESTROY(&utf8);
}

NODISCARD error ginza_write_markers(struct wstr const *text,
                                    struct glyph *glyphs,
                                    size_t num_glyphs,
                                    struct ginza_client *client,
                                    uint32_t timeout_ms,
                                    bool *analyzed) {
  if (!text || !glyphs || !client || !analyzed) {
    return errg(err_invalid_arugment);
  }
  *analyzed = false;
  if (num_glyphs == 0) {
    *analyzed = true;
    return eok();
  }
  if (num_glyphs > (size_t)60000) {
    return err(err_type_ptk, err_ptk_ginza_too_large);
  }

  struct ginza_line_data *lines = NULL;
  struct str *utf8 = NULL;
  struct ginza_result result = {0};
  error err = build_lines(text, glyphs, num_glyphs, &lines);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  size_t line_count = 0;
  err = convert_lines(lines, &utf8, &line_count);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  err = ginza_client_analyze(client, utf8, line_count, timeout_ms, &result);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  if (result.line_count != line_count) {
    err = err(err_type_ptk, err_ptk_ginza_protocol_error);
    goto cleanup;
  }
  for (size_t i = 0; i < line_count; ++i) {
    struct ginza_line_data const *const line = &lines[i];
    for (size_t j = 0; j < result.lines[i].count; ++j) {
      uint32_t const boundary = result.lines[i].boundaries[j];
      if (boundary > 0 && (size_t)boundary < line->cp_count) {
        glyphs[line->cp_to_glyph[boundary]].flags |= gt_ginza_breakable;
      }
    }
  }
  glyphs[0].flags |= gt_ginza_marked;
  *analyzed = true;
cleanup:
  ginza_result_free(&result);
  free_utf8(utf8);
  free_lines(lines);
  return err;
}
