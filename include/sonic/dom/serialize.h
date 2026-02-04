// Copyright (C) 2019 Yaoyuan <ibireme@gmail.com>.

// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at

//     http://www.apache.org/licenses/LICENSE-2.0

// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

// This file may have been modified by ByteDance authors. All ByteDance
// Modifications are Copyright 2022 ByteDance Authors.

#pragma once

#include <algorithm>
#include <vector>

#include "sonic/dom/flags.h"
#include "sonic/dom/type.h"
#include "sonic/error.h"
#include "sonic/internal/arch/simd_quote.h"
#include "sonic/internal/ftoa.h"
#include "sonic/internal/itoa.h"
#include "sonic/writebuffer.h"

namespace sonic_json {

namespace internal {

// Forward declaration for recursive sorted serialization
template <unsigned serializeFlags, typename NodeType>
SonicError SerializeSortedImpl(const NodeType* node, WriteBuffer& wb);

// Forward declaration for recursive pretty serialization
template <unsigned serializeFlags, typename NodeType>
SonicError SerializePrettyImpl(const NodeType* node, WriteBuffer& wb,
                               size_t depth);

// Helper to serialize a single value (used by sorted serialization)
template <unsigned serializeFlags, typename NodeType>
sonic_force_inline SonicError SerializeValue(const NodeType* node,
                                             WriteBuffer& wb) {
  constexpr size_t kNumberSize = 33;
  ssize_t rn = 0;
  TypeFlag type = node->GetType();

  if (node->IsString()) {
    size_t str_len = node->Size();
    long inc_len = str_len * 6 + 32 + 3;
    wb.Grow(inc_len);
    const char* str_ptr = node->GetStringView().data();
    rn = internal::Quote(str_ptr, str_len, wb.End<char>()) - wb.End<char>();
    wb.PushSizeUnsafe<char>(rn);
  } else if (node->IsNumber()) {
    wb.Grow(kNumberSize);
    if (type == kSint) {
      rn = internal::I64toa(wb.End<char>(), node->GetInt64()) - wb.End<char>();
    } else if (type == kUint) {
      rn = internal::U64toa(wb.End<char>(), node->GetUint64()) - wb.End<char>();
    } else {
      rn = internal::F64toa(wb.End<char>(), node->GetDouble());
      if (rn <= 0) return kSerErrorInfinity;
    }
    sonic_assert(rn > 0 && rn <= 32);
    wb.PushSizeUnsafe<char>(rn);
  } else if (type == kTrue || type == kFalse) {
    if (type == kFalse) {
      wb.Grow(5);
      wb.PushUnsafe("false", 5);
    } else {
      wb.Grow(4);
      wb.PushUnsafe("true", 4);
    }
  } else if (type == kNull) {
    wb.Grow(4);
    wb.PushUnsafe("null", 4);
  } else if (node->IsObject() || node->IsArray()) {
    return SerializeSortedImpl<serializeFlags>(node, wb);
  } else if (node->IsRaw()) {
    size_t str_len = node->Size();
    wb.Grow(str_len);
    wb.PushUnsafe(node->GetRaw().data(), str_len);
  } else {
    return kSerErrorUnsupportedType;
  }
  return kErrorNone;
}

// Recursive implementation for sorted key serialization
template <unsigned serializeFlags, typename NodeType>
SonicError SerializeSortedImpl(const NodeType* node, WriteBuffer& wb) {
  if (node->IsObject()) {
    wb.Grow(1);
    wb.PushUnsafe<char>('{');

    size_t count = node->Size();
    if (count > 0) {
      auto begin = node->CMemberBegin();

      // Collect member pointers and sort by key
      std::vector<decltype(begin)> members(count);
      for (size_t i = 0; i < count; ++i) {
        members[i] = begin + i;
      }

      std::sort(members.begin(), members.end(),
                [](decltype(begin) a, decltype(begin) b) {
                  return a->name.GetStringView() < b->name.GetStringView();
                });

      // Serialize members in sorted order
      for (size_t i = 0; i < count; ++i) {
        const auto& member = *members[i];

        // Validate key is a string
        if (!member.name.IsString()) {
          return kSerErrorInvalidObjKey;
        }

        // Serialize key
        size_t str_len = member.name.Size();
        long inc_len = str_len * 6 + 32 + 3;
        wb.Grow(inc_len);
        const char* str_ptr = member.name.GetStringView().data();
        ssize_t rn =
            internal::Quote(str_ptr, str_len, wb.End<char>()) - wb.End<char>();
        wb.PushSizeUnsafe<char>(rn);
        wb.PushUnsafe<char>(':');

        // Serialize value
        SonicError err = SerializeValue<serializeFlags>(&member.value, wb);
        if (err != kErrorNone) return err;

        // Add comma if not last
        if (i < count - 1) {
          wb.Grow(1);
          wb.PushUnsafe<char>(',');
        }
      }
    }

    wb.Grow(1);
    wb.PushUnsafe<char>('}');
  } else if (node->IsArray()) {
    wb.Grow(1);
    wb.PushUnsafe<char>('[');

    size_t count = node->Size();
    if (count > 0) {
      auto begin = node->CBegin();
      for (size_t i = 0; i < count; ++i) {
        SonicError err = SerializeValue<serializeFlags>(&*(begin + i), wb);
        if (err != kErrorNone) return err;

        // Add comma if not last
        if (i < count - 1) {
          wb.Grow(1);
          wb.PushUnsafe<char>(',');
        }
      }
    }

    wb.Grow(1);
    wb.PushUnsafe<char>(']');
  } else {
    // Single value
    return SerializeValue<serializeFlags>(node, wb);
  }

  return kErrorNone;
}

// Helper to write indentation
sonic_force_inline void WriteIndent(WriteBuffer& wb, size_t depth) {
  constexpr size_t kIndentSize = 2;  // 2 spaces per level
  size_t spaces = depth * kIndentSize;
  wb.Grow(spaces);
  for (size_t i = 0; i < spaces; ++i) {
    wb.PushUnsafe<char>(' ');
  }
}

// Helper to serialize a single value with pretty printing
template <unsigned serializeFlags, typename NodeType>
sonic_force_inline SonicError SerializePrettyValue(const NodeType* node,
                                                   WriteBuffer& wb,
                                                   size_t depth) {
  constexpr size_t kNumberSize = 33;
  ssize_t rn = 0;
  TypeFlag type = node->GetType();

  if (node->IsString()) {
    size_t str_len = node->Size();
    long inc_len = str_len * 6 + 32 + 3;
    wb.Grow(inc_len);
    const char* str_ptr = node->GetStringView().data();
    rn = internal::Quote(str_ptr, str_len, wb.End<char>()) - wb.End<char>();
    wb.PushSizeUnsafe<char>(rn);
  } else if (node->IsNumber()) {
    wb.Grow(kNumberSize);
    if (type == kSint) {
      rn = internal::I64toa(wb.End<char>(), node->GetInt64()) - wb.End<char>();
    } else if (type == kUint) {
      rn = internal::U64toa(wb.End<char>(), node->GetUint64()) - wb.End<char>();
    } else {
      rn = internal::F64toa(wb.End<char>(), node->GetDouble());
      if (rn <= 0) return kSerErrorInfinity;
    }
    sonic_assert(rn > 0 && rn <= 32);
    wb.PushSizeUnsafe<char>(rn);
  } else if (type == kTrue || type == kFalse) {
    if (type == kFalse) {
      wb.Grow(5);
      wb.PushUnsafe("false", 5);
    } else {
      wb.Grow(4);
      wb.PushUnsafe("true", 4);
    }
  } else if (type == kNull) {
    wb.Grow(4);
    wb.PushUnsafe("null", 4);
  } else if (node->IsObject() || node->IsArray()) {
    return SerializePrettyImpl<serializeFlags>(node, wb, depth);
  } else if (node->IsRaw()) {
    size_t str_len = node->Size();
    wb.Grow(str_len);
    wb.PushUnsafe(node->GetRaw().data(), str_len);
  } else {
    return kSerErrorUnsupportedType;
  }
  return kErrorNone;
}

// Recursive implementation for pretty serialization
template <unsigned serializeFlags, typename NodeType>
SonicError SerializePrettyImpl(const NodeType* node, WriteBuffer& wb,
                               size_t depth) {
  constexpr bool sortKeys = (serializeFlags & kSerializeSortKeys) != 0;

  if (node->IsObject()) {
    size_t count = node->Size();
    if (count == 0) {
      wb.Grow(2);
      wb.PushUnsafe("{}", 2);
      return kErrorNone;
    }

    wb.Grow(2);
    wb.PushUnsafe<char>('{');
    wb.PushUnsafe<char>('\n');

    auto begin = node->CMemberBegin();

    if (sortKeys) {
      // Collect and sort members by key
      std::vector<decltype(begin)> members(count);
      for (size_t i = 0; i < count; ++i) {
        members[i] = begin + i;
      }
      std::sort(members.begin(), members.end(),
                [](decltype(begin) a, decltype(begin) b) {
                  return a->name.GetStringView() < b->name.GetStringView();
                });

      for (size_t i = 0; i < count; ++i) {
        const auto& member = *members[i];
        if (!member.name.IsString()) {
          return kSerErrorInvalidObjKey;
        }

        WriteIndent(wb, depth + 1);

        // Serialize key
        size_t str_len = member.name.Size();
        long inc_len = str_len * 6 + 32 + 4;
        wb.Grow(inc_len);
        const char* str_ptr = member.name.GetStringView().data();
        ssize_t rn =
            internal::Quote(str_ptr, str_len, wb.End<char>()) - wb.End<char>();
        wb.PushSizeUnsafe<char>(rn);
        wb.PushUnsafe(": ", 2);

        // Serialize value
        SonicError err =
            SerializePrettyValue<serializeFlags>(&member.value, wb, depth + 1);
        if (err != kErrorNone) return err;

        if (i < count - 1) {
          wb.Grow(2);
          wb.PushUnsafe<char>(',');
          wb.PushUnsafe<char>('\n');
        } else {
          wb.Grow(1);
          wb.PushUnsafe<char>('\n');
        }
      }
    } else {
      for (size_t i = 0; i < count; ++i) {
        const auto& member = *(begin + i);
        if (!member.name.IsString()) {
          return kSerErrorInvalidObjKey;
        }

        WriteIndent(wb, depth + 1);

        // Serialize key
        size_t str_len = member.name.Size();
        long inc_len = str_len * 6 + 32 + 4;
        wb.Grow(inc_len);
        const char* str_ptr = member.name.GetStringView().data();
        ssize_t rn =
            internal::Quote(str_ptr, str_len, wb.End<char>()) - wb.End<char>();
        wb.PushSizeUnsafe<char>(rn);
        wb.PushUnsafe(": ", 2);

        // Serialize value
        SonicError err =
            SerializePrettyValue<serializeFlags>(&member.value, wb, depth + 1);
        if (err != kErrorNone) return err;

        if (i < count - 1) {
          wb.Grow(2);
          wb.PushUnsafe<char>(',');
          wb.PushUnsafe<char>('\n');
        } else {
          wb.Grow(1);
          wb.PushUnsafe<char>('\n');
        }
      }
    }

    WriteIndent(wb, depth);
    wb.Grow(1);
    wb.PushUnsafe<char>('}');
  } else if (node->IsArray()) {
    size_t count = node->Size();
    if (count == 0) {
      wb.Grow(2);
      wb.PushUnsafe("[]", 2);
      return kErrorNone;
    }

    wb.Grow(2);
    wb.PushUnsafe<char>('[');
    wb.PushUnsafe<char>('\n');

    auto begin = node->CBegin();
    for (size_t i = 0; i < count; ++i) {
      WriteIndent(wb, depth + 1);

      SonicError err =
          SerializePrettyValue<serializeFlags>(&*(begin + i), wb, depth + 1);
      if (err != kErrorNone) return err;

      if (i < count - 1) {
        wb.Grow(2);
        wb.PushUnsafe<char>(',');
        wb.PushUnsafe<char>('\n');
      } else {
        wb.Grow(1);
        wb.PushUnsafe<char>('\n');
      }
    }

    WriteIndent(wb, depth);
    wb.Grow(1);
    wb.PushUnsafe<char>(']');
  } else {
    return SerializePrettyValue<serializeFlags>(node, wb, depth);
  }

  return kErrorNone;
}

template <unsigned serializeFlags, typename NodeType>
sonic_force_inline SonicError SerializeImpl(const NodeType* node,
                                            WriteBuffer& wb) {
  // Use pretty serialization path when kSerializePretty is set
  constexpr bool prettyPrint = (serializeFlags & kSerializePretty) != 0;
  if (prettyPrint) {
    wb.Clear();
    constexpr size_t kExpectPrettyRatio = 24;  // More space for indentation
    size_t node_nums = node->IsContainer() ? node->Size() : 1;
    size_t estimate = node_nums * kExpectPrettyRatio + 64;
    wb.Reserve(estimate);
    return SerializePrettyImpl<serializeFlags>(node, wb, 0);
  }

  // Use sorted serialization path when kSerializeSortKeys is set
  constexpr bool sortKeys = (serializeFlags & kSerializeSortKeys) != 0;
  if (sortKeys) {
    wb.Clear();
    constexpr size_t kExpectMinifyRatio = 18;
    size_t node_nums = node->IsContainer() ? node->Size() : 1;
    size_t estimate = node_nums * kExpectMinifyRatio + 64;
    wb.Reserve(estimate);
    return SerializeSortedImpl<serializeFlags>(node, wb);
  }
  struct ParentCtx {
    uint64_t len;
    const NodeType* ptr;
  };

  /* preallocate buffer */
  constexpr size_t kExpectMinifyRatio = 18;
  constexpr size_t kNumberSize = 33;

  size_t node_nums = node->IsContainer() ? node->Size() : 1;
  size_t estimate = node_nums * kExpectMinifyRatio + 64;
  bool is_obj = node->IsObject();
  bool is_key, is_obj_nxt;
  uint32_t member_cnt = 0;
  uint32_t val_cnt, val_cnt_nxt;
  size_t str_len;
  long inc_len;
  const char* str_ptr;
  ssize_t rn = 0;
  internal::Stack stk;
  ParentCtx* parent;

  wb.Clear();
  wb.Reserve(estimate);

  bool is_single = (!node->IsContainer()) || node->Empty();
  if (sonic_unlikely(is_single)) {
    val_cnt = 1;
    goto val_begin;
  }
  val_cnt = node->Size() << is_obj;
  member_cnt = node->Size();
  wb.PushUnsafe<char>('[' | (uint8_t)(is_obj) << 5);
  node = is_obj ? node->getObjChildrenFirstUnsafe()
                : node->getArrChildrenFirstUnsafe();
val_begin:
  switch (node->getBasicType()) {
    case kString: {
      is_key = ((size_t)(is_obj) & (~val_cnt));
      str_len = node->Size();
      inc_len = str_len * 6 + 32 + 3;
      wb.Grow(inc_len);
      str_ptr = node->GetStringView().data();
      rn = internal::Quote(str_ptr, str_len, wb.End<char>()) - wb.End<char>();
      wb.PushSizeUnsafe<char>(rn);
      wb.PushUnsafe<char>(is_key ? ':' : ',');
      member_cnt -= is_key;
      break;
    }

    case kNumber: {
      wb.Grow(kNumberSize);
      switch (node->GetType()) {
        case kSint:
          rn = internal::I64toa(wb.End<char>(), node->GetInt64()) -
               wb.End<char>();
          break;
        case kUint:
          rn = internal::U64toa(wb.End<char>(), node->GetUint64()) -
               wb.End<char>();
          break;
        case kReal: {
          rn = internal::F64toa(wb.End<char>(), node->GetDouble());
          if (rn <= 0) goto inf_err;
          break;
          default:
            break;
        }
      }
      sonic_assert(rn > 0 && rn <= 32);
      wb.PushSizeUnsafe<char>(rn);
      wb.PushUnsafe<char>(',');
      break;
    }
    case kBool: {
      wb.Push5_8(node->IsFalse() ? "false,  " : "true,   ",
                 5 + node->IsFalse());
      break;
    }
    case kNull: {
      wb.Push5_8("null,   ", 5);
      break;
    }
    case kObject:
    case kArray: {
      wb.Grow(3);
      is_obj_nxt = node->IsObject();
      val_cnt_nxt = node->Size();
      if (sonic_unlikely(val_cnt_nxt == 0)) {
        wb.PushUnsafe<char>('[' | (uint8_t)(is_obj_nxt) << 5);
        wb.PushUnsafe<char>(']' | (uint8_t)(is_obj_nxt) << 5);
        wb.PushUnsafe<char>(',');
        break;
      } else {
        // check the serialized member count
        // member_cnt is remained member counts, val_cnt is remained value
        // counts. If the object key is string type, "member_cnt * 2 + 1 =
        // val_cnt" is always true
        if (sonic_unlikely(is_obj && ((member_cnt << 1) + 1 != val_cnt))) {
          goto key_err;
        }
        stk.Push(ParentCtx{val_cnt << 1 | is_obj, node});
        val_cnt = val_cnt_nxt << is_obj_nxt;
        member_cnt = val_cnt_nxt;
        is_obj = is_obj_nxt;
        wb.PushUnsafe<char>('[' | (uint8_t)(is_obj) << 5);
        node = is_obj ? node->getObjChildrenFirstUnsafe()
                      : node->getArrChildrenFirstUnsafe();
        goto val_begin;
      }
      break;
    }
    case kRaw: {
      str_len = node->Size();
      wb.Grow(str_len + 1);
      wb.PushUnsafe(node->GetRaw().data(), str_len);
      wb.PushUnsafe<char>(',');
      break;
    }
    default:
      goto type_err;
  }
  val_cnt--;
  if (sonic_likely(val_cnt != 0)) {
    node = node->next();
    goto val_begin;
  }
scope_end:
  wb.Pop<char>(1);
  // check the serialized member count
  if (sonic_unlikely((member_cnt && is_obj) != 0)) {
    goto key_err;
  }
  wb.Grow(2);
  wb.PushUnsafe<char>(']' | (uint8_t)(is_obj) << 5);
  wb.PushUnsafe<char>(',');
  if (sonic_unlikely(stk.Size() == 0)) goto doc_end;
  parent = stk.Top<ParentCtx>();
  val_cnt = parent->len >> 1;
  is_obj = parent->len & 1;
  member_cnt = (val_cnt - 1) >> 1;
  val_cnt--;
  node = parent->ptr->next();
  stk.Pop<ParentCtx>(1);
  if (sonic_likely(val_cnt > 0)) goto val_begin;
  goto scope_end;

doc_end:
  wb.Pop<char>(1 + is_single);
  return kErrorNone;

type_err:
  return kSerErrorUnsupportedType;
inf_err:
  return kSerErrorInfinity;
key_err:
  return kSerErrorInvalidObjKey;
}

}  // namespace internal
}  // namespace sonic_json
