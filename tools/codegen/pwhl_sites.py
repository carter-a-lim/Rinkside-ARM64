"""The instructions tools/codegen/pwhl_gen.py changes for the PWHL expansion, at this build's addresses.

Source: the PWHL update's engine notes and Windows byte patches for 0.33.5 and 0.33.7 (the update's author patched
the release exe; documentation/game/pwhl.md lists every site with what the patch did). Each byte patch was mapped
back to the guest instruction it changes, and the change is made here on the recompiled C++ instead.

Change kinds (as tools/codegen/gmc32_sites.py):
- replace: the instruction's C++ replaced by ours.
- before: ours, then the instruction.
- after: the instruction, then ours (never on a branch).

Helpers named nhl::pwhl::* live in offline/pwhl/pwhl.cpp (declared in offline/pwhl/pwhl.h). Everything that changes the
match simulation (the three rules) goes through nhl::pwhl::RuleOn, which is false in every online or netplay game.
"""
from collections import namedtuple

Change = namedtuple("Change", "addr asm kind code why")


def replace(addr, asm, code, why):
    return Change(addr, asm, "replace", code, why)


def before(addr, asm, code, why):
    return Change(addr, asm, "before", code, why)


def after(addr, asm, code, why):
    return Change(addr, asm, "after", code, why)


# --- 1. Stock uniforms: keep the full team id of an expansion club ------------------------------------------------
# The jersey and equipment queries take the team id (r5 / r4), look the team up and query with the record's one-byte
# uniform key (+0x0A of the 200-byte team record). A team id over 255 (PWHL 478..509) lost its upper bits there.
# Kept only when the key is the id's low byte; a deliberate redirect, a sentinel or a custom team still gets the key.
UNIFORMS = [
    replace(0x82AF6948, "lbz r31,362(r1)",
            "ctx.r31.u64 = nhl::pwhl::FullTeamId(REX_LOAD_U8(ctx.r1.u32 + 362), ctx.r31.u32);",
            "jerseys: the uniform key keeps the incoming team id's upper bits"),
    replace(0x82AF7698, "lbz r28,426(r1)",
            "ctx.r28.u64 = nhl::pwhl::FullTeamId(REX_LOAD_U8(ctx.r1.u32 + 426), ctx.r28.u32);",
            "equipment: the uniform key keeps the incoming team id's upper bits"),
]

# --- 2. Arena ids wider than a byte ------------------------------------------------------------------------------------
# The team cache record (200 bytes) kept the arena id in one byte at +9. The PWHL roster's arena ids are 12 bits
# (exhibitionteams.arenaid, leagueteams.arenaid): the full id is kept at +0x92 as a little-endian u16 (low byte first,
# so +0x92 reads like the old byte for ids < 256) and +9 keeps the low byte for every other reader. A reader takes
# +0x92 only when its low byte is +9's (nhl::pwhl::TeamArena): a record some other code filled gets the old byte, as in
# the stock game, never stale bytes. The two arena
# caches' 124-byte records start with the arena key: written as a little-endian u32 (byte 0 = the old byte).
ARENAS = [
    # writers of the team cache record
    after(0x82A1010C, "stb r11,297(r1)", "nhl::pwhl::StoreLe16(base, ctx.r1.u32 + 434, ctx.r11.u32);",
          "exhibition load: the full arena id at +0x92 of the record at r1+288"),
    after(0x82AEF7B0, "stb r11,9(r31)", "nhl::pwhl::StoreLe16(base, ctx.r31.u32 + 146, ctx.r11.u32);",
          "direct lookup: the full arena id at +0x92"),
    after(0x82A108D8, "stb r11,313(r1)", "nhl::pwhl::StoreLe16(base, ctx.r1.u32 + 450, ctx.r11.u32);",
          "Season load: the full arena id at +0x92 of the record at r1+304"),
    # readers of the team cache record
    replace(0x82975270, "lbz r31,105(r1)", "ctx.r31.u64 = nhl::pwhl::TeamArena(base, ctx.r1.u32 + 96);",
            "arena id from +0x92 of the record at r1+96"),
    replace(0x829EB2F0, "lbz r4,233(r1)", "ctx.r4.u64 = nhl::pwhl::TeamArena(base, ctx.r1.u32 + 224);",
            "arena id from +0x92 of the record at r1+224"),
    replace(0x82A3B238, "lbz r4,9(r31)", "ctx.r4.u64 = nhl::pwhl::TeamArena(base, ctx.r31.u32);",
            "arena id from +0x92"),
    replace(0x82A3B284, "lbz r4,9(r31)", "ctx.r4.u64 = nhl::pwhl::TeamArena(base, ctx.r31.u32);",
            "arena id from +0x92"),
    replace(0x82AF0CC0, "lbz r14,9(r31)", "ctx.r14.u64 = nhl::pwhl::TeamArena(base, ctx.r31.u32);",
            "Season creation: leagueteams.arenaid (field key 0x69B0B934) gets the full arena id"),
    # the arena caches' keys
    replace(0x82A112B4, "stb r11,192(r1)", "nhl::pwhl::StoreLe32(base, ctx.r1.u32 + 192, ctx.r11.u32);",
            "exhibition arena cache: the full key"),
    replace(0x82A116B8, "stb r11,192(r1)", "nhl::pwhl::StoreLe32(base, ctx.r1.u32 + 192, ctx.r11.u32);",
            "league arena cache: the full key"),
    replace(0x82A078A8, "lbzx r7,r11,r9", "ctx.r7.u64 = nhl::pwhl::LoadLe16(base, ctx.r11.u32 + ctx.r9.u32);",
            "arena lookup compares the key's low 16 bits"),
    # cache capacity: at least 1104 (the arena tables' room), the larger table's otherwise
    replace(0x82B819EC, "cmpw cr6,r30,r11",
            "ctx.r11.u64 = nhl::pwhl::CacheCapacity(ctx.r11.u32, ctx.r30.u32);\n"
            "ctx.cr6.compare<int32_t>(ctx.r30.s32, ctx.r11.s32, ctx.xer);",
            "team/arena cache: room for max(1104, both tables)"),
]

# --- 3. The PWHL rules (offline only) --------------------------------------------------------------------------------
RULES = [
    # ION_Settings.SetCurrentSettingValue(0x5060 + mask, 2, 0) from playnowhelpers.big: the match's rule mask, not
    # a game setting. r3 = the setting id, r31 = the second argument.
    before(0x826F2394, "lis r11,-31783",
           "if (nhl::pwhl::TakeRuleMessage(ctx.r3.u32, ctx.r31.u32)) goto pwhl_skip_dispatch;",
           "the reserved setting ids 0x5060..0x5067 set the PWHL rule mask"),
    before(0x826F23B8, "bl 0x826eae78", "pwhl_skip_dispatch:", "after the settings dispatch"),
    after(0x829BCC40, "bl 0x829b3d70", "if (nhl::pwhl::HideJailbreakScorebug(base)) ctx.r3.u64 = 1;",
          "hide the scorebug during the Jailbreak camera"),
    # Jailbreak (bit 1): a shorthanded goal ends one of the scoring side's running minors. sub_8331AB60(team, flag)
    # is the game's power-play-goal handler (r22 = the scoring team).
    before(0x8331AB60, "mflr r12",
           "const uint32_t scorer = ctx.lr == 0x8340963C ? ctx.r24.u32 : 0;\nbool jailbreak = false;",
           "the goal handler still holds the type 34 event's scorer in r24"),
    replace(0x8331ABC0, "beq cr6,0x8331ab9c",
            "if (ctx.cr6.eq && !nhl::pwhl::JailbreakGoal(base, ctx.r22.u32)) goto loc_8331AB9C;",
            "Jailbreak: a shorthanded goal goes on"),
    after(0x8331ABFC, "subfic r26,r22,1",
          "jailbreak = nhl::pwhl::JailbreakGoal(base, ctx.r22.u32);\nif (jailbreak) ctx.r26.u64 = ctx.r22.u32;",
          "Jailbreak: the penalty ended is the scoring (shorthanded) side's"),
    after(0x8331AF50, "stb r30,148(r31)",
          "if (jailbreak) nhl::pwhl::JailbreakRelease(ctx.r26.u32, ctx.r28.u32, scorer ? REX_LOAD_U8(scorer + 57) : 0xff);",
          "the skater rejoined the ice and the minor is cleared"),
    before(0x834096A0, "mflr r12", "nhl::pwhl::EndJailbreak();", "face-off ends the celebration, including skips"),
    # High-sticking the puck (bit 4): the type 1 high-puck decision is cleared in ordinary play.
    before(0x83480A28, "bl 0x83475408", "nhl::pwhl::HighPuck(ctx, base);", "high-sticking the puck"),
    # No Escape (bit 2): the penalized side keeps its skaters to the next face-off.
    before(0x83322A48, "bl 0x83311140", "nhl::pwhl::NoEscapeMark(ctx, base);", "No Escape: the penalty server"),
    before(0x83324D70, "mr r3,r23", "nhl::pwhl::NoEscapeLock(ctx, base);", "No Escape: the retained skaters"),
    before(0x834096A4, "bl 0x8289d8a4", "nhl::pwhl::NoEscapeApply(base);",
           "No Escape: the face-off's lineup gets the retained skaters back"),
]

# --- 4. Cage (visortype 3) ----------------------------------------------------------------------------------------------
CAGE = [
    # the editor's value -> index lookup (setting 87, the visor) returns 3 for a Cage instead of 0. The update
    # returned every value missing from the table as it is; here only 3, so anything else still reads 0.
    replace(0x829F6450, "b 0x829f6270", "if (ctx.r29.u32 == 3) goto loc_829F68F4;\ngoto loc_829F6270;",
            "editor readback keeps visor 3"),
    after(0x82AB0B40, "bl 0x829f5ef0", "if (ctx.r3.u32 == 11) ctx.r3.u64 = 2;", "editor refresh on a visor change"),
    replace(0x82AE297C, "beq cr6,0x82ae29f4", "if (ctx.r11.u32 >= 2) goto loc_82AE29F4;",
            "no visor tint for None (2) and Cage (3)"),
    # chinstrap mesh: a Cage on a supported shell uses shell + 30. r11 / cr0 are left by sub_83614DA8 (the player
    # record and which of its two copies the shell came from).
    replace(0x83686F84, "mr r30,r3",
            "ctx.r30.u64 = nhl::pwhl::CageShell(base, ctx.r3.u32, ctx.r11.u32, ctx.cr0.gt);",
            "chinstrap: shell + 30 under a Cage (r3 itself unchanged)"),
    before(0x83687050, "li r10,1", "if (ctx.r3.u32 == 3) goto loc_836870BC;", "no half-visor draw under a Cage"),
]

# --- 5. Score clock: TRANSPARENCY and CENTER --------------------------------------------------------------------------
# sub_829B7060 fills the HUD state each frame; +246 was "the puck or a skater is under the corner clock". It now holds
# a mask: bit 0 corner (as before), bit 1 a net under the centre clock, bit 2 the puck under it. sub_829EF510 projects
# a point and tests it (see nhl::pwhl::ScreenTest). Every other reader of +246 tests bit 0 only.
HUD = [
    replace(0x829EF548, "lis r11,-32203",
            "ctx.r31.u64 = nhl::pwhl::ScreenTest(base, ctx.r1.u32);\ngoto loc_829EF594;",
            "corner / centre-puck / centre-net test by call site"),
    replace(0x829B7164, "clrlwi. r11,r3,24",
            "if (ctx.r3.u32 & 0xFF) ctx.r31.u64 = ctx.r3.u32 & 0xFF;\ngoto pwhl_hud_sides;",
            "the puck test's mask"),
    replace(0x829B7180, "clrlwi. r11,r31,24",
            "pwhl_hud_sides:\nnhl::pwhl::HudSides(ctx, base);\ngoto loc_829B71F8;",
            "skaters in the corner, nets in the centre"),
    replace(0x829B7214, "li r11,1", "ctx.r11.u64 = ctx.r31.u32 & 0xFF;", "+246 holds the mask"),
    replace(0x829BCE0C, "cmplwi r11,0", "ctx.cr0.compare<uint32_t>(ctx.r11.u32 & 1, 0, ctx.xer);",
            "TRANSPARENCY = bit 0 (snapshot)"),
    after(0x829BCE38, "bl 0x82465510", "nhl::pwhl::AddCenterField(ctx, base);", "CENTER (snapshot)"),
    replace(0x829BD218, "cmplwi r11,0", "ctx.cr0.compare<uint32_t>(ctx.r11.u32 & 1, 0, ctx.xer);",
            "TRANSPARENCY = bit 0 (change)"),
    after(0x829BD244, "bl 0x82465510", "nhl::pwhl::AddCenterField(ctx, base);", "CENTER (change)"),
    replace(0x829B41A8, "lbz r11,246(r3)", "ctx.r11.u64 = REX_LOAD_U8(ctx.r3.u32 + 246) & 1;",
            "corner flag = bit 0"),
    replace(0x829C0514, "lbz r10,246(r3)", "ctx.r10.u64 = REX_LOAD_U8(ctx.r3.u32 + 246) & 1;",
            "corner flag = bit 0"),
]

STAGES = {"uniforms": UNIFORMS, "arenas": ARENAS, "rules": RULES, "cage": CAGE, "hud": HUD}


def changes():
    out = []
    for stage in STAGES.values():
        out += stage
    return out
