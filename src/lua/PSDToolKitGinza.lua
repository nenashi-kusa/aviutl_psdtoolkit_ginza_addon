-- PSDToolKit GiNZAアドオン用ラッパー
--
-- 既存のPSDToolKit.auf / PSDToolKit.luaは変更せず、新しいGiNZA対応
-- オブジェクトでは、mode = 11 / 12 / 13のときだけPSDToolKitGinzaNative.dllを呼び出す。
-- GiNZA以外のモードは既存のPSDToolKitBridge.wordwrapをそのまま使用する。

local P = require("PSDToolKit")
local Bridge = require("PSDToolKitBridge")
local GinzaSettings = require("PSDToolKitGinzaSettings")

local MODE_GINZA = 11
local MODE_GINZA_ELECTRA = 12
local MODE_GINZA_BERT_LARGE = 13

if type(P.subtitle) ~= "table" then
  error("PSDToolKitGinza: PSDToolKit.subtitle is not available.")
end

local orig_wordwrap = Bridge.wordwrap
if type(orig_wordwrap) ~= "function" then
  error("PSDToolKitGinza: PSDToolKitBridge.wordwrap is not available.")
end

local native = nil
local settings = nil
local configured = false
local sentinel = nil
local native_load_error = nil
local native_load_failed = false
local fallback_states = {}
local M

-- patch.aulのコンソールへ出力する。debug_printが無い環境では何もしない。
local function log_line(message)
  if type(debug_print) == "function" then
    pcall(debug_print, message)
  end
end

local function sanitize_reason(reason)
  if reason == nil then
    return nil
  end
  reason = tostring(reason)
  reason = reason:gsub("\r\n", " | "):gsub("[\r\n]", " ")
  if reason == "" then
    return nil
  end
  return reason
end

local function report_fallback(mode, path, reason)
  reason = sanitize_reason(reason)
  local previous = fallback_states[mode]
  if previous and previous.path == path and previous.reason == reason then
    return
  end
  fallback_states[mode] = { path = path, reason = reason }
  local message = "ptk: ginza: fallback mode=" .. tostring(mode) .. " -> " .. path
  if reason then
    message = message .. " reason=[" .. reason .. "]"
  end
  log_line(message)
end

local function report_recovered(mode)
  if not fallback_states[mode] then
    return
  end
  fallback_states[mode] = nil
  log_line("ptk: ginza: recovered mode=" .. tostring(mode))
end

local function native_failure_reason(mod, mode, ok, err_obj)
  local parts = {}
  if mod and type(mod.lasterror) == "function" then
    local eok, message = pcall(mod.lasterror, mode)
    if eok then
      message = sanitize_reason(message)
      if message then
        parts[#parts + 1] = message
      end
    end
  end
  if not ok and err_obj ~= nil then
    local message = sanitize_reason(err_obj)
    if message and message ~= parts[1] then
      parts[#parts + 1] = message
    end
  end
  if #parts == 0 then
    return nil
  end
  return table.concat(parts, "; ")
end

local function load_settings()
  if settings then
    return settings
  end
  settings = GinzaSettings.load(rawget(_G, "PSDToolKitGinzaScriptPath") or "")
  return settings
end

-- ベースPSDToolKitはpackage.path / package.cpathを復元するため、
-- ネイティブDLLを読み込む直前にアドオンのパスを再追加する。
local function ensure_native_paths()
  local script_path = rawget(_G, "PSDToolKitGinzaScriptPath")
  if type(script_path) ~= "string" or script_path == "" then
    return
  end
  local lua_path = script_path .. "PSDToolKit\\?.lua"
  local dll_path = script_path .. "PSDToolKit\\?.dll"
  if not package.path:find(lua_path, 1, true) then
    package.path = lua_path .. ";" .. package.path
  end
  if not package.cpath:find(dll_path, 1, true) then
    package.cpath = dll_path .. ";" .. package.cpath
  end
end

local function get_native()
  if native then
    return native
  end
  if native_load_failed then
    return nil
  end

  ensure_native_paths()
  local ok, mod = pcall(require, "PSDToolKitGinzaNative")
  if not ok or type(mod) ~= "table" then
    if ok then
      native_load_error = "native module unavailable"
    else
      native_load_error = tostring(mod)
    end
    native_load_failed = true
    return nil
  end
  native_load_error = nil
  native_load_failed = false

  native = mod
  if not configured then
    configured = true
    pcall(native.setginzaoptions, load_settings())
  end

  if not sentinel and type(newproxy) == "function" then
    sentinel = newproxy(true)
    getmetatable(sentinel).__gc = function()
      if native and type(native.shutdown) == "function" then
        pcall(native.shutdown)
      end
    end
    if M then
      M._sentinel = sentinel
    end
  end

  return native
end

local function copy_options(options)
  local opts = {}
  for k, v in pairs(options or {}) do
    opts[k] = v
  end
  return opts
end

-- 指定したmodeのGiNZAサーバーが使えない場合は、文字単位の改行（mode 1）にする。
-- 別のmodeのGiNZAサーバーへフォールバックすることはない。
local function fallback_mode1(text, options, on_action)
  if on_action then
    on_action("legacy(1)")
  end
  local opts = copy_options(options)
  opts.mode = 1
  return orig_wordwrap(text, opts)
end

local function wordwrap_ginza(text, options)
  if
    type(options) ~= "table"
    or (
      options.mode ~= MODE_GINZA
      and options.mode ~= MODE_GINZA_ELECTRA
      and options.mode ~= MODE_GINZA_BERT_LARGE
    )
  then
    return orig_wordwrap(text, options)
  end

  local requested_mode = options.mode
  local mod = get_native()
  if mod then
    local ok, result, used = pcall(mod.wordwrap, text, options)
    if ok and used then
      report_recovered(requested_mode)
      return result
    end
    local reason = native_failure_reason(mod, requested_mode, ok, result)
    return fallback_mode1(text, options, function(action)
      report_fallback(requested_mode, action, reason)
    end)
  end

  local fallback_reason = native_load_error or "native module unavailable"
  return fallback_mode1(text, options, function(action)
    report_fallback(requested_mode, action, fallback_reason)
  end)
end

-- 既存のSubtitleState:mes / mesfast / mesfast2はPSDToolKitBridge.wordwrapを
-- 呼び出すため、呼び出しの間だけ差し替える。呼び出し終了時には必ず元に戻す。
local function with_ginza(fn)
  return function(...)
    local saved = Bridge.wordwrap
    Bridge.wordwrap = wordwrap_ginza
    local ok, result = pcall(fn, ...)
    Bridge.wordwrap = saved
    if not ok then
      error(result)
    end
    return result
  end
end

local subtitle = setmetatable({}, {__index = P.subtitle})
subtitle.mes = with_ginza(function(_, index, obj, opts)
  return P.subtitle:mes(index, obj, opts)
end)
subtitle.mesfast = with_ginza(function(_, index, obj, opts)
  return P.subtitle:mesfast(index, obj, opts)
end)
subtitle.mesfast2 = with_ginza(function(_, index, obj, opts)
  return P.subtitle:mesfast2(index, obj, opts)
end)

M = {
  subtitle = subtitle,
  wordwrap = wordwrap_ginza,
  setginzaoptions = function(opts)
    local mod = get_native()
    if mod then
      return mod.setginzaoptions(opts)
    end
  end
}

-- __gcでshutdownされるよう、センチネルをモジュールテーブルに保持する
-- （参照を保ち、回収されるまでnative側を終了させない）。
M._sentinel = sentinel

return M
