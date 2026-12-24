// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// slots.h -- calls through a COM object's vtable by the slot's number, for
// the private interfaces of XAML, EdgeHTML and DirectComposition that have no
// header.

#pragma once

#include <windows.h>
#include <unknwn.h>

// The arguments go as they are given: a GUID or a structure the slot takes by
// reference is passed as a pointer.
template <typename... A>
HRESULT CallSlot(void* object, int slot, A... args) {
  using Fn = HRESULT(STDMETHODCALLTYPE*)(void*, A...);
  Fn fn = (*reinterpret_cast<Fn**>(object))[slot];
  return fn(object, args...);
}
