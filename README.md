Wires
=====
A native skirmish AI for [Zero-K](https://zero-k.info), forked from [CircuitAI](https://github.com/rlcevg/CircuitAI).

**Latest release: [0.3.0](https://github.com/tellistone/CircuitAI-wires3/releases/tag/v0.3.0)** · Download: [Windows](https://github.com/tellistone/CircuitAI-wires3/releases/download/v0.3.0/Wires-0.3.0-win64.zip) · [Linux](https://github.com/tellistone/CircuitAI-wires3/releases/download/v0.3.0/Wires-0.3.0-linux64.zip) · Licence: GPL v2 · Upstream: [rlcevg/CircuitAI](https://github.com/rlcevg/CircuitAI) `zk` branch

Wires is Circuit, taken further. It keeps Circuit's engine, its config files and its way of thinking about the game, and
adds a few hundred changes to how the army fights, flees, raids, defends and builds. The goal is an AI that plays well
above Circuit's hardest setting, Brutal, without becoming a different AI: think of it as **Brutal+**.

In the latest benchmark Wires won **141 of 200** 1v1 games (70%) against ZKGBAI 0.4.0. See [Benchmark](#benchmark).

The full list of changes is in [CHANGELOG.md](CHANGELOG.md).

## Design philosophy

Zero-K has two strong AIs, and they are built in opposite ways.

**ZKGBAI is the NATO approach.** It has lots of specialised parts: per-unit skills, hand-built squads and bespoke
behaviour for particular units and situations. Each part can be very good at its job, and the AI as a whole is as good
as the coverage of its parts.

**Wires is the Soviet approach.** It keeps Circuit's small set of generic controllers (attack groups, raid groups,
scouts, artillery, anti-air, defence, builders) and makes each of them good enough to handle every unit that is handed
to it. A unit type doesn't get its own code; it gets a role and a few attributes in `behaviour.json`, and the shared
controllers do the rest. When something goes wrong for one unit, the fix goes into the controller, so every unit that
uses it benefits.

In practice that means:

- **Few controllers, applied everywhere.** New behaviour is a better rule for a whole task, not a special case for one
  unit. Where a unit really is different (a jumper, a cloaker, a unit that must stay planted), it gets a reusable
  attribute that any unit type can take, not a script of its own.
- **Doctrine lives in config.** Roles, attributes, thresholds and curves are in the JSON files under
  [data/config](data/config). Nearly every new feature has a switch, and a missing key means the old Circuit
  behaviour, so the AI can be tuned, and new features tested, without a rebuild.
- **Mass and timing over micro.** Wires wins by getting more force to the right place before the enemy does, by not
  throwing units away, and by out-expanding the opponent, rather than by clever per-unit tricks.
- **Measured, not guessed.** Changes are judged in seeded, paired headless games against ZKGBAI, and the changelog
  says how each one scored, including the ones that made no difference.

## What Wires adds to Circuit

Everything below is in the 0.3.0 config. The [changelog](CHANGELOG.md) has the details, the config keys and the
test results for each one.

### Knowing who gets there first

- **Arrival map.** The strategy controller works out, along both sides' real routes, which side can bring matching
  force to each part of the map first. Attack groups avoid routes over ground the enemy reaches first, choose targets
  the enemy reinforces late, and wait at front points they hold. Raid groups, scouts, artillery, anti-heavies and
  commanders use the same map to choose where to go and where to run to.
- **Strategic controller.** Picks where ground attack groups go when nothing is near them, instead of drifting to the
  nearest target.
- **Fire band.** Attack groups stand where they reach their target and it doesn't reach them, using both sides' real
  weapon ranges.

### Fighting and not dying

- **Threat-aware movement everywhere.** Scouts, raid groups, attack groups and anti-air check danger where they stand
  and along their path, not only at the destination, and break off early. Routes and firing spots keep a margin under
  the danger line, and groups react as soon as a turret is seen ahead.
- **Real escapes.** A fleeing unit searches the ground around it and runs to where it has the most lead over the
  enemies chasing it, toward a stronger friend, a defended spot or the next raid, and never past a known turret.
- **Cluster attacks and set pieces.** Groups gather and strike together, and step back on the side where they have the
  most time.
- **Line formation.** Attack groups keep a line instead of bunching on a point or arriving in a column.
- **Specialist behaviour as shared attributes.** Kiting, reload scooting, jumpers that land in the fight, cloaked
  routes for anti-heavies, melee units that spread over targets and keep out of death explosions, plants that hold
  next to their targets, and artillery and anti-heavies that flee melee mobs.
- **Gunship task.** Aircraft get their own copy of the attack task, tuned on its own.
- **Anti-air.** AA squads stay leashed to what they protect, flee early, pick firing spots by threat, and no longer
  join attack groups. A dedicated AA turret picker has its own budget.

### Raiding and raid defence

- **Raids that go for undefended mexes,** spread over targets and flee to the next raid.
- **Scouts that scout the enemy side first** and turn to raiding once they find prey.
- **Raid defence.** Pickets on exposed mexes and constructors, converges onto incoming raids, anchored riots, fortified
  factories, and an answer to early raider rushes on the base.
- **Guards that interpose.** Builder guards stand between their charge and the enemy instead of following it.
- **Priority repair.** Damaged heavies and other flagged units go to safety and constructors meet them to repair.

### Building and economy

- **Chokepoints.** Terrain analysis of chokes, regions and lanes for placing towers, radar and the army (see
  [doc/chokepoints.md](doc/chokepoints.md) and the `choke_overlay` chat command).
- **Turret picker.** One scorer for every turret spot, a single turret budget, callers that build at our line's chokes
  and at the enemy's, and the creep, which walks turrets out along the chokes to just outside the enemy's static range.
- **Energy grid.** Solars and winds fill the gaps of a planned grid, consumers get linked to a grid with enough energy,
  and geothermal vents are used and defended.
- **Economy that follows the game.** `ms_pull` scales with income and the army balance; factories, constructors and
  turret budgets follow income, map size and how crowded the map is; lost mexes and factories are rebuilt once safe.
- **Superweapons that aim.** Big Bertha, Disco Rave Party and Starlight aim by priority lists, and big artillery is
  placed where its shells clear the terrain.

### Allies and tooling

- **Team play.** Attack groups count allied cover, builders help allies' big projects, and allied AIs share work such
  as the arrival map's routes.
- **Logs for tuning.** With `debug_log` on in `behaviour.json`, the AI writes a once-a-minute summary of what each
  system did (losses by activity, raids, turrets, builders and more), and a slow frame names itself in the infolog.

## Benchmark

The latest full benchmark played Wires against **ZKGBAI 0.4.0** in **200 headless 1v1 games** on a pool of 30 maps,
with both AIs on their default configs.

| | Result |
|---|---|
| All 200 games | **141 wins (70%, 95% range 64% to 76%)** |
| Leaving out the two water maps (Izki Channel, Cull) | 134 of 186 (72%) |
| Crashes, timeouts | none |

- **Where Wires wins:** it pulls ahead between minutes 5 and 10 (14.0 mexes at 10 minutes against ZKGBAI's 11.9) and
  trades better, losing 19% less metal than the build before it for about the same metal killed. With four or more
  extra mexes at 10 minutes it won 84 of 84.
- **Where it still loses:** hover and shield starts against ZKGBAI's amphibious start (0 of 10), ship-against-ship
  play on Izki Channel (1 of 6), and the maps Vittra (1 of 6) and Random Plateaus (2 of 6). Wires also gets its first
  fusion later than ZKGBAI.
- **Setup:** Recoil 2026.11.08, Zero-K master-ac6cc5b, 75 minute cap, a fixed map and side for each game number, and a
  speed ceiling of 5x (games averaged about 3x). The tested build was `zk` at the merge of PR 346. Later changes (CPU
  savings for the arrival map, PRs 347 and 348, and a crash fix for team games, PR 349) were not in this run.
- **For comparison:** builds from earlier in December, on the same games without the speed ceiling, won 79 to 91 of
  200. Part of the jump since then may come from the speed ceiling itself, which gave the same build 7 more wins in a
  100-game control.

## Requirements

* [Recoil engine](https://github.com/beyond-all-reason/RecoilEngine) (tested with 2026.11.08) and its source tree to build against
* A C++20 compiler (gcc on Linux, mingw-w64 for Windows builds)
* SDL2 (optional)

## Compiling

Wires builds as the `CircuitAI` target inside the Recoil engine source tree, because it needs the engine's AI wrapper
generator and headers. See the [Spring/Recoil AI wiki](https://springrts.com/wiki/AI:Development:Lang:Cpp) for the
general process. On Linux:

```
$ git clone https://github.com/beyond-all-reason/RecoilEngine.git
$ cd RecoilEngine
$ git clone -b zk https://github.com/tellistone/CircuitAI-wires3.git AI/Skirmish/CircuitAI
$ cmake -DAI_TYPES=NATIVE . && make CircuitAI
```

Always build from the `zk` branch; `master` is empty.

## Installing

The easiest way is a prebuilt zip from the [latest release](https://github.com/tellistone/CircuitAI-wires3/releases/latest):

- Windows: [Wires-0.3.0-win64.zip](https://github.com/tellistone/CircuitAI-wires3/releases/download/v0.3.0/Wires-0.3.0-win64.zip)
- Linux: [Wires-0.3.0-linux64.zip](https://github.com/tellistone/CircuitAI-wires3/releases/download/v0.3.0/Wires-0.3.0-linux64.zip)

Each zip holds a `CircuitAI/stable/` folder with the library and the data files. Unzip it into
`<Zero-K data dir>/engine/<engine version>/AI/Skirmish/`. It replaces the bundled Circuit for that engine version, so
back up the existing `CircuitAI/stable` folder first if you want to switch back.

To install your own build instead, put the built library and the [data](data) files into the engine's skirmish AI directory, the same way as for
upstream Circuit. Wires keeps Circuit's short name, so it installs as `CircuitAI`. An example location of
`libSkirmishAI.so` on Linux is `<Zero-K data dir>/engine/<engine version>/AI/Skirmish/CircuitAI/<AI version>/libSkirmishAI.so`.

The config files in [data/config](data/config) are read at game start, so most behaviour can be changed by editing
them, without a rebuild.

## Linux troubleshooting

Dead AI upon match start: make sure `libSkirmishAI.so` is compatible with `AI/Interfaces/C/0.1/libAIInterface.so`
(i.e. replace that with your own build).

There is also a [Vagrantfile](Vagrantfile) that installs the dependencies and compiles the AI in a VM: run
`vagrant up` next to it.

## Licence and credits

Wires is free software, licensed under the **GNU General Public License, version 2**, the same licence as CircuitAI.
See [LICENSE](LICENSE) for the full text. If you distribute Wires or a build of it, you must make the source available
under the same terms.

- **CircuitAI** is by [rlcevg](https://github.com/rlcevg) and its other contributors. Wires is built on their work,
  and the upstream history is kept in this repository.
- **Wires** is developed by Tully ([tellistone](https://github.com/tellistone)), with most of the code written using
  [Claude Code](https://claude.com/claude-code).
- **Bundled libraries** in [src/lib](src/lib) keep their own licences: AngelScript (zlib), JsonCpp (MIT), nanoflann
  (BSD), LEMON (Boost) and delaunator-cpp (MIT). MicroPather, in `src/circuit/terrain/path`, is under the zlib licence.

Zero-K and the Recoil engine are separate projects with their own licences.
