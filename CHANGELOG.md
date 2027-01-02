# Changelog

Changes in this fork (`tellistone/CircuitAI-wires3`, branch `zk`) on top of upstream
[rlcevg/CircuitAI](https://github.com/rlcevg/CircuitAI) `zk` (last upstream commit: `e51ba92` "Fix indentation", 2026-06-04).

## Unreleased

### Changed

- **Cerberus artillery is placed along our line (behaviour.json `turret.arty`, new).** Every `arty_interval` (20) s
  from `arty_since` (600) s, every choke of our current line is searched, one a second, each for its nearest free
  constructor that reaches it, and the best spot among them gets a Cerberus at HIGH (the account is asked only then). A spot is worth it by E alone: known enemy
  buildings in range must reach `arty_min_value` (1.34; < 0 = `min_value`) x its cost, in the search and
  on arrival; T, A, C and S still rank the spots. As `turret.heavy`: one at a time for the ally team (its own claim),
  `arty_budget` (0.25), `arty_energy` (50), `arty_cover` (40), `arty_helpers` (2). Missing or [] = off.
  After the eighth batch (most Cerberus frames killed at the front, few targets left once built, about 30% of big
  turrets' life off the grid): a Cerberus spot ranks the rear higher (F lean inverted; after the ninth batch, no F limit;
  after the tenth, `arty_min_value` 1.34); a choke is searched only when every known enemy building within reach, at full weight, could reach the bar (the rest are skipped, no search), and only searches for a big def gather the Cerberus's targets and enemy artillery; its E counts every known enemy building in range, ghosts too, each at its cost (a mex too). Heavy and arty
  spots need a grid within `big_grid_pylons` (1) pylons with `big_grid_margin` (1.5) x their neededlink of capacity
  (was: up to 6 pylons the economy would build, margin 1.1), and stay out of the range + 100 of known enemy mobiles
  with `big_arty_range` (850) or more, in the search and on arrival.

- **Missile silo picker (behaviour.json `turret.silo`, new; off).** Silos are placed by the Cerberus's sweep
  (`silo_*` keys as its `arty_*`, same values), with their own claim: one at a time for the ally team. E counts only
  known enemy buildings that cost more than `silo_target_cost` (600) or have less health than `silo_target_health`
  (400), and must reach `silo_min_value` (2.5) x its cost; a spot with F over `silo_max_front` (0.3) is refused, so it
  stands behind the turrets; no grid is needed. It is scored with its missiles' range, `silo_range` (3500), in any
  line, and a target in range of a finished silo counts nothing for the next. The list ships empty, as the AI doesn't build or
  launch missiles yet: `["staticmissilesilo"]` turns it on. A silo is charged to the turret account (`silo`), and no
  longer reads as a factory to the economy's choke worth, the allied bases and the zones kept clear around factories.

- **Turret searches are faster, with the same results.** The nearest sector a unit can reach
  (`CTerrainManager::GetClosestSector`, whose cache is dropped every 10 s) is found by rings of sectors outwards, not a
  walk over the whole area: about 0.25 ms to 1 us a lookup on Comet Catcher, for every caller (turret searches, build
  sites). A choke is also skipped for the Cerberus when no cell around it has enough known enemy building metal in
  range for the bar, and the view share (V) reads the heightmap directly.

- **Heavy turrets at the shortest choke (`turret.heavy`, new; shipped Lucifer and Desolator, default off).** A new
  turret picker caller for grid-powered heavy turrets. From `heavy_since` (600 s), every `heavy_interval` (10 s)
  while no heavy job of ours is queued or being built, it takes the live defensible choke of our current line with
  the biggest shortfall (the enemy army outside it x 1.2 that our towers there lack, as the short-choke caller reads
  it). A heavy def qualifies when that shortfall is at least `heavy_short` (0.5) x its threat. The picker places it
  about the choke's gap with its usual scoring and rules, and a new hard rule for every picker order: a grid consumer
  only on a spot in reach of a grid with enough energy (or of the pylons the economy would link). The job is
  given to our nearest free mobile ground constructor at HIGH. Ordering needs `heavy_budget` (0.25) x the
  dearest def's cost in the turret account; the full cost is charged (`heavy` in the account's log), so the account
  can go below zero. Nothing is ordered below `heavy_energy` (shipped 50, default 0) energy/s of average income.
  A heavy def's spot must reach `heavy_min_value` (shipped 1.5; default -1, `min_value`) x its cost, in the search
  and on arrival, and have at least `heavy_cover` (shipped 20, default 0) allied cover (allied armed statics, our
  attack groups and commander, as `quota.attack_ally_cover` reads it) when it is searched.
  A heavy spot that has its choke in range also adds S = min(the choke's shortfall / the def's threat, 1) x its cost x
  `heavy_short_value` (shipped 1.0, default 0), less the farther it is in range as C, in the search and on arrival
  (the shortfall then). The picker's log shows it as S.
  `heavy_helpers` (shipped 2, default 0) nearest free mobile ground constructors within `heavy_helper_reach` (2000)
  are sent to help the heavy job when it is placed, and topped up every `heavy_interval` until it is finished.
  One at a time is for the ally team: an AI's claim on a heavy job (shared, refreshed while it stands, and kept
  3 x `heavy_interval` after, so a finished turret is in the shortfall before the next is searched for) or any ally's
  heavy frame holds ours too. A frame whose build progress hasn't risen for 60 s (abandoned: ZK frames don't decay)
  no longer holds it. The job goes to the nearest free constructor that can reach the choke and whose commander.json
  jobs allow defence. A helper joins only if its walk check passes, so it can't drop the job; with none affordable,
  the turret account is asked for the cheapest heavy def only. Heavy defs are tried in the list's order, the first with a spot worth its cost
  winning (shipped: Desolator, then Lucifer), each only while the account holds `heavy_budget` x its own cost.
  A choke qualifies once its shortfall covers `heavy_short` x the weakest heavy def's threat, and then every heavy def
  may go there; S is min(the def's threat / the shortfall, 1) x its cost x `heavy_short_value`, the share of the gap
  it fills, so a stronger def is worth more, not held back.

- **The strategic controller strikes more when our army is ahead and defends more when it is behind (behaviour.json
  `quota.strategy.strike_weight`).** It is now a curve on our army's metal over the known enemy army per enemy team:
  6 at 0.75 or less, 12 at 3 or more (was 8 always). Really even armies read as about 1.4, as we only know the enemy
  units seen lately; that gives about 8. A single number still works.

- **Attack groups stand where they reach their target and it doesn't reach them (behaviour.json `quota.fire_band`, new,
  shipped true, missing = false).** Each unit's distance now follows both sides' real weapon ranges. When we outrange the
  target, our units keep outside its range plus a second of its speed, and are moved out again at the next decision when
  it closes in; before, anything from 60% of our range counted as in place, which was often inside the enemy's. Against
  a mobile target that outranges us by over 10% they go in to 70% of our range, so it stays in reach when it backs off.
  A spot out of the target's reach no longer counts the target's own threat, which the threat map
  draws past its real range. Cluster attacks use it too; raid groups and scouts don't. The `FIRE_BAND` line each
  minute (debug_log) says how long units were in the target's range. Over 100 pairs of seeded 1v1 games
  against ZKGBAI it won 75 against 69 (p = 0.34), with no clear change in losses or in the time in enemy range.

- **The strategy controller shares who can bring matching force to a spot first, by real routes (behaviour.json
  `quota.arrival_map`, new, shipped true, missing = false).** Attack groups' routes to a target cost more over ground the
  enemy gets to before them (`route_cost`), they retreat to such ground only when no other place is better,
  and with nothing to attack they wait at front points they reach first, if there are any. Needs `quota.strategy`. Logged as
  `ARRIVAL` each minute (debug_log). Over 100 pairs of seeded 1v1 games against ZKGBAI (Red Comet, 5x): 26% less army
  metal lost while retreating (95% range 10 to 38%), 76 wins against 68 (p = 0.20).

- **Between similarly near targets, attack groups prefer the one the enemy reinforces later (behaviour.json
  `quota.attack_window`, new, shipped true, missing = false).** For each target, the time between our arrival and the
  moment the enemy threat that can get there matches ours, along both sides' real routes. The shorter it is under
  `full_sec` (8), the farther the target ranks, by up to `weight` (0.8) of its distance. No target is dropped for it.
  Needs `quota.arrival_map`. Logged as `WINDOW` each minute (debug_log), with metal lost and killed by the time the
  fight had.

  About 1,000 seeded 1v1 games on it (weights 0 to 1.4, `full_sec` 2 to 20) showed no clear gain: it rarely changes the
  pick. At 8 s it won 166 of 239 against 159 without it on the same seeds (p = 0.49), and 15 and 20 s did worst of the
  ranges.

- **Raid groups and scouts use arrival too (behaviour.json `quota.raider_spot.arrival`, `quota.scout_spot.arrival` and
  `quota.arrival_map.raid_escape`, new, shipped 0.5, 0.5 and true, missing = off).** The spot they head for next loses
  up to `arrival` of its score, by how far an enemy that matches them gets there first along both sides' real routes; no
  spot is ruled out for it. A fleeing raid group (a cluster attack's too) runs to the nearest friendly group or turret
  that it gets to before a matching enemy, if there is one; else to the nearest one, as before. A raid group in a set
  piece steps back by arrival as its attack groups do. Needs `quota.arrival_map`. The `RUNNERS` line each minute
  (debug_log) says how many choices it changed. Over 100 pairs of seeded 1v1 games against ZKGBAI (Red Comet, 5x) it won
  70 against 56 (p = 0.03).

- **Artillery and anti-heavies use arrival too (behaviour.json `artillery.arrival` and `quota.arrival_map.rear_escape`, new,
  shipped 0.5 and true, missing = off).** Between firing spots about as near, they walk to the one a matching enemy gets
  to last: a spot ranks as up to `arrival` of its walk farther, and none is ruled out for it. When they flee and a
  matching enemy would be first where they run to, they run to another group or defended mex cluster that they get to
  before one, if there is one nearer than the base. They can't hold a spot alone, so matching is judged by the army there,
  not by their own power; an anti-heavy leaves out the heavies it hunts. Anti-heavy squads (not `as_artillery`) use the
  escape only. Needs `quota.arrival_map`. The `REAR` line each minute (debug_log) says how many choices it changed.

- **Commanders and their protect use arrival too (behaviour.json `quota.arrival_map.comm_escape` and `comm_jobs`, new,
  shipped true and 0.5, missing = off).** When a commander flees and a matching enemy would be first where it runs to,
  it runs to the nearest other safe spot (a group, defended mex cluster, raid defence post or factory, at last the base)
  that it gets to before one, if there is one. The turrets where `quota.protect` has it meet its defenders are picked in the
  same way, among those that pass the protect's checks. Its own force and our attack groups on their way count. Between
  jobs about as near, a commander takes the one a matching enemy gets to last: a job ranks as up to `comm_jobs` of its
  walk farther, and none is ruled out for it; urgent jobs rank as before. Needs `quota.arrival_map`. The `COMMANDER`
  line each minute (debug_log) says how many choices it changed.

- **Cluster attacks and set pieces use arrival too (the same switches).** A cluster attack's target pick and a set
  piece's choice of target break ties by `quota.attack_window`, a cluster falls back to a group or turret of ours that a matching enemy
  gets to before it only when there is no other, and a set piece's attack groups step back on the side where they have the most
  time (`quota.arrival_map`). `route_cost` no longer applies to a group in a set piece, whose walks are
  timed without it. The `WINDOW` line counts the picks of all three.

- **The arrival map costs less CPU (next to no change in play).** Allied AIs share the enemies' routes: the first to
  start a cycle makes them, and the others, whose cycles start a frame or so later, take them (half an interval old at
  most, same horizon, look and half-life; about 0.2% of the nodes change side for it). The routes and leads of raid
  groups, scouts, artillery, anti-heavies and commanders are worked out only when something reads them, few of them ever
  are, and an added one no longer holds up a frame for a map of its own. The strategy grid's route search (the
  controller's own maps too) keeps its queue in cost buckets instead of a heap and takes about a third of the time. In
  4v4s on Comet Catcher Redux the arrival map's share of the CPU falls by about four fifths, and the whole AI's by about
  a quarter.

- **`LOSSES` log (debug_log).** Each minute: the army metal we lost and killed by what the unit was doing (attack group:
  the first 20 s of a fight, later in it, walking to a target, no target, escaping; set piece, cluster, raid, scout and
  so on), units that die retreating by what they did before, and how much of it died outnumbered or to turrets.

- **Scorchers retreat at 50% health and drive straight home (behaviour.json `vehraid`).** `retreat` is 0.5 (was 0.1) and
  the `ret_fight` attribute is gone, so they no longer stop to fight on the way. At 10% most died before they were
  repaired: 6% of their retreats on Comet Catcher Redux ended in a repair.

- **The enemy line caller goes before the short choke caller (behaviour.json `turret.enemy_line_first`, new; shipped
  true, default false).** A constructor in reach of a short choke of our line never got to the enemy line, and with both
  reaches at 2000 one nearly always was. Now an open enemy line choke comes first: one no ground defence holds, and
  without an order there in the last 60 s. Held ones come after the short chokes, and a constructor that gets nothing at
  the enemy line, or waits there for the budget, may still help or order at a short choke. The jobs stay NORMAL, so a
  constructor with a better job nearer may leave one the moment it gets it; that job is dropped at once and the next
  constructor asked, where it used to hold the choke and the budget until it timed out. A commander in hide mode doesn't
  go to the enemy line first.
  Shipped `turret.enemy_line_reach` 2000 to 1000: of the turrets ordered from further away, few were built.

- **The enemy line caller and the creep pick chokes by `turret.choke_shield` too.** The enemy line caller (and the
  short choke caller at a choke also on the enemy line) took the nearest choke in reach; it now takes the one that
  shields the most of our line, else the nearest, and its `enemy_line_budget` is divided by (1 + shield /
  `choke_cap`). The creep's target exit counts as nearer the enemy by its shield (a cap's worth: half as far), and its
  lanes rank by the frontline rank x (1 + their target's shield / `choke_cap`). The shield is worked out once a frame
  (`CTurretPicker::GetChokeWorths`, again after a graph rebuild) and shared with the picker's C. Its weight is the
  shield over `choke_cap` (1000 with no cap), at most 1. The enemy line caller weighs no shield, and cuts no budget, at
  a choke a ground defence holds (finished, being built or queued: within `defended_radius`, or with the gap in range and
  a clear line), nor for 60 s after an order there: for every constructor if a turret was placed, for the one that asked
  if it found nothing. A creep lane that can't step toward the shielded exit steps toward the nearest one, and one that
  can't step from a mex steps from a turret. The step without either key keeps its own waits, failures and rests, so a
  shielded or mex step that is refused, dropped or too dear never stops it; turrets lost in the outer region rest both. Off with `choke_shield` 0.

- **The turret picker values an enemy line choke by the chokes of our line it shields (behaviour.json
  `turret.choke_shield`, new; shipped 0.5, default 0 = off).** C gave every enemy line choke the same flat
  `choke_enemy`. An enemy line choke now also adds `choke_shield` x the C of the current line chokes behind it (those
  onto the same stretch of ground between the lines), split among that stretch's enemy line chokes by the traffic
  across each (a pass under artillery keeps its part, so it isn't moved onto the others). The shield has its own
  `choke_cap`, so a choke already at the cap still ranks by what it shields; our economy in it isn't counted again in A.
  `choke_overlay set choke_shield` changes it live; DLOG `TURRET choke_shield` lines list the shields once a minute.

- **The creep can step out from a mex as well as a turret (behaviour.json `turret.creep_mex`, new; shipped true,
  default false).** A creep step started from our finished ground turret nearest the lane's target. With
  `creep_mex` our finished mexes are anchors too: the nearest of either (in the lane's two regions first) is the
  anchor, and a mex steps `creep_step` x the longest land range of the `turret.light` defs available. With porc and
  preventive towers off the creep no longer waits for a first turret from another caller. The minute `CREEP` line
  counts the anchors (turrets, mexes) and the lanes whose step uses neither key (plain).

- **Scouts and raid groups flee sooner, and never past a known turret.** Every scout, raid and raid defence group now
  checks its danger every `quota.flee_reach` `poll_frames` (6), as only groups holding a flee_reach discount did: with
  some 30 fight tasks their own updates come a second apart, in which a Dart closing on a Glaive covers all the warning
  the Glaive's threat range gives. A run that goes into a known turret's range, or nearer to one that has us in range
  already, is ruled out (for scouts: a last resort), and a scout plans its run again twice a second (once before).
  Scouts have their own rule instead of the discount (`tasks` has no "scout" now, and `scout_ring` is gone): a scout
  flees from the mobile ground enemies too strong for it (threat x `raid_thr_mod`, as it picks its targets) that can fire at it
  within `scout_warn_sec` (new, shipped and default 1.5), coming at full speed after the turn they must make first, round
  terrain and structures, while the scout moves on as it does.
  Its run is a search of the ground around it (1000 elmos each way) that judges every step by where the enemies (but
  those whose weapon does no damage) can be by the time it gets there:
  the way itself is checked, not a straight line to a spot. It ends at least 800 elmos away, where it has the most lead,
  rather toward an undefended enemy mex (the same one as long as it is good) or a refuge, and starts at once. The lead counts a
  second for the scout's turn, slow climbs, known turrets, and enemies lost from sight in the last 3 seconds. A scout on a
  raid stint gets the same warning, whatever its raid group can take, and goes back to scouting. The escapes'
  lead now counts a commander's fitted weapons, a jumper's jump and an enemy standing higher, as the discount does.
  A scout that sees a turret for the first time in its way stops until the turret is on the threat map (a quarter of a
  second) and plans round it; one that is fleeing plans its run again without stopping.

- **Scouts keep out of cluster attacks off our ground (behaviour.json `quota.cluster` `scouts_home`, new, shipped
  true, missing = false).** A scout joins a cluster only in the base, a region of ours, or a contested one with our
  buildings in it, and goes back to scouting when it leaves it. Raiders that scout too (Glaives) aren't affected.

- **Aircraft get their own attack task, the gunship task (new).** Every aircraft that used to join an attack group (Harpy,
  Nimbus, and Revenant or Krow while no heavy is hunted) now joins a gunship group: a copy of the attack task, to be tuned
  on its own. It plays as before: gunship groups merge with and reinforce each other, still join set pieces and still
  lend cover. behaviour.json `quota.thr_mod.distance` takes a `gunship` curve (missing: the attack curve).
- **Gunship groups stop changing firing position every 2 s.** Each new position was a move order first, which turned the
  gunship's nose off a moving target. Now, once in weapon range and safe where it is, a gunship gets one direct attack
  order and keeps it until the target changes or gets 1.25x its range away, or it stands in danger, stalls or is ordered
  to move. Krows (melee) keep their close spots.

- **More constructors on maps with a lot of ground per player (economy.json `buildpower`, shipped
  [[72, 1.3], [96, 1.6]], was 1.3).** The build power wanted per metal income can be a [[map player density, ratio], ...]
  curve (density as `density_curve` in response.json reads it), linear between points and flat beyond the ends; a plain
  number still works. Logged as `DENSITY: economy.buildpower`, and the ratio in use is in the `BUILDERS` line. The easy
  and previous configs keep 1.25. At 1.6 on Comet Catcher Redux 1v1 against ZKGBAI: 28 mexes at minute 15 (20 at 1.3), a
  third more total value, 14 wins of 40 (7 of 31). A curve that rises from density 6 cost army on the usual 1v1 maps
  (density 32 to 72), so they keep 1.3.

- **A fleeing scout makes a real run away, and a scout never stands still unless it fires.** It runs to a clear spot at
  least 500 elmos off (250 before) that no armed ground enemy in sight can have in range before the scout gets there,
  on the side of its refuge when there is such a spot, and keeps to that run while its end stays good. It used to hop to
  the nearest clear spot, pick another every second, and could run past its chaser toward a refuge behind it. At the end
  of its run it scouts on at once (up to 2 s of waiting before), and with nowhere safe to scout it circles between safe
  spots nearby instead of stopping.

- **Scouts and raid groups flee to the next raid (behaviour.json `quota.flee_to_mex`, new, shipped true, default false).**
  The first choice of a flee is the nearest known enemy mex at least 500 elmos away with no threat on it, that no enemy
  in sight can cover before we get there. A raid group keeps to that mex while it stays good. With none, they run to a
  friendly group, turret or haven as before; a raid group already beside its refuge stays there. Raid defence groups
  keep their own refuges.

- **Fast units get enough waypoints.** A move order holds 3 s of travel (4 waypoints for a Dart, 3 for a Glaive), at least 2
  as before: orders go out every 1 to 2 s, so a fast unit could run out.

- **Raid groups go for mexes first (behaviour.json `staticmex` has the `raid_target` attribute).** The nearest
  constructor, commander, wind, radar or, now, mex in sight wins over the most dangerous enemy there. A mex has no weapon,
  so it came last. Raid defence groups don't: they prefer mobile targets and whoever attacked us, not buildings. On Comet
  Catcher Redux 1v1 our raiders and scouts killed 6.5 mexes by minute 10 and ZKGBAI's 13.4.

- **Smaller first raid groups on maps with a lot of ground per player (behaviour.json `quota.raid`, first number shipped
  [[50, 5.0], [96, 2.5]], was 5.0).** The power raiders gather at base before they leave, while we have no raid group, can
  be a [[map player density, power], ...] curve, as `buildpower`; a plain number still works. Raiders are also counted for
  `raider_per_mex` by the mexes a group of this power can reach. Logged as `DENSITY: quota.raid[0]`.

- **Planned turrets wait on maps with a lot of ground per player, and the turrets-to-army brake starts sooner
  (build_chain.json `porcupine.budget`).** `since` is now a number or a [[map player density, seconds], ...] curve, as
  `buildpower` (a curve was over map size before), shipped [[70, 0], [96, 480]], was 0. The turret account fills meanwhile
  and towers near an enemy don't wait. `army_since` is 300, was 400, on every map. Logged as
  `DENSITY: porcupine.budget.since`.

- **Half the preventive towers on maps with a lot of ground per player (build_chain.json `porcupine.prevent_density`,
  shipped [[70, 1.0], [96, 0.5]], was off).** They are free of the turret account, so `budget.since` doesn't hold them:
  about 600 metal of them were ordered before 5:00 in a Comet Catcher Redux 1v1, over half of our early turret metal.

- **One more factory for the same income (economy.json `factory_income` 50, was 40).** The minimum is now 1 + floor(metal income /
  50), was floor(metal income / 40): the second factory comes at 50 metal income (80 before), the third at 100 (120).
  It reads our own income, no longer times ecoFactor, so allies don't bring factories forward.

- **A shortage of energy no longer brings the first fusion forward.** Short of energy, the AI counted full metal income
  not only for how many energy jobs it may queue but also for whether a generator is quick to build, so it ordered a
  fusion from 40 metal income (63 at minute 5 when energy was fine), and no solar or wind until it was done. The build
  time test now keeps the time-scaled income: a shortage needs twice the income a fusion needs otherwise.

- **Winds no longer block solars.** On land a wind may only stand near our base (`energy.base_only`), but it's tried before
  a solar, so a constructor farther out, or with no gap in the grid close by, was given no energy job at all, even in a
  shortage. A wind with no site is now passed over for a solar. And a constructor with no place for a solar where
  it stands (e.g. under threat) no longer gets a fusion that is still slow to build, while solars have room.

- **At least 30 solars allowed on land maps (economy.json `energy.land.energysolar` [30, 40], was [20, 40]).** The limit is
  picked at random in that range each game.

- **More builders on a fusion or singularity while energy is short (economy.json `builder_jobs.big_energy` 4, new, missing
  = 1 = off).** Such a job ranks as HIGH and as if it stood that many times nearer, so builders between jobs go there
  first. Our first fusion took about 58 s on Comet Catcher Redux 1v1, and no other energy is planned meanwhile.

- **`raid_defence.min_share` can follow map player density (behaviour.json, shipped a plain 0.2 as before).** It takes a
  [[map player density, share], ...] curve, as `buildpower`. Above `max_share` the pickets win: the reserve never goes
  below them. Logged as `DENSITY: raid_defence.min_share`. A share of 0.5 on Comet Catcher Redux 1v1 was no better: 9 wins
  of 40 against ZKGBAI, 7 of 31 at 0.2.

- **More constructors in the opening on maps with a lot of ground per player (economy.json
  `buildpower_spots.per_builder`, shipped [[64, 7], [96, 3]], was 7).** A factory makes one next while safe open mex spots
  outnumber that many times our builders; now a number or a [[map player density, spots], ...] curve, as `buildpower`.
  Logged as `DENSITY: economy.buildpower_spots.per_builder`. At 2 or 3 on the usual 1v1 maps (density 32 to 72) we had 60
  to 110 metal less army at minute 2, and ZKGBAI made 300 to 400 more metal by minute 6. At 2, with `enemy_sec` 15, on
  Comet Catcher Redux 1v1 against ZKGBAI: 15.7 mexes claimed by minute 5 (13.4 before) and 13% more total value, no
  change in wins (7 of 31 against 14 of 57).

- **Ground counts as safe again 15 s after the last enemy was seen, was 30 (behaviour.json `guard.summon.enemy_sec`).**
  It decides which free mex spots ask for more constructors (`buildpower_spots`), when a builder calls an escort and
  whether it holds its jump for an escape.

- **Porc mode can stay off on crowded maps, and the preventive tower chance can follow map player density
  (build_chain.json `porcupine.porc_mode_min_density`, new, shipped 13, default 0 = never; `porcupine.prevent_density`,
  new, shipped missing = x1).** Porc mode is off from the start when the map player density (as `density_curve` in
  response.json reads it) is under `porc_mode_min_density`. `prevent_density` is a [[density, mult], ...] curve that
  multiplies the preventive roll's chance, stacking with `prevent_map`. Both are in the `PREVENT config` line.

- **Builders help an ally's big static at HIGH priority, and at any range for a type with the attribute
  `big_assist_any` (behaviour.json, new; no type has it shipped).** An ally's nanoframe of a `builder_jobs.big_assist`
  static (1000 metal or more) within `big_assist_ally` of our base got a NORMAL repair job for our builders. It is
  HIGH now, and raised to HIGH if it was lower; NORMAL while a frame of ours of its type is up too, so two allies'
  builders don't cross over to each other's frame. A type with `big_assist_any` counts at any range, even with
  `big_assist_ally` 0: no second one of ours is started while an ally builds one anywhere, and our builders go to help.

- **Raid defence and the solo hunt can stay off on crowded maps (`raid_defence.min_density`,
  `solo_hunt.min_density`, new; shipped 13, default 0 = never).** Each is off from the start when the map player density, as
  `density_curve` in response.json reads it (the map's area per player of the ally team: width/64 x height/64 x 0.5 /
  allies; 48 on Red Comet 1v1), is under its `min_density`. Logged as `RAIDDEF off` and `SOLO_HUNT: off`.

- **An anchored riot stays at a site a raid is about to reach (`raid_defence.riot_stay_sec`, new; shipped 30, default
  0 = off).** A riot judged its own site without itself every second and moved to any site of a better tier (riotless
  with a bare constructor, short, riotless and uncovered), held only by a tracked raid making for its own site within
  `horizon_sec`. The called commander counts as a riot at its site from the call on, and a site with no raid coming
  counts as short against Bmax: a commander called from a frontline site to a factory a raid was closing on made the
  factory look held and the frontline riotless, so the factory's riot could swap places with the commander.
  Now it also stays while its own site is short without it and the called commander (a call counts the riots in) and
  a raid reaches that site within `riot_stay_sec`, unless a raid reaches the better site sooner. Riots still don't go
  after raids. The `RAIDDEF anchor` line gives the earliest raid's time at both sites.

- **Riots judge every site against one yardstick (`raid_defence.riot_bmax`, new; shipped true, default false).** A site
  counted as short against the biggest raid reaching it within `horizon_sec`, or against Bmax (the biggest raid the
  enemy could send) when none did. A site turned from short to held and back as a small raid came into the horizon or
  left it, so about 1 riot move in 5 went back within 60 s to the site it had left. With `riot_bmax` a site is short
  against the bigger of the two. In 30 games against raidrush on Red Comet, with `riot_stay_sec` 30: bounces 20 to 6
  (of 119 and 123 moves), income +5.5 ± 2.3, mexes at 6 min +1.8 ± 0.9, metal lost to raiders -311 ± 183,
  factories lost -0.3 ± 0.2.

- **The AA turret picker guards units too (`aa_turret.mobile_value`, new; shipped 1.0, default 0).** A, a spot's
  worth, counted only the ally team's buildings within the turret's protect range. It now also counts every mobile
  unit of the ally team there (army, constructors, commanders, aircraft; one in a factory at its build progress), at
  cost x `aa_value` x `mobile_value`, with the same overlap for AA already covering them. Mobiles move, so a turret
  may guard where they stood, such as a rally point or the front.

- **The turret picker's callers reach further (shipped).** Near enemy: `turret.enemy_reach` 800 to 1000. Short
  choke: `turret.short_choke_reach` 750 to 2000, so a constructor up to 2000 elmos from a short choke of our line
  orders a turret at its gap (it is checked before enemy line and artillery, so it now wins more often). Enemy
  line: `turret.enemy_line_reach` 750 to 2000. Artillery: `turret.artillery_reach` 750 to 2000.

- **`turret.enemy_line_budget` also sets the charge.** An enemy-line order (by either choke caller) needed only this x
  the dearest def's cost in the turret account but was charged the turret's full cost, so it could take the account
  below zero. It is now charged this x the cost of the turret it builds (0.34 shipped); a refund (the job called off
  before it starts) and `porcupine.budget.loss_refund` pay back that reduced charge.

- **Porc mode can be turned off (`porcupine.porc_mode`, new in build_chain.json; shipped false, default true).**
  Porc mode gave a cluster the whole `porcupine.land`/`water` list as a chain of towers when its mex spot was richer
  than average or 2+ neighbouring clusters were threatened. With it off, every cluster gets only its preventive roll
  (`porcupine.prevent` and its curves); the turret picker, base timetable, hubs and the rest are unchanged.

- **The turret picker, the creep and cornered builders no longer wait out metal stalls.** A constructor used to skip every picker
  caller (after flee, near enemy, short choke, enemy line, artillery) and every creep step while metal was stalling.
  An economy that spends its income stalls nearly all game, so they seldom ran. Now only the turret account
  (`porcupine.budget`, `turret.enemy_line_budget`, `turret.creep_budget`) and the callers' other gates hold them back.
  A cornered builder (`MakeCommDefence`) also starts its tower during a stall now (a commander: while metal is
  empty), and keeps building it rather than dropping it when a stall begins.

- **Converge also borrows raider guards (`quota.raid_defence.converge_guards`, new; shipped true, default false).**
  A converge took only the pickets of other posts. It now also takes the free raider guards, the same ones tier 2
  recruiting may take while a raid is on: a guard of the roles, not scouting, not busy with an enemy near its
  constructor, and whose constructor no raid is near. As with pickets, a guard counts toward the converge only if it
  gets to the site in time (the raid's arrival plus `dwell_share` of its time on target). A guard taken leaves its
  guard slot and stays in raid defence as a picket once the converge ends, as a recruited guard does. Recruiting and
  converge now share one guard check (`IsFreeGuard`) and one take function (`TakeFrom`).

- **Attack groups keep their line instead of bunching on one point or arriving in a column.**
  - **Waiting near the enemy:** with an enemy in sight the line still waits for units behind, but walks on at half
    its top speed at least (`formation.sight_pace`, new, 0.5). Before, it didn't wait at all, so units of the line's
    own speed could never catch up, and every walk-in kept whatever shape it started in. Running away, or with a unit
    in danger, it still doesn't wait.
  - **Forming up:** a line switching on (after a fight or a hold, or whenever it was off; not running away) stands
    while its units walk to their slots, sideways too, for up to 5 s (`formation.form_sec`, new; 0 = off), or until
    75% of them stand in their slots (`formation.form_share`, new). The block is centred on the median of where its
    units stand along the path, so a column forms about its middle, wherever the leader is in it. Not in a set piece
    once its go sent the groups in together: a line standing up to 5 s there would land after the groups without one.
  - **Rows across roles:** each row is filled across roles in `row_order`, not one role per row. A new role still
    starts a row where the row it closes is over half full and that adds a row at most, so artillery and support
    stay behind where it's cheap. A mixed group (3 Rockos, 2 Knights, 2 Warriors, 1 Hammer) was 3 wide and 4 deep,
    about 180 by 370 elmos. Where 8 fit across, it now walks 5 wide (Rockos and Knights) with 3 behind.
  - **No fallback onto the path:** where fewer than 2 columns fit, the line walks as one column of slots, each unit
    1 gap behind the next. Before, it switched off: every unit followed the path to its last point, and if the
    leader got there first, the line stayed off until a new path. Splash spacing now adds rows rather than switching
    the line off. Threat under a tenth of the group's strength no longer narrows the line.
  - **Stepping away keeps the shape:** a holding group that is hit, and the other group moves to one spot, move each
    unit by the leader's move (its offset kept, up to 300 elmos), not every unit to the one spot. A unit whose own
    spot has more threat than the one spot (still in the attacker's reach) goes to the one spot as before.
  - **Stragglers cap the speed:** a straggler within the regroup distance still caps the line's speed, so a slow
    type that falls out of its slots isn't left behind for good.
- **A picket moves to the post a raid makes for at a 1-picket gap.** The picket rebalance moved a picket only when
  the giving post held 2 more than the taker (after each post's share), so a post with 1 picket never gave it to a
  bare post next door that a raid was heading for; concentration rarely tilted the shares enough, since a raid's
  threat counts at every post it reaches within 1.5 x horizon_sec. Now 1 apart is enough when a tracked raid (not a
  rush) makes for the taker (converge's guess of its target, within horizon_sec), reaches it 2 s (FOLLOW_SEC) before
  the giver, so a raid wavering between two posts moves nothing, and the picket gets there by converge's deadline
  (the raid's arrival plus dwell_share of its time on target). A target never gives, and once the raid is gone the
  2-apart rule holds the picket where it is.

- **Faster scout flee.** A scout's flee looks at about 190 points on rings around it. A point off the scout's
  terrain area was moved to the area's nearest sector by a search over all of the area's sectors (36 us a point),
  most of the flee's cost (0.75 ms a call, about 10% of the AI's time against raidrush). Such a point is now dropped (a
  neighbouring point stands in): 0.15 ms a call. The scout's exploring uses the same rings.

- **Scouts and raid groups flee towards a stronger friend.** A fleeing raid group ran for the closest haven (a
  caretaker by a factory), else our base; a scout ran to whichever spot out of the threat was cheapest to reach,
  wherever that led, so a chased scout was herded along the threat's edge, into enemy ground or a corner. Both now
  run for a refuge: the nearest of our raid groups, raid defence groups and attack groups (not escaping) and finished
  land turrets whose strength beats the threat where the fleeing unit stands, if nearer than the closest haven, else
  that haven, else our base (`CMilitaryManager::GetFleeRefuge`; so a picket near home still runs home, not to a group
  at the front). A scout takes only flee spots on the map (a ring spot off it was clamped to the
  edge) and no farther from the refuge than it is, else any clear spot. A raid group keeps running 1.5 s after the
  danger was last read (was 2 s, `CRaidTask::FLEE_HOLD_FRAMES`).

- **A raid group passes on a held target for 5 s, not 10.** A target with no safe firing spot in reach, or one the
  group fled from, was skipped by its picks for 10 s (`CRaidTask::HELD_SEC`).

- **Scouts look over the enemy's side first (`quota.scout_spot.enemy_zone`, 1; 0 = off).** Our scouts spent the
  opening mid-map: by minute 4 against raidrush we had seen under 3 of the enemy's 5 to 6 mexes. While a metal spot
  in the enemy's zone has never been in our LOS, scout spot picks consider only those spots; once all have been seen
  (or none of them passes the usual danger and claim checks) the pick works as before. In the zone: no farther from
  the enemy's start than `enemy_zone` x the distance from ours (1: the enemy's half). The enemy's start is its first
  factory we see, else our start mirrored through the map centre. Flee and the rest of the scout task are unchanged.
  `quota.raider_spot.enemy_zone` (1) does the same for raid groups with nothing to hunt: they roam only among those
  spots until all have been seen (contested clusters still come first).

- **Converges count the raid's time on target (`dwell_share`, 0.5).** A converge's lenders had to reach the site
  before the raid did, so against a raid stronger than the nearby pickets no converge could start. Raiders stop to
  shoot, so a lender now counts if it gets there within this share of the raid's time to kill all of the site's
  statics (their full health over the raid members' DPS). 0: before the raid, as before.

- **Pickets rotate along the posts, and rebalance faster (`rebalance_share`, 0.51).** The rebalance moved at most
  one picket a second; it now moves up to this share of the posts' pickets a second (rounded down, at least one; 0:
  none). The
  free units and rebalanced pickets are dealt as before; then the calm pickets standing at quiet posts (no raid due
  within `horizon_sec`) join those moves, and two units trade destinations while that cuts the sum of their squared
  arrival times and no raided post gets its unit later. A gap is filled by its neighbour's picket, that one's by the
  next, so no unit crosses the base. Debug log `RAIDDEF rotate`.

- **Converges aim for 1.5x the raid (`cof_ideal`) and follow it.** A converge takes pickets till its site holds
  `cof_ideal` of the raid (or none is left in time), and still goes in when it can reach `cof_attack`. A site that
  already holds `cof_ideal` gets none (was `cof_fight`). The detachment heads for the post of the attractive site its
  raid reaches soonest, switching once another is 2 s sooner (it kept the first site's post), and keeps the lead and
  interpose blend toward the raid. When a converge ends, its groups get a plain order, so their own escape is back
  at once (they kept the fight order till dealt to a post). The minute line counts the converges sent and the posts
  they took every picket from that the same second's deal left without one.

- **A lost raid closes in on the nearest sites only (`lost_share`, 0.51).** A raid out of sight had its time out of
  sight taken off its time to every site, so after a few seconds every post looked raided. Now only the nearest
  share of the sites (rounded up, at least one) are.

- **Defence groups merge more.** A defence group checks merges every 4 updates, waiting or moving (it was every 32
  while moving), and wherever it stands: within 600 elmos of the other group's leader when both are calm (no target,
  not fleeing, not committed), else on our ground with no threat on the line (it needed our ground where it stood),
  so a group in a fight or running from one isn't merged into the other's state. A picket sent to a post that is
  within 300 elmos of a calm group of that post joins it at once, unless that group's leader is itself leaving.

- **Pickets and converges fight back against enemies that outrange them.** "In contact" (`CRaidTask::IsInContact`)
  was within the leader's range + 100, so a skirmisher shooting a defence group from its own longer range was never
  its target and the group stood under fire. It is now within the longer of the leader's range and the enemy's
  ground range (land or water) + 100, the enemy's counted at most to the leader's sight (so artillery far off doesn't
  pull a picket from its post). The target pick's odds still apply; a group that can't take it falls to its escape
  check. A raid group may also now attack a raid defence's tracked raider that outranges it. The AWAY raider rule
  uses the same reach (`CRaidTask::GetContactReach`), each unit's own.

- **Raid defence: fewer factory turrets (`fortify_share`, 0.67).** A factory gets its raid turret when its shortfall
  is at least one raider; the shortfall now counts this share of the enemy force there (was all of it), less what
  holds it in time (turret cover, anchored riots, the called commander and pickets). The commander's call still uses
  the whole force. 1: as before.

- **Constructors are defended where they stand, and bare ones get pickets first.** A constructor's site is where it
  is, following it as it walks (it was its job's spot), still worth its cost plus its job's. It joins another site
  only within `builder_join_dist` (350; it was 600, which energy keeps). Sites are made again every second (was 2 s).
  A post where a constructor stands out of turret cover with no riot and no picket there gets the next free picket
  first, and is the rebalance's target (still only while 2 apart).

- **Fortify stops at 4 turrets around a factory (`fortify_max`, 4).** No new fortify job while that many turrets of
  ours or our allies' (finished, any that hits land, the base planner's too) stand within the turret's range of the
  factory; 0: no fortify.

- **A raided factory's turrets spread around it and always cover it.** Each fortify turret goes on the factory's side
  with the least turret cover a turret's range out (of the 8 compass points; the nearest the raid among equals), on
  the nearest open site from there that still covers the whole factory (by the turret's longest range, so a torpedo
  turret by a water factory too), even under the raid's threat. The job sits at that site, so the constructors pulled
  to it are timed to the real walk. Before, every one went toward the raid,
  and the site search, which skips ground under threat, could push it far off, leaving the factory partly uncovered.

- **Pickets concentrate on the raided posts (`concentration`, 0.5).** That share of the pickets goes to the posts by
  the threat reaching each (the raids T counts, each at every post it reaches within 1.5x `horizon_sec`, so a raid
  between two posts loads both and its moves don't flip the shares), the rest spread evenly over the posts as before.
  With no raid on they spread evenly; 0 (or missing) keeps the even spread; near 1 the posts no raid reaches go bare.

- **Raid defence groups fighting together count each other.** Within 300 elmos of its leader a defence group judges
  a fight (its target picks, fight hold and escape) with its partners: the defence groups, not fleeing, that defend
  the same site (a post's pickets and a converge on it) or are sent against the same raid, each counting fully within
  300 elmos of its leader and fading out at 750, and the site's anchored riots and called commander within 600 elmos.
  Before, pickets from different posts on one raid each judged it alone, and a picket ignored the riot and commander
  beside it. A converge's count at the raided post now has that post's own pickets too. Debug log `RAIDDEF share`
  when a group's shared fight starts.

- **Raid defence groups merge only when their leaders are within `merge_dist` (1000 elmos, as before).** 400 was
  tried, so that units far off don't count in a fight they haven't reached, but more raids got through: in six-minute
  games against raidrush a factory was lost in 19% of 198 games at 400 against 7% of 99 at 1000. Instead a member
  counts in its group's strength (its fights, and the plan's count) only within `merge_count_dist` (500) of its
  leader.

- **Bolder riots in raid defence (off by default).** `riot_melee`: an anchored riot closes in on its target as a
  melee unit does (close spots, no kiting). `riot_ignore_raiders`: it reads the enemy raiders (not a rush) as no
  threat where it picks targets and firing spots. Riots only; skirmishers and other solo hunters are unchanged.

- **No anchored riot parks beside a riot guarding a constructor.** Raid defence's site picks for its riots now count
  a riot on a constructor's guard slot as a riot at the site nearest it (within `anchor_leash`), as they count the
  anchored ones.

- **An anchored riot doesn't leave a site a raid is coming to.** It used to move to a better tier (a riotless
  constructor out of turret cover, or a short site with no riot and no turrets) even from a factory under attack:
  the tiers ignore how big the raid is. Now it stays while a tracked raid makes for its own site: it reaches it
  within `horizon_sec`, and no later than the attractive site it reaches soonest (converge's guess of its target).

- **Rebalancing doesn't take a picket from a post a raid is making for.** One picket moves from the post with the
  most to the post with the fewest while they are 2 apart; now from the post with the most that no raid makes for
  (as for riots above).

- **`picket_shortfall` (off by default): pickets go where defence is short.** The posts are filled, and rebalanced,
  by what they hold steadily by power (turrets, riots wherever they stand, guards within `anchor_leash`, pickets)
  instead of by head count, so a post with turrets or a riot gets fewer pickets than a bare one. The called
  commander, and whether a riot is in time, are left out: they change from second to second and would move pickets
  back and forth. The fewest are counted in whole pickets (our raiders' mean power), so among posts within one picket
  of each other the soonest raided still gets the next one. Debug log `RAIDDEF rebalance` for each picket moved.

- **Raid defence: converge only; the central reserve is gone.** The defence units are always pickets at the posts.
  A tracked raid that beats the pickets, cover, riots and commander at the site it reaches soonest (under
  `cof_fight`) gets pickets from the other posts (not a post some raid reaches first), those that get there before
  the raid first, till the site holds `cof_attack`, unless all of them still wouldn't make it hold `cof_fight`. They
  go to the site's post and fight the raid as a detachment, then return to the posts once the raid is gone,
  untracked, left to the strongpoints or no longer beaten. Debug log `RAIDDEF converge`. The central reserve (one main
  body that screened, attacked, withdrew to fire sacks and split off detachments) never ran with converge on and
  tested within noise of it, so its code, about 600 lines, is removed. Retired keys, ignored if a config still has
  them: `converge` (always on now), `disperse_sec`, `screen_margin_sec`, `screen_value_power`, `cof_withdraw`; the
  debug logs `RAIDDEF posture`, `drop`, `hold` and `pair` are gone.

- **Converge doesn't flip-flop: `converge_cooldown_sec` (5).** A raid whose converge ended gets no new one for this
  long. A converge's keep test counts only its own units, so a top-up sized to what the site lacked often ended in a
  second or two and started again: about a quarter of converges restarted within 5 s of ending. With the cooldown none
  do. Making converges last longer instead (keeping them on the site's whole strength, or sending only full-strength
  ones) lost about a mex a game in each of four versions tested. New key: `converge_cooldown_sec` (0: off).

- **Each post gets the free picket nearest it.** The free units (new recruits, units back from a converge, a dropped
  post's) still go a unit at a time to the post with the fewest, the soonest raided first, but each time it is the
  free unit that gets there soonest, not the next in the list. The posts no raid is due at within `horizon_sec` then
  swap those units among themselves while a swap cuts their total travel: units no longer cross the base to swap posts.

- **Raid defence code tidied; the switches that tested no better are gone.** `interdict`, `attack_keep_sec` and
  `relocate` (the arrival check and chain moves) were each within noise or worse over 38 to 76 six-minute games, so
  their code is removed; the keys are ignored if a config still has them.

- **The shipped configs are the production ones.** `behaviour.json`, `build_chain.json`, `commander.json`,
  `economy.json`, `factory.json` and `response.json` now carry Tully's production values (`block_map.json` was
  already the same). Keys the production files leave out take their code defaults, as in production: the
  `missileskirm`, `transport`, `cloaked_raider` and `bomber` responses, the land factories' `air` tiers and two
  `water` tiers of factoryhover, `porcupine.superweapon.energy_first`, commander `hide.latch`, and economy
  `link_stuck_sec`, `overflow`, `mex_rebuild` and `builder_jobs.big_assist_ally`.

- **Raid defence groups wait for a far raid at its interpose spot instead of chasing it.**
  - A defence group heads for where it meets its plan's raid (the lead curve) while our travel time to it is at most
    `interpose_near_sec` (6 s). Farther out it heads more and more for the plan's goal instead (the interpose spot, or
    our static nearest the raid), all of the way from `interpose_far_sec` (12 s) on, smoothly between.
  - Other enemies (those in contact, a protect ward's) keep the plain lead; anchored riots are unchanged (already held
    within `riot_leash` of their spot). `interpose_far_sec` <= `interpose_near_sec`: off.
  - Over 79 six-minute games each against ZKGBAI's raid rush at `margin` 0.5 (with it | without): metal lost to
    raiders 600 | 611, mexes lost 4.4 | 4.7, constructors lost 0.9 | 1.0, mexes at 6 min 5.6 | 5.4, enemy mexes
    destroyed 1.4 | 1.1, counterattack kills off our ground 242 m | 213 m; army at 6 min 2522 | 2578. Each gap is
    about one standard error or less, but all but the army row point the same way.
  - New keys: `interpose_near_sec`, `interpose_far_sec`.

- **Raid defence logs how well the main body is placed.**
  - Debug logs: `RAIDDEF late` (a raid's first hit on our assets, and how far off the main body and our nearest group
    were), `hold` (why the screening main body doesn't attack a raid hitting us), and `pair` with the state line
    (what a two-spot split would gain, each half holding `cof_fight`).
  - Tried and not kept, over 80 to 160 six-minute games: a goal-aware screen (a raid's heading as its target,
    weighting the sites it heads for) and a screen safety rule of `cof_fight` alone with `interdict_sec`. A raid's
    heading foretold its target worse than its soonest site did (64% against 74%, 6 s ahead), and neither change
    brought the main body nearer or cut losses. `margin` 1.0 cut losses a little but keeps too many raiders home
    from raiding; the default stays 0.66. No new keys.

- **Raid defence groups get between the raid and our statics first, and react faster.**
  - The lead on a moving raider fades with our travel time to it: full within `lead_full_sec` (2 s), none from
    `lead_none_sec` (6 s) on, smoothly between. A far raid's turns no longer swing our route; a near one's still do.
  - `interpose_first` (off): a defence group may attack the raid it was sent against only once its leader has reached
    its goal (within 300 elmos) since it was sent against that raid. On the way it fights only what it is in contact
    with. Off by default: in 40 games it killed about 20% fewer raiders and lost no fewer mexes.
  - `repath_dist` (100, was a fixed 200): a defence group whose goal moves this far decides and routes again at once.
  - `move_at_once` (off): while a route is planned the units walk straight to where it goes: a defence group to its
    new goal, or to the nearest raider's meet point when it routes at raiders; an anchored riot whose spot moved
    toward halfway from its site to the raid. Off by default: every version with it lost about twice the factories.
  - Anchored riots re-face sooner and are harder to bait: their spot moves after `anchor_move_dist` (100, was a fixed
    150), and they hunt only within `riot_leash` (0.5, was 1) x their range of it.
  - Riots spread out over neighbouring sites: when riots pick sites, a riot, and the called commander, counts at every
    site within `riot_spread_dist` (480) of its own, so two riots no longer stand side by side at a factory and the mex
    cluster beside it. 0 counts a riot only at its own site, and the commander at none, as before.
  - Sites close together merge: two sites within `site_merge_dist` (360) merge however few there are (not two
    factories), into the factory's or the more valuable one. Before, sites merged only past `max_sites` (12), so a
    factory and the mex cluster beside it were two sites.
  - New keys: `quota.raid_defence.lead_full_sec`, `lead_none_sec`, `interpose_first`, `move_at_once`, `repath_dist`,
    `anchor_move_dist`, `riot_leash`, `riot_spread_dist`, `site_merge_dist`.

- **An enemy Kodachi (`tankraid`) counts as a raider.** Its config role was `scout` only, so raid defence never
  tracked a Kodachi raid: in 59 games against ZKGBAI, all 45 of our losses to Kodachis came with no raid tracked. Its
  role is now `["scout", "raider"]`: ours is still a scout, the enemy's is a raider too (raid defence, the response).

- **Raid defence counts fast unknown radar blips as raiders.** A ground blip never in sight that has moved at
  `blip_speed` (88 elmos/s) or faster counts as a `blip_as` (`shieldraid`) for raid tracking and the siege
  check, until it is seen. Once counted it stays counted while it stops to shoot. ZK raiders go 90 elmos/s and up,
  constructors 87 at most. New keys: `quota.raid_defence.blip_as` ("" turns it off) and `blip_speed`. Debug log:
  `RAIDDEF blip`.

- **A lost factory is rebuilt on its own spot, so the caretakers it leaves idle get used (`REBUILD` log lines).**
  - Idle caretakers are those a destroyed factory had in reach and no other factory did. Caretakers in reach of a
    living factory never count (an air plant switched off while air isn't worth it included).
  - The lost factory's spot is kept while any of them stands idle in reach of it. The rebuild goes on that spot
    with the old facing (the constructor reclaims the wreck as it builds). If that's taken, it goes to the nearest
    site in reach of all of them, then half, then one.
  - No factory left that makes constructors: the replacement is queued at once, as before, with no waiting. It
    goes on the lost spot if that's safe when a constructor takes the job (the type lost, if it makes
    constructors), else next to the constructor.
  - Otherwise a replacement is owed for 2 minutes: the economy's switch and floor wait, and once the spot has had
    no threat for 3 s the lost type is queued there at HIGH. Unsafe for 2 minutes: given up.
  - Any new factory from the switch timer or the `factory_income` floor also goes on a lost spot that has had no
    threat for 3 s and still has idle caretakers.
  - If a rebuild is lost within 3 minutes of being queued, there's no rebuild on that spot for 3 minutes.
  - If the spot is unsafe when a constructor takes the job, the factory goes where it would have gone anyway (the
    economy's pick, the base, or next to the constructor), not to the nearest safe cell next to the enemy.

- **New `quota.raid_defence` defaults (config and code fallbacks):** `margin` 0.66, `max_share` 0.66, `min_share` 0.2,
  `cof_attack` 0.66, `cof_fight` 0.5, `cof_withdraw` 0.33, `posture_hold_sec` 2, `anchor_leash` 460, `max_sites` 12,
  `disperse_sec` 5, `siege_prevent_sec` 30, `siege_lost_sec` 30, `riot_release_sec` 45.

- **A lost mex is rebuilt by the nearest free constructor once its spot is safe (`economy.mex_rebuild`).**
  - A finished mex we lose gets its job back once its spot has had no surface threat for `safe_sec` (3), doubled for
    each earlier loss at that spot (x1, x2, x4; after 3 losses the count starts again), so a contested spot isn't fed
    constructor after constructor. The nearest constructor that walks there within `pull_sec` (20) is taken off its job
    for it, if it is idle or on a job below HIGH priority. The commander is never pulled, and a builder is pulled to a
    spot only once. A wider pull (any task but a mex, the commander too) lost more to raiders in tests: median 590 m
    over 58 games against 462 m over 40.
  - The opening's mex planner leaves these spots alone. `pull_sec` 0 turns it off, and the old 20 s check comes back.
  - `MEX_REBUILD` log lines.

- **Raid groups leave the enemies raid defence is dealing with to it.**
  - A plain raid group no longer picks or routes to a member of a raid that raid defence tracks, unless the enemy is
    in contact (within its range + 100 elmos), so it still fights back. Freed raiders head out instead of chasing
    raiders round our base.

- **Raid defence frees its riots when raids stop coming, all but one.**
  - Calm means the threat of enemy raids heading for our sites (T) has stayed under one raider's worth for 45 s, with
    no rush (a commander or riot push) on our ground and not outnumbered. Then every riot past the first joins the
    army. The ones at the sites a raid reaches last leave first; the one kept stands where raids come soonest. A riot
    with a target leaves once its fight is over.
  - A new riot still anchors at a site, and leaves too while it stays calm. A riot that has left doesn't come back
    when raids return.
  - New `quota.raid_defence` keys: `riot_release_sec` (45; 0 = never), `riot_release_raiders` (1),
    `riot_keep` (1). `RAIDDEF riot release` log lines.

- **Raid defence waits outside our mexes and constructors, between them and the front.**
  - The pickets' watch spot, the post spot, an anchored riot's spot and (with no raid tracked) the main body's screen
    spots are measured past the site's static farthest out toward the approach or raid (`GetOuterSpot`), not from the
    site's centre: a merged site or a spread mex cluster no longer leaves them standing behind its outer mexes.

- **Raid defence leads the raid: our raiders and anchored riots head where a moving raider will be, not where it is
  (`quota.raid_defence.lead_sec`, new, 4).**
  - The intercept point is the raider's spot ahead on its heading, by the time we take to get there, at most `lead_sec`
    ahead of it (`CEnemyInfo::GetInterceptPos`). Out of sight and radar: its last spot.
  - A defence group's route to a raid beyond its sight goes there (it went to the raid's spot, a chase), and a unit out
    of range of a moving target fights its way there, then attacks once in range.
  - An anchored riot out of range of a moving target fights its way there too, within its range of its spot, instead of
    to a firing spot by where the target is now.
  - The commander's home fight (`CCombatTask`) attacks once its target is in its weapon's range. The test read a
    squared distance against the range, so it led all but point-blank. Out of range it leads through the same intercept
    point, at most 3 s ahead (was 3 s or 300 elmos straight ahead).

- **Raid defence is one plan: pickets spread over our sites, or a main body that screens, attacks and withdraws by the
  correlation of forces, with riots, the commander and a factory turret as strongpoints (`quota.raid_defence`:
  `cof_attack`, `cof_fight`, `cof_withdraw`, `posture_hold_sec`, `screen_margin_sec`, `anchor_leash`, `watch_dist`,
  `riot_cut`, `horizon_sec`, `strongpoint_build_sec`, `max_sites`, `disperse_sec`, new; `post_min`, `react_sec`,
  `siege_comm_dist`, `siege_offset`, `siege_build_sec`, `tripwire_scouts`, retired; `quota.solo_hunt.choke_dist`, `choke_spread`, retired).**
  - One number decides: COF at a spot, our strength that can be there plus the turrets and strongpoints there, over
    the force balance's enemy force there. `cof_attack` (1.1) attacks, `cof_fight` (0.85) holds, under `cof_withdraw`
    (0.67) withdraws. A move toward the enemy waits `posture_hold_sec` (3), but an attack from the screen and a move
    toward safety are at once.
  - Sites (factories, mex clusters, energy, and our ground constructors at their jobs, each constructor worth its full
    cost plus its job, so one building a mex is defended like one; at most `max_sites` (6), past that the two nearest
    merge, so the sites stay spread over our ground and an outlying expansion keeps its own) each keep a threat-aware
    travel map, read both ways: our time to a site, and a raid's (at its fastest member's speed, less the time it has
    been out of sight). Each map is a path search over the whole map, redone every 3 s (was 5), so more sites cost
    more. The sites are made again every 2 s (was 10), so a new mex or a constructor's new job is defended within 2 s,
    and the turret cover every second (was 5). A raid
    that reaches a site within `horizon_sec` (15) is tracked (kept till 1.5x that) and counts in T, and so is one
    hitting our mexes, constructors or factories, a far mex merged into another site too; one out of sight longer than
    `horizon_sec` is forgotten.
  - Our strength counts at a site only when it interposes in time: at the site's post spot, between the site and its
    earliest raid (`anchor_leash` out or half the way), before that raid gets there. Ours: to the site by its map,
    then out to the spot (0 when already at the spot). The raid's: its time to the site less the spot's hop at its
    speed. A unit behind the site, which used to count once within 1.5x `anchor_leash` of it, now counts only if it
    can step in front of the raid. This holds for the riots (also at their own spot), the called commander, the
    pickets and the main body;
    constructors for a factory turret still count by the site.
  - While no raid needs more, the defence units are pickets: spread a unit at a time over the attractive sites, the
    fewest first, the soonest raided next, each its site's tripwire while no raid in sight (or radar, or lost under 5 s) reaches
    the site within `horizon_sec`: it watches `watch_dist` (460; 0: off) out from the site toward its soonest approach, a choke
    of our current line (at most at it), and backs into position once one does (till none is within 1.5x `horizon_sec`):
    the site's post spot, between the site and the raid or choke that reaches it soonest. It may attack that raid once
    it is tracked and keeps its own escape. This does the job the tripwire scouts did, so they are gone
    (`tripwire_scouts` retired): new scouts go on scouting. A tracked raid (a rush aside) needs the main body when, at the site it reaches soonest, its pickets
    (those interposed in time, below; while one main body, the whole units it would get if they spread now, but no
    more than the main body has there in time, so it doesn't spread out only to gather again at once) plus that
    site's turrets, riots and commander fall under `cof_fight` against it. Then every unit joins one main body at once,
    and they spread out again once no raid has needed it for `disperse_sec` (15; below 0: one main body always) and the
    main body is screening with no detachment out. With no raid on, the reserve is held near its floor, `min_share` of
    our raiders, so `min_share` sets how many stand picket, rounded up to whole raiders (one while we have any).
    `riot_cut` (0.5) of the plain power (not x their `raid_thr_mod`) of the anchored riots comes off the reserve's
    target, never below that floor, so riots free some raiders for raiding but not all they could.
  - Otherwise the defence groups are one main body. It withdraws to the best fire sack it reaches first and holds it
    till overrun. It attacks a raid in reach that it beats: one engaged at a strongpoint or hitting our assets first
    (both at `cof_fight`: a raid shooting a mex is fixed on it), else the one in the open that reaches an attractive
    site soonest. It keeps after its raid out to 1.5x `horizon_sec` (an attack isn't dropped at the edge) and out of
    sight too, till the raid is forgotten or another one in sight hits our assets. It heads for the post spot of the
    site the raid reaches soonest when it gets there first, between the raid and our statics; else for our static
    nearest the raid, the one it hits next, to meet it there: a raid that kills a mex and moves on is met at the next
    one, not chased from mex to mex. A raid the strongpoints there beat on their own (turrets, riots, the called
    commander) is left to them while it isn't hitting our assets, so nobody crowds the commander. Else it screens from
    the spot that leaves the least value late, out of every raid's range plus `screen_margin_sec` (2) of its travel, or
    where it holds `cof_fight` with the strongpoints there. With
    no raid tracked it screens against phantoms at our current line's chokes. Other raids in sight and in reach get
    detachments, which meet and keep after their raids the same way.
    Groups keep their own routes, target picks, firing spots and flee; the plan sets the goal, the raid they may attack
    and whether the fight is the plan's, and judges them with the strength it counts there.
  - Solo hunters spread over the sites: each goes first to a site with no riot where a constructor of ours works out
    of turret cover, then to one its turrets, riots and the called commander don't hold against the biggest raid, then to one with no
    turret cover, then the one with the fewest riots, then the one nearest the front (the soonest a raid, or a phantom
    at our line's chokes, gets there). One moves when another site is a better tier than its own (a constructor moved
    out of turret cover elsewhere, or a turret went up there) or, both short, its own has 2 riots more, and otherwise
    holds its site whatever the odds: it doesn't follow the raids from site to site. The constructor and no-cover tiers count only for
    a site with no riot yet, so one riot answers each and the rest spread by need and count. Each interposes rather
    than chases: it stands half its range in front of its site's static nearest the raid, between the two, shifting as
    the raid moves, waits there with no target and hunts only within its range of that spot: raid defence decides where
    they stand, and they no longer park at chokes (with raid defence off they walk round our held ground). An anchored
    riot decides each second, as a raid group does, and at once when its spot moves; it used to decide every 16th
    update of its task, 5 to 16 s, so it stood in the wrong place for that long. Guard slots win over the plan except while a raid is
    on (T > 0 or outnumbered): they may pull its pickets, main body and anchored riots, and a new riot takes a free slot
    first; while a raid is on, the plan keeps its units and tier 2 takes calm raider guards. The solo hunt doesn't end
    by `quota.solo_hunt` `mex` while raid defence is on, so the riots stay anchored as long as the plan runs; its
    `max_sec` still ends it. The commander is called to a site at least one raider short without it that it interposes at in time,
    or else reaches before the raid (the ones it interposes at first), whose spot (or, when that is over a cliff or water, the site itself) it can reach, and builds the factory's
    turret there, else stands as an anchored riot does (by its own range), between the raid and our static nearest it,
    on a short patrol from that spot (no guard order; a patrol of the spot itself looped in the engine, thousands of
    events a frame, once the commander stood there). It is released once covered without it (or no raid within 1.5x
    `horizon_sec`) for 10 s, so it stays through a raid's feints; another site that needs it takes it at once. A raided factory short of cover gets a turret facing the raid when the constructors can finish it in
    time (each for the time it has there), with constructors pulled till it builds in `strongpoint_build_sec` (10).
  - Review fixes (build 47): a detachment with no group left (dead, or committed elsewhere) rejoins instead of
    holding its raid for the strongpoints, and a rejoining detachment's groups walk to the main body's core with
    their escape on instead of taking its attack order. From one attack the main body switches to another raid at
    once (only a withdraw waits `posture_hold_sec`), not via a second of screening. With no defence group yet, the
    standing pickets' floor counts our raiders of the roles at their own strength, so D no longer drops to 0 while
    our raiders all guard. A factory turret is queued only if the constructors that will come (free ones; the
    commander only when called there) can build it before the raid. A site's `poor` test counts the called
    commander, as the code always did (the docs said otherwise).
  - A raid led by a commander or a mobile riot (a rush) is the set piece's: our commanders (even one the defence
    called) and solo hunters join it first. The main body takes it on only at a strongpoint, while no set piece is on
    it. No away set piece starts while raid defence is on.
  - A `RAIDDEF loss` line for each mex, constructor or factory lost (with no attacker known: only a finished one, not a
    frame cancelled or decayed; "no known attacker"): the killer's raid, when it was first tracked, its time then to the
    site it reached soonest against our nearest group's, how long till the main body, a detachment or its pickets
    attacked it, the plan, its goal and our nearest group against the loss, the killer's unit type and its raid's
    force, and how far the commander (and whether it was called) and the nearest anchored riot were, with the turret
    cover there. It shows which
    part of the race to the mex we lose: warning, positions, decision or aim. `RAIDDEF minute` also gives the enemy
    raider metal killed on our ground by anything of ours (turrets, riots and the commander too), beside what the
    defence groups killed, for the whole trade against the metal lost to raiders.
  - Removed: the posts and their split, the gathering posts, concede and ambush, and raid incidents as protect wards.
    Protect keeps the commander, anti-heavy and artillery wards. The siege keeps E and the free targets by the
    factory; it no longer changes what factories build (no raider-only orders, dropped orders or metal-shortage
    bypass).

- **Raid defence counts our units by how good they are against raiders (`quota.raid_defence.raid_factor`, new; true in
  behaviour.json, missing: false).** Each unit of ours counts its power x its `raid_thr_mod` wherever raid defence
  weighs our side: its groups' own judgments (target picks, escape, flee cover) and the plan's counts (the reserve, the
  turrets covering a site, anchored riots, the called commander). The raids' threat already has the enemy's
  `raid_thr_mod`, so both sides are on one scale: a riot at 1.5 counts half again, a raider at 0.5 half. The siege's
  count of our army is unchanged.

- **No unit guards with an engine Guard order: guards stand between their charge and the enemy (`guard.interpose`
  defaults unchanged; distance 0 now means at the builder, not the engine Guard).** A builder's guard slot no longer
  follows its builder on a Guard order. Its guard stands `interpose` distance (120) from the builder, at most halfway,
  towards the nearest armed ground enemy seen within `interpose` range (600), else towards the enemy at large (the mean
  of the enemy groups we know), on a patrol of that spot so it fights what comes, and is sent again as the spot moves.
  Raid defence's called commander stands at its site's spot in the same way (see above) instead of guarding a mex,
  solar or factory.

- **Waiting raid groups stand still.** A raid group waiting at a spot (raid defence's goal, a set piece's point) or
  regrouping gives each unit its own fixed spot by it, a golden angle apart by unit id, and a patrol on that very spot,
  in place of a patrol to a new random point 64 elmos off each time. They stand still and still fight what comes in
  range.

- **Raid defence siege: known raiders count, constructors commit to the factory's defence, and enemies by the
  factory are free targets (`quota.raid_defence.siege_build_sec`, `siege_zero_dist`, `siege_lost_sec`, new keys).**
  - E counts the threat of known enemy raiders and scouts in sight, or out of it for under `siege_lost_sec` (60),
    wherever last seen, not only those seen now on the defend layer. Ignored units don't count.
  - The factory's defence starts and is kept up by the counted raiders in sight within 2 x `siege_comm_dist` of the
    factory (near) against its turret cover, not by E, so it doesn't build to beat every raider on the map. While
    none is in sight, the factory, near and the side the defence faces are kept as last seen, so the defence and the
    commander call don't stop and start as raiders step out of sight.
  - Constructors on the factory's defence no longer flee from danger once within `siege_zero_dist` of it (a health
    retreat still takes them off it); on the way there they flee as before.
  - Each second the defence is due, constructors within 2 x `siege_comm_dist` of the factory, nearest first, are
    pulled off any job but an urgent one, part-built ones too, until those on the job build it in `siege_build_sec`
    (10; 0: none pulled), past the usual cap on one job's build power (`CBuilderManager::PullSiegeBuilders`). The
    commander still comes only when called.
  - While raid defence is on, enemy mobiles within `siege_zero_dist` (460; 0: off) of our factory have thr_mod 0 for
    target picks while there (`CRaidDefence::GetFreeThreatAt`): their threat comes off the threat our groups' and the
    commander's target tests read, and other enemies' threat stays. Routes, flee and every other threat read are
    unchanged, and E still counts them.

- **The grid gets finished before more big energy.**
  - A grid linker piece with no nanoframe `economy.energy.link_stuck_sec` (default 30) after it was queued no longer
    holds back the clusters behind it: the linker plans past it, and it goes HIGH until built. Before, a queued piece
    blocked them until it was built or dropped after 5 minutes.
  - When the base's own cluster isn't in the grid plan yet (a spot not ours, or its piece pending), the linker starts
    from the nearest cluster that is, instead of building nothing.
  - `economy.energy.overflow` (`{"waste": 5, "high_inc": 250, "hold": ["energyfusion", "energysingu"]}`): while the game
    wastes more than `waste` E/s of our energy (the overdrive gadget's `OD_team_energyWaste`, our share, averaged over
    about 10 s; off again below half), linker pieces are HIGH once avg energy income x ecoFactor reaches `high_inc`, and
    the energy planner starts no `hold` def unless energy is short. Escalation mode's singus aren't held.

- **Turret budget: a lost mex pays the account (`porcupine.budget.mex_loss`, new, 50).** A finished mex of ours that
  dies, whatever killed it (an unseen killer too; a capture isn't a death), pays `mex_loss` metal into the turret
  account, past the cap if need be, as `loss_refund` does. Missing key: 0 (off), so `previous` is unchanged. The
  TURRET BUDGET line logs `mexes lost <n> (paid <metal>)` for the last minute.

- **Raid defence: answer an early raider rush on the base (`quota.raid_defence.siege_*`, new keys).** Each second, E =
  the threat of enemy raiders and scouts seen now on our static defence map (the influence map's defend layer,
  `GetAllyDefendInflAt`: around our and allied buildings, turrets and land constructors) / the ally team's players,
  against our armed mobiles' power that hits land, commanders aside (`CRaidDefence::SSiege`). Outnumbered: E above
  that, with the raiders' whole threat at least `siege_min` (2) x the strongest one seen so far, so a lone scout in
  the opening doesn't count; held `siege_hold_sec` (10) after. While outnumbered, factories that make raiders drop
  every other order (a unit in progress too, refunded by the engine) and make raiders only at high priority, ahead of
  the queue and the economy waits and kept through a metal shortage; D loses its `max_share` cap; and
  `porcupine.prevent` is `siege_prevent` (1.0) for new rolls until `siege_prevent_sec` (60) after. While outnumbered,
  E is above the turret cover at our factory nearest a counted raider and that raider is within 2 x `siege_comm_dist`
  (that factory kept while short), one defence at a time is sited on that factory toward it, `siege_offset` (48) elmos
  past its footprint, at NOW priority (`CBuilderManager::MakeSiegeDefence`, turret spend `siege`), which constructors
  take past their flee zones (scars still count), kept up while that cover stays under E. With a counted raider also
  within `siege_comm_dist` (800) of the factory, our commander goes there by that job and builds it, slowly while
  metal is short; with none to build, it fights at home where `IsHomeFight` lets it. Tier 2 takes calm raid groups at
  any distance while a raid is on our ground or we're outnumbered (else as before), and raider guards not holding off
  an enemy then too (not one released in the last 30 s or whose builder is beside a raid); guard slots no longer pull
  units out of defence groups. `RAIDDEF siege` logs each change of state, `FACTORY: siege drops` each dropped order.

- **A turret protects only the buildings within half its range (`turret.protect_range` and `aa_turret.protect_range`,
  new, 0.5).** At the edge of a turret's range a raider or bomber gets its shots in before it is shot down, so a spot's
  protection value (A) counts an allied building only within this share of the turret's range: ground turrets by their
  range (the turret picker and the spot scorer's guard spots), AA turrets by their air range. Fewer spots now reach
  `min_value`. 1 restores the old behaviour. The choke overlay sets the ground one live (`choke_overlay set
  turret.protect_range <share>`). This replaces `cover_range`, which applied the same share to towers already covering a
  building; cover halving, the AA overlap discount and the AA umbrella are back on the full range. The AA picker now
  counts each building at its own position: the 256-elmo squares it summed them in put a Hacksaw's half range (245
  elmos) wrong on about a quarter of the spots that pass.
- **Raid defence: standing pickets on exposed mexes (`quota.raid_defence.min_share`, new, 0.2 in behaviour.json;
  default 0 = off).** The reserve no longer waits for a raid to start: it holds at least `min_share` of all our
  raiders of its roles (guards and solo hunters counted too), rounded down to whole raiders, at its posts until the
  ally team's mexes reach `mex_share` (then everything ends as before, the pickets too). The pickets are counted at
  the reserve's own strength per defending unit, so they are met once that many raiders defend, however the raid
  groups are grouped. They spread over posts as a raid's share does, each post at least `post_min` x one enemy raider
  (one of ours until one is seen). The warm floor (one group at the biggest post for 60 s after a wave) is gone: the
  pickets do its job. Posts weigh their undefended metal x (1 + 2 x exposure), exposure = d(our base) / (d(our base) +
  d(nearest enemy base, `CChokeMap::GetEnemyBases`)), and x2 for 3 min after a counted enemy hit a mex of the cluster,
  so pickets stand toward the enemy and where raids came. Raiders stay for a nearby fight: a raider within
  `protect.zone` of an answerable raid on our ground takes no guard slot when it needs a task, and joins the reserve
  even when it is full, at the nearest post (released once the raid is over). A guard more than 600 elmos from its
  constructor, beside such a raid (raider roles) or a protect ward in a go or gathering
  (`CMilitaryManager::IsFightNear`) that isn't by its constructor too, goes back to defending (banned from guard slots
  for `guard.threat_cooldown`); guard slots don't pull such a unit either. Tier 2 takes a fighting raid group only for
  a post beside a raid. `RAIDDEF state` shows the pickets and the raider count.

- **Energypylons wait for energy income (`economy.energy.pylon_energy_inc`, default 0 = off).** The grid linker
  (centre, node and link pieces over 100 metal) and build chains' `"pylon"` build no energypylon before average energy
  income x ecoFactor reaches it; the linker uses solars and winds until then. The grid link watchdog is not gated.

- **Fusion and singu before superweapons.** No new superweapon is started (by an idle builder or by escalation mode)
  until we have `porcupine.superweapon.energy_first` of each def (default 2 fusions and 1 singu, nanoframes counting),
  each capped at that def's energy limit on this map type; a def we can't build yet doesn't hold it back; `{}` = off.
  One already under way is still finished, and escalation's singus go ahead. And the energy planner no longer stops
  when an energy def is at its limit while energy isn't short: it skips that def, so solars and winds at their limits
  no longer hold back a fusion or singu that has room.

- **Big energy is linked to the mex grid (`economy.energy.grid_link.producers`).** A finished fusion, heavy geo or singu
  of ours whose grid has no mex for two reads in a row (10 s apart) gets energypylons, one at a time as a grid consumer does,
  towards the nearest grid with a mex, so its energy overdrives mexes. Unlike a consumer's, at NORMAL priority and at
  most half its own cost in pylons (2 for a fusion, 6 = `max_pylons` for a singu). Missing = those three defs; `[]` = off.

- **Rear energy looks further when the ideal band is full (`economy.energy.rear.<def>.relax`).** Fusion and singu sites
  behind the base: when none fits min..max within 90 deg of straight back, up to `steps` more searches (default 2),
  each with max x (1 + `grow` x step) (default 0.5) and the cone widened by `turn` degrees a step (default 30),
  then, with `anywhere` (default true), the open site nearest the base in any direction and at any distance (spacing,
  safety and reach still apply). A `max` below `min` + 128 is now logged. `steps: 0` and `anywhere: false` = the old
  behaviour.

- **A time curve on the pylon thresholds (`economy.energy.pylon_inc_time`).** `[[<game seconds>, <multiplier>], ...]`
  multiplies `pylon_inc`'s `center`, `node` and `link`, so the grid linker can turn to energypylons at a lower income
  later in the game. Not `link_inc`. Default off.

- **A time curve on the 40 s build cap (`economy.build_sec`).** `curve` ([[<game seconds>, <multiplier>], ...]) multiplies
  the 40 s of income (x ecoFactor) a job may cost and still be repaired or assisted by caretakers, or finished when
  abandoned (else reclaimed). Before `since` seconds the multiplier is 1. Not the energy planner's quick-to-build test,
  nor reclaim. Default off.

- **The grid linker's pylon thresholds are config keys.** `economy.energy.pylon_inc` sets the least average metal income
  before the grid linker builds a piece that costs over 100 metal (energypylon): `center` (a pylon at a cluster's centre,
  was 15% of its cost, 30), `node` (a piece joining a cluster's mexes, was 10%, 20) and `link` (a piece between
  clusters, was 20%, 40). Below them it uses solars and winds. The defaults keep the old behaviour. `link_inc` (when
  the linker starts at all) was already a key. The fill has no income threshold.

- **More income thresholds scale with team size (ecoFactor).** Like `income_tier`, `unlock_after` and `super`, these
  now compare metal income x ecoFactor (`economy.eps_step`: 1 in a 1v1, 1.6 in a 4v4): `link_inc`, `pylon_inc`,
  `factory_income`, the geo `morph` income, `heavy_income` (the ally team's income), `creep_income`, and the hard-coded
  10 m/s gates on the mex chain's turrets and terraform, the preventive turret after a sighting, and economy morphs.
  The energy planner's income (job budget, and when geo, fusion and singu are quick enough to build) is now x
  `economy.energy.factor` x ecoFactor. No change in a 1v1.

- **`plant` ignores Claw mines.** A mobile building (`customParams.mobilebuilding`: Claw mines, silo missiles,
  terraform points, the temporary shield) never plants a unit, even as its target: a constant stream of Claws kept the
  Crabe in place. It still shoots them. No config key (`plant.ignore` from the first version is gone).

- **Attack groups walk into a fight in line, and fan out to their firing spots.** A target within the leader's
  highest weapon or sight range was engaged at once, and the line dropped there: sight is often twice the weapon
  range, so every unit walked the last few hundred elmos to the firing spot nearest it, near the straight line to the
  target, and the group arrived bunched.
  - **Walk in:** a pick in range but not yet in contact (`attack_keep_threat`), while roaming, gets a straight path,
    on its planned firing side if it has one, that ends where the front row stands 0.9x the group's fire range short
    of it, or just outside the target's own range if that is farther (turrets and skirmishers that outrange us aren't
    walked through slowly; artillery beyond our sight is engaged at once). The path is kept while its end moves under
    128 elmos. The fight starts at contact or once the front row stands at the end (both checked every update), or
    once the group is in danger or the end ahead is, so the flee grace, holding ground and the pass on a target we
    fled from work as in a fight. A target that dies on the way is replaced at once, and the walk-in ends with the
    fight or the first decision that finds nothing to engage, so a group roaming again is never taken for one. No
    regroup while walking in, as in a fight: a far laggard catches up on its own.
    While walking in, the target needs no line of fire to stay picked (a dip on the way doesn't swap the walk for a
    route search every decision), and an enemy in contact ranks first, as in a fight. A fight under way never forms
    the line again. Not inside the base defence radius, and not while the line isn't formed (every unit would walk
    to the path's one end), without a straight walk over ground the leader can move on, or without room to walk:
    engaged at once as before.
  - **Fan out:** each ranged unit of an attack group (not escorts) prefers its own side of the firing-spot arc: its
    angle off the leader's bearing from the target, times its distance over the arc's radius while it is farther out
    (at most 45 degrees), so the group keeps the width it walked in with. At or inside its arc a unit keeps its own
    bearing, so one at its spot or in its fire band stays. A spot's arc length off that side counts 1.5x its walk. Not
    with the leader under half the arc's radius from the target (a melee leader beside it).
- **No turret within 300 elmos of one of its own type** (`turret.same_radius`, new, 300; 0 = off). Every way the AI
  places a turret, but a mex escort, now leaves out a spot within 300 of a turret of the same type of our ally team:
  ours or an ally's, finished or being built, or a job of ours not started yet. Before, only light turrets had a crowd
  rule (`turret.crowd_count`: 3 within 600), and the porc lists, build chain hubs and base timetable stacked the same
  tower side by side (a Singularity's hub queued 2 Lotuses and 4 Pickets about it; a porc point's list repeats defs).
  - The turret picker (near enemy, after flee, chokes, enemy line, artillery, the creep, test orders) and `aa_turret`
    skip such spots and take the next best spot or def. A picker job is also dropped on arrival if one went up nearby
    meanwhile (an ally's, say); it is refunded, as any job not started.
  - A cornered builder takes the next def of its list that can hit the danger, at most 2x the cost of the first (a
    Stinger is 5x a Lotus, too long to nanolathe under fire); else it helps our unfinished one that stood in the way,
    no nearer the danger than it is; else it builds none.
  - Preventive and porc-mode towers, build chain hub towers, base towers and radar guards aren't queued. A refused
    preventive or porc tower stays booked on its defence point while that turret stands, so the towers after it
    aren't queued twice, and is given back (by the AI that booked it) once none of its type is within 300 of its
    place. A porc tower refused this way no longer waits for the account first.
  - A mex escort is left out: it only goes up where no turret of ours reaches the enemy mex already.
  - Nothing is charged for a tower not placed, so the turret account keeps the metal; a preventive tower is free and
    stays so. Each refusal logs `TURRET <caller>: no <def> at (x, z), <whose> within 300 at (x, z)`.
  - Turrets near a spot are looked up with the engine's area query (`CTurretPicker::ForEachTurretNear`), shared with
    `turret.crowd_count`: current to the frame, local, and in each AI's own unit defs, so the second and later Wires
    AIs of a team see allied turrets too. A nanoframe of ours counts only while a job of ours is on it, since ZK
    frames don't decay; that holds for the crowd rule too, which also measures in 2D now.

- **Anti-heavy groups keep apart** (`antiheavy.group_spacing`, new, default 300; 0 = firing spots don't spread).
  Different groups (ground squads, and each artillery-mode anti-heavy) used to pick the same spots: firing spots only
  knew their own group, and squads parking behind an attack group ignored the artillery-mode units following it. Now
  `CMilitaryManager::GetAhClaims` lists where every other anti-heavy group stands or heads (a unit's firing spot from
  the last two attack repeats, else where it stands; the end of the route an artillery-mode unit walks; a squad's park
  spot; none from mine and aircraft squads, which attack directly and aren't taken by a strike on a ground group),
  each claim tagged with its group's rank (`IFighterTask::GetSpreadRank`: when it took its current target, none last,
  ties by task age). Each other group with a claim within `group_spacing` of a firing spot costs it half a range of
  walking (`FindFireSpot`, once per group); the spot a unit holds (kept, or where it stands in its fire band) counts
  only groups ranked before it, so the newcomer to a fight gives way, the group already on its heavy fires on, and two
  groups never shuffle each other. Artillery-mode walk-to spots skip cells within 96 of a claim (was 96 from other
  artillery-mode units only) and use cells within `group_spacing` of one only when no other is left, so spacing never
  costs them their last firing spot. Their side slots behind an attack group are max(144, `group_spacing`) apart (was
  144). Squads don't park within max(256, 2x `spacing`, `group_spacing`) of a claim (was other squads' park spots
  only), but keep the spot they hold (`IsOwnPark`): before, a claim landing on it froze a spot behind a group or
  dropped a tower spot.

- **Anti-heavies hold their shot for the heavy.** While a long-reload unit (5 s or more: Lance, Merlin, Phantom,
  Racketeer, Revenant, Widow) attacks a heavy it goes to return fire, ZK's set-target goes on the heavy
  (`CCircuitUnit::CmdHoldTarget`) and ZK's don't-fire-at-radar goes on (Lance, Phantom, Widow), so the reload isn't
  spent on chaff that comes into range or on a radar blip as the heavy leaves LOS, yet the unit fires at the heavy
  whatever its order: on the walk to each firing spot, holding or kiting out of range, a straggler, back from a scoot
  (the engine fires at a set target whatever the fire state; an Attack order alone only counts at the front of the
  queue). The set-target also stops the unit shooting back at whoever hits it, which is the point: the reload is for
  the heavy. Squads (`CAntiHeavyTask::UpdateHolds`) used hold fire for this, and only for snipers that park (Lance,
  Merlin); now every long-reload squad does it while it attacks its heavy, and keeps return fire through the LOS grace
  (no chaff shot as the heavy reappears) with the set-target off then (no shot at its radar blip, and once it's off
  radar and out of LOS, as ZK drops it then). Artillery-mode anti-heavies (`CArtilleryTask::SetAttacking`) do it while
  their attack order on a heavy is live, and keep return fire, the set-target and their target through a shot's scoot
  (still a plain move); the scoot's end sends the set-target again, as the heavy may have left radar meanwhile. A
  flee, losing the target or leaving the task gives back the unit's own fire state (`fire_state`, default fire at
  will) and fire at radar, and cancels the set-target. Short-reload squads (Ultimatum, Scorpion, Krow, Gnat,
  Thunderbird) keep their own fire state and get no set-target: a 2 s reload isn't worth saving, and they shoot
  escorts while walking in or kiting, and with weapons that can't reach the heavy. The set-target is sent only when it
  changes (`CCircuitUnit::CmdHoldTarget`).

- **Anti-heavies: ZK's overkill prevention always on** (`CCircuitUnit::CmdPreventOverkill`). ZK's default for Lance,
  Phantom, Racketeer and Revenant (state 2) works only on fire at will, so return fire would have turned it off and
  several snipers would spend their reload on one heavy. Every unit of the anti_heavy role (role binds included) gets
  state 4 (always) when finished or given, where the type has the command.

- **`plant`: plants only where it can hit, and not against blips** (Crabe). (a) used flat range plus the enemy's
  radius, but the engine measures a Cannon's reach to the target's centre and shrinks it uphill, so the Crabe stopped
  at the edge, below a hill or behind a ridge and couldn't fire. Now (a) counts within `plant.reach` (new, 0.9) x the
  range, and for a Cannon the engine's height-adjusted range on a clear low arc (`ballistics::IsShotClear`, as static
  guns check), so it walks on into range. Planted for (a) only with its weapon standing ready for `plant.idle_sec`
  (new, 8 s), it isn't hitting: (a) is ignored that long, so its task can move it. (b) counted a threat while on
  radar and for `keep_sec` after it left radar, at its old spot; now a threat counts in LOS, or on radar and in LOS
  within `plant.keep_sec` (now 20 s: a recloaked Phantom stays a radar dot through its 17 s reload), and a ghost
  doesn't. Also: a planted unit claims no firing spot it won't walk to, set-target is sent again after each new order
  from its task, a unit the player took keeps its own set-target, and the job only runs with a type that has `plant`.

- **Nanos pick their job better** (`CFactoryManager::CreateAssistTask`, `nano.hand_off` review). Repairs: the unit
  whose lost health stands for the most metal (cost x missing share), not the first damaged one the scan returned,
  so in a fight they go to the turret about to fall rather than a scratched wall. Frames: high-priority factory
  units first, then the least build time left, as before. With metal empty the order is now the one
  `CSRepairTask::Update` keeps (high-priority frame, damaged unit, reclaim, other frame); a nano no longer takes a
  frame that its next update moves it off.

- **Builders go from one job straight to the next** (`economy.builder_jobs.chain`, new, true). A builder whose job
  ends picks its next one in the same frame, not on the idle pass (20 frames later, one builder at a time), and so
  does a new builder the frame it is finished. The pick uses a cost map started where it built, not where it last
  picked (a new builder's starts when its nanoframe appears). Its build starts the frame after it arrives, not on the
  job's next turn (up to a second later). The engine's idle event for the old job, which can come after the new
  job's orders, is ignored when the builder has orders.
- **The opening** (`economy.opening`, new). `time` (300 s, or a map size curve as `mex_escort`; 0 = none) sets how
  long the opening's rules hold: `economy.buildpower_spots`, `guard.summon.opening_share` and the
  `choke.radar.opening_*` keys. It ends early 20 s after the last open mex spot a builder could take went, and the log
  says when and why (`OPENING ends at`). `log` (true) writes `OPENING` lines to infolog once a minute until `time`:
  per builder, seconds idle, walking, building and fleeing, job switches while walking away from our base and back
  toward it, mexes, jumps, and escorts with their mean wait; and for the team, builders and mexes made and lost, metal
  income, seconds of energy stall, and open mex spots and those on safe ground.
- **A factory makes constructors while free mex spots outnumber them** (`economy.buildpower_spots`, new, `per_builder`
  4, `max` 4; `per_builder` 0 = off). In the opening a factory's next unit is a constructor (a queued one first, the
  opener's too) while open mex spots on safe ground (`guard.summon`; in team games not an ally's) number more than
  `per_builder` x our builders (the commander one of them, those in a factory too), up to `max` builders. Not before
  our first combat unit is finished (the opener's raider comes first), nor while the known enemy army per enemy team
  (no commanders or constructors, unseen ones faded as for `ms_pull_army`) is over 1.5x ours, nor after two
  constructors died within a minute. The `BUILDERS` log counts them as `spots`.
- **Escorts are summoned, not waited for** (`guard.summon`, new; `false` = the safe test alone, as before). A
  builder's guard slot opens as soon as the builder or its job is neither on safe ground nor inside our army's bubble
  (the `guard.safe` test), and an empty slot stays shut while both are safe. Safe ground: no enemy whose type's raw
  threat (before `thr_mod`) is at least `min_threat` (1.0, so a Flea doesn't count) seen within `enemy_sec` (30) in
  its choke map region or within `enemy_radius` (800) elmos, and the region is ours (held, our side or our half), not
  the enemy's nor contested; before the choke map is ready, our half with no enemy influence. Builders never wait
  for an escort to take a mex, so `economy.mex_escort` is unused, and a cluster's preventive towers are booked as
  its first mex starts instead of once every spot in it is queued. The pull takes the unit that gets there first by
  straight line; one slower than the builder only within 600 elmos; and a scout while another one scouts on. A raid
  or attack group gives up a unit only if it is alone, or with `from_groups` (true) if it isn't fighting and keeps
  `quota.raid` or `quota.attack` power without it. `opening_share` (1.0 = no cap) is `max_share` while the opening
  lasts. While its guard is with it, a builder's flee takes `escorted_ally_threat` (0) as its ally threat instead of
  `retreat.builder_flee`'s. A slot whose guard died takes the next one 10 s later at the soonest. Builder flee (and
  the commander's danger list) skips enemies under `min_threat` too, by raw threat.
- **Jump builders jump to their jobs** (`commander.json` `jobs.jump`, new; behaviour.json `jumpcon` gets the
  `jump` attribute). A commander with `jobs.jump` jumps along its path to a job farther than `min_dist` (500 elmos);
  with `keep_for_flee` (true) only from and onto safe ground, so the jump it escapes with is spent only where no
  raider has been seen lately. No builder jumps into enemy threat: the jump is walked instead. The recon commander
  has it on.
- **The commander plops its factory as soon as the game allows** (about frame 5, not at 1 s), and the lane
  (`mex_front`) is worked out at start as well as 1 s later, so the commander's first mex already leans toward it.
- **The first radar waits for the opening's mexes** (`choke.radar.since`, new, 90 s; `opening_share`, new, 0.05,
  missing = min(`share`, 0.1)). No planned radar before `since`, and its budget starts then (with one radar, as
  before). In the opening the budget grows at `opening_share`, and a radar is a HIGH job that waits for a builder and
  ranks by walk like a mex, taken from the planner only when the builder has nothing else to do. In the opening its
  guard tower is queued only if the turret account can pay for it.
- **A mex board matches builders to spots in the opening** (`economy.mex_board`, new; `false` = off). Mex jobs are no
  longer made one at a time near whichever builder picks: each builder is matched to the spot it would reach first,
  holds that one spot (the one it walks to, or while it builds something else its next), and no other builder takes
  its job. Arrival counts the job left (and the energy the mex chain queues after a mex) plus the walk from that job's
  site on its cost map, scored as `mex_front` scores clusters, and as in the mex search only spots in the
  `mex_front.clusters` nearest clusters (its walk around threat walls) count; the commander uses `comm_bias` but never
  takes a spot another builder reaches sooner. A builder walking to its spot keeps it until the spot has failed its
  test for 3 s: the pick's spot test with threat aside (an enemy or ally may build there meanwhile), the builder's own
  danger rule, and threat there within its own strength (any threat for a constructor), so a raider passing it doesn't
  turn a commander that would win. Its job leaves threat at the spot to the board meanwhile. A fleeing builder holds
  no spot (`hold_sec` is gone, and ignored if set), and a next spot nobody walks to yet can move to another builder on
  any match. Only spots with no threat that the builder's own pick would take, and in team games not nearer an ally's
  base or factory than ours (the opening's spot counts skip those too); a spot whose job failed waits 30 s for that
  builder. A job is made only when a builder is matched, so there is no job cap and nothing is claimed before someone
  heads there. Matching runs once a second, and at once (at most once a frame) when a builder needs a spot, starts its
  build, loses its job or dies. A lost mex's spot just reopens for the board, with no 20 s rebuild job. When the
  opening ends, builders keep the job they walk to and the next jobs nobody walks to are dropped. The `OPENING` line
  counts walks the board ended (`board`) and their next spots as forward or back, and the opening goes on while the
  board holds a spot.
- **Walking builders switch jobs by direction** (`economy.builder_jobs`: `switch` now 0.5 and only for turning back,
  `switch_forward` 0.8, `switch_other` 0.5, `commit_sec` 4, all new but `switch`). The walk is measured on the
  builder's cost map, not in a straight line. Forward (no nearer our base than it is now, give or take its build
  range): a job of the same kind nearer than `switch_forward` x the walk left, or of another kind that rates under
  `switch_other` x the current one. Back: the same kind nearer than `switch` x the walk left and never within
  `commit_sec` of arrival; another kind only if NOW or a stall fix. Danger always wins, and any job does when the
  current one is cut off. In the opening with the mex board on, a walking builder runs no pick at all: it leaves its
  job only for danger, a NOW job or a stall fix other than a mex it could take, or a board move. Only a builder between jobs searches
  for reclaim.
- **Mexes first in the opening** (`economy.builder_jobs.opening`, new: `mex_weight` 6, `reclaim_metal` 100,
  `patrol_sec` 2). In the opening a HIGH mex job weighs `mex_weight` instead of `weight.high` (an energy stall still
  ranks it as normal), reclaim of less than `reclaim_metal` ranks as normal, and a builder with nothing to do patrols
  `patrol_sec` before it looks again, not 20 s.
- **No planned towers before 2:00** (`porcupine.budget.since`, new, 120 s or a map size curve as `mex_escort`; 0 =
  off). Before it only reactive towers
  draw on the turret account: near an enemy, after a flee, a cornered builder's, one against an enemy mex. Porc, the
  base timetable (the Lotus at 10 s waits until then, and `wait_sec` counts from then), hub towers, the creep,
  `choke.radar.guard` and the short choke, enemy line and artillery callers wait. Preventive towers are free and
  don't wait.
- **Factories order their next unit the frame the last one finishes** (`factory.restart`). Before, a finished unit
  sent the factory to the idle pass, which skips a unit for 20 frames after a task change, so every factory stood
  about 0.7 s or more between units. Now `UnitFinished` gives it its next job at once, the same choice the idle pass
  makes. A `build_delay` wait (economy.json) still applies. Nanos, waiting or idle, now look again the frame any
  frame in their reach is started, by a factory or a constructor (`nano.hand_off` took a factory's waiting nanos only),
  so a turret or energy started by the base gets them at once too. The same goes for repairs: a hit on one of our
  units in their reach that leaves it below full health, or a retreating unit arriving at its haven
  (`CFactoryManager::AssistNear`). A waiting nano
  looks at most every 1/4 s this way, as hits come many a frame in a fight; a nano no longer picks itself to repair. The 20 frames kept a late
  UnitIdle from the last job off the new one: now factories and nanos act on a UnitIdle only if they have no orders
  left, so it can't end a nano's new repair or queue a second unit.

- **Nano towers start on a factory's new unit the moment it appears** (`nano.hand_off`). Before, a nano whose
  repair ended with the last unit went idle, looked again 20+ frames later, found the factory's next unit not started
  yet (the factory goes through the same idle pass) and waited 3 s, so each new unit could go about 3 s without
  assist. Now, when a factory starts a unit, its waiting nanos look again at once (`CFactoryManager::AssistNewUnit`),
  with the same choice as their periodic look (`CreateAssistTask`). Busy nanos keep their job.

- **Anti-heavy units with artillery behaviour (Lance, Merlin, Phantom, Racketeer) no longer sit in the base when
  there is no heavy to shoot.**
  - Before, with no heavy in radar or LOS, or no covered firing spot by one, they held wherever they stood while it
    was safe and covered. The base nearly always has that cover (new units, defenders, the commander), so they stayed
    there for long periods.
  - Now, in order (`CArtilleryTask::WalkAntiHeavy`): a covered firing spot by a heavy, as before; else the front: a
    covered firing spot in range of an enemy it can shoot (aircraft aside) within its range + `ally_radius` of our
    army, enemies in LOS first and radar dots only if none, held where it stands if it already is one; else behind
    the army, holding once within 256 elmos of its spot there, covered or not (the flee guards it). With
    `ally_threat` < 0 there is no front step.
  - The army (`GetArmySpot`): one attack group, the strongest over walking time (`GetCoverDisc` power / (1 + walk /
    60 s), the one followed now x1.5), not fleeing and outside our base defence range, so a group still forming in
    base doesn't hold them there. Each unit has its own side slot `follow_dist` behind the leader, 144 elmos apart.
    With no such group: attack/defend group leaders, a defended mex cluster, the base, as before.
  - Long-reload units (reload of 5 s or more) no longer walk to a static heavy seen only on radar: they would wait
    in range for it unseen. It counts as a front radar dot.
  - Firing spots (heavy or front) stay 96 elmos clear of the other artillery-mode anti-heavies, where they stand or
    walk to, so one shell doesn't hit several.
  - A search that finds nothing, or a kind of goal with no route under `max_path_threat`, waits 6 s. After a flee
    the front waits 5 s. The `ANTIHEAVY` log counts a walk to the front as PARK, so HUNT means heavies only.

- **The turret account slows while our army is small next to our turrets** (`porcupine.budget.army`, new curve).
  Every 10 s, x = the metal of our finished turrets on the account / our army's (finished combat units, as the
  factory's army cost counts them; no army counts as 1 metal). The account's fill rate, and so its cap, takes the
  curve's multiplier: 1.0x up to 0.25, falling to 0.34x at 0.35 and beyond, from `army_since` (new, 300 s) of
  game time: before it the opening's base towers would outweigh an army not yet out. The preventive towers' chance
  takes the same multiplier, so the free towers slow with the account. The `TURRET BUDGET` and `PREVENT` logs show
  it as `army`.

- **Base towers and build chain hub towers wait for the turret account** (`porcupine.budget`). They were charged
  but never refused, so they could take the account below zero and hold up porc, the picker and the creep. A base
  timetable turret now waits, once due, until the account covers it (asking it to save). A hub turret the account
  can't cover leaves its chain and waits while the building it guards stands, then is queued at LOW. Each waits on
  its own, so a dear one (an Artemis) never holds up a later entry (the antinuke) or another hub's lights, and for
  `wait_sec` (new, 120 s) at most (for a base set up late, from when it was): then it goes anyway, as before, so a dear turret isn't starved by the light
  spenders and its ask doesn't hold the account's cap up for good. Shields, radars, caretakers and other non-turrets
  don't wait. A base or hub tower clears the account's waiting ask, as the other waiting spenders do.
- **The turret account starts at 90 metal** (`porcupine.budget.start`, new), so the base Lotus at 0:10 still goes at
  0:10 now that base towers wait for the account.
- **Anti-air-only turrets are off the turret account** (Hacksaw, Chainsaw, Artemis, Flak and the like). They cost
  it nothing and never wait for it, so anti-air no longer competes with ground turrets for the account.

- **The turret nearest the enemy's base is worth more** (`turret.foremost`, new, 300 metal). A picker spot that would
  put a ground turret nearer the enemy's base (its known factories, else its start boxes) than any ground turret of
  our ally team, built, being built or queued, adds this to its value. That counts in the "worth its cost" test, so the
  lead turret of a creep or a field order can be a Stardust or a Gauss where the other terms alone only paid for a
  light one. Every picker caller gets it. The arrival re-check counts only the turrets that stand and leaves the
  job's own out, so a job doesn't lose the bonus it was picked for to another job queued ahead meanwhile (a creep
  step would also have counted it as a lane failure). The order log shows it as `B`.

- **The creep builds heavier turrets whenever the budget allows.** A creep step used to offer only the light defs
  (Lotus, Picket) on the way to the enemy's line, and the `turret.tiers` only at the line, once our ally team held
  their mex share (40% for Stardust and Gauss, 55% for HLT). Now every step also offers each tier whose dearest def
  the turret account's spare covers (`turret.creep_budget` x it), whatever the mex share. The spare is the balance
  past what another spender's waiting ask saves for, so the creep doesn't spend a porc or picker heavy's savings. The
  picker tries the heaviest first and drops to a lighter tier when no spot is worth its cost, so a short account still
  steps with a light turret instead of waiting. At the line the unlocked tiers stay on offer as before, and the
  account saves for them. Other picker callers keep the mex-share unlock.

- **Support units are attack units, and escorts in groups led by a core** (`quota.escort`, new). Armed support units
  (role or `support` attribute: Venom, Outlaw, Firewalker, Emissary, Tremor, Dominatrix, Placeholder) take the attack
  path (gathering, reinforce, merge, rally) whatever their main role; anti-heavy artillery (Phantom, Lance) and the
  scout quota still come first. Alone or in a group of support units only they are plain attack units. In a group
  whose core (its non-support units) holds `core_share_on` 0.35 of the power (off below `core_share_off` 0.2, each
  change held `mode_hold_sec` 10 s, no core: off at once) they are escorts: they walk in its formation, and when the
  group engages each fires only from its stay disc round the core's centre (`stay_radius` 250, grown by its range
  past the group's fire range up to `offset_cap` 400): the nearest threat to the core it can hit from there (an armed
  mobile enemy within its weapon range + 2 s of travel of a core unit), else the group's target, else it holds in the
  disc. A threat always comes before the group's target; between threats the current one is kept (`keep_mod` 1.3);
  runners are skipped, Venom skips stunned enemies, and artillery escorts skip enemies within their splash of a core
  unit. Escorts claim firing spots in the same pass as the rest of the group. The target pick counts escorts at the
  share of the group's fire range they reach from the disc. The core's share counts armed units only.
  Support units still always attach to a group, whatever the speeds: the speed ratio is skipped when either side
  has only support units, and gathering groups take any. Picking a host on their own (a new unit, a group of only
  support units, a shield), they prefer one whose slowest core unit they walk at least `speed_min` 0.75 x as fast as
  (so it slows down by at most a quarter for them), else the nearest. Unarmed support units (Aspis, Funnelweb: no
  real weapon, death explosions don't count) never get attack orders, in gathering groups either: they walk (Move
  orders along a threat-capped route, standing still while there is none) to the attack group they keep up with that
  has the most power per shield, nearer ones first (halved at 60 s of travel), else a gathering group, else any attack
  or gathering group (which slows down for them); they take a formation slot (row 3, `formation_row`) and stand round
  the core's centre in fights; a group left with only them sends them back to find another. Support units now take
  formation slots (`support` added to `row_order` after riot; Firewalker and Tremor walk with the artillery), an
  all-support group keeps a leader (a core unit takes the lead when one joins), and merges hand the route to support
  units too. `CSupportAction` (Fight-move to the leader) is gone. `ESCORT` log lines.

- **A hiding commander no longer guards a factory.** In hide mode, with no safe job in range, it used to guard the
  nearest factory for a minute (60 s locked there, and walking back to it from wherever it was). Now it first runs
  a mex search of its own (`UpdateMexTasks`: the economy's search runs once a second per cluster, so it may not have
  been this cluster's turn) and takes that mex only if hide mode's job test passes (the loop's test, now one lambda,
  `rateJob`); a mex it won't take stays queued for constructors. Else it reclaims nearby, safe and inside the hide
  range (the near search and the flee-zone test, as it already did while stalling), else patrols where it stands for
  5 s, which helps any frame in reach, and then asks again.

- **No light turret where three already stand: its metal goes back to the turret account** (`turret.crowd_radius`
  600, `turret.crowd_count` 3, `turret.crowd_credit` 90, new). A light def (`turret.light`: Lotus, Picket) that a
  picker order (not the creep's) or a preventive tower would place within 600 elmos of 3 other light turrets of the
  ally team (finished or being built, and our jobs not started yet) isn't placed; the account (`porcupine.budget`)
  gets 90 metal instead, up to its cap, once per call.
  The `TURRET BUDGET` log line sums it as "crowd credit".
  It also covers porc-mode towers, build chain hub towers, base towers and radar guards. It doesn't cover a
  cornered builder's tower, a mex escort (it is there to kill an enemy mex the crowd doesn't reach), the creep or
  test orders. A preventive or porc light refused this way stays booked on its defence point, so a later visit
  doesn't spend its metal on a second copy of the towers after it.

- **Builders go after enemy mexes they can see.** The mex search used to skip a spot held by an enemy mex in sight
  (the engine's build test), so the mex escort (a `porcupine.default` tower queued 0.9 x its range short of an enemy
  mex, to kill it) only fired when a builder stumbled on one it hadn't seen. Now such a spot can be picked, when the
  builder can build that tower and the spot passes the usual threat and reach tests. The builder walks into the
  tower's range and queues it there, then builds the mex once the spot is clear. An escort now waits for the turret
  account (`porcupine.budget`): such a spot is only picked when the account can pay for the tower, and a builder that
  finds the account short on arrival drops the mex job (the spot reopens). The enemy mex is the one we know of (seen
  now or before), so a builder that stepped back out of its sight still queues the tower. An escort job of ours that
  reaches the enemy mex is joined; a friendly turret of any ally that reaches it already means no new one, and the
  spot is passed over until that changes.

- **Near-enemy and enemy-line turrets no longer lean toward our buildings.** The picker's A term (our and allied
  unarmed buildings in range, x `turret.ally`) drew the turrets these two callers order back toward the mexes and
  energy they were meant to push past. Near-enemy orders and orders at a choke of the enemy line (a short choke on
  it too), and the check on their arrival, now count no A (`STurretOrder::isAlly`). With less value, a spot also
  needs more enemy traffic, enemy buildings or choke worth to reach `turret.min_value`. The other callers, the creep
  and porc keep A.
- **Commanders leave storage, pylon and energy jobs to constructors after 3 minutes.** New `jobs` block per
  commander in `commander.json`: once `time` seconds have passed (180 shipped; -1 or missing = off), and while we
  have more than 2 builders (hide mode's guard), the commander takes no new job of the kinds in `skip` (`store`,
  `pylon`, `energy` shipped). It still takes a stall fix (`CEconomyManager::IsStallFix`, latched: energy while energy
  stalls, a pylon or mex while metal stalls) and a geothermal. The check is in `IBuilderTask::CanAssignTo`
  (`CBuilderManager::IsCommJobOff`), so it holds in both job searches (normal and hide mode). The commander's own
  searches no longer queue energy where it stands (`MakeEconomyTasks` takes the geo branch instead, bar an energy
  stall), and such a search has a once-a-second slot of its own, so it doesn't take its cluster's slot from a
  constructor that would queue energy. Its idle fallback (`CreateBuilderTask`) looks for a vent instead of energy and,
  at low income, takes a nearby reclaim job outside flee zones (the near search, and `IsCommJobSafe` as hide mode's
  fallback; never the map-wide one) or patrols rather than queue cheap energy, which has no dedup and would be queued
  anew on every idle pass. A commander walking to such a job when the
  time passes drops it at its next re-plan if another job wins; one already in build range finishes it.
- **Line formations keep each unit type in rows of its own, and form from 2 units** (`formation.min_units` 3 to
  2). Rows filled front to back by `row_order` only once the line ran out of width, so a small group walked as one
  mixed row, riots beside skirmishers and artillery. Now each place in `row_order` (or `formation_row`) gets rows of
  its own, as wide as the columns allow, so types stay apart at any size: two units of different types walk one
  behind the other. Spacing squeezes before a type takes a second row, as it did before the line did. Stragglers
  still walk at the back, in rows by type. A group of 2 land or sea units now forms a line (it was 3). Riots walk
  near the back: `row_order` is now assault, heavy, raider, skirmish, riot, anti-heavy, anti-air, artillery (riots
  were in front), so a group running away has its assaults at the back. Rows keep apart for splash only as far as
  the line stays no deeper than its width cap (`width_range` x its fire range, at most 900), so a line of many types
  doesn't reach past the group radius, where front units would count as stragglers.
- **Anti-heavy units with artillery behaviour (Lance, Merlin, Phantom, Racketeer) go for nearby heavies first, and
  shoot and scoot.**
  - Walk goals are every known heavy and commander, mobile or static, also those already in range. The route query
    takes the nearest covered firing spot. Before, a heavy in range that it couldn't shoot from where it stood (no
    cover, reloading, radar only) was no goal at all, and static heavies were goals only while no mobile one was
    known anywhere, so it walked off to far heavies past nearby ones it could hit from a step away.
  - `antiheavy.artillery_scoot` (new, 200 shipped; 0 or missing = off): after each shot, once its burst is over
    (`CCircuitDef::GetBurstFrames`, for Merlin's rockets), the unit steps this far back from the target, whether it
    is threatened or not, holds there and turns back in time to be in place when its weapon is ready. It goes
    straight back, else up to 90 degrees to a side, to the first spot it can reach that is no hotter than where it
    fired; with none, or no time to get there and back, it doesn't scoot. The flee still comes first.
  - A heavy in range is shot from a firing spot picked as attack groups pick theirs (`IFighterTask::Attack`,
    `FindFireSpot`, weighted by `quota.attack_spot_threat`): on an arc at 90% of the unit's range facing it, or where
    it stands while at 60-95% of the range, the cheapest by threat and walking distance among the spots it may shoot
    from (`CArtilleryTask::IsFireSpotAllowed`: the rules of a spot it walks to, without the threat of the heavies it
    may shoot now). The pick is renewed every 3 s and when the target moves a tile, so the unit keeps its distance and
    backs off from a heavy that closes in. Before, it shot from wherever it stood. With no such spot it still does.

### Fixed

- **No crash when the first AI of a team leaves while its allies play on (`/aikill`, a resign).** That AI makes what
  the team shares, and the next one took over with every known enemy, allied unit and unit type still tied to the AI
  that left: the game crashed a frame later. They now go over to the next AI, which also gets the values the team's
  maps set on unit types (threat ranges, jump reach, pylons), so enemies first seen after that have a threat range. The
  leaver's unit types stay in memory until the team's last AI leaves, as allies keep some (nearby allied buildings, the
  last seen enemy buildings). Fast units' escape search reads its terrain's slope value from memory, no longer
  through the game's first AI, whichever side that was on.

- **Enemy buildings first seen just started count.** Zero-K keeps a constructor's fresh nanoframe neutral until some
  metal is in it, and an enemy that was neutral at our first sight of it was ignored for the rest of the game: a turret
  (Lotus) a scout saw being started was no threat to anything, even in sight and firing, and such a mex or factory was
  never a target. The mark is now read again while the enemy is in sight or radar, and dropped with the neutrality.

- **A scout back from a cluster attack scouts again.** One lent to a cluster while on a raid stint went back to its raid
  group with the stint forgotten: it raided for good, often alone, without a scout's flee, and no longer counted as a
  scout.

- **A squad with no units left can't read its missing leader in a raid group's update, escape or merge check.** A
  raid group whose units are all on loan to a cluster waits dormant, with no leader. The fight update skips dormant
  groups, and since #325 the update stops when scout stints take its last units. Guards now cover the rest of that
  path anyway: `CRaidTask::Update` returns at once with no leader, `CRaidTask::Flee` gives up, and
  `ISquadTask::CheckMergeTask` finds no merge. The crash they guard against (`CRaidTask::GetFleeHaven` reading a null
  leader) hit 2 of 200 benchmark games on 0369f9e4, before #325.

- **A big static (`builder_jobs.big_assist`) is no longer started a second time beside its own half-built frame.**
  - A constructor could be taken off a Singularity or fusion job in the frame it placed it: by the turret picker, an
    escort, a retreat, going idle. The engine still made the nanoframe, which then matched no job, so it was
    reclaimed as a lost unit. Its site stayed taken, and the job's next constructor started it again up to 700 elmos
    away. Such a frame now goes to the queued job of its type whose site it stands on (or else gets a repair job) and
    is never reclaimed.
  - A constructor within build range of a big job's frame or site is no longer taken off it by the turret picker or an
    escort, and a constructor on a big frame never switches to another job of the same type.
  - A job of ours queued before a frame of its type went up could still be placed beside it: the frame of an ally
    that queued the same type in the same second (seen in a 2v2 test), or ours that lost its job. The job is now
    dropped once such a frame is up, and its builders go to the frame.
  - Escalation mode no longer starts a superweapon or Singularity while one is under way.
  - A big frame or job with none of our builders on it is left out (no help, a new one may start) only in enemy-held
    ground that is also under enemy weapons (threat over 1), as a builder's job pick skips it. Influence alone spreads
    well past weapon reach: a frame dropped out while the new one's site, checked against threat only, went up beside
    it.
  - A terraform's terraunit (nominally 100000 metal) counted as a big static, so an ally's terraform near our base got
    a repair job and drew our builders. It is left out.

- **Nano towers no longer sit out a factory's new unit for about 3 s** (`nano.hand_off`). A factory starts its next
  unit only once the last one has left the pad, often 0.5 to 1.5 s after it finished. In that gap the idle pass gives
  the nanos a 3 s wait, one nano every 4 frames. The new frame wakes waiting nanos (`CFactoryManager::AssistNear`), but
  it skipped any that had started their wait in the last 1/4 s, a limit meant for hits in a fight. Those nanos stayed
  off the new unit for the whole wait plus the idle pass, about 3.7 s, often one or two of a factory's nanos on every
  unit. The 1/4 s limit now applies only to hits.

- **Fixed a crash when wires resigns.** On resigning, every job of the factory, builder and military managers was
  stopped, including jobs that had already stopped and were waiting to be deleted. Stopping a repair job again read its
  target unit, which had died and been deleted already, so a resign within a few frames of a repaired unit dying
  crashed. Jobs that have already stopped are now skipped, and a unit still on one (it joined after the stop) is moved
  to idle before the job is deleted.

- **The commander's plop no longer fails at the start.** The factory site search gave up on a facing when the nearest
  site it found had no room in front of the exit (often because the commander itself stood there), and with all four
  facings failed the plop went to patrol about a random base mid-map, so no first factory came. About 1 start in 3
  hit it on the first try; most recovered, but some never built a factory and lost in 6 to 9 minutes. The exit test
  is now part of the search, which goes on to the next site.

- **A first factory is no longer held back by low income.** With no factory at all, the factory job waited until
  metal income outgrew a caretaker's build power (about 10 m/s) or the 9 to 13 minute switch timer ran out. Now one is
  queued whenever none exists.

- **Fixed a crash in the caretakers' repair job.** It took its target from the friendly unit list, then asked for the
  caretakers' next jobs, which rebuild that list and free the target, and then read the target again. It now
  refreshes the list first, so later refreshes in the same frame don't happen.

- **Melee spread and blasts now reach raid groups on moving targets.** A raid group chasing a moving target
  (`ISquadTask::IsMoving`) sent every unit a direct attack, so its melee units (Pyro, Scorcher, Dirtbag, Flea) all
  walked onto that one target, a moving commander included, and `attack_melee_max` and `attack_melee_blast` never
  applied. Now melee units over the target's cap go to a safe close spot by another enemy there too, and one on a
  blast it outranges attacks it from weapon range (`CCircuitUnit::AttackInRange`) instead of walking onto it.
- **Melee units on a blast no longer stand inside it.** Their normal firing spot came from the fire band, which
  reaches down to 0.6x their range: a Pyro's own spot 150 elmos from a commander (blast 210) passed. Spots inside
  the blast plus the unit's body are left out, and a unit only fires from range when 0.9x its range clears that.
- Debug log (`debug_log`): `MELEE` lines when a melee unit goes to another target over the cap, or fires at a
  blast from range.

- **Raid defence's commander call: only a commander is called, and its stand ends with the call.** The call took the
  first of the builder manager's flee states, which holds every ground builder with the flee on, so a constructor could
  be called and set to guard a mex or solar. And the guard job outlived the call: a builder standing at its job keeps
  it, and the job's timeout only counts while nobody is on it, so the guard went on for good. The call now takes our
  first commander, its job is a stand between the site and the raid (no guard order), and the job ends once its unit
  is no longer called or the call's spot moves (the next pick stands at the new one).

- **Tower jobs are no longer dropped for any threat at their site.** The pick lets a builder take an armed build under
  threat (the turret makes the spot safe), and keeps it out of flee zones only. But the job's next update tested the
  site with `CanReachAtSafe`, which fails on any threat in the threat map, last-known ghosts of enemies long gone
  included, and aborted it. The tower's booking on its defence point was freed, so it came back only when the sweep
  reached its cluster again, and a scored spot that failed twice in 10 minutes was given up.
  `CBDefenceTask::IsReachable` now keeps the pick's rule for an armed tower (`IBuilderTask::IsFightBack`) and a
  builder with the flee on: reachable, and outside its flee zones (`IsTurretJobSafe`, measured as a fight-back job).
  A cornered builder's own tower (`MakeCommDefence`) only needs to be reachable: it stands in the danger by design,
  and the new rule would have dropped it at once and queued it again every 0.5 s. Unarmed builds, and builders with
  no flee state (`retreat.builder_flee` off, flying builders), keep the old test. The build site search keeps a
  site out of flee zones too, and still skips surface threat on its own, so a tower walked into threat stands at the
  nearest clear site. A `TURRET dropped` line now logs every tower job that ends before it starts: the def, its
  spender (`prevent (free)`, `porc`, `cornered`, ...; every tower records it now), where, how long after it was
  queued, and why (called off, the engine refused the build, no site on arrival, unreachable or unsafe with a builder
  still on it, nobody took it in time, or its builder died or retreated). A resign logs one for each open job.
- **Builder jobs keep out of enemy turrets' reach.** Flee zones counted mobile enemies only, so a job near a known
  enemy turret passed `IsCommJobSafe`, and an armed one (which skips the threat test) sent the builder into the
  turret's range. Armed enemy buildings we know of, seen now or not, now count for job tests (pick, walk, radar and
  reclaim spots) of builders with the flee on and commanders, at the same lines as other dangers. No flee runs from
  them, and a flee's end and a morph start don't count them.

- **behaviour.json `limit` counts queued jobs.** A unit type's limit only counted our units (nanoframes included),
  so several jobs could be queued before the first nanoframe stood, and each was built: the Advanced Radar (limit 1)
  went up at the base (`porcupine.base`) and in several porc clusters at once. Now a queued construction job holds a
  slot until its nanoframe is placed, for every limited type a builder makes (the Advanced Radar, superweapons,
  heavy AA, heavy artillery and storage); factory-made units are unchanged. While the radar planner is on, `porcupine.base` also
  leaves its heavy radar out.
- **No crash when a damaged unit stops a morph and has no manager.** Wires 0.1.6 crashed the game (SIGSEGV in
  `CCircuitUnit::IsUpgradable`) when a unit it had sent to morph dropped under half health and had no manager:
  `CEconomyManager::UnitDamaged` stops the morph and offers the unit to the commander morph list, which read the
  manager. A geothermal (no manager) morphing to an advanced geo does this; it was left out of that rule on
  13 November. `IsUpgradable` is now false for any unit without a manager, so nothing else can reach it either.
  Commanders are re-queued for their upgrade as before.

- **Units an ally gives us are counted by the economy again.** Since 11 November (grid links) the economy skipped its
  own created and finished handlers for given units, so a given commander was never queued for its upgrade, a given
  geothermal never morphed, a given factory wasn't its cluster's, and given mexes and energy didn't add to income.
  Given units go through those handlers again, as before; a given consumer is still linked to the grid.

- **Artillery groups shoot any other building before a shut pop-up turret, and nano towers before turrets.** A
  closed Faraday, Gauss, Desolator, Lucifer or Hacksaw takes a third of the damage, yet artillery shot at it like any
  other turret. The pick in range was also order-dependent: builders and the strongest building won only if closer
  than the current pick, so a turret found first stayed ahead of a nano tower behind it. Now the pick in range ranks
  shut pop-up turrets last, then builders (nano towers, factories), armed buildings by power, unarmed ones, no-chase
  ones, the nearest first within each.
  - The AI can't read an enemy's armoured state, so it guesses (`CArtilleryTask::IsPopupShut`). A pop-up turret
    (`CCircuitDef::IsPopup`) is an armed building with `damageModifier` < 1. One under construction is never
    armoured.
    - Desolator and Lucifer open by their on/off switch (`onoffable`): shut while switched off, read in LOS; out of
      LOS they count as open. Low power doesn't armour them (their close stalls while unpowered), so an unpowered
      one, which can't shoot back, ranks as any other armed building.
    - Faraday, Gauss and Hacksaw open to aim: open while an allied unit of a layer it can hit is within its range
      + 64 elmos. They close 2 to 5 s after their last target, under a unit's ~4 s re-pick period.
  - Anti-heavy artillery is unchanged.
- **Regions stay put through a fight: a rebuild for terrain keeps the last build's choices while they still work.**
  With too few regions for `choke.region.min_count`, each rebuild chose afresh whether to keep the merge-1 rebuild
  and which grid to cut by. The grid picked is the first that reaches `min_count`, often just, so a crater that cost
  it one piece moved every cut to the next grid; a region more or less flipped the rebuild and its chokes. Now a
  rebuild for terrain tries the last grid first and keeps it while it still cuts `min_count` pieces, and keeps or
  drops the merge-1 rebuild as last time unless that is more than a region off. The first build, a key set and new
  gating classes choose afresh.
  - Over 5 rebuilds of 8 more small craters each on 60 test maps, a choice changes on 5 to 16% of rebuilds, was 21
    to 40%, and 66 to 83% of the ground keeps its region through all five, was 60 to 78%. The openness band changes
    on 18 of 900 rebuilds, was 25.
  - It never makes fewer than `min_count` regions. Keeping a grid a fresh pick would have made coarser gives 21.5 to
    22.3 regions on average at `min_count` 20, was 20.7 to 21.2; the biggest region is no bigger.
- **Team games: no more towers in allies' bases** (`porcupine.own_clusters` and `porcupine.ally_cover`, both new,
  default true). Every Wires AI swept every cluster the ally team held, each with its own preventive dice and income
  cap, so a cluster got the highest roll and the richest cap among them, inside allies' bases too. Now:
  - Each cluster has one owner for the ally team (`CMetalManager::GetClusterOwner`): the team with the most finished
    mexes there (the lower team id on a tie), kept until another has strictly more or it has none left. A resign or a
    share moves it to the new holder. Only the owner's sweeps, mex chain and sightings put towers there (porc ones
    too); the sweeps skip other clusters without spending a tick. Our geo's vent always counts.
  - The owner answers sightings at every ally's mex in its clusters, not only at its own.
  - The preventive dice are thrown once per cluster for the ally team, so a new owner rolls the same count.
  - A cluster's preventive total is the larger of the towers booked on its points (every Wires ally's) and the metal
    of the ally team's towers within range of its mex points (off-point and human towers; nanoframes and stunned
    ones count), so towers the matrix never booked count without counting any twice.

- **No more shard regions on open maps: the regions made for `min_count` are of a size** (`choke.region.min_share`,
  new, 0.5). With too few regions, the build ran again up to 4 times with `merge` raised to 1 and `min_area` lowered
  to a quarter, and kept the build with the most regions. On an open map with craters (Red Comet) that reached
  `min_count` by keeping every small basin between craters: slivers between two lines and regions about 200 elmos across
  beside ones a hundred times their size, so the grid cut never ran. Now:
  - The rebuild runs once, with `merge` at 1. It still merges across any choke wider than `choke.defensible`.
  - Neither the rebuild nor the grid cut makes a region under `min_share` of the ground per `min_count` region; they
    use that as `min_area` where it is bigger. A first build that already has `min_count` regions keeps `min_area`,
    so pockets behind narrow gaps stay.
  - A grid cut that can't reach `min_count` (a `min_share` above 0.6, or ground in small islands) keeps the grid
    that made the most regions, not the last one tried. With `min_area` 0 and no ground at all, the cut no longer
    loops forever.
  - The cut's grid is now exactly mirror-symmetric: a column whose middle fell on a cell border took the cell to
    its right on both halves, one cell off its mirror. A 256-cell-wide open map cut in two now gives two halves of
    32,768 cells each, was 32,512 and 33,024; on point-mirrored test maps 1 to 2 more points of cells mirror.
  - On a trace of Red Comet: 20 regions of 0.6 to 1.5 times the average, was 25 of 0.03 to 4 times. Over 180 random
    crater maps at `min_count` 12, 20 and 30, the biggest region is on average 1.2 to 1.8 times the average, was 1.4
    to 13 times; the regions under 0.4 times the average left are pockets of the first build.
  - Steadier and faster: with 40 small craters on the 16x16 test masks, 91 to 93% of region ids carry over, was 42
    to 53%. A build with cuts takes 11 ms on 256x256 cells and 45 ms on 512x512, was 22 and 114 ms.
  - The `CHOKE graph` log line says "rebuilt with merge 1.00, min_area ..." when the rebuild was kept.

- **Crash in target claims after a group merged.** A raid or attack group that merges into another is aborted at once
  but deleted only when the staggered fight update reaches it, up to a second later. Until then it stayed bound to its
  target and kept its old leader. If that unit died in the meantime, another group's `IsClaimedByNearer` read the
  freed unit (`CAllyUnit::GetPos`, access violation, seen at 13 minutes on TitanDuel). A fighter task now lets go of
  its target when it ends (`CMilitaryManager::DequeueTask`), a merged group drops its leader, and the claim check
  skips dead tasks.

- **Open maps get at least 20 regions, cut evenly, not along the distance to the walls** (`choke.region.min_count`,
  now 20, was 12). On an open map the first build has few regions, so the build ran again with `merge` raised up to
  1, which splits regions wherever the distance to the nearest wall dips. On Conquest of Paradise that split the map
  in two down its mirror line, then into 37 regions whose chokes ran across open ground at random. Now:
  - A relaxed build still merges across any choke wider than `choke.defensible`, so relaxing only finds the narrow
    chokes the first build merged away.
  - With still too few regions, seeds go on a grid of the map that gets a column or a row finer until there are
    `min_count`, and each big region's cells go to its nearest seed (walking); a piece under `min_area` goes to its
    neighbours. The grid depends only on the map's size and is centred, so a crater moves no seed and a mirrored map
    gets mirrored pieces. The `CHOKE graph` log line and the overlay say how many regions were added.
  - A line between two pieces of one region is a cut (`SChoke::isCut`), a choke as wide as the ground it crosses. It
    counts like any other choke; the overlay labels it `cut`.
  - A crater rebuilds the graph at once only when it joins two regions away from where they already meet, so craters
    on a cut, or widening a choke, wait for the 5 minute terrain rebuild, while a ramp terraformed into a base still
    rebuilds it at once.
  - On synthetic 16x16 masks, `min_count` 20 gives 20 to 23 regions of 1,511 to 3,705 cells, and 98 to 99% of region
    ids and 70 to 80% of choke ids carry over 5 craters. A corridor map still relaxes from 4 regions to 16 at narrow
    chokes, then cuts 4 more. A build with cuts takes 29 ms on 256x256 cells and 130 ms on 512x512.

- **Planner off: no small radar under an Advanced Radar.** `MakeDefence` queued a Radar Tower behind a cluster unless
  another Radar Tower stood nearby; now any static radar whose view holds all of the small one's counts.
- **Preventive towers: the roll is the cluster's total, thrown once.** A cluster's preventive count
  (`porcupine.prevent`) was handed to each of its defence points: every finished mex, sighting and sweep visit gave
  that mex's point the count again, so nearly every mex got a tower. Each re-roll and sighting also threw fresh dice
  while towers are never called off, so a cluster ended with the best of many throws. Now the count is the cluster's
  total over its mex points (towers already there count, porc ones too; a vent's point is still its own), and each
  cluster keeps the dice of its first roll, so the count only moves with the chance (the mex share). The PREVENT log
  line shows the dice.
- **Turret budget: a lost tower pays back only what it was charged.** `porcupine.budget.loss_refund` paid 2x the cost
  of any lost armed defence, free preventive towers included, which pushed the account past its cap and funded
  porc and picker towers. Now it pays loss_refund x what the account charged the tower's job; a free tower pays
  nothing.

### Added

- **A strategic controller picks where ground attack groups go when nothing is near them (`quota.strategy`, new;
  shipped `"enable": true, "log_only": false`, missing = off; needs `attack_balance`).** Every 2 s it races travel
  times on a coarse grid (128-elmo nodes per movement type, cliffs and chokes kept, threat as a route price) to find
  where groups cover our assets or catch the enemy's, then recruits just enough groups to each objective to win there:
  - **Value:** our side is everything no controller on our team moves (ours and allies'), plus the free mex spots on
    our held ground at a mex's cost; the enemy's is every unit and building. A mex of either side also counts a
    minute of its spot's income, as raid defence counts it. Each side is grouped within 800 elmos by metal; a cluster
    stands at its member nearest its metal-weighted centre, so a strike on a moving army doesn't jump across it. Enemy
    blobs are their armed ground mobiles per movement type, with threat-weighted speed and range. Out of sight, enemy
    mobiles fade by `enemy_half_life`; buildings stay in full, as the balance counts them. Enemies raid defence or set
    piece answer are left out. Each group's map reads its own threat layer (amphibious or surface, squad or plain, as
    its own checks do) and stops at 60 s of walking.
  - **Objectives:** the peaks of a race map (each node scores the value of our clusters it covers, by the share of their
    threat a group from it beats there, x `cover_weight` on the army ratio (0.5 at even armies), x up to 1 +
    `choke_bonus` on the traffic field's approach, plus the enemy value it reaches first), and a strike on every enemy
    cluster, worth its metal x `strike_weight` (8: the gain is per second of walking, and a strike's walk is about 4x a
    position's).
  - **Hold test:** attack_balance's force model and lines over arrivals: turrets and aircraft from the start, allies
    and our turrets in range at 0.75, each blob from its arrival + `delay_sec` (5) weighted by max(0, 1 - t / 30 s),
    each recruit in full from its arrival; the enemy must stay under the line from the first recruit's arrival on.
  - **Recruitment:** greedy: for each objective, the nearest free groups that pass the spot check (pick allowance, avoid
    zones, our ground only while the group's own targets are, the objective it holds with the current target's margins
    on ground and threat, not where its own route was just refused) until they hold it, leaving out the groups that
    would lose there before any other could come to help; the best value / sum of (travel + 10 s) is committed, the
    clusters it answers are taken: ours a position covers, and a strike's own. An enemy cluster a position only reaches
    counts for no other position, but may still be struck (the group there fights only within the cap). An objective
    none hold is closed for the cycle. Held objectives use the keep line and gain x1.25; commitments last 10 s unless
    the keep line or the spot check fails. A strike within 800 elmos of last cycle's is the same one (a cluster's centre
    jumps as units join or leave), and so is a peak within `peak_radius` of a held position. Fleeing groups are left
    where they are.
  - **Groups:** a group holding an objective searches targets only within `cap` (1000; current target to 1.25x, contact
    always), walks to its objective with nothing to attack and stands there (its route kept while a strike's objective
    drifts under 10% of the way, as a route to a group is), and joins only a group holding the same one or the attack
    rally's host; groups with none (new production too) may join it and take its objective. Groups with none keep
    today's behaviour otherwise, and those under the `quota.attack` floor never get one: they reinforce an army.
    Protect, set piece, the attack rally, cluster loans and the group's own balance flag come first. Allied CircuitAIs
    share their commitments: the one with the lowest AI id plans as if alone, and each other plans around those before
    it (each cycle reads the boards of the cycle before, so two AIs reading each other would drop and retake a shared
    cluster together).
  - **Logs (debug_log):** `STRATEGY` lines for every commitment, switch and drop with its hold margin, groups their
    balance flagged after committing, a cycle summary with each stage's time and the groups on positions and on strikes,
    and a minute summary with the group-cycles spent defending (a position worth more for what it covers of
    ours) and attacking (a strike, or a position worth more for what it reaches of theirs); peaks and objectives are
    labelled on the map. The `THREAT` minute line gives the threat map's wait on the work queue, behind the controller's
    jobs among others. With `log_only` it logs what it would do and gives no objective, so groups behave as before.
  - **Cost:** a movement type's grid is rebuilt only when a terraform changes where it can go (its areas), not on
    every crater. Nothing past the group list is gathered while no group is free and nothing is committed. Target maps
    are built only from clusters that count (none from ours no enemy blob reaches).
  - **Overlay:** `choke_overlay grid` draws the controller's grid: red where two neighbouring cells have no link,
    orange crosses on the nodes of split cells.

- **Raiders and scouts stop fleeing from enemies that can't reach them in time (`quota.flee_reach`, new; shipped
  `"mode": "on"`, missing = off).** The threat map draws a mobile enemy's threat a little past its range in every
  direction, so raid, raid defence and scout groups fled from enemies that were walking away, slow, stuck behind a
  wall or cliff, or facing the wrong way. Now a group's escape check leaves out an enemy whose time to fire on the
  group's nearest unit is at least the group's reaction time (+ `grant_sec`, 0.2 s, for an enemy not already left
  out, so the answer doesn't flip each check):
  - **Time to fire:** the distance less its range (its height above us, a jumper's jump whether ready or not, and a
    commander's fitted weapons included), 32 elmos (+64 on radar only), its speed over the last staleness of its
    position (0.2 s), and our own closing speed over a check's gap plus our turn radius (both doubled for hovers), over
    its speed. Speeds read in LOS: a slow never counts below 1 x, a commander's module speed counts.
  - **Reaction time:** the gap between checks (`poll_frames`, 6, while the group holds a discount: the military
    manager polls raid, raid defence and scout groups holding one, and they flee at once when their danger turns on)
    and the time the group's slowest turner needs to turn round.
  - **Round structures and terrain (`terrain_search`):** where the straight line from it to us crosses a cell it
    can't walk (a 16-elmo grid of our, our allies' and seen enemy structures' solid yardmap squares, and its slope and
    depth limits, read from the terrain manager's maps; open near a terraform unit seen in the last 10 s), a grid
    search finds the shortest way round to firing range (a lower bound: octile length / 1.0824 less a cell). Not for
    jumpers. At most 8 searches a frame per AI; each answer holds 0.5 s.
  - **Its turn (`turn_credit`):** an enemy in LOS moving at over 40% of its speed on a heading held for a moment
    (within 20 degrees of a sample 4 to 45 frames old), not a hover, gets the time its turn toward us takes less the
    most it can close during it (reversing first past 90 degrees, at a third of its speed).
  - **Never left out:** enemies as fast as `catch_ratio` (0.95) x the group's slowest unit, unknown radar blips,
    fakes, statics, aircraft, `never` types (Jumpsumo), anything out of LOS and radar, a commander seen only on radar
    or with its weapons unread, and an enemy that hit the group while left out (for 5 s; the group checks again on the
    next frame). Aircraft groups don't use it.
  - **A way out (escape cone):** the group's units in clusters (128 elmos) each cast 9 rays from the unit nearest a
    left-out enemy, 22.5 degrees apart within 90 degrees of the way to its haven, for `cone_sec` (3 s) at its speed.
    A ray stops at the map edge, a cell we can't walk, or a point a remaining enemy (statics, slow mobiles, the
    left-out ones, fakes and blips) can fire on before we get there. Every cluster needs a run of open rays
    `cone_min_deg` (90) wide (45 to keep one), or nothing is left out.
  - **When the discount lapses** into danger, the escape moves at once along the middle of the most exposed cluster's
    widest open run (`cone_sec` at its speed), until the escape path arrives.
  - **Keeping a fight:** a raid group's current target (the flee grace's check and the next pick) leaves out the
    left-out enemies that can't fire on our firing spot (our range short of it) before we get there, kill it at the
    group's dps and turn.
  - Switches, all off: `soft_flee` (a lapse's escape doesn't block the raid spot, and the target may be taken again,
    twice in 30 s), `path_ahead` (the path-ahead check leaves them out where they can't fire by the time we arrive),
    `scout_ring` (so do a scout's flee spots). `"mode": "log"` works it all out and logs it without applying it.
  - **Log:** `FLEE_REACH` every 60 s beside `RAID`: danger checks with an enemy to leave out and how many it took out of
    danger, enemies left out on the straight time, after their turn and round terrain, evaluations the cone
    cancelled, enemies too fast, polls, terrain searches (average and slowest ms) and those skipped at the cap, and
    episodes (danger left out until the flee or the danger ended): metal dealt and taken, units lost (to left-out
    enemies), and how many ended in a flee.
  - Raid defence's `riot_ignore_raiders` and `siege_zero_dist` now take an enemy's threat off as the threat map drew
    it (where it stood at the draw), not from where it is now, which could take off more than was drawn and hide
    another enemy's threat. The flee check never takes an enemy off twice.

- **Spiders prefer small local ridges (`spider_high_ground`, new; shipped 0.2, default 0 = off).** All-terrain units
  (spiders and Weavers; not amphibious or suicide units, so not Imps) route over ridges where it costs little:
  a path cell whose mean height stands 40 elmos or more above the ground about 256 elmos around costs up to this much
  less (flat ground costs as before, so open-ground searches are no slower), on every route. Their slope cost uses the
  cell's mean slope instead of its steepest, which matches the engine's uphill slowdown and keeps a ridge's flanks from
  outweighing the ridge. Path straightening for them compares summed costs, so the first waypoint doesn't flip as a
  unit steps on and off a ridge. Move orders go to the crest of ridge cells (the path itself is unchanged, so
  formations aren't affected), and firing spots prefer ridges and move up to the crest of their cell when still in
  range. Prominence is recomputed over the whole map after terraform.

- **Raid defence can end at a game time (`quota.raid_defence.max_sec`, new; 0 = no cap, shipped 0).** It switches off
  for good once the ally team's finished mexes reach `mex_share` of the map's spots or the game time reaches
  `max_sec`, whichever comes first. The `RAIDDEF over` log line says which.

- **A unit type can be kept out of raid defence (`"attribute": ["no_raid_defence"]`, new; none by default).** A type
  with it is never a picket, converge or recruit, and is never anchored at a site as a riot (as a solo hunter it still
  hunts).

- **Scouts raid for good once they find prey** (`quota.scout_to_raid`, shipped true, default false). Any unit on a
  scout task that is armed and on the ground (a raid stint's gate: dedicated scouts such as Dart, Flea and Kodachi,
  and raiders on scout duty such as Glaive, Duck, Bandit and Dagger; not the bombs, which have no weapon, nor air
  scouts), that has an enemy building in its own LOS radius and in LOS, which it can hit and reach, and that no armed
  enemy reaches (no plain-view threat on it), joins a raid group of its own on its next update, as a raid stint does
  but with no stint: it never goes back to scouting (until a new task is made for it, e.g. after a retreat). A
  raider on scout duty frees its scout slot, so the next such unit to get a task becomes a scout. Not while fleeing.
  The `SCOUT ... raids for good` debug line names the unit and its prey.
- **A unit can be a riot for raid defence (`"attribute": ["solo_hunt"]`, new; none by default).** A unit with it is a
  `quota.solo_hunt` hunter whatever its role, so raid defence uses it as a riot: it anchors at a site, its plain power
  comes off the reserve's target, and it is never one of the reserve's raiders (nor counted for `min_share`). It needs
  the `quota.solo_hunt` block (with `roles` [] the attribute alone keeps the hunt on); after the mex switch it fights
  as its main role.
- **A slow AI frame names itself in the infolog.** In a release build each timed part of the AI (the events, the
  managers' updates, `Update`'s ally team, scheduled tasks and unit actions) that takes 50 ms or more logs
  `SLOW <ai> | <ms> ms | <part>`, and each fight task whose update takes 50 ms or more logs its fight type and size
  (`CSlowScope`, `CMilitaryManager::UpdateFight`). A frame where the AI's events took 50 ms or more in all logs
  `SLOW <ai> | <ms> ms | frame <f>: <n> events, most of topic <t> (x<k>)` (topics as `AISEvents.h`), which catches
  many quick events as well as one slow one. Nothing is logged while the AI keeps up.
- **Raid defence** (`quota.raid_defence`, new, on in behaviour.json: `enable`, `roles` ["raider"], `enemy_roles`
  ["raider"], `mex_share` 0.33, `margin` 1.3, `max_share` 0.6, `post_min` 1.25, `react_sec` 8; `quota.protect` now
  on too). Early in the game a share of our raiders defends our mexes, constructors and factories, sized by the
  enemy raider threat on our ground, and everything else raids as before. Off for good once the ally team's finished
  mexes reach `mex_share` of the map's spots (every defence group goes back to raiding).
  - Measure (`CRaidDefence`, once a second). Enemies of `enemy_roles` on our ground (ally territory, or our held
    ground once the choke map is ready, while seen there; counted until 5 s off it or out of sight), seen in the last
    20 s and fading after, at their threat x `raid_thr_mod`, an enemy commander too beside them, grouped into blobs
    with the threat map's count bonus. A blob is an incident, tracked by its members (a pair keeps its identity while
    it shares half of the smaller one's members, the most shared first: a raid we cut down stays the same incident).
    It counts when our raiders can reach it and an undefended asset of ours is within `protect.zone` of it: a mex
    cluster is defended once our and allied ground turrets covering its weakest mex match the biggest raid blob seen
    (Bmax, a decaying peak never below one enemy raider), undefended again below 0.8x or when one of those turrets
    dies; factories the same; and every asset in a pocket whose entrances the army holds. T is the counted
    incidents' threat (one in a no-go for 45 s counts half), the reserve's target D = `margin` x T, at most
    `max_share` of our raid groups' strength, and for 60 s after a wave at least `post_min` x one enemy raider at the
    biggest post.
  - Reserve: raid groups that wait instead of roaming (`CRaidDefendTask`, a new task type built on the raid group
    through hooks, so target pick, fight check, escape, scoots, regroup and threat-aware routes are the raid group's
    own). Up to 6 posts, one per pocket (choke map) of undefended mexes or factories, at its busiest entrance's hold
    spot when it has 1 or 2 and no threat reaches it (kept there while the threat stays under the post's need), else
    at their centre (open-ground clusters within 15 s of a post join it); posts share min(D, `margin` x the biggest
    blob) by value, each at least `post_min` x one enemy raider. Every post keeps a threat-aware travel map
    (`CTravelMap`). Recruit while R < 0.8 D: a new raider at once, unless it takes a free guard slot; after 2 s, raid
    groups within `protect.respond_sec` of a short post, even mid-fight, and calm ones anywhere on our ground (a whole
    group up to 1.5x the shortfall, else its nearest units; never one fleeing or committed by protect). Release calm
    groups to raiding once R > D / 0.7 for 5 s, never below D, not to be recruited again for 30 s. Every 5 s a calm
    group a post can spare moves to a short post. Raider guards (`guard.summon`) stay on, and pick new raiders first.
  - A defence group takes new targets on our ground within `react_sec` of its post (by its travel map) or in
    contact, keeps its target out to 1.5x that on any ground, prefers enemies that just hit our assets, never joins
    a raid rally or chases, waits at its post (a small patrol) with no path queries, merges every few updates while
    it waits (only with groups of its post or of its protect commit), escapes to the nearest post no more threatened
    than its haven, and judges with `thr_mod.distance.raid_defend` (new; missing: the raid curve). Raid and defence
    groups respect each other's target claims.
  - Response, through `quota.protect`: each counted incident is a ward of its own (never a member, so a base doesn't
    chain into one ward). Its goal is the first undefended asset within 600 elmos of the blob's track ahead (else the
    nearest), switched only after 3 s or when gone; its danger the blob (on our groups' measure: no `raid_thr_mod`,
    no count bonus) or the force balance at the goal, the larger; its time to death the goal's damage rate. It ends
    3 s after its incident. Defence groups answer within 1.5x `respond_sec`. In a no-go with a gathering post (a post
    near the goal with no threat, else a spot with none stepped back from the blob; the last one is kept 3 s) its
    committed groups (defence, raid, attack and gathering groups) stay committed while in reach, and wait: at the
    post, or where they are once in the fight or no farther from the goal than the post. Attack groups only fight
    back on the way, gathering groups leave as groups at once. It goes only once the go line has gathered, so they
    set off together. Concede and ambush: when no committed group reaches a dying goal in time, that asset is given
    up for the next one, if there is one (not for a constructor, which flees).
  - Protect picks now go by threat-aware walking time for every ward (commanders too): the length of the cheapest
    route on cost maps with threat as a cost (`CMicroPather::MakeCostMap` records it), at the group's speed, from the
    goal (a raid's gathering post in its no-go, reading that post's map when it has one), one per movement type
    among the groups in reach, made again every 3 s (10 s in a go) or once the goal moved 200 elmos (at most every
    2 s). A ward's first pick waits for its maps. `PROTECT go` / `nogo` lines log that time against the straight line.
  - Fleeing constructors may run to posts holding defenders, so the raiders chasing them meet the defenders.
  - Logs: `RAIDDEF state` every 10 s while there is something to show (T, B, Bmax, D, R, clusters, posts, incidents
    and their goals), `RAIDDEF recruit`, `move`, `release`, `concede`, and `RAIDDEF minute` (metal lost to raiders,
    raiders killed by defenders, kills off our ground, the share of raiders defending). Raid incident wards show as
    `[ward N: raid #id on <goal>, value m]` in `PROTECT` lines.
  - Known limits: travel maps are made for one movement type per post (the most common among our raiders; others
    read the straight line), and the posts' spots are chosen for that type too.

- **Fighting jumpers and kiting Jack** (`quota.jump_land`, `quota.jump_threat`, `quota.kite`, new attribute `kite`).
  - Jump tracking (`CEnemyUnit::UpdateJump`). Zero-K keeps `is_jumping`, the jump's goal and (but for Detriment) its
    reload private to the jumper's team, so an enemy jumper in LOS is seen in flight by its height above the ground
    (over 20 elmos). Its landing spot and frame are worked out once from the velocity the jump gadget sets each
    frame: horizontal speed v gives the jump's length (L = 2rh / sqrt(1 - r^2), r = v / jump_speed, h =
    jump_height), vertical speed and its height above the landing how far along the arc it is (first as if it lands
    level with the ground under it, then again from the height of that spot, as the gadget aims at the ground there).
    A height that doesn't fit the arc there (a unit walking on freshly raised ground) is no jump. Up but off a jump's
    arc (carried by a transport, thrown) it isn't taken as jumping until it's seen down or out of LOS, so a transport
    slowing down to drop a Jack doesn't read as a jump that used it. Out of LOS a flight ends when the guess says.
    Reload: `jump_reload` from the landing (none with several `jump_charges`: Detriment); a jumper never seen jumping,
    or whose flight turns out off the arc, counts as ready, the safe side. Checked offline against a port of the
    gadget's arc: Jack lands within 5 elmos of the guess on average (19 at worst, on long jumps to ground 100 elmos
    higher or lower), Detriment within 8 at worst, Skuttle and Jugglenaut (flat, fast arcs) within 19 on average and
    about 70 at worst (a full-range jump with that height change).
  - `jump_land` (default true): while it flies, the jumper's fight position (`CEnemyInfo::GetFightPos`) is its
    landing spot. Firing spots, the fire band, the target's tile (so take-off re-orders units at their next update),
    `IsOutOfReach`, melee picks (`AssignMeleeTargets`), reload scoots and its threat on the threat map
    (`AddEnemyUnit`, and the single-enemy `GetThreatAt` that `GetTaskThreatExcl` subtracts) all use it. LOS, routes
    and orders keep its real position. In flight it moves at its walking speed for the threat map's slack and for
    `IsRunningAway` (`GetGroundSpeed`), so a jump away isn't read as a run.
  - `jump_threat` (default 0.5; per unit `jump_threat` for one type): while the jump is ready, that share of the jump
    range is added to its weapon range on the threat map, before rounding to squares. Jack: 5 squares (about 320
    elmos with slack) to 8 (about 512). Readers of the per-enemy range (threat layers, anti-heavy stand-off) follow.
  - `kite` (default 0.85, 0 = off) with the new `kite` attribute (on `jumpassault`): every ranged unit that fights
    from firing spots (not melee units, aircraft or mobile bombs) keeps out of 0.85 x its own range of each kited
    enemy in LOS, whatever it targets. No firing spot inside such a disc or with a walk through one (a walk out of
    one it stands in comes no nearer than 0.9 x where it starts). A unit, escorts too, whose spot or walk there is
    caught by a disc is re-ordered at the next task update (`IsKiteRespot`). With no spot clear of the discs it
    steps out to 0.95 x its range from that enemy (straight away, then 30 and 60 degrees either side, the first safe
    one with a direct walk; with none safe, a hold if it is safe where it stands, else the least dangerous step) and
    fights from there without chasing (`FireSpot::KITE`); outside them it holds. A jumper in flight gets the threat
    map's speed slack of its walking speed, not the jump's. On a kited target, spots go on a ring
    at 0.95 x range and the fire band reaches the full range, so a unit Zero-K's own skirm keeps at the edge of its
    range is no longer pulled back in to 0.9 x range.

- **Artillery and anti-heavies flee melee mobs** (behaviour.json per unit `flee_thr_mod`, new; Dirtbag 0.5). A mob
  of ~33 Dirtbags (`thr_mod` 0.1) weighed about 8, so any escort of 18 called the flee off while the boxes walked in,
  surrounded the unit and killed it; nothing shot them (anti-heavies hunt heavies, attack groups rank Dirtbag last by
  its `target_dist_mod`). An enemy type's `flee_thr_mod` replaces its `thr_mod` in the artillery task's flee and
  firing-spot danger zones and in anti-heavy squads' flee and pick zones (`IFighterTask::GetFleeThreatOf`); the
  threat map, routes, attack groups and the force balance keep `thr_mod`. The mob now weighs about 40, so the unit
  runs to the army unless about 50 of cover stands by; a lone Dirtbag (1.2) still doesn't move it. A running flee
  (artillery, anti-heavy and anti-air squads) now needs cover past `attack_keep_threat` x the threat to stop, so a
  mob right at the line doesn't flip it every update.
- **Protect against rushes on commanders and protected groups** (`quota.protect`, new, off by default: `enable`,
  `zone` 1200, `keep_sec` 12, `respond_sec` 12, `go_ratio` 1.0). When a commander's seen danger within `zone` beats
  its own power, or it takes damage, or seen bombers within `zone` heading for it beat its anti-air bubble, one central
  go or no-go decides once a second for every group that can reach it, so they commit together or not at all instead
  of each judging the fight alone and trickling in.
  - Wards: every commander of ours (each one, not only the last built, and on after one dies), and anti-heavy squads
    (not flying ones) and artillery tasks holding a unit with the new `protect` attribute (none by default). Those
    within 600 elmos of each other are one ward until 800 apart, worth their summed metal cost. A group ward is on
    while the force balance's mobile enemies at it outnumber it at `attack_balance.ratio` (1 if off), or on bombers.
    Our army nearby counts, so the army isn't held at its artillery, but not the groups the protect sent there,
    which would end it as they arrive. It has no meeting point and no time to death. Each ward and side has its own
    go.
  - The pick: a go keeps its groups; then groups go to the ward with the best value / (travel sec + 3), wards in a go
    first. A ward in a no-go still under its go line after the pick hands its groups back, the lowest value first,
    so two wards don't split the same groups and both stay out; those handed back then try alone, the highest value
    first. A group latched to a go and not yet present moves once to a ward scoring it twice as high that is in a
    go (or can go now and reaches its go line with it), if the go it leaves stays above its keep line (`PROTECT move`). Merged wards keep the one in a go, else on, else the oldest, so a
    commander walking past its artillery keeps its protect. Every `PROTECT` line names its ward.
  - Danger, in two sides answered together. Ground: the commander's danger list without its gunships, or the force
    balance's enemy force at the commander (mobiles by how soon they can shoot it, enemy statics by their cover
    falloff) without its aircraft, the larger. Air: the list's gunships and the bombers. Bombers count when seen
    with a ground weapon, their track passing within 300 elmos of the commander (or they hit it in the last 5 s), held
    5 s after, at their threat before `thr_mod`. The bubble: the commander's own power if it hits air, and the anti-air
    turrets covering it. The ground side counts the commander and ground turrets; the air side anti-air turrets, and
    the commander if it hits air.
  - Commit, go and no-go by side, each on its own: ground sends attack, raid and gathering groups, air sends anti-air
    groups (flying ones included), those that reach the commander within `respond_sec` (or its time to death) and
    aren't fleeing or fighting elsewhere, soonest there first, until groups + commander + turrets reach 1.25x the
    side's danger (`go_ratio` + 0.25 if more). Go at `go_ratio` with one group at least (0.6x once cornered or
    paralysed), no-go under `go_ratio` / `attack_keep_threat`, 5 s per state at least. The ground side's ratio also
    counts the gunships the air side leaves unanswered (its turrets, the commander, and its groups in a go), so ground
    groups don't walk into gunships no one shoots, and the commit counts them too, up to the ground danger again
    (they shoot the ground groups as well; gunships alone, or far past the ground part, pull none in). Bombers don't
    count there (one pass). A committed group that flees still counts for keeping a go, not for starting one, and a
    committed group 1.5x `respond_sec` of travel away is dropped.
  - On go, committed groups leave rallies and guard pulls, merge only with each other, head for the commander, take
    the commander's attackers first and within half the zone of it (kept to 0.625) judge with the strength present
    there for their side. Ground groups take only enemies in the zone; anti-air groups count the commander as a leash home point
    and wait beside it with nothing to shoot.
  - Meeting point: a spot 100 elmos behind our or allied turrets near the commander, away from the danger, where they
    hold the danger with it (the ground side with the gunships its anti-air turrets leave; with no ground danger, the
    air side), reached in time and safe to flee to; kept while they hold 1 / `attack_keep_threat` of it.
    The commander flees there and stays; cornered there, it ends its flee and builds its defence. Its flee ignores
    planes, so bombers alone don't move it.
  - `PROTECT` log lines on start, `go (ground)`, `go (air)`, `nogo (ground)`, `nogo (air)` and end: the start line
    gives both sides' danger with the gunships and the bombers' count, a go or nogo line its side's ratio, sums and
    unanswered gunships, the end line the goes per side and the highest aircraft share.

- **`plant` unit attribute: stay put next to targets and anti-heavies** (Crabe has it). A unit with it never moves
  (move, fight, jump, gather and orbit orders are dropped, retreat included) while an enemy in LOS that it can hit is
  within its weapon range and is its target or armed (threat, not being built, paralysed or disarmed: a mex, wall or
  nanoframe doesn't pin it), or an enemy of a `plant.threats` type (new: the anti_heavy types and Phantom) that can
  fight, seen within `plant.keep_sec` (new, 10 s; a cloaked Phantom between shots), has it within its weapon range
  from where it was last seen. Ranges reach the other unit's edge (its radius added). On planting it gets a Stop and
  hold position, and its task orders it again: an attack on an enemy becomes ZK's set-target, which never moves, so
  the AI still picks what it shoots (Crabe curls up). Squads don't release a planted unit as stuck (regroup and line
  formation watchdogs). It unplants `plant.hold_sec` (new, 2 s) after the reason last held: the type's move state
  comes back, the set target is cleared and its task re-sends its orders at once. Checked every 8 frames.

- **A dedicated AA turret picker with its own budget** (`aa_turret`, new block in behaviour.json, on). While on it is
  the only route that queues anti-air turrets: the porcupine lists' AA slots, the base timetable's AA entries and the
  build chain hubs' AA steps are skipped, and a flier sighting no longer gets a `prevent_air` Picket. Every 10 s it works out a budget: target =
  enemy air metal x `factor` (0.25) / our team's players that still have units, net = target - our AA metal (our AA
  turrets, our AA jobs not started, and half the cost of our mobile AA within 1500 elmos of our base, the most of it in
  the last 60 s). Enemy air is
  every known flier but an `ignore_air` list (fighters, scouts, transports, air constructors), so Blastwings count.
  Once net covers a tower, it scores spots around the ally team's buildings: the value a tower would protect (cost x
  the new per-unit `aa_value`: mexes 2, fusions, singus and factories 1.5, storages and radars 0.5), discounted
  for AA already covering it, must reach its cost; the spots are ranked by that value, the allied ground turrets
  covering them (`umbrella`), the enemy's or our choke line (`line`) and the walk from our nearest constructor. Each
  tower type is weighed by how it suits the enemy's air (`mix` curves over the enemy fliers' cost), and the best
  value per metal wins; a dearer winner is saved for only while enemy air keeps rising fast enough to pay for it
  within about a minute, 60 s at most. The job is an exact-spot job any constructor may take, HIGH until begun, dropped
  on arrival if ground threat reached the spot; a job dropped before it began masks its spot. It never cancels anything, so the AA follows the peak of enemy air. No
  enemy air, no AA turrets. Logs: `AA BUDGET` once a minute, `AA TURRET` per decision. A missing block (the
  `previous` profile) = off, and the old AA routes as they were.

- **Factories order some units in batches at higher income** (`batch_curve` per unit in `behaviour`, new). Once a
  factory rolls a type with a curve, it orders it batch-size times in a row: size from `[[<income>, <size>], ...]`,
  interpolated, rounded, at least 1, income as `income_tier` reads it. The size is fixed when the batch starts; the
  rest of the batch skips the rolls and keeps the first order's priority, and ends early if the type can't be built.
  Light raiders (Glaive, Bandit, Scorcher, Dagger) ship `[[24, 1], [60, 8]]`. Missing = one at a time
  ([#181](https://github.com/tellistone/CircuitAI-wires3/pull/181))
- **Scouts go for undefended enemy mexes, and spread over them** (`quota.scout_spot.mex`, shipped 1.0, default 0 =
  off). A metal spot with a known enemy mex (finished or being built) scores a bonus of `mex` x the spot's stale term,
  so a mex seen a moment ago gets none and a scout doesn't bounce between known mexes. No bonus if a known enemy
  defence covers the mex, if another scout is heading to any spot of its metal cluster, or if the spot was given up on
  for danger lately (its 10 s block plus `claim_time`). Only scouts that can hit land targets get it. A scout's claim
  on its spot is now renewed while it is not fleeing, until it picks again or leaves scouting (it ran out 20 s after the
  pick, even mid-trip).
- **Raid groups go for undefended enemy mexes too** (`quota.raider_spot.mex`, shipped 1.0, default 0 = off): the same
  bonus and rules as the scouts', with "another raid group" for the cluster rule. A group's claim is renewed while it
  has a spot and isn't fleeing (on the way, regrouping or fighting there), by spot rather than by leader, so a new
  leader takes it over at once. A group's escape now blocks its spot for 10 s, as a scout's flee does. Scouts and
  raid groups spread only among their own kind: a scout and a raid group may go for the same cluster.

- **The creep: turrets walk out along our line's chokes, up to just outside the enemy's static range**
  (`turret.creep`, on by default; new `CCreepPlanner`). Our turrets stayed where they were first placed, often far
  back. Now, once a second, along the choke analysis:
  - Lanes: the live chokes of our current line, highest `CFrontline` rank first (it now runs while the creep is on).
    Each heads for its outer region's choke nearest the enemy's held ground (its centre if it is all they hold),
    kept until another is 20% nearer, into enemy-held ground too, stopping at their turrets' range. A finished ground defence by the target claims the lane:
    held ground turns the region ours and the line, and the creep, move on to its exits. It starts from a first
    ground turret another caller built.
  - A step: from our ground-hitting turret nearest the target in the lane's two regions (else anywhere), only if it
    brings us nearer the enemy; `turret.creep_step` (0.7) x its range through the lane's gap, then toward the target,
    landing on it once within one; pulled back to a half, then a quarter, out of every known enemy static's range +
    `turret.creep_margin` (64). The picker searches half a step about its end, so it lands ahead. Light defs on
    the way; the unlocked tiers too only at the enemy's line (onto the target, or pulled back by their range). A job
    of ours already there, by any caller, goes up to NORMAL priority, never doubled; an ally's turret being built
    there takes the step.
  - Rests: `turret.creep_losses` (2) of our turrets lost in the lane, or two failed steps within 2 minutes (no spot,
    or dropped on arrival), rest it 2 minutes, doubling up to 16 while it keeps failing. A step's end under threat
    only waits.
  - Steps as jobs: up to `turret.creep_builders` (1) steps queued or under way at once, plus one per
    `turret.creep_income` (30) metal/s, and one at a time in a lane. Each is a picker turret about the step's end
    (`turret.creep_radius`, 250) queued at HIGH for any constructor looking for work to take, only while one that
    can reach it is within the HIGH travel cap (`economy.builder_jobs.travel.high`); nobody building is pulled off.
    Once begun it builds at NORMAL (HIGH with enemies near). A job whose builder dies stays queued for the next; one
    nobody is on for 30 s is refunded if not started, and its lane waits 60 s. A lane takes an order at most every
    `turret.creep_interval` (10) s. It shares the turret account: it needs
    `turret.creep_budget` (0.5) x the dearest def it would choose from there and is charged the full cost (the
    `creep` spender).
  - The picker's threat rule for a creep order, at the order and on arrival: no spot inside any known enemy static's
    land range + `creep_margin`; mobile threat passes only where our guns' power covering the spot exceeds it.
  - A `CREEP` log line each minute with why lanes were skipped; all keys settable with `choke_overlay set
    turret.<key>`.

- **Turret picker: three more callers, and a longer near-enemy reach.** Under the same gates as the near-enemy
  caller (free mobile ground constructor, cooldown, no metal stall, the turret account, one order a second,
  helping a turret already within `turret.radius`), a constructor now also orders a turret when it is within
  `turret.short_choke_reach` (600) of a short choke of our current line (`turret.short_choke`); within
  `turret.enemy_line_reach` (800) of a choke of the enemy line (`turret.enemy_line`; the turret account need hold only
  `turret.enemy_line_budget`, 0.5, x the cost, though the full cost is charged), both centred on the nearest
  such choke's gap and only for defensible chokes that are settled and free of enemy artillery (as the picker's C);
  or within `turret.artillery_reach` (600) of our artillery shooting a target in its range or of an anti-heavy
  squad engaged with a unit in range of its target (not mines or aircraft; anti-heavy only against a building),
  with no ground-hitting turret within `turret.defended_radius` of it, centred on the artillery or the squad's
  leader (`turret.artillery`). Away from the constructor, it only helps a job within `turret.radius` of itself
  too. All on by default. `turret.enemy_reach` goes from 600 to 700. The short-choke caller reads the frontline's
  short chokes, so those are now computed whenever it is on (the enemy-held rankings only while the overlay is);
  the choke callers ask for the choke analysis once a constructor could order.
- **Radar planner: the Advanced Radar.** With `choke.radar.enable` on, the planner now builds `staticheavyradar`
  (`choke.radar.heavy`) once the ally team's metal income reaches `choke.radar.heavy_income` (40 metal/s), where one
  would add `heavy_min_gain` (15%) of the map's weight and stands `heavy_depth` (1500 elmos) from enemy ground. Not by
  a commander; one job per AI at a time; rebuilt 90 s after a loss, with losses within 1500 elmos counting against a
  spot. Its two-tower build_chain hub moved from `big_gun` to `radar`, so it now fires for it. Build-chain hub `radar`
  steps (`choke.radar.chain`) go through the planner: skipped where covered, placed at the best spot near the offset,
  or built as the heavy with `"upgrade": true` (set on the big guns' and the nuke's hubs). While the planner places
  it, the porc lists leave the heavy out.
- **Radar planner: coverage is finished radars plus live radar jobs.** Every active radar job of the ally team's AIs
  (the planner's, a hub's) covers its view until the job ends, instead of for 90 s, so a slow LOW job keeps its area;
  a nanoframe whose job was dropped no longer holds an area dark, though it still keeps radars 500 elmos off.
- **Escalation waits for game time** (`escalation.since`, default 480 s): escalation mode can't turn on before
  8 minutes of game time, whatever the army ratio, enemy tech and terraform checks say. 0 = from the start.
- **Turret budget multipliers by map size and map control** (`porcupine.budget.map`, `porcupine.budget.mex`): the
  account's fill rate (and so its bank cap) is also multiplied by a curve of map area per player on our team (as
  `prevent_map`, fixed for the game; default `[[64, 1.00], [256, 0.66]]`) and a curve of the ally team's share of
  metal spots with finished mexes (as `prevent_mex`, every 10 s; default flat x1). Missing or [] = x1. TURRET BUDGET
  lines show both.
- **BUILDERS log line, once a minute**: the constructors queued in the last minute by the rule that asked (income,
  army, reclaim, a factory's tier-weight roll, the opener), and where each rule stands now (workers and their metal,
  build power against income x buildpower, army x buildpower_army, reclaim x buildpower_reclaim).
- **Melee units spread over targets and keep out of death explosions** (`quota.attack_melee_max`,
  `attack_melee_spread`, `attack_melee_blast`). In attack, defend, anti-air and raid groups, at most 6 melee units (fewer
  if there isn't room round the target) close in on the group's target. Close spots span the half ring facing them
  (was a 45 degree arc) and a spot within a body's width of another unit's costs a walk of about 4 arc steps, so they
  spread round it instead of stacking. The rest take the nearest other enemy in sight within 400 elmos that they can
  hit and may chase and that has a safe firing spot next to it (an enemy without one is passed over by the group's
  melee units for 5 s); a unit fighting at another enemy keeps it until it dies; with nothing valid around they bunch
  on the group's target as before. A target whose death explosion deals at least 0.1 x a melee unit's health and
  reaches its close spots is a blast for it: if its weapon reaches past the blast it fires from a normal firing spot
  within 90% of its range, as ranged units do, so a fusion, turret or commander going up no longer hits the bunched
  group. Unit defs now read their death explosion's radius and damage (`CCircuitDef::GetDeathAoe`,
  `GetDeathDamage`).

- **`choke_overlay sides`: who owns each region and choke.** A new overlay layer colours each region and choke by
  its owner (enemy mobiles seen in the last minute, enemy buildings until seen dead). A region is the side's with
  buildings in it, contested when both sides have buildings there or the other side's threat is at least a third of
  the owner's, and nobody's with no buildings, whatever armies stand in it. A choke is defended by a side whose
  ground-hitting towers cover all of its gap, contested when both do, when the other side's towers reach any of it or
  its mobiles there are a third of the defender's threat, and nobody's when no side covers all of it.
  Regions are blue, red, striped or clear, stronger where the lines take them as that side's ground (see Changed).
  Each choke is a gate across its gap: its
  core coloured by owner, posts at its ends when towers reach part of it, and a casing when it is on a line (white front line,
  green or orange our current line by whether its towers cover what it wants, the enemy line by tower cover, yellow forward
  line). Info boxes show the numbers behind each owner: hostile and allied threat (total, mobile, static) and eco, for
  the region and choke at the cursor and, zoomed in, for owned ones near the camera. Each enemy the AI counts is
  marked where it believes it is (filled while seen, an outline where last seen), so a spectator with full view can
  tell which enemies it knows of; the legend says in red when the AI's LOS cheating option is on, and the infolog
  says `LOS cheating: on` or `off` at start. A legend is printed bottom left.
  It is drawn by a LuaUI widget, `util/LuaUI/Widgets/dbg_circuit_sides.lua`, which the AI reaches through
  `Lua_callUI` on the machine that runs it, never in games with human opponents; without the widget the layer shows
  the `lines` layer. The choke lines go round the ground it shows each side owning (see Changed).

- **Build chain hub towers get scored spots** (with `choke.spot.enable`). An armed hub tower that shoots the ground goes
  to `FindSpot`'s best spot guarding the building that started the chain, within `choke.spot.radius`, instead of its
  fixed offset; the offset stays the fallback, and for shields, storages and AA. A scored hub tower's site goes on the
  blocking map when it is queued (cleared if its chain is cancelled), so the hub's next tower takes another spot.
  Queued towers count as cover in any chain, also those waiting behind a hub's radar (they were invisible to the spot
  scorer). Base towers, hub towers and the radar guard share `CSpotScorer::FindGuardSpot`, which skips AA and
  non-defences.

- **Big Bertha and Disco Rave Party aim by a priority list** (`target_tiers` in behaviour.json, new
  `CPriorityArtyTask`). They used `CSuperTask`, which shelled the enemy cluster with the most metal, and only where
  enemy influence dominated, so it ignored undefended economy and re-ranked every 10 s. Now each known enemy goes into the first of 12 tiers it matches:
  superweapons and the antinuke (in LOS, then remembered), singu, heavy geo (in LOS, then both remembered), fusion (in
  LOS, then remembered), artillery and anti-heavy, commanders, raid targets, then anything. Inside a tier: finished
  before nanoframes, in LOS first, then value (cost; the last two tiers count the cost of enemy buildings within the
  shell's splash), then the least turret turning (4 deg/s heading, 2 deg/s pitch; `turn_rate`). It keeps a target
  until it's lost (re-picks at once) or, at a 10 s check, a higher tier than the one it was picked at shows up, a
  finished unit over a nanoframe, or 3x the value in the same tier. A simulated low arc over the heightmap skips
  targets behind terrain, and no shot goes where a friendly unit (not a plane) is in a box around the aim point along
  the line of fire (`target_guard`, checked every second on the current target). Submerged units are skipped (the
  engine won't aim these cannons at them). A target fails after 5 shells landed in LOS or radar that damaged nothing, after
  max(5, 4 x shots to kill) shots at it out of both (shared by the ally team's guns, until it's seen again), or with no shot for
  turning + 1 reload + 10 s (`shot_grace`), and is then skipped for 60 s, doubling each time. The gun runs at hold fire, so only
  these orders aim it; an order is sent again only once the gun goes idle (a static unit's orders never time out).
  Mobile units get attack-unit orders and are ranked last when more than 10 s of turning away, or (Bertha 150, Rave
  Party 250, `mobile_move`) when they'd move further than that before the shell lands; flying units are never
  targets. Shots are counted on every weapon, and a shell only counts as a miss once its
  flight time has passed. The Disco Rave Party adds, by config: firing backwards (it never turns more than 90 deg,
  pitch is free), turning that halves a target's value per 30 s (turning bleeds its spin), a 192 splash radius for
  value, a bigger friendly guard (napalm 400), a 20 s grace for its spin-up, and the high arc (its trajectory toggle) for a building the low arc can't
  reach over terrain; the low arc otherwise (CSuperTask's high arc took ~22 s per shell). Its kill estimate averages
  its six shells (EMP: none). The other superweapons keep `CSuperTask`. `ARTY` lines in the debug log.
  The checks run every half second (they waited up to 2 s: the military manager comes round to each fight task at most
  once a second, and the task skipped calls less than a second apart). Shots count only weapons that can target.

- **Starlight aims by a priority list too, steering its beam clear of friendly units** (`beam` in behaviour.json,
  `CPriorityArtyTask`). Its satellite's beam is on whenever it's undocked and burns wherever it points (4,500 a second),
  also while it turns between targets and after a Stop, which freezes it. The task tracks where the beam points: the
  heading turns at 2.5 deg/s and the pitch at 0.75 deg/s, both at once; once disabled it docks (the heading turning to
  the nearest 90, the pitch to straight down) and once back on it undocks and rises again. 8 tiers: superweapons;
  singu; heavy geo; fusion and antinuke; artillery and anti-heavy; commanders; raid targets and anything (by splash
  value within 400). 5 s of turning halves a target's value. A target is picked only when the way there crosses no
  friendly unit (a box along the beam: its radius + 50 across, + where the slanted beam meets a 60-tall unit along),
  none is at the target and terrain doesn't block the beam. From straight down (the beam lands on the Starlight, which
  it can't hurt) it turns the heading first, then crawls out along one ray, which may cross up to 2,000 metal of
  friendly units under 1,000 each. Friendly units at the beam now: it re-picks without testing the first 300 elmos of
  the way, else moves the beam sideways the short way. A target dropped for friends is skipped for 10 s with no
  failure. Once the beam is on a target it gets its health / 4,500 + 3 s; still there after that it's a failure (out of
  LOS and radar: skipped until seen). While it turns, it switches only to a target no further away unless that's in the
  top tier. `BEAM` lines in the debug log

- **Big Bertha and the Disco Rave Party are built where their shells clear the terrain**
  (`porcupine.superweapon.spot` in build_chain.json, `CSpotScorer::FindGunSpot`). Their site was the mean of the base
  and our finished clusters, or (Bertha, as an escalation `front` super) the frontline cluster's centre, each shaken by
  up to 256 elmos, so they often went up in a hollow whose rim blocks the flat low arc (Bertha's tops out near 475
  elmos at full range and 125 at 3,000). Now, when the job is queued, the spots every 128 elmos within `radius`
  (1,000) of that site are scored on the turret picker's value model: E is the metal of the targets in reach (the
  height-adjusted cannon range) with a clear simulated low arc, as the gun's task aims, over the enemy buildings we
  know of (a mex at its income x `turret.horizon`) and, at half that, the metal spots on the enemy's half with no mex
  we know of, the best 48; it gains up to `height` (0.5) for standing 150 elmos above them, and halves at `radius`
  from the old site. A spot must be in our territory, off the lanes, out of threat, buildable, in reach of a builder
  of ours and (both are grid consumers) in pylon reach of a grid with enough energy. The spot goes on the blocking map
  then, as a turret picker job's does, and the gun is built right there, with no shake (an ally's superweapon frame in
  reach is still helped first); with no spot (no targets known, nothing passes, `radius` 0) the old site stands.
  Whether a gun can be powered is still judged at the old site. `BIG GUN spot` lines in the log

- **One scorer for every scored turret spot.** `CSpotScorer::FindSpot` (cluster and base towers with
  `choke.spot.enable`, choke towers, radar guards, hold spots) now scores and searches on the turret picker's value
  model, `CTurretValue`, with each goal's own targets and terms (setback, lean, threat, builder distance) as a factor.
  Covered traffic is in metal as the picker counts it, enemies add at cost (`choke.spot.enemy` is now a weight on E,
  not a multiplier per the tower's cost), height is measured above the targets a spot counts, and the new
  `choke.spot.view` (default 1) adds the view term. Targets are halved only by towers that defend and hit them. The
  line-of-fire, view and hit tests are shared. Build chain towers still go at their configured offsets.
  After review: E is the picker's own enemy targets (enemy buildings seen in the last 3 minutes, a mex at its income x
  `turret.horizon`, halved like T; no mobiles, so a frozen spot doesn't follow a passing raid); a spot moves onto its
  build site (`FindSiteAt`, the blocking map), as the picker's does; `turret.traffic` no longer weighs FindSpot's T;
  one halving helper (`CSpotScorer::HalveCovered`) and one target type (`CTurretValue::STarget`) serve both.
- **The turret picker favours spots that see their range** (`turret.view`, default 1). A spot ranks up to twice as
  high by the share of its range circle's ground in a clear line of fire from it, so a cliff edge beats its foot.
  It only ranks spots that already pay for the turret.
- **The turret picker steps up to heavier turrets with map control** (`turret.tiers`). Once our ally team's
  finished mexes hold 40% of the map's metal spots, Stardust and Gauss join Lotus and Picket; at 55%, HLT does. An
  order builds from the heaviest unlocked tier that has a spot worth its cost, else drops a tier. An order waits
  for the turret account to cover the dearest unlocked def.
- **Solars and winds: one for every mex off the grid, then into the gaps of the planned grid** (`economy.energy.fill`:
  `unit` = `energysolar`, `energywind`; `max_dist` 1500). Cheap energy was always put at the metal spot nearest the
  builder (and the mex build chain put one more at each new mex), so it clumped round mexes as many small grids, and
  the grid linker only started at 16 income, one piece at a time. Now an energy job of a fill def, and the mex chain's
  energy, goes within `max_dist` of the builder (of the mex for the chain; a third of that while short of energy, as
  the walk would outlast the build): first beside the nearest finished mex of ours on no grid with energy (the game's
  grids, from the grid snapshot; ally energy beside it, being built too, also counts, as the snapshot lags, and a mex
  the game hasn't put on a grid yet is on the one it overlaps); then into the nearest open gap of the grid plan (a
  planned link of the spanning tree between two finished mex clusters, or the mexes of one cluster that aren't linked
  yet), from a gap end; then beside a mex of the grid with the least energy per mex, where overdrive gains most (on
  that grid, the mex with the least energy beside it, so the energy spreads instead of ringing one mex). The site
  always links: to the mex, or to the gap end and, when one piece closes the gap, the other end too (the grid-link
  watchdog's site search, now shared), and a step into a gap must get closer to its other end, so a gap across water
  or a cliff is skipped rather than clumped at; a spot with no site is skipped for 30 s. Never beside a mex with an
  energy job (or a grid link solar or wind) queued there. The job is an ordinary energy job (budget, stall and pull
  rules, priority) that holds its gap while it lives, so one piece per gap at a time; if its site is taken it looks
  again only where the piece still links, else it is dropped and planned afresh. None of these in reach: at the
  nearest metal spot as before. No `unit` list: off.

- **Wind only within the base, and only on the grid** (`economy.energy.base_only`: `unit` = `energywind`, `radius`
  1500). Winds on land are built only within `radius` elmos of the base position, at most the base defence radius
  (0.3 of the map diagonal clamped to behaviour.json `defence.base_rad` [1000, 2000], set once at start; `radius` <= 0:
  that radius). So big maps keep winds within 1,500 and small maps within their tighter base radius. The rule is on the
  site, at every placement: energy jobs (their spot, and the site their builder finally picks), the mex chain's energy,
  grid fills and the grid linker's link pieces; never on where the builder stands, so which energy the AI builds is
  unchanged. On land a wind goes only beside a mex on no grid with energy (its first piece) or into a gap of the grid
  plan (fill steps 1 and 2): not beside a mex of the poorest grid, and never by the fallbacks that queue energy at a
  mex (the mex chain's, the nearest metal spot's) or where the builder stands (the builder's last resort below
  `super` income, which now tries the fill first for solars too). Where the game builds it as tidal (ground at or below
  its `tidalHeight`, -10) anywhere, as before. A plain list of names (the older form) still works, with radius 1500.
  The mex chain on ground too steep for any energy at the mex (and no threat there) now asks the fill for a solar,
  which finds a flatter site beside the mex; before, a steep mex outside the base got no energy.
  Grid pieces no longer pile up beside one head (winds clustered at a mex after its first piece):
  - A builder takes its next job in the frame its piece finishes (`builder_jobs.chain`), but the grid model was read
    at most once a frame and could miss that piece, so the next fill piece was planned from the old head and stood
    beside the one just built. A finished energy or grid link job now marks the grid to be read again.
  - The grid linker's pieces (`CEnergyGrid::FindNodeDef`, `FindLinkDef`) took the open cell nearest a fixed spot
    within 250 elmos, with no rule that it links to the head or gets closer to the other end; when that spot was
    taken the head didn't move, and the next piece went beside the last. They now use the fill's `FindLinkSite`
    (links to the head and gets a quarter of its reach closer, or closes the gap), on that exact site, reserved when
    queued. A grid link job whose site is taken by the time its builder gets there is planned again, not moved.
    Both now share one helper (`FindPieceDef`), which searches at most 250 elmos around the piece's ideal spot (a
    failed search costs an engine call per open cell, and an energypylon's reach would otherwise double it).
  - Each solar or wind job (`economy.energy.fill` defs) and grid linker piece the AI queues writes one infolog line
    naming the path that placed it: `ENERGY_JOB <m:ss> <def> <path> at (x, z) [from (x, z) to (x, z)]`, path one of
    `fill-bare-mex`, `fill-gap`, `fill-poor-grid` (with the gap's or mex's ends), `here` (the mex chain at its mex, a
    builder's last resort where it stands), `nearest-spot` and `linker`. `grep ENERGY_JOB infolog.txt` shows
    which path built a cluster.

- **One turret account** (`porcupine.budget` in build_chain.json: `share` 0.1, `bank_sec` 60). Each spender of static
  defence had its own rule: cluster porc had none beyond its per-point cap, the turret picker had its own
  `turret.share` bank, and cornered, base timetable, radar guard, mex escort and build-chain hub towers were free. Now
  every armed defence the AI queues (not shields, storages, caretakers, radars, Claw mines, missiles or
  `turret.not_defence`) is charged to one account per AI as it is queued, refunded if called off before it starts.
  It fills at `share` x avg metal income x min(economy ms_pull, 1), so a strong enemy army or high income (which
  lower ms_pull) cut turret spending as they shift metal to factories. Porc-mode towers (a cluster's and its chokes')
  and the picker wait for the balance to cover a tower; the others are charged but never refused and may take it
  below zero; preventive towers are free. The per-point cap still spreads towers across points. `turret.share` is
  gone. A finished turret of ours that dies to a known mobile killer that doesn't outrange it (its longest range no
  longer than the turret's against the killer's kind, ships taking the turret's longer of land and water range: not
  artillery or skirmishers that outrange it, an enemy turret, a flier over a ground-only turret, an unseen killer or
  a capture) pays `loss_refund` (2) x its cost back, past the cap if
  need be, so a lost position can be rebuilt. `TURRET BUDGET` in the log once a minute: balance, rate, the spend by spender, and turrets lost

- **Attack groups count allied cover** (`quota.attack_ally_cover`, 0..0.75; code default 0 = off, shipped 0.5). A group
  judged every spot by its own strength alone, so two armies beside each other each refused a fight they could take
  together, and a group fled past our own turrets as if they weren't there. Now allies over a spot multiply the group's
  strength there by `1 + min(weight x cover / own strength, 1)` (at most double) in every danger check: target choice,
  the approach line, firing cells, the path-ahead check, the escape, the merge line and flee destinations, so the pick
  and the escape always agree, and the keep and post-escape margins scale with it. Cover is built allied armed statics
  of every allied team (a threat-map layer: power x sqrt(health share), full out to half the weapon's land range, then
  falling to 0 at it; the real reach, not the threat range, whose slack would count ground the static can't shoot;
  half range over 1000 elmos of range, none over 2000; not nanoframes or paralyzed ones), our other attack groups
  that aren't fleeing (their strength around their leader, out to their fire range past their units' spread, where
  they stand) and our commander while it isn't retreating. Never the group itself, and in a two-group check (merge
  line near the host, rally spot beside the host, fleeing to a stronger group) not the other group, whose strength is
  in the joint strength already. A group lends the strength it picks with, so less for a few seconds after an escape,
  and its cover is gone in the same frame it starts running or merges. None on water or for flying groups. Routes see enemy threat divided by the same
  multiplier, so their cap, cost and light-threat floor match the danger checks (weighed against the group's own
  strength, as a route's allowance is, also on a joint rally route); outside enemy threat, and on the cloak route,
  they are unchanged. Cheap where it can't matter: cover is looked up only where it can change a decision (threat
  from the base allowance up to twice it), and a route scans only the box around the cover, or nothing when there
  is none. Two `ATTACK cover` lines in the log every minute. The fights: targets picked only thanks to cover (at
  their own spot, on their approach line or on their route's approach; by source) that were then engaged, escapes
  within 5 s of engaging one (by source), escapes on losing cover mid-fight (the multiplier at the leader under 0.75x
  its value when the fight was engaged; split into cover that left, and groups that walked out of it), and attack
  units lost where only cover kept them standing (threat over the escape's allowance without cover, under it with;
  by source, with their metal, beside all attack-unit losses). The cost: the strongest multiplier and the main-thread
  time spent (lookups timed one in eight).

- **Turret picker for constructors in the field** ([doc/chokepoints.md](doc/chokepoints.md), "Turret picker (G)").
  A new picker finds the best light turret spot within `turret.radius` (600) of a centre, valuing everything in
  range in metal: enemy traffic (the income whose routes pass under it, × `turret.horizon` 120 s), our and allied
  unarmed buildings, enemy buildings seen in the last 3 minutes (an enemy mex at its income × the horizon) and a choke
  of our line or the enemy line. Each counts if the turret hits it, in a clear line of fire, halved per tower already
  covering it that hits it, × height (Claw mines, missiles and the `turret.not_defence` superweapons and Antinuke
  never count as towers). A spot must be worth `turret.min_value` × the turret's cost, inside our buildings'
  influence, out of threat, buildable and reachable; among those it leans toward enemy buildings (`turret.front`)
  and prefers a short walk. The turret is built on that exact spot, or not at all; a job dropped on arrival (under
  0.75 × the threshold, or threatened) masks its spot for 5 minutes. Two callers, on by default
  (`turret.after_flee`, `turret.near_enemy`): a constructor whose flee ended clear or covered (centred where it
  started, after `turret.after_flee_since` and only with no defence within `turret.defended_radius`), and a mobile
  ground constructor near a known enemy building with no armed ally around. They help a turret already being built
  nearby instead of ordering one, and are held to a cooldown, a budget paid in from `turret.share` of the income (no
  turret before its share has paid for one) and one order a second. The choke analysis they read is built on the
  first order. Picker and cornered towers no longer change the defence points' tower counts. New `turrets` overlay
  layer, `choke_overlay turret <x> <z> [def]` test command and `TURRET` log lines; the `turret.*` keys can be set
  live.

- **Attack and raid groups stop fleeing and returning to the same fight.** The pick judges the target's own spot
  (attack: the fled-from target at the keep allowance), the escape each unit's spot, so a group could flee, be sent
  straight back by the next pick, and flee again, taking hits both ways. Now a group that flees from a target standing
  still that its own pick still accepts passes on it for a while (attack: 6, 12, 24 s, as held targets; raid: 10 s).
  **Flee grace** (`quota.attack_flee_grace`, `quota.raid_flee_grace`, seconds; default and shipped 2; 0 = off): when
  that happens within 3 s of a turret near the group being seen for the first time (a second turret beside the one it
  fights), the group first re-places its firing spots and pulls back endangered units, and flees only if the danger
  lasts the grace, or at once when the re-spot found no safe spot for units holding the flee share of its strength.
  One grace per turret seen. Not while running already, holding ground in the base radius, or cornered.

- **Routes and firing spots keep a margin under the danger line** (`quota.danger_margin`: `[<share>, <cost x>]`,
  default and shipped `[0.75, 3]`; share 1 = off). Routes and firing spots could use ground right up to the escape's
  line (the raid route cap is that line; the threat map draws a turret's edge at half its threat), so a group that
  knew of a turret could skirt its range and tip over the line as units fanned out or took hits. Now attack target,
  front and reinforce routes and raid target and roam routes cost more from `<share>` x the escape's allowance on, up
  to `<cost x>` as much at the allowance (a ramp, so small threat changes don't flip a route; `<cost x>` 1 = routes
  off, spots only), and firing spots (every group with an escape) are looked for under `<share>` x the
  line first (a unit's last spot: at the line, so it doesn't shuttle between two; a unit standing over the margin may
  walk out of it), then at the line as before.

- **Groups react sooner to a turret seen ahead.** A route planned before a turret was seen was walked until the next
  decision (attack: up to 2 s) or until the danger was within ~2 s of the leader's walk. Now a turret seen for the
  first time makes each attack and raid group whose leader is within its range (ground, or air for flying groups; at
  most 2000 elmos) + the group's look-ahead re-plan at the next threat-map update (our units within 500 elmos of any
  first-seen enemy still do, as before), and the path-ahead check looks about 4 s of the group's walk ahead (at least
  400 elmos), ahead of the leader only.

- **Chokepoints** ([doc/chokepoints.md](doc/chokepoints.md)). Every feature is off by default (`choke.enable`,
  `choke.spot.enable`, `choke.radar.enable`, `choke.expand`, `quota.hold_choke`), and with
  all of them off the AI plays as before.
  - Each ally team learns the map's shape, shared by allied AIs and built on the area worker. It finds the chokes
    between regions the enemy's walkers can cross, the pockets of clusters behind them, our (current) line, the
    enemy line and the front line between them. A cell is crossable when 3 of its 4 finer parts are, so thin cliffs and spike sides stay walls, and two cells only meet where their parts do, so a thin diagonal cliff does too. It also maps where enemy traffic goes, blended by the enemy's army mix, and how open the map is.
  - Choke defence (A): each cluster of a qualified pocket keeps its AA and its first tower, and the rest goes to the
    pocket's entrances, from a budget of what its held clusters would spend anyway. Modes switch at most every 3
    minutes. Narrow chokes keep a lane free of buildings.
  - Scored spots (F): towers, base towers and hold spots go to the best spot by covered traffic, height, threat and
    builder distance. Spots freeze once queued. The porc sweep visits points by uncovered traffic × income.
    `choke.spot.radius` sets how far from a defence point its towers may stand, and `choke.spot.height` and
    `height_cap` how much high ground counts. A defence point's targets are its approach by walking distance,
    weighted by traffic, so towers cover the ramp up to a plateau rather than the ground below its cliffs. Towers
    skip spots under enemy threat and are built exactly where scored, so they stay on their ledge.
    `choke.spot.enemy` adds the value of known enemies a tower could shoot from a spot. `choke.spot.forward` leans
    a defence point's, the base's and the radar guard's towers the way their approach comes from. Spots may stand on
    high ground or a dead end the enemy only reaches through the goal's own region.
  - Radar planner (B): a builder between jobs builds a radar within 600 elmos first, when its AI's budget holds
    one, at the spot that adds the most weighted coverage (enemy ground counts `choke.radar.enemy` extra), if that
    is at least `choke.radar.min_gain` of it. Standing in coverage, at least `choke.radar.inside` of the radar's
    view must be new. So radar follows the builders as they expand. The first goes up once the first factory
    stands. Once a radar stands, a `choke.radar.guard` tower (turretmissile) goes at the best spot within
    `choke.radar.guard_radius` (300 elmos), unless a tower already reaches it.
  - Holding the line (C) and rankings of enemy-held and enemy line chokes, with undefended ones flagged (E).
  - Expansion bonus for clusters behind a defended cut.
  - `choke_overlay` chat command: draws chokes, pockets, lines, rankings, traffic, spots, radar and regions with map
    figures, and announces each threat-graph rebuild with the enemy types behind it. In games with no human
    opponents it tunes keys live and saves map fixtures.

- **Raid view of the threat map** (per-unit `raid_thr_mod` and `quota.raid_thr_role`, 0.1..4, default 1 = off;
  shipped `{"skirmish": 0.25, "assault": 0.34}`). Raiders swarm and dodge slow skirmisher and assault shots, but raid
  and scout tasks judged those units at full threat, as if they were standing still. Raid and scout tasks now read
  their own surface and amphibious threat layers, where each enemy's threat (thr_mod included)
  is x its type's `raid_thr_mod`, and it counts in `group_count_power` as thr_mod x raid_thr_mod (at most 1). A unit's
  value: its own `raid_thr_mod`, else `quota.raid_thr_role` for its main role (the first in its `role` list), else 1.
  Air threat is the same on both views.
  - One choice of view for every read: target picks, escape, firing spots, path caps and routes, raid and scout
    spots, contested clusters and the raider/scout mex bonus all follow the task (`IUnitTask::IsRaidView`), so a raid
    group never picks on one map and routes on the other. Two reads stay plain on purpose: the shared
    `SetThreatType` layer (mex and build checks read it) and the builders' wall in contested clusters. The hit
    retreat check of a raider follows the raid view.
  - Only types with a multiplier are drawn a second time, as the difference they make, and one pass after drawing
    builds the raid layers. With every multiplier at 1 the raid layers equal the plain ones bit for bit. Memory: two
    more layers per buffer (four with `group_count_power`).
  - Shipped per-unit `raid_thr_mod: 1.0` for the units Zero-K's own tactical AI doesn't let raiders swarm: Knight,
    Jack, Moderator, Scalpel (weapons that always hit), Nimbus (a gunship) and Siren.
  - Allied AIs share one threat map: the AI that built it decides the multipliers for all (as with `thr_mod`).

- **Attack groups vs raiders** (`quota.raid_attack_factor`, default and shipped `true`). The same value on our side:
  an attack group judges an enemy raider or scout (any role in its list) outside the base defence radius with its
  pick and keep strength x its units' `raid_thr_mod` (power-weighted, at most 1). A skirmisher group needs about 4x
  the strength to go after raiders in the field. Inside the base defence radius, in contact with the group (raiders
  already fighting it; see "Attack groups stay in the fight after a kill"), and on the route approach and the escape,
  it judges at full strength, so a raider target is never picked more loosely than it is kept, and a group never
  ignores raiders shooting it. The current target keeps the base and contact exemptions out to 1.25x, so a raider
  stepping back and forth across either line doesn't flip the pick.

- **Raid tuning logs**. Once a minute: `THREAT raid view` (how many enemies have a multiplier, the cell where the
  raid view differs most from the plain one, and the threat map update time) and `RAID` (raid group escapes, and the
  damage our ground raid and scout units took by attacker type, next to that type's `raid_thr_mod`; an attacker we
  can't see is named by its weapon when only one type has it). With `DEBUG_VIS`, a
  SURFACE RAID window joins the threat map windows.

- **Grid consumers get linked to a grid with enough energy** (`economy.energy.grid_link`, default and shipped
  `max_pylons` 6, `margin` 1.1; `max_pylons` 0 = off). Structures with `customParams.neededlink` (Big Bertha,
  Cerberus, Desolator, Lucifer, strider hub, Disco, Zenith, Starlight) only work on a grid with that much energy, and
  were often built unpowered. Every 10 s each of ours, from its first nanoframe on (the game keeps a consumer's nanoframe on
  the grid, so the line is built alongside it and it works once finished), is read for the game's `lowpower`; after 2 unpowered reads in
  a row it gets energypylons, one at a time, from its own grid towards the nearest other grid with margin x
  neededlink (the game's `gridNumber` and `OD_gridMaximum`), until it is powered or the cap is reached. Never towards
  its own grid, and a failed attempt waits 60 s, doubling up to 5 min. Buildings the game has taken off the grid
  for now (paralysed, disarmed, morphing, or not active: a solar closes for 4 s when hit) still count: their
  gridNumber is stale, so each joins the grids it overlaps, which it links again when back on, and adds its energy
  to their capacity. Consumers in one grid share a pylon line instead of
  each laying their own (Big Berthas stand together), and consumers an ally gives us are watched too.
  - The superweapon dice only draws a grid consumer while a grid with margin x its need is within `max_pylons` reach
    of where it would be built; a queued gun is kept.
  - Porc grid consumers are only built at a defence point with such a grid within `max_pylons` reach.
  - Removed the 4 hub pylons of raveparty, mahlazer and zenith and the strider hub's `"pylon": true` in
    `build_chain.json`: they didn't reach an energised grid.

- **`economy.chat` switch for the test chat lines** (default `false`). The threat floor's `Defending` / `Attacking` line
  and the `ms_pull` line (`economy.ms_pull_chat`) only post with `"chat": true`. The resign line `I am defeated.` and
  the start-up line are unchanged.

- **Anti-heavy cloak routes** (per-unit attribute `cloak_route`, default off). Cloaked anti-heavies (Ultimatum,
  Widow) used to route on the decloak layer with no `antiheavy.path_threat` cap and an unchecked stand-off spot,
  so they walked through enemy weapon range and died once they decloaked. Without the attribute they now route,
  pick stand-off spots and flee on the normal threat map like Lance; with it, the old behaviour. Mines (Skuttle)
  always keep cloak routes. Under water without sonar stealth cloak doesn't count (one `IsCloakRoute` check, also
  used by artillery and scouts).
  - Once a heavy is seen, anti-heavies also leave support tasks (Phantom, Lance), and leave a fighting group when a
    heavy they can shoot is within their weapon range; a heavy already in weapon range (x1.2 for the current target)
    is attacked from where the squad stands, whatever escorts it.
  - Squad units keep their own `fire_state` (default fire at will); cloakers are no longer held to return fire.

- **Geothermal build priority** (`economy.energy.geo.priority`: `"low"`, `"normal"` or `"high"`, default and
  shipped `"high"`). Before, an energygeo job was NORMAL unless energy was short. It now takes this priority while
  energy isn't short (job choice weight and travel cap, and ZK build priority), and drops to normal while metal
  stalls so mex jobs get the scarce metal first. Energy short: HIGH, as before. Only one geo job exists at a time.
  `CBEnergyTask` re-applies the same rule (`CEconomyManager::GetEnergyPriority`), which also returns any energy job
  queued during a shortage to NORMAL once it ends.

- **Geothermal vents defended like mex clusters** (`porcupine.geo` in `build_chain.json`, default off; shipped on).
  Each vent that no mex defence point covers becomes a defence point of its nearest cluster, sharing that cluster's
  preventive roll. Our geo there is defended like a mex: when it finishes and on a sighting. Towers for a vent stay
  at the vent, and vents we don't hold get none. Vent points don't count as the cluster's defence (mex escort) or as
  its front positions, and count as safe positions only once defended.

- **Scout share floor** (`quota.scout_share`, 0..1, default 0 = off; shipped 0.25). This share of our
  scout-attribute units of a movement type (scouting or not, player-controlled ones left out), rounded down, may
  scout even when `scout` + bonus is lower. `scout_max` caps it too: scouting raiders don't fill the raider floor, so
  an uncapped high share would keep factories building raiders that all go scouting (share 1 with `scout_max` 0 is
  read as 0.9). Like the rest of the scout quota it is checked when a unit gets a new task, so it never pulls a raider
  off a raid. With 0.25: 4 Glaives -> at least 1 scouting, 8 -> 2.

- **Fractional preventive defences** (`porcupine` block in `build_chain.json`). `prevent` (towers a cluster gets
  outside porc mode) can be a fraction: count = its whole part, plus 1 with the odds of its fraction, so 0.5 = a 50%
  chance of 1 tower and 1.5 = 1 tower and a 50% chance of a 2nd. Before, it was read as a whole number and 0.5 meant 0.
  - The chance is `prevent` x `prevent_map` x `prevent_mex`: `[[x, multiplier], ...]` curves, linear between points,
    flat beyond the ends, missing or `[]` = x1. `prevent_map` x = map area in 512-elmo squares / players on our team
    (fixed for the game); `prevent_mex` x = ally-team finished mexes / all metal spots, read at each roll.
  - Each cluster rolls the first time it is defended and again every `prevent_reroll[0]` s (default 180); the new
    count replaces the old. A roll never cancels a tower already queued or built.
  - Sightings: every 5 s, an enemy in LOS that can hit ground (air included, no cost floor) within mex LOS of one of
    our finished mexes makes that cluster roll and defend at that mex right away, at most once per
    `prevent_reroll[1]` s (default 30) since its last roll or sighting. Half-taken clusters count, but below 10 m/s a
    sighting there never starts porc mode (the mex chain only porcs half-taken clusters above 10 m/s). A sighting's
    roll can only raise the count, so being raided never lowers a cluster's defence. After a sighting of a flying
    enemy the first tower is `prevent_air` (shipped `turretmissile`, which hits air and ground; `""` = off).
  - Shipped: `prevent` 0.5, `prevent_reroll` [180, 30], `prevent_map` [[32, 1.5], [128, 0.7]], `prevent_mex`
    [[0.2, 0.6], [0.5, 1.2]] (starting numbers to tune). `PREVENT` log line on each roll with every factor.
  - Preventive towers are now queued each on its own rather than as a chain. A count of 2+ would otherwise have been
    cancelled and re-queued on every call by the porc-chain abort, which cancels any unstarted chain outside porc mode.

- **Threat floor breakdown in the log**: every 30 s with the `THREAT FLOOR` line, `THREAT FLOOR ours:` (our army's
  unit count, its power with `pwr_mod`, and the types carrying most of its metal) and `THREAT FLOOR enemy:` (the
  known enemy mobile army's metal split into enemies in radar or LOS and hidden ones, faded and unfaded, and the
  types carrying most of it), to check the army ratio behind the floor and `ms_pull_army`.

- **ms_pull in chat**: the threat floor line adds the army factor (`ms_pull: 1.21 (army x1.50)`, `(army off)` before
  `ms_pull_army.since` or with no enemy army known), and a line `ms_pull: 0.85 = base 1.20 (mex 35%) x income 0.90 (82.0 m/s) x army 0.79
  (enemy 1450 / ours 2340 metal = 0.62)` (each factor with the measure it reads) posts whenever `ms_pull` moves by `economy.ms_pull_chat` (default 0.25 = 25%, 0 = off) since the last one, at most
  every 20 s.

- **ms_pull scales with income and the army balance** (`economy.json`; [#105](https://github.com/tellistone/CircuitAI-wires3/pull/105)).
  Two `[[x, multiplier], ...]` curves multiply `ms_pull` (lower = more metal to factories while metal stalls), linear
  between points and clamped at the ends; a missing key uses the defaults, `[]` turns one off.
  - `ms_pull_income` (default `[[30, 1.0], [160, 0.7]]`): x = metal income without reclaim (mex + overdrive +
    constructor share, as the response gates' `unlock_after`), from the start.
  - `ms_pull_army` (default `{"since": 300, "curve": [[0.5, 1.3], [2.0, 0.7]]}`): x = known enemy mobile threat per
    enemy team / our army threat (commanders on neither side), from `since` seconds and while any enemy army is known.
  - The old army cost clamp on `ms_pull` (`ClampMobileCostRatio`) is removed; `ms_pull_army` replaces it.
  - `MS_PULL` log line every 30 s with each factor.

- **Known enemy army fades out of sight** (`quota.enemy_half_life` in `behaviour.json`, default 180 s, 0 = off). The
  enemy army count that `ms_pull_army` and `quota.attack_threat_floor` read counts an enemy in radar or LOS in full and
  one out of both at half per `enemy_half_life` seconds since last seen; enemies seen dying or forgotten don't count.
  Before, the threat floor counted every enemy ever seen and not seen dying, for up to 20 minutes.

- **Priority repairs leave dangerous spots** (`retreat` block; code defaults keep the old behaviour, the shipped
  config turns both on).
  - `repair_safe_held` (default `true`): with `false`, the `repair_safe` / `repair_safe_static` check ends or skips a
    priority repair on threat alone. Before, it also needed the spot to be enemy-held, so a repair on a front where
    our own army stood counted as safe even under heavy fire.
  - `repair_hit_exit: [builder hit, unit hit, cooldown sec]` (default `[false, false, 5]`, shipped `[true, false, 5]`):
    drop a priority repair as soon as one of its builders takes damage, and/or when the mobile unit being repaired takes
    damage while builders are on it. That unit then gets no new priority repair for `cooldown` seconds.

- **Line formation for attack groups** (`formation` block in `behaviour.json`; code default off, shipped on; per unit
  `formation_row` and the `no_formation` attribute). Attack groups of 3 or more land or sea units used to send every
  unit to the same path points, so they walked single file and clumped at turns. While a group walks its path and
  isn't engaging, it now walks as a line across the path its leader walks, centred on the leader:
  neighbours `spacing` apart (closer as the group grows), at most `width_range` x its median weapon range wide,
  narrower where terrain or buildings in the next 3 s of walking leave less room, or where a flank would step into
  more enemy threat than the path itself is in (between two turrets the line narrows to the gap). Rows shift sideways
  to fit, and no slot lies past a spot that isn't free, seen from the path. Spacing squeezes to 0.7 before a second row
  is added; rows fill front to back by `row_order` (riots and assaults in front, artillery at the back) and follow the
  leader's path (behind the leader, the track of its spot on that path; a re-plan that turns back by more than 120°
  from where the line was heading lays the rows behind the new heading instead; a sharp corner of the same route
  doesn't count, since it turns the heading gradually). In a row units take places in the order they stand across the path,
  then swap where that shortens two units' walks to their places, so they don't walk across each other; places are
  matched again when the group, its columns or its leader change, or the path turns back. Where not even 2 fit abreast the units follow
  the path as before, until 2 fit again for 3 s. The line walks at the speed of its slowest unit (support units such as
  capture cars included) and slows in proportion as its furthest-behind unit, or a busy leader, falls behind its slot,
  stopping when that unit is `lead_sec` behind, so even the slowest can catch up (but not while an enemy is in LOS of
  any unit in the group, or was in the last 5 s: near the enemy the line walks on at its slowest unit's speed); each unit gets a move a few seconds
  ahead of its slot and a wanted speed that lets it catch up, re-sent only when it nears that move's end or the slot
  moves off its way. At the end of its walk the group stands in line. A unit out of its slot for 12 s catches up at full
  speed and isn't waited for (the usual regroup still stops the group if it falls far behind); while the line walks,
  one that hasn't moved 64 elmos in 30 s while out of its slot is released to find a new task (the leader too, and the
  line re-centres on the next one). Units with the `jump` attribute (jump on the move; none in the shipped config)
  still jump along the path whenever their jump is ready, then walk back into line; jumps in combat and when fleeing
  don't go through the line and are unchanged. If the group's most restricted mover is a `no_formation` unit, the
  group walks as before. While the line is on, the regroup check (stop and gather when units spread too far)
  ignores units the line steers that keep up (in line, or stragglers at least 10% faster than the line), so a group in
  line no longer stops to gather for them. When the group does regroup (formation on, `min_units` or more), it regroups
  in line: the line stops with its front row where it stands, and the units walk to their slots in it, so laggards come
  up into their rows instead of everyone packing onto the leader. If the line was off (often just after a fight, with
  no way it came to go by), the front row stands at the leader facing the nearest strong enemy group (the most threat
  per distance), else away from our base; standing, it still turns to a clear threat around it. Where no line fits, the
  units walk to that spot, as the gather did. A regroup in line ends as soon as every unit the line steers stands in its
  slot and the rest are near (else at the usual check, every 16 updates); the walk then resumes in line on the same path,
  unless a unit asked for a new route. A holding group that is hit and steps away ends its regroup, so the step isn't undone. A holding group (nothing to attack, no front to walk to, no safe route)
  stands in line where it is, as a regroup's line stands, instead of every unit walking straight to one spot at each
  decision. It moves only to a spot with at most 80% of the threat here, and keeps that spot until another has at most
  80% of its threat, so two spots can't take turns. To a spot within 256 elmos a block standing facing the threat
  slides there as it stands, its front still to the threat and no unit changing slot (where it fits there; else the
  line walks straight there); farther, the line walks a threat-capped path and faces anew at its end. A group already
  beside the group it reinforces stands in line the same way (it used to gather: units within 600 elmos stood where
  they were, the rest walked straight in), and units that join walk into its slots. A unit pulled back from danger while the line stands rejoins
  with the next path rather than walk back into the slot that endangered it, and a line that switches off while
  standing (no room left for 2 columns) stands again at the next decision. A group with no line (formation off, or
  fewer than `min_units` units that take a slot) holds with the same 80% rule, straight to a quiet spot within 256
  elmos, else along a threat-capped path (ending bunched on its last point), and gathers beside the group it reinforces as
  before.
  Where no line fits, a stand's units stand together at its end. Stepping out of an attacker's range while holding,
  and escapes where no path was found, stay straight moves. Once the line stands at the end of its
  walk it faces the threat (`face_range`, 0 = off): it reads the enemy threat 8 ways at 1 and 2 x its fire range
  around the block and, if the threat has a clear side, turns the block about its centre to face it, its front row
  short of more threat than at the centre (else it faces the way it came, not the path's last jog). It turns only
  where the block fits that way (walkable, 2 columns wide), and again only for a clear threat more than 45° off for
  2 s, and keeps facing across new paths that end within 256 elmos of the same spot, so
  re-plans to the same spot don't turn it to and fro (a route to a target is always walked). Units keep their places on a turn of up to 120°. Fleeing groups, and cornered groups moving to a quieter spot, also
  run as a line (they used to run single file along the escape path, which splash weapons punished): rows in reverse
  `row_order` while they walk (riots at the back, towards the pursuers; artillery and skirmishers lead; normal order
  again once a cornered line stands and faces), at the slowest unit's speed, waiting for no one and with no unit
  dropping back towards the pursuers. With splash near (`splash_spacing`: a finished enemy that can hit the ground, or a mobile bomb, whose weapon area of
  effect or blast is 16 or more, mobile ones seen in the last 10 s, within its range + 600 of the group, held 10 s), neighbours and rows stay at least 1.2 x its
  radius apart (at most 256), adding rows where the width runs out. Other squads
  (raid, defend, anti-air, anti-heavy) and units' own facing come in later steps.
- **Reload scoot for any squad unit** (per unit `reload_scoot`, default 0 = off; `true` = 0.8; per unit
  `reload_scoot_margin`, default 100, or the anti-heavy flee margin in anti-heavy squads). While engaged, a unit whose
  main weapon is less than `reload_scoot` reloaded and that stands in ground threat steps straight away from the
  target to just outside the target's ground range + margin (a margin further back each second while still in
  threat), but never to a hotter spot, and fights again once reloaded that far; the rest of the squad fights on. A unit
  outside all ground threat doesn't scoot (it fights on); a scooting unit that gets there keeps its order. It turns back
  early when walking into range would take as long as the reload it has left, doesn't start when there isn't time to
  get out and back, and stays on hold position while scooting (else the engine's idle auto-attack walks it straight
  back in). Scoots end when the squad stops being engaged; a scooting leader keeps anti-air and anti-heavy squads
  engaged on their target. Anti-heavy's scoot uses the same rules now. A squad that is aborted or done gives its scooting units their
  move state back (it used to leave them on hold position for good). Works in attack,
  raid, defend, anti-air and anti-heavy squads (not mines or aircraft). It is anti-heavy's shoot and scoot, moved to
  `ISquadTask`; anti-heavy units without `reload_scoot` behave as before. No unit has it set yet. A scooting unit's
  move is re-sent once a second only when its spot has moved.
- **Anti-heavy threat-capped routes and flee** (`antiheavy` block in `behaviour.json`; code defaults off, shipped
  `path_threat` 1.0, `flee_margin` 200, `flee_ally_threat` 10, `flee_ally_radius` 500; per unit `antiheavy_flee_margin`).
  Anti-heavy squads used to path to heavies, safety and home with no threat cap, and had no flee. Their routes now use
  anti-air's cap (squad strength x base bonus / `thr_mod.distance`, x `path_threat`); the route to a heavy ends at its
  stand-off point (the first spot outside the heavy's own threat ring that is under the cap, read from the threat map),
  and the squad attacks from there. They flee like anti-air
  squads from armed enemies in reach (gunships included), unless escorts cover them, and stop once out of reach (with
  a little hysteresis). The heavies they hunt don't set off the flee; instead, after a shot with a long reload
  (5 s or more), each unit steps out of the target's reach on its own and comes back once reloaded while the rest of
  the squad fights on (shoot and scoot), instead of the whole squad walking back to the attack group. Heavies that
  could only be attacked from inside an uncovered flee zone aren't picked, so escorted heavies wait for the army.
  Mines and aircraft never flee; aircraft get no cap. Per unit `antiheavy_max_group` (default 0 = no limit) caps how
  many units of that type one anti-heavy squad holds: squads only grow by merging, and a merge that would go over it
  is skipped. The path cap, squad flee check and cover check are now shared by anti-air and anti-heavy
  (`ISquadTask`); anti-air behaves as before.
- **Capturer hides when loaded** (per unit `capture_hide`, default 0 = off; shipped 2.0 on `vehcapture`). A unit whose
  captured units (Zero-K's `capture_controller` rules param) cost more than `capture_hide` x its own metal cost retreats
  to the closest haven and stays there, ignoring the retreat wait timeout, until enough of them die or are lost to drop it
  back under that line. Its captured units go back to the enemy if it dies.
- **Raider production floor** (`quota.raider`, `raider_per_mex`, `raider_max`; all default 0 = off; shipped 1, 1.0, 12).
  The scout quota's twin for production: while we have fewer raider units (main role `raider` or a role bound to it,
  alive and not on a scout task, plus queued in factories) than `raider` + bonus, a factory that can build a raider builds one, picked by its
  `factory.json` tier weights. The bonus is the scout formula (reachable enemy mexes / enemy players x `raider_map_size`
  curve (missing = `scout_map_size`; shipped `[[8, 1.0], [20, 4.0]]`) / all players x `raider_per_mex`), with reachability judged for a starting raid group (`quota.raid[0]` power,
  `thr_mod.raid`, `thr_mod.distance.raid`). `raider_max` caps `raider` + bonus but never cuts `raider` itself.
- **Raid roaming spots** (`quota.raider_spot`, missing = old roaming; same keys and defaults as `scout_spot`). Raid groups
  with no enemies known roam to the best-scored spot (near the enemy, unseen for longest, not defended by known static
  enemies, not on our side) instead of the shared farthest-mex list. Groups claim spots separately from scouts; the
  group re-picks once the spot is in our LOS, turns dangerous (then it is blocked for 10 s) or its destination was
  changed by something else. Contested clusters still come first; with no spot left it roams the old way.

- **Guards interpose** (`guard.interpose`, default `[120, 600]`). While a mobile armed ground enemy or an unknown radar dot, seen now, is
  within 600 of the guarded unit, its guard moves to a spot 120 towards the nearest one (at most halfway), instead of
  only following with the engine Guard order. A Guard order is queued behind the move, so from the spot it follows the
  guarded unit, staying on the enemy's side. It is re-sent a spot when the enemy or the guarded unit shifts it. `[0, ...]` turns it off.
- **Anti-air leash** (`antiair` block in `behaviour.json`). Mobile AA squads (main role `anti_air`) used to chase the
  nearest known aircraft anywhere on the map, so they followed planes home into enemy territory alone.
  - `leash` (default -1 = off): only chase an aircraft within this distance of home, meaning one of our attack or
    defend group leaders or the base. An aircraft already in weapon range is always engaged. With no aircraft
    near home, the squad stays with the nearest attack group, as it already did with no target.
  - `own_ground` (default `false`): also counts as near home when the spot the squad would shoot from is covered
    by our buildings or static defences (the area defend groups treat as ours, radius `defence.infl_rad`), or when
    our armed units other than the squad have influence under the aircraft and beat the enemy's, not counting the
    plane's own share.
  - `fire_spot` (default -1 = off): check enemy threat where the squad would stand to shoot, this fraction of its
    shortest weapon range short of the aircraft, instead of under the aircraft.
  The shipped `behaviour.json` sets `leash` 800, `own_ground` true and `fire_spot` 0.9.
- **Anti-air early flee** (`antiair.flee_margin`, default -1 = off; shipped 300). AA squads used to move away only once
  hit. Now, on every update, when a mobile ground enemy we see now that can hit ground targets (or a moving radar blip
  low enough not to be a plane) is within its ground weapon range + this margin of any squad unit, the squad paths (threat-capped) to the nearest
  safe spot further from it: an attack/defend group leader, a defended mex cluster or the base. It re-plans every 2 s
  while the danger stays and goes back to normal work once it is gone. With `antiair.flee_ally_threat` (default -1 = off; shipped 10)
  and `flee_ally_radius` (500) there is no early flee while our and allied mobile armed units (not AA, not aircraft)
  and static defences that can hit ground (weapon range up to 2000, so no superweapons) within that radius of the leader, each at its power × √(health %) (nanoframes don't count), minus the threat of the enemies that set off the flee, add up to that much power
  (artillery's `ally_threat`, net of the enemy): AA moving with an army stays with it, and flees once the army leaves,
  dies or is outweighed. If `flee_margin` is set and `flee_ally_threat` is missing, it defaults to 10.
- **Artillery flee cover is net of the enemy.** The `artillery_flee_margin` check now needs the `ally_threat` escort
  power at the artillery's spot minus the summed threat of the enemies that set off the flee (each counted once) to
  reach `ally_threat`, so an escort the enemy outweighs no longer holds artillery in place. For this check, static
  defences that can hit ground (not superweapons) count as cover too, at full-health power. Firing-spot cover is unchanged.
- **Mobile AA no longer joins attack groups.** In the shipped `behaviour.json`, cloakaa, amphaa, shieldaa, vehaa,
  jumpaa and tankaa had the `support` attribute, which adds the support role. Support units walk to the nearest attack
  or defend group and join it, so these AA never entered the anti-air task and never chased aircraft. The attribute is
  removed from them; they now use the AA task (leash, own ground, and staying with the nearest attack group when there
  is no aircraft to chase).
- **Anti-air moves are always threat-aware.** AA squads no longer fall back to plain engine orders that ignore threat:
  - no path to the target: go to a safe spot (attack group, defended mex cluster or base) instead of fight-moving at it;
  - no path to the disengage spot: same safe-spot search instead of a straight move;
  - hit with no safe path: threat-aware path to base instead of a straight fight-move;
  - last resort: threat-aware path to the commander instead of a Guard order;
  - regroup: each unit paths to the gathering point instead of fight-moving to it.
  When even that finds no path, the squad holds where it is (weapons still fire) and retries on the next update.
- **Anti-air firing spots.** AA squads now judge the attack task's firing spots (`IFighterTask::Attack`)
  against their own strength: a spot or the walk to it with more threat than the squad can take counts as dangerous,
  so they hold or pick the least dangerous spot instead of walking in. Target choice and firing spots use the same
  allowance (squad strength x `thr_mod.base_bonus` / `thr_mod.distance.aa` at the spot).
  At a firing spot AA now fights from the spot instead of taking an Attack order, so the engine never chases a
  plane past it (`IFighterTask::isFireSpotChase`, new `CCircuitUnit::FightFrom`; other tasks unchanged).
- **Anti-air target checks.** An unidentified radar blip is taken for a plane only when it is at least 50 elmos above
  the ground, so AA no longer walks to a ground unit's dot it can't shoot. The ground is the highest terrain within the
  radar error (96 elmos) around the dot, and never below the water surface, so ships and units by cliffs don't pass. When judging threat at a firing spot, only
  the plane's own threat at that spot is taken off (none outside its ground range, none for a pure fighter), so a
  plane can no longer make real ground threat under it disappear.
- **Anti-air path threat cap.** Every AA path request passes a threat cap (squad strength with the strictest
  `thr_mod.distance` and loosest `base_bonus` of start and goals, never below the threat where the unit stands),
  so routes go around known defences instead of through them. With no capped route the squad holds; only the
  last escape to base, after being hit, may ignore the cap.
  A unit that can't find a capped route back to its squad when regrouping leaves for its own AA task, so it
  doesn't keep the whole squad in regroup (no targets) or get dropped as stuck. AA walks to the firing spot it
  judged when picking a target, not to the aircraft itself. `own_ground` leaves out the squad's own influence, so
  AA can't call its own surroundings in enemy land "ours" and creep forward.
  A unit split off that way can't merge back for 30 s. While engaging, AA units farther than 2x their range from
  the aircraft get no firing spot and keep following the squad path (`IFighterTask::fireSpotReach`, off for other tasks).
  During regroup only units outside half the regroup distance get a path back; the rest hold. While engaging, AA
  re-orders on a target tile change only once the aircraft moved 1/4 of its air range (`IFighterTask::retargetMove`,
  off for other tasks). Leash, `fire_spot` and the engage check use the AA range against aircraft, not the longest
  weapon range.
  Only `leash`, `own_ground` and `fire_spot` default to the old behaviour; the other AA changes above apply to every config.
- **`guarded` unit attribute.** Any unit type with `"attribute": ["guarded"]` (for example artillery) gets a guard
  slot that follows all the `guard` rules, from when it finishes until it dies. A builder with the attribute gets a
  slot whatever `max_workers` says. Guarded units never guard others and don't count toward `max_share`. Flying units and static defences get no slot.
  The safe check leaves out the guarded unit's own influence, so an armed unit can't call its own spot safe.
  Guarded-unit slots have their own `max_share` pool (`guarded_max_share`, -1 = same as `max_share`), so builder slots
  can't use up the whole share. Their safe check also leaves out squadmates and every other guarded unit, so a squad
  or a group of artillery can't call its own spot safe. For a support unit, which follows the nearest attack or
  defend squad, the members of those squads count as squadmates.
  The safe check (all slots) now leaves out every slot's guard, not only its own, so two vips side by side don't each
  count the other's guard, release their own together, then pull again.
  For an army unit the safe check also looks at its squad's attack or defend point, the way a builder's job location is
  checked, so artillery gathering at base for an attack takes a guard along. A point within the unit's weapon range is
  treated as its target, not a destination, and is ignored.
- **Configurable builder guards** (`guard` block in `behaviour.json`, [#3](https://github.com/tellistone/CircuitAI-wires3/pull/3)).
  Early unarmed builders get a guard slot that one combat unit fills.
  - `roles` (default `["raider", "riot"]`): main roles that may guard. Before, only raiders and riots could, and that was hardcoded.
  - `max_workers` (default 3): a builder gets a slot if the worker count, commander included, is below this when it
    finishes. Before, this was a hardcoded 3. 0 turns guards off.
  - `max_share` (default 1.0 = no limit): the most of each role's units that can guard at once, counted by
    acting main role. For example, 0.3 means 30% of raiders and 30% of riots, rounded up so a single unit of a role
    can still guard.
  - `pull_range` (default 800): an empty slot pulls the nearest eligible unit within this distance. Eligible means idle
    or on a raid or defend task, never a scout or a member of an attack squad. Before, a slot only filled when a unit
    asked for a new task.
- **Guard exit conditions.** The guard goes back to normal duty when:
  - its builder retreats;
  - its builder has been safe for `safe_time` seconds (default 5). Safe means allied influence, minus the guard
    itself, is at least `safe[0]` and enemy influence is at most `safe[1]`, both where the builder stands and
    where its current job is;
  - it stands in enemy threat above `threat_ratio` times its own threat. The builder then gets no guard for
    `threat_cooldown` seconds (default 10, -1 turns this off).
- **Guard damage exit** (`guard.damage_exit`, default `true`). A guard that takes damage is released at once, and its
  builder gets no guard for `threat_cooldown` seconds.
- **Geothermal plants** ([#29](https://github.com/tellistone/CircuitAI-wires3/pull/29)). The energy pick used to skip
  every building that needs a vent, so `energygeo` was never built. Now, when a known vent is free, has no more enemy
  surface threat than `economy.energy.geo.threat` (default 1.0), is outside allied zones and the builder can reach it,
  and the geo is under its `economy.energy` limit and quick enough to build, it is built exactly on that vent, before
  fusion and singu are considered. No free vent, or the limit reached, never stops other energy. Every 10 s one finished
  geo at a time morphs into `energyheavygeo` once average metal income and game time pass `economy.energy.geo.morph`
  (`[<income>, <second>]`, default off; shipped `[30.0, 900]`), metal isn't empty, energy isn't stalling, and the geo
  is at 90% health or more with no more threat on it than `geo.threat`. A morph still running after 5 minutes stops
  blocking the next one.
  `behaviour.json` gains `energygeo` and `energyheavygeo` entries.

### Changed

- **Lance, Merlin, Phantom and Racketeer behave as artillery, with heavies as targets** (`antiheavy.as_artillery`, shipped on; missing =
  off). Anti-heavy units on the ground with a long reload (5 s or more) that are not mines or melee units (main role
  anti_heavy, or snipe_target and disarm_target, which `role.as` binds to it) now get
  the artillery task (one unit each) instead of anti-heavy squads, the army or support tasks, always, not only while
  a heavy is around. It works as artillery does (`artillery` block): shoot from where it stands when that spot is
  safe and covered, otherwise walk to a covered safe firing spot within range, otherwise stay put while safe and
  covered or move behind the nearest attack or defend group (`follow_dist`), and flee from enemies within their
  range + `artillery_flee_margin` (Lance: 150, its own `artillery_flee_margin`). Differences from artillery:
  - Its targets are the heavies and commanders anti-heavy squads hunt, mobile or not, instead of buildings, and it
    fires only at those in LOS (radar blips are still walked to). In range: mobile first, then one its shot kills,
    commanders, the strongest, the nearest. Out of range, it walks only to mobile heavies while any is known, and to
    static ones (Stinger, Faraday, fusions, ...) otherwise. A target that the ready shots of other anti-heavy units targeting it would kill (over 1.1x
    its health and shield) is left to them, so several Lances don't spend their shots on one small heavy.
  - Safe is not only threat-free: also where our cover there (mobile armed units and static defences within
    `ally_radius`, as the flee counts them), minus the threat there, still reaches `ally_threat`, so it shoots from
    behind the army in a fight instead of waiting for a lone heavy. A spot to walk to also stays within the route cap
    (`max_path_threat`).
  - A heavy it hunts is neither a flee danger nor makes its spot unsafe to shoot from while its weapon is ready and
    it out-ranges the heavy or the heavy is within its range; while it reloads that heavy counts like any other enemy,
    so it steps back after a shot.
  - No hold fire: the attack order fires at the target, and it fires at will otherwise. The attack order is cancelled
    as soon as it no longer attacks (no target, no cover, fleeing): the engine would otherwise follow a heavy that walks
    away, whatever the move state, and fire at it once only radar sees it.
  - Following the army, it walks a route to its safety spot to the end instead of stopping the moment it is covered
    again (all artillery), so it doesn't stop and start at the edge of cover.
  - Lance retreats at 65% health, not 99%: standing under cover in fights, any hit sent it home.
  - Going idle (after our own stop orders, or a finished attack) no longer replaces its task with a new one: it
    decides again on the next update, keeping its route, its walk to safety and its flee timer.

  These units no longer count as artillery escorts. Ultimatum, Scorpion, Widow, Skuttle and aircraft keep the
  anti-heavy squads, whose overkill check now counts these units' ready shots too (`CMilitaryManager::GetAhReadyDamage`,
  shared). The squads' safe-spot test takes the target's threat off as the threat map drew it
  (`CThreatMap::GetEnemyThreatAt`), not its full threat inside its ring, so no other threat hides behind it. The ANTIHEAVY log line covers them
  too (hunting = walking to a firing spot, parked = holding or following).

- **The choke lines go round who owns the ground, armies included.** The current, enemy and front lines were cut
  between territory, which only buildings make, so our line could run through ground the enemy army held and behind
  ground ours had taken, and against a scouted enemy outpost the enemy line left the enemy's unscouted
  base outside it. Now they go round held ground: each region's owner as the `sides` tint shows it (the side
  with buildings there; contested by both sides' buildings, each side's worth a third of the other's metal there, or
  by the other side's threat at a third of the owner's;
  nobody's with no buildings), once it has owned it for 20 s, with the enemy's side of the map counting as theirs
  where nobody owns it. Enemy mobiles count for a minute after they were seen, enemy buildings until seen dead,
  neither once the AI has seen their spot empty. Contested and nobody's ground between the sides keeps our line and
  theirs apart, so an enemy army in our ground pulls our line back behind it. Each side's ground counts only where it
  joins that side's main ground (on its side of the map) without crossing the other's, so an enemy outpost deep in
  our ground doesn't wrap our line round it. Held ground replaces territory (20 s to join, 60 or 120 s to leave)
  everywhere: pockets qualify when the ground right outside them isn't the enemy's, and the radar planner weighs and
  places by it.
  - The lines were each one cheapest cut, which could leave an entrance off a line when a cheaper set of chokes
    further out also split the sides. Our line is now every choke out of our ground into a region the enemy can
    walk to without crossing our ground, and the enemy line its mirror round theirs. The front line was the chokes
    both cuts shared; it is now the chokes where our ground meets theirs, neither side contested.
  - The forward line and forward objectives (D: `choke.objective.enable`, `gain`, `power`, `retry`) are gone. The
    objectives were the forward line's only reader, and were off by default.
  - Our line and the ranked enemy chokes count the enemies held ground counts: armed mobiles seen in the last
    minute, not the last 3 minutes, aircraft aside, and none whose spot was seen empty. What we saw of a ranked choke
    counts for a minute too, so a choke seen 2 minutes ago with its army since forgotten isn't undefended.
  - A ranked enemy choke counts as seen (and so can be undefended) only for the lower of the shares of its gap and of
    the ground a main-tower range beyond it on the enemy's side in our LOS lately, not the gap alone.
  - The `sides` widget draws the front line as a white rim round the other casings, so a front choke that is short
    shows orange (the front line hid it). It draws an enemy line choke dark red (defended) when enemy ground-hitting
    towers cover all of its gap and pink (undefended) when they don't, and no longer marks unranked or enemy-held
    chokes off the lines. A region's info box says when the lines still take it otherwise.
  - A choke of our line is short (orange, and what hold slots and fortifying go for) also when our ground-hitting
    towers don't cover all of its gap, not only when its towers are short of the enemy army outside it.
  - Hold slots go to the most short choke, not the top-ranked short one: the biggest shortfall (the enemy army
    outside it over its towers), and where no choke has one, the least covered, the higher rank on a tie. A slot
    moves once another choke is 1.3× as short (it was 1.3× the rank).
  - Only finished towers the turret picker counts as defence (`CTurretPicker::IsDefence`) arm a region or cover a
    choke, for both sides. One Big Bertha covered every choke in its range, so none of our line was short, and a
    nanoframe covered its choke from its first second. Claw mines, missiles and other mobile buildings no longer count
    at all, and a cheap building in a region the other side owns (an enemy radar by our base) contests it only when it
    is worth a third of the owner's buildings there.

- **Scored tower spots weigh what the turret picker does** (with `choke.spot.enable`). `FindSpot` scored a tower's
  spot by its goal's approach traffic, enemy buildings, height and view only, so a defence point's or a choke's tower
  ignored our buildings, the line chokes and the front that a picker turret weighs. Now it adds the picker's A (our
  and allies' unarmed buildings in range, at cost × `turret.ally`), C (the best line choke in range, by its depth in
  range and with its economy share, as the picker's C) and F (`turret.front` × the known enemy buildings' influence at the spot), as an order counts them
  (`CTurretPicker::GetSpotShare`), so those keys tune scored spots too. Hold spots don't take them.

- **The threat graph follows the enemy army's mix.** Walkers, tanks and hovers gated the graph as soon as one of
  them was seen. In a logged game, a bot factory seen at 10:08 (2% of the enemy army) turned a tanks-only graph of
  122 regions into 38, moving every choke. Now the graph is built from a few masks, one per way of walking (each
  ground type's, the amphibious bots', the hovers'), and a mask gates by its share of the enemy army seen plus a
  300-metal prior: on at `choke.gate_share`, or as the biggest once the army reaches 300 metal, off below half of
  `choke.gate_share`. A mask that stops being a big part of the army stops shaping the graph, so the first type seen
  (the only one, and so the biggest) no longer gates for the rest of the game, and a mix near the line doesn't flip
  it back and forth. Until a mask first gates, the graph assumes vehicles (the ground types that climb the least)
  instead of the opening default's walkers, tanks and hovers together, which gated until the opening ended (a
  factory scouted for every enemy team, or 5 minutes): the graph started with the bots' few regions and snapped to
  the tanks' many minutes after the first enemy units were sighted. After that, an army that died or faded under the
  prior keeps the masks it had.

- **Spiders and jumpers count for the kbots' mask.** A promoted spider type added the cells spiders climb to, which
  on most maps joined every region into one; a promoted jumper type opened every wall a jump crosses. Now a jumper
  type's cost counts for its own type walking, and a spider type's for the ground type that climbs the steepest
  (bots), so their chokes are where kbots' are. Their traffic and reach still use their own cells.

- **The turret picker leaves traffic out against spiders and jumpers.** While spiders and jumpers are
  `choke.gate_share` of the enemy army (until they fall below half of that), the picker drops T, the enemy routes
  under the turret, so a turret pays for itself in our buildings, known enemy buildings or line chokes in range.
  Scored tower spots (`choke.spot`) still weigh traffic.

- **The threat graph keeps at least 12 regions where the map allows** (`choke.region.min_count`). Gated by bots,
  some maps merged into 2 or 3 big regions, with few chokes left to defend. A build with fewer regions now runs
  again up to 4 times, `choke.region.merge` raised towards 1 and `choke.region.min_area` lowered towards a quarter,
  and keeps the build with the most regions. The `CHOKE graph` log line says when it relaxed and to what.

- **Terrain alone rebuilds the threat graph at most every 5 minutes.** Zero-K's craters and the ground levelled under
  buildings change which cells the gating types can cross through every fight. The graph was rebuilt each time the
  30 s mask check found a change, 10 times in 13 minutes in one logged game, and each rebuild could move
  chokes and regions that choke defence and holds act on. A terrain change now waits until 5 minutes have
  passed since the last rebuild, unless it opens a new crossing: newly crossable cells joining two of the graph's
  regions (a wall blown through, a terraformed ramp), which rebuilds it at the next mask check (at most 30 s). A
  change in the gating masks still rebuilds at once.

- **The turret picker's choke bonus grows with how deep the choke is in range** (`turret.choke_depth`, default 1).
  C was worth all of `turret.choke` anywhere in range, as every target is, so a turret only had to reach the choke
  with its outer range, and walk, threat, view and the targets behind it kept it there. Now C is `turret.choke` ×
  (1 − depth × the choke's distance ÷ range): all of it on the choke, nothing at the edge. 0 keeps the old flat bonus.
  A choke of our current line also adds `turret.choke_econ` (default 1) × our economy: the cost of our and allied
  energy, pylons and factories in our territory, split among the current line's chokes by the traffic through each
  (mexes steer the traffic, so they aren't counted again). A pass that shuts in the base is worth far more than one
  no route uses. A choke of the enemy line adds a flat `turret.choke_enemy` (400); one on both lines, both. A tower
  covering a choke halves its C for the next one by as much as it covers it (fully standing on it, less reaching it
  with its outer range), and the search's upper bound counts the depth too, so it stays exact. One choke carries at
  most `turret.choke_cap` (1000) of C. A choke gets none until it has settled after a graph rebuild or while enemy
  artillery is on it, as choke defence waits. A spot counting a choke's economy share doesn't count those buildings in
  A again. Choke defence and the picker split by traffic through one `CChokeMap::GetTrafficShares`.
- **Lanes are found without `choke.enable` too**, and the turret picker and the spot scorer never put a tower on one,
  so a turret drawn onto a choke doesn't close a narrow pass to our army. Only with `choke.enable` are they also kept
  free of every building on the blocking map.

- **Anti-heavy squads hunt, park and fire more** (`antiheavy` block: new `keep_sec` 30, `spacing` 150, `max_group` 2).
  They ignored heavies they could shoot, idled in small groups at base, flip-flopped at the front and spent little time
  firing. Now:
  - Hunt: only mobile heavies start and keep it (buildings stay targets); it lasts `keep_sec` after the last sighting,
    and new or repaired anti-heavy units (Lance with its support attribute too) join squads meanwhile. The army pull
    takes a unit for a heavy within its weapon range + 30 s of walking (in a fight: weapon range).
  - Squads: at most `max_group` units of a type (or its `antiheavy_max_group`), never merged, units `spacing` apart.
  - Targets: a long-reload weapon (5 s or more) walks in to 0.9x weapon range of a heavy we see; one only on radar
    draws it only to its LOS, and only if that is outside the heavy's threat. Snipers (weapon range over LOS: Lance,
    Merlin) walk in only to a heavy within weapon range + 30 s of walking. Mobile first, then the current target,
    then one other squads have shots ready for, then the nearest; one the ready shots of other squads' units in range
    would kill is left to them. Units attack from the shared firing spots (`IFighterTask::Attack`). One spot test
    for stand-off points, firing spots and park spots: outside the pick zones (or covered), and no hotter than the
    squad's route allowance (not loosened by hot ground where it stands), the heavy's own threat aside where it
    reaches (elsewhere that would hide turrets). The current
    target, the heavy the squad already walks to and their firing spots use the flee end zones instead. With no such
    firing spot a unit in range fires from where it stands, else holds; after the kill it stays (no walk to where the
    heavy died). A target the whole squad holds off from out of range is skipped 10 s (doubling, up to 60 s; each
    target its own). A long-reload squad keeps its target 3 s after it leaves LOS, standing without firing at its
    radar blip. Units still ordered on a dropped target are stopped, so a parked squad (no new route) doesn't go on
    shooting or chasing it. Mines and aircraft keep the escort check at the heavy. Ground units travel on plain moves.
  - Flee: per danger, it starts at its range + max(M/2, its speed x 1 s) and ends M/4 further (M = `flee_margin`);
    pick zones reach start + M/2. Heavies are no danger, except one that out-ranges a long-reload weapon
    while it reloads or is out of reach. With the cover map on, `flee_ally_threat` is weighed against its cover (on
    the attack groups' scale), and an enemy standing outside all cover is never covered; on water, which the cover
    map doesn't cover, our units around count instead. No walk-in for 30 s after a flee, nor for 15 s after no route
    to any heavy was found. With nothing to do, squads look at the way to the army every 5 s (was: every second).
  - Parking (snipers, cover map on): with nothing to attack or walk to, a squad parks at the best covered, safe spot
    no other squad claims, at the front: `follow_dist` behind an attack group (straight back or one of four side
    slots, so several squads fit behind one group). Only when no group offers a spot, a third of the range back from
    a group of towers. Never within 256 of our base. Scored by cover (at most 3x `flee_ally_threat`) x recent heavy
    sightings near it, / (1 + minutes of walking) (half at one minute, a third at two), and halved for 60 s where one
    of ours was sent for repair; kept 30 s, then until another scores 1.3x more. A spot behind a group is kept while
    the group lives, also while it is briefly off the list (the group falls back, an enemy comes near). Parked, units
    hold position, the others on alternate sides of the leader, and walk back only once the squad is more than
    max(256, 2x `spacing`) from its spot.
  - Snipers flee like the others, towards the army, and stop once out of reach; they drop their park spot and pick
    one afresh after the flee (they no longer run back to a park spot, possibly at our base, and stay there).
  - Snipers hold fire only while they attack a heavy (not during the LOS grace, nor while fleeing), and fire at will
    otherwise; the attack on their target still fires.
  - Scoot: no new scoot out of the target's reach (was: out of all ground threat); parked units step back towards
    their spot.
  - An `ANTIHEAVY` log line per unit type every minute: unit-seconds hunting, parked, engaged and fleeing; shots,
    radar-only heavies in range, flees, retreats, scoots and dropped targets.

- **Scouts raid while cut off.** When a scout has no safe route to its picked spot (e.g. it fled into a pocket and
  the danger sits between it and everything else), or nothing could be picked, an armed ground scout goes raiding on a
  "stint": a raid task of its own, which merges, rallies and takes joiners like any raid group. The stint belongs to
  the unit (`CMilitaryManager::SetScoutStint`), so it follows the scout into whatever raid group it ends up in. Guards
  never pull it, and it still counts as a scout for the scout quota and the raider floor. After 10 s, once its group
  isn't fighting, the scout goes back to a scout task, which looks for a safe route again (the spot it gave up on is
  blocked for 10 s). At danger the scout leaves its group at once instead of joining the raid escape to a haven: its
  own flee runs to the nearest safe spot, and no new stint starts for 5 s. Air and unarmed scouts (and scouts in those
  5 s) instead walk to the nearest unseen safe spot they can reach without crossing danger (one capped route query to
  rings of spots around them and our safe frontline spots), and wait 3 s only when there is none. This replaces the
  spot-by-spot retry, which ended in a hold every second while cut off.
- **Scouts flee instead of going home.** A scout standing in threat it can't take now drops its target and runs to
  the nearest spot well clear of the threat (least-threat route), and goes back to scouting once it has been out of
  threat for 2 seconds. The spot it was heading to is blocked for 10 s, so it doesn't walk straight back. The scout
  task no longer sends scouts to the base: a random fallback spot must be no nearer our base than the scout, the last
  resort is our frontline cluster (`FillFrontPos`), and with nothing safe at all the scout stops and picks again a
  second later. The retry ladder no longer ends in a least-threat route through danger (the flee would turn it back),
  and a scout standing in danger no longer blocks good scouting spots because its own start cell made every capped
  route fail. Cloaked scouts on a cloak route don't flee (they sneak through threat on purpose). The low-health retreat
  is unchanged.

- **Constructors freeze in every stall again** (reverts that part of #108). In a metal stall a constructor within
  `ms_pull` x the factory pull no longer starts new spending: constructors hold all new spending in any stall, as
  before #108, and the flee-turret skip is back to its old test. The factory side of #108 stays.

- **ms_pull_army compares metal value** (`economy.json`). Its x is now the known enemy mobile army's metal value per
  enemy team over our army's metal value, constructors and commanders left out on both sides, hidden enemies fading
  as before. It was the two armies' threat, which weights units by `thr_mod` (artillery and bombers at 0 counted as
  nothing on either side) and by health and damage, so a big army of light units could read smaller than a few
  enemy heavies. The `MS_PULL` log line shows both metal values.

- **The threat floor, resign and base gather compare metal value too** (`behaviour.json`; the keys keep their names).
  - `quota.attack_threat_floor`: our army's metal value against the known enemy mobile army's per enemy team (faded,
    no commanders or constructors), the same two numbers as `ms_pull_army`. The `THREAT FLOOR` log lines and the
    Defending / Attacking chat line show metal (`enemy metal: X | our metal: Y`), with the types carrying most of it.
  - `resign.threat`: the game reads lost when the enemy army seen alive is worth more than this x our army's metal
    (enemy constructors no longer count). The `RESIGN` log line shows both.
  - `quota.attack_merge.base_gather` (when `true`): the army at base gathers until it has `quota.attack` power and the
    known enemy mobile army's metal value per ally. It was power against the enemy's total threat, statics and
    commanders included.
  - An enemy nanoframe in LOS (a unit still in its factory) no longer counts in any of these, as our own count only
    once finished. One seen being built that left LOS counts, since it may have finished.

- **Anti-heavy units leave the army while a heavy is around.** Anti-heavy hunting used to switch on for good at the
  first sighting of any enemy heavy (the enemy cost only drops when we see it die), and units already in the army
  never left it. Now it follows sightings: while an enemy heavy has been in radar or LOS within the last 10 s, new
  anti-heavy units get anti-heavy squads and, every 2 s, anti-heavy units in attack and gathering groups that aren't
  fighting or fleeing leave for one; a squad disbands (its units back to the army) once none has been seen for 60 s.
  The gap stops a heavy dipping in and out of radar from sending units back and forth. A unit joins an anti-heavy squad
  of its type nearby with room (within 1000 elmos) rather than walking alone until a merge. Mines are unchanged: always
  their own squad, which disbands once no enemy heavy is known.
- **Raid and attack drop outranging runners sooner.** Both tasks skip an enemy moving away from the leader at 80%
  of the squad's top speed or more; an enemy that outranges us is now skipped from 75% (except anti-heavy, support and artillery
  units, which are chased as before). Outranges: its ground/water
  weapon range (anti-air only units never count, as in the flee's `IsGroundDangerDef`) is over 1.1x ours, so a
  constructor's few extra elmos don't count. Ours: attack's weighted median weapon range (as for siege targets), a
  raid group's highest weapon range. Raid's near-base allowance (which doubles the squared speed limit) no longer
  applies to an outranging enemy. Enemies of unknown type (radar dots) are treated as not outranging. Both use
  `ISquadTask::IsRunningAway`.
- **Squad flee: one state machine, cheaper checks.** Anti-air and anti-heavy squads now share one flee state
  machine (`ISquadTask::UpdateFlee`) in place of two copies; behaviour is unchanged (anti-heavy keeps its wider end
  margin and stops on arrival, anti-air neither). The escort cover check no longer forces a rebuild of the allied unit
  list each time a squad looks (it uses the one the influence map refreshes every few frames; units that died since
  count 0). Anti-heavy target search tests the heavy role before any map or engine read.
- **Commander flee and hide, follow-up to #62.** Jobs near a fight: a job inside an enemy's flee zone is taken when
  allies there plus the commander cover 1.25x the threat reaching it (it used to be skipped whatever the cover), so
  the commander works alongside a winning army. A home fight also needs 1.25x cover, the bar a flee ends at, so a
  fight it starts doesn't turn into a flee at the first hit. Jobs and morph starts keep an enemy for 5 s after it left
  radar and LOS (the flee itself still counts only enemies seen now). No cornered defence while metal is stalling.
  Cover checks no longer force a refresh of the friendly-unit list, and the flee checks in DefaultMakeTask wait for
  the cost map like the rest of it. One danger evaluation per commander per frame feeds every flee, fight, job and
  morph decision. With every flee spot inside a flee zone the commander now counts as cornered (it used to head for
  base anyway). `hide.latch` (commander.json; true in the shipped profiles, missing = on when the flee is on, so the
  "previous" profile keeps a live trigger) replaces the latch that followed `flee_margin`. A flee also ends only once
  no enemy seen in the last 5 s is within reach, so one stepping out of sight doesn't end it mid-way.

- **Repair chases end when the builder doesn't close in** (`retreat.repair_chase: [sec, elmos]`, default `[0, ...]` =
  off; shipped `[3, 64]`). This replaces dropping a repair job by sampling the target's speed (`repair_flee` now only
  has the speed share, used when picking jobs). A builder out of reach of a moving repair target that hasn't cut the gap
  by 64 elmos in 3 s counts as stalled; when no builder on the job is in reach and all are stalled, the job is dropped
  with the `repair_leash` cooldown. The speed test missed units moving at their group's (slowest member's) pace and
  restarted on every pause in a fight.
- **Escort and patrol builders drop the engine's own repair chases.** While patrolling, the engine repairs damaged
  units nearby by itself and chases any that is no faster than the builder (up to about 500 elmos from the patrol
  path). The same `repair_chase` check now catches that: an escort builder then moves instead of patrolling for the
  `repair_leash` cooldown, and a patrol fallback job moves to its spot for the rest of the job, so the engine doesn't
  pick the same chase again.

- **Builders stop chasing units they can't catch** (`retreat.repair_flee: [speed share, sec]`, default `[0, ...]` = off;
  shipped `[0.5, 2]`). A mobile repair target that is not retreating, is out of a builder's reach and is moving away
  from it faster than 0.5 x its own max speed is no longer picked for repair or pulled onto. A repair job is dropped
  once its target keeps doing that to all of its builders for 2 s, and then no new priority repair is made for it
  during the `repair_leash` cooldown, so a unit that stops and starts in a fight doesn't make builders take and drop
  its job over and over. The old leash only fired after a builder had reached build range and then fell 300 elmos
  behind, so a builder as fast as or faster than the target chased it forever.
- **Builders don't follow a repair target into a fight** (with `retreat.repair_safe`). While a builder repairs a
  mobile unit that is not retreating (priority or retreat repair), it leaves the job once the unit's spot has threat
  above the builder's strength in enemy-held area, the same rule job selection already used. The job stays open and
  is picked up again once the spot is safe.
- **Repair leash covers retreat repairs.** `repair_leash` now also applies to HIGH repair jobs (made when a unit
  retreats) once the unit is no longer retreating; before, it only covered priority (NOW) repairs.
- **Retreat repair ends with the retreat.** When a unit leaves its retreat (repaired, or its haven wait timed out), its
  leftover HIGH repair job is dropped, so its builder doesn't follow it back to the front. Priority (NOW) repairs stay,
  under the leash and flee checks.

- **Cheaper attack decisions and firing spots, same behaviour.** Squads read each unit's health (engine calls) once
  per frame for their strength, instead of at every strength check; the firing-spot search used to read the health of
  every unit in the group for each unit it ordered. Firing spots are tried cheapest first, and the walk check (the
  costly part) only runs until a spot passes, so it usually runs once per unit instead of for all ~15 candidates; the
  pick is the same. Threat checks skip working out the allowance where there is no threat (it is always above 0).
  Attack and raid groups share one escape check (`ISquadTask::IsInDanger`, `PullBackEndangered`; they were copies),
  which asks the engine whether a unit is cloaked only for units standing in danger. Raid and anti-air use the shared
  strength sum. In the attack task, `Update()` is split into the per-update part and `Decide()`, the route helpers
  take the group's strength themselves, and the approach check reuses the line check.
- **Cheaper anti-air checks, same decisions except one.** AA target choice now judges aircraft nearest first and stops
  at the first that passes the leash and firing-spot threat checks, instead of judging every aircraft; leash home
  points and squad strength are only gathered once a candidate gets past the cheap checks (blip height, walkable). The ground-height check for
  unidentified radar blips (up to 9 elevation reads) stops at the first read that shows the blip is low, so a blip
  near sea level needs none and most ground blips one; the flee scan runs it only for blips within reach. The
  early-flee scan skips enemies too far from the leader before checking each squad unit. Path requests share one
  helper. One behaviour change: a hit on a squad unit no longer replaces the leader's path while one is still being
  computed (it checked the hit unit's query, so every hit on a non-leader sent a new path request and could drop an
  in-flight flee path).
- **Anti-air resumes hunting as soon as it reaches its retreat spot.** After retreating from a hit, an AA squad
  checked whether it had arrived only every 32 updates (about 30 s), and picked no targets until then. It now checks
  arrival on every update; only the re-plan of the path stays on the 32-update timer.
- **Anti-air flees from mobile bombs.** The early-flee check skipped enemies without an anti-land or anti-water
  weapon, meant for enemy AA, but mobile bombs (imp, snitch, skuttle) have no weapon either, only a death explosion.
  It now skips only units that can shoot aircraft and nothing else, so AA runs from a bomb within its blast radius
  + `flee_margin`.

- **Cheaper geothermal checks, same decisions except one 10 s delay.** Geo buildings are recognised from a list read
  once at start instead of an engine call per energy type, job and scout check. Vent search tries vents nearest
  first and stops at the first one that passes, and a vent the engine says can't be built on (a geo already stands
  there) is skipped for 10 s instead of being asked again on every energy pick, so a vent that frees up is noticed up
  to 10 s later. The vent scan reads features by id and checks each feature type once per game: one engine call per
  feature, where before it cost two wrapper objects and two calls (ZK maps have thousands of trees). A randomised model
  of old against new (200,000 cases each) picked the same vent and the same energy every time, and the vent search
  made about 70% of the old engine calls before the 10 s skip.
- **Faster constructor job choice and reclaim scans, same decisions.**
  - Job choice works out a job's travel cost first, and runs the reach and threat checks only for a job that
    would beat the best so far (nearby or far fallback). A randomised model of old against new picked the same
    job in all 200,000 cases, and in that model ran about a third of those checks (a sixth for a hiding commander).
  - Reclaim scans (new reclaim jobs, a running job picking its next wreck, and the constructor-count reclaim rule)
    read features by id and look up each feature type's metal once per game. Before, every feature cost two wrapper
    objects and up to five engine calls; one with no metal (ZK map trees) now costs one call. A running job checks reach only for a wreck that
    would beat its current pick, so it no longer runs a threat and path check on every tree around it.
  - No reclaim scan when every reclaim job is full and the cap on untaken jobs is reached.
  - `mex_escort` points that aren't `[number, number]` are skipped instead of raising a JSON error.
- **Faster spot picking for scouts and raid groups.** The score of every candidate spot is worked out first, and
  only a spot that would beat the best so far is checked for being ours (an engine query for geothermal vents) and
  for enemy defences. The pick is the same; in a randomised check of old against new it matched in all 200,000 cases
  and did about a fifth of those checks.
- **Roaming raid groups re-plan their route less often.** A group roaming with no enemies known asked for a new
  route to the same destination about every second. It now keeps the route it is walking for up to 3 s, unless there
  is danger at the destination, on the stretch just ahead or to any of its units, or the destination changed.
- **Attack groups re-plan routes to buildings, units standing still and the front less often.** A group planned a
  new route at every decision (about every 2 s), even when it was still walking to the same target or front. It now
  keeps the route it is walking for up to 3 s, while the target moved less than one path square (64 elmos on most
  maps), no unit is in danger, nothing unsafe lies just ahead and the ground it would fight the target from is still
  safe for its current strength. A moving target is re-planned as before, and so is any decision where a unit asked
  for a re-plan (danger ahead, a sudden threat) or right after a unit joined or left the group.
- Attack group target picking checks the cheap things (type, speed) before threat, reachability and height, and the
  front search no longer copies the map's cluster list on every call. Same picks.
- Attack group code reorganised for reading: the near-base threat reference is passed explicitly instead of being
  swapped in and out of the task, one helper runs every route, and the escape, flee destination and target
  selection are separate steps. Same behaviour.
- Scout quota config errors (a negative or non-number `scout` or `scout_max`, a non-number `scout_per_mex`, or a
  `scout_spot` that isn't an object) now log and use the default instead of raising a JSON error. A negative
  `scout_per_mex` used to turn the mex bonus off; it now logs and uses the default 1.0 (use 0 for off), the same
  rule as the raider keys. An explicit `null` for a scout key now means its default too (it used to read as 0, so
  `"scout_max": null` meant no cap), and `true`/`false` are no longer read as 1/0.

- Retreated units waiting to be repaired (at a haven or by builders) now patrol in place instead of back and forth
  between two points, so they stay in range of whatever is repairing them. They still return fire.
- Retreated units now stop well inside the repairer's range (60% of it plus the unit's own radius) before waiting.
  Before, the old patrol point could fall outside a sanctuary's nano tower range, so the unit was never repaired.
  When waiting for a builder, its own build range is used instead of the nano tower's.

### Fixed

- **Big Bertha and the Disco Rave Party no longer skip targets they can hit as behind terrain.** Their arc test
  started the shell 50 elmos above the gun's base (Bertha's `aimposoffset`, where enemies aim at it), checked the
  ground to 44 elmos short of the target, and aimed at the target's base. The engine (`CCannon::HaveFreeLineOfFire`)
  starts it at the aim-from piece (Bertha's is 113 elmos up, the Rave Party's 112) and skips the last 1/16 of the
  distance. Over 101 shot distances from 400 to 5,400 elmos, the old test blocked 21 to 68 more than the engine past a
  100- to 200-elmo ridge or a 40-elmo bump short of the target, and flat shots from about 400 to 2,000 elmos. It now
  starts at 112, skips the larger of 44 elmos and 1/16, and aims 20 elmos up (water: from its surface), and agrees
  with the engine on all but 0 to 5 of those distances.

- **Only one geothermal morphs at a time** (`economy.energy.geo.morph`). The AI used to give up waiting after 300 s
  and start the next geo, while a morph short of metal (it can run well past its 90 s) was still going. It now waits
  as long as ZK reports a geo of ours morphing (the `morphing` rules param), a player-started one included. A
  damaged morphing geo is no longer sent the commander's upgrade stop and added to the commander morph list.

- **Scout slots are per movement type and only for raiders that scout.** The scout quota (`quota.scout` + mex bonus)
  is worked out per movement type, but a raider with the scout attribute compared it with every scout task, so Ticks
  (`mine` role), Fleas, Darts, Swifts, Blastwings and scouts of other movement types used up its slots. It now counts
  only units of its own movement type that scout through the attribute. A `QUOTA scout|raider bonus` log line shows
  each bonus (reachable enemy mexes, enemy players, `*_map_size` multiplier / all players, `*_per_mex`) when it changes.

- **Defence cost refunds go to the right defence point.** `CDefenceMatrix::GetDefPoint` never kept the nearest
  distance it found (`tmp = dist` instead of `dist = tmp`), so in a cluster with several defence points a destroyed or
  cancelled tower's metal could be refunded to the wrong point: one point then looked defended while it wasn't, and
  another would rebuild a tower it already had. A destroyed tower's refund also no longer takes a point's cost below 0
  (`GetDefPoint` falls back to the cluster's first point even when that point holds less metal).

- **ms_pull splits metal again** (`economy.json` `ms_pull` and its multipliers). It had little or no effect:
  - A factory's own build power was left out of the factory pull when it picked its next unit (it had just left its
    last job), so with one factory and no caretakers on it the factory never waited, whatever `ms_pull` said.
  - Since the stall rule, constructors held all new spending in a stall whatever `ms_pull` said.
  - Now, in a metal stall (the constructors' latch, for both sides), a constructor may start new spending while
    constructors pull at most `ms_pull` x the factories, its own build power included; a factory waits 3 s while
    factories, it included, x `ms_pull` pull more than the constructors (not while no constructor spends). An energy
    stall still holds all new constructor spending. The constructors' flee-turret skip uses the same share.

- **Attack groups in line merge again.** A route to another group (reinforcing, idle merging, a rally) ends where the
  line's front row stands, but merging is judged at the group's leader, which stands up to the line's depth behind
  (its row, or turned by facing). A group whose leader walked in a back row could park just outside merge reach
  (`travel_sec` at its slowest speed, with the 20% margin of `reinforce_range`) and never merge. Such routes now end
  the line's depth closer, the merge reach allows for it too, and with no line nothing changes.
- **Attack groups in line engage again.** Two things kept a group in line standing just outside engage range,
  facing the enemy without attacking. A group engages once its leader is within the group's highest weapon or sight
  range of the target, but a route to a target ends where the line's front row stands, and the leader stands its
  row's offset behind (rows are 64 to 90 elmos apart, up to 256 with enemy splash near). So a group whose leader
  walked in a back row stopped short, and a new route from there ended at the same spot. Target routes now end the
  leader's row offset closer; with the leader in the front row, or no line, nothing changes. And a line standing
  facing (a hold, the end of a walk) ignored a new path ending within 256 elmos of where it faced from, so it didn't
  move for a target just out of range; it now always walks a route to a target. Since holding groups stand in line,
  facing the threat, this happened often.
- **Attack groups stay in the fight after a kill.** When a target died, the next pick was a fresh one made from the
  leader: the rest of the fight lost the keep allowance (`quota.attack_keep_threat`), enemies stepping back were
  dropped as runners, and an enemy in range of the front rows but not of the leader was routed to. So the group went
  back to roaming, formed its line (standing at the leader, or walking a route), and engaged again a decision or two
  later, with units leaving their firing spots each time. Worst against units that outrange us, such as Fencers
  (range 600, must stop to fire): they always stand beyond the leader's range and are dropped as runners whenever
  they move. Now an enemy is **in contact** when it is within the group's fire range + 64 elmos of one of its units
  (stragglers aside), or, for a mobile enemy, its own range + 64 reaches one (capped at the group's highest weapon
  or sight range + 0.9x its fire range, so far artillery is still routed to as a siege target), and one of those
  units has a line of fire to it (see "Attack groups don't go for targets behind cliffs"); the current target stays
  in contact out to 1.25x.
  - **Always:** an enemy in contact is engaged at once (no route, no line), isn't dropped for a rejected route
    approach, and counts as already fighting us for the raid factor, the own-ground rule and other groups' target
    claims (all were the leader's fire range + 64).
  - **While engaged** (the fight the group accepted): every enemy in contact gets the keep allowance, isn't dropped
    as a runner, and ranks ahead of every enemy not in contact. A fight is still started at the usual allowance.
  - **Roaming,** enemies in contact rank by `target_dist_mod` like any other and runners are dropped, so a scout or
    raider that pokes the front row and runs doesn't pull the group off its walk.
  - **Stickiness** works as before, except that while engaged a current target out of contact doesn't stay the
    pick over a best in contact.

  The approach line check is unchanged (from the target towards the leader). And when the target dies, the group
  picks the next one at its next update (about 1 s) instead of its next decision (up to 2 s).
- **Attack groups don't go for targets behind cliffs.** Only target routes and firing cells checked for a line of
  fire. A target within the leader's range (a flat 2D distance) was engaged at once, and a firing spot was any
  passable point at 0.9x range. So a group facing a target on a plateau walked to the cliff foot, where it could
  neither see nor hit it, or the engine walked its units the long way round, on no route of ours. Now one line check
  (`CTerrainManager::IsLineClear`: the highest point of each path square in between, aimed from `cell_aim_height` or
  half the leader's height, whichever is higher, at half the target's height, 8 to 32 elmos) also serves:
  - **The pick,** for a target in range or in contact: from one of the units within range or reach of it, else the
    target is routed to, and the route ends where the group can see it. A line of fire starts a fight but doesn't
    keep it: the current target needs none while engaged, so a target stepping behind a crest doesn't make the group
    form its line and route again; the firing spots move the units round it instead.
  - **Firing spots,** judged from the ground at both ends, which is stricter, so a unit at its spot never reads its
    target as out of sight. A spot more than 40 elmos up or down, or across water, also needs a straight walk over
    ground the unit can move on (a rock in a field doesn't drop a spot). A unit with no spot left holds where it
    stands instead of getting a direct Attack order.
  - **The hold-off ban** (6, 12, 24 s) counts a unit within range but out of sight as holding, and no longer waits
    on stragglers or busy units, which the attack order skips (raid groups' 10 s pass too).
  - **An empty target route** (after the firing cells' retry as discs) rejects its targets for 6 s, instead of the
    costliest search there is again at the next decision (a target on a plateau with no way up).
  - **No test** for flying or underwater (below -40) targets, flying groups (gunships), or weapons that arc over
    terrain (`CWeaponDef::IsHighTrajectory`: Rogue, Recluse, artillery). Defend, anti-air and raid groups keep their
    firing spots. Routes and cells no longer test the target's own path square, where higher ground may stand
    behind the target; their lift always cleared it, so they are unchanged.
- **Geothermal plants are actually queued.** Three checks shared with other energy kept geo off the build list in
  practice. The energy-job cap allowed a 500-metal job only while no energy job at all was queued (below 62.5 build
  power), and solar or wind jobs nearly always were; geo now has its own cap of one geo job at a time. The energy
  pick ran only during an energy stall or for an idle constructor with spare metal and nothing else to do; the vent
  check now also runs on every economy pass, like mex. And in a stall the quick-build test used a quarter of the time
  budget, which needed an income of about 22 at 10 minutes; geo now always uses the full 40 s budget (income about 11
  at 10 minutes, 15.5 at the 400 s `since`).
- **Guard slots fill again with riots.** Since `quota.attack_merge.base_gather` false (the shipped default), new
  riots no longer wait in a defend group at base: they walk out alone to reinforce an army. The guard pull skipped
  every unit in an attack task, so riots could only get a slot in the moment they left the factory, and only if a
  builder needed a guard right then. The pull now also takes a unit that is alone in its attack task, isn't fighting
  and isn't the rally host. Squads of two or more are still left alone.

- The `retreat.repair_pull` share cap now also applies when idle builders choose their next job. Before, it only
  limited builders pulled off other work. Urgent jobs outrank everything in job selection, so every idle builder
  took a priority repair whenever there were enough of them, and other work such as metal extractors stalled.
  The cap now applies even when the pull is turned off (`range` 0).
- A guard slot that cancelled itself left a stale entry behind in the guard list.
- The guard safe check subtracted the guard's full power from the allied influence at the builder. It now subtracts
  only what the guard actually adds there, so builders next to turrets count as safe as intended.

## 2026-10-31: Priority repair and escort builders ([#1](https://github.com/tellistone/CircuitAI-wires3/pull/1))

### Added

- **`prio_repair` unit attribute.** Any unit type in `behaviour.json` can now get the urgent builder repair
  that only units with the `heavy` main role got before, without changing its role:
  ```json
  "tankassault": { "role": ["assault"], "attribute": ["prio_repair"] }
  ```
  - Mobile units: when damaged below 90% health but still above their retreat threshold, a builder is sent to repair them.
  - Static units: a finished building with `prio_repair` gets the same urgent repair when damaged below 90% health.
  - Commanders have `prio_repair` by default (every morph level, including dynamic commanders).
- **Builder pull for priority repair** (`retreat.repair_pull: [range, share]`). If nobody takes an urgent
  repair job, the nearest reachable builder within `range` drops its current work for it. The commander is
  included. Builders already on urgent work or another repair are left alone. At most `share` of all builders
  (minimum 1) are on priority repair at once. `range` 0 turns it off.
- **Safety options for priority repair** (`retreat.repair_safe`, `retreat.repair_safe_static`, default `false`).
  When `true`, builders won't take, be pulled onto, or keep a priority repair where enemy threat is higher than
  the builder's own strength in enemy-held ground. Set separately for mobile and static targets.
- **Repair leash** (`retreat.repair_leash: [distance, cooldown]`, `[300, 20]` in the shipped config). Once a
  builder has reached a unit, the priority repair is cancelled if the unit drives more than `distance` beyond
  build range, so builders stop chasing units back into battle. That unit gets no new priority repair for
  `cooldown` seconds. Retreating units are exempt. `distance` 0 turns it off.
- **Retreat wait timeout** (`retreat.wait_timeout`, seconds, default 60, 0 = no limit). A retreated unit waiting
  at its haven with nobody repairing it goes back to duty when the timeout runs out. The timer restarts while a
  builder is assigned to repair it. Planes are not affected.
- **Escort builders** (new `escort` section). Strong attack groups get a builder that follows them, repairing and
  reclaiming as it goes:
  - `min_power`: attack power a group needs to get and keep an escort (0 = feature off).
  - `share`: max share of builders on escort duty (rounded down).
  - `behind`: how far behind the group leader, toward base, the escort stays.
  - `follow`: past this distance from its spot, the escort catches up along a threat-aware path.
  - `range`: only builders within this distance of a group member are picked (default 600).
  - `comm`: allow the commander as an escort.
  - `take_from`: highest job priority an escort can take a builder off: `"idle"`, `"low"`, `"normal"` or
    `"high"` (default). Urgent jobs, repairs and other escorts are never interrupted.

  The escort patrols (auto repair and reclaim) while the group holds or advances, and plain-moves while the group
  falls back toward base. It ends when the group is gone, its power drops below `min_power`, or it goes somewhere
  the builder can't reach.

### Fixed

- Urgent repair jobs were cancelled as soon as a builder started moving toward a unit in combat, because the
  general path safety check treated the combat area as unsafe. This is why heavy-unit repairs rarely happened.
  Urgent repairs now use the same rule as job selection.
- Commanders and builder units with the `heavy` role (such as Funnelweb) never asked for priority repair, because
  the request was only made while on a fighting job. Build, repair and wait jobs now make it too.
- A repair job nobody took now closes once its target is back to full health, instead of lingering.
- An existing repair job for a unit is now raised to the higher priority when a more urgent request comes in.
- Builders no longer take repair jobs targeting themselves.

### Notes

- `behaviour.json` documents all new settings. Unknown `escort.take_from` values are logged and treated as `"high"`.
- Built and compiled for Linux and Windows. Not yet tested in a full game.
