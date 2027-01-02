-- Test helper: spawns a mix of enemies/titans near the player for MP sync tests.
-- Use with: dev_lua_file = "tools/dev_lua/mp_spawn_test.lua" (or CRASH_DEV_LUA_FILE)
-- Spawns are done by objective so the game creates them properly.
-- Only Spikes: in L1_E1 the other types crash the game when an objective spawns them (measured: Ratcicle,
-- BratGirl, Snipe, Sludge and Battler each crash ~12 s in, in CPlaySequenceLayer::vf12 or sub_8224B9A8, with
-- or without the NIS argument; a lone Spike runs). See docs/internals/online-hybrid-plan.md.

@gameplay_ready+2
dev.objective("mp_spawn_mix", function(o)
  o:DO_SpawnEnemy("MpTestGroup", "MpTest_Spike1", "Characters:Spike", "NIS_20", "", 20, false)
  o:DO_SpawnEnemy("MpTestGroup", "MpTest_Spike2", "Characters:Spike", "NIS_20", "", 20, false)
end)

@gameplay_ready+4
local streamer = objectManager:lookupObject(":Streamer")
local p = dev.pos()
local offsets = {
  MpTest_Spike1 = {  2.5, 0.5, -3.0 },
  MpTest_Spike2 = { -2.5, 0.5, -3.0 },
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
