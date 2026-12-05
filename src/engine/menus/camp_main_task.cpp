/**
 * @file    engine/menus/camp_main_task.cpp
 * @copyright Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *            All rights reserved.
 * @license   BSD 3-Clause License
 */
#include "engine/menus/camp_main_task.h"

#include <cstddef>

#include "core/guest_global.h"
#include "core/memory_helpers.h"

namespace bd::engine {

namespace addr {
REX_GUEST_GLOBAL(be_u32, kCampMainTask, 0x82DC9A34);
} // namespace addr

namespace {

constexpr size_t kTopMenuSlot = 2;

struct CampMainTask_t {
  /* 0x0000 */ u8 _pad0000[0x6C];
  // The camp's state (camp_jump.h: 1 the top menu, a page's entry id for its page), which
  // bdCampMainTaskSetState (0x822D9210) sets.
  /* 0x006C */ be_u32 state;
  /* 0x0070 */ u8 _pad0070[0x78 - 0x70];
  /* 0x0078 */ be_u32 layouts[CampMainTask::kLayoutCount];
  // The top menu's list, which the camp's update (0x822D8238) asks for a confirm and for the
  // entry id of the row confirmed.
  /* 0x00B8 */ be_u32 topList;
  /* 0x00BC */ u8 _pad00BC[0x16AC - 0x00BC];
  /* 0x16AC */ be_u32 ftrTask;
};
static_assert(offsetof(CampMainTask_t, state) == 0x6C);
static_assert(offsetof(CampMainTask_t, layouts) == 0x78);
static_assert(offsetof(CampMainTask_t, topList) == 0xB8);
static_assert(offsetof(CampMainTask_t, ftrTask) == 0x16AC);

struct CampFtrTask_t {
  /* 0x0000 */ u8 _pad0000[0x78];
  /* 0x0078 */ be_u32 layout;
};
static_assert(offsetof(CampFtrTask_t, layout) == 0x78);

} // namespace

D2AnimeTask CampFtrTask::Layout() const {
  const auto *self = Self<CampFtrTask_t>();
  return D2AnimeTask(self ? static_cast<u32>(self->layout) : 0);
}

u32 CampMainTask::State() const {
  const auto *self = Self<CampMainTask_t>();
  return self ? static_cast<u32>(self->state) : 0;
}

CampMainTask CampMainTask::Get() {
  return CampMainTask(mem::global_load(addr::kCampMainTask));
}

D2AnimeTask CampMainTask::Layout(size_t i) const {
  const auto *self = Self<CampMainTask_t>();
  if (!self || i >= kLayoutCount)
    return D2AnimeTask();
  return D2AnimeTask(static_cast<u32>(self->layouts[i]));
}

D2AnimeTask CampMainTask::TopMenu() const { return Layout(kTopMenuSlot); }

AnimeMenu CampMainTask::TopList() const {
  const auto *self = Self<CampMainTask_t>();
  return AnimeMenu(self ? static_cast<u32>(self->topList) : 0);
}

CampFtrTask CampMainTask::Ftr() const {
  const auto *self = Self<CampMainTask_t>();
  return CampFtrTask(self ? static_cast<u32>(self->ftrTask) : 0);
}

} // namespace bd::engine
