"use strict";

const $ = id => document.getElementById(id);
const methods = ["DCT", "Immediate-first", "Reinforcement Learning", "Earliest Arrival", "Greedy Survival"];
const width = 1715;
const height = 810;
let project = null;
let outcome = null;
let mode = null;
let pending = null;
let chosenMethod = null;
let chosenTrip = null;
let busy = false;
let dirty = false;

async function api(endpoint, data) {
  const response = await fetch(endpoint, {method: "POST", headers: {"Content-Type": "application/json"}, body: JSON.stringify(data)});
  const result = await response.json();
  if (!response.ok) throw new Error(result.error || "Request failed.");
  return result;
}

function status(message) { $("status").textContent = message; }
function clearResults() {
  outcome = null;
  chosenMethod = null;
  chosenTrip = null;
  dirty = true;
}

function svg(tag, attrs) {
  const node = document.createElementNS("http://www.w3.org/2000/svg", tag);
  for (const [key, value] of Object.entries(attrs)) node.setAttribute(key, value);
  return node;
}

function roadLine(points, color, weight, dash = "") {
  return svg("polyline", {points: points.map(p => p.join(",")).join(" "), fill: "none",
    stroke: color, "stroke-width": weight, "stroke-linecap": "round",
    "stroke-linejoin": "round", "stroke-dasharray": dash, "vector-effect": "non-scaling-stroke"});
}

function drawMap() {
  const map = $("map");
  map.replaceChildren();
  if (!project) return;
  if(project.map.paper) map.append(svg("image",{href:"/thessaloniki.jpg",width:1715,height:810}));
  const features = project.map.drawings || [];
  for (const kind of ["Polygon", "LineString", "Point"]) {
    for (const feature of features) {
      if (feature.kind !== kind) continue;
      const water = feature.layer === "water";
      if (kind === "LineString") map.append(roadLine(feature.paths[0], water ? "#6da8bd" : "#778b88", feature.layer === "road" ? 2 : 1));
      if (kind === "Point") {
        const [cx, cy] = feature.paths[0][0];
        map.append(svg("circle", {cx, cy, r: 4, fill: "#788a87"}));
      }
      if (kind === "Polygon") {
        const d = feature.paths.map(line => "M" + line.map(p => p.join(",")).join(" L") + " Z").join(" ");
        map.append(svg("path", {d, fill: water ? "#c1e2eb" : "#d7e6d7", "fill-rule": "evenodd"}));
      }
    }
  }
  if (outcome && chosenMethod && outcome.results[chosenMethod]) {
    const pairs = new Set();
    for (const trip of outcome.results[chosenMethod].trips) {
      const key = trip[3] + "," + trip[1];
      const route = outcome.routes[trip[3]][trip[1]];
      if (route && !pairs.has(key)) {
        map.append(roadLine(route.points, "#228d7b", 3, "5 3"));
        pairs.add(key);
      }
    }
    if (chosenTrip) {
      const route = outcome.routes[chosenTrip[3]][chosenTrip[1]];
      if (route) map.append(roadLine(route.points, "#2358d1", 4));
    }
  }
  for (const [kind, list, color] of [["CCP", project.ccps, "#8c235f"], ["H", project.hospitals, "#0a678c"]]) {
    list.forEach((site, index) => {
      const [cx, cy] = site.position;
      map.append(svg("circle", {cx, cy, r: 10, fill: color, stroke: "white", "stroke-width": 2}));
      const label = svg("text", {x: cx + 14, y: cy - 13, fill: "#0c3038", "font-size": 19, "font-weight": 700});
      label.textContent = kind + (index + 1);
      map.append(label);
    });
  }
}

function comparisonCharts(container, entries) {
  const colors = ["#08779c", "#a34d20", "#006454", "#7755a1", "#8a6a09"];
  const text = (x, y, label, size = 14) => {
    const node = svg("text", {x, y, fill: "#193a42", "font-size": size});
    node.textContent = label;
    return node;
  };
  function plot(title) {
    const chart = svg("svg", {viewBox: "0 0 525 210", role: "img", "aria-label": title});
    chart.append(text(8, 19, title, 17));
    container.append(chart);
    return chart;
  }
  for (const [title, get, format] of [
    ["Expected survivors", result => result.score, x => x.toFixed(2)],
    ["Patients transported", result => result.trips.length, x => String(x)],
    ["Full runtime (seconds)", result => result.seconds, x => x.toFixed(3)]
  ]) {
    const chart = plot(title);
    const scale = 274 / Math.max(1e-9, ...entries.map(name => get(outcome.results[name])));
    entries.forEach((name, i) => {
      const y = 31 + i * 34;
      const value = get(outcome.results[name]);
      chart.append(text(8, y + 16, name),
        svg("rect", {x: 175, y, width: value * scale, height: 21, rx: 3, fill: colors[methods.indexOf(name)]}),
        text(183 + value * scale, y + 16, format(value)));
    });
  }
  const chart = plot("Cumulative hospital arrivals");
  const count = Math.max(1, ...entries.map(name => outcome.results[name].trips.length));
  const end = Math.max(1, ...entries.flatMap(name => outcome.results[name].trips.map(trip => trip[5])));
  chart.append(svg("path", {d: "M42 35 V174 H510", fill: "none", stroke: "#688581"}),
    text(4, 40, count, 12), text(25, 179, 0, 12), text(399, 197, end + " min from start", 12));
  entries.forEach(name => {
    const times = outcome.results[name].trips.map(trip => trip[5]).sort((a, b) => a - b);
    const points = [[42, 174]];
    times.forEach((minute, i) => {
      const x = 42 + 468 * minute / end;
      points.push([x, 174 - 139 * i / count], [x, 174 - 139 * (i + 1) / count]);
    });
    points.push([510, points.at(-1)[1]]);
    chart.append(roadLine(points, colors[methods.indexOf(name)], name === chosenMethod ? 3 : 1.6,
      ["", "5 3", "8 2 2 2", "2 3", "9 3"][methods.indexOf(name)]));
  });
}

function displayResult() {
  $("results").hidden = !outcome;
  const metrics = $("metrics").tBodies[0], trips = $("trips").tBodies[0], chart = $("comparison");
  metrics.replaceChildren();
  trips.replaceChildren();
  chart.replaceChildren();
  chart.setAttribute("hidden", "");
  $("csv").disabled = !outcome || !Object.keys(outcome.results).length;
  if (!outcome) return;
  const total = project.ccps.reduce((sum, x) => sum + x.immediate + x.delayed, 0);
  const entries = methods.filter(name => outcome.results[name]);
  for (const name of entries) {
    const result = outcome.results[name];
    const row = metrics.insertRow();
    row.classList.toggle("selected", name === chosenMethod);
    const button = document.createElement("button");
    button.textContent = name;
    button.addEventListener("click", () => { chosenMethod = name; chosenTrip = null; refresh(); });
    row.insertCell().append(button);
    for (const value of [result.score.toFixed(2), result.trips.length + "/" + total,
      Math.max(0, ...result.trips.map(t => t[5])) || "—", result.seconds.toFixed(3), result.status])
      row.insertCell().textContent = value;
  }
  for (const [name, error] of Object.entries(outcome.errors)) {
    const row = metrics.insertRow();
    row.insertCell().textContent = name;
    const cell = row.insertCell();
    cell.colSpan = 5;
    cell.textContent = error;
  }
  if (entries.length > 1) {
    chart.removeAttribute("hidden");
    comparisonCharts(chart, entries);
  }
  const assigned = new Map();
  for (const trip of outcome.results[chosenMethod]?.trips || []) {
    const key=trip[1]+":"+trip[2];assigned.set(key,(assigned.get(key)||0)+1);
    const row = trips.insertRow();
    row.classList.toggle("selected", trip === chosenTrip);
    const button = document.createElement("button");
    button.textContent = "A" + trip[0];
    button.addEventListener("click", () => { chosenTrip = trip; refresh(); });
    row.insertCell().append(button);
    for (const value of ["CCP" + (trip[1] + 1), ["Immediate", "Delayed"][trip[2]], "H" + (trip[3] + 1),
      trip[4], trip[5], (100 * trip[6]).toFixed(1) + "%"]) row.insertCell().textContent = value;
  }
  if(outcome.results[chosenMethod]) project.ccps.forEach((site,i)=>{
    [site.immediate,site.delayed].forEach((count,t)=>{
      for(let j=assigned.get(i+":"+t)||0;j<count;j++){
        const row=trips.insertRow();
        for(const value of ["Not transported","CCP"+(i+1),["Immediate","Delayed"][t],"—","—","—","0%"]) row.insertCell().textContent=value;
      }
    });
  });
}

function refresh() {
  $("mapName").textContent = project ? project.name : "Map";
  $("map").classList.toggle("placing", Boolean(mode));
  for (const id of ["ccp", "hospital", "save"]) $(id).disabled = !project || busy;
  for (const id of ["openMap", "demo", "paperDemo", "openProject", "curve", "method", "horizon", "ambulanceCapacity"]) $(id).disabled = busy;
  $("ccp").setAttribute("aria-pressed", mode === "ccps");
  $("hospital").setAttribute("aria-pressed", mode === "hospitals");
  for (const id of ["run", "analysis", "dynamic"])
    $(id).disabled = busy || !project?.ccps.length || !project?.hospitals.length;
  if(project?.map.paper) $("dynamic").disabled=true;
  for(const id of ["openResearch","openPlacement","openGps"])$(id).disabled=busy||!project||!!project.map.paper;
  $("openExperiment").disabled=busy||!project;
  const list = $("locations");
  list.replaceChildren();
  if (project) {
    for (const key of ["ccps", "hospitals"]) project[key].forEach((site, i) => {
      const label = key === "ccps" ? "CCP " : "Hospital ";
      const counts = key === "ccps" ? [site.immediate + " immediate", site.delayed + " delayed"] :
        [site.ambulances + " ambulances", site.capacity + " beds"];
      const element = document.createElement("li");
      element.textContent = label + (i + 1) + " · " + counts.join(" · ");
      const controls = document.createElement("div");
      for (const [text, action] of [["Edit", () => editLocation(key, site.position, i)], ["Remove", () => {
        project[key].splice(i, 1);
        clearResults();
        refresh();
      }]]) {
        const button = document.createElement("button");
        button.textContent = text;
        button.disabled = busy;
        button.addEventListener("click", action);
        controls.append(button);
      }
      element.append(controls);
      list.append(element);
    });
  }
  if (chosenTrip && outcome?.routes[chosenTrip[3]][chosenTrip[1]]) {
    const route = outcome.routes[chosenTrip[3]][chosenTrip[1]];
    $("routeInfo").textContent = (project.map.paper?"Estimated ":"")+route.km.toFixed(2) + " km · " + route.minutes + " min";
  } else if (outcome) {
    $("routeInfo").textContent = project.map.paper?"Published or estimated paper travel times": "Road routing at 35 km/h · " + outcome.unreachable + " unreachable CCP–hospital pairs";
  } else if (project) {
    $("routeInfo").textContent = project.map.paper ? "Paper map: published travel times for matching markers; straight-line estimates otherwise." : project.map.roads.length ? "Place markers within 250 m of connected roads." : "No road lines found.";
  }
  drawMap();
  displayResult();
  staticCdf();
}

function editLocation(key, position, index) {
  pending = {key, position, index};
  const previous = project[key][index];
  const isCcp = key === "ccps";
  $("locationTitle").textContent = (previous ? "Edit " : "Add ") + (isCcp ? "CCP" : "hospital");
  $("firstLabel").textContent = isCcp ? "Immediate casualties" : "Starting ambulances";
  $("secondLabel").textContent = isCcp ? "Delayed casualties" : "Hospital capacity";
  $("firstCount").max = isCcp ? 1000 : 100;
  $("firstCount").value = isCcp ? previous?.immediate ?? 10 : previous?.ambulances ?? 1;
  $("secondCount").value = isCcp ? previous?.delayed ?? 5 : previous?.capacity ?? 20;
  $("locationDialog").showModal();
}

$("locationForm").addEventListener("submit", event => {
  event.preventDefault();
  const {key, position, index} = pending;
  const first = $("firstCount").valueAsNumber, second = $("secondCount").valueAsNumber;
  const location = key === "ccps" ? {position, immediate: first, delayed: second} :
    {position, ambulances: first, capacity: second};
  if (index === undefined) project[key].push(location);
  else project[key][index] = location;
  mode = null;
  clearResults();
  $("locationDialog").close();
  refresh();
});
$("cancelLocation").addEventListener("click", () => $("locationDialog").close());
$("map").addEventListener("click", event => {
  if (!mode || busy) return;
  const map = $("map");
  const coordinates = new DOMPoint(event.clientX, event.clientY).matrixTransform(map.getScreenCTM().inverse());
  if (coordinates.x >= 0 && coordinates.x <= width && coordinates.y >= 0 && coordinates.y <= height)
    editLocation(mode, [coordinates.x, coordinates.y]);
});

function startPlacing(key) {
  mode = mode === key ? null : key;
  status(mode ? "Click the map to place the location." : "");
  refresh();
}
$("ccp").addEventListener("click", () => startPlacing("ccps"));
$("hospital").addEventListener("click", () => startPlacing("hospitals"));
$("curve").addEventListener("change", () => {
  if (!project) return;
  project.curve = Number($("curve").value);
  clearResults();
  refresh();
});

async function task(action) {
  busy = true;
  refresh();
  try { await action(); }
  catch (error) { status(error.message); }
  finally { busy = false; refresh(); }
}

function currentHorizon(){const n=$("horizon").valueAsNumber;return Number.isInteger(n)&&n>=1&&n<=1440?n:240;}
function currentCapacity(){const n=$("ambulanceCapacity").valueAsNumber;return Number.isSafeInteger(n)&&n>=1&&n<=1000?n:1;}
function confirmReplace() { return !dirty || confirm("Replace this scenario and its unsaved results?"); }

async function loadMap(raw, name, demo = false) {
  const map = await api(typeof raw === "string" ? "/api/xml" : "/api/map", raw);
  project = {format: "digital-twin-cpp", version: 1, name, map, ccps: [], hospitals: [], curve: Number($("curve").value), horizon: currentHorizon(), ambulance_capacity: currentCapacity(), method: "DCT"};
  $("horizon").value = project.horizon;
  $("ambulanceCapacity").value = project.ambulance_capacity;
  if (demo) {
    project.ccps = [{position: map.roads[0][0], immediate: 10, delayed: 5}];
    project.hospitals = [{position: map.roads[0].at(-1), ambulances: 2, capacity: 20}];
  }
  clearResults();
  mode = null;
  status(demo ? "Example loaded. Compare all methods to see the road paths." : "Map loaded.");
}

$("openMap").addEventListener("click", () => $("mapFile").click());
$("mapFile").addEventListener("change", event => {
  const file = event.target.files[0];
  event.target.value = "";
  if (file && confirmReplace()) task(async () => {const raw=await file.text(); await loadMap(/\.(xml|osm)$/i.test(file.name)?raw:JSON.parse(raw), file.name);});
});
$("demo").addEventListener("click", () => {
  if (confirmReplace()) task(async () => loadMap(await (await fetch("/demo.geojson")).json(), "Road demo", true));
});

$("paperDemo").addEventListener("click",()=>{
  if(!confirmReplace())return;
  const hospitals=[[950,740],[1251,523],[904,496],[909,527],[889,510],[918,596],[914,340]];
  const capacity=[4,6,3,8,3,8,8];
  const curve=Number($("curve").value), [immediate,delayed,ambulances]=[[15,5,1],[10,10,2],[5,15,3]][curve-1];
  project={format:"digital-twin-cpp",version:1,name:"Thessaloniki — Figure 2",map:{paper:true,scale:.021,roads:[],drawings:[]},ccps:[[32,584],[1601,140]].map(position=>({position,immediate,delayed})),hospitals:hospitals.map((position,i)=>({position,ambulances,capacity:capacity[i]})),curve,horizon:currentHorizon(),ambulance_capacity:currentCapacity(),method:"DCT"};
  $("horizon").value=project.horizon;$("ambulanceCapacity").value=project.ambulance_capacity;clearResults();mode=null;status("Paper Scenario 2 ("+["high","moderate","low"][curve-1]+" severity) loaded.");refresh();
});
function migratePython(saved) {
  if (saved.format !== "digital-twin-simulator") return saved;
  if(saved.version===1)return {format:"digital-twin-cpp",version:1,name:saved.map.name,map:{paper:true,scale:.021,roads:[],drawings:[]},ccps:saved.ccps.map(({x,y,immediate,delayed})=>({position:[x,y],immediate,delayed})),hospitals:saved.hospitals.map(({x,y,ambulances,capacity})=>({position:[x,y],ambulances,capacity})),curve:{High:1,Moderate:2,Low:3}[saved.severity],horizon:saved.horizon??240,ambulance_capacity:Object.hasOwn(saved,"ambulance_capacity")?saved.ambulance_capacity:1,method:saved.method||"DCT"};
  if(saved.version!==3)return saved;
  const roads = saved.map.roads;
  return {
    format: "digital-twin-cpp", version: 1, name: saved.map.name,
    map: {scale: saved.map.km_per_pixel, roads, drawings: roads.map(line => ({kind: "LineString", layer: "road", paths: [line]}))},
    ccps: saved.ccps.map(({x,y,immediate,delayed}) => ({position: [x,y], immediate, delayed})),
    hospitals: saved.hospitals.map(({x,y,ambulances,capacity}) => ({position: [x,y], ambulances,capacity})),
    curve: {High: 1, Moderate: 2, Low: 3}[saved.severity],
    horizon: saved.horizon ?? 240,
    ambulance_capacity: Object.hasOwn(saved,"ambulance_capacity") ? saved.ambulance_capacity : 1,
    method: methods.includes(saved.method) ? saved.method : "DCT"
  };
}

function checkProject(saved) {
  if(saved?.map?.road_directions!=null&&(!Array.isArray(saved.map.road_directions)||saved.map.road_directions.length!==saved.map.roads?.length||saved.map.road_directions.some(d=>![-1,0,1].includes(d))))throw new Error("Invalid road direction metadata");
  const position = p => Array.isArray(p) && p.length === 2 && p.every(Number.isFinite) &&
    p[0] >= 0 && p[0] <= width && p[1] >= 0 && p[1] <= height;
  const integer = (n,max) => Number.isInteger(n) && n >= 0 && n <= max;
  const path = line => Array.isArray(line) && line.length > 0 && line.every(position);
  const sites = (list, keys) => Array.isArray(list) && list.every(site => site && position(site.position) &&
    keys.every(([key,max]) => integer(site[key],max)));
  if (saved?.format !== "digital-twin-cpp" || saved.version !== 1 || typeof saved.name !== "string" ||
      !Array.isArray(saved.map?.roads) || !saved.map.roads.every(line => path(line) && line.length > 1) ||
      !Array.isArray(saved.map.drawings) || !saved.map.drawings.every(f => f && Array.isArray(f.paths) && f.paths.length > 0 && f.paths.every(path)) ||
      !sites(saved.ccps,[["immediate",1000],["delayed",1000]]) ||
      !sites(saved.hospitals,[["ambulances",100],["capacity",1000]]) || ![1,2,3].includes(saved.curve))
    throw new Error("Invalid project. Open a C++ .dts project or a Python .dts project saved with road routing.");
}
function checkOutcome(saved, candidate) {
  if (!candidate || !candidate.results || !candidate.errors || !Array.isArray(candidate.routes) ||
      candidate.routes.length !== saved.hospitals.length || !Number.isInteger(candidate.unreachable)) return false;
  if (!candidate.routes.every(row => Array.isArray(row) && row.length === saved.ccps.length &&
      row.every(route => route === null || (route && Number.isFinite(route.km) && Number.isInteger(route.minutes) &&
      Array.isArray(route.points) && route.points.every(p => Array.isArray(p) && p.length === 2 && p.every(Number.isFinite)))))) return false;
  return Object.entries(candidate.results).every(([method,r]) => methods.includes(method) &&
    r && Number.isFinite(r.score) && Number.isFinite(r.seconds) && typeof r.status === "string" &&
    Array.isArray(r.trips) && r.trips.every(t => Array.isArray(t) && t.length === 7 && t.every(Number.isFinite) &&
    Number.isInteger(t[1]) && t[1] >= 0 && t[1] < saved.ccps.length &&
    Number.isInteger(t[3]) && t[3] >= 0 && t[3] < saved.hospitals.length && candidate.routes[t[3]][t[1]]));
}

$("openProject").addEventListener("click", () => $("projectFile").click());
$("projectFile").addEventListener("change", event => {
  const file = event.target.files[0];
  event.target.value = "";
  if (!file || !confirmReplace()) return;
  task(async () => {
    const saved = migratePython(JSON.parse(await file.text()));
    saved.horizon ??= 240;
    if (!Object.hasOwn(saved,"ambulance_capacity")) saved.ambulance_capacity=1;
    if(!Number.isSafeInteger(saved.ambulance_capacity)||saved.ambulance_capacity<1||saved.ambulance_capacity>1000) throw new Error("Invalid ambulance capacity: enter a whole number from 1 to 1000.");
    if (!Number.isInteger(saved.horizon)||saved.horizon<1||saved.horizon>1440) throw new Error("Invalid horizon");
    checkProject(saved);
    outcome = checkOutcome(saved, saved.outcome) ? saved.outcome : null;
    delete saved.outcome;
    project = saved;
    chosenMethod = outcome ? methods.find(method => outcome.results[method]) : null;
    chosenTrip = mode = null;
    $("curve").value = String(project.curve);
    $("horizon").value = project.horizon;
    $("ambulanceCapacity").value = project.ambulance_capacity;
    $("method").value = methods.includes(project.method) ? project.method : "DCT";
    dirty = false;
    status("Project loaded.");
  });
});

function download(text, type, name) {
  const url = URL.createObjectURL(new Blob([text], {type}));
  const link = document.createElement("a");
  link.href = url;
  link.download = name;
  document.body.append(link);
  link.click();
  link.remove();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}
function stem() {
  const now = new Date();
  const local = [now.getFullYear(), now.getMonth()+1, now.getDate()].map((v,i) => i ? String(v).padStart(2,"0") : v).join("-");
  return project.name.replace(/\.[^.]+$/, "").replace(/[<>:"/\\|?*]/g, "_") + "_" + local;
}
$("save").addEventListener("click", () => {
  const name = prompt("Project filename", stem() + ".dts");
  if (!name?.trim()) return;
  download(JSON.stringify({...project, outcome}, null, 2), "application/json", /\.dts$/i.test(name) ? name : name + ".dts");
  dirty = false;
  status("Project download started.");
});

function run(method) {
  task(async () => {
    mode = null;
    status(method === "All" ? "Running all five methods…" : "Running " + method + "…");
    const result = await api("/api/run", {...project, method});
    outcome = result;
    project.method = method;
    chosenMethod = methods.find(name => outcome.results[name]);
    chosenTrip = null;
    dirty = true;
    const count = Object.keys(result.results).length;
    status(count ? count + (count === 1 ? " method finished." : " methods finished.") : "No method finished. See results for details.");
  });
}
$("run").addEventListener("click", () => run($("method").value));
$("analysis").addEventListener("click", () => run("All"));
$("csv").addEventListener("click", () => {
  const lines = [["method","expected_survivors","transported","last_arrival_minute","seconds","status"]];
  for (const name of methods.filter(m => outcome.results[m])) {
    const r = outcome.results[name];
    lines.push([name,r.score,r.trips.length,Math.max(0,...r.trips.map(t => t[5])) || "",r.seconds,r.status]);
  }
  const quote = s => '"' + String(s).replaceAll('"', '""') + '"';
  download(lines.map(row => row.map(quote).join(",")).join("\n"), "text/csv", stem() + "_comparison.csv");
});
window.addEventListener("beforeunload", event => { if (dirty) event.preventDefault(); });
refresh();


$("horizon").addEventListener("change",()=>{
  if(!project){$("horizon").value=currentHorizon();return;}
  const n=$("horizon").valueAsNumber;
  if(!Number.isInteger(n)||n<1||n>1440){$("horizon").value=project.horizon;status("Horizon must be 1–1440 minutes.");return;}
  project.horizon=n;clearResults();refresh();
});
$("ambulanceCapacity").addEventListener("change",()=>{
  const n=$("ambulanceCapacity").valueAsNumber;
  if(!Number.isSafeInteger(n)||n<1||n>1000){$("ambulanceCapacity").value=project?.ambulance_capacity??1;status("Ambulance Capacity must be a whole number from 1 to 1000.");return;}
  if(project){project.ambulance_capacity=n;dirty=true;}
  status("Ambulance Capacity set to "+n+". Dynamic and Research use it; static methods remain single-patient.");
});
function cdfPlot(container, entries, title, axis="Survival probability at hospital arrival"){
  container.replaceChildren();
  const counts=entries.map(([,values])=>values.length);
  const heading=document.createElement("h3");heading.textContent=title+(counts.length&&counts.every(n=>n===counts[0])?" (n = "+counts[0]+" per method)":"");container.append(heading);
  if(!counts.some(n=>n>0))return;
  const colors=["#0072b2","#d55e00","#00865e","#995192","#967000","#a83258","#455c8c"];
  const chart=svg("svg",{viewBox:"0 0 760 420",role:"img","aria-label":title});
  const x=p=>60+640*p,y=p=>355-310*p;
  function label(a,b,t){const node=svg("text",{x:a,y:b,"font-size":13,fill:"#193a42"});node.textContent=t;chart.append(node);}
  for(let i=0;i<=5;i++){let p=i/5;chart.append(svg("line",{x1:x(p),x2:x(p),y1:y(0),y2:y(1),stroke:"#dbe3e5"}));chart.append(svg("line",{x1:x(0),x2:x(1),y1:y(p),y2:y(p),stroke:"#dbe3e5"}));label(x(p)-12,375,Math.round(p*100)+"%");label(15,y(p)+4,Math.round(p*100)+"%");}
  entries.forEach(([name,values],i)=>{
    const n=values.length;if(!n)return;
    const sorted=values.slice().sort((a,b)=>a-b);let prev=0;const pts=[[x(0),y(0)]];
    sorted.forEach((p,j)=>{pts.push([x(p),y(prev)]);prev=(j+1)/n;pts.push([x(p),y(prev)]);});pts.push([x(1),y(1)]);
    chart.append(svg("polyline",{points:pts.map(p=>p.join(",")).join(" "),fill:"none",stroke:colors[i%colors.length],"stroke-width":3,"stroke-dasharray":i%2?"8 4":""}));
    const legend=document.createElement("p");legend.style.color=colors[i%colors.length];legend.textContent=name+(counts.every(k=>k===n)?"":" (n = "+n+")");container.append(legend);
  });
  label(200,403,axis);
  label(60,27,"Cumulative percentage of patients");
  container.append(chart);
}
function staticCdf(){
  const container=$("staticCdf");
  if(!outcome||!project){container.replaceChildren();return;}
  const total=project.ccps.reduce((s,c)=>s+c.immediate+c.delayed,0);
  const entries=methods.filter(n=>outcome.results[n]).map(n=>{const p=outcome.results[n].trips.map(t=>t[6]);return [n,p.concat(Array(Math.max(0,total-p.length)).fill(0))];});
  cdfPlot(container,entries,"Survival CDF — untransported = 0%");
}
const phaseStyles={pickup:["#16a34a","Driving to patient"],delivery:["#2563eb","Transporting patient"],
  idle:["#9ca3af","Idle (no assignment)"],stranded:["#eab308","Stranded / blocked"],failed:["#dc2626","Broken down"],rescue:["#7c3aed","Driving to rescue"],transfer:["#a855f7","Transferring patients"],refueling:["#8b5e34","Refueling"]};
function dynamicLegend(map){
  const g=svg("g",{"data-legend":"true",transform:"translate(1390 420)"});
  const entries=[...Object.values(phaseStyles).map(([color,label])=>[color,label,"rect"]),
    ["#d55e00","Casualty collection point","circle"],["#0072b2","Hospital","circle"],["#bf1626","Closed road","line"],["#f59e0b","Reduced road speed","line"],["#dc2626","Hospital shut down","circle"]];
  g.append(svg("rect",{width:310,height:entries.length*29+7,rx:7,fill:"#fff",stroke:"#a9b9bd"}));
  entries.forEach(([color,label,shape],i)=>{
    const y=21+i*29;
    if(shape==="rect")g.append(svg("rect",{x:12,y:y-8,width:16,height:16,fill:color}));
    else if(shape==="circle")g.append(svg("circle",{cx:20,cy:y,r:8,fill:color}));
    else g.append(svg("line",{x1:10,x2:30,y1:y,y2:y,stroke:color,"stroke-width":5}));
    const text=svg("text",{x:39,y:y+6,"font-size":18,fill:"#193a42"});text.textContent=label;g.append(text);
  });map.append(g);
}
let dynProject=null, incidents=[], replay=null, tick=null, dynBusy=false, dynGeneration=0, segments=[];
function stopPlayback(){if(tick!==null)clearInterval(tick);tick=null;$("playDynamic").textContent="Play";}
function roadSegments(roads){const seen=new Set(),out=[];const lt=(a,b)=>a[0]<b[0]||(a[0]===b[0]&&a[1]<b[1]);for(const line of roads)for(let i=1;i<line.length;i++){let a=line[i-1],b=line[i];if(a[0]===b[0]&&a[1]===b[1])continue;if(lt(b,a))[a,b]=[b,a];const key=JSON.stringify([a,b]);if(!seen.has(key)){seen.add(key);out.push([a,b]);}}return out;}
// Shared incident form schema keeps both panels and the native JSON API aligned.
const incidentSpecs={
  failure:{target:"Ambulance ID",fields:["duration"],hint:"Temporarily disable an ambulance; onboard patients stay with it."},
  close:{target:"Road segment ID",fields:["duration"],hint:"Completely close a road segment until the end of the duration."},
  discover:{target:"CCP ID",fields:["n","m","injury"],hint:"Discover more patients at an existing CCP."},
  shutdown:{target:"Hospital ID",fields:["duration"],hint:"Block new arrivals and divert onboard batches; reopen automatically."},
  slow:{target:"Road segment ID",fields:["duration","speed"],hint:"Reduce the segment's original speed to the specified percentage; overlapping restrictions use the lowest speed."},
  reinforce:{target:"Hospital ID",fields:["n"],n:"New ambulances",hint:"Add ambulances at a hospital. New IDs are appended at the incident minute."},
  deteriorate:{target:"Patient ID",fields:[],hint:"Change an untreated/unadmitted delayed patient to Immediate."},
  transfer:{target:"Disabled ambulance ID",fields:["rescue","duration"],hint:"An idle rescue ambulance travels to the failed vehicle, transfers its entire onboard batch, then delivers it. Duration is transfer time."},
  new_ccp:{fields:["x","y","n","m","injury"],hint:"Choose map coordinates or click the map. Create a new CCP with the specified patients."},
  communication:{fields:["duration"],hint:"Pause new dispatch and central replanning; existing assignments and local safety rerouting continue."},
  fuel:{target:"Ambulance ID",fields:["duration"],hint:"Stop the ambulance for refueling; onboard patients remain aboard."},
  capacity:{target:"Hospital ID",fields:["n","duration"],n:"Beds lost",hint:"Temporarily reduce hospital beds."},
  resources:{target:"Hospital ID",fields:["n","m","duration"],n:"Medical teams lost",m:"Operating rooms lost",hint:"Temporarily reduce treatment teams / ORs; existing treatments continue. Enable hospital resources."}
};
function incidentPanel(mode){return $(mode==="research"?"rIncidentFields":"incidentForm");}
function incidentInput(mode,key){return incidentPanel(mode).querySelector(`[data-inc-field="${key}"] input`);}
function incidentKind(mode){return $(mode==="research"?"rIncidentKind":"incidentKind");}
function configureIncident(mode){
  const spec=incidentSpecs[incidentKind(mode).value];
  for(const label of incidentPanel(mode).querySelectorAll("[data-inc-field]")){
    const key=label.dataset.incField,input=label.querySelector("input"),show=key==="time"||(key==="id"?!!spec.target:spec.fields.includes(key));
    label.hidden=!show;input.disabled=!show;
    if(key==="id")label.querySelector("span").textContent=spec.target??"Target ID";
    if(key==="n")label.querySelector("span").textContent=spec.n??"Immediate";
    if(key==="m")label.querySelector("span").textContent=spec.m??"Delayed";
    if(key==="duration")label.querySelector("span").textContent=incidentKind(mode).value==="transfer"?"Transfer time (min)":"Duration (min)";
  }
  $(mode==="research"?"rIncidentHint":"incidentHint").textContent=spec.hint;
}
for(const mode of ["dynamic","research"]){incidentKind(mode).addEventListener("change",()=>configureIncident(mode));configureIncident(mode);}
function buildIncident(mode,p,scheduled,minTime=0){
  const kind=incidentKind(mode).value,spec=incidentSpecs[kind],read=k=>incidentInput(mode,k).valueAsNumber;
  const check=(k,min,max,whole=false)=>{const v=read(k);if(!Number.isFinite(v)||v<min||v>max||(whole&&!Number.isInteger(v)))throw new Error("Invalid "+incidentInput(mode,k).closest("label").querySelector("span").textContent);return v;};
  const time=check("time",minTime,p.horizon),e={kind,time};
  const prior=scheduled.filter(e=>e.time<=time);
  const fleet=p.hospitals.reduce((n,h)=>n+h.ambulances,0)+prior.filter(e=>e.kind==="reinforce").reduce((n,e)=>n+e.ambulances,0);
  const sites=p.ccps.length+prior.filter(e=>e.kind==="new_ccp").length;
  const patients=p.ccps.reduce((n,c)=>n+c.immediate+c.delayed,0)+prior.filter(e=>e.kind==="new_ccp"||e.kind==="discover").reduce((n,e)=>n+e.immediate+e.delayed,0);
  if(spec.target){const max=["close","slow"].includes(kind)?roadSegments(p.map.roads).length:kind==="discover"?sites:kind==="deteriorate"?patients:["shutdown","reinforce","capacity","resources"].includes(kind)?p.hospitals.length:fleet;e.id=check("id",1,max,true);}
  if(spec.fields.includes("duration"))e.duration=check("duration",.000001,1440);
  if(kind==="discover"||kind==="new_ccp"){e.immediate=check("n",0,1000,true);e.delayed=check("m",0,1000,true);e.injury=check("injury",0,time);}
  if(kind==="new_ccp")e.position=[check("x",0,1715),check("y",0,810)];
  if(kind==="slow")e.speed_factor=check("speed",5,99)/100;
  if(kind==="reinforce")e.ambulances=check("n",1,100,true);
  if(kind==="capacity")e.beds_lost=check("n",1,1000,true);
  if(kind==="resources"){if(!$("rResources").checked)throw new Error("Enable hospital resources first");e.teams_lost=check("n",0,1000,true);e.ors_lost=check("m",0,1000,true);if(!e.teams_lost&&!e.ors_lost)throw new Error("Remove at least one team or OR");}
  if(kind==="transfer"){e.rescue_id=check("rescue",1,fleet,true);if(e.rescue_id===e.id)throw new Error("Choose a different rescue ambulance");}
  return e;
}
function selectIncidentPoint(mode,p,roads){
  if(incidentKind(mode).value==="new_ccp"){
    incidentInput(mode,"x").value=Math.max(0,Math.min(1715,p.x)).toFixed(2);
    incidentInput(mode,"y").value=Math.max(0,Math.min(810,p.y)).toFixed(2);return "New CCP location selected.";
  }
  if(!roads?.length)return "";
  let best=Infinity,id=0;roads.forEach(([a,b],i)=>{const dx=b[0]-a[0],dy=b[1]-a[1],t=Math.max(0,Math.min(1,((p.x-a[0])*dx+(p.y-a[1])*dy)/(dx*dx+dy*dy)));const d=Math.hypot(p.x-a[0]-t*dx,p.y-a[1]-t*dy);if(d<best){best=d;id=i+1;}});
  if(incidentKind(mode).value!=="slow")incidentKind(mode).value="close";
  configureIncident(mode);incidentInput(mode,"id").value=id;return "Road segment "+id+" selected.";
}
function renderDynamic(minute){
  if(!dynProject)return;const map=$("dynamicMap");map.replaceChildren();
  const line=(p,color,weight)=>map.append(svg("polyline",{points:p.map(v=>v.join(",")).join(" "),stroke:color,"stroke-width":weight,fill:"none"}));
  for(const r of dynProject.map.roads)line(r,"#82949b",2);
  const f=replay?.frames[minute];
  const ccps=f?.ccps?.map(position=>({position}))??dynProject.ccps;
  for(const [locations,color,prefix] of [[ccps,"#d55e00","C"],[dynProject.hospitals,"#0072b2","H"]])locations.forEach((s,i)=>{let [cx,cy]=s.position,closed=prefix==="H"&&f?.closed_hospitals?.includes(i+1);map.append(svg("circle",{cx,cy,r:9,fill:closed?"#dc2626":color}));const label=svg("text",{x:cx+12,y:cy-10,"font-size":18});label.textContent=prefix+(i+1)+(closed?" (closed)":"");map.append(label);});
  if(f){for(const [id,factor] of f.slowdowns??[])if(segments[id-1])line(segments[id-1],"#f59e0b",5);for(const id of f.closed)line(segments[id-1],"#bf1626",6);

    $("dynamicStatus").textContent=`Minute ${f.minute}/${dynProject.horizon} | Admitted ${f.admitted}/${f.total} | Expected survivors ${f.score.toFixed(3)} | Trips ${f.completed_trips??0} | Replans ${f.replans} | Fallbacks ${f.fallbacks} | Transfers ${f.transfers??0} | Deteriorations ${f.deteriorations??0}${f.communication_down?" | Communications down":""}`+(replay.rl?` | RL: ${replay.rl.training_episodes} training episodes, ${replay.rl.learned_states} learned states${replay.rl.budget_limited?" (training budget reached)":""}`:"");
  }
  const vehicles=f?.vehicles??dynProject.hospitals.flatMap(h=>Array.from({length:h.ambulances},()=>({position:h.position,phase:"idle"})));
  vehicles.forEach((v,i)=>{
    const [x,y]=v.position,cap=v.capacity??dynProject.ambulance_capacity??1,load=v.load??0,assigned=v.assigned??0;
    const marker=svg("rect",{x:x-6,y:y-6,width:12,height:12,fill:phaseStyles[v.phase]?.[0]??phaseStyles.idle[0]});
    const tooltip=svg("title",{});tooltip.textContent=`Ambulance ${i+1} · ${load}/${cap} onboard · ${assigned} assigned`+(v.patient_ids?.length?" · Patient IDs "+v.patient_ids.join(", "):"")+(v.rescue_target?" · Rescue target A"+v.rescue_target:"");marker.append(tooltip);map.append(marker);
    const l=svg("text",{x:x,y:y+22,"font-size":15,"text-anchor":"middle"});l.textContent=`A${i+1} ${load}/${cap}`;map.append(l);
  });
  dynamicLegend(map);
  $("timeline").value=minute;$("dynamicMinute").textContent=minute;
}
let dynamicDiagnostics=[],dynamicRollouts=[];
function showRollouts(prefix,rows){const body=$(prefix+"RolloutTable").tBodies[0];body.replaceChildren();$(prefix+"RolloutPanel").hidden=!rows.length;for(const d of rows)rowOf(body,[fmt(d.minute,2),fmt(d.baseline_score,3),fmt(d.projected_score,3),d.fallback?"Greedy fallback":d.selected_trial,d.trials_completed,d.work,d.budget_limited?"Yes":"No",fmt(d.seconds,3)]);}
function showDiagnostics(panel,table,rows,dynamic=false){
  const body=$(table).tBodies[0];body.replaceChildren();$(panel).hidden=!rows.length;
  for(const d of rows){const values=[fmt(d.minute,2),d.status??(d.error?"Error":"—"),d.variables,d.constraints,fmt(d.solver_seconds,3),d.mip_gap==null?"—":fmt(d.mip_gap*100,1)+"%",fmt(d.warm_start_objective,3),fmt(d.incumbent_objective,3),fmt(d.objective_bound,3)];if(dynamic)values.push(fmt(d.greedy_projected_score,3),fmt(d.milp_projected_score,3));values.push(d.selected_plan??d.error);rowOf(body,values);}
}
function setDynamicDiagnostics(rows=[],rollouts=[]){dynamicDiagnostics=rows;dynamicRollouts=rollouts;showDiagnostics("dctSolverPanel","dctSolverTable",rows,true);showRollouts("d",rollouts);}
const dctFields={dctLimit:["dct_time_limit_seconds",5],dctGap:["dct_mip_gap",.01],dctStep:["dct_time_step_minutes",1],dctWindow:["dct_planning_window_minutes",null],dctBudget:["dct_model_variable_budget",100000],dRolloutTrials:["rollout_trials",12],dRolloutBudget:["rollout_work_budget",300000]};
function initDctSettings(){for(const [id,[key,value]] of Object.entries(dctFields))$(id).value=dynProject[key]??value??dynProject.horizon; $("dctAdaptive").checked=dynProject.dct_adaptive_step??true;}
$("dctSettings").addEventListener("submit",event=>{event.preventDefault();if(dynBusy||!dynProject||!$("dctSettings").reportValidity())return;
  for(const [id,[key]] of Object.entries(dctFields))project[key]=dynProject[key]=$(id).valueAsNumber;
  project.dct_adaptive_step=dynProject.dct_adaptive_step=$("dctAdaptive").checked;dirty=true;stopPlayback();replay=null;setDynamicDiagnostics();$("dynamicCdf").replaceChildren();renderDynamic(0);updateLog();$("dynamicStatus").textContent="Dispatch optimization settings saved. Play or compare policies to recalculate.";
});
$("dRolloutCsv").addEventListener("click",()=>exportRows(dynamicRollouts,"dynamic_rollout_diagnostics.csv"));
$("dctSolverCsv").addEventListener("click",()=>exportRows(dynamicDiagnostics,"dynamic_solver_diagnostics.csv"));
function updateLog(){ $("dynamicLog").textContent="Scheduled incidents:\n"+incidents.map(e=>`${e.time}: ${e.kind}${e.id?" ID "+e.id:""}`).join("\n")+(replay?"\nCompleted replay log:\n"+replay.log.join("\n"):""); }
async function dynTask(work){if(dynBusy)return;dynBusy=true;const generation=++dynGeneration;stopPlayback();for(const id of ["playDynamic","stepDynamic","resetDynamic","dynamicCdfButton","dynamicPolicy","dynamicCapacity","timeline"])$(id).disabled=true;try{await work(generation);}catch(e){if(generation===dynGeneration)$("dynamicStatus").textContent=e.message;}finally{dynBusy=false;for(const id of ["playDynamic","stepDynamic","resetDynamic","dynamicCdfButton","dynamicPolicy","dynamicCapacity","timeline"])$(id).disabled=false;}}
async function prepareReplay(){if(replay)return true;let success=false;await dynTask(async generation=>{$("dynamicStatus").textContent="Running dynamic simulation…";let policy=$("dynamicPolicy").value;if(policy==="Reinforcement Learning")$("dynamicStatus").textContent="Training reinforcement learning on the initial scenario, then running playback…";const result=await api("/api/dynamic",{...dynProject,events:incidents,policy});if(generation!==dynGeneration)return;replay=result[policy];segments=replay.segments;setDynamicDiagnostics(replay.solver_diagnostics??[],replay.rollout_diagnostics??[]);renderDynamic(Number($("timeline").value));updateLog();success=true;});return success;}
$("dynamic").addEventListener("click",()=>{dynProject=JSON.parse(JSON.stringify(project));initDctSettings();setDynamicDiagnostics();$("dynamicCapacity").value=dynProject.ambulance_capacity??1;incidents=[];replay=null;segments=roadSegments(project.map.roads);$("timeline").max=project.horizon;$("dynamicPolicy").value="Greedy Survival";$("dynamicCdf").replaceChildren();$("dynamicDialog").showModal();renderDynamic(0);updateLog();$("dynamicStatus").textContent="Configure incidents, then Play or compare policies.";});
$("closeDynamic").addEventListener("click",()=>{$("dynamicDialog").close();});
$("dynamicDialog").addEventListener("close",()=>{stopPlayback();++dynGeneration;});
$("dynamicPolicy").addEventListener("change",()=>{stopPlayback();replay=null;setDynamicDiagnostics();$("dynamicCdf").replaceChildren();renderDynamic(0);updateLog();$("dynamicStatus").textContent="Policy changed. Play to replay.";});
$("dynamicCapacity").addEventListener("change",()=>{
  if(dynBusy||!dynProject)return;
  const n=$("dynamicCapacity").valueAsNumber;
  if(!Number.isInteger(n)||n<1||n>1000){$("dynamicCapacity").value=dynProject.ambulance_capacity??1;$("dynamicStatus").textContent="Ambulance Capacity must be a whole number from 1 to 1000.";return;}
  stopPlayback();dynProject.ambulance_capacity=n;project.ambulance_capacity=n;$("ambulanceCapacity").value=n;dirty=true;
  replay=null;setDynamicDiagnostics();$("dynamicCdf").replaceChildren();renderDynamic(0);updateLog();$("dynamicStatus").textContent=`Capacity ${n} per ambulance. Play to replay or compare all four policies.`;
});
$("playDynamic").addEventListener("click",async()=>{if(tick!==null){stopPlayback();return;}if(!await prepareReplay()||!$("dynamicDialog").open)return;if(Number($("timeline").value)>=dynProject.horizon)renderDynamic(0);$("playDynamic").textContent="Pause";tick=setInterval(()=>{let t=Number($("timeline").value);if(t>=dynProject.horizon){stopPlayback();return;}renderDynamic(t+1);},100);});
$("stepDynamic").addEventListener("click",async()=>{stopPlayback();if(await prepareReplay())renderDynamic(Math.min(dynProject.horizon,Number($("timeline").value)+1));});
$("resetDynamic").addEventListener("click",()=>{stopPlayback();renderDynamic(0);});
$("timeline").addEventListener("input",async()=>{stopPlayback();let t=Number($("timeline").value);if(await prepareReplay())renderDynamic(t);});
$("incidentForm").addEventListener("submit",event=>{event.preventDefault();if(dynBusy)return;stopPlayback();try{
  const e=buildIncident("dynamic",dynProject,incidents,Number($("timeline").value));incidents.push(e);replay=null;setDynamicDiagnostics();$("dynamicCdf").replaceChildren();updateLog();$("dynamicStatus").textContent="Incident saved. Play to replay with the updated schedule.";
}catch(e){$("dynamicStatus").textContent=e.message;}});
$("dynamicMap").addEventListener("click",event=>{if(event.target.closest("[data-legend]"))return;const p=new DOMPoint(event.clientX,event.clientY).matrixTransform($("dynamicMap").getScreenCTM().inverse());$("dynamicStatus").textContent=selectIncidentPoint("dynamic",p,segments);});
$("dynamicCdfButton").addEventListener("click",()=>dynTask(async generation=>{$("dynamicStatus").textContent="Comparing all five policies (including RL training)…";const r=await api("/api/dynamic",{...dynProject,events:incidents,policy:"All"});if(generation!==dynGeneration)return;const rows=Object.entries(r);setDynamicDiagnostics(r["Advanced DCT"]?.solver_diagnostics??[],r["Adaptive Rollout"]?.rollout_diagnostics??[]);cdfPlot($("dynamicCdf"),rows.map(([name,row])=>[name,row.probabilities]),`Dynamic survival CDF — capacity ${dynProject.ambulance_capacity??1}, not admitted by horizon = 0%`);$("dynamicStatus").textContent=rows.map(([name,row])=>`${name}: ${row.final.admitted}/${row.final.total} admitted, ${row.final.score.toFixed(3)} expected survivors${row.final.fallbacks?" (fallbacks "+row.final.fallbacks+")":""}${row.rl?` (trained ${row.rl.training_episodes} episodes${row.rl.budget_limited?", budget reached":""})`:""}`).join(" | ");}));

// Native C++ provides the reference model data. The browser only renders it.
let patientData=null, patientView=null, patientGeneration=0, patientHorizon=240;
function renderPatientModel(){
  if(!patientData||!patientView)return;
  const d=patientData,[start,end]=patientView;
  const chart=svg("svg",{viewBox:"0 0 1000 560",role:"img","aria-label":d.title});
  const x=t=>80+(t-start)/(end-start)*660, y=p=>470-390*p;
  function text(a,b,value,attrs={}){
    const n=svg("text",{x:a,y:b,fill:"#193a42","font-size":14,...attrs});n.textContent=value;chart.append(n);
  }
  chart.append(svg("rect",{width:1000,height:560,fill:"white"}));
  text(500,27,d.title,{"font-size":20,"font-weight":600,"text-anchor":"middle"});
  text(500,50,d.source,{"font-size":14,"text-anchor":"middle"});
  if(d.settings)text(500,68,`N=${d.settings.samples} · CV=${d.settings.cv} · Seed=${d.settings.seed}`,{"font-size":12,"text-anchor":"middle"});
  for(let i=0;i<=5;i++){
    const t=start+(end-start)*i/5,p=i/5;
    chart.append(svg("line",{x1:x(t),x2:x(t),y1:y(0),y2:y(1),stroke:"#dbe3e5"}),
      svg("line",{x1:x(start),x2:x(end),y1:y(p),y2:y(p),stroke:"#dbe3e5"}));
    text(x(t),493,Number(t.toFixed(1)),{"text-anchor":"middle"});
    text(70,y(p)+4,Math.round(p*100)+"%",{"text-anchor":"end"});
  }
  const defs=svg("defs",{}),clip=svg("clipPath",{id:"patientPlotClip"});
  clip.append(svg("rect",{x:80,y:80,width:660,height:390}));defs.append(clip);chart.append(defs);
  const lines=svg("g",{"clip-path":"url(#patientPlotClip)"});
  d.series.forEach((s,i)=>{
    if(s.band?.length){
      const upper=s.band.map(([t,lo,hi])=>x(t)+","+y(hi)),lower=s.band.slice().reverse().map(([t,lo,hi])=>x(t)+","+y(lo));
      lines.append(svg("polygon",{points:upper.concat(lower).join(" "),fill:s.color,"fill-opacity":.10,stroke:"none"}));
    }
    let path="";
    s.points.forEach(([t,p],j)=>{path+=j===0?"M"+x(t)+" "+y(p):s.step?" H"+x(t)+" V"+y(p):" L"+x(t)+" "+y(p);});
    lines.append(svg("path",{d:path,fill:"none",stroke:s.color,"stroke-width":2.4,"stroke-dasharray":s.dash}));
    const ly=105+i*25;
    chart.append(svg("line",{x1:760,x2:790,y1:ly,y2:ly,stroke:s.color,"stroke-width":2.5,"stroke-dasharray":s.dash}));
    text(800,ly+4,s.label,{"font-size":13});
  });
  chart.append(lines,svg("rect",{x:80,y:80,width:660,height:390,fill:"none",stroke:"#688581"}));
  text(410,525,d.xlabel,{"text-anchor":"middle"});
  text(19,275,d.ylabel,{"text-anchor":"middle",transform:"rotate(-90 19 275)"});
  $("patientChart").replaceChildren(chart);
  $("patientExport").disabled=false;
  $("patientZoomIn").disabled=end-start<=Math.min(1,d.horizon);
  $("patientZoomOut").disabled=end-start>=d.horizon;
  $("patientLeft").disabled=start<=0;$("patientRight").disabled=end>=d.horizon;
}
function patientWindow(center,span){
  if(!patientData)return;
  span=Math.max(Math.min(1,patientData.horizon),Math.min(patientData.horizon,span));
  const left=Math.max(0,Math.min(patientData.horizon-span,center-span/2));
  patientView=[left,left+span];renderPatientModel();
}
async function loadPatientModel(model){
  const generation=++patientGeneration;patientData=null;patientView=null;
  $("patientTitle").textContent="Patient survival model";$("patientNote").textContent="Loading model…";
  $("patientChart").replaceChildren();
  for(const id of ["patientZoomIn","patientZoomOut","patientLeft","patientRight","patientReset","patientExport","patientRegenerate"])$(id).disabled=true;
  try{
    const request={model,horizon:patientHorizon};
    if(model==="stochastic")Object.assign(request,{seed:$("patientSeed").valueAsNumber,samples:$("patientSamples").valueAsNumber,cv:$("patientCv").valueAsNumber});
    const d=await api("/api/patient-model",request);
    if(generation!==patientGeneration)return;
    patientData=d;patientView=[0,d.horizon];
    $("patientTitle").textContent=d.title;
    $("patientNote").textContent=d.note+(d.settings?` Seed ${d.settings.seed}; samples ${d.settings.samples}; CV ${d.settings.cv}.`:"");
    $("patientReset").disabled=false;renderPatientModel();
  }catch(e){if(generation===patientGeneration)$("patientNote").textContent=e.message;}
  finally{if(generation===patientGeneration)$("patientRegenerate").disabled=false;}
}
$("patientMenu").addEventListener("change",()=>{
  const model=$("patientMenu").value;$("patientMenu").value="";
  if(!model)return;
  patientHorizon=currentHorizon();$("patientStochasticOptions").hidden=model!=="stochastic";
  $("patientDialog").showModal();loadPatientModel(model);
});
$("patientStochasticOptions").addEventListener("submit",event=>{event.preventDefault();loadPatientModel("stochastic");});
$("closePatient").addEventListener("click",()=>$("patientDialog").close());
$("patientDialog").addEventListener("close",()=>{++patientGeneration;});
$("patientZoomIn").addEventListener("click",()=>{const [a,b]=patientView;patientWindow((a+b)/2,(b-a)/2);});
$("patientZoomOut").addEventListener("click",()=>{const [a,b]=patientView;patientWindow((a+b)/2,(b-a)*2);});
$("patientLeft").addEventListener("click",()=>{const [a,b]=patientView;patientWindow(a,b-a);});
$("patientRight").addEventListener("click",()=>{const [a,b]=patientView;patientWindow(b,b-a);});
$("patientReset").addEventListener("click",()=>patientWindow(patientData.horizon/2,patientData.horizon));
$("patientExport").addEventListener("click",()=>download(new XMLSerializer().serializeToString($("patientChart").firstChild),"image/svg+xml","survival_model.svg"));

// Research workflow: the original static / dynamic simulation paths are intentionally unchanged.
const researchFields={rSeed:"seed",rSpeed:"speed_kmh",rSpeedCv:"speed_cv",rServiceCv:"service_cv",rPatientCv:"patient_cv",rStochasticCv:"stochastic_cv",rLoad:"loading_minutes",rUnload:"unloading_minutes",rBatchWait:"batch_wait_minutes",rTriage:"triage_minutes",rTreatment:"treatment_minutes",rRecovery:"recovery_minutes",rRpm:"rpm",rEta:"weibull_eta_case",rFailure:"failures_per_ambulance_hour",rRepair:"repair_minutes",rDiscovery:"discoveries_per_hour",rImmediate:"discovery_immediate",rDelayed:"discovery_delayed",rSolverLimit:"solver_time_limit_seconds",rSolverGap:"solver_mip_gap",rLookahead:"lookahead_minutes",rLookaheadTrips:"lookahead_trips",rLookaheadChoices:"lookahead_choices_per_vehicle",rRlEpisodes:"rl_training_episodes",rRlSeed:"rl_seed",rRolloutTrials:"rollout_trials",rRolloutBudget:"rollout_work_budget"};
const researchDefaults={seed:1,speed_kmh:35,speed_cv:0,service_cv:0,patient_cv:0,stochastic_cv:.35,loading_minutes:2,unloading_minutes:2,batch_wait_minutes:0,triage_minutes:2,treatment_minutes:30,recovery_minutes:60,rpm:8,weibull_eta_case:0,failures_per_ambulance_hour:0,repair_minutes:20,discoveries_per_hour:0,discovery_immediate:1,discovery_delayed:1,patient_model:"dct",hospital_resources:true,road_speeds:{},patient_overrides:[],solver_time_limit_seconds:2,solver_mip_gap:.01,lookahead_minutes:60,lookahead_trips:4,lookahead_choices_per_vehicle:4,rl_training_episodes:30,rl_seed:0,rollout_trials:8,rollout_work_budget:200000,use_latent_patient_state_for_dispatch:false};
let experimentJobId=null;
const researchComparisonDefaults=["Greedy Survival","Batch MILP","Advanced DCT (Lookahead)","Adaptive Rollout","Reinforcement Learning"];
let researchComparisonResult=null;
let researchResult=null,researchProject=null,researchPage=0,researchTick=null,researchBusy=false,trackedAmbulance=0,experimentResult=null,placementResult=null,gpsResult=null;
const fmt=(x,d=2)=>typeof x==="number"?x.toFixed(d):"—";
function rowOf(body,values){const r=body.insertRow();for(const value of values)r.insertCell().textContent=value??"—";return r;}
function metricsCards(id,entries){const el=$(id);el.replaceChildren();for(const [label,value] of entries){const c=document.createElement("div"),a=document.createElement("small"),b=document.createElement("strong");a.textContent=label;b.textContent=value;c.append(a,b);el.append(c);}}
function jsonField(id,kind){const v=JSON.parse($(id).value);if(kind==="array"?!Array.isArray(v):(!v||typeof v!=="object"||Array.isArray(v)))throw new Error(id+" must contain valid "+kind+" JSON");return v;}
function csvCell(v){if(v==null)return "";if(typeof v==="object")v=JSON.stringify(v);const s=String(v);return /[",\n\r]/.test(s)?'"'+s.replaceAll('"','""')+'"':s;}
function exportRows(rows,name){if(!rows.length){alert("No rows to export");return;}const keys=[...new Set(rows.flatMap(r=>Object.keys(r)))];download([keys.map(csvCell).join(","),...rows.map(r=>keys.map(k=>csvCell(r[k])).join(","))].join("\n"),"text/csv",name);}
function researchInput(){return {...project,research:{...researchDefaults,...project.research},events:project.research_events??[]};}
function initResearch(){
  const cfg={...researchDefaults,...project.research};for(const [id,key] of Object.entries(researchFields))$(id).value=cfg[key];
  $("rCapacity").value=project.ambulance_capacity??1;$("rResources").checked=cfg.hospital_resources;$("rLatent").checked=cfg.use_latent_patient_state_for_dispatch;$("rModel").value=cfg.patient_model;
  $("researchPolicy").value=project.research_policy??"Greedy Survival";
  $("rRoadSpeeds").value=JSON.stringify(cfg.road_speeds,null,2);$("rPatients").value=JSON.stringify(cfg.patient_overrides,null,2);$("rEvents").value=JSON.stringify(project.research_events??[],null,2);
  $("rRoadTypes").textContent="Road classes on map: "+[...new Set(project.map.road_types??["unknown (old map)"])].join(", ");
  const body=$("rHospitals").tBodies[0];body.replaceChildren();
  project.hospitals.forEach((h,i)=>{const r=rowOf(body,[i+1,h.capacity]);for(const [key,val] of [["medical_teams",h.medical_teams??Math.max(1,h.capacity)],["operating_rooms",h.operating_rooms??h.medical_teams??Math.max(1,h.capacity)]]){
    const a=document.createElement("input");a.type="number";a.min=0;a.max=1000;a.step=1;a.required=true;a.value=val;a.dataset.key=key;r.insertCell().append(a);}});
  $("rResult").hidden=true;$("rComparison").hidden=true;researchComparisonResult=null;
  const options=$("rComparisonPolicies");options.replaceChildren();
  for(const p of [...researchComparisonDefaults,"Immediate-first","Earliest Arrival"]){
    const l=document.createElement("label"),c=document.createElement("input");l.className="inline-check";c.type="checkbox";c.value=p;c.checked=researchComparisonDefaults.includes(p);l.append(c,document.createTextNode(p));options.append(l);
  }
  $("rStatus").textContent="Configure the research assumptions and run or compare policies.";
}
$("rAddOverride").addEventListener("click",()=>{try{
  const total=project.ccps.reduce((n,s)=>n+s.immediate+s.delayed,0),id=$("rOverrideId").valueAsNumber;
  if(!Number.isInteger(id)||id<1||id>total)throw new Error("Patient ID must be 1–"+total);
  for(const key of ["rOverrideId","rOverrideRpm","rOverrideInjury","rOverrideLife"])if(!$(key).checkValidity())throw new Error("Check patient override values");
  const list=jsonField("rPatients","array").filter(p=>p.id!==id);
  list.push({id,model:$("rOverrideModel").value,curve:Number($("rOverrideCurve").value),rpm:$("rOverrideRpm").valueAsNumber,eta_case:Number($("rOverrideEta").value),minutes_before_start:$("rOverrideInjury").valueAsNumber,lifetime_multiplier:$("rOverrideLife").valueAsNumber});
  $("rPatients").value=JSON.stringify(list,null,2);$("rStatus").textContent="Patient override added. Save settings to persist.";
}catch(e){$("rStatus").textContent=e.message;}});
$("rAddIncident").addEventListener("click",()=>{try{
  const list=jsonField("rEvents","array"),incident=buildIncident("research",project,list);list.push(incident);$("rEvents").value=JSON.stringify(list,null,2);$("rStatus").textContent="Incident added. Save settings to persist.";
}catch(e){$("rStatus").textContent=e.message;}});
$("researchMap").addEventListener("click",event=>{if(!researchResult?.segments.length)return;const p=new DOMPoint(event.clientX,event.clientY).matrixTransform($("researchMap").getScreenCTM().inverse());$("rEvents").closest("details").open=true;$("rStatus").textContent=selectIncidentPoint("research",p,researchResult.segments);});
function saveResearch(){
  if(!$("researchForm").reportValidity())throw new Error("Check numeric settings");
  const cfg={...project.research};for(const [id,key] of Object.entries(researchFields)){const v=Number($(id).value);if(!Number.isFinite(v))throw new Error("Invalid "+key);cfg[key]=v;}
  cfg.patient_model=$("rModel").value;cfg.hospital_resources=$("rResources").checked;cfg.use_latent_patient_state_for_dispatch=$("rLatent").checked;cfg.road_speeds=jsonField("rRoadSpeeds","object");cfg.patient_overrides=jsonField("rPatients","array");
  const events=jsonField("rEvents","array");
  const hs=project.hospitals.map((h,i)=>{const updated={...h};for(const el of $("rHospitals").tBodies[0].rows[i].querySelectorAll("input"))updated[el.dataset.key]=el.valueAsNumber;return updated;});
  project.research=cfg;project.research_events=events;project.research_policy=$("researchPolicy").value;project.ambulance_capacity=$("rCapacity").valueAsNumber;project.hospitals=hs;
  $("ambulanceCapacity").value=project.ambulance_capacity;dirty=true;
  $("rStatus").textContent="Research settings saved in scenario. Save project to persist to disk.";
}
function stopResearch(){if(researchTick!==null)clearInterval(researchTick);researchTick=null;$("rPlay").textContent="Play";}
$("openResearch").addEventListener("click",()=>{if(!project.ccps.length||!project.hospitals.length){status("Place CCPs and hospitals first.");return;}initResearch();$("researchDialog").showModal();});
$("closeResearch").addEventListener("click",()=>{if(!researchBusy)$("researchDialog").close();});$("researchDialog").addEventListener("cancel",e=>{if(researchBusy)e.preventDefault();});
$("researchDialog").addEventListener("close",stopResearch);
$("rSave").addEventListener("click",()=>{try{saveResearch();}catch(e){$("rStatus").textContent=e.message;}});
$("researchForm").addEventListener("submit",async e=>{e.preventDefault();if(researchBusy)return;
  try{saveResearch();stopResearch();researchBusy=true;$("rRun").disabled=$("rCompare").disabled=$("rSave").disabled=$("closeResearch").disabled=true;$("rStatus").textContent="Running research simulation…";$("rResult").hidden=true;$("rComparison").hidden=true;
    researchProject=JSON.parse(JSON.stringify(researchInput()));researchResult=await api("/api/research",{...researchProject,policy:project.research_policy,playback:$("rPlayback").checked});
    trackedAmbulance=0;researchPage=0;$("rFilter").value="";renderResearch();$("rStatus").textContent="Complete. Scoring at "+researchResult.scoring+".";
  }catch(err){$("rStatus").textContent=err.message;}finally{researchBusy=false;$("rRun").disabled=$("rCompare").disabled=$("rSave").disabled=$("closeResearch").disabled=false;}
});
$("rCompare").addEventListener("click",async()=>{
  if(researchBusy)return;
  try{
    const comparison_policies=[...$("rComparisonPolicies").querySelectorAll("input:checked")].map(c=>c.value);
    if(comparison_policies.length<2)throw new Error("Select at least two comparison methods.");
    saveResearch();stopResearch();researchBusy=true;
    $("rRun").disabled=$("rCompare").disabled=$("rSave").disabled=$("closeResearch").disabled=true;
    $("rResult").hidden=true;$("rComparison").hidden=true;
    $("rStatus").textContent="Comparing "+comparison_policies.length+" Research policies (including training when RL is selected)…";
    researchComparisonResult=await api("/api/research-compare",{...researchInput(),comparison_policies});
    renderResearchComparison();
    const r=researchComparisonResult;
    $("rStatus").textContent="Comparison complete: "+(r.results.length-r.failed)+"/"+r.results.length+" successful runs.";
  }catch(err){$("rStatus").textContent=err.message;}
  finally{researchBusy=false;$("rRun").disabled=$("rCompare").disabled=$("rSave").disabled=$("closeResearch").disabled=false;}
});
function renderResearchComparison(){
  const r=researchComparisonResult;const body=$("rComparisonTable").tBodies[0];body.replaceChildren();
  $("rComparisonInfo").textContent="Seed "+r.seed+" · Horizon "+r.horizon+" min · Scoring at "+r.scoring+(r.baseline?" · Difference versus "+r.baseline:"");
  for(const row of r.results){
    const m=row.metrics??{};
    rowOf(body,[row.policy,fmt(m.score,3),fmt(row.score_difference,3),m.total==null?"—":m.arrived+" / "+m.total,m.treated,fmt(m.total_seconds,4),
      row.rl?fmt(m.training_seconds,4):"—",row.rl?.training_episodes,row.rl?.learned_states,row.error??(row.rl?.budget_limited?"Training budget reached":"Complete")]);
  }
  cdfPlot($("rComparisonCdf"),r.results.filter(row=>row.metrics).map(row=>[row.policy,row.probabilities]),
    "Research survival CDF — not scored by horizon = 0%","Survival probability at "+r.scoring);
  $("rComparison").hidden=false;
}
$("rComparisonCsv").addEventListener("click",()=>{const r=researchComparisonResult;if(!r)return;
  exportRows(r.results.map(row=>({policy:row.policy,seed:r.seed,horizon:r.horizon,scoring:r.scoring,baseline:r.baseline,
    score_difference:row.score_difference,...row.metrics,...(row.rl?{rl_training_episodes:row.rl.training_episodes,rl_learned_states:row.rl.learned_states,rl_budget_limited:row.rl.budget_limited}:{}),error:row.error})),"research_policy_comparison.csv");
});
$("rComparisonJson").addEventListener("click",()=>{if(researchComparisonResult)download(JSON.stringify(researchComparisonResult,null,2),"application/json","research_policy_comparison.json");});
function renderResearch(){
  const m=researchResult.metrics;$("rResult").hidden=false;
  metricsCards("rMetrics",[["Expected survivors",fmt(m.score)],["Immediate / delayed score",fmt(m.immediate_score)+" / "+fmt(m.delayed_score)],["Arrived / total",m.arrived+" / "+m.total],["Treated",m.treated],["Mean / max evacuation (min)",fmt(m.mean_evacuation)+" / "+fmt(m.max_evacuation)],["Mean pickup wait (min)",fmt(m.mean_pickup_wait)],["Mean treatment wait (min)",fmt(m.mean_treatment_wait)],["Ambulance utilization",fmt(m.vehicle_utilization*100,1)+"%"],["Hospital bed utilization",m.hospital_utilization==null?"—":fmt(m.hospital_utilization*100,1)+"%"],["Trips",m.trips],["Rescue transfers",m.transfers??0],["Patient deteriorations",m.deteriorations??0],["Fleet / CCPs",m.ambulances+" / "+m.ccps],["Distance / empty (km)",fmt(m.distance_km)+" / "+fmt(m.empty_km)],["MILP solves / fallbacks",m.solves+" / "+m.fallbacks],["Total runtime (s, incl. training)",fmt(m.total_seconds??m.seconds,3)]]);
  showDiagnostics("rSolverPanel","rSolverTable",researchResult.solver_diagnostics??[]);showRollouts("r",researchResult.rollout_diagnostics??[]);if(researchResult.policy==="Adaptive Rollout") $("rMetrics").append(Object.assign(document.createElement("p"),{textContent:"Rollout: "+m.rollout_rounds+" searches; "+m.rollout_fallbacks+" greedy fallbacks; "+fmt(m.rollout_seconds,3)+" seconds planning."}));if(researchResult.rl) $("rMetrics").append(Object.assign(document.createElement("p"),{textContent:"RL: "+researchResult.rl.training_episodes+" episodes; "+researchResult.rl.learned_states+" learned states; "+researchResult.rl.unseen_state_dispatches+" unseen dispatches."}));
  $("rIncidentLog").textContent=researchResult.log.map(e=>`${fmt(e.minute,2)} min: ${e.event}`).join("\n");
  cdfPlot($("rCdf"),[[researchResult.policy,researchResult.probabilities]],"Research patient survival CDF","Survival probability at "+researchResult.scoring);
  $("rPlaybackPanel").hidden=!researchResult.frames.length;
  $("rTimeline").max=Math.max(0,researchResult.frames.length-1);$("rTimeline").value=0;if(researchResult.frames.length)renderResearchFrame(0);
  const body=$("rVehicleTable").tBodies[0];body.replaceChildren();for(const v of researchResult.ambulances){const row=rowOf(body,[v.id,v.trips,fmt(v.distance_km),fmt(v.empty_km),fmt(v.utilization*100,1)+"%"]);row.addEventListener("click",()=>{trackedAmbulance=v.id;$("rVehicleTrips").textContent=researchResult.trips.filter(t=>t.ambulance===v.id).map(t=>`A${v.id} · CCP ${t.ccp} → H${t.hospital} · P${t.patients.join(", P")} · ${fmt(t.dispatch,1)}–${fmt(t.arrival,1)} min`).join("\n")||"No completed trips";renderResearchFrame(Number($("rTimeline").value));});}
  $("rPatientHistory").textContent="Select a patient to view its timeline.";$("rVehicleTrips").textContent="Select an ambulance to inspect completed trips.";
  renderResearchPatients();
}
function renderResearchPatients(){
  if(!researchResult)return;const q=$("rFilter").value.trim().toLowerCase();
  const filtered=researchResult.patients.filter(p=>!q||(String(p.id)===q||p.status.toLowerCase().includes(q)||p.triage.toLowerCase().includes(q)));
  const n=Math.max(1,Math.ceil(filtered.length/100));researchPage=Math.min(researchPage,n-1);const body=$("rPatientTable").tBodies[0];body.replaceChildren();
  for(const p of filtered.slice(researchPage*100,(researchPage+1)*100)){const r=rowOf(body,[p.id,p.ccp,p.triage,p.model,p.status,"A"+(p.ambulance||"—")+" / H"+(p.hospital||"—"),fmt(p.pickup,1),fmt(p.arrival,1),fmt(p.treatment,1),fmt(p.survival*100,1)+"%"]);
    r.addEventListener("click",()=>{trackedAmbulance=p.ambulance;$("rPatientHistory").textContent="Patient "+p.id+" · "+p.model+"\n"+p.history.map(h=>fmt(h.minute,2)+" min: "+h.state+(h.ambulance?" (A"+h.ambulance+", H"+h.hospital+")":"")).join("\n");renderResearchFrame(Number($("rTimeline").value));});}
  $("rPage").textContent=(researchPage+1)+"/"+n+" · "+filtered.length+" patients";$("rPrevious").disabled=researchPage===0;$("rNext").disabled=researchPage===n-1;
}
function renderResearchFrame(t){
  const f=researchResult?.frames[t];if(!f)return;const map=$("researchMap");map.replaceChildren();
  for(const r of researchProject.map.roads)map.append(roadLine(r,"#82949b",1.4));
  for(const [id,factor] of f.slowdowns??[]){const seg=researchResult.segments[id-1];if(seg)map.append(roadLine(seg,"#f59e0b",4));}
  for(const id of f.closed){const seg=researchResult.segments[id-1];if(seg)map.append(roadLine(seg,"#bf1626",5));}
  for(const [locations,color,prefix] of [[f.ccps?.map(position=>({position}))??researchProject.ccps,"#d55e00","C"],[researchProject.hospitals,"#0072b2","H"]])locations.forEach((s,i)=>{const [x,y]=s.position,h=prefix==="H"?f.hospitals[i]:null;map.append(svg("circle",{cx:x,cy:y,r:9,fill:h?.shutdown?"#dc2626":color}));const l=svg("text",{x:x+12,y:y-10,"font-size":18});l.textContent=prefix+(i+1)+(h?h.shutdown?" (closed)":" ("+h.occupied+"/"+h.beds+", Q:"+h.queued+", Teams:"+h.teams+", OR:"+h.ors+")":"");map.append(l);});
  const colors={...phaseStyles,loading:["#8b5cf6","Loading"],unloading:["#0891b2","Unloading"]};
  f.vehicles.forEach((v,i)=>{const [x,y]=v.position;map.append(svg("rect",{x:x-7,y:y-7,width:14,height:14,fill:colors[v.phase]?.[0]??"#64748b",stroke:trackedAmbulance===i+1?"#111827":"none","stroke-width":3}));const l=svg("text",{x:x+9,y:y+20,"font-size":15});l.textContent="A"+(i+1)+(v.patients.length?" ("+v.patients.length+")":"");map.append(l);});
  $("rMinute").textContent=t;$("rTimeline").value=t;$("rFrameInfo").textContent=`Minute ${t} | Arrived ${f.admitted}/${f.total} | Treated ${f.treated} | Expected survivors ${fmt(f.score)} | Transfers ${f.transfers??0} | Deteriorations ${f.deteriorations??0}${f.communication_down?" | Communications down":""}`;
}
$("rFilter").addEventListener("input",()=>{researchPage=0;renderResearchPatients();});$("rPrevious").addEventListener("click",()=>{researchPage--;renderResearchPatients();});$("rNext").addEventListener("click",()=>{researchPage++;renderResearchPatients();});
$("rTimeline").addEventListener("input",()=>{stopResearch();renderResearchFrame(Number($("rTimeline").value));});$("rPlay").addEventListener("click",()=>{if(researchTick!==null){stopResearch();return;}if(Number($("rTimeline").value)>=researchResult.frames.length-1)renderResearchFrame(0);$("rPlay").textContent="Pause";researchTick=setInterval(()=>{const t=Number($("rTimeline").value)+1;if(t>=researchResult.frames.length){stopResearch();return;}renderResearchFrame(t);},100);});
$("rRolloutCsv").addEventListener("click",()=>exportRows(researchResult?.rollout_diagnostics??[],"research_rollout_diagnostics.csv"));
$("rSolverCsv").addEventListener("click",()=>exportRows(researchResult?.solver_diagnostics??[],"research_solver_diagnostics.csv"));
$("rExport").addEventListener("click",()=>download(JSON.stringify(researchResult,null,2),"application/json","research_result.json"));
$("rPatientCsv").addEventListener("click",()=>exportRows(researchResult.patients.map(({history,...p})=>p),"research_patients.csv"));
$("rTripCsv").addEventListener("click",()=>exportRows(researchResult.trips,"research_trips.csv"));

// Experiment sweeps
const experimentPolicies={research:["Greedy Survival","Immediate-first","Earliest Arrival","Batch MILP","Advanced DCT (Lookahead)","Reinforcement Learning","Adaptive Rollout"],legacy_dynamic:["Greedy Survival","Advanced DCT","Immediate-first","Reinforcement Learning","Adaptive Rollout"],legacy_static:methods};
function initExperimentPolicies(){
  const mode=$("eMode").value,el=$("ePolicies");el.replaceChildren();
  for(const p of experimentPolicies[mode]){const l=document.createElement("label"),c=document.createElement("input");l.className="inline-check";c.type="checkbox";c.value=p;c.checked=mode!=="research"||researchComparisonDefaults.includes(p);l.append(c,document.createTextNode(p));el.append(l);}
  if(mode!=="research")$("eReps").value=1;
  $("eCaps").value=mode==="legacy_static"?"1":String(project.ambulance_capacity??1);
  updateExperimentCount();
}
function sweepList(id,min,max){const x=$(id).value.trim();if(!x)return undefined;const v=x.split(",").map(s=>Number(s.trim()));if(v.some(n=>!Number.isInteger(n)||n<min||n>max))throw new Error("Invalid sweep: "+id);return [...new Set(v)];}
function experimentSpec(){return {mode:$("eMode").value,repetitions:$("eReps").valueAsNumber,seed:$("eSeed").valueAsNumber,workers:$("eWorkers").valueAsNumber,trajectory_step:$("eStep").valueAsNumber,fleets:sweepList("eFleets",1,2500),capacities:sweepList("eCaps",1,1000),curves:sweepList("eCurves",1,3),policies:[...$("ePolicies").querySelectorAll("input:checked")].map(c=>c.value)};}
function updateExperimentCount(){try{const e=experimentSpec();$("eCount").textContent=`${e.repetitions*(e.fleets?.length??1)*(e.capacities?.length??1)*(e.curves?.length??1)*e.policies.length} simulation runs. Maximum 10,000 per request.`;}catch(e){$("eCount").textContent=e.message;}}
$("openExperiment").addEventListener("click",()=>{if(!project.ccps.length||!project.hospitals.length){status("Place CCPs and hospitals first.");return;}if(project.map.paper)$("eMode").value="legacy_static";initExperimentPolicies();$("eStatus").textContent="";$("eResult").hidden=true;$("experimentDialog").showModal();});
$("closeExperiment").addEventListener("click",()=>{if(!$("eRun").disabled)$("experimentDialog").close();});$("experimentDialog").addEventListener("cancel",e=>{if($("eRun").disabled)e.preventDefault();});
$("eMode").addEventListener("change",initExperimentPolicies);$("experimentForm").addEventListener("input",updateExperimentCount);
$("experimentForm").addEventListener("submit",async e=>{e.preventDefault();if($("eRun").disabled)return;try{
  const experiment=experimentSpec();if(!experiment.policies.length)throw new Error("Select policies.");
  $("eRun").disabled=true;$("eResult").hidden=true;$("eStatus").textContent="Running experiment. MILP sweeps can take several minutes…";
  const job=await api("/api/experiment-start",{project:researchInput(),experiment});experimentJobId=job.id;$("eCancel").disabled=false;
  $("eProgress").value=0;$("eProgress").max=1;
  while(true){const state=await api("/api/experiment-status",{id:job.id});$("eProgress").max=Math.max(1,state.total);$("eProgress").value=state.completed;
    $("eStatus").textContent=`${state.cancelling?"Cancelling after active runs":"Running"}: ${state.completed}/${state.total||"?"}`;
    if(!state.running){if(state.error_message)throw new Error(state.error_message);experimentResult=state.result;break;}await new Promise(r=>setTimeout(r,600));}
  renderExperiment();$("eStatus").textContent=`${experimentResult.cancelled?"Cancelled; ":""}Completed ${experimentResult.completed-experimentResult.failed}/${experimentResult.count} successful runs. ${experimentResult.interval}`;
}catch(err){$("eStatus").textContent=err.message;}finally{$("eRun").disabled=false;$("eCancel").disabled=true;experimentJobId=null;}});
$("eCancel").addEventListener("click",async()=>{if(experimentJobId===null)return;try{$("eCancel").disabled=true;await api("/api/experiment-cancel",{id:experimentJobId});}catch(e){$("eStatus").textContent=e.message;}});
function renderExperiment(){
  $("eResult").hidden=false;const body=$("eTable").tBodies[0];body.replaceChildren();for(const g of experimentResult.summary){const m=g.metrics,s=m.score;rowOf(body,[g.fleet??"Current",g.capacity,["","High","Moderate","Low"][g.curve],g.policy,s?.n??0,fmt(s?.mean),fmt(s?.sd),s?.ci_low==null?"—":fmt(s.ci_low)+" – "+fmt(s.ci_high),fmt(m.paired_score_difference?.mean),fmt(m.arrived?.mean),g.failures]);}
  const groups=experimentResult.summary.filter(g=>g.metrics.score).slice(0,24);const chart=svg("svg",{viewBox:`0 0 1000 ${Math.max(100,groups.length*33+50)}`,role:"img","aria-label":"Mean survivors by configuration"});const max=Math.max(1,...groups.map(g=>g.metrics.score.ci_high??g.metrics.score.mean));
  groups.forEach((g,i)=>{const y=22+i*33,s=g.metrics.score;const l=svg("text",{x:8,y:y+12,"font-size":12});l.textContent=`${g.fleet??"Current"}/${g.capacity}/${["","H","M","L"][g.curve]} · ${g.policy}`;chart.append(l,svg("rect",{x:300,y,width:Math.max(0,s.mean/max*610),height:16,rx:3,fill:"#006454"}));if(s.ci_low!=null){const a=300+Math.max(0,s.ci_low)/max*610,b=300+s.ci_high/max*610;chart.append(svg("line",{x1:a,x2:b,y1:y+8,y2:y+8,stroke:"#172c35","stroke-width":2}),svg("line",{x1:b,x2:b,y1:y+3,y2:y+13,stroke:"#172c35"}));}const text=svg("text",{x:920,y:y+12,"font-size":12});text.textContent=fmt(s.mean);chart.append(text);});
  $("eChart").replaceChildren(chart);
  const select=$("eTrajectorySelect");select.replaceChildren();const seen=new Set();
  for(const g of experimentResult.summary){if(!g.trajectory?.length)continue;const key=JSON.stringify([g.fleet,g.capacity,g.curve]);if(seen.has(key))continue;seen.add(key);const o=document.createElement("option");o.value=key;o.textContent=`Fleet ${g.fleet??"current"}, capacity ${g.capacity}, severity ${["","High","Moderate","Low"][g.curve]}`;select.append(o);}
  $("eTrajectoryLabel").hidden=!seen.size;renderExperimentTrajectory();
}
function renderExperimentTrajectory(){
  const el=$("eTrajectory");el.replaceChildren();if(!$("eTrajectorySelect").value)return;
  const key=$("eTrajectorySelect").value,groups=experimentResult.summary.filter(g=>JSON.stringify([g.fleet,g.capacity,g.curve])===key&&g.trajectory?.length);
  if(!groups.length)return;const xmax=Math.max(1,...groups.flatMap(g=>g.trajectory.map(p=>p.minute))),ymax=Math.max(1,...groups.flatMap(g=>g.trajectory.map(p=>p.score.ci_high??p.score.mean)));
  const chart=svg("svg",{viewBox:"0 0 1000 430",role:"img","aria-label":"Mean expected survivors over simulation time with approximate 95% confidence intervals"});
  const x=t=>65+t/xmax*700,y=s=>365-s/ymax*320;const colors=["#0072b2","#d55e00","#00865e","#995192","#967000"];
  const label=(a,b,value)=>{const t=svg("text",{x:a,y:b,"font-size":12,fill:"#193a42"});t.textContent=value;chart.append(t);};
  for(let i=0;i<=5;i++){const a=x(xmax*i/5),b=y(ymax*i/5);chart.append(svg("line",{x1:a,x2:a,y1:45,y2:365,stroke:"#dfe7e6"}),svg("line",{x1:65,x2:765,y1:b,y2:b,stroke:"#dfe7e6"}));label(a-10,384,fmt(xmax*i/5,0));label(9,b+4,fmt(ymax*i/5,1));}
  groups.forEach((g,i)=>{const c=colors[i%colors.length],ps=g.trajectory;const band=ps.every(p=>p.score.ci_low!=null);
    if(band){const poly=ps.map(p=>[x(p.minute),y(p.score.ci_high)]).concat(ps.slice().reverse().map(p=>[x(p.minute),y(Math.max(0,p.score.ci_low))]));chart.append(svg("polygon",{points:poly.map(p=>p.join(",")).join(" "),fill:c,"fill-opacity":.13}));}
    chart.append(svg("polyline",{points:ps.map(p=>[x(p.minute),y(p.score.mean)].join(",")).join(" "),fill:"none",stroke:c,"stroke-width":3}),svg("line",{x1:790,x2:815,y1:80+i*25,y2:80+i*25,stroke:c,"stroke-width":3}));label(820,84+i*25,g.policy);
  });label(325,407,"Simulation minute");label(65,25,"Mean expected survivors (approx. 95% CI)");el.append(chart);
}
$("eTrajectorySelect").addEventListener("change",renderExperimentTrajectory);
$("eCsv").addEventListener("click",()=>exportRows(experimentResult.runs.map(({metrics,...r})=>({...r,...metrics})),"experiment_runs.csv"));
$("eSummaryCsv").addEventListener("click",()=>exportRows(experimentResult.summary.map(({metrics,...g})=>({...g,...Object.fromEntries(Object.entries(metrics).flatMap(([k,v])=>Object.entries(v).map(([stat,n])=>[k+"_"+stat,n])))})),"experiment_summary.csv"));
$("eJson").addEventListener("click",()=>download(JSON.stringify(experimentResult,null,2),"application/json","experiment.json"));

// Facility candidate search
function placementIds(){const el=$("pId");el.replaceChildren();project[$("pKind").value].forEach((_,i)=>{const opt=document.createElement("option");opt.value=i+1;opt.textContent=i+1;el.append(opt);});placementResult=null;$("pApply").disabled=true;}
$("openPlacement").addEventListener("click",()=>{if(!project.ccps.length||!project.hospitals.length){status("Place CCPs and hospitals first.");return;}placementIds();$("pCandidates").value="";$("pTable").tBodies[0].replaceChildren();$("pStatus").textContent="Search selected locations using saved Research assumptions.";$("placementDialog").showModal();});
$("closePlacement").addEventListener("click",()=>{if(!$("pRun").disabled)$("placementDialog").close();});$("placementDialog").addEventListener("cancel",e=>{if($("pRun").disabled)e.preventDefault();});
$("pKind").addEventListener("change",placementIds);$("pId").addEventListener("change",()=>{placementResult=null;$("pApply").disabled=true;});
$("pSample").addEventListener("click",()=>{const origin=project[$("pKind").value][Number($("pId").value)-1].position;const pts=[...new Map(project.map.roads.flat().map(p=>[p.join(","),p])).values()];pts.sort((a,b)=>Math.hypot(a[0]-origin[0],a[1]-origin[1])-Math.hypot(b[0]-origin[0],b[1]-origin[1]));$("pCandidates").value=pts.slice(0,20).map(p=>p.join(",")).join("\n");});
$("placementForm").addEventListener("submit",async e=>{e.preventDefault();if($("pRun").disabled)return;try{const candidates=$("pCandidates").value.trim().split(/\r?\n/).filter(Boolean).map(s=>s.split(",").map(Number));if(candidates.some(p=>p.length!==2||p.some(n=>!Number.isFinite(n))))throw new Error("Enter one numeric x,y coordinate pair per line");
  $("pRun").disabled=true;$("pApply").disabled=true;$("pStatus").textContent="Evaluating candidate sites…";placementResult=await api("/api/placement",{project:researchInput(),placement:{kind:$("pKind").value,id:Number($("pId").value),policy:$("pPolicy").value,candidates}});
  const body=$("pTable").tBodies[0];body.replaceChildren();for(const c of placementResult.candidates){const best=c.position.join(",")===placementResult.best.join(",");const r=rowOf(body,[c.position.map(n=>fmt(n,2)).join(", "),fmt(c.score),c.arrived??"—",c.error??(best?"Best":"Evaluated")]);if(best)r.classList.add("selected");}
  $("pStatus").textContent=placementResult.note+" Best score: "+fmt(placementResult.best_score);$("pApply").disabled=false;
}catch(err){$("pStatus").textContent=err.message;}finally{$("pRun").disabled=false;}});
$("pApply").addEventListener("click",()=>{if(!placementResult)return;if(!confirm("Move the selected facility to the best candidate?"))return;project[placementResult.kind][placementResult.id-1].position=placementResult.best;clearResults();refresh();$("placementDialog").close();status("Facility placement applied.");});

// CSV parser accepts quoted fields and CRLF. Timestamp format is explicit ISO or numeric minute.
function parseCsv(text){const rows=[];let row=[],field="",quoted=false;for(let i=0;i<text.length;i++){const c=text[i];if(quoted){if(c==='"'){if(text[i+1]==='"'){field+='"';i++;}else quoted=false;}else field+=c;}else if(c==='"'&&!field)quoted=true;else if(c===","){row.push(field);field="";}else if(c==="\n"){row.push(field.replace(/\r$/,""));rows.push(row);row=[];field="";}else field+=c;}if(quoted)throw new Error("Unterminated CSV quote");if(field||row.length){row.push(field.replace(/\r$/,""));rows.push(row);}return rows.filter(r=>r.some(v=>v.trim()));}
$("openGps").addEventListener("click",()=>{$("gStatus").textContent="";$("gMetrics").replaceChildren();$("gTable").tBodies[0].replaceChildren();$("gApply").disabled=$("gCsv").disabled=true;gpsResult=null;$("gpsDialog").showModal();});
$("closeGps").addEventListener("click",()=>{if(!$("gRun").disabled)$("gpsDialog").close();});$("gpsDialog").addEventListener("cancel",e=>{if($("gRun").disabled)e.preventDefault();});
$("gpsForm").addEventListener("submit",async e=>{e.preventDefault();if($("gRun").disabled)return;try{
  const file=$("gFile").files[0];if(!file||file.size>15e6)throw new Error("Supply a CSV under 15 MB");const rows=parseCsv(await file.text()),header=rows.shift()?.map(s=>s.trim().toLowerCase().replace(/^\ufeff/,""))??[];
  const geo=$("gMode").value==="geo",id=header.indexOf("trip_id"),minute=header.indexOf("minute"),ts=header.indexOf("timestamp"),x=header.indexOf(geo?"longitude":"x"),y=header.indexOf(geo?"latitude":"y"),groupId=header.indexOf("group_id");
  if(id<0||(minute<0&&ts<0)||x<0||y<0)throw new Error("Required CSV columns not found.");
  const groups=new Map(),groupNames=new Map();for(const r of rows){const key=r[id]?.trim();if(!key)throw new Error("Blank trip ID");const t=minute>=0?Number(r[minute]):Date.parse(r[ts])/60000;const p=[Number(r[x]),Number(r[y])];if(!Number.isFinite(t)||p.some(n=>!Number.isFinite(n))||!r[x]?.trim()||!r[y]?.trim()||(minute>=0&&!r[minute]?.trim()))throw new Error("Invalid timestamp or coordinate for "+key);if(groupId>=0){const group=r[groupId]?.trim()||key;if(groupNames.has(key)&&groupNames.get(key)!==group)throw new Error("Inconsistent group_id for "+key);groupNames.set(key,group);}if(!groups.has(key))groups.set(key,[]);groups.get(key).push({minute:t,position:p});}
  $("gRun").disabled=true;$("gApply").disabled=$("gCsv").disabled=true;$("gStatus").textContent="Computing observed and routed travel times…";
  gpsResult=await api("/api/gps-validation",{project:researchInput(),geographic:geo,holdout_every:$("gHoldout").valueAsNumber,preserve_road_speeds:$("gPreserve").checked,traces:[...groups].map(([id,samples])=>({id,group:groupNames.get(id)??id,samples}))});
  metricsCards("gMetrics",[["Calibrated base speed",fmt(gpsResult.calibrated_speed_kmh)+" km/h"],["Training travel-time CV",fmt(gpsResult.calibrated_speed_cv,3)],["Training count",gpsResult.training.n],["Holdout count",gpsResult.holdout.n],["Train MAE before / after",fmt(gpsResult.training.mae)+" / "+fmt(gpsResult.calibrated_training.mae)],["Holdout MAE before / after",fmt(gpsResult.holdout.mae)+" / "+fmt(gpsResult.calibrated_holdout.mae)],["Holdout RMSE before / after",fmt(gpsResult.holdout.rmse)+" / "+fmt(gpsResult.calibrated_holdout.rmse)]]);
  const body=$("gTable").tBodies[0];body.replaceChildren();gpsResult.rows.forEach((r,i)=>{const c=gpsResult.calibrated_rows[i];rowOf(body,[r.id,r.holdout?"Holdout":"Training",fmt(r.observed_km),fmt(r.routed_km),fmt(r.observed_minutes),fmt(r.predicted_minutes),fmt(c.predicted_minutes),fmt(c.error_minutes),fmt(r.position_rmse_km)+" / "+fmt(c.position_rmse_km),fmt(r.mean_cross_track_km)]);});
  for(const error of gpsResult.errors)rowOf(body,[error.id,"Rejected",error.error]);$("gStatus").textContent=gpsResult.note+" Rejected traces: "+gpsResult.errors.length;
  $("gApply").disabled=!gpsResult.can_apply;$("gCsv").disabled=false;
}catch(err){$("gStatus").textContent=err.message;}finally{$("gRun").disabled=false;}});
$("gApply").addEventListener("click",()=>{if(!gpsResult)return;if(!gpsResult.can_apply||!confirm("Apply training-only calibrated travel settings to this project?"))return;project.research={...project.research,speed_kmh:gpsResult.calibrated_speed_kmh,road_speeds:gpsResult.calibrated_road_speeds??{},...($("gApplyCv").checked&&gpsResult.calibrated_speed_cv!=null?{speed_cv:gpsResult.calibrated_speed_cv}:{})};dirty=true;$("gStatus").textContent="Calibrated base speed saved to Research settings. Future routes are recalculated.";});
$("gCsv").addEventListener("click",()=>exportRows(gpsResult.rows.map((r,i)=>({...r,calibrated_minutes:gpsResult.calibrated_rows[i].predicted_minutes,calibrated_error:gpsResult.calibrated_rows[i].error_minutes})),"gps_validation.csv"));
