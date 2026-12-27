"""The game's constants the save generator relies on (2.0.0), in one place: chapters, FLD_questlist columns, flag
indexes and game data offsets. Constants only; this module imports none of the others."""
import re

# ---- chapters -------------------------------------------------------------------------------------------------

# Story chapters: key -> FLD_questlist row of the chapter's mission. Chapter 13 (Definitive Edition) has three acts.
CHAPTER_ROWS = {1: 9, 2: 15, 3: 20, 4: 26, 5: 32, 6: 42, 7: 47, 8: 54, 9: 62, 10: 68, 11: 73, 12: 81,
                13.1: 2465, 13.2: 2477, 13.3: 2503}
PROLOGUE_ROW = 1
# The map hex (FLD_EvtHexInfo row) whose condition opens each chapter: FLD_questlist column AF6585A5 of its mission.
CHAPTER_HEX = {4: 3, 5: 4, 6: 5, 7: 6, 8: 7, 9: 8, 10: 9, 11: 10, 12: 11, 13.1: 65, 13.2: 66, 13.3: 67}
# The thousands of the story value per chapter key (the three acts of chapter 13 run 13xxx, 14xxx, 15xxx).
STORY_THOUSANDS = {13.1: 13, 13.2: 14, 13.3: 15}
STORY_OPEN = 1 << 30   # the open end of a story range (a condition's S_FLG_MAX of 0)
# Chapter-end story values a made state can't use. A state at 2007, chapter 2's end, never finishes loading: the game
# waits on a scene the state never played. 3002 is the value after chapter 3's first two scenes, the second of which
# takes that chapter; at 3001 nothing in the world starts it any more.
END_STORY_OVERRIDE = {2007: 3002}
SELF_STARTED = 3    # that chapter: no map hex opens it, so a state at that value has it taken, at its first step
# Missions a chapter's last scenes start that are still under way at its end: {story value: mission}. 95 is the talk at
# the mission table that opens chapter 2; finished, nothing starts that chapter.
OPEN_AT_END = {1012: 95}


def chapter_key(s):
    s = str(s).strip().lower().replace('ch', '')
    if not re.fullmatch(r'[0-9]{1,2}(\.[0-9])?', s):
        raise ValueError(s)
    return float(s) if '.' in s else int(s)


# ---- members --------------------------------------------------------------------------------------------------

# Members whose recruit flag a story scene sets, by the chapter whose scene does it (pc_id -> chapter). Lao (pc 3)
# follows the story value by himself. The order is the order of natural recruits, accepts and notes.
STORY_RECRUITS = {11: 0, 12: 1, 5: 3, 7: 3, 14: 3, 2: 4, 19: 13.1}
# Recruit missions of members whose MNU_MemberChange row names none (test_cond empty): the missions whose event scripts
# set the member's flag.
RECRUIT_MISSIONS = {1: 1332, 4: 1445, 13: 1305, 18: 148, 21: 2515, 22: 1364}
# pc_id -> name, as Active Members shows it
MEMBER_NAMES = {1: 'Nagi', 2: 'L', 3: 'Lao', 4: 'H.B.', 5: 'Gwin', 6: 'Frye', 7: 'Doug', 8: 'Yelv', 9: 'Boze',
                10: 'Phog', 11: 'Elma', 12: 'Lin', 13: 'Celica', 14: 'Irina', 15: 'Murderess', 16: 'Alexa', 17: 'Hope',
                18: 'Mia', 19: 'Al', 20: 'Neilnail', 21: 'Liesel', 22: 'Ga Jiarg'}

# ---- FLD_questlist and condition columns (hashed names) -------------------------------------------------------

MISSION_INDEX, STEP_INDEX = '14732B85', '917BCBE4'   # the 2-bit state index of a mission row / of a step row
REC_LEVEL = 'A0594F28'   # FLD_questlist: the recommended level the mission log shows
NEXT_B, TASK_ID = 'AE1743DF', 'E345F9F2'   # FLD_questlist next_quest_b, task_id
LABEL = 'BF594E5D'       # a step's label; its first four characters name the mission's talk scripts
# FLD_TargetList zones
ZONES = {1: 'NLA waters', 2: 'Primordia', 3: 'NLA', 4: 'Noctilum', 5: 'Oblivia', 6: 'Cauldros', 7: 'Sylvalum',
         10: 'barracks', 13: 'NLA district', 14: 'NLA district', 15: 'NLA district', 16: 'NLA district',
         17: 'interior', 18: 'interior', 21: 'Volitaris'}
QUEST_SLOTS = [('ED5EDE49', '67E14136', 'C0304277'), ('D973E44E', '929CF6A7', '3D4C8F8E'),
               ('14F00762', '56B342FD', 'F2C456E4'), ('3697505C', 'D5D84F4F', '85CBECD4')]
FLAG_COLS = ('AA0F6D4E', '9A0D5941', 'F3FAE174')   # FLD_ConditionList_Flag: width type, flag id, value
COND_TYPES = {1: 'story', 2: 'mission', 3: 'environment', 4: 'flag', 5: 'party members in', 6: 'party members out',
              7: 'affinity', 9: 'surveyed share', 10: 'FN site', 13: 'item', 14: 'party level and size'}

# ---- flags ----------------------------------------------------------------------------------------------------

# 1-bit flag TAKEN_BASE + FLD_questlist row: the mission or step is taken; the quest manager rebuilds its active list
# from these at load (main+0xd4980; the taken test is main+0xd4a44), so they act after a save + load
TAKEN_BASE = 0x262D
FLIGHT_FLAG = 35344              # 1-bit: Skells can fly (set by a field script after A Girl's Wings)

# ---- the game data object (main+0x1DC1408) --------------------------------------------------------------------

# The character table: 23 entries of CHAR_SIZE bytes from CHAR_BASE, entry k = character k (0 Cross, then pc_id). An
# entry's name is at CHAR_NAME_BASE + k * CHAR_SIZE; its level (u16) and the EXP within the level (u32) follow the name.
CHAR_BASE, CHAR_NAME_BASE, CHAR_SIZE = 0xB0, 0xF8, 0x7F8
CHAR_LEVEL, CHAR_EXP = 0x7A, 0x7C
EQUIP_SLOTS, EQUIP_REC = 0xC8, 0x34     # the seven slot records of an entry, from CHAR_BASE
TIP_SEEN = 0x97914      # + the tip's index: u8, bit 0 set once the tip was shown (main+0x34ed90 tests it)
PLAY_STYLE = 0x8A       # u8, Preferred Play Style: 0 ask at every load, 1 Offline, 2 Online (main+0x15def4)
DECALS = 0x9D788        # u32 per BLH_DecalList row, the decals of the barracks' walls: 0 not owned, 1 new, 2 seen
CONSOLE_DECALS, CONSOLE_DECALS_STORY = range(19, 33), 12023    # what the BLADE home console hands out from story 11011
CLOCK_HOLD = 0x95640    # u8, bit 0: the clock's hold as the save keeps it. The script native timeStop sets it in the
                        # clock; a save copies it here (main+0xf0090) and a load copies it back (main+0xf0194)

# ---- missions and items ---------------------------------------------------------------------------------------

LICENSE_MISSION, WINGS_MISSION, MODULE_MISSION = 1143, 1564, 2455   # The Skell License, A Girl's Wings, Flight Module
LICENSE_PARTS = (1146, 1148, 1150, 1152, 1154, 1156, 1158, 1160)   # its eight exams, finished in every save that has it
LICENSE_ITEM = 103   # Important Items: the Skell License
# Skell presets (DEF_DlList rows) a player gets from missions: the License's US0220 Urban ST and A Girl's Wings'
# AS0115 Formula XT.
SKELL_PRESETS = {'license': 51, 'urban': 51, 'formula': 52}
