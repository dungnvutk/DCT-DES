# DCT-DES | Digital Twin Simulator in C++

A C++20 research simulator for **Dynamic Casualty Transportation (DCT)** and **Discrete-Event Simulation (DES)** of ambulance evacuation. The application models casualty demand, hospital capacity, ambulance availability, road-network travel, and patient survival probability.

The entire simulation engine runs in native C++. A lightweight browser interface communicates with the executable over a local HTTP server. **No Python runtime or cloud service is required.**

## Features

- **Map import:** GeoJSON, OpenStreetMap XML (`.xml` / `.osm`), synthetic road demo, and the Thessaloniki paper example.
- **Scenario editor:** place casualty collection points (CCPs) and hospitals, configure immediate/delayed casualty counts, ambulance fleets, bed capacities, ambulance capacity metadata, survival severity, and simulation horizon.
- **Road-network routing:** shortest paths along connected road segments; geographic map scale and travel-time calculation.
- **Static optimization:** five dispatch methods, ambulance-trip schedules, method comparisons, survival CDFs, and CSV export.
- **Dynamic evacuation:** interactive playback, timeline, ambulance breakdowns, road closures, newly discovered casualties, and event-triggered reoptimization.
- **Dynamic survival comparison:** empirical CDFs for Greedy Survival, Advanced DCT and Immediate-first under the same incident schedule.
- **Patient menu:** plot the DCT, Weibull, and Sacco RPM survival models with zoom, pan and SVG export.
- **Project management:** save and load `.dts` files, including road maps, locations, scenario settings, and static results.

## Build and run

### Prerequisites

- C++20 compiler (Visual Studio 2022, GCC, or Clang)
- CMake 3.22+
- [HiGHS](https://github.com/ERGO-Code/HiGHS) MILP solver
- [Expat](https://github.com/libexpat/libexpat) XML parser

Pinned cpp-httplib and picojson headers are included in `deps/`. HiGHS and Expat must be installed separately.

### Windows (Visual Studio + vcpkg)

With Visual Studio, CMake, and vcpkg installed, run the following in PowerShell. Replace the example vcpkg path with your installation location:

```powershell
git clone https://github.com/dungnvutk/DCT-DES.git
cd DCT-DES

vcpkg install highs:x64-windows expat:x64-windows

cmake -S . -B build -A x64 "-DCMAKE_TOOLCHAIN_FILE=C:/vcpkg/scripts/buildsystems/vcpkg.cmake"
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure

.\build\Release\digital_twin.exe --serve web
```

### Linux / macOS

Install a C++ compiler, CMake, HiGHS and Expat (with discoverable CMake package configurations), then run:

```bash
git clone https://github.com/dungnvutk/DCT-DES.git
cd DCT-DES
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
4. Set the survival severity (default Moderate) and simulation horizon (1–1440 minutes; default 240). Ambulance Capacity defaults to 1 and accepts positive integers; it is stored in the project only. All dispatch methods still transport one patient per trip.
5. Choose a static dispatch method and click **Run simulation**, or click **Compare all** to evaluate every static method.
6. Click **Dynamic** to simulate disruptions and changing patient demand on an imported road network.
7. Save the configured scenario as a `.dts` project.

### Patient survival models

The **Patient** menu provides three interactive reference graphs:

| Model | Curves |
|---|---|
| DCT Survival Model | Six scaled log-logistic Immediate/Delayed × Low/Moderate/High curves, used by dispatch. |
| Weibull Survival Model | Four untreated survival curves based on Sun, Argon & Ziya (2018), [doi:10.1287/mnsc.2017.2855](https://doi.org/10.1287/mnsc.2017.2855). |
| Sacco RPM Survival Model | Thirteen triage-score trajectories (RPM 0–12), based on Sacco et al. (2005), [doi:10.1197/j.aem.2005.04.003](https://doi.org/10.1197/j.aem.2005.04.003), [blunt-trauma probabilities](https://patents.google.com/patent/US20050177393A1/en), and [Wang (2011), Table 3.1](https://d-scholarship.pitt.edu/10651/1/wy_dissertation.pdf). |

The additional models are reference visualizations only; selecting them does not change dispatch scoring. Sacco curves are stepwise and stop at 360 minutes rather than extrapolating. Older projects without ambulance capacity load with the default of 1.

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

| Policy | Description |
|---|---|
| **Greedy Survival** (default) | Reactive dispatch using predicted patient survival and current road access. |
| **Immediate-first** | Reactive dispatch prioritizing immediate casualties, then earliest predicted arrival. |
| **Advanced DCT** | Event-triggered rolling-horizon MILP that reoptimizes the remaining evacuation plan, including ambulance positions and onboard patients. |

### Controls and incidents

Use **Play/Pause**, **Step**, **Reset**, or the timeline slider to inspect the selected policy's replay. Add incidents before running or pause and add an incident at a valid future simulation minute.

| Incident | Required information |
|---|---|
| Ambulance failure | Start minute, ambulance ID, repair duration. |
| Road closure | Start minute, segment ID, closure duration. Select a road on the map to populate its ID. |
| Discover patients | Discovery minute, CCP ID, immediate and delayed counts, injury time. |

Incident IDs are one-based. Times are absolute simulation minutes. Repair and reopening are scheduled automatically. A patient's injury time must not be later than discovery.

Advanced DCT reoptimizes at relevant disruptions and uses a five-second MILP solve limit per replan. Feasible incumbents are accepted; solver failure can trigger a reported greedy fallback. Greedy Survival uses continuous travel times, while Advanced DCT rounds each planned travel leg to whole minutes.

The dynamic map legend identifies ambulances by driving-to-pickup, transporting, idle, failed or stranded state, and identifies casualty collection points and hospitals.

### Survival CDF

Click **Survival CDF** to compare all three dynamic policies from minute zero to the same observation horizon, using identical initial inputs and scheduled incidents.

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

Routing uses bidirectional shortest paths at a constant 35 km/h, including access between markers and nearby road segments. Place CCPs and hospitals within 250 m of a routable road. Non-noded crossings and gaps remain disconnected. Traffic, one-way restrictions, and posted speed limits are not modeled.

The application can open earlier Python version 3 `.dts` road projects and version 1 paper examples. It reconstructs the road view and scenario but does not restore Python raster layers or old results. Version 2 image-only imported maps require reimporting their original geographic file.

## Source structure

| Path | Purpose |
|---|---|
| `src/main.cpp` | Local HTTP server, command-line entry point, and API endpoints. |
| `src/engine.hpp` | Shared types, interface, and simulation constants. |
| `src/map.cpp` | GeoJSON import, projection, and shortest-path routing. |
| `src/osm_xml.cpp` | OpenStreetMap XML import. |
| `src/scenario.cpp` | Scenario validation and static simulation workflow. |
| `src/dispatch.cpp` | Static dispatch methods, HiGHS optimization, and paper benchmark verification. |
| `src/patient_models.cpp` | Native DCT, Weibull, and RPM reference survival curves. |
| `src/dynamic.cpp` | Event-driven engine, disruptions, rolling MILP, playback, and patient survival results. |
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

The map commands emit normalized JSON geometry. The static run accepts native C++ projects with `"method": "All"` to evaluate all five methods. Dynamic inputs use the scenario fields plus `"policy"` (Greedy Survival, Advanced DCT, Immediate-first, or All) and an optional `"events"` array. See [test/dynamic.cpp](test/dynamic.cpp) for an executable sample with incidents.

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

The native routing and dynamic regression suites passed, including XML import, all five static methods, all three dynamic methods, closures, failures, discoveries, horizon boundaries, consistency between playback and survival comparison, and patient survival models. The port was compiled and tested using GCC, HiGHS and Expat; the local HTTP endpoints were smoke-tested. The full interactive browser workflow and Windows/macOS builds have not been independently tested.

## Performance tuning

The engine reuses road topology between dynamic route queries and invalidates it whenever road access changes. Endpoint searches use both coordinate axes, and Dijkstra stops once all requested targets have been settled. Dynamic heuristic dispatch groups only patients with identical site, triage, and injury time, preserving the original patient-ID tie break. RL training reuses integer-time survival values and dense state storage; time-expanded DCT model construction uses hashed row lookup and cached travel times without changing the MILP objective, constraints, gap tolerance or solve limits.

To run a repeatable synthetic benchmark (five runs, median elapsed time; includes result serialization):

```bash
cmake --build build --config Release --target performance_benchmark
./build/performance_benchmark
```

With a multi-configuration generator such as Visual Studio, run `build/Release/performance_benchmark.exe` instead. The benchmark is optional and not a timing-based CI test.

Measured on the same Linux runner with GCC `-O1`, HiGHS and Expat, comparing the previous and optimized native command-line executables (five interleaved runs, median, including process startup and JSON I/O):

| Synthetic workload | Before | After | Speedup |
|---|---:|---:|---:|
| Dynamic Greedy Survival, 42 × 42 grid | 0.221 s | 0.064 s | 3.46× |
| Dynamic Immediate-first, 42 × 42 grid | 0.223 s | 0.068 s | 3.29× |
| Static RL, 600 patients | 0.130 s | 0.049 s | 2.66× |
| Static routing + Greedy Survival, 85 × 85 grid | 0.047 s | 0.039 s | 1.20× |

The benchmark outputs matched exactly after excluding elapsed-runtime fields. Twelve additional mixed-incident scenarios matched all three dynamic policy outputs, and all six published benchmark cases still passed. These are synthetic tests, not performance guarantees for operational maps. DCT and Advanced DCT remain solver-bound on hard instances; a small incident/replan workload showed no reliable speedup. For deployment, build in Release mode; no approximations or fast-math flags were introduced.

## Reference and limitations

Kilanitis et al. (2026), [Optimal Transportation of Casualties to Hospitals after Multi-Disaster Mass Casualty Incidents](https://doi.org/10.1007/s13753-026-00725-x).

The bundled Thessaloniki image is [Figure 2](https://link.springer.com/article/10.1007/s13753-026-00725-x/figures/2), distributed under CC BY 4.0.

This is a **research prototype**, not a validated operational medical dispatch system. Results depend on assumed survival functions, available map geometry, travel speed, hospital capacity, and the configured horizon. RL random sequences and optimal-solver tie-breaking may differ across platforms or from the original Python implementation.
