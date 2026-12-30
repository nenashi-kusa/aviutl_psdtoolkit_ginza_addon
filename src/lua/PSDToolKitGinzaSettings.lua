-- PSDToolKit GiNZAアドオン用の設定読み込み
--
-- setting.luaのGiNZA関連設定を読み込み、.exaからの利用時と
-- AviUtl起動時のウォームアップでも同じサーバーパスやモデル名、既定値を使う。

local M = {}

function M.load(script_path)
  script_path = script_path or ""

  local ok, setting = pcall(require, "setting")
  local settings
  if ok and type(setting) == "table" then
    settings = {
      model = setting.ginza_model,
      timeout_ms = setting.ginza_timeout_ms,
      force_break = setting.ginza_force_break,
      threads = setting.ginza_threads,
      preload = setting.ginza_preload,
      electra_model = setting.ginza_electra_model,
      electra_timeout_ms = setting.ginza_electra_timeout_ms,
      electra_force_break = setting.ginza_electra_force_break,
      electra_threads = setting.ginza_electra_threads,
      electra_preload = setting.ginza_electra_preload,
      bert_large_model = setting.ginza_bert_large_model,
      bert_large_timeout_ms = setting.ginza_bert_large_timeout_ms,
      bert_large_force_break = setting.ginza_bert_large_force_break,
      bert_large_threads = setting.ginza_bert_large_threads,
      bert_large_preload = setting.ginza_bert_large_preload
    }
  else
    settings = {}
  end

  settings.server = script_path .. "PSDToolKit\\ginza\\ginza_server.py"
  settings.electra_server = script_path .. "PSDToolKit\\ginza\\ginza_server_electra.py"
  settings.bert_large_server = script_path .. "PSDToolKit\\ginza\\ginza_server_bert_large.py"
  if type(settings.electra_model) ~= "string" or settings.electra_model == "" then
    settings.electra_model = "ja_ginza_electra"
  end
  if settings.electra_timeout_ms == nil then
    settings.electra_timeout_ms = 2000
  end
  if type(settings.bert_large_model) ~= "string" or settings.bert_large_model == "" then
    settings.bert_large_model = "ja_ginza_bert_large"
  end
  if settings.bert_large_timeout_ms == nil then
    settings.bert_large_timeout_ms = 5000
  end

  return settings
end

return M
