"""Crash guards that need one instruction inside a game function changed (tools/codegen/guard_patch_gen.py).

A guard that only wraps a function can check its arguments; a null loaded halfway through (after a guest call that
must run exactly once) needs the function's own code with a check at that instruction. tools/codegen/guard_patch_gen.py
copies each function listed here out of generated/default/*.cpp, applies the change and emits it as
guarded_sub_X in shared/runtime/guard_patched.gen.cpp. shared/runtime/guard_patches.cpp owns the REX_FUNC(sub_X) (or the existing hook
calls guarded_sub_X in place of __imp__sub_X) and turns the copies off with NHL_GUARD_PATCHES=0.

Each change checks the instruction it replaces, so another game build or recompiler output stops the script.
The C++ may use nhl_guard_alloc_ok(base, allocator, fn): the allocator's vtable is in .rdata and fn is code;
nhl_guard_hit(site, value, lr): logs (8 times per site) and returns true; and nhl_guard_test(site):
true once when NHL_TEST_GUARD_SITE=<site>[:<n>] (rig) asks for the n-th pass. Sites are numbered below.

Reports and reasons: documentation/investigations/2026-12-04/index.md.
"""
from collections import namedtuple

Change = namedtuple("Change", "addr asm kind old new why")


def replace(addr, asm, code, why=""):
    return Change(addr, asm, "replace", None, code, why)


def before(addr, asm, code, why=""):
    return Change(addr, asm, "before", None, code, why)


# Site 1. sub_82AC16E8 (an ActionScript native of offline league drafts, 0.31.10-0.32.3: 10 reports, 5 players,
# all in an offline 32-team league draft): the team source the front-end service's +24 answers is called at +4
# with no check; with none (the getter sub_82AB7010 already logs "no team source" and answers 7777) it called
# address 0 (abort, guest lr 82AC1740). With no source (or no +4) the call is skipped, as the function does itself
# when u8[u32[0x83BD72A0] + 88] is set: the rest runs from 82AC1740.
SITE_TEAM_SOURCE_UPDATE = [
    before(0x82AC1724, "lwz r11,0(r3)",
           "if (!ctx.r3.u32 || !REX_LOAD_U32(ctx.r3.u32) || !REX_LOAD_U32(REX_LOAD_U32(ctx.r3.u32) + 4) ||\n"
           "    nhl_guard_test(1)) {\n"
           "\tnhl_guard_hit(1, ctx.r3.u32, 0x82AC1724);\n"
           "\tgoto loc_82AC1740;\n"
           "}",
           "no team source: skip its +4 call"),
]

# Site 2. sub_834665C0 (camera state refresh, 11 reports 0.31.10-0.32.x): for game situation type 34 it reads the
# selected entry of the replay/highlight collection *0x83C31DD4 (+0x157C8) with no check. The replay module frees
# and clears that pointer on teardown/reset (sub_833748C8), so a refresh in that window read guest 0x157C8: an
# access violation. No collection now reads as no selected entry (0), the value the game's own "none" has.
SITE_CAMERA_COLLECTION = [
    replace(0x83466F70, "lwzx r11,r11,r10",
            "if (ctx.r11.u32 && !nhl_guard_test(2)) {\n"
            "\tctx.r11.u64 = REX_LOAD_U32(ctx.r10.u32 + ctx.r11.u32);\n"
            "} else {\n"
            "\tnhl_guard_hit(2, ctx.r11.u32, 0x83466F70);\n"
            "\tctx.r11.u64 = 0;\n"
            "}",
            "no replay collection: no selected entry"),
]

# Site 3. sub_82A8F938 case 9 (a player's type name on league screens, 0.32.1: 3 reports, 32-team GM Connected):
# the type from the player's vfn 140 indexes the goalie (0x8205F0C4, 12-byte rows, 3 types) or skater
# (0x8205EFE8, 20-byte rows, 11 types) table with no range check; goalie type 43 read a "name" of 81A69E8B and the
# string hash faulted. The same fix as sub_829D2918's (offline/rosters/player_type_guard.cpp): a type past its table shows as 0.
SITE_PLAYER_TYPE_NAME = [
    replace(0x82A8FEF4, "lwzx r5,r10,r11",
            "{\n"
            "\tconst uint32_t stride = ctx.r11.u32 == 0x8205F0C8 ? 12 : ctx.r11.u32 == 0x8205EFEC ? 20 : 0;\n"
            "\tif (stride && (ctx.r10.u32 >= stride * (stride == 12 ? 3 : 11) || nhl_guard_test(3))) {\n"
            "\t\tnhl_guard_hit(3, stride ? ctx.r10.u32 / stride : 0, 0x82A8FEF4);\n"
            "\t\tctx.r10.u64 = 0;\n"
            "\t}\n"
            "}\n"
            "ctx.r5.u64 = REX_LOAD_U32(ctx.r10.u32 + ctx.r11.u32);",
            "a type past its table: type 0"),
]

# Site 4. sub_82E98720 (a lobby notification through the Blaze pump, 0.32.3: 1 report, joining Team Play): the
# object the interface at arg +8 answers from its +64 is called at +4 with no check, once before and once after
# the listener callbacks; a listener can take it away (abort, guest lr 82E98854). With none the function returns
# (its epilogue), as it does for a null or foreign argument.
SITE_LOBBY_NOTIFY = [
    before(0x82E98788, "lwz r11,0(r3)",
           "if (!ctx.r3.u32 || !REX_LOAD_U32(ctx.r3.u32) || !REX_LOAD_U32(REX_LOAD_U32(ctx.r3.u32) + 4)) {\n"
           "\tnhl_guard_hit(4, ctx.r3.u32, 0x82E98788);\n"
           "\tgoto loc_82E988E0;\n"
           "}"),
    before(0x82E98844, "lwz r11,0(r3)",
           "if (!ctx.r3.u32 || !REX_LOAD_U32(ctx.r3.u32) || !REX_LOAD_U32(REX_LOAD_U32(ctx.r3.u32) + 4) ||\n"
           "    nhl_guard_test(4)) {\n"
           "\tnhl_guard_hit(4, ctx.r3.u32, 0x82E98844);\n"
           "\tgoto loc_82E988E0;\n"
           "}"),
]


# Site 6. sub_82BD23F0 (offline 32-team league draft, 0.32.x-0.33.2: 5 reports, perellzy x2, selectahpat x2, c_lef):
# the same missing team source as site 1, one call later. Right after "[null-guard] site 1 ... league draft: no
# team source" and the team-for-side setter's "no team source; not told", for an id below 20001 it asks the
# front-end service u32[0x83BD0974] (sub_829C3B58) +24 for the team source and calls its +68(id) with no check:
# address 0 (abort, guest lr 82BD259C). With no source (or no +68) the count stays 2, the value the function itself
# uses for ids of 20001 and up (li r30,2 at 82BD2568), and the rest runs from 82BD25A0.
SITE_TEAM_SOURCE_COUNT = [
    before(0x82BD2588, "lwz r11,0(r3)",
           "if (!ctx.r3.u32 || !REX_LOAD_U32(ctx.r3.u32) || !REX_LOAD_U32(REX_LOAD_U32(ctx.r3.u32) + 68) ||\n"
           "    nhl_guard_test(6)) {\n"
           "\tnhl_guard_hit(6, ctx.r3.u32, 0x82BD2588);\n"
           "\tctx.r30.u64 = 2;\n"
           "\tgoto loc_82BD25A0;\n"
           "}",
           "no team source: count 2"),
]


# Site 7. sub_82A2F470 (Versus team select set-up, 0.32.15-0.33.2: 6 reports, ChrisThorburn x4 within 5 minutes with
# a roster save, HarryRice x2): the front-end service it took from sub_8289F5B0 on entry (stack slot 112, reloaded
# into r30 at 82A2F9CC) is asked its +32 at 82A2FA88 with no check; the 0.29.1 guard in shared/frontend/service_guard.cpp remakes
# a null service, and these reports log no "[null-guard] the front-end service ... was null", so the object held
# a vtable with no +32 (address 0: abort, guest lr 82A2FA8C; HarryRice's 0.32.15 report an access violation on the
# same load). An object whose vtable is not in the executable's data or whose +32 is not code is first replaced by
# the service the slot u32[0x83B6DD58] holds now, when that one is whole; otherwise the call answers false
# (r3 = 0), the answer that lets the set-up go on (true leaves it at 82A3000C).
SITE_VERSUS_SERVICE = [
    before(0x82A2FA74, "lwz r10,0(r30)",
           "{\n"
           "\tauto whole = [&](uint32_t o) {\n"
           "\t\tif (o < 0x40000000u || (o & 3)) return false;\n"
           "\t\tconst uint32_t vt = REX_LOAD_U32(o);\n"
           "\t\tif (vt < 0x82000000u || vt >= 0x82400000u || (vt & 3)) return false;\n"
           "\t\tconst uint32_t fn = REX_LOAD_U32(vt + 32);\n"
           "\t\treturn fn - uint32_t(REX_CODE_BASE) < uint32_t(REX_CODE_SIZE) && !(fn & 3);\n"
           "\t};\n"
           "\tconst bool test = nhl_guard_test(7);\n"
           "\tif (test || !whole(ctx.r30.u32)) {\n"
           "\t\tconst uint32_t now = REX_LOAD_U32(0x83B6DD58);\n"
           "\t\tnhl_guard_hit(7, ctx.r30.u32, 0x82A2FA74);\n"
           "\t\tif (!test && whole(now)) {\n"
           "\t\t\tctx.r30.u64 = now;\n"
           "\t\t} else {\n"
           "\t\t\tctx.r25.u64 = ctx.r11.u32 & 0xFF;\n"
           "\t\t\tctx.r3.u64 = 0;\n"
           "\t\t\tgoto guard7_answered;\n"
           "\t\t}\n"
           "\t}\n"
           "}",
           "a service with no +32: the live one, else false"),
    replace(0x82A2FA88, "bctrl",
            "ctx.lr = 0x82A2FA8C;\n"
            "REX_CALL_INDIRECT_FUNC(ctx.ctr.u32);\n"
            "guard7_answered:",
            "label for the false answer"),
]


# Site 8. sub_827136F8 (the MemoryFramework allocation walk: each allocator in turn, its +20, until one answers a
# block). 0.31-0.33.2, 7 reports (latest colee7231 + duraglazer, 2026-12-13, both copies of one Versus match): an
# in-match write puts 0x50-byte records (NaN floats, a counter 0x13A, BDCF0000) over allocator 7's header at
# BDC60000, so its vtable reads 0; shared/runtime/heap_guard.cpp already logs it ("[heap] allocator 7 ... corrupt vtable") and
# keeps free working, but the next allocation that reached allocator 7 called address 0 (abort, guest lr 82713854 /
# 82713774). An allocator whose vtable is not in .rdata or whose +20 is not code now answers no block (r3 = 0), as a
# full allocator does, and the walk asks the next one; healthy allocators are called as before.
SITE_ALLOC_WALK = [
    replace(0x82713770, "bctrl", "if (nhl_guard_alloc_ok(base, ctx.r3.u32, ctx.ctr.u32) && !nhl_guard_test(8)) {\n\tctx.lr = 0x82713774;\n\tREX_CALL_INDIRECT_FUNC(ctx.ctr.u32);\n} else {\n\tnhl_guard_hit(8, ctx.r3.u32, 0x82713770);\n\tctx.r3.u64 = 0;\n}", "a corrupt allocator answers no block"),
    replace(0x82713850, "bctrl", "if (nhl_guard_alloc_ok(base, ctx.r3.u32, ctx.ctr.u32) && !nhl_guard_test(8)) {\n\tctx.lr = 0x82713854;\n\tREX_CALL_INDIRECT_FUNC(ctx.ctr.u32);\n} else {\n\tnhl_guard_hit(8, ctx.r3.u32, 0x82713850);\n\tctx.r3.u64 = 0;\n}", "a corrupt allocator answers no block"),
]


# Site 9. sub_82569590 (the crash-report writer's method, ARMN-219: the match-load OOM crash). The OOM handler
# sub_82713A70 calls the report callback sub_82E571F0 -> sub_82E56838; sub_82569590 allocates the report buffer
# (0x10060, SYSTEM category) through [this+24] vtable+8. When the guest physical heap is full that allocation returns
# 0 (r26 = 0), and the original still calls the report writer sub_82566298 (whose own allocator sub_8262A588 then
# calls its fatal error handler sub_8289DA88 -> KeBugCheck) and then calls [r26] vtable+0 at 0x825697F4 (address 0:
# InvalidFunctionTrap). With no report buffer the report writer and the buffer's vtable call are skipped; the free
# at 0x82569814 already accepts a null buffer and the state resets as before.
SITE_REPORT_OOM = [
    replace(0x8256977C, "bl 0x82566298",
            "if (ctx.r26.u32) {\n"
            "\tctx.lr = 0x82569780;\n"
            "\tsub_82566298(ctx, base);\n"
            "} else {\n"
            "\tnhl_guard_hit(9, 0, 0x8256977C);\n"
            "}",
            "no report buffer: skip the report writer"),
    replace(0x825697F4, "bctrl",
            "if (ctx.r26.u32) {\n"
            "\tctx.lr = 0x825697F8;\n"
            "\tREX_CALL_INDIRECT_FUNC(ctx.ctr.u32);\n"
            "} else {\n"
            "\tnhl_guard_hit(9, 0, 0x825697F4);\n"
            "}",
            "no report buffer: skip the null vtable call"),
]


# Site 11. The crowd-placement state machine's seat states (ARMN-219: the match-load OOM crash after the report
# guards). Case 1 (sub_83692FE8) allocates the CrowdPlacement::Seats array (0x6BBD0, RENDER category) and stores 0
# in [this+216] when that allocation fails (and 0 in [this+224]/[this+232] when their arrays fail); the later seat
# states then write through those pointers with no null check (sub_83695378+0xD30 wrote guest 0x10000 = 0x800*32,
# the first chunk's seat index). Marking the machine done early (state 11 at state 2) freed the crowd placement
# object while the render context still held the job, so the render thread read a reused block 5 s later
# (sub_836749F8+0x5A8, guest 0x10320). Instead each seat state now skips its own work when its array is null and
# returns the "advance" answer, so the machine keeps its one-state-per-frame pace and completes at the normal time:
#   state 2 sub_83690240 [224] null -> return; state 3 sub_83695378 [216] null -> return 1;
#   state 4 sub_836903B8 [232] null -> return; state 5 sub_836917E0 this null -> return;
#   state 6 sub_83690418 [216] null -> return; state 7 sub_83693EF8 [216] null -> return 1;
#   state 8 sub_8368EA20: a failed 64-byte block skips its zeroing store, and [216] null skips the seat loop
#   (the [244] array and its blocks are still allocated so state 10's cleanup loop is safe);
#   state 10 sub_83695808: [244] null skips the cleanup loop and its free.
SITE_CROWD_SEATS_OOM = [
    before(0x83690240, "mflr r12",
           "if (!REX_LOAD_U32(ctx.r3.u32 + 224)) {\n"
           "\tnhl_guard_hit(11, ctx.r3.u32, 0x83690240);\n"
           "\treturn;\n"
           "}",
           "crowd seats OOM: no [224] array, state 2 skipped"),
    before(0x83695378, "mflr r12",
           "if (!REX_LOAD_U32(ctx.r3.u32 + 216)) {\n"
           "\tnhl_guard_hit(11, ctx.r3.u32, 0x83695378);\n"
           "\tctx.r3.u64 = 1;\n"
           "\treturn;\n"
           "}",
           "crowd seats OOM: no seats array, state 3 skipped"),
    before(0x836903B8, "mflr r12",
           "if (!REX_LOAD_U32(ctx.r3.u32 + 232)) {\n"
           "\tnhl_guard_hit(11, ctx.r3.u32, 0x836903B8);\n"
           "\treturn;\n"
           "}",
           "crowd seats OOM: no [232] array, state 4 skipped"),
    before(0x836917E0, "mflr r12",
           "if (!ctx.r3.u32) {\n"
           "\tnhl_guard_hit(11, ctx.r3.u32, 0x836917E0);\n"
           "\treturn;\n"
           "}",
           "crowd seats OOM: no [208] object, state 5 skipped"),
    before(0x83690418, "mflr r12",
           "if (!REX_LOAD_U32(ctx.r3.u32 + 216)) {\n"
           "\tnhl_guard_hit(11, ctx.r3.u32, 0x83690418);\n"
           "\treturn;\n"
           "}",
           "crowd seats OOM: no seats array, state 6 skipped"),
    before(0x83693EF8, "mflr r12",
           "if (!REX_LOAD_U32(ctx.r3.u32 + 216)) {\n"
           "\tnhl_guard_hit(11, ctx.r3.u32, 0x83693EF8);\n"
           "\tctx.r3.u64 = 1;\n"
           "\treturn;\n"
           "}",
           "crowd seats OOM: no seats array, state 7 skipped"),
    replace(0x8368EAA0, "stwx r9,r10,r11",
            "if (ctx.r10.u32) REX_STORE_U32(ctx.r10.u32 + ctx.r11.u32, ctx.r9.u32);",
            "crowd seats OOM: a failed 64-byte block is not zeroed"),
    before(0x8368EAB8, "lwz r11,220(r29)",
           "if (!REX_LOAD_U32(ctx.r29.u32 + 216)) {\n"
           "\tnhl_guard_hit(11, ctx.r29.u32, 0x8368EAB8);\n"
           "\tgoto loc_8368EC60;\n"
           "}",
           "crowd seats OOM: no seats array, state 8 seat loop skipped"),
    before(0x8369596C, "lwz r11,244(r31)",
           "if (!REX_LOAD_U32(ctx.r31.u32 + 244)) {\n"
           "\tnhl_guard_hit(11, ctx.r31.u32, 0x8369596C);\n"
           "\tgoto loc_83695998;\n"
           "}",
           "crowd seats OOM: no [244] array, state 10 cleanup skipped"),
    before(0x8368E970, "mflr r12",
           "if (!REX_LOAD_U32(ctx.r3.u32 + 216)) {\n"
           "\tnhl_guard_hit(11, ctx.r3.u32, 0x8368E970);\n"
           "\tctx.r3.u64 = 0;\n"
           "\treturn;\n"
           "}",
           "crowd seats OOM: no seats array, seat count 0 (state 9 chunk query)"),
    before(0x8368E7D8, "mflr r12",
           "if (!REX_LOAD_U32(ctx.r3.u32 + 216)) {\n"
           "\tnhl_guard_hit(11, ctx.r3.u32, 0x8368E7D8);\n"
           "\tctx.r3.u64 = 0;\n"
           "\treturn;\n"
           "}",
           "crowd seats OOM: no seats array, seat count 0 (chair spotlights)"),
    before(0x8368E918, "lwz r9,240(r3)",
           "if (!REX_LOAD_U32(ctx.r3.u32 + 216)) {\n"
           "\tnhl_guard_hit(11, ctx.r3.u32, 0x8368E918);\n"
           "\tctx.r3.u64 = 0;\n"
           "\treturn;\n"
           "}",
           "crowd seats OOM: no seats array, seat count 0 (special fan)"),
]


# Site 12. The render thread's seat path (ARMN-219: the crowd-placement OOM). sub_83655138 reads the crowd
# placement object's seats array ([+216]) and count ([+220]) and calls sub_83676AC0, which allocates its vertex
# buffer ([this+20], 768*32 bytes, RENDER category) and calls sub_836749F8 with the seats array. With the seats
# array null (the state 1 allocation failed) sub_836749F8 reads guest 0 (lhz r3,0(r30) with r30 = 4); with the
# vertex buffer null sub_83676AC0's init loop writes through 0. Both now return/skip when their pointer is null.
SITE_CROWD_SEATS_RENDER = [
    before(0x836749F8, "mflr r12",
           "if (!ctx.r4.u32 || !REX_LOAD_U32(ctx.r3.u32 + 20)) {\n"
           "\tnhl_guard_hit(12, ctx.r4.u32, 0x836749F8);\n"
           "\treturn;\n"
           "}",
           "crowd seats OOM: no seats array or vertex buffer, seat render skipped"),
    before(0x83676C74, "lwz r9,20(r31)",
           "if (!REX_LOAD_U32(ctx.r31.u32 + 20)) {\n"
           "\tnhl_guard_hit(12, ctx.r31.u32, 0x83676C74);\n"
           "\tgoto loc_83676CE4;\n"
           "}",
           "crowd seats OOM: no vertex buffer, vertex init loop skipped"),
]


# Site 13. sub_83614310 (the render thread's stamping copy loop, ARMN-219: the match-load OOM crash after the
# report and crowd-seat guards). The render thread's NameIndicatorsDataProcessor job (sub_8366C9F8 ->
# sub_8361CF70 -> sub_8361C490) builds a "Render::Indicators::NameTexture" stamping context and calls
# sub_83614310 to copy each item's elements from the stamping buffer ([this+12] base, [this+24] stride) into the
# render context's array ([r1+84] base, [r1+88] stride, both from the item's vtable+28 method). When the OOM hits
# the render thread's stamping allocations the strides come back invalid (p79/p80: [this+24] = 0x06A88094,
# [r1+88] = 0xF7920600, [r1+84] = 0) and the type 20 byte loop read guest 0x04E30728 ([this+12] + [this+24]*2,
# wrapped) and would write guest 0xEF240C00. Both copy paths now skip the copy when the computed source or
# destination range is outside the guest's mapped memory or a stride is larger than the 222 MB pool.
SITE_STAMP_COPY_OOM = [
    replace(0x83614440, "bl 0x8289ea40",
            "{\n"
            "\tconst uint32_t src = ctx.r4.u32, dst = ctx.r3.u32, len = ctx.r5.u32;\n"
            "\tconst uint32_t sstride = REX_LOAD_U32(ctx.r31.u32 + 24), dstride = REX_LOAD_U32(ctx.r1.u32 + 88);\n"
            "\tif (src < 0x82000000u || dst < 0x82000000u || len > 0x0DE00000u || sstride > 0x0DE00000u ||\n"
            "\t    dstride > 0x0DE00000u || src + len < src || dst + len < dst || src + len > 0xFF000000u ||\n"
            "\t    dst + len > 0xFF000000u) {\n"
            "\t\tnhl_guard_hit(13, src, 0x83614440);\n"
            "\t} else {\n"
            "\t\tctx.lr = 0x83614444;\n"
            "\t\tsub_8289EA40(ctx, base);\n"
            "\t}\n"
            "}",
            "stamp copy OOM: invalid buffer, memcpy skipped"),
    before(0x83614480, "mtctr r28",
           "{\n"
           "\tconst uint32_t src = ctx.r10.u32 + 4, dst = ctx.r9.u32 + ctx.r11.u32, n = ctx.r28.u32;\n"
           "\tconst uint32_t sstride = REX_LOAD_U32(ctx.r31.u32 + 24), dstride = REX_LOAD_U32(ctx.r1.u32 + 88);\n"
           "\tconst uint32_t src_end = src + 4 * n, dst_end = dst + n;\n"
           "\tif (src < 0x82000000u || dst < 0x82000000u || src_end < src || dst_end < dst ||\n"
           "\t    src_end > 0xFF000000u || dst_end > 0xFF000000u || sstride > 0x0DE00000u || dstride > 0x0DE00000u) {\n"
           "\t\tnhl_guard_hit(13, src, 0x83614480);\n"
           "\t\tgoto loc_83614494;\n"
           "\t}\n"
           "}",
           "stamp copy OOM: invalid stamping buffer, byte copy skipped"),
]


def changes():
    return SITE_TEAM_SOURCE_UPDATE + SITE_CAMERA_COLLECTION + SITE_PLAYER_TYPE_NAME + SITE_LOBBY_NOTIFY + SITE_TEAM_SOURCE_COUNT + SITE_VERSUS_SERVICE + SITE_ALLOC_WALK + SITE_REPORT_OOM + SITE_CROWD_SEATS_OOM + SITE_CROWD_SEATS_RENDER + SITE_STAMP_COPY_OOM
