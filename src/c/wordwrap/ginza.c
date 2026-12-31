#include "ginza.h"

#include <ovthreads.h>
#include <ovutil/str.h>
#include <ovutil/win32.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <strsafe.h>
#include <limits.h>

#include "../error_ptk.h"

#define GINZA_MAGIC 0x475A5231u
#define GINZA_PROTOCOL_VERSION 1u

enum ginza_frame_type {
  ginza_frame_config = 1,
  ginza_frame_analyze = 2,
  ginza_frame_ready = 3,
  ginza_frame_result = 4,
  ginza_frame_error = 5,
};

enum {
  ginza_max_payload = 16 * 1024 * 1024,
  ginza_max_lines = 256,
  ginza_max_line_bytes = 20000 * 4,
};

struct ginza_frame_header {
  uint32_t magic;
  uint32_t type;
  uint32_t request_id;
  uint32_t payload_len;
};

struct ginza_client {
  struct ginza_options opt;

  HANDLE process;
  HANDLE pipe_in_w;
  HANDLE pipe_out_r;
  HANDLE pipe_err_r;
  HANDLE job;

  thrd_t reader_thread;
  thrd_t stderr_thread;
  bool reader_running;
  bool stderr_running;

  mtx_t mtx;
  mtx_t request_mtx;
  mtx_t lifecycle_mtx;
  HANDLE response_event;

  enum ginza_state state;
  bool shutting_down;
  uint32_t next_request_id;
  uint32_t pending_request_id;

  struct ginza_result response;
  bool response_is_error;
  int response_error_code;

  struct wstr last_error;
  struct wstr active_model;
  struct wstr ginza_version;
  struct wstr spacy_version;

  DWORD last_failure_tick;
  unsigned failure_count;
  unsigned analysis_error_count;
};

static void ods(wchar_t const *fmt, ...) {
  wchar_t format[512];
  wchar_t line[2048];
  va_list p;
  va_start(p, fmt);
  line[0] = L'\0';
  if (SUCCEEDED(StringCchPrintfW(format, _countof(format), L"ptk: ginza: %ls", fmt))) {
    // 長いパスでもバッファを超えないよう、境界付きの書式化で切り詰める。
    (void)StringCchVPrintfW(line, _countof(line), format, p);
    OutputDebugStringW(line);
  }
  va_end(p);
}

void ginza_options_init(struct ginza_options *opt) {
  if (!opt) {
    return;
  }
  *opt = (struct ginza_options){
      .timeout_ms = 150,
      .fallback = 0,
      .force_break = true,
      .threads = 1,
      .preload = true,
  };
}

void ginza_options_free(struct ginza_options *opt) {
  if (!opt) {
    return;
  }
  eignore(sfree(&opt->server));
  eignore(sfree(&opt->model));
  *opt = (struct ginza_options){0};
}

NODISCARD error ginza_options_copy(struct ginza_options *dest, struct ginza_options const *src) {
  if (!dest || !src) {
    return errg(err_invalid_arugment);
  }
  error err = eok();
  *dest = *src;
  dest->server = (struct wstr){0};
  dest->model = (struct wstr){0};
  if (src->server.ptr) {
    err = scpy(&dest->server, src->server.ptr);
    if (efailed(err)) {
      err = ethru(err);
      goto cleanup;
    }
  }
  if (src->model.ptr) {
    err = scpy(&dest->model, src->model.ptr);
    if (efailed(err)) {
      err = ethru(err);
      goto cleanup;
    }
  }
cleanup:
  if (efailed(err)) {
    ginza_options_free(dest);
  }
  return err;
}

static void set_last_error(struct ginza_client *ctx, wchar_t const *text) {
  if (!ctx) {
    return;
  }
  eignore(scpy(&ctx->last_error, text ? text : L""));
}

static void set_last_error_utf8(struct ginza_client *ctx, char const *text, size_t len) {
  if (!ctx) {
    return;
  }
  struct wstr tmp = {0};
  struct str src = {.ptr = ov_deconster_(text), .len = len};
  error err = from_utf8(&src, &tmp);
  if (efailed(err)) {
    efree(&err);
    set_last_error(ctx, L"GiNZA helper error");
    return;
  }
  eignore(scpy(&ctx->last_error, tmp.ptr));
  eignore(sfree(&tmp));
}

static bool ginza_file_exists(wchar_t const *path) {
  DWORD const attr = GetFileAttributesW(path);
  return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static void strip_file_name(struct wstr *path) {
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

NODISCARD error ginza_get_install_dir(struct wstr *dir) {
  if (!dir) {
    return errg(err_invalid_arugment);
  }
  struct wstr path = {0};
  error err = get_module_file_name(get_hinstance(), &path);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  // このDLLはscript\PSDToolKit配下に置かれるため、同じ階層のginzaを使う。
  strip_file_name(&path);
  err = scat(&path, L"\\ginza");
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  *dir = path;
  path = (struct wstr){0};
cleanup:
  eignore(sfree(&path));
  return err;
}

NODISCARD static error resolve_executable(struct ginza_client *ctx, struct wstr *cmd, struct wstr *workdir) {
  struct wstr dir = {0};
  struct wstr script = {0};
  struct wstr script_dir = {0};
  struct wstr python = {0};
  error err = ginza_get_install_dir(&dir);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }

  // 設定由来のサーバーパスに引用符が含まれると、コマンドラインが壊れるおそれがあるため拒否する。
  if (ctx->opt.server.ptr) {
    for (size_t i = 0; i < ctx->opt.server.len; ++i) {
      if (ctx->opt.server.ptr[i] == L'"') {
        err = errg(err_invalid_arugment);
        goto cleanup;
      }
    }
  }

  if (ctx->opt.server.len > 0) {
    if (ctx->opt.server.ptr[0] == L'\\' || (ctx->opt.server.len >= 2 && ctx->opt.server.ptr[1] == L':')) {
      err = scpy(&script, ctx->opt.server.ptr);
    } else {
      err = scpym(&script, dir.ptr, L"\\", ctx->opt.server.ptr);
    }
    if (efailed(err)) {
      err = ethru(err);
      goto cleanup;
    }
  } else {
    err = scpym(&script, dir.ptr, L"\\ginza_server.py");
    if (efailed(err)) {
      err = ethru(err);
      goto cleanup;
    }
  }

  if (!ginza_file_exists(script.ptr)) {
    err = err(err_type_ptk, err_ptk_ginza_not_installed);
    goto cleanup;
  }

  err = scpy(&script_dir, script.ptr);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  strip_file_name(&script_dir);
  err = scpym(&python, script_dir.ptr, L"\\runtime\\python.exe");
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  if (!ginza_file_exists(python.ptr)) {
    err = err(err_type_ptk, err_ptk_ginza_not_installed);
    goto cleanup;
  }

  err = scat(cmd, L"\"");
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  err = scat(cmd, python.ptr);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  err = scat(cmd, L"\" -I -u -B \"");
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  err = scat(cmd, script.ptr);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  err = scat(cmd, L"\"");
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  err = scpy(workdir, script_dir.ptr);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
cleanup:
  eignore(sfree(&python));
  eignore(sfree(&script_dir));
  eignore(sfree(&script));
  eignore(sfree(&dir));
  return err;
}

NODISCARD static error read_exact(HANDLE pipe, void *buf, size_t size) {
  char *p = buf;
  while (size > 0) {
    DWORD read = 0;
    DWORD const chunk = size > (size_t)0x7fffffff ? (DWORD)0x7fffffff : (DWORD)size;
    if (!ReadFile(pipe, p, chunk, &read, NULL)) {
      return errhr(HRESULT_FROM_WIN32(GetLastError()));
    }
    if (read == 0) {
      return errhr(HRESULT_FROM_WIN32(ERROR_BROKEN_PIPE));
    }
    p += read;
    size -= read;
  }
  return eok();
}

NODISCARD static error write_exact(HANDLE pipe, void const *buf, size_t size) {
  char const *p = buf;
  while (size > 0) {
    DWORD written = 0;
    DWORD const chunk = size > (size_t)0x7fffffff ? (DWORD)0x7fffffff : (DWORD)size;
    if (!WriteFile(pipe, p, chunk, &written, NULL)) {
      return errhr(HRESULT_FROM_WIN32(GetLastError()));
    }
    if (written == 0) {
      return errhr(HRESULT_FROM_WIN32(ERROR_BROKEN_PIPE));
    }
    p += written;
    size -= written;
  }
  return eok();
}

NODISCARD static error
write_frame(struct ginza_client *ctx, uint32_t type, uint32_t request_id, void const *payload, size_t payload_len) {
#if SIZE_MAX > UINT32_MAX
  if (payload_len > UINT32_MAX) {
    return errg(err_not_sufficient_buffer);
  }
#endif
  struct ginza_frame_header header = {
      .magic = GINZA_MAGIC,
      .type = type,
      .request_id = request_id,
      .payload_len = (uint32_t)payload_len,
  };
  error err = write_exact(ctx->pipe_in_w, &header, sizeof(header));
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  if (payload_len) {
    err = write_exact(ctx->pipe_in_w, payload, payload_len);
    if (efailed(err)) {
      err = ethru(err);
      goto cleanup;
    }
  }
cleanup:
  return err;
}

NODISCARD static error append_bytes(struct str *s, void const *p, size_t len) {
  error err = sgrow(s, s->len + len);
  if (efailed(err)) {
    return ethru(err);
  }
  if (len) {
    memcpy(s->ptr + s->len, p, len);
  }
  s->len += len;
  return eok();
}

NODISCARD static error append_u32(struct str *s, uint32_t v) { return append_bytes(s, &v, sizeof(v)); }

NODISCARD static error send_config(struct ginza_client *ctx) {
  struct str payload = {0};
  struct str model = {0};
  bool model_owned = false;
  error err;
  if (ctx->opt.model.ptr && ctx->opt.model.len) {
    err = to_utf8(&ctx->opt.model, &model);
    if (efailed(err)) {
      err = ethru(err);
      goto cleanup;
    }
    model_owned = true;
  } else {
    model = str_unmanaged_const("ja_ginza");
  }
  err = append_u32(&payload, GINZA_PROTOCOL_VERSION);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  err = append_u32(&payload, ctx->opt.threads > 0 ? (uint32_t)ctx->opt.threads : 1u);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  err = append_u32(&payload, (uint32_t)model.len);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  err = append_bytes(&payload, model.ptr, model.len);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  err = write_frame(ctx, (uint32_t)ginza_frame_config, 0, payload.ptr, payload.len);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
cleanup:
  if (model_owned) {
    eignore(sfree(&model));
  }
  eignore(sfree(&payload));
  return err;
}

struct payload_reader {
  uint8_t const *p;
  uint8_t const *end;
  bool ok;
};

static uint32_t pr_u32(struct payload_reader *r) {
  if (!r->ok || (size_t)(r->end - r->p) < 4) {
    r->ok = false;
    return 0;
  }
  uint32_t v = 0;
  memcpy(&v, r->p, sizeof(v));
  r->p += 4;
  return v;
}

static bool pr_text(struct payload_reader *r, char const **ptr, size_t *len) {
  uint32_t const size = pr_u32(r);
  if (!r->ok || (size_t)(r->end - r->p) < size) {
    r->ok = false;
    return false;
  }
  *ptr = (char const *)r->p;
  *len = size;
  r->p += size;
  return true;
}

static void result_free_internal(struct ginza_result *res) {
  if (!res) {
    return;
  }
  if (res->lines) {
    for (size_t i = 0; i < res->line_count; ++i) {
      if (res->lines[i].boundaries) {
        eignore(mem_free(&res->lines[i].boundaries));
      }
    }
    eignore(mem_free(&res->lines));
  }
  *res = (struct ginza_result){0};
}

void ginza_result_free(struct ginza_result *res) { result_free_internal(res); }

NODISCARD static error parse_result(struct str const *payload, struct ginza_result *out) {
  struct payload_reader r = {
      .p = (uint8_t const *)payload->ptr,
      .end = (uint8_t const *)payload->ptr + payload->len,
      .ok = true,
  };
  uint32_t const line_count = pr_u32(&r);
  if (!r.ok || line_count > ginza_max_lines) {
    return err(err_type_ptk, err_ptk_ginza_protocol_error);
  }
  struct ginza_result result = {0};
  error err = eok();
  if (line_count) {
    err = mem(&result.lines, line_count, sizeof(struct ginza_result_line));
    if (efailed(err)) {
      err = ethru(err);
      goto cleanup;
    }
    memset(result.lines, 0, line_count * sizeof(struct ginza_result_line));
  }
  result.line_count = line_count;
  for (uint32_t i = 0; i < line_count; ++i) {
    uint32_t const count = pr_u32(&r);
    size_t const remaining = r.ok ? (size_t)(r.end - r.p) : 0;
    if (!r.ok || (size_t)count > remaining / sizeof(uint32_t)) {
      err = err(err_type_ptk, err_ptk_ginza_protocol_error);
      goto cleanup;
    }
    result.lines[i].count = count;
    if (count) {
      err = mem(&result.lines[i].boundaries, count, sizeof(uint32_t));
      if (efailed(err)) {
        err = ethru(err);
        goto cleanup;
      }
      memcpy(result.lines[i].boundaries, r.p, (size_t)count * sizeof(uint32_t));
      r.p += (size_t)count * sizeof(uint32_t);
    }
  }
  *out = result;
  result = (struct ginza_result){0};
cleanup:
  result_free_internal(&result);
  return err;
}

NODISCARD static error parse_ready(struct ginza_client *ctx, struct str const *payload) {
  struct payload_reader r = {
      .p = (uint8_t const *)payload->ptr,
      .end = (uint8_t const *)payload->ptr + payload->len,
      .ok = true,
  };
  uint32_t const protocol = pr_u32(&r);
  char const *model = NULL, *ginza = NULL, *spacy = NULL;
  size_t model_len = 0, ginza_len = 0, spacy_len = 0;
  if (!pr_text(&r, &model, &model_len) || !pr_text(&r, &ginza, &ginza_len) || !pr_text(&r, &spacy, &spacy_len)) {
    return err(err_type_ptk, err_ptk_ginza_protocol_error);
  }
  if (protocol != GINZA_PROTOCOL_VERSION) {
    return err(err_type_ptk, err_ptk_ginza_protocol_error);
  }
  struct wstr model_w = {0}, ginza_w = {0}, spacy_w = {0};
  struct str model_s = {.ptr = ov_deconster_(model), .len = model_len};
  struct str ginza_s = {.ptr = ov_deconster_(ginza), .len = ginza_len};
  struct str spacy_s = {.ptr = ov_deconster_(spacy), .len = spacy_len};
  error err = from_utf8(&model_s, &model_w);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  err = from_utf8(&ginza_s, &ginza_w);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  err = from_utf8(&spacy_s, &spacy_w);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  mtx_lock(&ctx->mtx);
  eignore(sfree(&ctx->active_model));
  eignore(sfree(&ctx->ginza_version));
  eignore(sfree(&ctx->spacy_version));
  ctx->active_model = model_w;
  ctx->ginza_version = ginza_w;
  ctx->spacy_version = spacy_w;
  model_w = (struct wstr){0};
  ginza_w = (struct wstr){0};
  spacy_w = (struct wstr){0};
  ctx->state = ginza_state_ready;
  ctx->failure_count = 0;
  ctx->last_failure_tick = 0;
  ctx->analysis_error_count = 0;
  SetEvent(ctx->response_event);
  mtx_unlock(&ctx->mtx);
cleanup:
  eignore(sfree(&model_w));
  eignore(sfree(&ginza_w));
  eignore(sfree(&spacy_w));
  return err;
}

// 失敗状態への遷移を集約する。failedでない状態からの遷移時にのみ、
// バックオフ計算のため失敗回数と時刻を更新する（二重カウントを防ぐ）。
// 呼び出し側でctx->mtxを保持すること。
static void mark_failure_locked(struct ginza_client *ctx, int code, wchar_t const *message, bool signal_response) {
  bool const already_failed = ctx->state == ginza_state_failed;
  ctx->state = ginza_state_failed;
  if (signal_response) {
    ctx->response_is_error = true;
    ctx->response_error_code = code;
  }
  if (message) {
    set_last_error(ctx, message);
  }
  if (!already_failed) {
    ctx->last_failure_tick = GetTickCount();
    if (ctx->failure_count != UINT_MAX) {
      ++ctx->failure_count;
    }
  }
  if (signal_response) {
    SetEvent(ctx->response_event);
  }
}

static void signal_failure(struct ginza_client *ctx, int code, wchar_t const *message) {
  mtx_lock(&ctx->mtx);
  mark_failure_locked(ctx, code, message, true);
  mtx_unlock(&ctx->mtx);
}

static int reader_worker(void *userdata) {
  struct ginza_client *ctx = userdata;
  for (;;) {
    struct ginza_frame_header header = {0};
    struct str payload = {0};
    bool fatal = false;
    error err = read_exact(ctx->pipe_out_r, &header, sizeof(header));
    if (efailed(err)) {
      efree(&err);
      break;
    }
    if (header.magic != GINZA_MAGIC || header.payload_len > (uint32_t)ginza_max_payload) {
      signal_failure(ctx, err_ptk_ginza_protocol_error, L"invalid GiNZA protocol header");
      break;
    }
    err = sgrow(&payload, (size_t)header.payload_len + 1);
    if (efailed(err)) {
      efree(&err);
      signal_failure(ctx, err_ptk_ginza_protocol_error, L"out of memory");
      eignore(sfree(&payload));
      break;
    }
    if (header.payload_len) {
      err = read_exact(ctx->pipe_out_r, payload.ptr, header.payload_len);
      if (efailed(err)) {
        efree(&err);
        eignore(sfree(&payload));
        break;
      }
    }
    payload.len = header.payload_len;
    payload.ptr[payload.len] = '\0';

    switch (header.type) {
    case ginza_frame_ready:
      err = parse_ready(ctx, &payload);
      if (efailed(err)) {
        efree(&err);
        signal_failure(ctx, err_ptk_ginza_protocol_error, L"invalid READY payload");
        fatal = true;
      }
      break;
    case ginza_frame_result: {
      struct ginza_result result = {0};
      err = parse_result(&payload, &result);
      if (efailed(err)) {
        efree(&err);
        signal_failure(ctx, err_ptk_ginza_protocol_error, L"invalid RESULT payload");
        fatal = true;
        break;
      }
      mtx_lock(&ctx->mtx);
      if (header.request_id == ctx->pending_request_id) {
        result_free_internal(&ctx->response);
        ctx->response = result;
        ctx->response_is_error = false;
        ctx->response_error_code = 0;
        SetEvent(ctx->response_event);
        result = (struct ginza_result){0};
      }
      mtx_unlock(&ctx->mtx);
      result_free_internal(&result);
      break;
    }
    case ginza_frame_error: {
      struct payload_reader r = {
          .p = (uint8_t const *)payload.ptr,
          .end = (uint8_t const *)payload.ptr + payload.len,
          .ok = true,
      };
      char const *message = NULL;
      size_t message_len = 0;
      pr_text(&r, &message, &message_len);
      static char const fallback_message[] = "GiNZA helper error";
      mtx_lock(&ctx->mtx);
      set_last_error_utf8(
          ctx, message ? message : fallback_message, message ? message_len : sizeof(fallback_message) - 1);
      bool const request_failed = header.request_id == ctx->pending_request_id;
      if (request_failed) {
        ctx->response_is_error = true;
        ctx->response_error_code = err_ptk_ginza_model_error;
      }
      if (ctx->state == ginza_state_starting) {
        mark_failure_locked(ctx, err_ptk_ginza_model_error, NULL, false);
      }
      if (request_failed || ctx->state == ginza_state_failed) {
        SetEvent(ctx->response_event);
      }
      mtx_unlock(&ctx->mtx);
      break;
    }
    default:
      break;
    }
    eignore(sfree(&payload));
    if (fatal) {
      break;
    }
  }

  mtx_lock(&ctx->mtx);
  if (!ctx->shutting_down) {
    if (ctx->state == ginza_state_failed) {
      // ERRORフレームなどで原因が既に記録されていれば、汎用メッセージで上書きしない。
      if (ctx->last_error.len == 0) {
        set_last_error(ctx, L"GiNZA helper process exited");
      }
      ctx->response_is_error = true;
      if (ctx->response_error_code == 0) {
        ctx->response_error_code = err_ptk_ginza_not_ready;
      }
      SetEvent(ctx->response_event);
    } else {
      mark_failure_locked(ctx, err_ptk_ginza_not_ready, L"GiNZA helper process exited", true);
    }
  }
  mtx_unlock(&ctx->mtx);
  return 0;
}

// thrd_start_tはvoid * を受け取るため、コールバック引数はconstにしない。
// cppcheck-suppress constParameterCallback
static int stderr_worker(void *userdata) {
  struct ginza_client const *ctx = userdata;
  char buf[1024];
  for (;;) {
    DWORD read = 0;
    if (!ReadFile(ctx->pipe_err_r, buf, sizeof(buf) - 1, &read, NULL) || read == 0) {
      break;
    }
    buf[read] = '\0';
    OutputDebugStringA(buf);
  }
  return 0;
}

#ifndef PROC_THREAD_ATTRIBUTE_HANDLE_LIST
#  define PROC_THREAD_ATTRIBUTE_HANDLE_LIST 0x00020002
#endif
#ifndef EXTENDED_STARTUPINFO_PRESENT
#  define EXTENDED_STARTUPINFO_PRESENT 0x00080000
#endif

struct ginza_startup_info_ex {
  STARTUPINFOW startup_info;
  void *attribute_list;
};

typedef BOOL(WINAPI *ginza_initialize_proc_thread_attribute_list_fn)(void *, DWORD, DWORD, SIZE_T *);
typedef BOOL(WINAPI *ginza_update_proc_thread_attribute_fn)(void *, DWORD_PTR, DWORD_PTR, void *, SIZE_T, void *, SIZE_T *);
typedef void(WINAPI *ginza_delete_proc_thread_attribute_list_fn)(void *);

struct ginza_inherit_handles {
  void *attribute_list;
  ginza_delete_proc_thread_attribute_list_fn delete_fn;
};

// CreateProcessWに渡すパイプだけを継承させ、AviUtl側の継承可能ハンドルが子プロセスへ渡らないようにする。
// 属性リストを作成できない場合は、継承ハンドルを制限できないまま起動する。
static bool prepare_inherit_handles(struct ginza_inherit_handles *state, HANDLE const handles[3]) {
  *state = (struct ginza_inherit_handles){0};
  HMODULE const kernel = GetModuleHandleW(L"kernel32.dll");
  if (!kernel) {
    return false;
  }
  ginza_initialize_proc_thread_attribute_list_fn const init_fn =
      (ginza_initialize_proc_thread_attribute_list_fn)(void *)GetProcAddress(kernel, "InitializeProcThreadAttributeList");
  ginza_update_proc_thread_attribute_fn const update_fn =
      (ginza_update_proc_thread_attribute_fn)(void *)GetProcAddress(kernel, "UpdateProcThreadAttribute");
  ginza_delete_proc_thread_attribute_list_fn const delete_fn =
      (ginza_delete_proc_thread_attribute_list_fn)(void *)GetProcAddress(kernel, "DeleteProcThreadAttributeList");
  if (!init_fn || !update_fn || !delete_fn) {
    return false;
  }
  SIZE_T attr_size = 0;
  if (init_fn(NULL, 1, 0, &attr_size) || attr_size == 0) {
    return false;
  }
  void *const attr = malloc(attr_size);
  if (!attr) {
    return false;
  }
  if (!init_fn(attr, 1, 0, &attr_size)) {
    free(attr);
    return false;
  }
  if (!update_fn(attr, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, (void *)handles, sizeof(HANDLE) * 3, NULL, NULL)) {
    delete_fn(attr);
    free(attr);
    return false;
  }
  state->attribute_list = attr;
  state->delete_fn = delete_fn;
  return true;
}

static void free_inherit_handles(struct ginza_inherit_handles *state) {
  if (state->attribute_list) {
    if (state->delete_fn) {
      state->delete_fn(state->attribute_list);
    }
    free(state->attribute_list);
  }
  *state = (struct ginza_inherit_handles){0};
}

NODISCARD static error start_process(struct ginza_client *ctx) {
  struct wstr cmd = {0};
  struct wstr workdir = {0};
  HANDLE in_r = INVALID_HANDLE_VALUE, in_w = INVALID_HANDLE_VALUE;
  HANDLE out_r = INVALID_HANDLE_VALUE, out_w = INVALID_HANDLE_VALUE;
  HANDLE err_r = INVALID_HANDLE_VALUE, err_w = INVALID_HANDLE_VALUE;
  struct ginza_inherit_handles inherit = {0};
  PROCESS_INFORMATION pi = {.hProcess = INVALID_HANDLE_VALUE, .hThread = INVALID_HANDLE_VALUE};
  SECURITY_ATTRIBUTES sa = {.nLength = sizeof(sa), .bInheritHandle = TRUE};
  error err = resolve_executable(ctx, &cmd, &workdir);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
  ods(L"starting: %ls", cmd.ptr);
  if (!CreatePipe(&in_r, &in_w, &sa, 0) || !SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0) ||
      !CreatePipe(&out_r, &out_w, &sa, 0) || !SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0) ||
      !CreatePipe(&err_r, &err_w, &sa, 0) || !SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0)) {
    err = errhr(HRESULT_FROM_WIN32(GetLastError()));
    goto cleanup;
  }

  HANDLE const child_handles[3] = {in_r, out_w, err_w};
  bool const use_inherit_list = prepare_inherit_handles(&inherit, child_handles);
  struct ginza_startup_info_ex si_ex = {0};
  si_ex.startup_info.cb = use_inherit_list ? sizeof(si_ex) : sizeof(STARTUPINFOW);
  si_ex.startup_info.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  si_ex.startup_info.wShowWindow = SW_HIDE;
  si_ex.startup_info.hStdInput = in_r;
  si_ex.startup_info.hStdOutput = out_w;
  si_ex.startup_info.hStdError = err_w;
  if (use_inherit_list) {
    si_ex.attribute_list = inherit.attribute_list;
  }
  DWORD const creation_flags = CREATE_NO_WINDOW | (use_inherit_list ? EXTENDED_STARTUPINFO_PRESENT : 0);
  if (!CreateProcessW(NULL, cmd.ptr, NULL, NULL, TRUE, creation_flags, NULL, workdir.ptr, &si_ex.startup_info, &pi)) {
    HRESULT const hr = HRESULT_FROM_WIN32(GetLastError());
    if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) {
      err = err(err_type_ptk, err_ptk_ginza_not_installed);
    } else if (hr == HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)) {
      err = err(err_type_ptk, err_ptk_ginza_start_failed);
    } else {
      err = errhr(hr);
    }
    goto cleanup;
  }

  ctx->process = pi.hProcess;
  ctx->pipe_in_w = in_w;
  ctx->pipe_out_r = out_r;
  ctx->pipe_err_r = err_r;
  pi.hProcess = INVALID_HANDLE_VALUE;
  in_w = INVALID_HANDLE_VALUE;
  out_r = INVALID_HANDLE_VALUE;
  err_r = INVALID_HANDLE_VALUE;

  ctx->job = CreateJobObjectW(NULL, NULL);
  if (ctx->job) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit = {0};
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(ctx->job, JobObjectExtendedLimitInformation, &limit, sizeof(limit))) {
      ods(L"SetInformationJobObject failed: %lu", (unsigned long)GetLastError());
      CloseHandle(ctx->job);
      ctx->job = NULL;
    } else if (!AssignProcessToJobObject(ctx->job, ctx->process)) {
      ods(L"AssignProcessToJobObject failed: %lu", (unsigned long)GetLastError());
      CloseHandle(ctx->job);
      ctx->job = NULL;
    }
  } else {
    ods(L"CreateJobObject failed: %lu", (unsigned long)GetLastError());
  }

  mtx_lock(&ctx->mtx);
  ctx->state = ginza_state_starting;
  ctx->pending_request_id = 0;
  ctx->response_is_error = false;
  ctx->response_error_code = 0;
  mtx_unlock(&ctx->mtx);
  ResetEvent(ctx->response_event);

  if (thrd_create(&ctx->reader_thread, reader_worker, ctx) != thrd_success) {
    err = err(err_type_ptk, err_ptk_ginza_start_failed);
    goto cleanup;
  }
  ctx->reader_running = true;
  if (thrd_create(&ctx->stderr_thread, stderr_worker, ctx) != thrd_success) {
    err = err(err_type_ptk, err_ptk_ginza_start_failed);
    goto cleanup;
  }
  ctx->stderr_running = true;

  err = send_config(ctx);
  if (efailed(err)) {
    err = ethru(err);
    goto cleanup;
  }
cleanup:
  free_inherit_handles(&inherit);
  if (pi.hThread != INVALID_HANDLE_VALUE) {
    CloseHandle(pi.hThread);
  }
  if (pi.hProcess != INVALID_HANDLE_VALUE) {
    CloseHandle(pi.hProcess);
  }
  if (in_r != INVALID_HANDLE_VALUE) {
    CloseHandle(in_r);
  }
  if (in_w != INVALID_HANDLE_VALUE) {
    CloseHandle(in_w);
  }
  if (out_r != INVALID_HANDLE_VALUE) {
    CloseHandle(out_r);
  }
  if (out_w != INVALID_HANDLE_VALUE) {
    CloseHandle(out_w);
  }
  if (err_r != INVALID_HANDLE_VALUE) {
    CloseHandle(err_r);
  }
  if (err_w != INVALID_HANDLE_VALUE) {
    CloseHandle(err_w);
  }
  eignore(sfree(&workdir));
  eignore(sfree(&cmd));
  return err;
}

static void close_process_handles(struct ginza_client *ctx) {
  if (ctx->pipe_in_w != INVALID_HANDLE_VALUE) {
    CloseHandle(ctx->pipe_in_w);
    ctx->pipe_in_w = INVALID_HANDLE_VALUE;
  }
  // 呼び出し側で子プロセスの終了を試みた後、標準入力を閉じる。
  // パイプの読み取り側スレッドは、ハンドルを閉じる前にjoinで終了を待つ。
  if (ctx->reader_running) {
    thrd_join(ctx->reader_thread, NULL);
    ctx->reader_running = false;
  }
  if (ctx->stderr_running) {
    thrd_join(ctx->stderr_thread, NULL);
    ctx->stderr_running = false;
  }
  if (ctx->pipe_out_r != INVALID_HANDLE_VALUE) {
    CloseHandle(ctx->pipe_out_r);
    ctx->pipe_out_r = INVALID_HANDLE_VALUE;
  }
  if (ctx->pipe_err_r != INVALID_HANDLE_VALUE) {
    CloseHandle(ctx->pipe_err_r);
    ctx->pipe_err_r = INVALID_HANDLE_VALUE;
  }
  if (ctx->process != INVALID_HANDLE_VALUE) {
    CloseHandle(ctx->process);
    ctx->process = INVALID_HANDLE_VALUE;
  }
  if (ctx->job) {
    CloseHandle(ctx->job);
    ctx->job = NULL;
  }
}

void ginza_client_stop(struct ginza_client *ctx) {
  if (!ctx) {
    return;
  }
  mtx_lock(&ctx->lifecycle_mtx);
  mtx_lock(&ctx->mtx);
  bool const was_running = ctx->process != INVALID_HANDLE_VALUE;
  ctx->shutting_down = was_running;
  mtx_unlock(&ctx->mtx);

  if (was_running) {
    bool const already_exited = WaitForSingleObject(ctx->process, 0) == WAIT_OBJECT_0;
    if (!already_exited) {
      BOOL terminated = FALSE;
      if (ctx->job) {
        terminated = TerminateJobObject(ctx->job, 0);
        if (!terminated) {
          ods(L"TerminateJobObject failed: %lu", (unsigned long)GetLastError());
        }
      }
      if (!terminated && !TerminateProcess(ctx->process, 0)) {
        ods(L"TerminateProcess failed: %lu", (unsigned long)GetLastError());
      }
      DWORD wait = WaitForSingleObject(ctx->process, 5000);
      if (wait != WAIT_OBJECT_0) {
        ods(L"GiNZA helper did not exit within timeout: %lu", (unsigned long)wait);
        if (ctx->job) {
          // Jobを閉じると、KILL_ON_JOB_CLOSEにより子プロセスもまとめて終了する。
          CloseHandle(ctx->job);
          ctx->job = NULL;
        } else {
          TerminateProcess(ctx->process, 0);
        }
        wait = WaitForSingleObject(ctx->process, 1000);
        if (wait != WAIT_OBJECT_0) {
          ods(L"GiNZA helper is still running after termination: %lu", (unsigned long)wait);
        }
      }
    }
  }
  close_process_handles(ctx);

  mtx_lock(&ctx->mtx);
  ctx->shutting_down = false;
  ctx->state = ginza_state_stopped;
  ctx->pending_request_id = 0;
  result_free_internal(&ctx->response);
  if (ctx->response_event) {
    SetEvent(ctx->response_event);
  }
  mtx_unlock(&ctx->mtx);
  mtx_unlock(&ctx->lifecycle_mtx);
}

NODISCARD error ginza_client_create(struct ginza_client **ctx) {
  if (!ctx || *ctx) {
    return errg(err_invalid_arugment);
  }
  struct ginza_client *c = NULL;
  error err = mem(&c, 1, sizeof(struct ginza_client));
  if (efailed(err)) {
    return ethru(err);
  }
  *c = (struct ginza_client){
      .process = INVALID_HANDLE_VALUE,
      .pipe_in_w = INVALID_HANDLE_VALUE,
      .pipe_out_r = INVALID_HANDLE_VALUE,
      .pipe_err_r = INVALID_HANDLE_VALUE,
      .state = ginza_state_stopped,
  };
  ginza_options_init(&c->opt);
  mtx_init(&c->mtx, mtx_plain);
  mtx_init(&c->request_mtx, mtx_plain);
  mtx_init(&c->lifecycle_mtx, mtx_recursive);
  c->response_event = CreateEventW(NULL, FALSE, FALSE, NULL);
  if (!c->response_event) {
    err = errhr(HRESULT_FROM_WIN32(GetLastError()));
    ginza_client_destroy(&c);
    return err;
  }
  *ctx = c;
  return eok();
}

void ginza_client_destroy(struct ginza_client **ctx) {
  if (!ctx || !*ctx) {
    return;
  }
  struct ginza_client *c = *ctx;
  mtx_lock(&c->lifecycle_mtx);
  ginza_client_stop(c);
  ginza_options_free(&c->opt);
  eignore(sfree(&c->last_error));
  eignore(sfree(&c->active_model));
  eignore(sfree(&c->ginza_version));
  eignore(sfree(&c->spacy_version));
  if (c->response_event) {
    CloseHandle(c->response_event);
  }
  mtx_unlock(&c->lifecycle_mtx);
  mtx_destroy(&c->lifecycle_mtx);
  mtx_destroy(&c->request_mtx);
  mtx_destroy(&c->mtx);
  eignore(mem_free(ctx));
}

NODISCARD error ginza_client_configure(struct ginza_client *ctx, struct ginza_options const *opt) {
  if (!ctx || !opt) {
    return errg(err_invalid_arugment);
  }
  mtx_lock(&ctx->lifecycle_mtx);
  error result = eok();
  bool changed = false;
  if (ctx->opt.server.len != opt->server.len ||
      (ctx->opt.server.len && wmemcmp(ctx->opt.server.ptr, opt->server.ptr, opt->server.len) != 0) ||
      ctx->opt.model.len != opt->model.len ||
      (ctx->opt.model.len && wmemcmp(ctx->opt.model.ptr, opt->model.ptr, opt->model.len) != 0) ||
      ctx->opt.threads != opt->threads) {
    changed = true;
  }

  if (changed) {
    ginza_client_stop(ctx);
    mtx_lock(&ctx->mtx);
    ctx->failure_count = 0;
    ctx->last_failure_tick = 0;
    ctx->analysis_error_count = 0;
    mtx_unlock(&ctx->mtx);
  }
  struct ginza_options copy = {0};
  error err = ginza_options_copy(&copy, opt);
  if (efailed(err)) {
    result = err;
    goto cleanup;
  }
  ginza_options_free(&ctx->opt);
  ctx->opt = copy;
  if (opt->preload) {
    result = ginza_client_preload(ctx);
  }
cleanup:
  mtx_unlock(&ctx->lifecycle_mtx);
  return result;
}

NODISCARD error ginza_client_preload(struct ginza_client *ctx) {
  if (!ctx) {
    return errg(err_invalid_arugment);
  }
  mtx_lock(&ctx->lifecycle_mtx);
  error result = eok();
  mtx_lock(&ctx->mtx);
  enum ginza_state const state = ctx->state;
  DWORD const last_failure = ctx->last_failure_tick;
  unsigned const failures = ctx->failure_count;
  mtx_unlock(&ctx->mtx);

  if (state == ginza_state_starting || state == ginza_state_ready) {
    goto cleanup;
  }
  if (state == ginza_state_failed) {
    DWORD const now = GetTickCount();
    DWORD wait = 1000;
    if (failures >= 3) {
      wait = 60000;
    } else if (failures == 2) {
      wait = 30000;
    } else if (failures == 1) {
      wait = 5000;
    }
    if (now - last_failure < wait) {
      goto cleanup;
    }
  }

  // 異常終了した旧プロセスのハンドルやスレッドを回収してから再起動する。
  ginza_client_stop(ctx);
  result = start_process(ctx);
  if (efailed(result)) {
    ginza_client_stop(ctx);
    mtx_lock(&ctx->mtx);
    mark_failure_locked(ctx, err_ptk_ginza_start_failed, L"Failed to start the GiNZA helper", false);
    mtx_unlock(&ctx->mtx);
  }
cleanup:
  mtx_unlock(&ctx->lifecycle_mtx);
  return result;
}

enum ginza_state ginza_client_state(struct ginza_client *ctx) {
  if (!ctx) {
    return ginza_state_stopped;
  }
  mtx_lock(&ctx->mtx);
  enum ginza_state const state = ctx->state;
  mtx_unlock(&ctx->mtx);
  return state;
}

bool ginza_client_is_ready(struct ginza_client *ctx) { return ginza_client_state(ctx) == ginza_state_ready; }

NODISCARD static error ginza_client_analyze_locked(struct ginza_client *ctx,
                                                   struct str const *lines,
                                                   size_t line_count,
                                                   uint32_t timeout_ms,
                                                   struct ginza_result *out) {
  *out = (struct ginza_result){0};
  if (line_count > (size_t)ginza_max_lines) {
    return err(err_type_ptk, err_ptk_ginza_too_large);
  }
  size_t total_payload = 4 + line_count * 4;
  for (size_t i = 0; i < line_count; ++i) {
    if (lines[i].len > (size_t)ginza_max_line_bytes) {
      return err(err_type_ptk, err_ptk_ginza_too_large);
    }
    total_payload += lines[i].len;
    if (total_payload > (size_t)ginza_max_payload) {
      return err(err_type_ptk, err_ptk_ginza_too_large);
    }
  }

  mtx_lock(&ctx->request_mtx);
  mtx_lock(&ctx->mtx);
  if (ctx->state != ginza_state_ready) {
    mtx_unlock(&ctx->mtx);
    mtx_unlock(&ctx->request_mtx);
    return err(err_type_ptk, err_ptk_ginza_not_ready);
  }
  uint32_t const request_id = ++ctx->next_request_id;
  ctx->pending_request_id = request_id;
  ctx->response_is_error = false;
  ctx->response_error_code = 0;
  result_free_internal(&ctx->response);
  ResetEvent(ctx->response_event);
  mtx_unlock(&ctx->mtx);

  struct str payload = {0};
  error err = append_u32(&payload, (uint32_t)line_count);
  if (efailed(err)) {
    err = ethru(err);
    goto send_failed;
  }
  for (size_t i = 0; i < line_count; ++i) {
    err = append_u32(&payload, (uint32_t)lines[i].len);
    if (efailed(err)) {
      err = ethru(err);
      goto send_failed;
    }
    err = append_bytes(&payload, lines[i].ptr, lines[i].len);
    if (efailed(err)) {
      err = ethru(err);
      goto send_failed;
    }
  }
  err = write_frame(ctx, (uint32_t)ginza_frame_analyze, request_id, payload.ptr, payload.len);
  if (efailed(err)) {
    err = ethru(err);
    goto send_failed;
  }
  eignore(sfree(&payload));

  uint32_t const timeout = timeout_ms ? timeout_ms : (ctx->opt.timeout_ms ? ctx->opt.timeout_ms : 150);
  DWORD const wait = WaitForSingleObject(ctx->response_event, timeout);
  mtx_lock(&ctx->mtx);
  ctx->pending_request_id = 0;
  if (wait != WAIT_OBJECT_0) {
    mtx_unlock(&ctx->mtx);
    ginza_client_stop(ctx);
    mtx_lock(&ctx->mtx);
    mark_failure_locked(ctx, err_ptk_ginza_timeout, L"GiNZA helper timed out", false);
    mtx_unlock(&ctx->mtx);
    mtx_unlock(&ctx->request_mtx);
    return err(err_type_ptk, err_ptk_ginza_timeout);
  }
  if (ctx->response_is_error) {
    int const code = ctx->response_error_code ? ctx->response_error_code : err_ptk_ginza_not_ready;
    ctx->response_is_error = false;
    ctx->response_error_code = 0;
    bool fail_client = false;
    if (ctx->state == ginza_state_ready) {
      if (code == err_ptk_ginza_model_error) {
        if (ctx->analysis_error_count != UINT_MAX) {
          ++ctx->analysis_error_count;
        }
        // 解析エラーが続く場合は、再起動を伴うバックオフへ移行し、毎フレーム再試行しないようにする。
        if (ctx->analysis_error_count >= 3) {
          ctx->analysis_error_count = 0;
          fail_client = true;
        }
      } else {
        ctx->analysis_error_count = 0;
      }
    }
    mtx_unlock(&ctx->mtx);
    if (fail_client) {
      ginza_client_stop(ctx);
      mtx_lock(&ctx->mtx);
      mark_failure_locked(ctx, err_ptk_ginza_model_error, NULL, false);
      mtx_unlock(&ctx->mtx);
    }
    mtx_unlock(&ctx->request_mtx);
    return err(err_type_ptk, code);
  }
  ctx->analysis_error_count = 0;
  *out = ctx->response;
  ctx->response = (struct ginza_result){0};
  mtx_unlock(&ctx->mtx);
  mtx_unlock(&ctx->request_mtx);
  return eok();

send_failed:
  eignore(sfree(&payload));
  mtx_lock(&ctx->mtx);
  ctx->pending_request_id = 0;
  mtx_unlock(&ctx->mtx);
  ginza_client_stop(ctx);
  mtx_lock(&ctx->mtx);
  mark_failure_locked(ctx, err_ptk_ginza_not_ready, L"Failed to send a request to the GiNZA helper", false);
  mtx_unlock(&ctx->mtx);
  mtx_unlock(&ctx->request_mtx);
  return err;
}

NODISCARD error ginza_client_analyze(struct ginza_client *ctx,
                                     struct str const *lines_utf8,
                                     size_t line_count,
                                     uint32_t timeout_ms,
                                     struct ginza_result *out) {
  if (!ctx || !out || (!lines_utf8 && line_count)) {
    return errg(err_invalid_arugment);
  }
  mtx_lock(&ctx->lifecycle_mtx);
  error const err = ginza_client_analyze_locked(ctx, lines_utf8, line_count, timeout_ms, out);
  mtx_unlock(&ctx->lifecycle_mtx);
  return err;
}

void ginza_client_last_error(struct ginza_client *ctx, struct wstr *dest) {
  if (!ctx || !dest) {
    return;
  }
  mtx_lock(&ctx->mtx);
  if (ctx->last_error.ptr) {
    eignore(scpy(dest, ctx->last_error.ptr));
  }
  mtx_unlock(&ctx->mtx);
}

void ginza_client_set_last_error(struct ginza_client *ctx, wchar_t const *text) {
  if (!ctx) {
    return;
  }
  mtx_lock(&ctx->mtx);
  set_last_error(ctx, text);
  mtx_unlock(&ctx->mtx);
}

// wstrの内容を固定サイズバッファへコピーし、必要に応じて切り詰めて終端処理する。
static void copy_to_fixed_buffer(wchar_t const *src, wchar_t *dest, size_t cap) {
  if (!dest || cap == 0) {
    return;
  }
  if (!src) {
    src = L"";
  }
  size_t len = wcslen(src);
  if (len >= cap) {
    len = cap - 1;
  }
  wmemcpy(dest, src, len);
  dest[len] = L'\0';
}

void ginza_client_versions(struct ginza_client *ctx, wchar_t *model, size_t model_cap,
                           wchar_t *ginza_version, size_t ginza_version_cap,
                           wchar_t *spacy_version, size_t spacy_version_cap) {
  if (!ctx) {
    copy_to_fixed_buffer(L"", model, model_cap);
    copy_to_fixed_buffer(L"", ginza_version, ginza_version_cap);
    copy_to_fixed_buffer(L"", spacy_version, spacy_version_cap);
    return;
  }
  mtx_lock(&ctx->mtx);
  copy_to_fixed_buffer(ctx->active_model.ptr, model, model_cap);
  copy_to_fixed_buffer(ctx->ginza_version.ptr, ginza_version, ginza_version_cap);
  copy_to_fixed_buffer(ctx->spacy_version.ptr, spacy_version, spacy_version_cap);
  mtx_unlock(&ctx->mtx);
}
