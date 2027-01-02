-- Profiles mp_titan2_host + mp_titan2_client (config/run.toml): a Spike in front of each player's Crash
-- (the L1_E1 start: the host's P1 and P2). Each player stuns and jacks its own; the client's leaves first.
@gameplay_ready+2
dev.objective("mp_titan", function(o)
  o:DO_SpawnEnemy("MpTitanGroup", "MpTitanA", "Characters:Spike", "NIS_20", "", 20, false)
  o:DO_SpawnEnemy("MpTitanGroup", "MpTitanB", "Characters:Spike", "NIS_20", "", 20, false)
end)
@gameplay_ready+4
local streamer = objectManager:lookupObject(":Streamer")
local p = dev.pos()  -- the host walked aside first; on a client the host's records place them
for name, at in pairs({ MpTitanA = { p.x, p.y + 0.5, p.z - 2.5 }, MpTitanB = { -57.0, -1.2, 61.3 } }) do
  local a = streamer:GetActorByName(name) or streamer:GetActorByName("ref_" .. name)
  if a ~= nil then
    a.m_BehaviourController.m_PhysicsBehaviour:Teleport(tovector(at[1], at[2], at[3]))
    devprint("mp titan " .. name)
  else
    devprint("mp titan missing " .. name)
  end
end
