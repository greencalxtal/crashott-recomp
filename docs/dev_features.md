# DEV leftovers in Crash of the Titans (Xbox 360, retail)

What the developers (Radical Entertainment) left in the retail executable and data that helps test automation,
mods and debugging, and what the CrashOTT Recomp runtime exposes from it (surveyed 2026-10-22). The game's own build
data: `g_bakedBuildData` = "Built by: hmillar ... 2007-07-26", `g_bakedP4Data` = 37008 (Lua globals).

Code: `runtime/dev/` (`dev_tools.cpp`, `dev_cheats.cpp`, `dev_library.lua.inc`, `dev_console.cpp`,
`dev_skins.cpp`). Evidence: the `dev_*` and `console_*` profiles in `config/run.toml`, screenshots in `build\dev\`
and `build\console\`.

**Developer console**: all of this with the game running, by command (`unlock all`, `mojo 500`, `god on`, `tp`,
`pos`, `shadow`, `bighead`, `skin <name> [now]`, `level <name>`, `reload`, `lua <code>`, `help`). Off by default:
SETTINGS > DEFINITIVE EDITION > DEVELOPER CONSOLE, `--dev-console` or `CRASH_DEV_CONSOLE=1`; it opens with the key
left of 1, or F10.

## Ranking

From the most to the least useful for automated tests and mods.

| # | Feature | Where | Reachable in retail? | Exposed by the runtime | Proven in game |
|---|---|---|---|---|---|
| 1 | **Lua inside the game** (the whole Lua compiler is in the exe) | `luaL_loadbuffer` `sub_823C9530`, `lua_pcall` `sub_822995E8`, state at `*(0x824FBFE8)+1056` | No (no entry point) | `CRASH_DEV_LUA`, `CRASH_DEV_LUA_FILE`, `CRASH_DEV_LUA_AT`, `dev_lua*` | yes (`dev_api`) |
| 2 | **C++ → Lua API**: 1128 methods of ~110 classes + ~720 enums | registered by `sub_822D54A8` (methods), `sub_822D5340` (properties) | Only from scripts | through Lua (`dev.*`) | yes |
| 3 | **Invincibility** | `CDamageableBehaviour::AdjustHitpoints` `sub_82110448` | No (the enum `EInputMapEvent_GOD_MODE` = 42 exists, but no code reads it) | `CRASH_DEV_INVINCIBLE=1`, `dev_invincible` | yes (`dev_invencivel`) |
| 4 | **Teleport** | `CPhysicsBehaviour.Teleport(Vector)` `sub_82142338`; `CObjective.DO_TeleportPlayer(locator, player)` | Only from scripts | `CRASH_DEV_TELEPORT=x,y,z`, `dev.teleport`, `dev.pos` | yes (`dev_teleporte`) |
| 5 | **Stats** (mojo, deaths, combos, medals, idols) | `CStatsManager` (`Managers.StatsManager`) | Only from scripts | `CRASH_DEV_MOJO=n`, `dev.give_mojo` | yes (`dev_mojo`, the HUD shows 500) |
| 6 | **Designer objectives** (`DO_*` / `WAIT_*`: spawn, skip point, unlocks, messages) | `CObjective`, 138 methods; `NewObjective` | Only from scripts | `dev.objective(name, fn)` | partial (unlocks yes; `DO_SkipAhead` has no effect in the village) |
| 7 | **Unlocks** (the 20 retail skins **+ the unused Crash_Hulk = 22**; levels; moves and upgrades) | `DO_UnlockSkin/Level/Move`; skins at `0x824A8218` (20 ints, -1 = free) | Only from scripts | `CRASH_DEV_UNLOCK_ALL=1`, `dev.unlock_all({ESkin_Crash_Hulk})`, `dev.unlock_skin` | yes (`dev_desbloquear`); console `unlock all` / `unlock skin hulk`; Crash_Hulk in the skin menu and worn in game (`console_skin_menu`, section 5) |
| 8 | **GameLink** (Radical's remote debugger: `DumpValues`, `GetObjectChildren`, `GetFieldList`, `ToggleField`, `ReloadProps`, `ReloadRoom`, `ReloadNPCs`, `ScreenShot`, `PrintStack`, `CommandCompletion`, `GetNPCs`) | `script/gamelinkutil.lua` (`init.lua` skips it when `RAD_RELEASE`) | No | `CRASH_DEV_GAMELINK=1`, `dev.gamelink()` | loads and lists the object tree; the other functions expect arguments from the PC (format unknown) |
| 9 | **Appearance cheats** (Big Head / Shadow Crash) | `SettingsDatabase` `m_CheatBigHeadCrash` (+94) / `m_CheatShadowCrash` (+93); checker `sub_821DB680` in `CFrontendManager`'s update | **Yes**: pause, hold RT, X X Y A (Big Head) / Y X Y A (Shadow) | `CRASH_DEV_SHADOW=1`; Big Head through the code | yes (`dev_sombra`, `dev_cheat_cabecao`) |
| 10 | **SettingsDatabase** (Radical's tweak database: camera, debug, memory, drawing, sound) | static instance `0x824A8B80`, Lua `getobj(":SettingsDatabase")` | No | `dev.setting(name, value)` | Shadow yes; the rest in the table below |
| 11 | **Hidden SoundTest level** | index 20 of the level list; `levels\SoundTest` | No (no menu leads there) | `boot = "level:SoundTest"` + test mod | loads and runs, black scene (HUD only) |
| 12 | **TestLevels.lua** (the developers' automation script: `TapControllerButton`, `LoadLevel`, `WaitForFrontEnd`, `ReturnToStart`) | loaded at boot by `CScriptManager::vf01` | Loads, but calls `testManager`, `SendControllerChange`, `TestGetMicroseconds`, `IsFrontEndLoaded`, which don't exist in retail | no | no (would die on the first call) |
| 13 | **Debug packages** (`levels\GlobalPackagesDebug.p3d`, `LevelPackagesDebug.p3d`, `NoHashDebug.p3d`) | chosen by `m_MemoryUseDebugPackages` (+84) in `sub_8224D488` | No | `dev.setting` before loading (untested) | no |
| 14 | The game's `print` / stdout | Lua `print` `sub_823CCF40` → `fputs` `sub_823D3410` | retail scripts replace `print` with an empty function | `devprint` (the original print) and the CRT's stdout in the log as `[lua] ...` | yes |

## 1. Lua inside the game

The retail build has the full Lua compiler (`loadstring`, parser error messages), so **source** code runs in the
game's Lua state. The runtime runs each chunk after the script update of each frame
(`CScriptManager::vf10`, `sub_82230DE0`), on the game thread and outside any Lua call.

Before the first chunk the runtime defines:
- `devprint(...)`: the base library's original `print` (the game replaces the global `print` with an empty
  function). It shows in the log as `[lua] ...`;
- `_TRACEBACK`: Radical's `luaG_errormsg` (`sub_822A2C28`) calls this global when there is no `errfunc`; it comes
  from the `debug` library, which doesn't exist in retail. Without it **every runtime error** became "error in error
  handling" or a crash. Ours logs `[lua] erro: <message>` and returns the message, so `pcall` works;
- the `dev.*` library (below).

The game's `currentline()` (`sub_822A1DB0`) was replaced by a version that checks its pointers (it only formats
error messages); the original read a stale `CallInfo` and crashed the game on errors coming from C++ methods.

**Dialect**: "Lua 5.1 (work)" that behaves like 5.0: **no `#`** (use `table.getn` or `table.insert`) and **no `...`
in expressions** (use `arg`). Only the base, `string`, `table`, `math` and `coroutine` libraries exist (no `debug`,
`io`, `os`). The game's `.lua`/`.blua` files are bytecode in the Lua 5.0 format (the header says 5.1):
`tools/luadec.py` disassembles and rebuilds all of them. `luaV_execute` is `sub_8229E7A0` (a switch of 36 opcodes
at `0x8229E874`): the 5.0 ones up to `RETURN` (27), then `FORLOOP` 28, `FORPREP` 29, `TFORLOOP` 30, `TFORPREP` 31,
`SETLIST` 32, `SETLISTO` 33, `CLOSE` 34, `CLOSURE` 35. `string.dump` (`sub_823CA8A8` -> `luaU_dump`
`sub_822A1CF0`) exists but crashes the game in `DumpString` (`sub_822A1548`) even with
`string.dump(loadstring("return 1"))`.

**Reaching objects**:

| What | How |
|---|---|
| Managers | `Managers.StatsManager`, `.SaveGameManager`, `.CameraManager`, `.FrontendManager`, `.WorldManager`, `.Sound`, `.GameDatabase` |
| Objects by name | `getobj(":SettingsDatabase")`, `getobj(":UberManager")`, `getobj(":objectManager")`, `getobj(":Streamer")` |
| Player | `Managers.GameDatabase:GetCurrentPlayer(0)` (actor) → `.m_BehaviourController` (the `Crash`) → `.m_DamageableBehaviour`, `.m_PhysicsBehaviour`, ... |
| Vectors | `tovector(x, y, z)`; fields `.x .y .z` |

**Risks**: native methods don't check argument types or counts. `sm:GetValueInt(EStatInt_MojoCount)` (first argument
missing) or `actor:m_BehaviourController()` (it is a field, not a method) **crash the game** with an access
violation, bypassing `pcall`. Check the signature in the method list first.

## 2. The API that C++ exposes to Lua

Obtained two ways: in game (`tools/dev_lua/dump_globals.lua`, profile `dev_api`: 1298 globals) and from the code
(each method registered by `sub_822D54A8(class, name, binding)`, whose RTTI template
`script::MethodN<Class, Return, Args...>` gives the signature: 1128 methods/properties). The most useful:

| Class | Methods (signature) |
|---|---|
| `CGameDatabase` | `GetCurrentPlayer(int)`, `GetCurrentCamera(int)`, `SetDifficultyLevel(EDifficultyLevel)` |
| `CUberManager` | `SetLevelIndex(int)`, `GetLevelName(int, bool)`, `StartPreload(int)`, `StartPreloadLevelByName(str)`, `GameTimeGetMilliseconds()`, `HaltGame(bool, bool)`, `ForceReload()` |
| `Frontend` | `StartLevel(int)`, `StartLevelByName(str)`, `StartNextLevel()`, `PauseGame(bool)`, `SetEpisodeComplete(bool)`, `CheckSkinToView(ESkin)`, `SelectSkin()` |
| `CStatsManager` | `GetValueInt(EStatClass, EStatInt)`, `IncrementValueInt(EStatInt, n)`, `SetValueBool(EStatBool, bool)`, `SetEpisodeMedal(str, EEpisodeMedal)` |
| `CDamageableBehaviour` | `TakeDamage(float, actor)`, `SetCurrentHitpoints(float)`, `IsDead()`, `AllowDamageType(bool, str)` |
| `CPhysicsBehaviour` | `Teleport(Vector)` and 45 more |
| `CActor` | `GetTransformRow(int)` (row 3 = position), `SetActorName(str)`, `PrepareForDelete(bool)` |
| `CSaveGameManager` | `SaveGame(slot)`, `LoadGame(slot)`, `AutoSaveGame()`, `IsSlotEmpty(slot)` |
| `CCameraManager` | `ScriptableCameraEnable(bool)`, `ScriptableCameraPosition(x,y,z)`, `ScriptableCameraLookat(x,y,z)`, `SetCameraFOV(...)` |
| `CObjective` | 138: `DO_TeleportPlayer`, `DO_SkipAhead`, `DO_SetSkipPoint`, `DO_SpawnEnemy`, `DO_SpawnEnemyFromGameLink`, `DO_SpawnPropFromGameLink`, `DO_KillPlayerFromGameLink`, `DO_Unlock*`, `DO_StatSetInt`, `DO_DisplayMessageDebug`, `DO_LockAllControllers`, `DO_Sequencer_*` (moves the player by script: `MoveToPosition`, `Input`, `InputString`), `WAIT_*` |

The full list (private, derived from the game) comes out of `dev_api` in `run.log`.

## 3. Invincibility

All damage goes through `AdjustHitpoints` (`sub_82110448(this, delta, damager)`: enemy hits through
`CDamageableBehaviour::vf09`, continuous damage `vf15`, `TakeDamage`, `SetCurrentHitpoints`). HP is at `*(this+64)`,
the maximum at `*(this+68)`. With `CRASH_DEV_INVINCIBLE=1` a negative delta becomes 0 when the behaviour's actor
(`+28`) is one of the players (static `CGameDatabase` at `0x824A76A4`, `+16`/`+20`). Log:
`[dev] invincible: blocked N damage`. Deaths that don't go through HP (falling in a pit /
`CDeathTriggerVolumeBehaviour`) are not covered: see follow-ups.

## 4. The original cheats and the SettingsDatabase

`CSettingsDatabase` (instance `0x824A8B80`, per-category sub-objects with accessors `sub_82233D70` etc.) is
Radical's tweak database, exposed to Lua by name. The retail C++ still reads:

| Field | Read by | Effect |
|---|---|---|
| `m_CheatShadowCrash` (+93) | `sub_820A3DC8`, `sub_82223AC8` | **Shadow Crash** (proven by just setting the field) |
| `m_CheatBigHeadCrash` (+94) | `sub_820B8F80`, `sub_820B90F8`, checker | **Big Head**; setting the field is not enough, the checker applies the scale to the players on toggle (code: pause + RT + X X Y A, proven) |
| `m_SlowMotion` (+80, 1.0) | camera `sub_820E0498`, `CUberManager::vf10` | accepts the value; the `GameTimeGetMilliseconds` clock doesn't change, effect unproven |
| `m_MemoryUseDebugPackages` (+84) | `sub_8224D488`, `sub_8224E068` | loads `GlobalPackagesDebug.p3d` instead of `GlobalPackages.p3d` (untested) |
| `m_DrawPlayerPosition` (+100), `m_DrawRoomNumber` (+92), `m_MemoryDrawHUD` (+71) | `sub_82143BB8`, `sub_82250510`, `CMemoryManager::vf10` | debug text drawing seems compiled out (untested) |
| `m_UseDevToolMemory` (+85), `m_MemoryUseBudgeting` (+75), `m_MemoryDoASyncLoading` (+69) | memory management | risky |
| `m_CameraFOV`, `m_CameraBlendTransition`, `m_CameraAspect` | camera | tunable |
| `m_PAL`, `m_Nordic`, `m_Sound` | video, language, sound | — |

No C++ reader (they only exist in Lua): `m_DebugDecisionTreeLoad`, `m_SelectButtonDebugCamera`,
`m_ManualCameraController`, `m_DrawFrameRate`, `m_PrintActorMemUsage`, `m_PrintDeterminismGameState`,
`m_FileMonitor`, `m_LockToVSync`, `m_DrawHUD`, `m_Render*`.

The cheat checker (`sub_821DB680`) runs in `CFrontendManager`'s update with the game paused (bit 0x10 of
`frontend+16653` = "paused" on the previous frame) and uses the input map `EInputMapType_CHEAT` (3): ACCEPT (RT) +
LEFT → Shadow, ACCEPT + RIGHT → Big Head. No other event is read; `GOD_MODE` (42) and `RESURRECT` (32) are in the
enum with no code.

### Cheat menu (issue #20, `runtime/dev/cheat_menu.*`)

A new code in the style of the originals (pause, hold RT, **Y Y X X**; Shift + Tab Tab Backspace Backspace on the
keyboard; taps on the top left/right/left/right corners on a touch screen or with the mouse) opens a menu drawn by
the runtime over the pause (nodes 1081 / 1109 / 1134), in the style of the game's message box. The game's checker
(`sub_821DB680`) is already hooked in `online/mp_menu.cpp` and only knows the sequences of the
`EInputMapType_CHEAT` map, so the new code is read on controller 0 in `kernel/xam_input_imports.cpp`, before the
game sees it. It doesn't open in an online session.

| Item | How |
|---|---|
| Invincibility | `dev::SetInvincible` (the `AdjustHitpoints` hook above) |
| +1 life | `EStatInt_LifeCount` = stat 81, class 1 (what the 1UP and death write with `SetValueInt` `sub_82247FB8`); up to 99 (the game has no maximum) |
| 1-hit titan | `CJackingBehaviour` (the titans' stamina): `sub_8211FD78(this, f1 = delta)` adds to `*(this+40)` (maximum `*(this+44)`) and at <= 0 writes state 2 (stunned) to `+1116`. With the cheat any loss becomes -1e9. `ResetStun` (`sub_82120880`, "stamina = fraction of the maximum") is left out |
| Disable AI | the three steps of `CAIManager::vf10` (`sub_82098DB8`, `sub_820985E0`, `sub_82097E68`: decision trees and tasks) stop running, as on a multiplayer client (which skips the whole `vf10`) |
| Unlocks | `dev.unlock_moves()` / `dev.unlock_skins()` (+ `[dev] hulk_skin`) / `dev.unlock_levels()` / `dev.unlock_all()`: the game's objectives, written to the save when it saves; so each asks for a second A |

### Mojo without the 100,000 limit (issue #13)

The console's `mojo <n>` adds through the native `CStatsManager::IncrementValueInt` (`sub_82248F88`, stat 21 =
`EStatInt_MojoCount`), without passing the number through Lua (the game's Lua numbers are `float`: integers are
only exact up to 2^24). Mojo is an `unsigned int` added without checks in classes 0 and 1
(`GetValueInt(class, stat)` = `*(this + 4 * (93 * class + stat + 114))`); the command keeps the total between 0 and
2^31 - 1 (2,147,483,647), so no code that reads it as signed sees it negative.

## 5. Skins

The `ESkin` enum has 25 values. The game unlocks 20 (list at `0x824A8218`, exactly 20 positions): Crash (21), 17
enemy skins by count of jacks/defeats (stats `EStatInt_*Jacked` / `*Deaths`, `Unlock<X>Skin` functions of
`objectives.lua`), Halloween (24, 50% of the game) and Valentine (23, all gold idols). Cortex (1), Yuktopus (18),
Uka Uka (19), Nina SpiderBot (20) and **Crash_Hulk (22)** are never unlocked; 18-20 don't even have a name in the
action's table (crash). Crash_Hulk has a name and a voodoo doll in the menu (`c_voodooFE_ball_crashhulk`) and
enters the list with `dev.unlock_skin(ESkin_Crash_Hulk)`.

**How the game applies a skin** (`runtime/dev/dev_skins.cpp`):

| What | Where |
|---|---|
| ESkin → name | `sub_82215548` (table: 0 Chiratta ... 17 Scorporilla, 21 Crash, 22 Crash_Hulk, 23 Valentine, 24 Skeleton = Halloween; 18-20 unnamed) |
| ESkin → template | `sub_82215730`: hash of `"Characters:" + ("Crash_" except for 21) + name` (the game's name hash, `sub_822846C0`, h = h*31 + c): the template `Characters:Crash_Ratcicle` etc. of `levels\GlobalPackages.p3d` |
| current skin | `0x824A8270`, the template's hash (read by `sub_822159E8`, written by `sub_822159C0`; `Characters:Crash` at boot, `sub_82421420`); not saved |
| `Frontend:SelectSkin` (WEAR) | `sub_820F6180` → `sub_821D9270(frontend, skin)`: changes the current skin, loads the new template's package (`CStreamManager` `sub_8224D3C8`) and releases the old one (`sub_8224CEC8`) |
| skin screen | `CSkinScreenAction` (`sub_820BBB68(screen, skin)`: its own switch ESkin → preview template and text index; skin shown at `0x82497508` {skin, index, hash}); left/right = `sub_822159F8` (next/previous in the unlocked list) |
| level load/unload | `CStreamManager::vf05` (`sub_8224E068`) loads player 2's template and the current skin's; `vf04` (`sub_8224FAD8`) releases them |
| spawning | `CActionSpawnPlayer` (constructor `sub_822114E8`) keeps the current skin's hash (+8) and creates that template |
| moves | Crash's fight tree (`HLSkinWeapon`, `ContentX` branches): `Crash:CheckSkinType(ESkin)` (`sub_821534A0` = `sub_82215730(skin) == current`) → `self:SetWeaponType("Crash_X")` |
| cutscenes | `CCinematicActorAction::vf04` (`sub_821B6388`): the Crash actor of a scene is `current hash + "_nis_NN"` |

**Changing it with the game running** (`skin <name>` in the console): in the frontend (HUB, menus) the runtime calls
the same `sub_821D9270` as WEAR. Inside a level, swapping the live player's template is not safe (the old package is
in use); the skin stays pending and is applied just before the `vf05` of the next load (`vf04` has released the old
one and `vf05` loads the new one); `skin <name> now` does that and restarts the level (`UberManager:ForceReload`,
which goes through `vf04`/`vf05`). Proven with Ratcicle and Crash_Hulk on L1_E1 (`console_dev`, `console_hulk`).

**Crash_Hulk (22) was left half done in the game**, and the runtime completes it:

1. **Wrong template name**: `sub_82215730` builds `Characters:Crash_Crash_Hulk` (prefix `Crash_` + name
   `Crash_Hulk`), which doesn't exist; the template is `Characters:Crash_Hulk` (package `ab4cc04a`, with model
   `344a15f9` = `Crash_HulkShape`). The hook returns the right hash for 22 (and normal Crash's for 1, 18, 19 and 20,
   which used to crash or give nothing).
2. **No collision**: the `crash` object of the Hulk packages has no `crashEllipsoidShape` nor
   `Interactor_VolumeShape` (the other 20 skins do): Crash spawned and **fell through the floor**.
   `CPhysicsBehaviour::vf12` (`sub_82147568`) and `CIntersectionBehaviour::vf12` (`sub_8211EA88`) look for the parts
   in the template's package entry (r5, the `CStreamManager` entry at `*0x824A90CC`, hash at +20); for the Hulk the
   runtime passes normal `Characters:Crash`'s entry (always loaded: it is player 2's template).
3. **Skin screen**: the switch of `sub_820BBB68` sends 1, 18-20 and 22 to "none", which released the previous
   preview and then read it (a crash on reaching the Hulk with left/right). For 22 the hook does what the switch
   does for the others, with the Hulk's template and the game's own texts 22 ("CRASH HULK" / "CRASH!": the text
   lists have all 25).
4. **No room to unlock it**: the list of 20 is already taken by the 20 retail ones. With `[dev] hulk_skin = true`
   (`unlock skin hulk`/`unlock all` in the console) `IsSkinUnlocked` (`sub_82215900`) says yes for 22 and left/right
   on the skin screen (`sub_822159F8`) go through the Hulk after the last of the list. It has no doll of its own in
   the HUB: it shows when you open any unlocked skin and move with left/right.
5. **Cutscenes**: there is no `Characters:Crash_Hulk_nis_NN`; while it is the current skin, the cutscene actor uses
   normal Crash's (the hook swaps the current hash only during `sub_821B6388`).

Evidence: `console_skin_menu` (HUB → RATNICIAN SKIN → right: CRASH HULK → WEAR → CONTINUE STORY → the level with
the Hulk), screenshots in `build\console\`.

## 6. Other findings

- **Levels outside the campaign** on the disc: `levels\SoundTest` (in the game's list as index 20; it lacks
  `spawn_normal.blua` and `cameraoverrides.blua`, and without them loading crashes the game; with a mod providing
  both as empty Lua it loads: `private\assets\test_mods\dev\soundtest`), `levels\AI_pathfind` and
  `levels\CombatArena01` (shells only: skybox and cameras, not in the list). The name dictionary also mentions
  `TestLevel`, `TestLevel2`, `Arttest01` and `cinematics\crash_test.p3d`, which are not in the RCF.
- **Test props** (`prp_TestRamp`, `prp_MoveTest`, `RyanTestPropTemplate`...) in `NonSpawnableTemplateActor`.
- **Build globals**: `RAD_RELEASE = true`, `RAD_DEBUG = RAD_TUNE = false`, `_BREAK`, `breakpoint`, `g_bLiveTuning`.
- **Frontend**: no debug page; only the known Wii/PS2 remains and `ExitShowXenonDeviceSelect`.
- **Texts**: nothing about cheats/debug in the text bibles.
- **printf/DbgPrint**: only 3 `DbgPrint` calls (CRT/D3D); the game's debug log was compiled out. What is left is the
  CRT's stdout (Lua `print`), now in the log.

## Risks

- Native methods with wrong arguments crash the game (no validation). **Lua** errors are safe now.
- `m_UseDevToolMemory` / `m_MemoryUseBudgeting` / debug packages affect allocation: don't use in normal play.
- Chunks run in the game's state: global variables stay until you leave the level.
- `dev.unlock_all` changes progress: only on test saves (the profiles use `tests\userdata_base`).
- Objectives (`NewObjective`) have limits that crash the game or fail silently: an objective of ~200 steps never
  runs; 9 objectives created in the same frame crash (`sub_82200E60`); enum values with no name in the action's
  table crash (skins 18 Yuktopus, 19 Uka Uka, 20 Nina; concept art 20-24; enemy info 1 Cortex). The skin list holds
  20: with Crash_Hulk the last retail one (Ratcicle) doesn't fit (which is why the console keeps the Hulk in
  `[dev] hulk_skin`, outside the list).
- Console: `unlock all` is written to the save when the game saves (it is the game's progress); `level` inside a
  level restarts in the new one (`UberManager:SetLevelIndex` + `ForceReload`; `StartLevelByName` in game leaves the
  game waiting for the menu and hangs), outside it goes through the HUB or the main menu; other screens wait until
  you reach one of the two.

## Follow-ups (promising, unfinished)

1. ~~**A `.blua` decompiler**~~: done in `tools/luadec.py`; the 723 rebuilt scripts compile in the game's compiler
   (profile `dev_luadec`).
2. **Implement the `testManager`** that `TestLevels.lua` expects (`SendControllerChange`, `TestGetMicroseconds`,
   `IsFrontEndLoaded`) on top of the runtime's input: the developers' test scripts would run again.
3. **Full GameLink**: find the argument format (ids `@@OBJ:n@@`) of `GetFieldList`/`DumpValues`/`ToggleField`.
   (Sending Lua with the game running already works through the developer console, `lua <code>`; what is missing is a
   channel from outside the game, a pipe or local port, like the PC GameLink.)
4. **Unlock the rest** (play zones, mojo rooms, concept art 0-19, enemy info, tutorials): small objectives, one per
   chunk, should work (unverified); and read the save state to prove it.
5. ~~**Crash_Hulk in game**~~: done (section 5).
6. ~~**Big Head by flag only**~~: done through the console (`bighead on|off`, `dev::SetBigHead`, the same scale as
   the checker); only a `CRASH_DEV_BIGHEAD` variable for profiles is missing (today:
   `dev_console = [..., "bighead on"]`).
7. **Invincibility against pits**: hook `CDeathTriggerVolumeBehaviour` / respawn.
8. **Teleport to checkpoints**: list each level's locators (`CWorldManager`, skip points) and use
   `DO_TeleportPlayer` / `DO_SkipAhead`; skip ahead did nothing in L1_E1's village.
9. **Slow motion / frame step**: understand what `m_SlowMotion` scales in `CUberManager::vf10`.
10. **Debug drawing** (`m_DrawPlayerPosition`, `m_DrawRoomNumber`, `%.2fms (%2.0ffps)`): see whether the path to the
    text still exists and only the print function is missing.
11. **SoundTest/CombatArena01**: see whether there is geometry (free camera) or only the sound test.
