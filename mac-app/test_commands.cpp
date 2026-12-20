// Engine commands for the macOS build only; the iOS app does not contain them.
//
// "cmd <text>" in the input script (input_script.cpp) queues a command here, which the game's main
// thread runs at the start of its next frame:
//
//   lua <code>             run Lua in the game's script state; the first result or the error is printed
//   luafile <path>         the same with a file of this Mac
//   peek <hex> [words]     print guest memory
//   poke <hex> <hex>       store a word
//   stall <seconds>        hold the main loop
//
// Addresses belong to default.xex 0.0.0.2 (title 464F0800, media 53E88EFA).

#include "payday2_pch.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

REX_EXTERN(sub_8263B258);  // lua_pushlstring(L, text, length)
REX_EXTERN(sub_8264C180);  // lua_pushcclosure(L, function, upvalues)
REX_EXTERN(sub_826406C8);  // lua_pcall(L, arguments, results, handler)
REX_EXTERN(sub_82637BA0);  // lua_tolstring(L, index, length)
REX_EXTERN(sub_8262DB38);  // lua_settop(L, index)
REX_EXTERN(sub_8262DB20);  // lua_gettop(L)

namespace {
std::mutex g_lock;
std::vector<std::string> g_commands;
constexpr uint32_t kLoadString = 0x82653EF8;  // the script function loadstring

uint32_t Call(PPCFunc* function, PPCContext& ctx, uint8_t* base, uint32_t a, uint32_t b = 0, uint32_t c = 0,
              uint32_t d = 0) {
  ctx.r3.u64 = a;
  ctx.r4.s64 = int32_t(b);
  ctx.r5.s64 = int32_t(c);
  ctx.r6.s64 = int32_t(d);
  function(ctx, base);
  return ctx.r3.u32;
}

void RunLua(PPCContext& ctx, uint8_t* base, uint32_t state, const std::string& code) {
  if (code.size() > 0x6000) {
    std::fprintf(stderr, "lua: too long\n");
    return;
  }
  const PPCContext saved = ctx;
  const uint32_t text = (ctx.r1.u32 - 0x7000) & ~15u;
  ctx.r1.u64 = text - 0x200;
  REX_STORE_U32(ctx.r1.u32, saved.r1.u32);
  for (size_t i = 0; i <= code.size(); ++i) REX_STORE_U8(text + uint32_t(i), uint8_t(code.c_str()[i]));
  const uint32_t top = Call(sub_8262DB20, ctx, base, state);
  const auto print = [&](const char* what) {
    const uint32_t result = Call(sub_82637BA0, ctx, base, state, uint32_t(-1), 0);
    std::string line;
    for (uint32_t at = result; at && line.size() < 6000; ++at) {
      const char c = char(REX_LOAD_U8(at));
      if (!c) break;
      line += c;
    }
    std::fprintf(stderr, "lua %s: %s\n", what, result ? line.c_str() : "(no text)");
  };
  Call(sub_8264C180, ctx, base, state, kLoadString, 0);
  Call(sub_8263B258, ctx, base, state, text, uint32_t(code.size()));
  if (Call(sub_826406C8, ctx, base, state, 1, 1, 0) != 0) {
    print("cannot load");
  } else if (Call(sub_826406C8, ctx, base, state, 0, 1, 0) != 0) {
    print("error");
  } else {
    print("result");
  }
  Call(sub_8262DB38, ctx, base, state, top);
  ctx = saved;
}

void Run(PPCContext& ctx, uint8_t* base, uint32_t state, const std::string& text) {
  std::istringstream words(text);
  std::string name;
  words >> name;
  if (name == "lua") {
    std::string code;
    std::getline(words >> std::ws, code);
    RunLua(ctx, base, state, code);
  } else if (name == "luafile") {
    std::string path;
    std::getline(words >> std::ws, path);
    std::ifstream file(path);
    RunLua(ctx, base, state, std::string(std::istreambuf_iterator<char>(file), {}));
  } else if (name == "peek") {
    uint32_t at = 0, count = 4;
    words >> std::hex >> at >> std::dec >> count;
    std::fprintf(stderr, "peek %08X:", at);
    for (uint32_t i = 0; i < count; ++i) std::fprintf(stderr, " %08X", REX_LOAD_U32(at + 4 * i));
    std::fprintf(stderr, "\n");
  } else if (name == "poke") {
    uint32_t at = 0, value = 0;
    words >> std::hex >> at >> value;
    REX_STORE_U32(at, value);
  } else if (name == "stall") {
    unsigned seconds = 0;
    words >> seconds;
    sleep(seconds);
  }
}
}  // namespace

void RunEngineCommand(const std::string& text) {
  std::lock_guard lock(g_lock);
  g_commands.push_back(text);
}

// One pass of the game's main loop; the application object holds the script state at *(+444).
REX_EXTERN(__imp__sub_8249EF10);
REX_HOOK_RAW(sub_8249EF10) {
  std::vector<std::string> commands;
  {
    std::lock_guard lock(g_lock);
    commands.swap(g_commands);
  }
  if (!commands.empty()) {
    const uint32_t holder = REX_LOAD_U32(ctx.r3.u32 + 444);
    const uint32_t state = holder ? REX_LOAD_U32(holder) : 0;
    for (const std::string& command : commands) {
      if (state) Run(ctx, base, state, command);
    }
  }
  __imp__sub_8249EF10(ctx, base);
}
