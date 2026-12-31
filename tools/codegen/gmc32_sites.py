"""The instructions tools/codegen/gmc32_gen.py changes for GM Connected's 32 teams, at this build's addresses.

Each stage is the Puck Peak Legacy Updater's PS3 stage of the same letter (its legacy_roster/gamepatch.py; the
objects have the same layout on the Xbox 360, so the same sizes and displacements, at other addresses and with
other inlining). documentation/online/gmc-32-teams.md has the whole list with the reasons.

Two kinds of change:
- room: an object or table grows, or a field moves to its new end. Always on: in every mode the object is then
  bigger and the field is somewhere else, and every instruction that reaches it moves with it.
- count: "30 NHL teams" (or 60 league teams) becomes 32 (64), only while a 32-team league is loaded:
  GMC32(30, 32) in the C++ (online/client/gm-connected/gmc32.h). Offline Season, Be a GM and Be a Pro keep 30.
"""
from collections import namedtuple

Change = namedtuple("Change", "addr asm kind old new why")


def imm(addr, asm, old, new, why=""):
    """The instruction's immediate / displacement `old` becomes the C++ expression `new`."""
    return Change(addr, asm, "imm", old, new, why)


def count(addr, asm, old, new, why=""):
    """A team count: `old` in a 30-team league, `new` in a 32-team one."""
    return Change(addr, asm, "imm", old, f"GMC32({old}, {new})", why)


def probe(func):
    """Dev: log the function's first call (NHL_GMC32_PROBE=1)."""
    return Change(func, "", "probe", None, None, "")


def replace(addr, asm, code, why=""):
    return Change(addr, asm, "replace", None, code, why)


def before(addr, asm, code, why=""):
    return Change(addr, asm, "before", None, code, why)


def after(addr, asm, code, why=""):
    return Change(addr, asm, "after", None, code, why)


# --- Stage A: Be a GM's per-team objects ------------------------------------------------------------------
# GmLogic (*0x83BD8330, 0x3e4c bytes, made at 0x82A622B8, constructor 0x82A5E938): 30 team flags at +0x3dc9.
# With 32 the object is 0x20 bytes longer and the flags move to its old end (+0x3e4c).
GMLOGIC_FLAGS, GMLOGIC_FLAGS_NEW = 15817, 15948
STAGE_A = [
    imm(0x82A622F0, "li r3,15948", 15948, 15980, "GmLogic: 0x20 bytes more"),
    imm(0x82A5905C, "lbz r3,15817(r11)", GMLOGIC_FLAGS, GMLOGIC_FLAGS_NEW, "GmLogic: a team's flag, new place"),
    imm(0x82A59084, "stb r10,15817(r11)", GMLOGIC_FLAGS, GMLOGIC_FLAGS_NEW, "GmLogic: set a team's flag, new place"),
    imm(0x82A59090, "li r10,30", 30, 32, "GmLogic: clear 32 flags"),
    imm(0x82A59098, "addi r9,r3,15817", GMLOGIC_FLAGS, GMLOGIC_FLAGS_NEW, "GmLogic: clear the flags, new place"),
    imm(0x82A5E9BC, "li r10,30", 30, 32, "GmLogic constructor: clear 32 flags"),
    imm(0x82A5E9C4, "addi r9,r31,15817", GMLOGIC_FLAGS, GMLOGIC_FLAGS_NEW, "GmLogic constructor: the flags, new place"),
]
# SalaryCapManager (*0x83BE..., 0x270c bytes, made at 0x82B63768, constructor 0x82B63708): 30 money records of
# 0x14c, 30 flags at +0x26e8, the team count at +0x2708. With 32: records to +0x2980, flags +0x2980, count +0x29a0.
SCM_FLAGS, SCM_FLAGS_NEW, SCM_COUNT, SCM_COUNT_NEW = 9960, 10624, 9992, 10656
STAGE_A += [
    imm(0x82B637A0, "li r3,9996", 9996, 10660, "SalaryCapManager: 32 records, the flags and the count after them"),
    imm(0x82B6371C, "li r30,29", 29, 31, "SalaryCapManager constructor: build 32 records"),
    imm(0x82B63734, "li r10,30", 30, 32, "SalaryCapManager constructor: clear 32 flags"),
    imm(0x82B6373C, "addi r9,r31,9960", SCM_FLAGS, SCM_FLAGS_NEW),
    imm(0x82B63744, "stw r8,9992(r31)", SCM_COUNT, SCM_COUNT_NEW),
    imm(0x82B57FC8, "li r10,30", 30, 32, "SalaryCapManager: clear 32 flags"),
    imm(0x82B57FD0, "addi r9,r3,9960", SCM_FLAGS, SCM_FLAGS_NEW),
    imm(0x82B5F464, "stb r10,9960(r11)", SCM_FLAGS, SCM_FLAGS_NEW),
    imm(0x82B5F498, "lbz r11,9960(r11)", SCM_FLAGS, SCM_FLAGS_NEW),
    imm(0x82B63874, "stw r29,9992(r31)", SCM_COUNT, SCM_COUNT_NEW),
] + [imm(a, f"lwz {r},9992({b})", SCM_COUNT, SCM_COUNT_NEW, "SalaryCapManager: the team count, new place")
     for a, r, b in ((0x82B5F4FC, "r9", "r30"), (0x82B5F534, "r11", "r30"), (0x82B5F64C, "r11", "r30"),
                     (0x82B5F680, "r11", "r30"), (0x82B5FA90, "r11", "r3"), (0x82B5FABC, "r11", "r30"),
                     (0x82B638B0, "r11", "r31"), (0x82B638CC, "r11", "r31"), (0x82B69930, "r11", "r30"),
                     (0x82B6997C, "r11", "r30"), (0x82B6E038, "r11", "r28"), (0x82B6E080, "r11", "r28"))]


STAGES = {"A": STAGE_A}


def changes():
    out = []
    for stage in STAGES.values():
        out += stage
    return out



# --- Stage D: the league simulator (*0x83BC72E8, 0xfa54 bytes, made at 0x82962EB0, constructor 0x8295F820) -----
# List A (+0x2b0, a team's working object) and list B (+0x328, a word per team) hold 30; the team count is +0x29c
# (from the league). List A grows in place over list B's old room; list B moves to the object's old end (+0xfa54,
# the object grows by 0x80). The block (*(+8), 0x10d08 bytes): 30 team records of 0x14 bytes at 0, a byte per team
# at +0x258, fields at +0x276..+0x281, a table by player number at +0x282 (0xffff bytes) up to +0x10281. With 32
# records the bytes move 0x28 up and the fields and the table 0x2c, the table 0x2c shorter (its end stays).
SIM_LIST_B, SIM_LIST_B_NEW = 808, 64084
_BLOCK = {600: 640, 630: 674, 632: 676, 636: 680, 640: 684, 641: 685, 642: 686}
_BLOCK_SITES = (  # (address, instruction): every instruction that reaches a block field through *(sim + 8)
    (0x829555F4, "lwz r9,632(r10)"), (0x829555F8, "sth r9,630(r10)"), (0x82955600, "stb r11,641(r10)"),
    (0x82955650, "stb r24,600(r11)"), (0x82955714, "addi r3,r11,642"),
    (0x82955238, "stb r10,600(r11)"), (0x8295526C, "stw r4,636(r11)"), (0x82955370, "stb r11,642(r10)"),
    (0x829553C4, "stb r10,642(r11)"), (0x82955424, "addi r3,r11,642"), (0x829554A4, "stb r9,642(r11)"),
    (0x829554C0, "lbz r11,642(r11)"), (0x829554E8, "lbz r10,642(r11)"), (0x829554F4, "lbz r10,642(r11)"),
    (0x8295550C, "lbz r10,642(r11)"), (0x82955514, "stb r10,642(r11)"),
    (0x82955FB0, "stb r9,600(r10)"), (0x82955FF4, "addi r10,r11,600"), (0x82955FF8, "lbz r10,600(r9)"),
    (0x82955FFC, "lbz r9,600(r11)"), (0x82956004, "stb r10,600(r11)"), (0x82956014, "stb r9,600(r11)"),
    (0x82956058, "addi r9,r11,600"), (0x8295605C, "lbz r9,600(r11)"), (0x82956064, "stb r9,600(r11)"),
    (0x82956070, "lbz r9,600(r9)"),
    (0x8295B80C, "stw r31,636(r11)"), (0x8295B828, "stw r10,636(r11)"), (0x8295BA30, "stb r10,640(r11)"),
    (0x829602C8, "lwz r4,636(r11)"),
    (0x82962F80, "sth r11,630(r9)"), (0x82962F88, "stw r11,632(r9)"), (0x82962F90, "stw r10,636(r11)"),
    (0x8296ED98, "stb r19,642(r11)"), (0x8296EF48, "stb r19,642(r11)"),
    (0x82973134, "lwz r4,636(r11)"), (0x829740BC, "stb r9,641(r11)"), (0x82974220, "lwz r27,636(r10)"),
    (0x829743E0, "lbz r11,640(r10)"), (0x829743EC, "stb r25,640(r10)"), (0x8297440C, "stb r25,600(r10)"),
    (0x82974430, "lbz r11,640(r10)"), (0x8297443C, "stb r25,640(r10)"), (0x8297445C, "stb r25,600(r10)"),
    (0x82974490, "lha r10,630(r11)"), (0x829744A4, "sth r10,630(r11)"), (0x829744B0, "lha r11,630(r10)"),
    (0x829744B4, "lwz r9,632(r10)"), (0x829744C4, "stb r8,641(r10)"), (0x829744E0, "lbz r4,641(r10)"),
    (0x82974568, "lbz r11,600(r11)"), (0x82974588, "stb r25,600(r11)"), (0x829745D8, "lbz r6,641(r11)"),
)


def _block(addr, asm):
    old = next(d for d in _BLOCK if f",{d}(" in asm or asm.endswith(f",{d}"))
    return imm(addr, asm, old, _BLOCK[old], f"simulator block: +{old:#x} is +{_BLOCK[old]:#x} with 32 teams")


# A day's run (0x82973050) keeps the teams' numbers in a stack table of 30 words at r1+144, right under its saved
# registers (r1+264): its frame grows by 0x80 and the caller's words it reads (r1+444 / 452) move with it.
_DAY_FRAME = ((0x82973058, "stwu r1,-416(r1)", -416, -544), (0x82973060, "stw r4,444(r1)", 444, 572),
              (0x82973068, "stw r5,452(r1)", 452, 580), (0x8297308C, "stw r28,444(r1)", 444, 572),
              (0x82973274, "lwz r11,444(r1)", 444, 572), (0x82973590, "lwz r18,444(r1)", 444, 572),
              (0x82973710, "lwz r10,452(r1)", 452, 580), (0x82973764, "addi r1,r1,416", 416, 544))

STAGE_D = [
    imm(0x82962EF4, "ori r3,r3,64084", 64084, 64212, "simulator: 0x80 bytes more, list B of 32 at the end"),
    imm(0x8295F8F4, "li r4,120", 120, 128, "simulator constructor: clear list B of 32"),
    imm(0x8295F8F8, "addi r3,r31,808", SIM_LIST_B, SIM_LIST_B_NEW, "simulator constructor: list B at its new place"),
    imm(0x8295F998, "li r4,120", 120, 128, "simulator constructor: clear list A of 32"),
    imm(0x8294010C, "addi r10,r4,202", 202, SIM_LIST_B_NEW // 4, "list B: a team's word, new place"),
    imm(0x82940134, "addi r11,r4,202", 202, SIM_LIST_B_NEW // 4, "list B: set a team's word, new place"),
    imm(0x829730E8, "li r4,120", 120, 128, "a day's run: clear list A of 32"),
    imm(0x829731BC, "li r4,120", 120, 128, "a day's run: clear its stack table of 32 teams"),
] + [_block(a, s) for a, s in _BLOCK_SITES] + [
    imm(0x82955710, "ori r5,r5,65535", 65535, 65535 - 0x2c, "simulator block: the player table is 0x2c shorter"),
    imm(0x82955420, "ori r5,r5,65535", 65535, 65535 - 0x2c, "simulator block: the player table is 0x2c shorter"),
    imm(0x829554D8, "ori r11,r11,65535", 65535, 65535 - 0x2c, "simulator block: the player table is 0x2c shorter"),
] + [imm(a, s, old, new, "a day's run: 0x80 bytes more stack for the table of 32") for a, s, old, new in _DAY_FRAME]
STAGES["D"] = STAGE_D


# --- Stage T: the league's team rankings (StatsCache, 0xf674 bytes) --------------------------------------------
# 0x829886B0 ranks the teams in each team stat: a query's row count (one row per team, 0x82B56D80) becomes the
# block's count, and one entry of 0x1c bytes per row goes into a block with room for 30 (the flags and the count
# follow at +0x348 / +0x35c). With 32 teams the 31st and 32nd entries lay over them. The count is kept at 30, as
# Puck Peak's stage T does (the menus read these blocks, so they do not grow): every ranking shows 30 teams.
STAGE_T = [
    replace(0x82988718, "mr. r29,r3",
            "ctx.r29.u64 = ctx.r3.s32 > 30 ? 30 : ctx.r3.u64;\n"
            "ctx.cr0.compare<int32_t>(ctx.r29.s32, 0, ctx.xer);",
            "team rankings: at most 30 teams in a block of 30"),
]
STAGES["T"] = STAGE_T


# --- Stage B: the League object's lists (0x5704 bytes, constructor 0x82B0BD18; one per competition, one in the
# LeagueManager at +0x80, made at boot) --------------------------------------------------------------------------
# List A (+0x208, by NHL key: the team's farm key), list B (+0x284, the competition's teams) and list C (+0x304, by
# farm place: the farm club's roster info) hold 30 words each. All three move to the object's new end with room for
# 32 (A +0x5704, B +0x5784, C +0x5804; 0x180 bytes more). The byte at +0x280 between A and B stays. The game also
# reaches them as (team + 130) * 4 (A), (place + 193) * 4 (C).
LEAGUE_SIZE, LEAGUE_SIZE_NEW = 22276, 22276 + 0x180
LIST_A, LIST_B, LIST_C = 520, 644, 772
LIST_A_NEW, LIST_B_NEW, LIST_C_NEW = 22276, 22404, 22532
STAGE_B = [
    imm(0x82B27DA8, "li r3,22404", 22404, 22404 + 0x180, "LeagueManager: 0x180 bytes more (its own League grows)"),
    imm(0x82B1AC14, "li r3,22276", LEAGUE_SIZE, LEAGUE_SIZE_NEW, "a League: lists A, B and C of 32 at the end"),
    imm(0x82B20D64, "li r3,22276", LEAGUE_SIZE, LEAGUE_SIZE_NEW, "a League: lists A, B and C of 32 at the end"),
    imm(0x82B0BE48, "li r5,120", 120, 128, "League constructor: list A holds 32"),
    imm(0x82B0BE50, "addi r3,r31,520", LIST_A, LIST_A_NEW, "League constructor: list A at its new place"),
    imm(0x82B0BE58, "li r5,120", 120, 128, "League constructor: list B holds 32"),
    imm(0x82B0BE60, "addi r3,r31,644", LIST_B, LIST_B_NEW, "League constructor: list B at its new place"),
    imm(0x82B0BE68, "li r5,120", 120, 128, "League constructor: list C holds 32"),
    imm(0x82B0BE70, "addi r3,r31,772", LIST_C, LIST_C_NEW, "League constructor: list C at its new place"),
    # list A: a team's farm key
    imm(0x82AFC2AC, "addi r10,r4,130", 130, LIST_A_NEW // 4, "list A, new place"),
    count(0x82AFC2D4, "li r10,30", 30, 32, "list A: the NHL teams with this farm team, among 32"),
    imm(0x82AFC2E0, "addi r11,r11,520", LIST_A, LIST_A_NEW, "list A, new place"),
    imm(0x82AFC3E8, "addi r11,r30,130", 130, LIST_A_NEW // 4, "list A, new place"),
    imm(0x82B0A2A8, "addi r10,r27,130", 130, LIST_A_NEW // 4, "list A, new place"),
    imm(0x82B0B800, "addi r10,r29,130", 130, LIST_A_NEW // 4, "list A, new place"),
    imm(0x82B0C32C, "addi r11,r24,130", 130, LIST_A_NEW // 4, "list A, new place"),
    imm(0x82B0C334, "addi r11,r25,130", 130, LIST_A_NEW // 4, "list A, new place"),
    count(0x82B0C33C, "li r10,50", 50, 52, "the fixed farm team Chicago Wolves: key 52 with 32 NHL teams"),
    imm(0x82B29198, "addi r11,r29,130", 130, LIST_A_NEW // 4, "list A, new place"),
    imm(0x82B3E2E0, "addi r11,r14,130", 130, LIST_A_NEW // 4, "list A, new place"),
    imm(0x82B3E468, "addi r10,r15,130", 130, LIST_A_NEW // 4, "list A, new place"),
    count(0x82B3E480, "addi r24,r11,-30", -30, -32, "farm key to farm place"),
    # list B: the competition's teams (Season set-up)
    imm(0x82B29044, "addi r27,r30,644", LIST_B, LIST_B_NEW, "list B, new place"),
    count(0x82B2905C, "cmplwi cr6,r11,30", 30, 32, "list B: teams 30 and 31 are NHL teams too"),
    count(0x82B29074, "cmpwi cr6,r29,30", 30, 32, "list B for 32 teams"),
    imm(0x82B3E12C, "addi r30,r23,644", LIST_B, LIST_B_NEW, "list B, new place"),
    count(0x82B3E144, "cmplwi cr6,r11,30", 30, 32, "list B: teams 30 and 31 are NHL teams too"),
    count(0x82B3E15C, "cmpwi cr6,r31,30", 30, 32, "list B for 32 teams"),
    # list C: a farm club's roster info, by farm place (farm key - 30, - 32 with 32 NHL teams). sub_82AFC418 makes
    # them (one 3,244-byte object a place, stwu from +768): left at the old place, the new list C stayed empty, and
    # every farm club's players went to one list at address 0 (in a Be a Pro career every AHL club had the same 38
    # players, its own past 40 were lost, and junior clubs got AHL rows: documentation/game/bagm-32-teams.md).
    imm(0x82AFC42C, "addi r30,r3,768", LIST_C - 4, LIST_C_NEW - 4, "list C: its farm clubs' objects at the new place"),
    count(0x82AFC430, "li r31,30", 30, 32, "list C: an object for each of 32 farm clubs"),
    imm(0x82B3F3D0, "addi r29,r31,768", LIST_C - 4, LIST_C_NEW - 4, "list C: the farm set-up frees its objects, new place"),
    imm(0x82B3BCB4, "addi r11,r29,193", 193, LIST_C_NEW // 4, "list C, new place"),
    count(0x82B3EA30, "addi r11,r3,-30", -30, -32, "farm key to farm place"),
    imm(0x82B3EA34, "addi r11,r11,193", 193, LIST_C_NEW // 4, "list C, new place"),
    count(0x82B3EF34, "addi r11,r3,-30", -30, -32, "farm key to farm place"),
    imm(0x82B3EF3C, "addi r11,r11,193", 193, LIST_C_NEW // 4, "list C, new place"),
]
STAGES["B"] = STAGE_B


# --- Stage N: the NHL competition, written in code (0x82A1E910; GM Connected builds its league with it) -------------
# Slots 0-29 and four divisions of 7 / 7 / 8 / 8. With 32: slots 0-31, Seattle (30) in Utah's (22) place in the
# Pacific and Vegas (31) as its 8th team, Utah the Central's 8th (the 2026-27 divisions). A team's key is its place.
STAGE_N = [
    count(0x82A1E984, "cmpwi cr6,r29,29", 29, 31, "the NHL list: slots 0-31"),
    count(0x82A1E98C, "li r11,22", 22, 30, "Pacific: Seattle (30) in Utah's (22) place"),
    count(0x82A1E9CC, "li r4,7", 7, 8, "Pacific: 8 teams"),
    before(0x82A1E9CC, "li r4,7", "if (nhl_gmc32) REX_STORE_U32(ctx.r1.u32 + 108, 31);", "Pacific: Vegas (31) 8th"),
    count(0x82A1EA10, "li r4,7", 7, 8, "Central: 8 teams"),
    before(0x82A1EA10, "li r4,7", "if (nhl_gmc32) REX_STORE_U32(ctx.r1.u32 + 108, 22);", "Central: Utah (22) 8th"),
]
STAGES["N"] = STAGE_N

# --- Stage L: the farm league, written in code (0x82A1EE18): AHL slots 32-61 in four divisions, then each slot
# mapped to its farm place (slot - 32). With 32 it lists numbers 32-63; 62 / 63 are Seattle's and Vegas's farm
# clubs (Coachella Valley, Henderson: GM Connected's league has them under those keys), the 8th clubs of the two
# divisions of 7 (Pacific 13, North 11), and farm places 30 / 31.
STAGE_L = [
    count(0x82A1EE88, "cmpwi cr6,r31,61", 61, 63, "farm list: numbers 32-63"),
    count(0x82A1EF3C, "li r4,7", 7, 8, "farm Pacific: 8 clubs"),
    before(0x82A1EF3C, "li r4,7", "if (nhl_gmc32) REX_STORE_U32(ctx.r1.u32 + 108, nhl_gmc32_offline ? 234 : 62);",
           "farm Pacific: Coachella Valley 8th (the roster's slot 234 offline, key 62 in GM Connected)"),
    count(0x82A1F00C, "li r4,7", 7, 8, "farm North: 8 clubs"),
    before(0x82A1F00C, "li r4,7", "if (nhl_gmc32) REX_STORE_U32(ctx.r1.u32 + 108, nhl_gmc32_offline ? 235 : 63);",
           "farm North: Henderson 8th (the roster's slot 235 offline, key 63 in GM Connected)"),
    count(0x82A1F068, "cmpwi cr6,r31,61", 61, 63, "farm places 0-31"),
    # numbers 62 / 63 are GM Connected's keys of the two clubs; an offline league lists the roster's slots
    # (62 / 63 are Brynas and Djurgarden): Coachella Valley 234, Henderson 235
    replace(0x82A1EE78, "mr r4,r31", "ctx.r4.u64 = nhl_gmc32_offline && ctx.r31.s32 >= 62 ? ctx.r31.u64 + 172 : ctx.r31.u64;",
            "farm list: Coachella Valley / Henderson are the roster's 234 / 235 offline"),
    replace(0x82A1F058, "mr r4,r31", "ctx.r4.u64 = nhl_gmc32_offline && ctx.r31.s32 >= 62 ? ctx.r31.u64 + 172 : ctx.r31.u64;",
            "farm places: Coachella Valley / Henderson (234 / 235 offline) are places 30 / 31"),
]
STAGES["L"] = STAGE_L

# --- Stage C / M: team numbers ("keys"). NHL keys 0-29 and the farm league's 30-59 become 0-31 and 32-63 (a farm
# key - 32 is its farm place); every "60 league teams" becomes 64.
STAGE_C = [
    count(0x82974F28, "cmpwi cr6,r3,30", 30, 32, "is NHL team: keys 0-31"),
    count(0x82AFC3C0, "cmpwi cr6,r4,60", 60, 64, "a club's farm team: league keys below 64"),
    count(0x82AFBF0C, "cmpwi cr6,r31,30", 30, 32, "list A: 32 teams' farm keys"),
    imm(0x82AFBEEC, "addi r30,r29,516", 516, LIST_A_NEW - 4, "list A, new place (stwu fills from +4)"),
    imm(0x82AE9D30, "cmplwi cr6,r11,30", 30, "nhl_team_sort_limit(GMC32(30, 32))",
        "team lists' order: NHL teams first (32 with the 32-team roster, or a mod patch's number)"),
    imm(0x82AE9D3C, "cmplwi cr6,r10,30", 30, "nhl_team_sort_limit(GMC32(30, 32))",
        "team lists' order: NHL teams first (32 with the 32-team roster, or a mod patch's number)"),
    imm(0x82AE9D44, "cmplwi cr6,r11,30", 30, "nhl_team_sort_limit(GMC32(30, 32))",
        "team lists' order: NHL teams first (32 with the 32-team roster, or a mod patch's number)"),
    imm(0x82AE9D50, "cmplwi cr6,r11,30", 30, "nhl_team_sort_limit(GMC32(30, 32))",
        "team lists' order: NHL teams first (32 with the 32-team roster, or a mod patch's number)"),
    count(0x82AF8658, "cmpwi cr6,r30,60", 60, 64, "GM Connected: ask for league teams 0-63"),
    count(0x82AF8690, "cmpwi cr6,r11,30", 30, 32, "GM Connected: at least 32 teams"),
    count(0x831F9D84, "cmpwi cr6,r31,29", 29, 31, "GM Connected: NHL teams 0-31"),
    count(0x831F9DC4, "li r31,30", 30, 32, "GM Connected: farm teams from 32"),
    count(0x831F9E08, "cmpwi cr6,r31,59", 59, 63, "GM Connected: farm teams to 63"),
    count(0x831FA298, "cmpwi cr6,r27,120", 120, 128, "Team Select panels: 32 teams (4 bytes each)"),
    count(0x831C1824, "cmpwi cr6,r31,60", 60, 64, "GM Connected: league teams 0-63"),
    count(0x831C1A34, "cmpwi cr6,r31,60", 60, 64, "GM Connected: league teams 0-63"),
    count(0x831C2000, "cmpwi cr6,r31,60", 60, 64, "GM Connected: league teams 0-63"),
    count(0x831C21A8, "cmpwi cr6,r31,60", 60, 64, "GM Connected: league teams 0-63"),
    count(0x82AF9414, "cmpwi cr6,r31,30", 30, 32, "salary cap: 32 teams"),
    count(0x829CCAFC, "addi r5,r29,30", 30, 32, "farm key of NHL team k: k + 32"),
    count(0x829CCB10, "cmpwi cr6,r29,30", 30, 32, "32 NHL teams"),
    count(0x82A1A270, "cmpwi cr6,r4,30", 30, 32, "an NHL team: keys 0-31"),
    count(0x82B4E870, "cmpwi cr6,r31,30", 30, 32, "an NHL team: keys 0-31"),
    count(0x82B5DAAC, "cmpwi cr6,r31,30", 30, 32, "an NHL team: keys 0-31"),
    count(0x83175900, "cmpwi cr6,r31,30", 30, 32, "an advance's end: every NHL team's salary record (32)"),
    count(0x8317499C, "cmpwi cr6,r31,60", 60, 64, "an advance: the rosters of league teams 0-63"),
    # the list's 32 ids fill 480-607(r1) of the 2800-byte frame (608 is the next thing on it)
    count(0x831749E0, "li r11,30", 30, 32, "an advance: the strategies of NHL teams 0-31 (teamstrategy/list)"),
    count(0x83174A28, "li r6,30", 30, 32, "an advance: the strategies of NHL teams 0-31 (teamstrategy/list)"),
    count(0x83172AEC, "cmpwi cr6,r31,30", 30, 32, "an advance's end: the season stats of NHL teams 0-31"),
    count(0x83172B8C, "cmpwi cr6,r31,30", 30, 32, "an advance's end: the season stats of the 32 AHL clubs (list A)"),
]
STAGES["C"] = STAGE_C


# --- Stage K / U: the draft. The draft object (*0x83BDC408, made by 0x82B74D98) keeps round 1's order (+316),
# the later rounds' (+320) and the number of teams (+336). 0x82B741E8 makes a new draft: the team count (30), the
# lottery (the 14 worst teams that missed the playoffs into r1+384, from the last place up; a draw among them with
# the 2014 odds; the winner first), the 16 playoff teams' records (r1+96, 12 bytes each) picking after them, and
# posts the 30 picks a round (0x82A2ED68 -> team/N/draftpick/update). With 32 teams 16 miss the playoffs: all 16 go
# into r1+384 (64 bytes, the query object starts at r1+448) and pick 1-16 (the draw among the worst 14, picks 15 and
# 16 by their records), the playoff teams 17-32. The CPU draft (0x82B6F488) makes 7 x 30 picks (each through
# 0x82B686C8 -> draftpick/update); the new year's picks (0x82A356F0: GM Connected posts draftpick/add for every
# team and round) and a league's set-up (0x82A1CC78) number a year's picks (year mod 6) x 210 + pick, which the
# 32-team template numbers x 224 (tools/content/gmc_template32.py).
STAGE_K = [
    count(0x82B74248, "li r11,30", 30, 32, "draft: 32 teams"),
    count(0x82B744E8, "li r31,29", 29, 31, "draft lottery: from the last of 32 up"),
    count(0x82B74534, "cmpwi cr6,r30,14", 14, 16, "draft lottery: all 16 teams that missed the playoffs"),
    count(0x82B74548, "li r10,14", 14, 16, "draft: later rounds' order of all 16"),
    count(0x82B74754, "cmpwi cr6,r30,30", 30, 32, "draft: playoff teams among 32"),
    count(0x82B74CCC, "li r10,14", 14, 16, "draft: round 1's picks 1-16"),
    count(0x82B74CF4, "li r11,56", 56, 64, "draft: the playoff teams pick 17-32"),
    count(0x82B74D68, "li r7,30", 30, 32, "draft: post 32 picks a round"),
    # The order goes by the standings query (ranks 0-31, best first) and its "in the playoffs" stat (137):
    # the lottery takes the worst teams without it, the playoff teams pick after them. In GM Connected
    # that stat is set for one team at most once the playoffs are over (the league has no such field):
    # the lottery got the 16 worst teams, the playoff teams' 16 places one team and stack garbage, and the
    # order's post (0x82A2ED68) wrote past its table and crashed. In GM Connected the 16 worst teams of
    # the standings are the lottery's and the 16 best pick 17-32 (in the game's own order of them).
    replace(0x82B74514, "bne cr6,0x82b74540",
            "if (!(nhl_gmc32 && !nhl_gmc32_offline) && !ctx.cr6.eq) goto loc_82B74540;",
            "GM Connected's draft lottery: the 16 worst teams of the standings"),
    replace(0x82B74778, "beq cr6,0x82b747f4",
            "if (!(nhl_gmc32 && !nhl_gmc32_offline) && ctx.cr6.eq) goto loc_82B747F4;",
            "GM Connected's draft: the 16 best teams of the standings pick 17-32"),
    # Older services made all the picks one tick early. The game clears each
    # playerIndex as it builds the board. Check the service array before that.
    before(0x82B4D134, "lis r11,4095",
           "nhl::gmc::draftAlreadyMade = nhl::gmc::DraftComplete(base, ctx.r1.u32 + 80, ctx.r3.u32);",
           "remember a complete set of picks before the board clears playerIndex"),
    before(0x82B6F4BC, "bl 0x82b57038", "nhl::gmc::draftAlreadyMade = false;",
           "only consider picks read in this board rebuild"),
    before(0x82B6F4F0, "cmplwi cr6,r29,0", "if (ctx.r29.u32 && nhl::gmc::draftAlreadyMade) goto draft_done;",
           "a league already drafted by the service must not award a second class"),
    before(0x82B6F510, "bl 0x8289f270", "draft_done:", "run normal post-draft processing"),
    count(0x82B6F4EC, "li r28,210", 210, 224, "CPU draft: 7 x 32 picks"),
    count(0x82B6AAF0, "li r4,30", 30, 32, "a team flag per team (r1+160, room for 32 before r1+192)"),
    count(0x82A35738, "mulli r26,r11,210", 210, 224, "new year's picks: (year mod 6) x 224"),
    count(0x82A358B0, "cmpwi cr6,r31,30", 30, 32, "new year's picks: 32 teams"),
    count(0x82A35978, "cmpwi cr6,r30,30", 30, 32, "GM Connected: the new year's picks of 32 teams (draftpick/add)"),
    count(0x82A1CD14, "mulli r26,r11,210", 210, 224, "a league's set-up: picks (year mod 6) x 224"),
    count(0x82A1CFB4, "cmpwi cr6,r31,30", 30, 32, "a league's set-up: picks of 32 teams"),
    count(0x83139B00, "cmpwi cr6,r28,30", 30, 32, "GM Connected: every team's draft list (draftlist/list, 32 teams)"),
    count(0x82B7010C, "cmpwi cr6,r29,30", 30, 32, "the draft lists (draft priorities) of 32 teams (draftlist/add)"),
    # The draft board (0x82B57038, from the draft day screens) rebuilds the draft from the year's picks
    # (0x82B4D060): it set the team count back to 30 and made the two orders and, after it, the seven rounds'
    # tables (+348..+372) for 30, while a new draft (0x82B741E8) made 32 and the picks (0x82B686C8,
    # 0x82B629F0) index the rounds' tables by overall pick mod the count. Whichever came last, a pick wrote 8 bytes
    # past a 120-byte table: the heap blocks after them (the league event log's listeners, the allocator's free
    # lists) were overwritten on draft day in every offline 32-team league (2026-12-08 crash reports: 15 of 41).
    count(0x82B4D0BC, "li r10,30", 30, 32, "draft board's rebuild from the picks: 32 teams"),
    count(0x82B4D2A4, "cmpwi cr6,r10,30", 30, 32, "a team's place in a draft order of 32"),
]
STAGES["K"] = STAGE_K

# --- The mode switch: an offline league's set-up (its NHL list written in code) turns 32-team mode off. --------
STAGE_MODE = [
    before(0x82A731E0, "mflr r12", "nhl_gmc32_series(ctx.r3.u32);",
           "the front end opens a mode: GM Connected's series (kind 5) and, with the 32-team roster, the offline "
           "modes' have 32 NHL teams"),
    before(0x82B28FB0, "mflr r12", "nhl_gmc32_setup(base, 0x82B28FB0, uint32_t(ctx.lr), ctx.r3.u32);",
           "a league is set up"),
    before(0x82B3DFC8, "mflr r12", "nhl_gmc32_setup(base, 0x82B3DFC8, uint32_t(ctx.lr), ctx.r3.u32);",
           "a league is set up"),
]
STAGES["mode"] = STAGE_MODE


# --- Stage G: CNHLSeries::GetTeamIDsForDivisionId (0x82A783D8, the team pickers: GM Connected's Team Select) -----
# It copies the division's teams onto its stack, 200 bytes each, room for 30 right under its saved registers: two
# more teams would write over them. The frame grows by two teams.
STAGE_G = [
    imm(0x82A783E4, "stwu r1,-6160(r1)", -6160, -6560, "team picker: room for 32 teams on the stack"),
    imm(0x82A786A4, "addi r1,r1,6160", 6160, 6560, "team picker: give the bigger frame back"),
]
STAGES["G"] = STAGE_G


# --- GM Connected's Team Select (0x831FA2E0): its teams are a list written in code, 0, 2-29, 1 (Anaheim first,
# Winnipeg in slot 1 last). With 32: 0, 2-31, 1 (Seattle and Vegas after Washington).
STAGE_TEAM_SELECT = [
    # GM Connected's own code (it is made before the front end opens GM Connected's series): always 32
    imm(0x831FA378, "li r28,28", 28, 30, "Team Select: teams 2-31"),
]
STAGES["team select"] = STAGE_TEAM_SELECT


# --- A league day's teams (0x82B78AD8, run by every advance): a byte per team at r1+176 (30), and the teams that
# play that day, up to 30 words at r1+336 right under its saved registers (r1+456). With 32 teams the list ran past
# 30 and wrote team 31 over the saved r20, the advance's calendar: every advance of a 32-team league was undone.
# The frame grows by 0x80, every list holds 32.
STAGE_DAY_TEAMS = [
    imm(0x82B78AE0, "stwu r1,-560(r1)", -560, -688, "a day's teams: 0x80 bytes more stack"),
    imm(0x82B78E98, "addi r1,r1,560", 560, 688, "a day's teams: give the bigger frame back"),
    imm(0x82B78BAC, "li r11,30", 30, 32, "a day's teams: clear a byte for 32 teams"),
    imm(0x82B78C94, "li r6,30", 30, 32, "a day's teams: up to 32 teams"),
    imm(0x82B78D4C, "li r11,30", 30, 32, "a day's teams: clear 32 words"),
    imm(0x82B78D68, "li r6,30", 30, 32, "a day's teams: up to 32 teams"),
]
STAGES["day teams"] = STAGE_DAY_TEAMS


# --- Stage E: the calendar loader (0x82A0DB08) takes a league's team count from 0x82A07C78 (30 for the NHL kinds)
# and reads every game whose home team is at or above it as the All-Star game (0x82A0E0C4): Vegas's and Seattle's
# home games became an empty All-Star game and the advance's simulation never ended.
STAGE_E = [
    count(0x82A07C7C, "li r11,30", 30, 32, "calendar loader: 32 NHL teams (a home team past them is the All-Star game)"),
    count(0x82A07CB4, "li r11,30", 30, 32, "calendar loader: 32 NHL teams (a home team past them is the All-Star game)"),
]
STAGES["E"] = STAGE_E


# --- Stage P: roster upkeep. Loops of the league's daily work over NHL teams 0-29 and "an NHL team is below 30":
# Seattle's and Vegas's rosters and lines were never checked, and a game of theirs ran short of players for ever.
STAGE_P = [
    count(0x82B4136C, "cmpwi cr6,r30,30", 30, 32, "daily roster and line check: 32 NHL teams"),
    count(0x82BE04A0, "cmpwi cr6,r30,30", 30, 32, "teams to load: 32 NHL teams"),
    count(0x829CA6F0, "cmpwi cr6,r3,30", 30, 32, "an NHL team: keys 0-31"),
    count(0x829CA70C, "cmpwi cr6,r31,30", 30, 32, "32 NHL teams"),
    count(0x829A88AC, "cmpwi cr6,r11,30", 30, 32, "roster clean-up: an NHL team, keys 0-31"),
    count(0x829B1A24, "cmpwi cr6,r11,30", 30, 32, "an NHL team: keys 0-31"),
    count(0x829AC228, "cmpwi cr6,r26,30", 30, 32, "an NHL team: keys 0-31"),
    count(0x82A6CCBC, "cmpwi cr6,r26,30", 30, 32, "an NHL team: keys 0-31"),
    count(0x82B8EB60, "cmpwi cr6,r25,30", 30, 32, "an NHL team: keys 0-31"),
    count(0x82B95790, "cmpwi cr6,r5,30", 30, 32, "an NHL team: keys 0-31"),
]
STAGES["P"] = STAGE_P


# --- The team cache (*0x83BC7188, 92 bytes, made at 0x82A142D0): a "players loaded" flag per organisation at +60,
# for -1 (free agents) and keys 0-29, and the loader asks for the next one not loaded among those 31: Seattle's and
# Vegas's players were never loaded, their rosters came up empty, an advance wrote them back empty and their games
# never ended. The cache grows by 4 bytes and keeps 33 flags.
STAGE_TEAM_CACHE = [
    imm(0x82A14308, "li r3,92", 92, 96, "team cache: flags for keys -1-31"),
    imm(0x82A13B70, "li r10,31", 31, 33, "team cache: clear 33 flags"),
    imm(0x82A13834, "li r10,31", 31, 33, "team cache: clear 33 flags"),
    imm(0x82A14B08, "li r10,31", 31, 33, "team cache: clear 33 flags"),
    imm(0x82A079F8, "cmpwi cr6,r11,31", 31, 33, "team cache: the next organisation to load among -1-31"),
]
STAGES["team cache"] = STAGE_TEAM_CACHE


# --- A league's load (0x82B4A540): after the NHL teams it loads the other league teams' rosters up to key 59
# (0x82B4B704 / 0x82B4B7D8): 64 with 32 NHL and 32 AHL teams.
STAGE_LOAD = [
    count(0x82B4B704, "cmpwi cr6,r21,60", 60, 64, "league load: the league's teams up to key 63"),
    count(0x82B4B7D8, "cmpwi cr6,r30,60", 60, 64, "league load: the league's teams up to key 63"),
]
STAGES["load"] = STAGE_LOAD


# --- Stage M: 64 league teams. 0x82B2D740 (a league's team table, *(league + 80)): 60 words by key, built from two
# stack lists of 30 (NHL teams at r1+544, their farm clubs at r1+784, 8 bytes each, right under its saved registers):
# with 32 the NHL list ran into the farm list. The frame grows by 0x80, the farm list moves to r1+800, the table holds
# 64 and its loops count 32 NHL and 32 farm clubs (keys 32-63). The other "key below 60" checks become 64.
STAGE_M = [
    imm(0x82B2D748, "stwu r1,-1120(r1)", -1120, -1248, "league team table: 0x80 bytes more stack"),
    imm(0x82B2DCC8, "addi r1,r1,1120", 1120, 1248, "league team table: give the bigger frame back"),
    imm(0x82B2DA88, "addi r30,r1,788", 788, 804, "league team table: the farm list at r1+800"),
    imm(0x82B2DC04, "addi r10,r1,784", 784, 800, "league team table: the farm list at r1+800"),
    imm(0x82B2DB88, "addi r3,r1,784", 784, 800, "league team table: sort the farm list where it is now"),
    count(0x82B2DB6C, "li r4,30", 30, 32, "league team table: sort 32 NHL teams"),
    count(0x82B2DB84, "li r4,30", 30, 32, "league team table: sort 32 farm clubs"),
    imm(0x82B2D780, "li r3,240", 240, 256, "league team table: 64 keys"),
    imm(0x82B2D78C, "li r10,60", 60, 64, "league team table: clear 64 keys"),
    count(0x82B2D890, "cmpwi cr6,r31,30", 30, 32, "league team table: 32 NHL teams"),
    count(0x82B2D9B0, "cmpwi cr6,r29,30", 30, 32, "league team table: 32 NHL teams"),
    count(0x82B2D9F4, "li r31,30", 30, 32, "league team table: farm clubs from key 32"),
    count(0x82B2D9F8, "li r30,30", 30, 32, "league team table: 32 farm clubs"),
    count(0x82B2DA84, "li r28,30", 30, 32, "league team table: farm clubs from key 32"),
    count(0x82B2DA8C, "li r26,30", 30, 32, "league team table: 32 farm clubs"),
    count(0x82B2DC58, "cmpwi cr6,r31,30", 30, 32, "league team table: an NHL key below 32"),
    count(0x82B2DC70, "cmpwi cr6,r30,30", 30, 32, "league team table: a farm key from 32"),
    count(0x82B2DC78, "cmpwi cr6,r30,60", 60, 64, "league team table: a farm key below 64"),
    count(0x82B34778, "cmpwi cr6,r30,60", 60, 64, "league team table: keys below 64"),
    count(0x82A1A21C, "cmpwi cr6,r30,60", 60, 64, "league keys below 64"),
    count(0x82A1AF6C, "cmpwi cr6,r10,60", 60, 64, "league keys below 64"),
    count(0x82A1AFDC, "cmpwi cr6,r10,60", 60, 64, "league keys below 64"),
    count(0x82A4899C, "cmpwi cr6,r29,60", 60, 64, "a farm team: keys below 64"),
    count(0x82B07C74, "cmpwi cr6,r31,60", 60, 64, "look through league keys 0-63"),
    count(0x82B68818, "cmpwi cr6,r11,60", 60, 64, "league keys below 64"),
    count(0x82B699BC, "cmpwi cr6,r31,60", 60, 64, "league keys below 64"),
    count(0x82B85930, "cmpwi cr6,r30,60", 60, 64, "the All-Star teams are keys 64 / 65"),
    count(0x82B85938, "cmpwi cr6,r30,61", 61, 65, "the All-Star teams are keys 64 / 65"),
]
STAGES["M"] = STAGE_M


# --- Stage P/H, more: roster upkeep loops over NHL teams 0-29 and "an NHL team is a key below 30" (Seattle and
# Vegas lost their rosters in an advance's clean-up), the staff counts (stage H), list A's other filler.
STAGE_P2 = [
    count(0x82B52520, "cmplwi cr6,r11,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82B87A7C, "cmplwi cr6,r11,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82B3DDF8, "cmpwi cr6,r31,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82B50FB4, "cmpwi cr6,r31,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82B5B900, "cmpwi cr6,r4,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82B76364, "cmpwi cr6,r31,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82B8F104, "cmpwi cr6,r4,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82B98C44, "cmpwi cr6,r3,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82A4B914, "cmpwi cr6,r30,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82AFBF8C, "cmpwi cr6,r11,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82B0C258, "cmpwi cr6,r31,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82B0C2DC, "cmpwi cr6,r31,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82A4422C, "cmpwi cr6,r24,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82B2166C, "cmpwi cr6,r28,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82B2178C, "cmpwi cr6,r30,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82B28734, "cmpwi cr6,r29,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82B3F37C, "cmpwi cr6,r29,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82B3F598, "cmpwi cr6,r30,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82B66408, "cmpwi cr6,r30,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82B66530, "cmpwi cr6,r31,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82A1CFB4, "cmpwi cr6,r31,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82A358B0, "cmpwi cr6,r31,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82A35978, "cmpwi cr6,r30,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    count(0x82B607A8, "cmpwi cr6,r28,30", 30, 32, "an NHL team (keys 0-31) / 32 NHL teams"),
    imm(0x82B606DC, "li r3,360", 360, 384, "staff counts: room for 32 teams"),
    imm(0x82B606E8, "li r4,360", 360, 384, "staff counts: clear 32 teams"),
    imm(0x82B0C230, "addi r30,r29,516", 516, 22272, "list A, new place (stwu fills from +4)"),
]
STAGES["P2"] = STAGE_P2


# --- Stage ADV: a GM Connected advance's roster clean-up (sub_831726F8) and the steps around it stopped at team 29:
# Seattle's and Vegas's CPU clubs got no signings, call-ups, lines or roster posts. The advance's own object is 80
# bytes with a changed flag per team at +48; +78 / +79 were padding, so 32 flags fit where they are.
STAGE_ADV = [
    count(0x83172C08, "cmpwi cr6,r23,30", 30, 32, "advance clean-up: 32 teams"),
    count(0x83172C44, "li r6,30", 30, 32, "advance clean-up: the progress text's total"),
    count(0x8317485C, "li r11,30", 30, 32, "advance: clear 32 changed flags"),
    count(0x8316EA08, "li r11,30", 30, 32, "advance: clear 32 changed flags"),
    count(0x83170DF8, "cmpwi cr6,r11,30", 30, 32, "advance: a changed flag of teams 0-31"),
    count(0x831741A4, "cmpwi cr6,r10,30", 30, 32, "advance: a changed flag of teams 0-31"),
    count(0x83171BE0, "cmpwi cr6,r31,30", 30, 31, "advance, RFA offers: the last NHL key is 31 (bgt)"),
    count(0x83171BF8, "cmpwi cr6,r28,30", 30, 31, "advance, RFA offers: the last NHL key is 31 (bgt)"),
    count(0x83171FA4, "cmpwi cr6,r11,30", 30, 32, "advance, RFA offers: teams 0-31"),
    count(0x83159C00, "cmpwi cr6,r28,30", 30, 32, "advance clean-up: save 32 teams' roster states"),
]
STAGES["ADV"] = STAGE_ADV


# --- Stage LINES (#448): the advance's clean-up keeps a club's lines only when nothing in its roster changed and the
# lines state (sub_82B7D9E8) is 6; anything else has the CPU build new ones (sub_82B9AAC0), a GM's club included.
# State 5 is 6 with other letters than one C and two As, which the check before a GM's game (sub_831A3360) accepts too.
# So a club with a human GM (the lines object's +452) and no roster problem keeps lines in state 5 or 6: every slot
# holds a dressed, healthy player, with 18 skaters and 2 goalies dressed. The lines object reads the roster the
# clean-up has just changed (one copy a team, sub_82B61C80), so a dressed player who left or got hurt still means new
# lines. Not while a league is being set up (the calendar's +96), nor with rosters off (r1+84), when 6 means nothing.
STAGES["LINES"] = [
    before(0x83173750, "cmplwi cr6,r24,0",
           "if (nhl_gmc32 && !nhl_gmc32_offline && !REX_LOAD_U8(ctx.r28.u32 + 96) && REX_LOAD_U8(ctx.r1.u32 + 84) &&\n"
           "    REX_LOAD_U8(ctx.r1.u32 + 544 + 452)) {\n"
           "  ctx.r3.u64 = ctx.r29.u64;\n"
           "  ctx.r4.u64 = ctx.r23.u64;\n"
           "  ctx.lr = 0x83173738;\n"
           "  sub_82B5F9B0(ctx, base);\n"
           "  if (!ctx.r3.u32) {\n"
           "    ctx.r3.s64 = ctx.r1.s64 + 544;\n"
           "    ctx.lr = 0x83173748;\n"
           "    sub_82B7D9E8(ctx, base);\n"
           "    nhl_gmc32_note(0x83173750, ctx.r23.u32, ctx.r3.u32);\n"
           "    if (ctx.r3.s32 >= 5) goto loc_83173788;\n"
           "  }\n"
           "}", "a GM's valid lines are kept"),
]


# --- Stage GMREC: a team's GM record (the league's gmdata table, *0x83BDEB00: +4 rows of 104 bytes, +12 the count
# loaded). Its getter gave rows from 30 up the last one's (29), so Seattle and Vegas had another team's GM. A save
# made before the wider table holds 30 rows: the bound is the table's own count, and a row past it is not written.
STAGE_GMREC = [
    replace(0x82BED070, "blt cr6,0x82bed078",
            "if (nhl_gmc32 ? ctx.r31.s32 < int32_t(REX_LOAD_U32(ctx.r29.u32 + 12)) : ctx.cr6.lt) goto loc_82BED078;",
            "GM record: a row the table holds"),
    replace(0x82BED074, "li r31,29",
            "ctx.r31.s64 = nhl_gmc32 && REX_LOAD_U32(ctx.r29.u32 + 12) ? int32_t(REX_LOAD_U32(ctx.r29.u32 + 12)) - 1\n"
            "    : nhl_gmc32 ? 0 : 29;", "GM record: else the last row the table holds"),
    before(0x82BED0A0, "mflr r12",
           "if (nhl_gmc32 && REX_LOAD_U32(ctx.r4.u32 + 0) >= REX_LOAD_U32(ctx.r3.u32 + 12)) {\n"
           "  ctx.r3.s64 = 1;\n"
           "  return;\n"
           "}", "GM record: no write past the rows the table holds"),
]
STAGES["GMREC"] = STAGE_GMREC


# --- Stage FLAGS: per-team flags cleared or counted for 30 teams. Both arrays of the object 0x82B58AC0 makes (+9952,
# +9988) have 32 bytes before the next field, so its constructor clears 32 in every mode.
STAGE_FLAGS = [
    count(0x82B77540, "li r10,30", 30, 32, "per-team flags: clear 32"),
    count(0x82B775C0, "li r10,30", 30, 32, "per-team flags: clear 32"),
    imm(0x82B58C14, "li r10,30", 30, 32, "per-team flags at +9952: clear 32"),
    imm(0x82B58C34, "li r10,30", 30, 32, "per-team flags at +9988: clear 32"),
    count(0x82B6018C, "li r10,30", 30, 32, "per-team flags on the stack (32 bytes): clear 32"),
]
STAGES["FLAGS"] = STAGE_FLAGS


# --- Stage TRACK: a career's per-team bytes (*(tracker + 4) + 0x30000 + 9744 best playoff round, 11073 interest,
# 11103 best interest level, 11133 interest level, 11329 cups) are 30 long and packed against other saved fields.
# Seattle's (30) and Vegas's (31) are in the saved block's unused tail: nhl_bagm32_track (offline/franchise/bagm32.cpp)
# gives a byte's address. Two lists in the tracker itself (not saved) are too short for 32 as well: the teams by cups
# (30 bytes at +8234) and by interest (34 words at +8828: 29 teams and 5 headers). They move behind the object,
# which gets 192 bytes more: cups at +9224, interest at +9256 (40 words).
_TRACK_WHY = "career tracker: 32 teams' bytes"


def _track_store(addr, asm, value, field, team, block):
    return replace(addr, asm, f"if (const uint32_t at = nhl_bagm32_track(base, {block}, {field}, {team}, 1)) "
                              f"REX_STORE_U8(at, ctx.{value}.u8);", _TRACK_WHY)


def _track_load(addr, asm, to, field, team, block):
    return replace(addr, asm, f"ctx.{to}.u64 = REX_LOAD_U8(nhl_bagm32_track(base, {block}, {field}, {team}, 0));", _TRACK_WHY)


_TRACKED = "REX_LOAD_U32(ctx.r31.u32 + 4)"  # the tracker in r31
STAGE_TRACK = [
    imm(0x82B8D6EC, "li r3,9224", 9224, 9224 + 192, "career tracker: room for the two lists of 32 teams"),
    before(0x82B9DF20, "lwz r10,4(r31)", f"if (nhl_gmc32) nhl_bagm32_track_reset(base, {_TRACKED});", _TRACK_WHY),
    # the best playoff round and the cups
    _track_store(0x82B9D968, "stbx r28,r11,r10", "r28", 9744, "ctx.r4.u32", _TRACKED),
    replace(0x82B9DA84, "ble cr6,0x82b9daa4",
            "if (!ctx.cr6.gt || (nhl_gmc32 && ctx.r26.u32 >= 32)) goto loc_82B9DAA4;", "career tracker: no byte for a farm club"),
    after(0x82B9DA94, "addi r10,r10,11329", f"ctx.r10.u64 = nhl_bagm32_track(base, {_TRACKED}, 11329, ctx.r26.u32, 0);", _TRACK_WHY),
    _track_store(0x82B82C9C, "stbx r9,r11,r10", "r9", 9744, "ctx.r4.u32", "REX_LOAD_U32(ctx.r3.u32 + 4)"),
    # the teams by cups
    count(0x82B8497C, "li r9,30", 30, 32, _TRACK_WHY),
    _track_load(0x82B849A4, "lbzx r9,r9,r29", "r9", 11329, "ctx.r11.u32 - 1", "ctx.r8.u32"),
    count(0x82B849B0, "addi r30,r31,8234", 8234, 9224, "career tracker: the longer list"),
    count(0x82B849B4, "li r6,30", 30, 32, _TRACK_WHY),
    _track_load(0x82B849D8, "lbzx r11,r11,r29", "r11", 11329, "ctx.r11.u32 - ctx.r10.u32", "ctx.r10.u32"),
    count(0x82B849E8, "cmpwi cr6,r3,30", 30, 32, _TRACK_WHY),
    count(0x82B84A18, "lbz r30,8234(r11)", 8234, 9224, "career tracker: the longer list"),
    _track_load(0x82B84A48, "lbzx r5,r11,r10", "r5", 11329, "ctx.r30.u32", _TRACKED),
    # a new career's interest
    after(0x82B81E84, "addi r11,r11,-1", "if (nhl_gmc32 && ctx.r4.u32 >= 30) goto loc_82B81EC0;",
          "career tracker: the related clubs' table has 30 rows"),
    _track_store(0x82B82D04, "stbx r25,r11,r27", "r25", 11133, "ctx.r30.u32", _TRACKED),
    _track_store(0x82B82D10, "stbx r25,r11,r28", "r25", 11103, "ctx.r30.u32", _TRACKED),
    _track_store(0x82B82D1C, "stbx r25,r11,r29", "r25", 11073, "ctx.r30.u32", _TRACKED),
    _track_store(0x82B82D50, "stbx r10,r11,r29", "r10", 11073, "ctx.r26.u32", _TRACKED),
    _track_store(0x82B82D5C, "stbx r9,r11,r28", "r9", 11103, "ctx.r26.u32", _TRACKED),
    _track_store(0x82B82D68, "stbx r9,r11,r27", "r9", 11133, "ctx.r26.u32", _TRACKED),
    count(0x82B82D70, "cmpwi cr6,r26,30", 30, 32, _TRACK_WHY),
    # the interest's readers
    count(0x82B843E0, "li r11,30", 30, 32, _TRACK_WHY),
    _track_load(0x82B8440C, "lbzx r6,r11,r9", "r6", 11133, "ctx.r10.u32", "ctx.r8.u32"),
    _track_load(0x82B84424, "lbzx r11,r11,r6", "r11", 11103, "ctx.r10.u32", "ctx.r8.u32"),
    _track_load(0x82B84438, "lbzx r11,r11,r9", "r11", 11133, "ctx.r10.u32", "ctx.r8.u32"),
    _track_load(0x82B84468, "lbzx r11,r11,r10", "r11", 11133, "ctx.r4.u32", "REX_LOAD_U32(ctx.r3.u32 + 4)"),
    # the teams by interest
    count(0x82B8A990, "addi r11,r31,2207", 2207, 2314, "career tracker: the longer list"),
    count(0x82B8A99C, "addi r11,r31,2206", 2206, 2313, "career tracker: the longer list"),
    count(0x82B8A9A0, "li r10,30", 30, 32, _TRACK_WHY),
    _track_load(0x82B8A9C8, "lbzx r10,r10,r8", "r10", 11133, "ctx.r11.u32", "REX_LOAD_U32(ctx.r30.u32 + 4)"),
    count(0x82B8AA5C, "addi r11,r30,2207", 2207, 2314, "career tracker: the longer list"),
    count(0x82B8AA78, "addi r10,r11,2207", 2207, 2314, "career tracker: the longer list"),
    count(0x82B8AB10, "addi r11,r30,2207", 2207, 2314, "career tracker: the longer list"),
    _track_load(0x82B8AB80, "lbzx r11,r11,r10", "r11", 11073, "ctx.r30.u32", _TRACKED),
    # an event changes a club's interest
    _track_load(0x82B97B88, "lbzx r11,r11,r28", "r11", 11073, "ctx.r30.u32", _TRACKED),
    _track_load(0x82B97BB4, "lbzx r11,r11,r29", "r11", 11133, "ctx.r30.u32", _TRACKED),
    _track_store(0x82B97BD0, "stbx r3,r11,r29", "r3", 11133, "ctx.r30.u32", _TRACKED),
    _track_store(0x82B97BDC, "stbx r26,r11,r28", "r26", 11073, "ctx.r30.u32", _TRACKED),
    replace(0x82B97BE0, "beq cr6,0x82b97cc0",
            "if (ctx.cr6.eq || (nhl_gmc32 && ctx.r30.u32 >= 32)) goto loc_82B97CC0;",
            "career tracker: a farm club has no byte to compare with, so no change of interest to report"),
    _track_load(0x82B97BF4, "lbzx r11,r11,r10", "r11", 11103, "ctx.r30.u32", _TRACKED),
    # the player changes clubs
    _track_store(0x82B91B80, "stbx r3,r11,r9", "r3", 11073, "ctx.r30.u32", _TRACKED),
    _track_store(0x82B91B90, "stbx r10,r11,r7", "r10", 11103, "ctx.r30.u32", _TRACKED),
    _track_store(0x82B91BA0, "stbx r10,r11,r9", "r10", 11133, "ctx.r30.u32", _TRACKED),
]
STAGES["TRACK"] = STAGE_TRACK


# --- League service replies: a reply longer than its buffer is an error (three tries, then "error: connection").
# These buffers come from the heap for the one request. A goalie's player/<id>/info is up to 5,136 bytes and a dressed
# player's stats/player record about 360. GM Connected only (the league service's requests), every league size.
# rookies/list is read whole. A 1,385-prospect class already took 234,781 bytes on draft day,
# over 0x32000. Keep all fields (including zeroes) and leave room for later seasons.
STAGES["replies"] = [
    imm(0x82A324A8, "lis r10,3", 196608, 524288, "rookies/list: 0x82000 bytes with the following ori"),
    # sub_82B60848 clears 33,000 bytes at +3372. The temporary vector must still be freed in full.
    before(0x82A32528, "bne cr6,0x82a32508", "if (ctx.r29.u32 >= 1500) goto loc_82A3252C;",
           "rookies/list: keep the copy within 1,500 records of 22 bytes"),
    imm(0x82B2EA80, "li r10,5120", 5120, 16384, "player info: room for a goalie's reply"),
    imm(0x82B319A8, "mulli r11,r31,350", 350, 512, "player stats: room for each player's record"),
]

# Dev: GMC32_PROBES=<file of function addresses> logs which of them run (NHL_GMC32_PROBE=1).
import os  # noqa: E402
if os.environ.get("GMC32_NOTES"):  # dev: log the series object's making and dropping
    STAGES["notes"] = [
        before(0x82A732F8, "mflr r12", "nhl_gmc32_note(0x82A732F8, ctx.r3.u32, uint32_t(ctx.lr));"),
        before(0x83175858, "cmplwi cr6,r29,0", "nhl_gmc32_note(0x83175858, ctx.r29.u32, ctx.r11.u32);"),
        before(0x8317589C, "cmplw cr6,r11,r10", "nhl_gmc32_note(0x8317589C, ctx.r11.u32, ctx.r10.u32);"),
        before(0x83175894, "lwz r11,16(r20)", "nhl_gmc32_note(0x83175894, ctx.r20.u32, REX_LOAD_U32(0x83BDC000));"),
        before(0x83174898, "lwz r11,16(r20)", "nhl_gmc32_note(0x83174898, ctx.r20.u32, REX_LOAD_U32(ctx.r20.u32 + 16));"),
        before(0x83175728, "beq 0x831757f8", "nhl_gmc32_note(0x83175728, ctx.r29.u32, 0);"),
        before(0x83174A3C, "clrlwi. r11,r3,24", "nhl_gmc32_note(0x83174A3C, ctx.r20.u32, 0);"),
        before(0x83174A9C, "clrlwi. r11,r3,24", "nhl_gmc32_note(0x83174A9C, ctx.r20.u32, 0);"),
        before(0x83174EC4, "clrlwi. r11,r3,24", "nhl_gmc32_note(0x83174EC4, ctx.r20.u32, 0);"),
        before(0x83174F84, "clrlwi. r11,r3,24", "nhl_gmc32_note(0x83174F84, ctx.r20.u32, 0);"),
        before(0x83175020, "clrlwi. r11,r3,24", "nhl_gmc32_note(0x83175020, ctx.r20.u32, 0);"),
        before(0x831750BC, "clrlwi. r11,r3,24", "nhl_gmc32_note(0x831750BC, ctx.r20.u32, 0);"),
        before(0x83175158, "clrlwi. r11,r3,24", "nhl_gmc32_note(0x83175158, ctx.r20.u32, 0);"),
        before(0x831751F0, "clrlwi. r11,r3,24", "nhl_gmc32_note(0x831751F0, ctx.r20.u32, 0);"),
        before(0x83175330, "clrlwi. r11,r3,24", "nhl_gmc32_note(0x83175330, ctx.r20.u32, 0);"),
        before(0x8317549C, "clrlwi. r11,r3,24", "nhl_gmc32_note(0x8317549C, ctx.r20.u32, 0);"),
        before(0x831755B8, "clrlwi. r11,r3,24", "nhl_gmc32_note(0x831755B8, ctx.r20.u32, 0);"),
        before(0x8317566C, "clrlwi. r11,r3,24", "nhl_gmc32_note(0x8317566C, ctx.r20.u32, 0);"),
        before(0x83175714, "clrlwi. r11,r3,24", "nhl_gmc32_note(0x83175714, ctx.r20.u32, 0);"),
        before(0x8317532C, "bl 0x831726f8", "nhl_gmc32_note(0x8317532C, ctx.r1.u32, ctx.r20.u32);"),
        before(0x8295B7A8, "stw r3,668(r30)", "nhl_gmc32_note(0x8295B7A8, ctx.r3.u32, ctx.r28.u32);"),
        before(0x82940164, "stw r30,668(r31)", "nhl_gmc32_note(0x82940164, ctx.r30.u32, 0);"),
        before(0x82B09ED8, "mr r28,r3", "nhl_gmc32_note(0x82B09ED8, ctx.r3.u32, ctx.r11.u32);"),
        before(0x82B28E08, "bl 0x82997bf0", "nhl_gmc32_note(0x82B28E08, ctx.r25.u32, ctx.r22.u32);"),
        before(0x82B4B5A0, "cmpwi cr6,r21,0", "nhl_gmc32_note(0x82B4B5A0, ctx.r21.u32, 0);"),
        before(0x82A31110, "lwz r11,0(r26)", "nhl_gmc32_note(0x82A31110, ctx.r31.u32, ctx.r3.u32);"),
        before(0x82A310FC, "divw. r29,r11,r10", "nhl_gmc32_note(0x82A310FC, ctx.r11.u32, 0);"),
        before(0x82A30BE0, "mflr r12", "if (ctx.r4.u32 == 30 || ctx.r4.u32 == 31 || ctx.r4.u32 == 61) nhl_gmc32_note(0x82A30BE0, ctx.r4.u32 << 16 | REX_LOAD_U8(ctx.r5.u32 + 1), uint32_t(ctx.lr));"),
        before(0x82A32880, "mflr r12", "if (ctx.r4.u32 == 30) nhl_gmc32_note(0x82A32880, REX_LOAD_U8(ctx.r5.u32 + 1), uint32_t(ctx.lr));"),
        before(0x82A1E910, "mflr r12", "nhl_gmc32_note(0x82A1E910, ctx.r5.u32, uint32_t(ctx.lr));"),
        before(0x82A2F2B8, "mflr r12", "nhl_gmc32_note(0x82A2F2B8, ctx.r3.u32 << 16 | ctx.r4.u32, uint32_t(ctx.lr));"),
        before(0x82A783D8, "mflr r12", "nhl_gmc32_note(0x82A783D8, ctx.r4.u32, uint32_t(ctx.lr));"),
    ]
if os.environ.get("GMC32_PROBES"):
    STAGES["probes"] = [probe(int(a, 16)) for a in open(os.environ["GMC32_PROBES"]).read().split()]


# --- Offline Season, Be a GM and Be a Pro with 32 teams (documentation/game/bagm-32-teams.md, tools/content/bagm32_roster.py) ----------
# Stage S: the game gives a roster's tables a room of its own from a table of (table, rows) pairs at 0x820574E0
# (read-only data; 0x82A07E58 sets them, whatever db/nhlng.db says): nhlfutureschedule (97) and nhlschedule (98) get 1,291 rows,
# and a 32-team calendar is 1,344 games. With the 32-team roster they get 1,345 (Puck Peak's stage S).
# Stage I: a league's season calendar (0x82B3B028) is a buffer of 1,350 games of 0x1c bytes, and the NHL's
# preseason is added after the season's games without a limit: 1,344 + 4 x 28 ran past it. Room for 1,464.
STAGE_OFFLINE = [
    # the pairs are read-only data: the setter's load of a pair's rows answers for the two calendars
    replace(0x82A07ED8, "lwz r4,0(r30)",
            "ctx.r4.u64 = nhl_gmc32_room(REX_LOAD_U32(ctx.r30.u32 - 4), REX_LOAD_U32(ctx.r30.u32));",
            "roster rooms: the calendars hold 1,345 games"),
    replace(0x82A07F20, "lwz r4,0(r30)",
            "ctx.r4.u64 = nhl_gmc32_room(REX_LOAD_U32(ctx.r30.u32 - 4), REX_LOAD_U32(ctx.r30.u32));",
            "roster rooms: the calendars hold 1,345 games"),
    imm(0x82B3B234, "ori r3,r3,37800", 37800, 1464 * 28, "season calendar: room for 1,464 games (with the preseason)"),
    imm(0x82B3B244, "li r10,1350", 1350, 1464, "season calendar: clear all 1,464"),
]
STAGES["offline"] = STAGE_OFFLINE

# Stage W: "which team is this player on" asks the league's roster table for a row with this player and a team
# key below 60 (0x82A1A3A0 with its mode thunks at 0x82A259B0.., and 0x82A1AAD0). Coachella Valley's and
# Henderson's players (keys 62 / 63) were on no team: their shootout had no shooters (the advance never ended)
# and a Be a Pro career of theirs had no team (Puck Peak's stage W).
STAGE_W = [
    count(0x82A1A93C, "li r4,60", 60, 64, "a player's team: a key of the league's 64"),
    count(0x82A1AB30, "li r4,60", 60, 64, "a player's team: a key of the league's 64"),
]
STAGES["W"] = STAGE_W

# An offline league's set-up (0x82B0C1F0, from 0x82B28FB0 / 0x82B3DFC8) gives each NHL team its farm key from the
# roster's affiliate (the slot): slot - 2 in the game's league (AHL keys 30-59 for slots 32-61). With 32 teams the
# AHL keys are the slots, and Seattle and Vegas, whose roster names no affiliate (a six-bit field: 234 / 235 do
# not fit), get Coachella Valley (62) and Henderson (63), the farm list's places 30 / 31 (stage L). Without it
# every team had the wrong farm club, and Seattle's and Vegas's none: Coachella Valley's and Henderson's
# lineups were never made (no shootout shooters, no goalies) and Vegas had nobody "In the System".
_FARM_KEY = ("ctx.r11.s64 = ctx.r11.s64 + (nhl_gmc32 ? 0 : -2);\n"
             "if (nhl_gmc32 && ctx.r11.s32 < 0 && (ctx.r31.u32 == 31 || ctx.r31.u32 == 32)) ctx.r11.s64 = 31 + ctx.r31.s64;")
STAGE_FARM_KEYS = [
    replace(0x82B0C25C, "addi r11,r11,-2", _FARM_KEY, "a team's farm key: the slot; Seattle 62, Vegas 63"),
    replace(0x82B0C2E0, "addi r11,r11,-2", _FARM_KEY, "a team's farm key: the slot; Seattle 62, Vegas 63"),
]
STAGES["farm keys"] = STAGE_FARM_KEYS

# More of Puck Peak's stages C / M in the offline set-up (0x82B3DFC8, 0x82B3EDC0, 0x82B3D2A0, 0x82B3BBE8): a farm
# club's players get their club's key from its slot (slot - 2 in the game's league: every AHL roster of a 32-team
# league went to the club two keys down, Utica's and Bakersfield's to Seattle and Vegas, and Coachella Valley's
# and Henderson's to nobody), and farm keys and farm places are 32 apart, not 30.
_SLOT_KEY = ("if (nhl_gmc32 && ctx.r11.s32 >= 32 && ctx.r11.s32 <= 61) ctx.r3.s64 = ctx.r11.s64;\n"
             "else if (nhl_gmc32 && (ctx.r11.s32 == 234 || ctx.r11.s32 == 235)) ctx.r3.s64 = ctx.r11.s64 - 172;\n"
             "else ctx.r3.s64 = ctx.r11.s64 + -2;")
STAGE_FARM_PLAYERS = [
    replace(0x82B3E7E0, "addi r3,r11,-2", _SLOT_KEY, "a farm club's players: its key is its slot (234 / 235: 62 / 63)"),
    count(0x82B3E940, "addi r4,r3,-30", -30, -32, "farm key to farm place"),
    count(0x82B3EA78, "addi r9,r15,-30", -30, -32, "farm key to farm place"),
    count(0x82B3D68C, "addi r4,r3,-30", -30, -32, "farm key to farm place"),
    count(0x82B3BC8C, "addi r11,r29,30", 30, 32, "farm place to farm key"),
    count(0x82B3F3F8, "addi r4,r30,30", 30, 32, "farm place to farm key"),
]
STAGES["farm players"] = STAGE_FARM_PLAYERS

# A league's set-up (0x82B3DFC8, each club of each league) turns a player's NHL rights (+123, a roster NHL team) into
# that team's key: sub_82B0A178 looks the team up in the team list of the player's own league. For a farm club's
# player that is the AHL's list, which holds no NHL team: the lookup failed (-1) and every AHL player under an NHL
# contract came out of a new league on his AHL club with no NHL team, so his contract went too (player reports
# 2026-11-27: gone from his organisation's call-ups, contracts and "In the System"; 648 players on the 2026-27
# roster, all 478 on the 2014-15 one; GM Connected's template is made from such a league). A failed lookup of an
# NHL team keeps the roster's: NHL keys are the roster's slots in every league.
STAGE_FARM_RIGHTS = [
    replace(0x82B3E70C, "stb r3,0(r31)",
            "if (ctx.r3.s32 >= 0 || int8_t(REX_LOAD_U8(ctx.r31.u32)) < 0 || int8_t(REX_LOAD_U8(ctx.r31.u32)) >= GMC32(30, 32)) "
            "REX_STORE_U8(ctx.r31.u32, ctx.r3.u8);",
            "a farm club's player keeps his NHL team's rights"),
]
STAGES["farm rights"] = STAGE_FARM_RIGHTS

# Prospects with rights and no club (player reports 2026-11-27): a new league's free-agent pass (sub_82B40530)
# adds the free-agent list's players (sub_82BEB5C8, the roster's QEoV) the clubs' set-ups did not, rights
# cleared and made free agents. A player with an NHL team's rights and no club is in no list: left out of the
# league (2026-27 roster: 100). While the pass reads the list, offline/franchise/bagm32.cpp adds them after its rows;
# a player with an NHL team's rights keeps them and is not made a free agent.
STAGE_PROSPECTS = [
    before(0x82B4056C, "bl 0x82beb5c8", "nhl_league_prospects_scope(1);", "the free-agent list, with prospects"),
    before(0x82B40570, "mr r3,r29", "nhl_league_prospects_scope(0);"),
    replace(0x82BEB64C, "clrlwi. r11,r3,16",
            "ctx.r11.u64 = nhl_league_prospects(base, ctx.r3.u32 & 0xFFFF);\n"
            "ctx.cr0.compare<int32_t>(ctx.r11.s32, 0, ctx.xer);",
            "the list's rows and then the roster's players with NHL rights and no club"),
    replace(0x82BEB6E0, "mr r5,r29", "ctx.r5.u64 = nhl_league_prospect_row(ctx.r29.u32);",
            "an added player reads a row that exists"),
    replace(0x82BEB700, "lwz r28,0(r11)",
            "ctx.r28.u64 = nhl_league_prospect_id(ctx.r29.u32, REX_LOAD_U32(ctx.r11.u32 + 0));",
            "an added player's id"),
    replace(0x82B406E0, "stb r11,427(r1)",
            "if (!nhl_league_keeps_rights(REX_LOAD_U8(ctx.r1.u32 + 427))) REX_STORE_U8(ctx.r1.u32 + 427, ctx.r11.u8);\n"
            "else if (int32_t(REX_LOAD_U32(ctx.r1.u32 + 804)) != 0) REX_STORE_U32(ctx.r1.u32 + 804, 1);",
            "a player with an NHL team's rights keeps them; unsigned, he is his team's unsigned pick (status 1, as "
            "sub_82B3DFC8 makes a club's unsigned player with rights): an unsigned player with no club (-1) is "
            "signed by any club in the preseason"),
    replace(0x82B40718, "bl 0x82beeae0",
            "if (!nhl_league_keeps_rights(REX_LOAD_U8(ctx.r1.u32 + 427))) {\n"
            "\tctx.lr = 0x82B4071C;\n\tsub_82BEEAE0(ctx, base);\n"
            "} else {\n\tctx.r26.s64 += 1;\n\tif (REX_LOAD_U8(ctx.r1.u32 + 425) == 4) ctx.r25.s64 += 1;\n}",
            "and is not made a free agent (nor counted as one: the pool still gets its made-up free agents)"),
]
STAGES["prospects"] = STAGE_PROSPECTS

if os.environ.get("BAGM32_DEV"):  # dev: the shootout's shooters (a side without any loops for ever)
    STAGES["dev"] = [
        before(0x82B3F350, "bl 0x82b3b528",
               "nhl_gmc32_note(0x82B3F350, ctx.r29.u32, ctx.r18.u32 << 16 | (ctx.r20.u32 & 0xffff)); nhl_gmc32_note(0x82B3F351, ctx.r30.u32 << 16 | (ctx.r28.u32 & 0xffff), ctx.r17.u32 << 16 | (ctx.r21.u32 & 0xffff));"),
        before(0x82B3B528, "mflr r12",
               "nhl_gmc32_note(0x82B3B528, REX_LOAD_U32(ctx.r6.u32), ctx.r5.u32 << 16 | (REX_LOAD_U32(ctx.r1.u32 + 0x5c) & 0xffff));"),
        before(0x8298DF00, "mflr r12",
               "{ static int n = 0; if (n++ < 3) { nhl_gmc32_note(0x8298DF00, REX_LOAD_U32(ctx.r3.u32 + 212), "
               "REX_LOAD_U32(ctx.r3.u32 + 8952)); nhl_gmc32_note(0x8298DF03, ctx.r3.u32, 0); nhl_gmc32_note(0x8298DF01, REX_LOAD_U32(ctx.r3.u32 + 200), "
               "REX_LOAD_U32(ctx.r3.u32 + 8940)); nhl_gmc32_note(0x8298DF02, REX_LOAD_U32(ctx.r3.u32 + 204), "
               "REX_LOAD_U32(ctx.r3.u32 + 8944)); } }"),
    ]

# Puck Peak's stage C "season set-up, 32 NHL team records": a league's load (0x82B4A540) makes a team record of 300
# bytes for each NHL team (0x82B57F98 each; a count, then the records) and hands the 30 to the farm set-up
# (0x82B3EDC0, which walks them itself) and 0x82AFBAD0. Seattle and Vegas had none.
STAGE_RECORDS = [
    count(0x82B4AB70, "li r26,30", 30, 32, "NHL team records: 32"),
    imm(0x82B4ABA0, "li r3,9004", 9004, 4 + 32 * 300, "NHL team records: room for 32"),
    count(0x82B4ABB8, "li r31,29", 29, 31, "NHL team records: make 32"),
    count(0x82B4ABE8, "li r5,30", 30, 32, "NHL team records: 32"),
    count(0x82B4AE3C, "li r5,30", 30, 32, "NHL team records: 32"),
    count(0x82B4AEBC, "li r5,30", 30, 32, "NHL team records: 32"),
    count(0x82B3F760, "cmpwi cr6,r24,30", 30, 32, "NHL team records: 32"),
]
STAGES["records"] = STAGE_RECORDS

# A league's next season's calendar (0x82B218E0, Puck Peak's stage R; its team map has room for 32 here): a league
# saved with 30 NHL teams on the 32-team roster drops Seattle's and Vegas's games (offline/franchise/bagm32.cpp).
STAGE_R = [
    before(0x82B2196C, "lis r11,-31810",
           "ctx.r3.u64 = nhl_bagm32_calendar(base, ctx.r30.u32, ctx.r3.u32, ctx.r15.s32);",
           "next season's calendar: a 30-team league plays its own teams' games"),
]
STAGES["R"] = STAGE_R

# Be a Pro (Puck Peak's stage W, its own code): the pro's team key (+0x34) is an NHL team only below 30 (0x82A4FB58;
# a Seattle / Vegas pro took the farm branch), and a pro's draft round is his pick number over 30 (0x82A4BBF8).
STAGE_PRO = [
    count(0x82A4FB58, "cmpwi cr6,r29,30", 30, 32, "Be a Pro: Seattle and Vegas are NHL teams"),
    count(0x82A4BBF8, "cmpwi cr6,r25,30", 30, 32, "Be a Pro: a pick of the first round among 32"),
    count(0x82A4BC10, "li r10,30", 30, 32, "Be a Pro: a pick's round, 32 picks a round"),
]
STAGES["pro"] = STAGE_PRO

# Stage Z: a career adds the two Top Prospects teams (0x82AF8E80: slots 214 / 215, their keys in states 57 / 58)
# at 0x82B43FF4, at the end of the NHL / AHL group's set-up (sub_82B43DA0 with r20 = 0); the June Prospects Game is
# played between them. Each team's key is the career's team count when it is added. Puck Peak's stage Z, and this
# one until 2026-12, left them out of every 32-team career: with the All-Star teams still in (before stage Y) a
# Be a CHL Pro career had 128 teams and "Play Next Game" was greyed. Without them the Prospects Game had no teams
# (states 57 / 58 unset), its side select showed two NHL clubs, and the game crashed on the way to the ice (report
# 2026-12-09, sub_82BD23F0+0x8D5). Since stage Y a career has 124 teams: here the call only marks the teams due
# (nhl_bagm32_prospects_due), and they are added when the league set-up (sub_82B4A540) has set up every league
# group, the CHL's leagues last (nhl_bagm32_prospects_now at its two loops' ends, offline/franchise/bagm32.cpp): keys 124 / 125 after the CHL's 64-123, so the CHL clubs keep the
# keys that saves made before already have, and both keys stay below 126 (126 the game's own, 127 "no team").
STAGE_Z = [
    before(0x82B4AD5C, "mr r3,r28",
           "if (nhl_gmc32 && nhl_gmc32_offline) nhl_bagm32_after_europe(ctx, base);",
           "career set-up: complete missing rights after Europe and before the player list"),
    replace(0x82B43FF4, "bl 0x82af8e80",
            "if (!(nhl_gmc32 && nhl_gmc32_offline)) {\n"
            "\tctx.lr = 0x82B43FF8;\n\tsub_82AF8E80(ctx, base);\n} else {\n\tnhl_bagm32_prospects_due();\n}",
            "career set-up: a 32-team league's Top Prospects teams after the CHL's"),
    before(0x82B4A7C8, "lwz r11,0(r21)",
           "if (nhl_gmc32 && nhl_gmc32_offline) nhl_bagm32_prospects_now(ctx, base);",
           "career set-up: the Top Prospects teams once every league is set up"),
    before(0x82B4AC70, "li r26,0",
           "if (nhl_gmc32 && nhl_gmc32_offline) nhl_bagm32_prospects_now(ctx, base);",
           "career set-up: the Top Prospects teams once every league is set up"),
]
STAGES["Z"] = STAGE_Z

# Stage Y, Be a Pro: a career also adds the two All-Star teams (0x82AFBC80: slots 30 / 31, their keys in states
# 55 / 56) after the farm league, before the Memorial Cup's 4 teams and the CHL's 60. With 32 NHL and 32 AHL teams
# that is 130 teams for 128 seven-bit keys: the last two WHL clubs (Vancouver, Victoria) got keys 128 / 129, their
# players' roster rows wrapped onto Anaheim (94 players), and a career crashed on every load. On the 32-team roster
# slots 30 / 31 are Seattle and Vegas, and a 32-team league has no All-Star game: the career takes the game's own
# "no All-Star teams" way (key -16), and its 128 teams take keys 0-127 as the 30-team game's do.
STAGE_Y = [
    replace(0x82AFBCF0, "clrlwi. r11,r3,24",
            "ctx.r11.u64 = (nhl_gmc32 && nhl_gmc32_offline) ? 1 : (ctx.r3.u32 & 0xFF);\n"
            "ctx.cr0.compare<int32_t>(ctx.r11.s32, 0, ctx.xer);",
            "career set-up: no All-Star teams in a 32-team league (keys 0-127 for its 128 teams)"),
]
STAGES["Y"] = STAGE_Y

# --- Stage FD: the fantasy draft (2026-12-04 crash reports, documentation/investigations/2026-12-04/index.md). ------
# Its object (*0x83BDC6A0, LEAGUELOGIC FreeAgentsBrain kind, 15,892 bytes from 0x82B80C10, constructor 0x82B80898,
# made by 0x829CCE78 with the league's team list) holds the team count at +48 and these per-team tables, each sized
# for 30 and packed one after another: the pick order +324 (a word), the team ids +444 (a word), the team blocks
# +568 (236 bytes: +0 / +4 counts, +8 and +188 lists, +212 16 bytes, +228 / +232), the picks +7648 (50 words), the
# words +13648 and +13768 and the 16-byte rows +13888 and +14368; then the pick list +14848 / +14852 and a data blob
# +14856 (1,032 bytes of data 23 from +4). The constructor fills the tables for the league's count: with 32 teams
# rows 30 and 31 of each table were written over rows 0 and 1 of the next one (the order's -1 over team 0's id) and
# the last table over the blob, and the offline 32-team leagues crashed later in the draft and the heap (9 reports
# in the draft's functions, more in the allocator). The tables move to the object's new end with room for 32 (the
# object grows to 31,392 bytes, always); the fixed fields stay. Most tables are reached as a word index
# ((team + base / 4) * 4, the team blocks (team * 59 + word + base / 4) * 4) as well as by displacement, and the
# constructor reaches the 16-byte rows as (base / 4 - order base + its order pointer + word) * 4.
FD_NA, FD_NB, FD_DB, FD_NP = 15904, 16032, 16160, 23712          # order, team ids, team blocks, picks
FD_NE, FD_NF, FD_NG, FD_NH = 30112, 30240, 30368, 30880          # words, words, 16-byte rows, 16-byte rows
FD_SIZE = 31392
FD_BLOCK = (FD_DB - 568) // 4                                     # a team block's word index moves by this


def fd_block(old):
    """A displacement into team block 0 (team * 236 added): +568 + field."""
    return FD_DB + old - 568


STAGE_FD = [
    imm(0x82B80C4C, "li r3,15892", 15892, FD_SIZE, "fantasy draft object: room for 32 teams' tables"),
    # the constructor
    imm(0x82B808E0, "li r10,30", 30, 32, "fantasy draft: clear 32 team blocks"),
    imm(0x82B808F8, "addi r11,r31,564", 564, FD_DB - 4, "fantasy draft: the team blocks' new place"),
    replace(0x82B80990, "subfic r19,r31,3148",
            f"ctx.xer.ca = ctx.r31.u32 <= uint32_t({FD_NG // 4 - FD_NA});\n"
            f"ctx.r19.u64 = static_cast<uint64_t>(int64_t({FD_NG // 4 - FD_NA})) - ctx.r31.u64;",
            "fantasy draft: 16-byte rows (+13888)"),
    imm(0x82B8099C, "addi r30,r31,324", 324, FD_NA, "fantasy draft: the order's new place"),
    replace(0x82B809A4, "subfic r18,r31,3268",
            f"ctx.xer.ca = ctx.r31.u32 <= uint32_t({FD_NH // 4 - FD_NA});\n"
            f"ctx.r18.u64 = static_cast<uint64_t>(int64_t({FD_NH // 4 - FD_NA})) - ctx.r31.u64;",
            "fantasy draft: 16-byte rows (+14368)"),
    imm(0x82B809C4, "stw r11,120(r30)", 120, FD_NB - FD_NA, "fantasy draft: team ids, from the order's row"),
    imm(0x82B809CC, "stw r3,13444(r30)", 13444, FD_NF - FD_NA, "fantasy draft: words (+13768)"),
    imm(0x82B80A24, "stw r29,13324(r30)", 13324, FD_NE - FD_NA, "fantasy draft: words (+13648)"),
    imm(0x82B80A3C, "lwz r11,13444(r30)", 13444, FD_NF - FD_NA, "fantasy draft: words (+13768)"),
    imm(0x82B80A98, "lwz r11,13444(r30)", 13444, FD_NF - FD_NA, "fantasy draft: words (+13768)"),
    # the order (+324) and the team ids (+444)
    imm(0x82B79878, "addi r9,r3,320", 320, FD_NA - 4, "fantasy draft: the order"),
    imm(0x82B798A4, "addi r11,r3,81", 81, FD_NA // 4, "fantasy draft: the order"),
    imm(0x82B798EC, "addi r7,r3,324", 324, FD_NA, "fantasy draft: the order"),
    imm(0x82B79904, "addi r10,r3,444", 444, FD_NB, "fantasy draft: team ids"),
    imm(0x82B7994C, "addi r11,r11,81", 81, FD_NA // 4, "fantasy draft: the order"),
    imm(0x82B79970, "addi r11,r4,111", 111, FD_NB // 4, "fantasy draft: team ids"),
    imm(0x82B79B1C, "addi r11,r11,81", 81, FD_NA // 4, "fantasy draft: the order"),
    imm(0x82B79B30, "addi r11,r11,1912", 1912, FD_NP // 4, "fantasy draft: picks"),
    imm(0x82B79B48, "addi r9,r3,444", 444, FD_NB, "fantasy draft: team ids"),
    count(0x82B79B6C, "cmpwi cr6,r11,30", 30, 32, "fantasy draft: a team id among 32"),
    imm(0x82B79B7C, "addi r11,r11,1912", 1912, FD_NP // 4, "fantasy draft: picks"),
    imm(0x82B80CBC, "addi r11,r11,81", 81, FD_NA // 4, "fantasy draft: the order"),
    imm(0x82B80CC8, "addi r11,r11,111", 111, FD_NB // 4, "fantasy draft: team ids"),
    imm(0x82B80D08, "addi r10,r9,81", 81, FD_NA // 4, "fantasy draft: the order"),
    imm(0x82B80DC0, "addi r10,r3,444", 444, FD_NB, "fantasy draft: team ids"),
    count(0x82B80DE4, "cmpwi cr6,r11,30", 30, 32, "fantasy draft: a team id among 32"),
    imm(0x82B80E08, "addi r10,r3,444", 444, FD_NB, "fantasy draft: team ids"),
    count(0x82B80E2C, "cmpwi cr6,r11,30", 30, 32, "fantasy draft: a team id among 32"),
    imm(0x82B80E80, "addi r11,r11,81", 81, FD_NA // 4, "fantasy draft: the order"),
    imm(0x82B81180, "addi r8,r11,81", 81, FD_NA // 4, "fantasy draft: the order"),
    imm(0x82B8119C, "addi r10,r30,111", 111, FD_NB // 4, "fantasy draft: team ids"),
    imm(0x82B8823C, "addi r11,r11,81", 81, FD_NA // 4, "fantasy draft: the order"),
    imm(0x82B8D1E4, "addi r9,r3,444", 444, FD_NB, "fantasy draft: team ids"),
    count(0x82B8D208, "cmpwi cr6,r10,30", 30, 32, "fantasy draft: a team id among 32"),
    imm(0x829CD160, "addi r11,r11,81", 81, FD_NA // 4, "fantasy draft: the order"),
    imm(0x829CD16C, "addi r11,r11,111", 111, FD_NB // 4, "fantasy draft: team ids"),
    # the team blocks (+568, team * 236)
    imm(0x82B79B98, "lwz r3,572(r11)", 572, fd_block(572), "fantasy draft: a team block"),
    imm(0x82B79BA8, "lwz r3,568(r11)", 568, fd_block(568), "fantasy draft: a team block"),
    imm(0x82B79BC0, "addi r11,r11,189", 189, 189 + FD_BLOCK, "fantasy draft: a team block's list (+188)"),
    imm(0x82B79BC8, "addi r11,r11,144", 144, 144 + FD_BLOCK, "fantasy draft: a team block's list (+8)"),
    imm(0x82B80D38, "lwz r9,572(r8)", 572, fd_block(572), "fantasy draft: a team block"),
    imm(0x82B80D6C, "lwz r8,572(r6)", 572, fd_block(572), "fantasy draft: a team block"),
    imm(0x82B80DF4, "lwz r3,572(r11)", 572, fd_block(572), "fantasy draft: a team block"),
    imm(0x82B80E3C, "lwz r3,568(r11)", 568, fd_block(568), "fantasy draft: a team block"),
    imm(0x82B80EFC, "lwz r11,572(r11)", 572, fd_block(572), "fantasy draft: a team block"),
    imm(0x82B80FB0, "addi r10,r10,195", 195, 195 + FD_BLOCK, "fantasy draft: a team block (+212)"),
    imm(0x82B811E8, "addi r11,r11,568", 568, FD_DB, "fantasy draft: a team block"),
    imm(0x82B88258, "addi r4,r11,780", 780, fd_block(780), "fantasy draft: a team block (+212)"),
    imm(0x82B8D218, "addi r22,r11,568", 568, FD_DB, "fantasy draft: a team block"),
    imm(0x82B8D21C, "lwz r10,568(r11)", 568, fd_block(568), "fantasy draft: a team block"),
    imm(0x82B8D220, "lwz r11,572(r11)", 572, fd_block(572), "fantasy draft: a team block"),
    # the picks (+7648, 50 words a team) and the other tables
    imm(0x82B81250, "addi r11,r11,1912", 1912, FD_NP // 4, "fantasy draft: picks"),
    imm(0x82B80EC8, "addi r10,r24,3412", 3412, FD_NE // 4, "fantasy draft: words (+13648)"),
    imm(0x82B812AC, "addi r11,r30,3412", 3412, FD_NE // 4, "fantasy draft: words (+13648)"),
    imm(0x82B81030, "addi r8,r24,3442", 3442, FD_NF // 4, "fantasy draft: words (+13768)"),
    imm(0x82B88260, "addi r11,r30,3442", 3442, FD_NF // 4, "fantasy draft: words (+13768)"),
    imm(0x82B80F9C, "addi r9,r24,868", 868, FD_NG // 16, "fantasy draft: 16-byte rows (+13888; 868 counts rows of 16 bytes)"),
    imm(0x82B810F8, "addi r11,r24,898", 898, FD_NH // 16, "fantasy draft: 16-byte rows (+14368; 898 counts rows of 16 bytes)"),
    # the data blob's 4 bytes a team (+690 of the blob, 30 teams): teams 30 and 31 use teams 0 and 1's
    replace(0x82B7928C, "rlwinm r11,r30,2,0,29",
            "ctx.r11.u64 = uint32_t((ctx.r30.u32 >= 30 && ctx.r30.u32 < 32 ? ctx.r30.u32 - 30 : ctx.r30.u32) << 2);",
            "fantasy draft: the data's 30 teams' bytes"),
]
STAGES["FD"] = STAGE_FD

# --- GM Connected: a team's league members (sub_8312F410, member/list?teamId=T) ---------------------------------
# The schedule's "who runs this team" (CPU or a GM's name), challenges, a GM's own team and the League Members
# popups all ask it. It answered a team of 30 or more with no members without asking the service, so Seattle's and
# Vegas's GMs were CPUs: their games showed CPU at both ends, and they could challenge (and be challenged by) no one
# but each other. The cached answer (sub_831783C0) looks through teams 0-29 the same way.
STAGE_MEMBERS = [
    count(0x8312F490, "cmpwi cr6,r5,30", 30, 32, "a team's members: Seattle (30) and Vegas (31) are NHL teams"),
    count(0x831784D0, "cmpwi cr6,r28,30", 30, 32, "a team's members from the cache: teams 0-31"),
]
STAGES["members"] = STAGE_MEMBERS


# --- Stage MODS: the crowd's team (offline/mods/mods.h, documentation/game/mods.md) -------------------------------------
# The arena crowd wears its home team's colours (rendering/crowd/team_<t>_{0,1}_cm.rx2, prop_team_{0,1}_<t>_cm.rx2)
# below team 30 and the generic crowd (998) from 30 up, so Seattle (30) and Vegas (31) never got their own. The
# "30" becomes nhl_crowd_cap(team): team + 1 when that team has its four crowd textures (and is below a mod patch's
# limit), else 30. Always on, in every mode: presentation only (textures), nothing in the simulation reads it.
STAGE_MODS = [
    imm(0x83696344, "cmpwi cr6,r11,30", 30, "nhl_crowd_cap(ctx.r11.s32)", "home crowd: its own when it has textures"),
    imm(0x8369635C, "cmpwi cr6,r11,30", 30, "nhl_crowd_cap(ctx.r11.s32)", "away crowd: its own when it has textures"),
    imm(0x836A0A94, "cmpwi cr6,r31,30", 30, "nhl_crowd_cap(ctx.r31.s32)", "crowd props: their own when they have textures"),
]
STAGES["MODS"] = STAGE_MODS

# --- GM Connected advance performance ---------------------------------------------------------------
# The blocking request and reply reader have wrappers in gmc_fixes.cpp and gmc_trace.cpp.
STAGES["performance"] = [
    # Expanded offline roster database, including the front end before a league is open.
    before(0x827A9C24, "lwz r10,8(r31)",
           "nhl::rosters::FilterResults(ctx, base);",
           "offline: filter nonmatching rows before collecting unindexed results"),
    before(0x827AABE0, "rlwinm r11,r11,2,0,29",
           "nhl::rosters::FilterFirst(ctx, base);",
           "offline: filter nonmatching rows before starting an unindexed cursor"),
    before(0x827AAE94, "addi r11,r10,1",
           "nhl::rosters::FilterCursor(ctx, base);",
           "offline: filter nonmatching rows before advancing an unindexed cursor"),
    before(0x83139BE0, "addi r1,r1,208", "nhl::gmc::LoadDraftProspects(ctx, base);",
           "draft priorities: load missing prospects in pages before resolving the board"),
    # The JSON writer repeatedly appends to one zeroed buffer. Reuse the
    # destination length only. Keep the source scan and bounded copy intact.
    before(0x8265D45C, "bl 0x8265d4c0",
           "if (const auto& w = nhl::gmc::writer; w.buffer == ctx.r30.u32 && w.capacity == ctx.r31.u32 &&\n"
           "    w.used < w.capacity && !REX_LOAD_U8(w.buffer + w.used)) {\n"
           "  ctx.r7.u64 = w.used;\n"
           "  goto loc_8265D46C;\n"
           "}", "reuse the last append position for this advance request"),
    after(0x8265D4B4, "mr r3,r29",
          "if (auto& w = nhl::gmc::writer; w.buffer == ctx.r30.u32 && w.capacity == ctx.r31.u32)\n"
          "  w.used = ctx.r29.u32;", "invalidate on truncation via the capacity check above"),
    before(0x83193BA0, "mflr r12", "nhl::gmc::RequestPoll poll;", "new backoff for each request"),
    imm(0x83193BE0, "li r11,16", 16, "poll.Delay()", "delay before pumping the service"),
    before(0x8312D960, "mflr r12", "nhl::gmc::ReplyFields fields;", "one descriptor per reply"),
    before(0x8312DAB8, "li r28,0",
           "if (const auto index = fields.Find(base, ctx.r21.u32, ctx.r27.u32, ctx.r26.u32); index >= 0) {\n"
           "  ctx.r24.s64 = index;\n"
           "  goto loc_8312DEA0;\n"
           "}", "a known field under this parent: resume at the next token"),
    before(0x8312DB90, "mr r24,r30", "fields.Remember(ctx.r30.u32);", "the original scan found a field"),
    # sub_82983458 passes elapsed time in r6 and the starting percentage in r5. Only enter here
    # after the game's strict elapsed > interval check. Leave one subtraction and the final
    # compare to the game, including the 64-bit registers' wrap and the signed minimum clamp.
    after(0x82A5CC38, "lhax r11,r11,r4",
          "if (ctx.r6.s32 >= 8 * ctx.r8.s32 && ctx.r8.s32 > 0 && nhl::gmc::kFastAdvance) {\n"
          "  const uint64_t skip = ctx.r6.u32 / ctx.r8.u32 - 1;\n"
          "  ctx.r6.u64 -= skip * ctx.r8.u64;\n"
          "  ctx.r5.u64 -= skip * ctx.r11.u64;\n"
          "}", "batch long runs of identical player weight adjustments"),
]
