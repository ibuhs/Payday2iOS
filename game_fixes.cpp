// PAYDAY 2: game-specific host code.
//
// Every address belongs to the default.xex pinned in disc-manifest.json.

#include "payday2_pch.h"

#include <sched.h>
#include <time.h>

#include <bit>
#include <chrono>
#include <csetjmp>
#include <mutex>
#include <string>
#include <unordered_set>

#include <rex/logging/log_category.h>

// The XDK Direct3D library waits for the GPU (ring buffer space, fences) in loops that call
// sub_82691B78 with a wait record (+0 device, +8 last fence seen, +12 tick count at that time). It
// pauses with 32 db16cyc instructions, checks for a GPU hang, and returns 1 to keep waiting. The pause
// translates to nothing, so a waiting thread would spin a whole core. A check that says "keep waiting"
// yields during the first millisecond of a wait, so short waits end as soon as the GPU catches up, and
// sleeps 0.1 ms at a time after that. Checks of one wait follow each other at once, so a pause of more
// than 2 ms since the last one starts a new wait.
REX_EXTERN(__imp__sub_82691B78);
REX_HOOK_RAW(sub_82691B78) {
  using Clock = std::chrono::steady_clock;
  thread_local u32 wait_record = 0;
  thread_local Clock::time_point wait_started, last_check;
  const u32 record = ctx.r3.u32;
  __imp__sub_82691B78(ctx, base);
  if (ctx.r3.u32 == 0) {
    return;
  }
  const auto now = Clock::now();
  if (record != wait_record || now - last_check > std::chrono::milliseconds(2)) {
    wait_record = record;
    wait_started = now;
  }
  if (now - wait_started < std::chrono::milliseconds(1)) {
    sched_yield();
  } else {
    const timespec pause = {0, 100000};
    nanosleep(&pause, nullptr);
  }
  last_check = Clock::now();
}

// The game's Lua is compiled as C++: lua_pcall and lua_resume run their function inside a C++ try block
// (luaD_rawrunprotected, sub_8262F560), and luaD_throw throws a lua_longjmp*. The runtime has no C++
// exceptions and stops on the throw, so a script error that the game means to catch would end it. Here
// the protected call is made on the host with setjmp, and the throw (sub_82B8CEC0, _CxxThrowException)
// returns to it. The record Lua keeps on the stack (+0 previous, +8 status) and L->errorJmp (L + 92)
// stay as the original has them.
namespace {
constexpr u32 kLuaThrowInfo = 0x82156CA4;  // throw information of lua_longjmp*

struct ProtectedCall {
  std::jmp_buf jump;
  u32 record;
  ProtectedCall* previous;
};
thread_local ProtectedCall* t_protected = nullptr;
}  // namespace

REX_HOOK_RAW(sub_8262F560) {
  const PPCContext saved = ctx;
  const u32 state = ctx.r3.u32;
  const u32 function = ctx.r4.u32;
  const u32 frame = ctx.r1.u32 - 128;
  const u32 record = frame + 80;
  const u32 previous = REX_LOAD_U32(state + 92);
  REX_STORE_U32(frame, ctx.r1.u32);
  REX_STORE_U32(record, previous);
  REX_STORE_U32(record + 8, 0);
  REX_STORE_U32(state + 92, record);
  ProtectedCall call;
  call.record = record;
  call.previous = t_protected;
  t_protected = &call;
  if (setjmp(call.jump) == 0) {
    ctx.r1.u64 = frame;
    ctx.r4.u64 = ctx.r5.u64;
    ctx.ctr.u64 = function;
    rex::ppc::ResolveFunction(function)(ctx, base);
  } else if (REX_LOAD_U32(record + 8) == 0) {
    REX_STORE_U32(record + 8, ~u32{0});  // catch (...) of some other exception
  }
  t_protected = call.previous;
  REX_STORE_U32(state + 92, previous);
  ctx = saved;
  ctx.r3.s64 = i32(REX_LOAD_U32(record + 8));
}

// The engine's panic handler for a script error outside any protected call: it throws, which ends the
// game on a console too. The log gets the script's message first.
REX_EXTERN(sub_82637BA0);  // lua_tolstring(L, index, length)
REX_EXTERN(__imp__sub_825EEB50);
REX_HOOK_RAW(sub_825EEB50) {
  const PPCContext saved = ctx;
  ctx.r4.s64 = -1;
  ctx.r5.u64 = 0;
  sub_82637BA0(ctx, base);
  std::string message;
  for (u32 at = ctx.r3.u32; at != 0 && message.size() < 2000; ++at) {
    const char c = char(REX_LOAD_U8(at));
    if (c == 0) {
      break;
    }
    message += c;
  }
  ctx = saved;
  REXLOG_ERROR("Script error: {}", message);
  __imp__sub_825EEB50(ctx, base);
}

REX_EXTERN(__imp__sub_82B8CEC0);
REX_HOOK_RAW(sub_82B8CEC0) {
  const u32 info = ctx.r4.u32;
  if (info == kLuaThrowInfo) {
    const u32 record = REX_LOAD_U32(ctx.r3.u32);
    ProtectedCall* call = t_protected;
    while (call && call->record != record) {
      call = call->previous;
    }
    if (call) {
      std::longjmp(call->jump, 1);
    }
  }
  REXLOG_ERROR("C++ exception: object {:08X}, throw information {:08X}, from {:08X}, {} protected Lua call",
               ctx.r3.u32, info, u32(ctx.lr), t_protected ? "inside a" : "no");
  if (t_protected) {
    std::longjmp(t_protected->jump, 1);
  }
  __imp__sub_82B8CEC0(ctx, base);
}

namespace payday2 {
void ResetGameFixes();
void SetFrameRate(int fps);
}

// Thread names. The game names threads from outside (sub_82BFFC08, the SetThreadName exception
// through RaiseException, sub_8288C0D8). In the runtime a new thread stores its own first name before
// it enters guest code; when both happen at the same moment, the same string is freed twice and the
// app aborts (seen in other ports). Names only serve debuggers, so one that arrives before the thread
// has reached its XAPI entry (sub_82898F30) is dropped. Thread numbers are not used twice in one start.
namespace {
std::mutex g_thread_lock;
std::unordered_set<u32> g_started_threads;
}  // namespace

REX_EXTERN(__imp__sub_82898F30);
REX_HOOK_RAW(sub_82898F30) {
  const u32 thread = REX_LOAD_U32(ctx.r13.u32 + 256);
  {
    std::lock_guard guard(g_thread_lock);
    g_started_threads.insert(REX_LOAD_U32(thread + 332));
  }
  __imp__sub_82898F30(ctx, base);
}

REX_EXTERN(__imp__sub_8288C0D8);
REX_HOOK_RAW(sub_8288C0D8) {
  constexpr u32 kSetThreadName = 0x406D1388;
  if (ctx.r3.u32 == kSetThreadName && ctx.r5.u32 == 4 && ctx.r6.u32 != 0 &&
      REX_LOAD_U32(ctx.r6.u32) == 0x1000) {
    const u32 target = REX_LOAD_U32(ctx.r6.u32 + 8);
    if (target != ~u32{0}) {
      std::lock_guard guard(g_thread_lock);
      if (!g_started_threads.contains(target)) {
        return;
      }
    }
  }
  __imp__sub_8288C0D8(ctx, base);
}

// The frame rate. The game asks its engine for a cap of 130 FPS (Application:cap_framerate in its
// scripts, sub_824951E8, the value at +768 of its object), which on a console its GPU never reached.
// Here it would run that fast and heat the phone, so the cap is the Frame Rate setting: 60 FPS, or 30,
// the console's rate. The game's speed does not depend on it. PAYDAY2_FRAME_RATE in the environment
// sets it on the Mac; 0 leaves the game's own cap.
namespace {
std::mutex g_cap_lock;
int g_frame_rate = 60;
u8* g_cap_base = nullptr;
u32 g_cap_object = 0;
double g_cap_asked = 0;

void StoreCap() {  // with g_cap_lock held
  u8* base = g_cap_base;
  if (base == nullptr || g_cap_object == 0) {
    return;
  }
  const bool lower = g_frame_rate > 0 && (g_cap_asked <= 0 || g_cap_asked > g_frame_rate);
  const float cap = lower ? float(g_frame_rate) : float(g_cap_asked);
  REX_STORE_U32(g_cap_object + 768, std::bit_cast<u32>(cap));
  REXLOG_INFO("Frame rate: the game asked for {}, capped at {}", g_cap_asked, cap);
}
}  // namespace

void payday2::SetFrameRate(int fps) {
  std::lock_guard guard(g_cap_lock);
  g_frame_rate = fps;
  StoreCap();
}

REX_HOOK_RAW(sub_824951E8) {
  std::lock_guard guard(g_cap_lock);
  g_cap_base = base;
  g_cap_object = ctx.r3.u32;
  g_cap_asked = ctx.f1.f64;
  StoreCap();
}

// Thread numbers begin again when the game is started a second time in one process (Xenith).
void payday2::ResetGameFixes() {
  {
    std::lock_guard guard(g_thread_lock);
    g_started_threads.clear();
  }
  std::lock_guard guard(g_cap_lock);
  g_cap_base = nullptr;
  g_cap_object = 0;
}
