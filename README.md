# DCT-DES — Digital Twin Simulator (C++)

DCT-DES is a C++20 digital twin simulator for casualty transportation and discrete-event evacuation, ported from the Python Digital Twin Simulator. All map parsing, projection, road routing, dispatch optimization, event simulation, and survival scoring run natively in C++. The frontend is local HTML/CSS/JavaScript, not a Qt desktop application. The local browser interface loads maps, places casualty collection points (CCPs) and hospitals, highlights ambulance routes, and compares dispatch methods. The browser frontend uses a local HTTP server; no cloud service or Python runtime is required.

## Build and run

Install a C++20 compiler, CMake 3.22 or later, Expat (XML parser), and [HiGHS](https://github.com/ERGO-Code/HiGHS) with its CMake package. The source bundle contains the pinned cpp-httplib and picojson headers in `deps/`; if they are absent, the first configure downloads them. To use local copies, set `HTTPLIB_INCLUDE_DIR` and `PICOJSON_INCLUDE_DIR` to their header directories.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

On Windows with Visual Studio and vcpkg, install HiGHS with `vcpkg install highs:x64-windows expat:x64-windows`. Configure with `-DCMAKE_TOOLCHAIN_FILE=C:/path/to/vcpkg/scripts/buildsystems/vcpkg.cmake -A x64`. If you installed HiGHS separately, set `highs_DIR` to the directory containing its package config.

Start the program from the repository root. Then open [http://127.0.0.1:8080](http://127.0.0.1:8080) in your browser.

```sh
./build/digital_twin --serve web
```

For the Visual Studio generator, use `.\build\Release\digital_twin.exe --serve web` in PowerShell. Append a port number to use another port. The server listens on the local computer only. Maps and simulations stay on that computer. Python is unnecessary at build time and runtime.

## Simulate a scenario

1. Choose **Road demo** to try a small synthetic network, **Thessaloniki example** for the paper’s Scenario 2 (high severity), or **Open map** to load local WGS 84 GeoJSON or OSM XML. XML exports may contain referenced nodes or inline way coordinates (`out geom;`); only drivable tagged ways become roads. Arbitrary XML and OSM relations are not supported. For a mixed map, tag roads with `layer: "road"` or supported OSM `highway` values. Untagged lines are used when the file has no explicitly tagged roads.
2. Add CCPs with immediate and delayed counts and hospitals with ambulance counts and bed capacities. Place each marker within 250 m of a road.
3. Choose the survival curve and pickup horizon (1–1440 minutes) and run **DCT**, **Immediate-first**, **Reinforcement Learning**, **Earliest Arrival**, or **Greedy Survival**. Use **Compare all** for charts of expected survivors, transported patients, cumulative arrivals, runtime, and the survival CDF (untransported patients = 0%), plus a comparison CSV. Select a method and then a trip to highlight its route.
4. **Save project** downloads an editable dated `.dts` filename. The project stores the map, sites, curve, and results. **Open project** reopens it without requiring the GeoJSON source.

The shortest path uses the actual road segments, with a constant 35 km/h speed in both directions. The distance includes access from the markers to their nearest road segments. Shared vertices and line endpoints that touch other segments form junctions. Road gaps and non-noded crossings stay disconnected. One-way restrictions, traffic, and speed limits are outside this model.

The app can import a Python version 3 `.dts` project with embedded road geometry. It rebuilds the road view from those lines and lets you rerun using the saved sites and counts. For road projects the Python background raster and old result are not restored; projected road geometry is retained. Earlier Python version 1 paper example projects can be opened using the bundled image. Version 2 image-only imported maps need their original GeoJSON or XML. Both C++ and Python use the same survival curves and dispatch rules, but the RL random sequences and ties between optimal schedules can differ.

## Command line and verification

```sh
./build/digital_twin --map input.geojson
./build/digital_twin --map input.osm
./build/digital_twin --run scenario.dts
./build/digital_twin --verify-paper
./build/digital_twin --dynamic scenario.json
```

The first command emits the normalized map as JSON. The second runs the method saved in a native C++ project, where `"method": "All"` selects all five. The third checks DCT and Immediate-first against all six cases in Table 4, including a 40-patient schedule and a reported optimal solve for each. The paper benchmark uses the published travel-time matrices. The interactive demo uses synthetic road geometry.

The DCT and Immediate-first implementation follows the time-expanded integer flow model from [Kilanitis et al.](https://doi.org/10.1007/s13753-026-00725-x). The C++ port uses the HiGHS C API inside the native executable. The RL policy trains for 200 episodes on the loaded scenario before evaluation on that scenario.


## Dynamic evacuation

Open a routable map and configure the CCPs and hospitals, select the horizon, then click **Dynamic**. The default policy is **Greedy Survival**; choose **Advanced DCT** for event-triggered rolling-horizon integer optimization with arbitrary vehicle positions and onboard-patient handling.

- **Play/Pause**, **Step**, **Reset**, and the timeline display the replay of the selected policy, including ambulance IDs, failures and closures.
- Schedule failures, road closures and discovered patients with an absolute minute and a one-based ID. Click a road to select a segment. Repairs/reopening are scheduled automatically. Injury time is absolute and must be no later than discovery.
- Click **Survival CDF** to independently run both policies to the observation horizon with the same incidents. All discovered patients enter the cohort. Survival is computed from admission time minus injury time; unadmitted patients contribute zero. Fallbacks from Advanced DCT to greedy are shown explicitly.
- The rolling solver constructs source and hospital-time flow arcs in C++ and uses HiGHS (five-second solve limit per replan). It rounds travel legs to minutes; greedy uses continuous travel times. The native engine executes the schedule and rebuilds routes after disruptions. There is no advance knowledge of future incidents.

The playback is precomputed before animation, and adding an incident invalidates the prior replay. Dynamic incidents are session-local. The browser UI is not identical to the Python Tkinter layout; the paper image is a static example, and the dynamic window requires real roads. For the paper map, matching markers use the published travel times and others use straight-line estimates. The figure is Figure 2 from Kilanitis et al. (2026), [original figure](https://link.springer.com/article/10.1007/s13753-026-00725-x/figures/2), CC BY 4.0.

## Verification and scope

The C++ regression suite includes routing, XML import (node references, inline coordinates, invalid references), five static dispatch policies, rolling and greedy dynamic policies, discoveries, breakdowns, road closures, observation horizon, playback/comparison parity, and CDF input probabilities. The six original paper benchmark cases are checked separately. C++ RL random streams and optimizer ties may differ from Python. This remains a research prototype rather than an operationally validated clinical dispatch system.
