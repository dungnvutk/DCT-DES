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
  for (const trip of outcome.results[chosenMethod]?.trips || []) {
    const row = trips.insertRow();
    row.classList.toggle("selected", trip === chosenTrip);
    const button = document.createElement("button");
    button.textContent = "A" + trip[0];
    button.addEventListener("click", () => { chosenTrip = trip; refresh(); });
    row.insertCell().append(button);
    for (const value of ["CCP" + (trip[1] + 1), ["Immediate", "Delayed"][trip[2]], "H" + (trip[3] + 1),
      trip[4], trip[5], (100 * trip[6]).toFixed(1) + "%"]) row.insertCell().textContent = value;
  }
}

function refresh() {
  $("mapName").textContent = project ? project.name : "Map";
  $("map").classList.toggle("placing", Boolean(mode));
  for (const id of ["ccp", "hospital", "save"]) $(id).disabled = !project || busy;
  for (const id of ["openMap", "demo", "paperDemo", "openProject", "curve", "method", "horizon"]) $(id).disabled = busy;
  $("ccp").setAttribute("aria-pressed", mode === "ccps");
  $("hospital").setAttribute("aria-pressed", mode === "hospitals");
  for (const id of ["run", "analysis", "dynamic"])
    $(id).disabled = busy || !project?.ccps.length || !project?.hospitals.length;
  if(project?.map.paper) $("dynamic").disabled=true;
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

function confirmReplace() { return !dirty || confirm("Replace this scenario and its unsaved results?"); }

async function loadMap(raw, name, demo = false) {
  const map = await api(typeof raw === "string" ? "/api/xml" : "/api/map", raw);
  project = {format: "digital-twin-cpp", version: 1, name, map, ccps: [], hospitals: [], curve: 1, horizon: 240, method: "DCT"};
  $("curve").value = "1";
  $("horizon").value = 240;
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
  project={format:"digital-twin-cpp",version:1,name:"Thessaloniki — Figure 2",map:{paper:true,scale:.021,roads:[],drawings:[]},ccps:[[32,584],[1601,140]].map(position=>({position,immediate:15,delayed:5})),hospitals:hospitals.map((position,i)=>({position,ambulances:1,capacity:capacity[i]})),curve:1,horizon:240,method:"DCT"};
  $("curve").value="1";$("horizon").value=240;clearResults();mode=null;status("Paper Scenario 2 (high severity) loaded.");refresh();
});
function migratePython(saved) {
  if (saved.format !== "digital-twin-simulator") return saved;
  if(saved.version===1)return {format:"digital-twin-cpp",version:1,name:saved.map.name,map:{paper:true,scale:.021,roads:[],drawings:[]},ccps:saved.ccps.map(({x,y,immediate,delayed})=>({position:[x,y],immediate,delayed})),hospitals:saved.hospitals.map(({x,y,ambulances,capacity})=>({position:[x,y],ambulances,capacity})),curve:{High:1,Moderate:2,Low:3}[saved.severity],horizon:saved.horizon??240,method:saved.method||"DCT"};
  if(saved.version!==3)return saved;
  const roads = saved.map.roads;
  return {
    format: "digital-twin-cpp", version: 1, name: saved.map.name,
    map: {scale: saved.map.km_per_pixel, roads, drawings: roads.map(line => ({kind: "LineString", layer: "road", paths: [line]}))},
    ccps: saved.ccps.map(({x,y,immediate,delayed}) => ({position: [x,y], immediate, delayed})),
    hospitals: saved.hospitals.map(({x,y,ambulances,capacity}) => ({position: [x,y], ambulances,capacity})),
    curve: {High: 1, Moderate: 2, Low: 3}[saved.severity],
    horizon: saved.horizon ?? 240,
    method: methods.includes(saved.method) ? saved.method : "DCT"
  };
}

function checkProject(saved) {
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
    if (!Number.isInteger(saved.horizon)||saved.horizon<1||saved.horizon>1440) throw new Error("Invalid horizon");
    checkProject(saved);
    outcome = checkOutcome(saved, saved.outcome) ? saved.outcome : null;
    delete saved.outcome;
    project = saved;
    chosenMethod = outcome ? methods.find(method => outcome.results[method]) : null;
    chosenTrip = mode = null;
    $("curve").value = String(project.curve);
    $("horizon").value = project.horizon;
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
  if(!project)return;
  const n=$("horizon").valueAsNumber;
  if(!Number.isInteger(n)||n<1||n>1440){$("horizon").value=project.horizon;status("Horizon must be 1–1440 minutes.");return;}
  project.horizon=n;clearResults();refresh();
});
function cdfPlot(container, entries, title){
  container.replaceChildren();
  const n=entries[0]?.[1].length ?? 0;
  const heading=document.createElement("h3");heading.textContent=title+" (n = "+n+" per method)";container.append(heading);
  if(!n)return;
  const colors=["#0072b2","#d55e00","#00865e","#995192","#967000"];
  const chart=svg("svg",{viewBox:"0 0 760 420",role:"img","aria-label":title});
  const x=p=>60+640*p,y=p=>355-310*p;
  function label(a,b,t){const node=svg("text",{x:a,y:b,"font-size":13,fill:"#193a42"});node.textContent=t;chart.append(node);}
  for(let i=0;i<=5;i++){let p=i/5;chart.append(svg("line",{x1:x(p),x2:x(p),y1:y(0),y2:y(1),stroke:"#dbe3e5"}));chart.append(svg("line",{x1:x(0),x2:x(1),y1:y(p),y2:y(p),stroke:"#dbe3e5"}));label(x(p)-12,375,Math.round(p*100)+"%");label(15,y(p)+4,Math.round(p*100)+"%");}
  entries.forEach(([name,values],i)=>{
    const sorted=values.slice().sort((a,b)=>a-b);let prev=0;const pts=[[x(0),y(0)]];
    sorted.forEach((p,j)=>{pts.push([x(p),y(prev)]);prev=(j+1)/n;pts.push([x(p),y(prev)]);});pts.push([x(1),y(1)]);
    chart.append(svg("polyline",{points:pts.map(p=>p.join(",")).join(" "),fill:"none",stroke:colors[i%colors.length],"stroke-width":3,"stroke-dasharray":i%2?"8 4":""}));
    const legend=document.createElement("p");legend.style.color=colors[i%colors.length];legend.textContent=name;container.append(legend);
  });
  label(230,403,"Survival probability at hospital arrival");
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
let dynProject=null, incidents=[], replay=null, tick=null, dynBusy=false, dynGeneration=0, segments=[];
function stopPlayback(){if(tick!==null)clearInterval(tick);tick=null;$("playDynamic").textContent="Play";}
function roadSegments(roads){const seen=new Set(),out=[];const lt=(a,b)=>a[0]<b[0]||(a[0]===b[0]&&a[1]<b[1]);for(const line of roads)for(let i=1;i<line.length;i++){let a=line[i-1],b=line[i];if(a[0]===b[0]&&a[1]===b[1])continue;if(lt(b,a))[a,b]=[b,a];const key=JSON.stringify([a,b]);if(!seen.has(key)){seen.add(key);out.push([a,b]);}}return out;}
function renderDynamic(minute){
  if(!dynProject)return;const map=$("dynamicMap");map.replaceChildren();
  const line=(p,color,weight)=>map.append(svg("polyline",{points:p.map(v=>v.join(",")).join(" "),stroke:color,"stroke-width":weight,fill:"none"}));
  for(const r of dynProject.map.roads)line(r,"#82949b",2);
  for(const [locations,color,prefix] of [[dynProject.ccps,"#d55e00","C"],[dynProject.hospitals,"#0072b2","H"]])locations.forEach((s,i)=>{let [cx,cy]=s.position;map.append(svg("circle",{cx,cy,r:9,fill:color}));const label=svg("text",{x:cx+12,y:cy-10,"font-size":18});label.textContent=prefix+(i+1);map.append(label);});
  const f=replay?.frames[minute];
  if(f){for(const id of f.closed)line(segments[id-1],"#bf1626",6);
    f.vehicles.forEach((v,i)=>{let [x,y]=v.position;map.append(svg("rect",{x:x-6,y:y-6,width:12,height:12,fill:v.failed?"#bf1626":"#00865e"}));let l=svg("text",{x:x+8,y:y+16,"font-size":15});l.textContent=i+1;map.append(l);});
    $("dynamicStatus").textContent=`Minute ${f.minute}/${dynProject.horizon} | Admitted ${f.admitted}/${f.total} | Expected survivors ${f.score.toFixed(3)} | Replans ${f.replans} | Fallbacks ${f.fallbacks}`;
  }
  $("timeline").value=minute;$("dynamicMinute").textContent=minute;
}
function updateLog(){ $("dynamicLog").textContent="Scheduled incidents:\n"+incidents.map(e=>`${e.time}: ${e.kind} ID ${e.id}`).join("\n")+(replay?"\nCompleted replay log:\n"+replay.log.join("\n"):""); }
async function dynTask(work){if(dynBusy)return;dynBusy=true;const generation=++dynGeneration;stopPlayback();for(const id of ["playDynamic","stepDynamic","resetDynamic","dynamicCdfButton","dynamicPolicy","timeline"])$(id).disabled=true;try{await work(generation);}catch(e){if(generation===dynGeneration)$("dynamicStatus").textContent=e.message;}finally{dynBusy=false;for(const id of ["playDynamic","stepDynamic","resetDynamic","dynamicCdfButton","dynamicPolicy","timeline"])$(id).disabled=false;}}
async function prepareReplay(){if(replay)return true;let success=false;await dynTask(async generation=>{$("dynamicStatus").textContent="Running dynamic simulation…";let policy=$("dynamicPolicy").value;const result=await api("/api/dynamic",{...dynProject,events:incidents,policy});if(generation!==dynGeneration)return;replay=result[policy];segments=replay.segments;renderDynamic(Number($("timeline").value));updateLog();success=true;});return success;}
$("dynamic").addEventListener("click",()=>{dynProject=JSON.parse(JSON.stringify(project));incidents=[];replay=null;segments=roadSegments(project.map.roads);$("timeline").max=project.horizon;$("dynamicPolicy").value="Greedy Survival";$("dynamicCdf").replaceChildren();$("dynamicDialog").showModal();renderDynamic(0);updateLog();$("dynamicStatus").textContent="Configure incidents, then Play or compare policies.";});
$("closeDynamic").addEventListener("click",()=>{$("dynamicDialog").close();});
$("dynamicDialog").addEventListener("close",()=>{stopPlayback();++dynGeneration;});
$("dynamicPolicy").addEventListener("change",()=>{stopPlayback();replay=null;renderDynamic(0);updateLog();$("dynamicStatus").textContent="Policy changed. Play to replay.";});
$("playDynamic").addEventListener("click",async()=>{if(tick!==null){stopPlayback();return;}if(!await prepareReplay()||!$("dynamicDialog").open)return;if(Number($("timeline").value)>=dynProject.horizon)renderDynamic(0);$("playDynamic").textContent="Pause";tick=setInterval(()=>{let t=Number($("timeline").value);if(t>=dynProject.horizon){stopPlayback();return;}renderDynamic(t+1);},100);});
$("stepDynamic").addEventListener("click",async()=>{stopPlayback();if(await prepareReplay())renderDynamic(Math.min(dynProject.horizon,Number($("timeline").value)+1));});
$("resetDynamic").addEventListener("click",()=>{stopPlayback();renderDynamic(0);});
$("timeline").addEventListener("input",async()=>{stopPlayback();let t=Number($("timeline").value);if(await prepareReplay())renderDynamic(t);});
$("incidentForm").addEventListener("submit",event=>{event.preventDefault();if(dynBusy)return;stopPlayback();const kind=$("incidentKind").value;const e={kind,time:$("incidentTime").valueAsNumber,id:$("incidentId").valueAsNumber,duration:$("incidentDuration").valueAsNumber,immediate:$("incidentImmediate").valueAsNumber,delayed:$("incidentDelayed").valueAsNumber,injury:$("incidentInjury").valueAsNumber};const max=kind==="close"?segments.length:kind==="discover"?dynProject.ccps.length:dynProject.hospitals.reduce((s,h)=>s+h.ambulances,0);if(e.time<Number($("timeline").value)||e.time>dynProject.horizon||!Number.isInteger(e.id)||e.id<1||e.id>max||(kind==="discover"&&(!Number.isInteger(e.immediate)||!Number.isInteger(e.delayed)||e.immediate<0||e.delayed<0||e.injury<0||e.injury>e.time))||(kind!=="discover"&&e.duration<=0)){ $("dynamicStatus").textContent="Invalid incident: check time, ID and values.";return;}incidents.push(e);replay=null;$("dynamicCdf").replaceChildren();updateLog();$("dynamicStatus").textContent="Incident saved. Play to replay with the updated schedule.";});
$("dynamicMap").addEventListener("click",event=>{if(!segments.length)return;const p=new DOMPoint(event.clientX,event.clientY).matrixTransform($("dynamicMap").getScreenCTM().inverse());let best=Infinity,id=0;segments.forEach(([a,b],i)=>{let dx=b[0]-a[0],dy=b[1]-a[1];let t=Math.max(0,Math.min(1,((p.x-a[0])*dx+(p.y-a[1])*dy)/(dx*dx+dy*dy)));let distance=Math.hypot(p.x-a[0]-t*dx,p.y-a[1]-t*dy);if(distance<best){best=distance;id=i+1;}});$("incidentKind").value="close";$("incidentId").value=id;});
$("dynamicCdfButton").addEventListener("click",()=>dynTask(async generation=>{$("dynamicStatus").textContent="Comparing both policies…";const r=await api("/api/dynamic",{...dynProject,events:incidents,policy:"All"});if(generation!==dynGeneration)return;const rows=Object.entries(r);cdfPlot($("dynamicCdf"),rows.map(([name,row])=>[name,row.probabilities]),"Dynamic survival CDF — not admitted by horizon = 0%");$("dynamicStatus").textContent=rows.map(([name,row])=>`${name}: ${row.final.admitted}/${row.final.total} admitted, ${row.final.score.toFixed(3)} expected survivors${row.final.fallbacks?" (fallbacks "+row.final.fallbacks+")":""}`).join(" | ");}));
