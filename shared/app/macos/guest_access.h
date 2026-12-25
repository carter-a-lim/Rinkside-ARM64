#pragma once
#include "generated/default/nhllegacy_init.h"
// Checkpoints read from a const guest view. Preserve the generated address mapping.
#undef REX_LOAD_U32
#define REX_LOAD_U32(x) __builtin_bswap32(*reinterpret_cast<const volatile u32*>(REX_RAW_ADDR(x)))
// Like the byte-swapped wider loads, return a value so std::format never keeps
// a volatile guest reference when recording a checkpoint or session trace.
#undef REX_LOAD_U8
#define REX_LOAD_U8(x) static_cast<u8>(*reinterpret_cast<const volatile u8*>(REX_RAW_ADDR(x)))
