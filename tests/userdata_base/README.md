# Test userdata

The fixed userdata of the automated tests (`tools/run_game.py`, `[paths] test_userdata` in `config/run.toml`). A run
with `userdata_mode = "copy"` (the default of every test) gets a **copy** of this folder in
`build\runs\<date>_<profile>\userdata`, so tests can overwrite saves and options without touching this folder or the
player's `dist\userdata` (used only by the `jogar` profile).

- `content\`: the 5 save slots the profiles expect (LOAD GAME on the first slot reaches the level with Crash in
  episode 2, with no cutscene).
- `settings.toml`: the runtime's default options. To test another option, use `CRASH_SETTINGS` in the profile's `env`
  instead of editing this file.

The tests' shader cache is separate, in `tests\shadercache`. Changing the saves here changes what the recorded button
profiles find in the menus.
