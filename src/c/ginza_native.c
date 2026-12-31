#define PSDTOOLKIT_GINZA_MONITOR_API __declspec(dllexport)

#include <lauxlib.h>
#include <lualib.h>

#include <stdlib.h>

#include <ovbase.h>
#include <ovutil/str.h>
#include <ovutil/win32.h>

#include "error_ptk.h"
#include "luafuncs_wordwrap.h"

int __declspec(dllexport) luaopen_PSDToolKitGinzaNative(lua_State *L);

static void ginza_error_reporter(error const e,
                                 struct NATIVE_STR const *const message,
                                 struct ov_filepos const *const filepos) {
  (void)e;
  (void)filepos;
  if (message && message->ptr) {
    OutputDebugStringW(message->ptr);
  }
}

static int luafn_shutdown(lua_State *L) {
  (void)L;
  if (!ginza_wordwrap_is_external_owner()) {
    cleanup_wordwrap();
  }
  return 0;
}

static int luafn_warmup(lua_State *L) {
  unsigned int const flags = lua_gettop(L) >= 1 ? (unsigned int)lua_tointeger(L, 1) : 0;
  ginza_wordwrap_warmup(flags);
  return 0;
}

static bool is_model_specific_mode(int const mode) {
  return mode == WORDWRAP_MODE_GINZA_ELECTRA || mode == WORDWRAP_MODE_GINZA_BERT_LARGE;
}

static int luafn_isready(lua_State *L) {
  int const mode = lua_gettop(L) >= 1 ? (int)lua_tointeger(L, 1) : 0;
  if (is_model_specific_mode(mode)) {
    lua_pushboolean(L, ginza_wordwrap_is_ready_mode(mode));
  } else {
    lua_pushboolean(L, ginza_wordwrap_is_ready());
  }
  return 1;
}

static int luafn_lasterror(lua_State *L) {
  int const mode = lua_gettop(L) >= 1 ? (int)lua_tointeger(L, 1) : 0;
  struct wstr message = {0};
  struct str mbcs = {0};
  if (is_model_specific_mode(mode)) {
    ginza_wordwrap_last_error_mode(mode, &message);
  } else {
    ginza_wordwrap_last_error(&message);
  }
  error err = to_mbcs(&message, &mbcs);
  if (efailed(err)) {
    efree(&err);
    lua_pushliteral(L, "");
  } else {
    lua_pushlstring(L, mbcs.ptr ? mbcs.ptr : "", mbcs.len);
  }
  eignore(sfree(&message));
  eignore(sfree(&mbcs));
  return 1;
}

static luaL_Reg const funcs[] = {
    {"wordwrap", luafn_wordwrap},
    {"setginzaoptions", luafn_setginzaoptions},
    {"isready", luafn_isready},
    {"lasterror", luafn_lasterror},
    {"warmup", luafn_warmup},
    {"shutdown", luafn_shutdown},
    {NULL, NULL},
};

int __declspec(dllexport) luaopen_PSDToolKitGinzaNative(lua_State *L) {
  luaL_register(L, "PSDToolKitGinzaNative", funcs);
  return 1;
}

static char *read_file_bytes(wchar_t const *const path, size_t *const dest_len) {
  HANDLE const file =
      CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                  FILE_ATTRIBUTE_NORMAL, NULL);
  if (file == INVALID_HANDLE_VALUE) {
    return NULL;
  }
  LARGE_INTEGER size;
  if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > 4 * 1024 * 1024) {
    CloseHandle(file);
    return NULL;
  }
  char *const buffer = malloc((size_t)size.QuadPart);
  if (!buffer) {
    CloseHandle(file);
    return NULL;
  }
  DWORD total = 0;
  DWORD const expected = (DWORD)size.QuadPart;
  while (total < expected) {
    DWORD read = 0;
    if (!ReadFile(file, buffer + total, expected - total, &read, NULL) || read == 0) {
      free(buffer);
      CloseHandle(file);
      return NULL;
    }
    total += read;
  }
  CloseHandle(file);
  *dest_len = (size_t)total;
  return buffer;
}

// GinzaWarmup.aufのGiNZA Monitorウィンドウから呼ばれる状態取得の入口。
int psdtoolkit_ginza_monitor_get(int const kind,
                                 struct psdtoolkit_ginza_monitor_info *const info) {
  if (!info) {
    return 1;
  }
  ginza_monitor_get(kind, info);
  return 0;
}

// AviUtl起動時にGinzaWarmup.aufから呼ばれるウォームアップ処理の入口。
__declspec(dllexport) int psdtoolkit_ginza_warmup_start(wchar_t const *const aviutl_dir,
                                                      unsigned int const flags) {
  if (!aviutl_dir || flags == 0) {
    return 0;
  }
  ginza_wordwrap_set_external_owner();

  struct wstr script_path = {0};
  struct wstr lua_path = {0};
  struct str mbcs = {0};
  char *source = NULL;
  lua_State *L = NULL;
  int result = 1;
  error err = scpy(&script_path, aviutl_dir);
  if (efailed(err)) {
    goto cleanup;
  }
  if (script_path.len == 0) {
    goto cleanup;
  }
  wchar_t const last = script_path.ptr[script_path.len - 1];
  if (last != L'\\' && last != L'/') {
    err = scat(&script_path, L"\\");
    if (efailed(err)) {
      goto cleanup;
    }
  }
  err = scat(&script_path, L"script\\");
  if (efailed(err)) {
    goto cleanup;
  }
  err = scpy(&lua_path, script_path.ptr);
  if (efailed(err)) {
    goto cleanup;
  }
  err = scat(&lua_path, L"PSDToolKit\\GinzaWarmup.lua");
  if (efailed(err)) {
    goto cleanup;
  }

  size_t source_len = 0;
  source = read_file_bytes(lua_path.ptr, &source_len);
  if (!source) {
    goto cleanup;
  }
  err = to_mbcs(&script_path, &mbcs);
  if (efailed(err)) {
    goto cleanup;
  }

  L = luaL_newstate();
  if (!L) {
    goto cleanup;
  }
  luaL_openlibs(L);
  luaopen_PSDToolKitGinzaNative(L);
  lua_settop(L, 0);
  lua_pushlstring(L, mbcs.ptr ? mbcs.ptr : "", mbcs.len);
  lua_setglobal(L, "PSDTOOLKIT_GINZA_SCRIPT_PATH");
  lua_pushinteger(L, (lua_Integer)flags);
  lua_setglobal(L, "PSDTOOLKIT_GINZA_WARMUP_FLAGS");
  if (luaL_loadbuffer(L, source, source_len, "GinzaWarmup.lua") != 0) {
    goto cleanup;
  }
  if (lua_pcall(L, 0, 0, 0) != 0) {
    goto cleanup;
  }
  result = 0;

cleanup:
  if (L) {
    lua_close(L);
  }
  free(source);
  eignore(sfree(&mbcs));
  eignore(sfree(&lua_path));
  eignore(sfree(&script_path));
  if (efailed(err)) {
    efree(&err);
  }
  return result;
}

BOOL WINAPI DllMain(HINSTANCE const inst, DWORD const reason, LPVOID const reserved);
BOOL WINAPI DllMain(HINSTANCE const inst, DWORD const reason, LPVOID const reserved) {
  (void)reserved;
  switch (reason) {
  case DLL_PROCESS_ATTACH:
    ov_init();
    set_hinstance(inst);
    error_set_message_mapper(ptk_error_message);
    error_set_reporter(ginza_error_reporter);
    ginza_wordwrap_initialize();
    return TRUE;
  case DLL_PROCESS_DETACH:
    // GiNZAクライアントの終了は、通常はLua側の __gcからshutdownを呼び出して行う。
    // ただしwarmup経由でexternal ownerになっている場合はshutdownでは終了せず、
    // プロセス終了に委ねる。
    // DllMainではローダーロック中の重い処理を避けるため、ここでは終了処理を行わない。
    ov_exit();
    return TRUE;
  }
  return TRUE;
}
