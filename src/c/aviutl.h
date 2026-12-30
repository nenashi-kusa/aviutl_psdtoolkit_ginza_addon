#pragma once

#include "ovbase.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#ifdef __GNUC__
#  ifndef __has_warning
#    define __has_warning(x) 0
#  endif
#  pragma GCC diagnostic push
#  if __has_warning("-Winvalid-utf8")
#    pragma GCC diagnostic ignored "-Winvalid-utf8"
#  endif
#endif

#include "3rd/aviutl_plugin_sdk/filter.h"

#ifdef __GNUC__
#  pragma GCC diagnostic pop
#endif

// このDLLはExEditのテキストフィルタから現在のフォント情報を読むため、
// ExEdit 0.92の場合にのみtrueを返す。
bool aviutl_exedit_is_092(void);

// モジュールの読み取り可能範囲を確認したうえで、ExEdit 0.92のテキストフィルタへのポインタを返す。
// 確認できない場合はfalseを返す。
bool aviutl_exedit_get_text_filter(FILTER const **filterp);
