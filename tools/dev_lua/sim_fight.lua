-- Profiles sim_a + sim_b (config/run.toml): the lockstep bench's fights, titans and zone changes. Times are
-- @sim+<seconds of simulation>, so both copies run each block on the same step; the pads that stun, jack,
-- ride and leave the Spikes are in runtime/online/mp_sim.cpp.
-- Six cycles of 100 s (10 minutes); mp_sim.cpp repeats the pads with the same period. Spikes are spawned only
-- in the first three: a 13th dev spawn crashes the game (null entry in the list sub_82200BD0 walks).
@sim+15
dev.objective("sim_fight_1", function(o)
  o:DO_SpawnEnemy("SimGroup1", "SimSpike1", "Characters:Spike", "NIS_20", "", 20, false)
  o:DO_SpawnEnemy("SimGroup2", "SimSpike2", "Characters:Spike", "NIS_20", "", 20, false)
end)
@sim+19
local streamer = objectManager:lookupObject(":Streamer")
for i = 0, 1 do
  local name = "SimSpike" .. (i + 1)
  local a = streamer:GetActorByName(name) or streamer:GetActorByName("ref_" .. name)
  if a ~= nil then
    local p = dev.pos(i)
    a.m_BehaviourController.m_PhysicsBehaviour:Teleport(tovector(p.x, p.y + 0.5, p.z - 2.5))
    devprint("sim spawned " .. name)
  else
    devprint("sim missing " .. name)
  end
end
@sim+50
dev.teleport(220, 60, 46, 0)
dev.teleport(222, 60, 46, 1)
@sim+58
dev.objective("sim_fight_2", function(o)
  o:DO_SpawnEnemy("SimGroup3", "SimSpike3", "Characters:Spike", "NIS_20", "", 20, false)
  o:DO_SpawnEnemy("SimGroup4", "SimSpike4", "Characters:Spike", "NIS_20", "", 20, false)
end)
@sim+62
local streamer = objectManager:lookupObject(":Streamer")
for i = 0, 1 do
  local name = "SimSpike" .. (i + 3)
  local a = streamer:GetActorByName(name) or streamer:GetActorByName("ref_" .. name)
  if a ~= nil then
    local p = dev.pos(i)
    a.m_BehaviourController.m_PhysicsBehaviour:Teleport(tovector(p.x, p.y + 0.5, p.z - 2.5))
    devprint("sim spawned " .. name)
  else
    devprint("sim missing " .. name)
  end
end
@sim+90
dev.teleport(-3.9, 66, 377.6, 0)
dev.teleport(-1.9, 66, 377.6, 1)
@sim+115
dev.objective("sim_fight_3", function(o)
  o:DO_SpawnEnemy("SimGroup5", "SimSpike5", "Characters:Spike", "NIS_20", "", 20, false)
  o:DO_SpawnEnemy("SimGroup6", "SimSpike6", "Characters:Spike", "NIS_20", "", 20, false)
end)
@sim+119
local streamer = objectManager:lookupObject(":Streamer")
for i = 0, 1 do
  local name = "SimSpike" .. (i + 5)
  local a = streamer:GetActorByName(name) or streamer:GetActorByName("ref_" .. name)
  if a ~= nil then
    local p = dev.pos(i)
    a.m_BehaviourController.m_PhysicsBehaviour:Teleport(tovector(p.x, p.y + 0.5, p.z - 2.5))
    devprint("sim spawned " .. name)
  else
    devprint("sim missing " .. name)
  end
end
@sim+150
dev.teleport(-194.6, 78, 239.3, 0)
dev.teleport(-192.6, 78, 239.3, 1)
@sim+158
dev.objective("sim_fight_4", function(o)
  o:DO_SpawnEnemy("SimGroup7", "SimSpike7", "Characters:Spike", "NIS_20", "", 20, false)
  o:DO_SpawnEnemy("SimGroup8", "SimSpike8", "Characters:Spike", "NIS_20", "", 20, false)
end)
@sim+162
local streamer = objectManager:lookupObject(":Streamer")
for i = 0, 1 do
  local name = "SimSpike" .. (i + 7)
  local a = streamer:GetActorByName(name) or streamer:GetActorByName("ref_" .. name)
  if a ~= nil then
    local p = dev.pos(i)
    a.m_BehaviourController.m_PhysicsBehaviour:Teleport(tovector(p.x, p.y + 0.5, p.z - 2.5))
    devprint("sim spawned " .. name)
  else
    devprint("sim missing " .. name)
  end
end
@sim+190
dev.teleport(220, 60, 46, 0)
dev.teleport(222, 60, 46, 1)
@sim+215
dev.objective("sim_fight_5", function(o)
  o:DO_SpawnEnemy("SimGroup9", "SimSpike9", "Characters:Spike", "NIS_20", "", 20, false)
  o:DO_SpawnEnemy("SimGroup10", "SimSpike10", "Characters:Spike", "NIS_20", "", 20, false)
end)
@sim+219
local streamer = objectManager:lookupObject(":Streamer")
for i = 0, 1 do
  local name = "SimSpike" .. (i + 9)
  local a = streamer:GetActorByName(name) or streamer:GetActorByName("ref_" .. name)
  if a ~= nil then
    local p = dev.pos(i)
    a.m_BehaviourController.m_PhysicsBehaviour:Teleport(tovector(p.x, p.y + 0.5, p.z - 2.5))
    devprint("sim spawned " .. name)
  else
    devprint("sim missing " .. name)
  end
end
@sim+250
dev.teleport(-3.9, 66, 377.6, 0)
dev.teleport(-1.9, 66, 377.6, 1)
@sim+258
dev.objective("sim_fight_6", function(o)
  o:DO_SpawnEnemy("SimGroup11", "SimSpike11", "Characters:Spike", "NIS_20", "", 20, false)
  o:DO_SpawnEnemy("SimGroup12", "SimSpike12", "Characters:Spike", "NIS_20", "", 20, false)
end)
@sim+262
local streamer = objectManager:lookupObject(":Streamer")
for i = 0, 1 do
  local name = "SimSpike" .. (i + 11)
  local a = streamer:GetActorByName(name) or streamer:GetActorByName("ref_" .. name)
  if a ~= nil then
    local p = dev.pos(i)
    a.m_BehaviourController.m_PhysicsBehaviour:Teleport(tovector(p.x, p.y + 0.5, p.z - 2.5))
    devprint("sim spawned " .. name)
  else
    devprint("sim missing " .. name)
  end
end
@sim+290
dev.teleport(-194.6, 78, 239.3, 0)
dev.teleport(-192.6, 78, 239.3, 1)
@sim+350
dev.teleport(220, 60, 46, 0)
dev.teleport(222, 60, 46, 1)
@sim+390
dev.teleport(-3.9, 66, 377.6, 0)
dev.teleport(-1.9, 66, 377.6, 1)
@sim+450
dev.teleport(-194.6, 78, 239.3, 0)
dev.teleport(-192.6, 78, 239.3, 1)
@sim+490
dev.teleport(220, 60, 46, 0)
dev.teleport(222, 60, 46, 1)
@sim+550
dev.teleport(-3.9, 66, 377.6, 0)
dev.teleport(-1.9, 66, 377.6, 1)
@sim+590
dev.teleport(-194.6, 78, 239.3, 0)
dev.teleport(-192.6, 78, 239.3, 1)
