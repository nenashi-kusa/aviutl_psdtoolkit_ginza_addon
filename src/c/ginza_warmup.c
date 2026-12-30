// GiNZA起動時ウォームアップ用AviUtlプラグイン
//
// AviUtl起動時にGetFilterTableList() が呼ばれるタイミングで、
// インストール済みで、設定画面で有効になっているGiNZAサーバーの起動を開始する。
// 設定画面には、AviUtlの設定メニューから開くフィルタ設定ウィンドウ（GiNZA Warmupの設定）を使い、
// チェックボックスの内容はscript\PSDToolKit\ginza\GinzaWarmup.iniに保存する。

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>
#include <wchar.h>

#include "3rd/aviutl_plugin_sdk/filter.h"

#define IDC_WARMUP_ENABLED 101
#define IDC_WARMUP_STANDARD 102
#define IDC_WARMUP_ELECTRA 103
#define IDC_WARMUP_BERT_LARGE 104

#define WARMUP_FLAG_STANDARD 1u
#define WARMUP_FLAG_ELECTRA 2u
#define WARMUP_FLAG_BERT_LARGE 4u

struct warmup_config {
  BOOL enabled;
  BOOL standard;
  BOOL electra;
  BOOL bert_large;
};

static HINSTANCE g_hinst = NULL;
static HMODULE g_native_module = NULL;
static BOOL g_warmup_started = FALSE;
static BOOL g_paths_ready = FALSE;
static wchar_t g_root_dir[4096] = {0};
static wchar_t g_config_path[4096] = {0};
static struct warmup_config g_config = {TRUE, TRUE, TRUE, TRUE};

static BOOL path_is_file(wchar_t const *const path) {
  DWORD const attr = GetFileAttributesW(path);
  return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static void path_append(wchar_t *const dest, size_t const cap, wchar_t const *const part) {
  size_t const len = wcslen(dest);
  if (len >= cap - 1 || !part) {
    return;
  }
  wcsncpy(dest + len, part, cap - 1 - len);
  dest[cap - 1] = L'\0';
}

static void path_join(wchar_t *const dest, size_t const cap, wchar_t const *const base,
                      wchar_t const *const relative) {
  if (!dest || cap == 0) {
    return;
  }
  dest[0] = L'\0';
  path_append(dest, cap, base ? base : L"");
  size_t const len = wcslen(dest);
  if (len > 0 && dest[len - 1] != L'\\' && dest[len - 1] != L'/') {
    path_append(dest, cap, L"\\");
  }
  path_append(dest, cap, relative);
}

static void path_dirname(wchar_t *const path) {
  if (!path || !path[0]) {
    return;
  }
  size_t len = wcslen(path);
  while (len > 0 && (path[len - 1] == L'\\' || path[len - 1] == L'/')) {
    --len;
  }
  while (len > 0 && path[len - 1] != L'\\' && path[len - 1] != L'/') {
    --len;
  }
  while (len > 1 && (path[len - 1] == L'\\' || path[len - 1] == L'/')) {
    --len;
  }
  path[len] = L'\0';
}

static BOOL find_root_from_module(void) {
  wchar_t path[4096] = {0};
  DWORD const n = GetModuleFileNameW(g_hinst, path, (DWORD)(sizeof(path) / sizeof(path[0])));
  if (n == 0 || n >= sizeof(path) / sizeof(path[0])) {
    return FALSE;
  }
  path_dirname(path);
  for (int i = 0; i < 6; ++i) {
    wchar_t check[4096] = {0};
    path_join(check, sizeof(check) / sizeof(check[0]), path, L"aviutl.exe");
    if (path_is_file(check)) {
      wcsncpy(g_root_dir, path, sizeof(g_root_dir) / sizeof(g_root_dir[0]) - 1);
      g_root_dir[sizeof(g_root_dir) / sizeof(g_root_dir[0]) - 1] = L'\0';
      return TRUE;
    }
    path_join(check, sizeof(check) / sizeof(check[0]), path, L"script\\PSDToolKit\\PSDToolKitGinza.lua");
    if (path_is_file(check)) {
      wcsncpy(g_root_dir, path, sizeof(g_root_dir) / sizeof(g_root_dir[0]) - 1);
      g_root_dir[sizeof(g_root_dir) / sizeof(g_root_dir[0]) - 1] = L'\0';
      return TRUE;
    }
    if (wcslen(path) <= 3) {
      break;
    }
    path_dirname(path);
  }
  return FALSE;
}

static void ensure_paths(void) {
  if (g_paths_ready) {
    return;
  }
  g_paths_ready = TRUE;
  if (!find_root_from_module()) {
    g_root_dir[0] = L'\0';
    g_config_path[0] = L'\0';
    return;
  }
  path_join(g_config_path, sizeof(g_config_path) / sizeof(g_config_path[0]), g_root_dir,
            L"script\\PSDToolKit\\ginza\\GinzaWarmup.ini");
}

static void load_config(void) {
  if (!g_config_path[0]) {
    return;
  }
  g_config.enabled = GetPrivateProfileIntW(L"GinzaWarmup", L"Enabled", 1, g_config_path) != 0;
  g_config.standard = GetPrivateProfileIntW(L"GinzaWarmup", L"Standard", 1, g_config_path) != 0;
  g_config.electra = GetPrivateProfileIntW(L"GinzaWarmup", L"Electra", 1, g_config_path) != 0;
  g_config.bert_large = GetPrivateProfileIntW(L"GinzaWarmup", L"BertLarge", 1, g_config_path) != 0;
}

static void save_config(void) {
  if (!g_config_path[0]) {
    return;
  }
  WritePrivateProfileStringW(L"GinzaWarmup", L"Enabled", g_config.enabled ? L"1" : L"0", g_config_path);
  WritePrivateProfileStringW(L"GinzaWarmup", L"Standard", g_config.standard ? L"1" : L"0", g_config_path);
  WritePrivateProfileStringW(L"GinzaWarmup", L"Electra", g_config.electra ? L"1" : L"0", g_config_path);
  WritePrivateProfileStringW(L"GinzaWarmup", L"BertLarge", g_config.bert_large ? L"1" : L"0", g_config_path);
}

static BOOL is_checked(HWND const hwnd, int const id) {
  return SendMessageW(GetDlgItem(hwnd, id), BM_GETCHECK, 0, 0) == BST_CHECKED;
}

static void set_checked(HWND const hwnd, int const id, BOOL const checked) {
  SendMessageW(GetDlgItem(hwnd, id), BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
}

static void update_model_controls(HWND const hwnd) {
  BOOL const enable = is_checked(hwnd, IDC_WARMUP_ENABLED);
  EnableWindow(GetDlgItem(hwnd, IDC_WARMUP_STANDARD), enable);
  EnableWindow(GetDlgItem(hwnd, IDC_WARMUP_ELECTRA), enable);
  EnableWindow(GetDlgItem(hwnd, IDC_WARMUP_BERT_LARGE), enable);
}

static HWND create_control(HWND const parent, wchar_t const *const cls, wchar_t const *const text,
                           DWORD const style, int const x, int const y, int const w, int const h,
                           int const id) {
  HWND const hwnd = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, parent,
                                    (HMENU)(intptr_t)id, g_hinst, NULL);
  if (hwnd) {
    SendMessageW(hwnd, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
  }
  return hwnd;
}

static void update_controls_from_config(HWND const hwnd) {
  set_checked(hwnd, IDC_WARMUP_ENABLED, g_config.enabled);
  set_checked(hwnd, IDC_WARMUP_STANDARD, g_config.standard);
  set_checked(hwnd, IDC_WARMUP_ELECTRA, g_config.electra);
  set_checked(hwnd, IDC_WARMUP_BERT_LARGE, g_config.bert_large);
  update_model_controls(hwnd);
}

static void create_settings_controls(HWND const hwnd) {
  if (!hwnd || GetDlgItem(hwnd, IDC_WARMUP_ENABLED)) {
    return;
  }
  create_control(hwnd, L"STATIC",
                 L"AviUtl 起動時にインストール済みの GiNZA サーバーをウォームアップします。", SS_LEFT, 14, 14,
                 510, 20, 0);
  create_control(hwnd, L"BUTTON", L"AviUtl 起動時にウォームアップする", BS_AUTOCHECKBOX, 14, 46, 490, 22,
                 IDC_WARMUP_ENABLED);
  create_control(hwnd, L"BUTTON", L"標準 GiNZA（mode 11）", BS_AUTOCHECKBOX, 34, 78, 460, 22,
                 IDC_WARMUP_STANDARD);
  create_control(hwnd, L"BUTTON", L"GiNZA Electra（mode 12）", BS_AUTOCHECKBOX, 34, 102, 460, 22,
                 IDC_WARMUP_ELECTRA);
  create_control(hwnd, L"BUTTON", L"GiNZA BERT Large（mode 13）", BS_AUTOCHECKBOX, 34, 126, 460, 22,
                 IDC_WARMUP_BERT_LARGE);
  create_control(hwnd, L"STATIC", L"未導入・解析用のデータが未取得のサーバーは自動的にスキップされます。",
                 SS_LEFT, 14, 160, 510, 20, 0);
  create_control(hwnd, L"STATIC", L"変更は次回の AviUtl 起動時から反映されます。", SS_LEFT, 14, 184, 510, 20,
                 0);
}

static void read_controls_to_config(HWND const hwnd) {
  g_config.enabled = is_checked(hwnd, IDC_WARMUP_ENABLED);
  g_config.standard = is_checked(hwnd, IDC_WARMUP_STANDARD);
  g_config.electra = is_checked(hwnd, IDC_WARMUP_ELECTRA);
  g_config.bert_large = is_checked(hwnd, IDC_WARMUP_BERT_LARGE);
}

static void start_warmup_once(void) {
  if (g_warmup_started) {
    return;
  }
  g_warmup_started = TRUE;
  ensure_paths();
  load_config();
  if (!g_config.enabled || !g_root_dir[0]) {
    return;
  }
  unsigned int flags = 0;
  if (g_config.standard) {
    flags |= WARMUP_FLAG_STANDARD;
  }
  if (g_config.electra) {
    flags |= WARMUP_FLAG_ELECTRA;
  }
  if (g_config.bert_large) {
    flags |= WARMUP_FLAG_BERT_LARGE;
  }
  if (flags == 0) {
    return;
  }

  wchar_t dll_path[4096] = {0};
  path_join(dll_path, sizeof(dll_path) / sizeof(dll_path[0]), g_root_dir,
            L"script\\PSDToolKit\\PSDToolKitGinzaNative.dll");
  HMODULE const mod = LoadLibraryW(dll_path);
  if (!mod) {
    return;
  }
  typedef int (*warmup_start_fn)(wchar_t const *, unsigned int);
  warmup_start_fn const fn = (warmup_start_fn)(void *)GetProcAddress(mod, "psdtoolkit_ginza_warmup_start");
  if (!fn) {
    FreeLibrary(mod);
    return;
  }
  g_native_module = mod;
  fn(g_root_dir, flags);
}

static BOOL warmup_func_init(FILTER *const fp) {
  (void)fp;
  start_warmup_once();
  return TRUE;
}

static BOOL warmup_func_exit(FILTER *const fp) {
  (void)fp;
  return TRUE;
}

static BOOL warmup_func_wndproc(HWND const hwnd, UINT const message, WPARAM const wparam,
                                LPARAM const lparam, void *const editp, FILTER *const fp) {
  (void)lparam;
  (void)editp;
  HWND const target = fp && fp->hwnd && IsWindow(fp->hwnd) ? fp->hwnd : hwnd;
  switch (message) {
  case WM_FILTER_INIT:
    ensure_paths();
    load_config();
    create_settings_controls(target);
    update_controls_from_config(target);
    return TRUE;
  case WM_SHOWWINDOW:
    if (wparam) {
      ensure_paths();
      load_config();
      create_settings_controls(target);
      update_controls_from_config(target);
    }
    return TRUE;
  case WM_COMMAND: {
    int const id = LOWORD(wparam);
    if (id >= IDC_WARMUP_ENABLED && id <= IDC_WARMUP_BERT_LARGE) {
      if (id == IDC_WARMUP_ENABLED) {
        update_model_controls(target);
      }
      read_controls_to_config(target);
      save_config();
      return TRUE;
    }
    break;
  }
  }
  // WM_CLOSEなどの既定処理はAviUtl側に任せる。
  // ここでDefWindowProcWを呼ぶと、[X] で設定ウィンドウが破棄されてしまう。
  return FALSE;
}

static FILTER_DLL g_filter_dll = {
    .flag = FILTER_FLAG_ALWAYS_ACTIVE | FILTER_FLAG_PRIORITY_HIGHEST | FILTER_FLAG_WINDOW_SIZE |
            FILTER_FLAG_EX_INFORMATION,
    .x = 540,
    .y = 260,
    .name = "GiNZA Warmup",
    .func_init = warmup_func_init,
    .func_exit = warmup_func_exit,
    .func_WndProc = warmup_func_wndproc,
    // プラグインフィルタ情報に表示する名前・バージョン・作者情報。
    // AviUtlはANSI文字列として扱うため、Shift_JISのバイト列で記述する。
    .information = "GiNZA Warmup v1.0 by \x82\xcb\x82\xc8\x82\xb5",
};

static FILTER_DLL *g_filter_table[] = {
    &g_filter_dll,
    NULL,
};

__declspec(dllexport) FILTER_DLL **GetFilterTableList(void) {
  start_warmup_once();
  return g_filter_table;
}

BOOL WINAPI DllMain(HINSTANCE const inst, DWORD const reason, LPVOID const reserved);
BOOL WINAPI DllMain(HINSTANCE const inst, DWORD const reason, LPVOID const reserved) {
  (void)reserved;
  if (reason == DLL_PROCESS_ATTACH) {
    g_hinst = inst;
    DisableThreadLibraryCalls(inst);
  }
  return TRUE;
}
