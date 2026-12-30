-- AviUtl起動時に実行されるGiNZAサーバーのウォームアップ処理

local script_path = rawget(_G, "PSDTOOLKIT_GINZA_SCRIPT_PATH") or ""
local flags = tonumber(rawget(_G, "PSDTOOLKIT_GINZA_WARMUP_FLAGS")) or 0
if flags == 0 then
  return
end

if script_path ~= "" then
  package.path = script_path .. "PSDToolKit\\?.lua;" .. package.path
end

local settings_loader = require("PSDToolKitGinzaSettings")
local settings = settings_loader.load(script_path)

-- 設定のpreloadでは自動起動させず、設定画面で選ばれたサーバーだけを起動する。
settings.preload = false
settings.electra_preload = false
settings.bert_large_preload = false

local native = rawget(_G, "PSDToolKitGinzaNative")
if type(native) ~= "table" then
  return
end
if type(native.setginzaoptions) == "function" then
  native.setginzaoptions(settings)
end
if type(native.warmup) == "function" then
  native.warmup(flags)
end
