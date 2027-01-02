-- Profiles mp_titan_host + mp_titan_client (config/run.toml): both machines spawn the same Spike, under the
-- same name, in front of the host's Crash. The host stuns and jacks it (CRASH_DEV_ONE_HIT_TITANS), rides
-- it, and leaves it; each log says where the titan and the players are.
@gameplay_ready+2
dev.objective("mp_titan", function(o) o:DO_SpawnEnemy("MpTitanGroup", "MpTitanSpike", "Characters:Spike", "NIS_20", "", 20, false) end)
@gameplay_ready+4
local streamer = objectManager:lookupObject(":Streamer")
local a = streamer:GetActorByName("MpTitanSpike") or streamer:GetActorByName("ref_MpTitanSpike")
if a ~= nil then
  local p = dev.pos()
  a.m_BehaviourController.m_PhysicsBehaviour:Teleport(tovector(p.x, p.y + 0.5, p.z - 2.5))
  devprint("mp titan spawned")
else
  devprint("mp titan missing")
end
