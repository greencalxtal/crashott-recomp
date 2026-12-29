-- Test helper: spawns a mix of enemies/titans near the player for MP sync tests.
-- Use with: dev_lua_file = "tools/dev_lua/mp_spawn_test.lua" (or CRASH_DEV_LUA_FILE)
-- Spawns are done by objective so the game creates them properly.
-- Note: too many dev spawns can crash (sim_fight.lua saw issues around 13th).

@gameplay_ready+2
dev.objective("mp_spawn_mix", function(o)
  -- A mix of small enemies and titans. Names must be unique per level.
  o:DO_SpawnEnemy("MpTestGroup", "MpTest_Spike1",   "Characters:Spike",      "NIS_20", "", 20, false)
  o:DO_SpawnEnemy("MpTestGroup", "MpTest_Ratcicle1","Characters:Ratcicle",   "NIS_20", "", 20, false)
  o:DO_SpawnEnemy("MpTestGroup", "MpTest_Brat1",    "Characters:BratGirl",   "NIS_20", "", 20, false)
  o:DO_SpawnEnemy("MpTestGroup", "MpTest_Snipe1",   "Characters:Snipe",      "NIS_20", "", 20, false)
  o:DO_SpawnEnemy("MpTestGroup", "MpTest_Sludge1",  "Characters:Sludge",     "NIS_20", "", 20, false)
  o:DO_SpawnEnemy("MpTestGroup", "MpTest_Battler1", "Characters:Battler",    "NIS_20", "", 20, false)
end)

@gameplay_ready+4
local streamer = objectManager:lookupObject(":Streamer")
local p = dev.pos()
local offsets = {
  MpTest_Spike1    = {  2.5, 0.5, -3.0 },
  MpTest_Ratcicle1 = { -2.5, 0.5, -3.0 },
  MpTest_Brat1     = {  4.0, 0.5, -5.0 },
  MpTest_Snipe1    = { -4.0, 0.5, -5.0 },
  MpTest_Sludge1   = {  0.0, 0.5, -6.0 },
  MpTest_Battler1  = {  1.5, 0.5, -8.0 },
}
for name, off in pairs(offsets) do
  local a = streamer:GetActorByName(name) or streamer:GetActorByName("ref_" .. name)
  if a ~= nil then
    a.m_BehaviourController.m_PhysicsBehaviour:Teleport(tovector(p.x + off[1], p.y + off[2], p.z + off[3]))
    devprint("mp spawn: " .. name)
  else
    devprint("mp spawn missing: " .. name)
  end
end
