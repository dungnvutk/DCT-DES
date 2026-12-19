# DTS-Cpp | Digital Twin Simulator in C++

**DTS-Cpp (Digital Twin Simulator in C++)** is a C++20 research simulator for **Dynamic Casualty Transportation (DCT)** and **Discrete-Event Simulation (DES)** of ambulance evacuation. The application models casualty demand, hospital capacity, ambulance availability, road-network travel, and patient survival probability.

The entire simulation engine runs in native C++. A lightweight browser interface communicates with the executable over a local HTTP server. **No Python runtime or cloud service is required.**

## Features

- **Map import:** GeoJSON, OpenStreetMap XML (`.xml` / `.osm`), synthetic road demo, and the Thessaloniki paper example.
- **Scenario editor:** place casualty collection points (CCPs) and hospitals, configure immediate/delayed casualty counts, ambulance fleets, bed capacities, ambulance capacity, survival severity, and simulation horizon.
- **Road-network routing:** shortest paths along connected road segments; geographic map scale and travel-time calculation.
- **Static optimization:** five dispatch methods, ambulance-trip schedules, method comparisons, survival CDFs, and CSV export.
- **Dynamic evacuation:** interactive playback, timeline, ambulance breakdowns, road closures, newly discovered casualties, and event-triggered reoptimization.
- **Dynamic survival comparison:** empirical CDFs for Greedy Survival, Advanced DCT, Immediate-first, Reinforcement Learning, and Adaptive Rollout under the same incident schedule.
- **Patient menu:** plot the DCT, Weibull, Sacco RPM, and stochastic survival models with zoom, pan and SVG export.
- **Research tools:** pooled transport, configurable hospital queues, patient-level survival, stochastic incidents and travel, parallel batch experiments, tracking, facility placement search, and GPS travel-time calibration.
- **Project management:** save and load `.dts` files, including road maps, locations, scenario settings, and static results.

## Build and run

If you cloned this repository before its rename, update the remote URL from inside your existing local checkout:

```bash
git remote set-url origin https://github.com/dungnvutk/DTS-Cpp.git
git pull
```


### Prerequisites

- C++20 compiler (Visual Studio 2022, GCC, or Clang)
- CMake 3.22+
- [HiGHS](https://github.com/ERGO-Code/HiGHS) MILP solver
- [Expat](https://github.com/libexpat/libexpat) XML parser

Pinned cpp-httplib and picojson headers are included in `deps/`. HiGHS and Expat must be installed separately.

### Windows (Visual Studio + vcpkg)

With Visual Studio, CMake, and vcpkg installed, run the following in PowerShell. Replace the example vcpkg path with your installation location:

```powershell
git clone https://github.com/dungnvutk/DTS-Cpp.git
cd DTS-Cpp

vcpkg install highs:x64-windows expat:x64-windows

cmake -S . -B build -A x64 "-DCMAKE_TOOLCHAIN_FILE=C:/vcpkg/scripts/buildsystems/vcpkg.cmake"
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure

.\build\Release\digital_twin.exe --serve web
```

### Linux / macOS

Install a C++ compiler, CMake, HiGHS and Expat (with discoverable CMake package configurations), then run:

```bash
git clone https://github.com/dungnvutk/DTS-Cpp.git
cd DTS-Cpp
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure

./build/digital_twin --serve web
```

If HiGHS cannot be found, supply its installation package path with `-Dhighs_DIR=...` when configuring CMake.

Open **http://127.0.0.1:8080** in your browser after starting the executable. The server listens on the local computer only. Press Ctrl+C in the terminal to stop it. An optional port number may be supplied after the web directory.

## Simulator workflow

1. Select **Open map** and load a GeoJSON or OSM XML map, or choose one of the examples.
2. Select **Add CCP**, click a location, and enter immediate and delayed casualty counts.
3. Select **Add hospital**, click a location, and enter the ambulance count and hospital capacity.
4. Set the survival severity (default Moderate) and simulation horizon (1–1440 minutes; default 240). Ambulance Capacity defaults to 1. It is used by Dynamic and Research. Static dispatch methods remain one-patient-per-trip.
5. Choose a static dispatch method and click **Run simulation**, or click **Compare all** to evaluate every static method.
6. Click **Dynamic** to simulate disruptions and changing patient demand on an imported road network.
7. Save the configured scenario as a `.dts` project.

### Patient survival models

The **Patient** menu provides four interactive reference graphs:

| Model | Curves |
|---|---|
| DCT Survival Model | Six scaled log-logistic Immediate/Delayed × Low/Moderate/High curves, used by dispatch. |
| Weibull Survival Model | Four untreated survival curves based on Sun, Argon & Ziya (2018), [doi:10.1287/mnsc.2017.2855](https://doi.org/10.1287/mnsc.2017.2855). |
| Sacco RPM Survival Model | Thirteen triage-score trajectories (RPM 0–12), based on Sacco et al. (2005), [doi:10.1197/j.aem.2005.04.003](https://doi.org/10.1197/j.aem.2005.04.003), [blunt-trauma probabilities](https://patents.google.com/patent/US20050177393A1/en), and [Wang (2011), Table 3.1](https://d-scholarship.pitt.edu/10651/1/wy_dissertation.pdf). |
| Stochastic Survival Model | Six Monte Carlo mean DCT-derived curves with shaded empirical 10th–90th percentile patient ranges; adjustable seed, cohort size and frailty CV. |

The stochastic extension follows the multiplicative frailty framework (Balan & Putter, 2020, [A tutorial on frailty models](https://doi.org/10.1177/0962280220921889)). For a DCT baseline S₀(t) with S₀(0) = p₀, each virtual patient draws a positive lognormal frailty Z with mean 1 and coefficient of variation c. Its modeled probability is S(t | Z) = p₀ × (S₀(t)/p₀)^Z. Frailty is constant per patient; the curves decline monotonically and c = 0 recovers DCT. Default c = 0.35 is an illustrative modeling assumption, not a calibrated trauma parameter. The plot shows the mean of 1,000 samples (initial seed 42) per curve and their nearest-rank 10th–90th percentile probability range, not a confidence interval. Set seed (0–2,147,483,647), samples (100–5,000) and c (0–1), then click **Regenerate**. Indexed SplitMix64/Box–Muller sampling is shared with the Python implementation, and the six groups use common random samples. The plot does not sample actual deaths.

The additional models in the Patient menu are reference visualizations; selecting a graph does not change original dispatch scoring. Research mode can explicitly select patient-specific models. Sacco curves are stepwise and stop at 360 minutes rather than extrapolating. Older projects without ambulance capacity load with the default of 1.

### Static dispatch methods

| Method | Description |
|---|---|
| DCT | Time-expanded mixed-integer optimization of expected survivors. |
| Immediate-first | Paper benchmark prioritizing immediate casualties. |
| Reinforcement Learning | Scenario-trained policy (200 training episodes). |
| Earliest Arrival | Greedy selection based on earliest predicted hospital arrival. |
| Greedy Survival | Greedy selection based on predicted survival probability. |

The static comparison includes expected survivors, transported patients, cumulative arrivals, runtime, empirical survival CDFs, and downloadable comparison CSV. Selecting a trip highlights its route.

The static horizon limits **pickup time**, so hospital arrival may occur afterward.

## Dynamic evacuation

The Dynamic window simulates individual ambulances and patients under scheduled incidents.

Set **Ambulance Capacity** (1–1000) in the scenario or directly in Dynamic. All five dynamic policies use it. Each trip carries up to capacity waiting patients from one CCP to one hospital, limited by available hospital beds. Beds are reserved for each assigned patient, even before pickup. Partial loads are allowed; no waiting for future patients or multi-stop pooling is modeled. Travel and loading assumptions remain those of the original Dynamic engine (instantaneous pickup/admission, 35 km/h on unrestricted roads). Changing capacity resets the replay and clears the comparison CDF. Map labels show onboard patients / capacity, and hovering an ambulance shows its assigned patient IDs. The status includes completed trips.

With capacity >1, Greedy Survival maximizes the sum of predicted survival for each feasible batch, and Immediate-first prioritizes the number of immediate patients before arrival time. Advanced DCT retains full remaining-horizon vehicle flow; each candidate trip has an integer vehicle count x and group-specific integer passenger counts y, constrained by x ≤ sum(y) ≤ capacity × x, per-group demand and hospital beds. Onboard groups remain together during road changes, repair or replanning. Capacity 1 uses the original single-patient formulation. The optimizer now retains a feasible greedy warm start and evaluates the selected schedule against an independently generated continuous-time greedy plan.

| Policy | Description |
|---|---|
| **Greedy Survival** (default) | Reactive dispatch using predicted patient survival and current road access. |
| **Immediate-first** | Reactive dispatch prioritizing immediate casualties, then earliest predicted arrival. |
| **Advanced DCT** | Event-triggered rolling-horizon MILP that reoptimizes the remaining evacuation plan, including ambulance positions and onboard patients. |
| **Reinforcement Learning** | Scenario-trained tabular Monte Carlo control chooses a feasible dispatch heuristic at each idle-ambulance decision. |
| **Adaptive Rollout** | Solver-free multi-start search over continuous-time multi-trip schedules, refined by feasible whole-batch swaps. |

### Dynamic reinforcement learning

RL trains in the same C++ event engine on up to 200 nominal episodes (fixed seed 0 by default). The state consists of nearest hospital, elapsed-horizon bucket, immediate-patient share, remaining waiting-patient share, and free-bed-to-waiting-patient ratio, each of the latter four discretized into four buckets. Its three actions are survival-maximizing batch selection, earliest predicted arrival, and immediate-first batch selection. Every-visit Monte Carlo estimates the remaining realized team reward (sum of survival probabilities for patients admitted by the horizon, minus reward already earned at the decision). Epsilon-greedy training anneals exploration from 0.60 toward 0.05; evaluation uses the learned greedy action, falling back to the survival rule for unseen states. It filters candidate trips to predicted arrival within the horizon and uses the same route, reservation, and batch logic regardless of the action.

Training excludes the real scheduled incidents, so RL does not receive future event information. During evaluation it responds to discovery, failure, repair, and closures through the live state and feasible route choices. It does **not** retrain after incidents. This is a lightweight scenario-specific heuristic-selection RL baseline, not a neural network, a direct patient-level RL optimizer, or a guaranteed improvement over Greedy Survival/Advanced DCT. The state is intentionally approximate; unexpected events can produce unseen states. Training reuses the routing cache and stops after a bounded work budget (5 million patient/group/candidate inspection units), retaining completed episodes only. The Dynamic status reports completed episodes and learned states; the API also reports unseen-state dispatches and rule counts under the `rl` result object. The CDF includes RL automatically. Optional JSON inputs `"rl_training_episodes"` (1–200) and `"rl_seed"` (0–2147483647) control reproducible training. Original dynamic experiments include RL and report its training counts. Fixed-seed training is deterministic on the same build.

### Adaptive Rollout (Dynamic and Research)

Unlike the large time-expanded MILP, this policy uses a bounded set of constructive simulations to find a feasible evacuation plan. Each trial estimates the cumulative patient score by the common observation horizon, rather than choosing only the highest-survival next batch.

1. Construct a continuous-time survival-first seed schedule using current ambulance positions, road access, patient groups and hospital capacity.
2. Generate alternative schedules using predicted survival per travel minute, urgency (estimated loss from postponing transport), immediate-first, throughput, a mixed rule, and deterministic priority perturbations.
3. Compare completed schedules under the original **sum of individual survival probabilities** objective, not the heuristic priorities. In Dynamic, compare onboard delivery count first, preserving existing onboard reservations.
4. In Dynamic, refine the best complete plan by trying whole-batch swaps between or within ambulance itineraries. Reject swaps with unreachable routes, late arrivals or worse survival. Patient uniqueness, seats and hospital bed counts are preserved because complete batches and their destinations move together.
5. Execute through the existing DES engine, replanning when new incidents change the operational state.

Research uses the same constructive priorities but plans nominal future trips for currently idle ambulances, preserves existing commitments, and executes only each selected schedule's first wave. A joint predicted hospital calendar accounts for competition among proposed batches and existing reserved/queued patients for beds, teams and operating rooms. The actual Research event engine still controls travel, queues, treatment, patient overrides, and disruptions. Travel/service estimates are nominal; future incidents and sampled hidden patient states are excluded by default. The optional oracle setting remains available. Research uses no Dynamic trip-swap refinement.

| Setting | Dynamic default | Research default |
|---|---:|---:|
| `rollout_trials` (1–48, includes seed) | 12 | 8 |
| `rollout_work_budget` (1,000–10,000,000 inspection units) | 300,000 | 200,000 |

Set these in the Dynamic optimization panel (top-level JSON) or Research optimization panel (nested `research` JSON). Dynamic always retains its existing continuous greedy seed, and the budget bounds additional trials and swap refinement; Research's budget includes the seed and calendar evaluations, with reactive greedy fallback if no complete usable plan is generated. The budget is deterministic, not a wall-clock deadline; routing, the seed construction in Dynamic, and actual simulation also consume time. An interrupted search retains completed feasible candidates only. Both modes report `rollout_diagnostics` (seed and selected predicted scores, selected trial, completed trials, budget status and planning time); Dynamic also reports accepted whole-trip swaps. Research summary-only experiments report aggregate rollout timing and fallbacks. The UI exposes comparison, playback, diagnostic CSVs, and the experiment policy selector. Greedy Survival remains the default.

This is an approximate nominal optimization, not a proof of optimality or a guarantee of higher realized survival under uncertain incidents. Research's mean-time, currently-idle-fleet lookahead and joint calendar are approximations, especially with stochastic travel, queue changes or batch-fill waiting. Published Static benchmark methods are unchanged.

**Reproducible synthetic comparison** (optional, standard-library Python): `python test/rollout_benchmark.py path/to/digital_twin --csv rollout_results.csv`. The script runs identical inputs and incident schedules for each policy, with 12 heterogeneous small grid scenarios (four containing deterministic disruptions) and a 144-patient Dynamic grid. Research additionally uses constrained reusable hospital resources and stochastic travel in six cases. The MILP solve limit is 0.25 s in these comparisons (override both engines via `--dct-limit`). Training time is included in RL end-to-end runtime.

| Dynamic (13 cases) | Mean expected survivors | Median end-to-end runtime |
|---|---:|---:|
| Greedy Survival | 19.9538 | 0.0037 s |
| Immediate-first | 13.9931 | 0.0032 s |
| Advanced DCT | 20.2501 | 0.2603 s |
| Reinforcement Learning | 19.6764 | 0.0134 s |
| Adaptive Rollout | 20.3505 | 0.0048 s |

| Research (12 cases) | Mean expected survivors | Median end-to-end runtime |
|---|---:|---:|
| Greedy Survival | 13.6193 | 0.0047 s |
| Batch MILP | 12.8621 | 0.0238 s |
| Advanced DCT (Lookahead) | 12.5086 | 0.0253 s |
| Adaptive Rollout | 13.9095 | 0.0098 s |
| Reinforcement Learning | 13.6353 | 0.0239 s |

Example run on one Linux machine (C++20, -O2, HiGHS 1.13.1; process startup and JSON I/O included). Dynamic Rollout beat/tied/lost against Greedy Survival in 10/1/2 cases and against Advanced DCT in 6/1/6. Research Rollout beat/tied/lost against Greedy Survival in 7/0/5 against Lookahead in 10/0/2, and against Reinforcement Learning in 7/0/5. Research runtimes were remeasured with RL included (default 30 training episodes). These fixed synthetic cases are development tests, not independent operational validation, and speed depends on hardware, map and solver settings.

### Controls and incidents

Use **Play/Pause**, **Step**, **Reset**, or the timeline slider to inspect the selected policy's replay. Add incidents before running or pause and add an incident at a valid future simulation minute.

| Incident | Required information |
|---|---|
| Ambulance failure | Start minute, ambulance ID, repair duration. |
| Road closure | Start minute, segment ID, closure duration. Select a road on the map to populate its ID. |
| Discover patients | Discovery minute, CCP ID, immediate and delayed counts, injury time. |
| Hospital shutdown | Hospital ID and closure duration. |
| Partial road obstruction | Road segment ID, remaining speed percentage and duration. |
| Ambulance reinforcement | Hospital ID and number of additional ambulances. |
| Patient deterioration | Delayed patient ID. Changes to Immediate before admission. |
| Emergency patient transfer | Disabled ambulance ID, idle rescue ambulance ID and transfer duration. |
| Establish new CCP | Projected map X/Y, immediate/delayed counts and injury time. |
| Communication failure | Global dispatch outage duration. |
| Fuel shortage / refueling | Ambulance ID and refueling duration. |

All eight new incidents are supported by the five Dynamic dispatch policies. Research additionally supports bed and medical resource reductions. Select an incident from the dropdown; only applicable inputs are shown. Choose New CCP and click the map (or enter projected coordinates), or choose road closure/slowdown and click a road for its segment ID. The map displays hospital closure, reduced-speed segments, rescue travel, patient transfer, refueling and newly created locations/vehicles; status includes communications, transfer and deterioration counts. See the shared incident semantics below.

Incident IDs are one-based. Times are absolute simulation minutes. Repair and reopening are scheduled automatically. A patient's injury time must not be later than discovery.

Advanced DCT reoptimizes at relevant disruptions while communications are available. Each solve is initialized with a validated greedy flow on the MILP lattice. The incumbent is accepted only if feasible and at least as good as this seed under the MILP objective. A separate continuous-time greedy schedule is projected from the current state, without future incidents; the selected MILP schedule must match or improve its predicted onboard delivery count and expected survival, otherwise the continuous greedy schedule is executed. This is a nominal safeguard, not a guarantee of superior realized outcomes after new disruptions.

All Dynamic policies now evaluate whether predicted handover fits the same observation horizon; all actual trips use the same continuous route travel times. The MILP uses conservative time ticks only for planning, and a configurable planning window. The independent greedy schedule also protects against feasible journeys lost to rounding or a shorter window. Adaptive step coarsening and a variable budget control model size; oversized models use the continuous greedy plan.

**Advanced DCT solver settings** (top-level scenario JSON or Dynamic controls):
| Setting | Default | Meaning |
|---|---:|---|
| `dct_time_limit_seconds` | 5 | HiGHS per-replan solve budget (0.001–120 s) |
| `dct_mip_gap` | 0.01 | Relative MIP gap target (0–1; set 0 for exact proof attempts) |
| `dct_time_step_minutes` | 1 | Nominal lattice granularity (0.25–10 min) |
| `dct_planning_window_minutes` | Scenario horizon | Maximum projected MILP window; continuous baseline still covers remaining observation horizon |
| `dct_model_variable_budget` | 100,000 | Model size limit (1,000–1,000,000 variables) |
| `dct_adaptive_step` | true | Coarsen the planning lattice when the estimated model is large |

The Dynamic result contains `solver_diagnostics` per replan: model size and construction time, solve time and status, bounds and relative gap when available, seed and incumbent objectives (including onboard bonus), continuous projected survival, and selected plan. The Analysis/CDF UI shows and exports these rows; `quality_fallbacks` counts continuous-plan safeguards separately from solver/model errors (`fallbacks`).

The dynamic map legend identifies ordinary, rescue/transfer and refueling phases, casualty collection points, hospital closures and road restrictions.

### Survival CDF

Click **Survival CDF** to compare all five dynamic policies from minute zero to the same observation horizon, using identical initial inputs and scheduled incidents.

- **Horizontal axis:** survival probability at hospital arrival.
- **Vertical axis:** cumulative percentage of all patients.
- Initial and subsequently discovered patients are included.
- Patients not admitted by the horizon contribute a survival probability of zero.
- Survival for admitted patients is calculated using actual arrival time minus injury time.
- Curves shifted toward higher probabilities generally indicate better outcomes.

Unlike the static pickup horizon, the dynamic horizon limits observed **hospital admissions**. Scheduled incidents are session-local. Playback is precomputed; changing the incident schedule invalidates the prior replay.

## Map formats and routing

| Format | Support |
|---|---|
| GeoJSON | WGS 84 points, lines, polygons, and collections. Roads are identified by supported OSM `highway` or road-layer tags. Untagged lines are accepted when there are no explicitly tagged roads. |
| OSM XML | Referenced nodes/ways and Overpass inline coordinates (`out geom;`). Only drivable tagged ways become roads. Arbitrary XML and OSM relation-only geometry are not supported. |
| Thessaloniki example | Published travel times for matching CCP/hospital coordinates; straight-line estimates for other marker pairs. Static simulation only. |

Routing uses directed shortest paths at 35 km/h on unrestricted roads, including access between markers and nearby road segments. GeoJSON/OSM import preserves `road_directions`: 0 (bidirectional), 1 (first to last), -1 (last to first); explicit `oneway` tags and implicit one-way motorway/roundabout tags are recognized. Old maps default to bidirectional. Static dispatch uses distinct outward and return travel times. Place CCPs and hospitals within 250 m of a routable road. Non-noded crossings and gaps remain disconnected. Partial road obstruction incidents temporarily reduce segment speed; turn restrictions, lane restrictions, other traffic and posted speed limits are not modeled.

The application can open earlier Python version 3 `.dts` road projects and version 1 paper examples. It reconstructs the road view and scenario but does not restore Python raster layers or old results. Version 2 image-only imported maps require reimporting their original geographic file.

## Extended research workflow

The **Research**, **Experiment**, **Placement**, and **GPS validation** menu buttons provide an opt-in research environment. The original static policies and published paper benchmarks are preserved. Dynamic supports multiple-patient transport independently of Research, with the prior behavior at capacity 1. A routable road map is required for the extended engine. Research settings, hospital resource counts, patient overrides, incidents and ambulance capacity are saved in native `.dts` projects. They do not silently alter the original engines.

### 1. Multi-patient ambulance trips

Set **Ambulance Capacity** (1–1000) and run Research. Each vehicle can load up to that many waiting patients from one casualty collection point and unload them at one hospital. The capacity is enforced at assignment and boarding, and reservations prevent duplicate assignments. Configure loading and unloading duration per batch; optional batch-fill waiting occurs at pickup when seats remain, and can add newly available patients from that CCP before loading. Routine trips do not include transfers between ambulances or multi-CCP/multi-hospital stops; emergency rescue transfers can be scheduled as incidents.

Research offers seven policies:
- **Greedy Survival**: selects a feasible batch with maximum predicted sum of individual survival probabilities.
- **Immediate-first**: prioritizes more immediate patients, then predicted survival and arrival time.
- **Earliest Arrival**: prioritizes the earliest estimated handover.
- **Batch MILP**: HiGHS integer set-packing/matching over candidate batches for currently idle ambulances, ensuring each vehicle and patient is used at most once and fixed hospital capacity is respected. It is not the original full-horizon DCT or Advanced DCT. Generated candidates use ranked chunks; solver limits, verified feasible greedy warm starts and diagnostics are available. This is a heuristic online optimizer, not a guarantee of the globally optimal multi-patient schedule.
- **Advanced DCT (Lookahead)**: Research-specific rolling lookahead MILP over bounded itinerary columns, with unique patients, vehicles and fixed-capacity admissions constraints. Predicts successive trips using the Research patient score, service times and resource calendar, then executes only the first trip of each selected itinerary before reconsidering current state. This is an approximate multi-trip adaptation, not the identical Dynamic time-expanded formulation; hypothetical extra hospital congestion is approximated.
- **Adaptive Rollout**: solver-free multi-start nominal fleet rollout and shared-resource-calendar scoring, executing the first wave of the best predicted schedule. See the Dynamic and Research rollout description above.
- **Reinforcement Learning**: shared tabular Monte Carlo rule learner trains in the same Research event engine for nominal episodes (default 30), without scheduled or stochastic future disruptions. It selects a feasible survival/earliest/immediate rule; the evaluation uses actual live resource and incident states.

Research optimizer settings include `solver_time_limit_seconds` (2 by default), `solver_mip_gap` (0.01), `lookahead_minutes` (60), `lookahead_trips` (4), `lookahead_choices_per_vehicle` (4), `rl_training_episodes` (30), and `rl_seed` (0). Adaptive Rollout uses the additional settings and diagnostics described above. The shared rule learner and rollout priority rules live in `src/policy.hpp`; the published static formulation remains separate. Research and Dynamic have different resource/scoring semantics, so cross-engine score comparisons still require explicit harmonization.

**Compare policies in Research.** Click **Compare policies** next to **Run research** to run a summary-only comparison of the same scenario. By default it includes Greedy Survival, Batch MILP, Advanced DCT (Lookahead), Adaptive Rollout and Reinforcement Learning; choose 2–7 methods under **Comparison methods**. It uses the same map, assumptions, event schedule, horizon and seed, constructing a fresh engine for each policy. Compare expected survivors, difference from Greedy Survival (or first successful selected policy), arrived/treated counts, survival CDF and total runtime. The CDF reflects the selected scoring endpoint (treatment initiation or hospital handover); patients not scored by the horizon contribute zero. RL diagnostics show actual completed episodes, learned states, training budget status and training runtime. Export CSV for summary metrics and full JSON for probabilities and training diagnostics. Failures are displayed separately, not treated as zero outcomes. For individual playback use **Run research**.

The existing scenario-trained, tabular Monte Carlo RL policy is reused; it learns which of three feasible dispatch rules to apply on nominal training episodes, rather than training a deep neural network or optimizing unconstrained patient assignments. Scheduled/random future disruptions are excluded from training. This is a scenario-specific baseline, not an independent out-of-sample training protocol or a guarantee of superior survival. The evaluation seed and configured training seed/episodes are retained across the comparison.

`metrics.total_seconds` includes initialization, training (for RL), and evaluation; `metrics.training_seconds` is zero for non-RL policies and reports the training phase for RL. The pre-existing `metrics.seconds` remains evaluation-loop runtime and should not be used alone to compare RL against non-learning methods. The same five policies are preselected in **Experiment** by default; other policies remain available.

### 2. Hospital discrete-event resources

Check **Hospital resources** to enable triage, a priority waiting queue (immediate first, arrival time and patient ID as ties), treatment, recovery and bed release. Each treatment occupies a bed and a medical team; immediate patients also require an operating-room slot in this simplified model. Teams and operating rooms are released when treatment completes, beds after recovery. Temporary bed-capacity reductions do not interrupt existing treatment; new treatment starts only when capacity is available. The scoring timestamp is **treatment initiation** (patients not started by the horizon score zero). If resource mode is off, fixed cumulative admissions capacity is used and scoring occurs at hospital handover (after unloading). Queue prediction at dispatch uses a cached deterministic resource calendar with estimated team/OR release, bed occupancy/recovery, known arrivals, reservations, and triage priority. It uses expected service times instead of hidden sampled future completion times, and is not a forecast of future incidents. Multi-patient and lookahead queue predictions remain approximate.

Configure hospital bed counts in the scenario editor, and medical-team/operating-room counts, triage, treatment and recovery times in Research. Zero teams or zero immediate-treatment OR slots can prevent treatment. Occupancy utilization can exceed 100% temporarily after a capacity drop; no patients are forcibly removed.

### 3. Individual patients and heterogeneous road speeds

Research supports model choice and individual initial-patient overrides: DCT severity, Weibull published case, Sacco RPM, stochastic DCT frailty, injury minutes before start, triage, lifetime multiplier, treatment and recovery durations. Patient IDs are assigned in CCP order, immediate then delayed, prior to overrides. Sacco curves are not extrapolated beyond 360 adjusted minutes; invalid horizons/parameters are rejected. The additional survival curves are illustrative literature models, not validated clinical decision models.

New GeoJSON and OSM imports preserve `road_types` (highway tags) and a local geographic projection. Set base speed and optional speed overrides such as `{"primary":50,"residential":25,"track":15}`. Research uses time-weighted shortest paths and segment-specific travel durations; unclassified/older roads use base speed, short marker access connectors use 35 km/h. Duplicate road segments retain the first class. Original Static uses distance-based routing at 35 km/h. Dynamic retains this behavior on an unrestricted network and switches to time-weighted routes when a partial speed restriction is active.

### 4. Stochastic simulation, incidents and tracking

Set a seed and nonzero coefficients of variation (CV) to sample bounded log-normal travel times, loading/unloading/treatment/recovery times and patient lifetime multipliers. The configured mean is the distribution's untruncated mean; samples are bounded to 0.25–4 times the mean, so extreme CVs change the actual sampled mean. Exogenous stochastic ambulance failures and new-casualty discoveries use exponential inter-event times at configurable per-hour rates. They are generated without policy lookahead and use separate random streams. Travel, loading, and unloading draws are indexed by replication seed, ambulance ID, operation type, and occurrence; changing the order of another ambulance’s trips does not consume its random draws. Scheduled incidents also include the nine incident types described below, in addition to road closures, failures, discoveries and temporary hospital bed reductions. Road closure/reopening triggers live route updates; a failed vehicle pauses its current assignment and resumes after repair. On repair/reroute a new deterministic route duration is used; no detailed mechanical model or hidden future event knowledge is assumed.

### Extended incidents shared by Dynamic and Research

All times and durations are minutes. In the JSON examples below, each object is an entry in the `events` array (or saved `research_events` in the C++ project). IDs are one-based; new ambulances, CCPs and patients append IDs at creation time. Schedule events referencing newly created IDs strictly after their creation; invalid IDs at event time are rejected. Initial IDs follow existing ordering. At most 2,500 total ambulances, 25 CCPs and 50,000 patients including additions are supported. Playback limits include the scheduled fleet. Durations are positive; UI accepts up to 1,440 minutes. For events at the same time as a trip arrival, exogenous interruptions are processed before the admission. Events are processed as they occur, not revealed to the optimizer/RL training beforehand.

| Incident | Example JSON event | Response and limits |
|---|---|---|
| Hospital shutdown | `{"kind":"shutdown","time":30,"id":1,"duration":20}` | Prevent new trips/admissions to the closed hospital; release pre-pickup reservations and redirect intact onboard batches to reachable open hospitals with capacity (or hold until feasible). Advanced DCT replans. In Research, active treatment and recovery continue; waiting hospital patients resume treatment once reopened, without interhospital transfer. Shutdowns overlap by count. |
| Partial road obstruction | `{"kind":"slow","time":30,"id":1,"duration":20,"speed_factor":0.5}` | Segment speed becomes 50% of its normal value. Both engines recompute time-weighted routes from current positions; the strongest overlapping speed restriction wins, full closure takes precedence, and each restriction expires independently. Speed factor 0.05–0.99. |
| Reinforcement | `{"kind":"reinforce","time":30,"id":1,"ambulances":2}` | Add 1–100 ambulances at the hospital, with appended IDs and normal global capacity. No additional beds. Research utilization denominator starts at each ambulance's activation time; reinforced vehicles can also experience stochastic failures. |
| Deterioration | `{"kind":"deteriorate","time":25,"id":3}` | Change a delayed patient to Immediate if not already admitted (Dynamic) or scored/treated (Research). Update prioritization and the triage-specific survival curve using original injury time. No retroactive survival change, automatic death or physiological progression. Sacco's RPM-based probability is unchanged unless RPM is separately configured. Already immediate/treated targets are logged as skipped. |
| Rescue transfer | `{"kind":"transfer","time":35,"id":1,"rescue_id":2,"duration":3}` | Conditional request: source must actually be broken down with onboard patients, rescue ambulance idle and reachable, communications online, and full batch must fit. Rescuer travels to source and waits the transfer duration, then takes the entire batch with its bed reservation and original injury times; source remains failed. Source repairing first or rescuer failing cancels rescue. Unreachable/invalid state requests are logged as skipped; no teleportation, split loads or automatic rescue scheduling. An incident road change can block or reroute rescue travel. |
| New CCP | `{"kind":"new_ccp","time":30,"position":[500,350],"immediate":2,"delayed":3,"injury":20}` | Append a new map-coordinate CCP and patients. New location becomes eligible for routing when discovered; unreachable locations remain unserved. Seeded random discoveries still target the initial CCP list in Research. |
| Communication loss | `{"kind":"communication","time":30,"duration":15}` | Global pause of new dispatch, rescue launches and central Advanced DCT replanning; existing transports and local safety rerouting, hospital care and incident processing continue. Communications restore automatically; overlaps extend outage until all end. This is a central-dispatch availability model, not detailed packet loss or delayed reporting. |
| Fuel shortage/refueling | `{"kind":"fuel","time":30,"id":1,"duration":10}` | Temporarily stop vehicle at its current position; onboard patients retained. Dynamic releases uncollected reservations as for a breakdown; Research pauses the existing assignment. Real breakdown and fuel delays overlap until both end. Refueling alone does not authorize a breakdown rescue. No fuel consumption, range, fuel depot or refuel travel model. |
| Medical resource shortage (Research only) | `{"kind":"resources","time":30,"id":1,"duration":20,"teams_lost":2,"ors_lost":1}` | Requires hospital resources enabled. Reduce new available treatment-team and OR slots independently (0–1,000 loss each, at least one nonzero). Existing treatment continues; new treatment starts obey effective slots. Overlapping losses add and restore independently. |

For planned incidents, reproducibility is controlled by the schedule and the existing seed. In Research, only breakdowns and discoveries have built-in random event generators; the new incidents are explicitly scheduled, not automatically sampled. All five Dynamic policies share the new incident physics; RL nominal training still excludes scheduled incidents and its learned model is not updated mid-run. Rescue/transfer movement is excluded from Advanced DCT and Adaptive Rollout's available fleet until completion, then reoptimization returns the vehicle to regular service. Both Advanced DCT and Adaptive Rollout execute continuous travel times; the Advanced DCT model uses conservative rounded planning ticks. Both engines retain the road access approximation and the existing survival-scoring semantics. New Research metrics include transfers, deterioration count, final fleet and CCP count; vehicle exports include activation minute. 

For instance, a hospital capacity incident is:
```json
{"kind":"capacity","time":30,"id":1,"duration":20,"beds_lost":2}
```

Research results show an interactive minute slider and play/pause, vehicle phase and onboard/reserved patient IDs, hospital queue/bed counts, patient histories and ambulance trip records. Final metrics include survival by triage, arrivals, treatment starts, evacuation and pickup waiting times measured since injury, treatment wait since handover, distance, empty travel, utilization, trips, optimization time and fallbacks. Export full JSON, individual patient CSV, and completed trip CSV. Playback and tracking may be disabled for large experiments.

**Stochastic frailty scoring in Research:** Choose **Stochastic (DCT frailty)** as the default patient model or in an individual patient override. Set **Stochastic frailty CV** (default 0.35) and the Research seed. One positive frailty is assigned deterministically by seed and patient ID (index ID−1), including newly discovered patients, and remains fixed throughout the simulation; the same initial patients receive the same frailty across dispatch policies. It modifies the DCT probability used in realized scoring at admission/treatment initiation. By default dispatch uses nominal frailty 1 and known lifetime overrides, not hidden sampled patient state. Enable `research.use_latent_patient_state_for_dispatch` (Oracle experiment) only for sensitivity studies that assume perfect knowledge; the exported patient rows record `frailty` (1 for non-stochastic models). For stochastic patients the existing lifetime multiplier can additionally scale elapsed time before computing frailty-adjusted survival; set Lifetime multiplier CV to 0 to isolate the new frailty uncertainty. Frailty CV 0 recovers DCT at identical elapsed times. The model computes expected survivors, not sampled binary deaths; no original Static or Dynamic default changes. Experiments reuse the selected model and sample frailties from each replication seed. JSON: `research.patient_model = "stochastic"`, `research.stochastic_cv = 0.35`; patient override `model = "stochastic"`. Configure these in Research before running a sweep.

### 5. Experiment and Monte Carlo

Save the Research assumptions first. Use **Experiment** to sweep total fleet size, ambulance capacity, severity, policies and replication seeds. Fleet counts are allocated proportionally to the initial hospital fleets (or evenly if all are zero). Explicit ambulance-ID breakdown, fuel and rescue events are ambiguous with a changing initial fleet and are rejected. Reinforcement counts are added to each swept initial fleet. Dynamic experiments reject Research-only bed and medical-resource reductions; remove them or choose Research mode. Each configuration is run with common replication seeds; indexed travel and handling draws are paired by ambulance and operation occurrence, while initial patient parameters and exogenous incident streams are seeded independently. Policies may choose different routes and operation counts, so pairing is not identical leg-by-leg. For deterministic comparisons select **Original dynamic** or **Original static** and one replication. Original dynamic supports capacity sweeps; Original static requires capacity 1. Static and dynamic horizon semantics differ, so these modes are kept separate.

The experiment runner is native C++ with up to eight workers. Research MILP solves are serialized to avoid concurrent HiGHS scheduler issues; legacy MILP experiments run single-worker. The browser polls progress and may cancel after current runs finish; already completed runs are retained. Up to 10,000 runs per request and 250,000 trajectory sample points. The summary includes mean, sample SD, approximate normal 95% confidence intervals (not reported for a single run), paired survivor-score differences against the first selected policy, final metrics and mean survival trajectories with confidence intervals. Failed runs are surfaced rather than silently treated as zero. Export raw runs, summary CSV, or full JSON (including aggregated trajectories). This is exploratory analysis; use sufficient repetitions and independent validation before drawing research conclusions.

### 6. Facility placement

Use **Placement** to test explicit map-coordinate candidates for one CCP or hospital at a time. The nearest-road-vertex sampler assists candidate entry; the current location is always included. Each candidate is evaluated with the chosen Research policy and seed, preserving casualty counts and other facilities. The best expected-survival result (then arrivals, then smallest relocation) is suggested, and the user must apply it. This is a discrete one-facility candidate search; it is not simultaneous global location-allocation optimization or a physical recommendation about real facilities.

### 7. GPS validation and calibration

Load a CSV with `trip_id,minute,x,y` (projected map coordinates) or `trip_id,minute,longitude,latitude` (new map imported with geographic projection). A `timestamp` column with ISO timestamps may replace minute. The backend compares sampled track distance and duration with the weighted route between trace endpoints, computes time bias/MAE/RMSE, cross-track distance, and time-aligned position RMSE. Every Nth distinct group is held out, with optional `group_id` (vehicle, mission, or other correlated group) in CSV or `group` in each API trace; without a group ID, each trip is its own group. Estimate effective speed and residual travel-time CV on training groups only. Optionally preserve relative class speeds by fitting a common speed multiplier; uniform mode clears class overrides. The calibrated map is rerouted before reporting held-out errors when the calibrated speeds are within supported bounds. Apply calibrated speed and optionally CV explicitly. GPS tracks may contain dwell, noisy positions, or non-shortest routes; this is endpoint-based validation, not full map matching or a fitted clinical survival model. No real GPS data were included or tested.

### Native research endpoints and CLI

All research computation runs in C++20. The web UI uses local JSON endpoints. For reproducible runs without the browser:

```bash
./build/digital_twin --research scenario.json
./build/digital_twin --research-compare scenario.json
./build/digital_twin --experiment experiment_request.json
./build/digital_twin --placement placement_request.json
./build/digital_twin --gps-validation traces_request.json
```

A research scenario uses normal project fields and optional `research`, `events`, `policy`, `playback`, `details` and `series_step`. The `--research-compare` command and `POST /api/research-compare` accept a scenario with optional `comparison_policies` array (2–7 distinct Research policy names); they return ordered summary rows with probabilities, metrics, and RL diagnostics, excluding playback/tracking. Experiment/placement/GPS requests wrap a scenario as `project` and respective configuration as `experiment`, `placement` or `traces`. Saved projects use `research_events` and `research_policy`, which the Research CLI also accepts. An explicit request `events` / `policy` value takes precedence. Open [examples/research_demo.dts](examples/research_demo.dts) from the browser **Open project** menu for a synthetic starter scenario. See [test/research.cpp](test/research.cpp) for executable examples and regression checks.

## Source structure

| Path | Purpose |
|---|---|
| `src/main.cpp` | Local HTTP server, command-line entry point, and API endpoints. |
| `src/engine.hpp` | Shared types, interface, and simulation constants. |
| `src/map.cpp` | GeoJSON import, projection, and shortest-path routing. |
| `src/osm_xml.cpp` | OpenStreetMap XML import. |
| `src/scenario.cpp` | Scenario validation and static simulation workflow. |
| `src/dispatch.cpp` | Static dispatch methods, HiGHS optimization, and paper benchmark verification. |
| `src/policy.hpp` | Shared dispatch rule ranking and tabular Monte Carlo learner. |
| `src/patient_models.cpp` | Native DCT, Weibull, and RPM reference survival curves. |
| `src/dynamic.cpp` | Event-driven engine, disruptions, rolling MILP, playback, and patient survival results. |
| `src/research.cpp`, `src/research.hpp` | Extended event engine, pooled dispatch, weighted road network, hospital resources and tracking. |
| `src/experiments.cpp`, `src/jobs.cpp` | Native experiment sweeps, background progress/cancellation, placement and GPS validation. |
| `web/` | Local interactive interface, charts, example maps, and project controls. |
| `test/` | Native C++ regression tests. |
| `deps/` | Pinned header-only dependencies. |
| `CMakeLists.txt` | Build and test configuration. |

## Command-line examples

```bash
./build/digital_twin --map input.geojson
./build/digital_twin --map input.osm
./build/digital_twin --run scenario.dts
./build/digital_twin --dynamic scenario.json
./build/digital_twin --verify-paper
```

The map commands emit normalized JSON geometry. The static run accepts native C++ projects with `"method": "All"` to evaluate all five methods. Dynamic inputs use the scenario fields plus `"policy"` (Greedy Survival, Advanced DCT, Immediate-first, Reinforcement Learning, Adaptive Rollout, or All) and an optional `"events"` array. See [test/dynamic.cpp](test/dynamic.cpp) for an executable sample with incidents.

## Research verification

The C++ port reproduced the six DCT and Immediate-first benchmark cases from Table 4 of the reference study:

| Scenario | Severity | DCT | Immediate-first |
|---|---|---:|---:|
| 1 | High | 6.31 | 3.96 |
| 1 | Moderate | 18.75 | 18.74 |
| 1 | Low | 29.61 | 29.61 |
| 2 | High | 4.22 | 1.03 |
| 2 | Moderate | 15.43 | 13.55 |
| 2 | Low | 26.88 | 26.88 |

Values are modeled expected survivors. The verifier uses published travel-time matrices, checks 40 transported patients per benchmark, and requires an optimal reported solution.

The native routing, dynamic, patient-model and research regression suites passed with GCC, HiGHS and Expat, including all six original paper benchmark cases. Research and asynchronous experiment/cancel, placement and GPS HTTP endpoints were smoke-tested; JavaScript syntax and referenced DOM IDs were checked. A full browser interaction test could not run because Chromium was unavailable in the test environment. Windows/macOS builds have not been independently tested.

## Performance tuning

The engine reuses road topology between dynamic route queries and invalidates it whenever road access changes. Endpoint searches use both coordinate axes, and Dijkstra stops once all requested targets have been settled. Dynamic heuristic dispatch groups only patients with identical site, triage, and injury time, preserving the original patient-ID tie break. RL training reuses integer-time survival values and dense state storage; time-expanded DCT model construction uses hashed row lookup and cached travel times without changing the MILP objective, constraints, gap tolerance or solve limits.

To run a repeatable synthetic benchmark (five runs, median elapsed time; includes result serialization):

```bash
cmake --build build --config Release --target performance_benchmark
./build/performance_benchmark
```

With a multi-configuration generator such as Visual Studio, run `build/Release/performance_benchmark.exe` instead. The benchmark is optional and not a timing-based CI test. It also exercises Advanced DCT at three patient counts with a bounded solve budget and reports peak model variables, solver seconds, timeouts and safeguards. GitHub Actions runs native regression/paper verification and JavaScript syntax checks on Linux and Windows via vcpkg.

Measured on the same Linux runner with GCC `-O1`, HiGHS and Expat, comparing the previous and optimized native command-line executables (five interleaved runs, median, including process startup and JSON I/O):

| Synthetic workload | Before | After | Speedup |
|---|---:|---:|---:|
| Dynamic Greedy Survival, 42 × 42 grid | 0.221 s | 0.064 s | 3.46× |
| Dynamic Immediate-first, 42 × 42 grid | 0.223 s | 0.068 s | 3.29× |
| Static RL, 600 patients | 0.130 s | 0.049 s | 2.66× |
| Static routing + Greedy Survival, 85 × 85 grid | 0.047 s | 0.039 s | 1.20× |

The benchmark outputs matched exactly after excluding elapsed-runtime fields. Twelve additional mixed-incident scenarios matched the three pre-RL dynamic policy outputs, and all six published benchmark cases still passed. These are synthetic tests, not performance guarantees for operational maps. DCT and Advanced DCT remain solver-bound on hard instances; a small incident/replan workload showed no reliable speedup. For deployment, build in Release mode; no approximations or fast-math flags were introduced.

### Extended-incident runtime optimization

The current engine additionally builds an exact nearest-edge bounding-volume index and immutable weighted adjacency graph once per road-network revision. Routing queries create only a local overlay for edges split by marker projection, preserve the original edge/node ordering and tie-breaks, and reuse the base adjacency everywhere else. Full closures and speed restrictions still invalidate the topology and pair-route cache.

Research dispatch computes each site's hospital/triage queue estimate once per candidate arrival, uses partial sorting for the best non-MILP batch, and reuses candidate rankings for colocated idle ambulances within one unchanged dispatch pass. Playback and summary JSON arrays are transferred through PicoJSON's public swap API instead of copying whole frame/result trees; vendored dependencies remain unchanged. Experiment workers reuse private project copies and restore the original hospital fleet allocation before each fleet-sweep run.

Measured against the previous main branch (PR #6), with both builds compiled using GCC C++20 `-O3` and the same HiGHS/Expat libraries. Medians of five interleaved command-line runs including startup, JSON parsing and serialization; the 24-run experiment used three interleaved repetitions. These are synthetic grids, not operational performance guarantees.

| Workload | Previous | Optimized | Speedup |
|---|---:|---:|---:|
| Dynamic Greedy Survival, 42 × 42, playback | 0.091 s | 0.035 s | 2.60× |
| Dynamic Immediate-first, 42 × 42, off-node markers, playback | 0.096 s | 0.038 s | 2.54× |
| Dynamic Greedy Survival, 85 × 85, mixed incidents, summary | 0.745 s | 0.265 s | 2.81× |
| Dynamic RL, 42 × 42, 25 training episodes | 0.115 s | 0.053 s | 2.17× |
| Research Greedy Survival, 42 × 42, 600 patients, playback | 0.241 s | 0.087 s | 2.78× |
| Research Greedy Survival, 85 × 85, 600 patients, summary | 0.210 s | 0.082 s | 2.55× |
| Research experiment, 24 runs, 2 workers | 0.442 s | 0.188 s | 2.35× |

The before/after simulation payloads matched exactly apart from runtime measurements. A separate comparison of 4,000 weighted and unweighted route queries also matched exactly, including path coordinates and segment durations. All eight Dynamic/Research policies matched on a mixed-incident scenario; the native regression suites and six published DCT benchmark cases passed. The optional benchmark executable now also covers off-node markers, road restrictions, larger batches and Research playback/summary. MILP solves remain solver-bound when model size or complexity dominates (a small Advanced DCT incident workload showed only ~1.01× speedup); no solver settings, simulation assumptions or survival curves were relaxed.

## Reference and limitations

Kilanitis et al. (2026), [Optimal Transportation of Casualties to Hospitals after Multi-Disaster Mass Casualty Incidents](https://doi.org/10.1007/s13753-026-00725-x).

The bundled Thessaloniki image is [Figure 2](https://link.springer.com/article/10.1007/s13753-026-00725-x/figures/2), distributed under CC BY 4.0.

This is a **research prototype**, not a validated operational medical dispatch system. Results depend on assumed survival functions, available map geometry, travel speed, hospital capacity, and the configured horizon. RL random sequences and optimal-solver tie-breaking may differ across platforms or from the original Python implementation.
