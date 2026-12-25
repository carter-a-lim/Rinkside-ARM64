"""Guard the replay callback and command readers on Apple Silicon."""

import argparse
from pathlib import Path

import gmc32_gen

FUNC = 0x8361D068


def read_function(folder, address):
    # The Metal recompiler can move the function between translation units.
    marker = f"DEFINE_REX_FUNC(sub_{address:08X}) {{".encode()
    for path in sorted(folder.glob("nhllegacy_recomp.*.cpp")):
        data = path.read_bytes()
        offset = data.find(marker)
        if offset >= 0:
            lines = gmc32_gen.function_lines(path, data.count(b"\n", 0, offset))
            break
    else:
        raise SystemExit(f"Missing sub_{address:08X}")

    return gmc32_gen.split_insns(address, lines)


COMMAND_HELPER = '''
// A corrupt stream can advance onto an unreadable page, either at a
// word boundary or mid-word. Copy the first word on each guest page and
// every split word through the kernel. A failed copy cannot deliver SIGBUS.
// Never reuse a page check across visitors or threads.
static bool ReadCommandWord(const void* source, uint32_t& word) {
    uint32_t raw = 0;
#if REX_PLATFORM_IOS
    // mach/mach_vm.h is unsupported in the iOS SDK; vm_map.h has vm_read_overwrite.
    vm_size_t copied = 0;
    if (vm_read_overwrite(mach_task_self(), reinterpret_cast<vm_address_t>(source),
                          sizeof(raw), reinterpret_cast<vm_address_t>(&raw),
                          &copied) != KERN_SUCCESS || copied != sizeof(raw))
        return false;
#else
    mach_vm_size_t copied = 0;
    if (mach_vm_read_overwrite(mach_task_self(), reinterpret_cast<mach_vm_address_t>(source),
                               sizeof(raw), reinterpret_cast<mach_vm_address_t>(&raw),
                               &copied) != KERN_SUCCESS || copied != sizeof(raw))
        return false;
#endif
    word = __builtin_bswap32(raw);
    return true;
}

'''


def command_reader(folder, function, cursor_at, load_at, dispatch, epilogue):
    groups = read_function(folder, function)
    instructions = dict(groups)
    expected = {
        cursor_at: "lwz r11,36(r31)",
        load_at - 8: "addi r10,r11,4",
        load_at - 4: "stw r10,36(r31)",
        load_at: "lwz r4,0(r11)",
        load_at + 4: f"bl 0x{dispatch:08x}",
        epilogue: "addi r1,r1,112",
    }
    for address, asm in expected.items():
        if address not in instructions or instructions[address][0].strip() != "// " + asm:
            raise SystemExit(f"Expected {asm} at {address:08X}, review Mac command reader")
    load = instructions[load_at]
    if load[-1].strip() != "ctx.r4.u64 = REX_LOAD_U32(ctx.r11.u32 + 0);":
        raise SystemExit(f"Unexpected command read at {load_at:08X}")
    load[-1] = f'''    if ((ctx.r11.u32 >> 12) != readable_page || (ctx.r11.u32 & 0xFFFu) > 0xFFCu) {{
        uint32_t word;
        if (!ReadCommandWord(REX_RAW_ADDR(ctx.r11.u32), word)) {{
            static std::atomic<unsigned> count{{0}};
            if (count.fetch_add(1, std::memory_order_relaxed) < 4)
                REXLOG_WARN("[macOS] Stopped unreadable command stream at {load_at:08X} (cursor {{:08X}})", ctx.r11.u32);
            goto loc_{epilogue:08X};
        }}
        readable_page = ctx.r11.u32 >> 12;
        ctx.r4.u64 = word;
    }} else {{
        ctx.r4.u64 = REX_LOAD_U32(ctx.r11.u32);
    }}'''
    header = f'''extern "C" REX_FUNC(sub_{function:08X}) {{
    uint32_t readable_page = UINT32_MAX;'''
    return "\n".join([header, *(line for _, group in groups for line in group), "}", ""])


def generate(folder):
    groups = read_function(folder, FUNC)
    instructions = dict(groups)
    expected = {
        0x8361D4F8: "beq 0x8361d514",
        0x8361D4FC: "lwz r11,0(r23)",
        0x8361D500: "mr r3,r23",
        0x8361D504: "lwz r4,16(r30)",
        0x8361D508: "lwz r11,28(r11)",
        0x8361D50C: "mtctr r11",
        0x8361D510: "bctrl",
    }
    for address, asm in expected.items():
        if address not in instructions or instructions[address][0].strip() != "// " + asm:
            raise SystemExit(f"Expected {asm} at {address:08X}, review Mac replay guard")
    dispatch = instructions[0x8361D510]
    if dispatch[-1].strip() != "REX_CALL_INDIRECT_FUNC(ctx.ctr.u32);":
        raise SystemExit("Unexpected replay call at 8361D510")

    # r23 was captured before the scene draw. The match flag is checked again
    # after the draw, but the saved service need not still be the current one.
    instructions[0x8361D4FC].insert(0, '''\tif (!ctx.r23.u32 || ctx.r23.u32 != REX_LOAD_U32(0x83B6DDE8)) {
        MissingReplayUpdate(ctx.r23.u32, "service");
        goto loc_8361D514;
    }''')
    instructions[0x8361D508].insert(0, '''\tif (!ctx.r11.u32) {
        MissingReplayUpdate(ctx.r23.u32, "vtable");
        goto loc_8361D514;
    }''')
    # Test the actual loaded target, not a second read of the slot.
    dispatch.insert(-1, '''\tif (!ctx.ctr.u32) {
        MissingReplayUpdate(ctx.r23.u32, "slot +28");
        goto loc_8361D514;
    }''')
    header = '''// Generated by tools/codegen/macos_replay_gen.py
#include <atomic>
#include <mach/mach.h>
#include <rex/platform.h>
#if REX_PLATFORM_IOS
// mach/mach_vm.h is unsupported in the iOS SDK; vm_map.h has vm_read_overwrite.
#include <mach/vm_map.h>
#else
#include <mach/mach_vm.h>
#endif
#include <rex/logging.h>
#include "generated/default/nhllegacy_init.h"

static void MissingReplayUpdate(uint32_t service, const char* reason) {
    static std::atomic<unsigned> count{0};
    if (count.fetch_add(1, std::memory_order_relaxed) < 4)
        REXLOG_WARN("[macOS] Skipped unavailable replay update at 8361D510 ({} on {:08X})", reason, service);
}

extern "C" REX_FUNC(sub_8361D068) {'''
    return "\n".join([header, *(line for _, group in groups for line in group), "}", ""])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--generated", type=Path, default=Path(__file__).resolve().parents[2] / "generated/default")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    folder = args.generated
    args.out.write_text(
        generate(folder) + COMMAND_HELPER
        + command_reader(folder, 0x83235158, 0x832351D4, 0x832351E8, 0x83230540, 0x8323521C)
        + command_reader(folder, 0x8323E188, 0x8323E1D0, 0x8323E1E0, 0x8323ABD8, 0x8323E214),
        encoding="utf-8",
    )
