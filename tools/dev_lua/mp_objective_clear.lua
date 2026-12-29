-- Test helper for two windows (mp_m3_host + mp_m3_client): pushes the level along by emptying the first fights'
-- enemy groups, one every few seconds; then tools/objective_compare.py shows whether the client ran the same
-- objective steps. Give it to BOTH windows (--set dev_lua_file=...): the client's copy of each objective only
-- runs what the host ran, and without it the client never empties its own groups.
-- See docs/internals/online-drops-study.md.

@gameplay_ready+15
dev.objective("probe_clear_1", function(o) o:DO_ClearSpawnGroup("L1_E1CombatGroup1") end)
@gameplay_ready+22
dev.objective("probe_clear_2", function(o) o:DO_ClearSpawnGroup("L1_E1CombatGroup1") end)
@gameplay_ready+29
dev.objective("probe_clear_3", function(o) o:DO_ClearAllSpawnGroups() end)
@gameplay_ready+36
dev.objective("probe_clear_4", function(o) o:DO_ClearAllSpawnGroups() end)
