#include "aviutl.h"

#include <stdint.h>
#include <string.h>

// ExEdit 0.92にはファイルバージョンリソースがないため、
// テキストフィルタの既知のポインタ位置が一致するかどうかで0.92を判定する。
// 別バージョンのexedit.aufのイメージが小さい場合でもクラッシュしないよう、
// モジュールイメージ内の読み取り可能な範囲だけを参照する。
#define GINZA_EXEDIT_FILTER_LIST_OFFSET 0x1B2B10u
#define GINZA_EXEDIT_TEXT_FILTER_OFFSET 0xB9878u

static bool module_offset_is_readable(HMODULE const module, size_t const offset, size_t const size) {
  if (!module || size == 0 || offset > SIZE_MAX - size) {
    return false;
  }
  unsigned char const *const base = (unsigned char const *)module;
  IMAGE_DOS_HEADER const *const dos = (IMAGE_DOS_HEADER const *)base;
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
    return false;
  }
  if (dos->e_lfanew <= 0 || (size_t)dos->e_lfanew > 0x100000) {
    return false;
  }
  IMAGE_NT_HEADERS const *const nt = (IMAGE_NT_HEADERS const *)(base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) {
    return false;
  }
  if (offset + size > (size_t)nt->OptionalHeader.SizeOfImage) {
    return false;
  }
  MEMORY_BASIC_INFORMATION mbi;
  if (VirtualQuery(base + offset, &mbi, sizeof(mbi)) != sizeof(mbi)) {
    return false;
  }
  if (mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_GUARD) || (mbi.Protect & PAGE_NOACCESS)) {
    return false;
  }
  DWORD const prot = mbi.Protect & 0xFF;
  return prot == PAGE_READONLY || prot == PAGE_READWRITE || prot == PAGE_WRITECOPY || prot == PAGE_EXECUTE_READ ||
         prot == PAGE_EXECUTE_READWRITE || prot == PAGE_EXECUTE_WRITECOPY;
}

bool aviutl_exedit_get_text_filter(FILTER const **filterp) {
  if (!filterp) {
    return false;
  }
  *filterp = NULL;
  HMODULE const module = GetModuleHandleW(L"exedit.auf");
  if (!module) {
    return false;
  }
  if (!module_offset_is_readable(module, GINZA_EXEDIT_FILTER_LIST_OFFSET, sizeof(FILTER const *)) ||
      !module_offset_is_readable(module, GINZA_EXEDIT_TEXT_FILTER_OFFSET, sizeof(FILTER))) {
    return false;
  }
  FILTER const *text_filter = NULL;
  memcpy(&text_filter,
         (unsigned char const *)module + GINZA_EXEDIT_FILTER_LIST_OFFSET,
         sizeof(text_filter));
  FILTER const *const expected = (FILTER const *)((unsigned char const *)module + GINZA_EXEDIT_TEXT_FILTER_OFFSET);
  if (text_filter != expected) {
    return false;
  }
  *filterp = text_filter;
  return true;
}

bool aviutl_exedit_is_092(void) {
  FILTER const *filterp = NULL;
  return aviutl_exedit_get_text_filter(&filterp);
}
