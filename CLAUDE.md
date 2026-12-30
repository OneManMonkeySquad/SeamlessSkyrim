# SeamlessSkyrim

An SKSE plugin for Skyrim AE 1.7.104, AE 1.6.1170, AE 1.6.353 and SE 1.5.97 that shows the space behind a
load door through its open doorway and lets the player walk through without a loading screen.
Part of it is a patch to Community Shaders, kept in a separate repo:
`E:\projects\CommunityShaders-Seamless`, branch `seamless-portal`.

## Requirements

- Give the illusion of connected spaces.
- Nothing that needs a hand-made patch per location mod. A patcher the user runs on their own
  load order is fine.
- Keep the changes to Community Shaders small.
- Prefer a robust solution to a workaround. If a fix is a workaround, say so when reporting it.

## What to read

Read what the task touches, not everything.

| File | Read it for |
|---|---|
| `docs/BUILD.md` | Building, deploying, releasing, paths on this machine, driving and testing the game, the other game versions |
| `docs/ENGINE.md` | Engine facts that were expensive to find: cells, doors, the teleport, simulation, second views, light scenes, culling |
| `docs/APPROACHES.md` | What is in use for which doors, and what was tried and dropped, before proposing a new approach |
| `docs/RENDER-BACKENDS.md` | Rendering work: who masks and lights, with the fork, without Community Shaders, with ENB |
| `docs/COMMUNITY-SHADERS-PATCH.md` | Work in the fork: its exports and what each change is for. Update it with every change to the fork |
| `docs/EVENTS.md` | What scripts and other mods' DLLs are told at a seamless crossing: as in the game, earlier, again, later, never. Update it with every change to what is sent |
| `docs/KNOWN-ISSUES.md` | Open bugs, by kind, one line each; what was tried on one in `docs/issues/` |
| `docs/future/` | Plans not started |

When a task teaches something that cost time to find out, add it in the same change: an engine
function's real behaviour or a render flag to `docs/ENGINE.md`, a trap in the tooling to
`docs/BUILD.md`. Put it in the section it belongs to, a few lines, and take out what it makes
wrong.

## Building

```powershell
tools\build.ps1             # build and copy into the game; the game must not be running
tools\build.ps1 -NoDeploy   # compile only; safe while the game runs
tools\build.ps1 -Quiet      # errors and the result line only
```

Don't call `cmake` directly: it isn't on `PATH`.

## Coding style

- No defensive programming. Don't null-check, clamp or early-return around states that shouldn't
  happen; assert or let it crash. A crash at the violated assumption is easier to find than a
  wrong frame later.
- When the number of items is guaranteed to be small, use a flat `std::vector` (linear search)
  rather than a map or set.

## The game

- Before launching, quitting or deploying, check `Get-Process SkyrimSE`. A game with no agent
  bridge (the plugin log says `agent mode: off`) is the user playing: leave it alone and ask.
- There is one game and one bridge. If the bridge answers but you didn't launch the game, another
  session is testing: don't quit or relaunch it.

## Testing a change

- Use `place_go` and `run_route` rather than walking step by step. If the place or the walk you
  need isn't stored, store it (`place_save`, `route_save`) so the next test of that door is one
  call.
- A fix for something visual counts as verified only with a capture from that place after the
  change, compared with one from before. Otherwise report it as built but not verified, and say
  what the user should look at.
- One screenshot can't show a glitch that lasts a frame or half a second (a flash on crossing, a
  door seen closed for a frame, low detail showing briefly). Take every frame instead:
  `run_route(..., capture=true)` or `capture_frames` (see `docs/BUILD.md`), before and after the
  change.
- "Run the tests" means `run_suite` (see `docs/BUILD.md`). A bug that broke a path a second time
  earns its route a place in `tools/skyrim-mcp/suite.json`, with `check` steps.
- After a shader include changes or the shader cache is cleared, shaders compile in the background
  for minutes. Don't judge a test before they are done.

## Finishing

- Commit your own work when it is finished, without asking, on the branch that is checked out, and
  name the branch in the report. Subject line: what the player now sees, as in `git log`.
- Only your own: other sessions work in the same tree. Look at `git diff` first, and where a file
  also holds somebody else's change, stage yours by hunk.
- Remove diagnostics added for the task, or make them a bridge command worth keeping. Don't leave
  them uncommitted in the working tree.
- A problem you found and didn't fix goes into `docs/KNOWN-ISSUES.md` (one line; the history in
  `docs/issues/`); one you fixed comes out, with its file.
- Add your change to `## Latest` in `CHANGELOG.md` (renamed to the version on release). It is read
  by players on the mod page:
  - One line, two at most: what the player now sees or can do. Not how or why it was done.
  - Fixes: "No crash when …", "No black doorway at …". Add "instead of …" only when the old
    behaviour is needed to recognise the bug.
  - Name a setup only when the change is limited to it (Open Shaders, without Community Shaders,
    an AE version). One place in parentheses, only when it helps find the case.
  - No engine or code terms (merge, attach, cell, hook, shader file names). Numbers only when
    they are the point, such as a hitch's milliseconds.
  - Several commits about one thing make one entry. Bold only the two or three headline entries
    of a release.