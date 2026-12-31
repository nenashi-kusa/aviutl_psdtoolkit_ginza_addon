// GiNZA起動時ウォームアップ用AviUtlプラグイン
//
// AviUtl起動時にGetFilterTableList() が呼ばれるタイミングで、
// インストール済みで、設定画面で有効になっているGiNZAサーバーの起動を開始する。
// 設定画面には、AviUtlの設定メニューから開くフィルタ設定ウィンドウ（GiNZA Warmupの設定）を使い、
// チェックボックスの内容はscript\PSDToolKit\ginza\GinzaWarmup.iniに保存する。
// また、AviUtlの表示メニューから開けるGiNZA Monitorウィンドウで、
// 各GiNZAサーバーの起動状態を表示する。

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>
#include <wchar.h>

#include "3rd/aviutl_plugin_sdk/filter.h"
#include "ginza_monitor.h"

#define IDC_WARMUP_ENABLED 101
#define IDC_WARMUP_STANDARD 102
#define IDC_WARMUP_ELECTRA 103
#define IDC_WARMUP_BERT_LARGE 104

#define WARMUP_FLAG_STANDARD 1u
#define WARMUP_FLAG_ELECTRA 2u
#define WARMUP_FLAG_BERT_LARGE 4u

// GiNZA MonitorウィンドウのコントロールID。
#define IDC_MONITOR_STATE_STANDARD 201
#define IDC_MONITOR_DETAIL_STANDARD 202
#define IDC_MONITOR_STATE_ELECTRA 203
#define IDC_MONITOR_DETAIL_ELECTRA 204
#define IDC_MONITOR_STATE_BERT_LARGE 205
#define IDC_MONITOR_DETAIL_BERT_LARGE 206
#define IDC_MONITOR_FOOTER 207

// 表示メニューに追加する項目のコマンドID。AviUtl本体のコマンドIDと衝突しにくい値。
#define MONITOR_MENU_COMMAND_ID 0x474Du

// モニターの自動更新間隔 (ミリ秒)。
#define MONITOR_REFRESH_INTERVAL_MS 1000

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

// GiNZA Monitor関連の状態。すべてAviUtlのUIスレッドからのみ触る。
static HWND g_aviutl_main_wnd = NULL;
static HMENU g_display_menu = NULL;
static WNDPROC g_aviutl_orig_wndproc = NULL;
static BOOL g_menu_installed = FALSE;
static HWND g_monitor_wnd = NULL;
static HFONT g_monitor_bold_font = NULL;
static BOOL g_monitor_class_registered = FALSE;
static int g_monitor_states[3] = {0};
typedef int (*monitor_get_fn)(int, struct psdtoolkit_ginza_monitor_info *);
static monitor_get_fn g_monitor_get = NULL;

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

// PSDToolKitGinzaNative.dllを読み込み、GiNZA Monitor用の状態取得関数も解決する。
// 既に読み込み済みなら何もしない。失敗時はFALSEを返す。
static BOOL ensure_native_module(void) {
  if (g_native_module) {
    return TRUE;
  }
  ensure_paths();
  if (!g_root_dir[0]) {
    return FALSE;
  }
  wchar_t dll_path[4096] = {0};
  path_join(dll_path, sizeof(dll_path) / sizeof(dll_path[0]), g_root_dir,
            L"script\\PSDToolKit\\PSDToolKitGinzaNative.dll");
  HMODULE const mod = LoadLibraryW(dll_path);
  if (!mod) {
    return FALSE;
  }
  monitor_get_fn const monitor_get =
      (monitor_get_fn)(void *)GetProcAddress(mod, "psdtoolkit_ginza_monitor_get");
  if (!monitor_get) {
    FreeLibrary(mod);
    return FALSE;
  }
  g_native_module = mod;
  g_monitor_get = monitor_get;
  return TRUE;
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

  if (!ensure_native_module()) {
    return;
  }
  typedef int (*warmup_start_fn)(wchar_t const *, unsigned int);
  warmup_start_fn const fn =
      (warmup_start_fn)(void *)GetProcAddress(g_native_module, "psdtoolkit_ginza_warmup_start");
  if (!fn) {
    return;
  }
  fn(g_root_dir, flags);
}

// 候補のウィンドウがAviUtl本体のメインウィンドウか判定する。
// 同一プロセスに属し、メニューバーを持つことを確認する。
static BOOL window_is_aviutl_main(HWND const wnd) {
  if (!wnd || !IsWindow(wnd)) {
    return FALSE;
  }
  DWORD pid = 0;
  GetWindowThreadProcessId(wnd, &pid);
  if (pid != GetCurrentProcessId()) {
    return FALSE;
  }
  return GetMenu(wnd) != NULL;
}

// AviUtl本体のメインウィンドウを探す。設定ウィンドウのオーナーと祖先、
// 既知のウィンドウクラス名の順に候補を調べる。
static HWND find_aviutl_main_window(HWND const filter_wnd) {
  HWND candidates[4] = {0};
  int count = 0;
  if (filter_wnd && IsWindow(filter_wnd)) {
    HWND const owner = GetWindow(filter_wnd, GW_OWNER);
    if (owner) {
      candidates[count++] = owner;
    }
    HWND const root = GetAncestor(filter_wnd, GA_ROOT);
    if (root && root != filter_wnd) {
      candidates[count++] = root;
    }
  }
  candidates[count++] = FindWindowA("AviUtl", NULL);
  candidates[count++] = FindWindowA("MTBox98", NULL);
  for (int i = 0; i < count; ++i) {
    if (window_is_aviutl_main(candidates[i])) {
      return candidates[i];
    }
  }
  return NULL;
}

static wchar_t const *monitor_state_text(int const state) {
  switch (state) {
  case psdtoolkit_ginza_monitor_not_installed:
    return L"未導入";
  case psdtoolkit_ginza_monitor_runtime_missing:
    return L"未導入 (実行環境なし)";
  case psdtoolkit_ginza_monitor_transformer_missing:
    return L"未導入 (解析用のデータ未取得)";
  case psdtoolkit_ginza_monitor_model_missing:
    return L"未導入 (モデルファイルなし)";
  case psdtoolkit_ginza_monitor_stopped:
    return L"停止中";
  case psdtoolkit_ginza_monitor_starting:
    return L"起動中";
  case psdtoolkit_ginza_monitor_ready:
    return L"準備完了";
  case psdtoolkit_ginza_monitor_failed:
    return L"エラー";
  default:
    return L"不明";
  }
}

static COLORREF monitor_state_color(int const state) {
  switch (state) {
  case psdtoolkit_ginza_monitor_ready:
    return RGB(0, 128, 0);
  case psdtoolkit_ginza_monitor_failed:
    return RGB(200, 0, 0);
  case psdtoolkit_ginza_monitor_starting:
    return RGB(0, 0, 200);
  default:
    return GetSysColor(COLOR_WINDOWTEXT);
  }
}

// ウォームアップ設定で、指定kindのサーバーが起動対象か判定する。
static BOOL warmup_target_enabled(int const kind) {
  switch (kind) {
  case 0:
    return g_config.standard;
  case 1:
    return g_config.electra;
  case 2:
    return g_config.bert_large;
  default:
    return FALSE;
  }
}

static void update_monitor_server(HWND const hwnd, int const kind, int const state_id, int const detail_id) {
  int state = psdtoolkit_ginza_monitor_not_installed;
  BOOL has_info = FALSE;
  struct psdtoolkit_ginza_monitor_info info;
  memset(&info, 0, sizeof(info));
  if (g_monitor_get) {
    if (g_monitor_get(kind, &info) == 0) {
      state = info.state;
      has_info = TRUE;
    }
  }
  if (kind >= 0 && kind < 3) {
    g_monitor_states[kind] = state;
  }
  wchar_t const *state_text = monitor_state_text(state);
  if (state == psdtoolkit_ginza_monitor_stopped) {
    if (!g_config.enabled) {
      state_text = L"停止中 (ウォームアップ無効)";
    } else if (!warmup_target_enabled(kind)) {
      state_text = L"停止中 (ウォームアップ対象外)";
    }
  }
  SetWindowTextW(GetDlgItem(hwnd, state_id), state_text);

  wchar_t detail_text[1024] = {0};
  int const cap = (int)(sizeof(detail_text) / sizeof(detail_text[0]));
  if (!has_info) {
    lstrcpynW(detail_text, L"PSDToolKitGinzaNative.dllから状態を取得できません。", cap - 1);
  } else {
    switch (state) {
    case psdtoolkit_ginza_monitor_ready:
      if (info.ginza_version[0] && info.spacy_version[0]) {
        _snwprintf(detail_text, cap - 1, L"モデル: %ls (GiNZA %ls / spaCy %ls)", info.active_model,
                   info.ginza_version, info.spacy_version);
      } else {
        _snwprintf(detail_text, cap - 1, L"モデル: %ls", info.active_model[0] ? info.active_model : L"-");
      }
      detail_text[cap - 1] = L'\0';
      break;
    case psdtoolkit_ginza_monitor_failed:
      if (info.last_error[0]) {
        lstrcpynW(detail_text, info.last_error, cap - 1);
      }
      break;
    case psdtoolkit_ginza_monitor_not_installed:
      lstrcpynW(detail_text, L"script\\PSDToolKit\\ginza が見つかりません。", cap - 1);
      break;
    case psdtoolkit_ginza_monitor_runtime_missing:
      lstrcpynW(detail_text, L"実行環境が見つかりません。パッケージの展開状態を確認してください。", cap - 1);
      break;
    case psdtoolkit_ginza_monitor_transformer_missing:
      lstrcpynW(detail_text, L"高精度版セットアップ.batで解析用のデータを取得してください。", cap - 1);
      break;
    case psdtoolkit_ginza_monitor_model_missing:
      lstrcpynW(detail_text, L"モデルファイルが見つかりません。パッケージの展開状態を確認してください。", cap - 1);
      break;
    case psdtoolkit_ginza_monitor_starting:
      lstrcpynW(detail_text, L"サーバープロセスを起動し、モデルを読み込んでいます。", cap - 1);
      break;
    default:
      break;
    }
  }
  SetWindowTextW(GetDlgItem(hwnd, detail_id), detail_text);
}

static void refresh_monitor(HWND const hwnd) {
  update_monitor_server(hwnd, 0, IDC_MONITOR_STATE_STANDARD, IDC_MONITOR_DETAIL_STANDARD);
  update_monitor_server(hwnd, 1, IDC_MONITOR_STATE_ELECTRA, IDC_MONITOR_DETAIL_ELECTRA);
  update_monitor_server(hwnd, 2, IDC_MONITOR_STATE_BERT_LARGE, IDC_MONITOR_DETAIL_BERT_LARGE);
}

static void create_monitor_controls(HWND const hwnd) {
  LOGFONTW lf = {0};
  HFONT const gui = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
  if (gui && GetObjectW(gui, sizeof(lf), &lf)) {
    lf.lfWeight = FW_BOLD;
    g_monitor_bold_font = CreateFontIndirectW(&lf);
  }
  struct {
    wchar_t const *title;
    int header_id;
    int state_id;
    int detail_id;
    int header_y;
  } const sections[3] = {
      {L"標準 GiNZA（mode 11）", 0, IDC_MONITOR_STATE_STANDARD, IDC_MONITOR_DETAIL_STANDARD, 10},
      {L"GiNZA Electra（mode 12）", 0, IDC_MONITOR_STATE_ELECTRA, IDC_MONITOR_DETAIL_ELECTRA, 96},
      {L"GiNZA BERT Large（mode 13）", 0, IDC_MONITOR_STATE_BERT_LARGE, IDC_MONITOR_DETAIL_BERT_LARGE, 182},
  };
  for (int i = 0; i < 3; ++i) {
    HWND const header =
        create_control(hwnd, L"STATIC", sections[i].title, SS_LEFT, 14, sections[i].header_y, 440, 18, 0);
    if (header && g_monitor_bold_font) {
      SendMessageW(header, WM_SETFONT, (WPARAM)g_monitor_bold_font, TRUE);
    }
    int const state_y = sections[i].header_y + 22;
    int const detail_y = sections[i].header_y + 42;
    create_control(hwnd, L"STATIC", L"", SS_LEFT, 14, state_y, 440, 18, sections[i].state_id);
    create_control(hwnd, L"STATIC", L"", SS_LEFT, 14, detail_y, 440, 34, sections[i].detail_id);
  }
  create_control(hwnd, L"STATIC", L"1秒ごとに自動更新されます。", SS_LEFT, 14, 288, 440, 18, IDC_MONITOR_FOOTER);
}

static LRESULT CALLBACK monitor_window_wndproc(HWND const hwnd, UINT const message, WPARAM const wparam,
                                               LPARAM const lparam) {
  switch (message) {
  case WM_CREATE:
    create_monitor_controls(hwnd);
    refresh_monitor(hwnd);
    return 0;
  case WM_TIMER:
    if (wparam == 1) {
      refresh_monitor(hwnd);
    }
    return 0;
  case WM_SHOWWINDOW:
    if (wparam) {
      SetTimer(hwnd, 1, MONITOR_REFRESH_INTERVAL_MS, NULL);
      refresh_monitor(hwnd);
    } else {
      KillTimer(hwnd, 1);
    }
    return 0;
  case WM_CTLCOLORSTATIC: {
    HDC const hdc = (HDC)wparam;
    HWND const ctrl = (HWND)lparam;
    int const id = (int)GetWindowLongPtrW(ctrl, GWLP_ID);
    int const kind = id == IDC_MONITOR_STATE_STANDARD     ? 0
                     : id == IDC_MONITOR_STATE_ELECTRA    ? 1
                     : id == IDC_MONITOR_STATE_BERT_LARGE ? 2
                                                          : -1;
    // 詳細・見出しラベルも含め、文字の背景が白くならないよう全STATICを透明背景にする。
    SetBkMode(hdc, TRANSPARENT);
    if (kind >= 0) {
      SetTextColor(hdc, monitor_state_color(g_monitor_states[kind]));
    }
    return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
  }
  case WM_CLOSE:
    // 閉じるボタンでは破棄せず非表示にする。メニューから再度表示できる。
    ShowWindow(hwnd, SW_HIDE);
    return 0;
  case WM_DESTROY:
    KillTimer(hwnd, 1);
    return 0;
  default:
    break;
  }
  return DefWindowProcW(hwnd, message, wparam, lparam);
}

static void show_monitor_window(void) {
  ensure_paths();
  // DLLが解決できない場合でもウィンドウは開き、取得できない旨を表示する。
  ensure_native_module();
  if (!g_monitor_wnd || !IsWindow(g_monitor_wnd)) {
    if (!g_monitor_class_registered) {
      WNDCLASSW wc = {0};
      wc.lpfnWndProc = monitor_window_wndproc;
      wc.hInstance = g_hinst;
      // IDC_ARROW (32512) のW版リテラル。このヘッダー構成ではIDC_ARROWWが定義されないため直接指定する。
      wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
      wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
      wc.lpszClassName = L"PSDToolKitGinzaMonitor";
      g_monitor_class_registered = RegisterClassW(&wc) != 0;
      if (!g_monitor_class_registered) {
        return;
      }
    }
    RECT rect = {0, 0, 470, 320};
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
    HWND const owner = g_aviutl_main_wnd && IsWindow(g_aviutl_main_wnd) ? g_aviutl_main_wnd : NULL;
    g_monitor_wnd = CreateWindowExW(0, L"PSDToolKitGinzaMonitor", L"GiNZA Monitor", WS_OVERLAPPEDWINDOW,
                                    CW_USEDEFAULT, CW_USEDEFAULT, rect.right - rect.left,
                                    rect.bottom - rect.top, owner, NULL, g_hinst, NULL);
    if (!g_monitor_wnd) {
      return;
    }
  }
  if (IsIconic(g_monitor_wnd)) {
    ShowWindow(g_monitor_wnd, SW_RESTORE);
  } else {
    ShowWindow(g_monitor_wnd, SW_SHOWNORMAL);
  }
  UpdateWindow(g_monitor_wnd);
  SetForegroundWindow(g_monitor_wnd);
}

// AviUtl本体ウィンドウのサブクラスプロシージャ。表示メニュー項目の選択だけを捕捉し、
// それ以外は元のプロシージャへ渡す。AviUtlはANSIウィンドウのためANSI系APIでチェーンする。
static LRESULT CALLBACK monitor_menu_wndproc(HWND const wnd, UINT const message, WPARAM const wparam,
                                             LPARAM const lparam) {
  if (message == WM_COMMAND && LOWORD(wparam) == MONITOR_MENU_COMMAND_ID && HIWORD(wparam) == 0) {
    show_monitor_window();
    return 0;
  }
  return CallWindowProcA(g_aviutl_orig_wndproc, wnd, message, wparam, lparam);
}

// AviUtl本体の表示メニューへ「GiNZA Monitorの表示」を追加し、選択を捕捉するため
// 本体ウィンドウをサブクラス化する。AviUtlはANSIアプリのためメニュー文字列はShift_JISの
// バイト列で渡す。本体ウィンドウや表示メニューが見つからない場合は何もしない。
static void install_display_menu(HWND const filter_wnd) {
  if (g_menu_installed) {
    return;
  }
  HWND const main_wnd = find_aviutl_main_window(filter_wnd);
  if (!main_wnd) {
    return;
  }
  HMENU const menu = GetMenu(main_wnd);
  if (!menu) {
    return;
  }
  HMENU display_menu = NULL;
  BOOL already_added = FALSE;
  int const item_count = GetMenuItemCount(menu);
  for (int i = 0; i < item_count; ++i) {
    char name[64] = {0};
    if (GetMenuStringA(menu, (UINT)i, name, (int)(sizeof(name) - 1), MF_BYPOSITION) <= 0) {
      continue;
    }
    // 「表示」のShift_JIS表記と一致するメニューを探す。
    if (strcmp(name, "\x95\x5c\x8e\xa6") == 0) {
      display_menu = GetSubMenu(menu, i);
      break;
    }
  }
  if (!display_menu) {
    return;
  }
  int const display_count = GetMenuItemCount(display_menu);
  for (int i = 0; i < display_count; ++i) {
    if (GetMenuItemID(display_menu, i) == MONITOR_MENU_COMMAND_ID) {
      already_added = TRUE;
      break;
    }
  }
  if (!already_added) {
    // 他のプラグインと同様、「ヒストグラムの表示」の直後へ挿入する。
    // 実際のメニュー表記は「ウィンドウの表示」であり、前後の文字やアクセラレータ表記に
    // 依存しないよう部分一致で探し、一致する最後の項目の直後を挿入位置にする。
    // ヒストグラムの表示が見つからない場合はウィンドウの表示の直後へ挿入する。
    int insert_pos = -1;
    int window_pos = -1;
    for (int i = 0; i < display_count; ++i) {
      char item_name[64] = {0};
      if (GetMenuStringA(display_menu, (UINT)i, item_name, (int)(sizeof(item_name) - 1), MF_BYPOSITION) <= 0) {
        continue;
      }
      // 「ヒストグラムの表示」のShift_JIS表記。
      if (strstr(item_name, "\x83\x71\x83\x58\x83\x67\x83\x4f\x83\x89\x83\x80\x82\xcc\x95\x5c\x8e\xa6")) {
        insert_pos = i + 1;
        continue;
      }
      // 「ウィンドウの表示」「ウインドウの表示」のShift_JIS表記。
      if (strstr(item_name, "\x83\x45\x83\x42\x83\x93\x83\x68\x83\x45\x82\xcc\x95\x5c\x8e\xa6") ||
          strstr(item_name, "\x83\x45\x83\x43\x83\x93\x83\x68\x83\x45\x82\xcc\x95\x5c\x8e\xa6")) {
        window_pos = i + 1;
      }
    }
    if (insert_pos < 0) {
      insert_pos = window_pos;
    }
    // 「GiNZA Monitorの表示」のShift_JIS表記。
    char const *const monitor_text = "GiNZA Monitor\x82\xcc\x95\x5c\x8e\xa6";
    BOOL added = FALSE;
    if (insert_pos >= 0) {
      added = InsertMenuA(display_menu, (UINT)insert_pos, MF_BYPOSITION | MF_STRING, MONITOR_MENU_COMMAND_ID,
                          (char *)monitor_text);
    } else {
      // 基準となる項目が見つからない場合は末尾に追加する。
      added = AppendMenuA(display_menu, MF_STRING, MONITOR_MENU_COMMAND_ID, (char *)monitor_text);
    }
    if (!added) {
      return;
    }
  }
  WNDPROC const orig = (WNDPROC)SetWindowLongPtrA(main_wnd, GWLP_WNDPROC, (LONG_PTR)(void *)monitor_menu_wndproc);
  if (!orig) {
    if (!already_added) {
      DeleteMenu(display_menu, MONITOR_MENU_COMMAND_ID, MF_BYCOMMAND);
    }
    return;
  }
  g_aviutl_orig_wndproc = orig;
  g_aviutl_main_wnd = main_wnd;
  g_display_menu = display_menu;
  g_menu_installed = TRUE;
  DrawMenuBar(main_wnd);
}

static void uninstall_display_menu(void) {
  if (!g_menu_installed) {
    return;
  }
  g_menu_installed = FALSE;
  if (g_aviutl_main_wnd && IsWindow(g_aviutl_main_wnd) && g_aviutl_orig_wndproc) {
    SetWindowLongPtrA(g_aviutl_main_wnd, GWLP_WNDPROC, (LONG_PTR)(void *)g_aviutl_orig_wndproc);
  }
  g_aviutl_orig_wndproc = NULL;
  if (g_display_menu && IsMenu(g_display_menu)) {
    DeleteMenu(g_display_menu, MONITOR_MENU_COMMAND_ID, MF_BYCOMMAND);
    if (g_aviutl_main_wnd && IsWindow(g_aviutl_main_wnd)) {
      DrawMenuBar(g_aviutl_main_wnd);
    }
  }
  g_display_menu = NULL;
  g_aviutl_main_wnd = NULL;
}

static BOOL warmup_func_init(FILTER *const fp) {
  (void)fp;
  start_warmup_once();
  return TRUE;
}

static BOOL warmup_func_exit(FILTER *const fp) {
  (void)fp;
  uninstall_display_menu();
  if (g_monitor_wnd && IsWindow(g_monitor_wnd)) {
    DestroyWindow(g_monitor_wnd);
  }
  g_monitor_wnd = NULL;
  if (g_monitor_bold_font) {
    DeleteObject(g_monitor_bold_font);
    g_monitor_bold_font = NULL;
  }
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
    install_display_menu(target);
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
