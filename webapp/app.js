import { initializeApp } from "https://www.gstatic.com/firebasejs/9.23.0/firebase-app.js";
import { getAuth, onAuthStateChanged, signInWithEmailAndPassword, signOut } from "https://www.gstatic.com/firebasejs/9.23.0/firebase-auth.js";
import {
  getDatabase, ref, onValue, get, set, push, remove,
  query, orderByChild, limitToLast,
} from "https://www.gstatic.com/firebasejs/9.23.0/firebase-database.js";

const firebaseConfig = {
  apiKey: "AIzaSyBZeekf6sTrLIA5yZAckzd84fMpnTwIUg8",
  authDomain: "swim-effort-21cfa.firebaseapp.com",
  projectId: "swim-effort-21cfa",
  databaseURL: "https://swim-effort-21cfa-default-rtdb.firebaseio.com",
  storageBucket: "swim-effort-21cfa.firebasestorage.app",
  messagingSenderId: "824776292799",
  appId: "1:824776292799:web:11ebe3701bf5802f24c90a",
  measurementId: "G-D9ZQB9Q72L"
};

const app = initializeApp(firebaseConfig);
const auth = getAuth(app);
const db = getDatabase(app);

// The ESP32 stores its data under ITS OWN Firebase UID (the esp32@... account in
// firebase_config.h), which is usually NOT the account you log into the webapp with.
// Set DEVICE_UID to that UID so any logged-in account can view the device.
// Find it in the serial log ("AUTH ... localId=<UID>") or the Firebase console.
// Leave it "" if you log into the webapp AS the device account itself.
const DEVICE_UID = "V0FdyQ5OFPR8ZxEVP8qtd1uoBCq1";

const $ = (id) => document.getElementById(id);

const loginSection = $("login-section");
const dashboardSection = $("dashboard-section");
const loginForm = $("login-form");
const emailInput = $("email");
const passwordInput = $("password");
const loginMessage = $("login-message");
const signoutBtn = $("signout-btn");

const rosterForm = $("roster-form");
const rosterName = $("roster-name");
const rosterList = $("roster-list");
const historySwimmer = $("history-swimmer");
const historyList = $("history-list");

let uid = null;
let rosterCache = {};   // id -> { name }
let activeId = null;
const unsubs = [];      // realtime listener cleanups

// ---------- Helpers ----------
function msToClock(ms) {
  const s = Math.floor((ms || 0) / 1000);
  const h = Math.floor(s / 3600);
  const m = Math.floor((s % 3600) / 60);
  const sec = s % 60;
  const mm = String(m).padStart(2, "0");
  const ss = String(sec).padStart(2, "0");
  return h > 0 ? `${h}:${mm}:${ss}` : `${m}:${ss}`;
}

function paceToStr(secPer100) {
  const v = parseFloat(secPer100);
  if (!v || v <= 0) return "—";
  const m = Math.floor(v / 60);
  const s = Math.round(v % 60);
  return `${m}:${String(s).padStart(2, "0")}/100m`;
}

// WMO weather interpretation codes (Open-Meteo)
function weatherText(code) {
  const map = {
    0: "☀️ Clear", 1: "🌤️ Mostly clear", 2: "⛅ Partly cloudy", 3: "☁️ Overcast",
    45: "🌫️ Fog", 48: "🌫️ Rime fog",
    51: "🌦️ Light drizzle", 53: "🌦️ Drizzle", 55: "🌧️ Heavy drizzle",
    61: "🌧️ Light rain", 63: "🌧️ Rain", 65: "🌧️ Heavy rain",
    71: "🌨️ Light snow", 73: "🌨️ Snow", 75: "🌨️ Heavy snow",
    80: "🌦️ Showers", 81: "🌧️ Showers", 82: "⛈️ Violent showers",
    95: "⛈️ Thunderstorm", 96: "⛈️ Storm + hail", 99: "⛈️ Storm + hail",
  };
  return map[code] || "—";
}

const num = (v) => (v === undefined || v === null ? 0 : parseFloat(v) || 0);

// ---------- Auth ----------
loginForm.addEventListener("submit", async (event) => {
  event.preventDefault();
  loginMessage.textContent = "Entrando...";
  try {
    await signInWithEmailAndPassword(auth, emailInput.value, passwordInput.value);
    loginMessage.textContent = "";
  } catch (e) {
    loginMessage.textContent = "Sign in failed. Check your credentials. detalle: " + e.message;
  }
});

signoutBtn.addEventListener("click", () => signOut(auth));

onAuthStateChanged(auth, (user) => {
  unsubs.forEach((fn) => fn());
  unsubs.length = 0;

  if (user) {
    uid = DEVICE_UID || user.uid; // data path UID (the device), may differ from the login
    loginSection.classList.add("hidden");
    dashboardSection.classList.remove("hidden");
    const override = DEVICE_UID && DEVICE_UID !== user.uid ? " (DEVICE_UID override)" : "";
    $("conn-info").textContent = `Signed in as ${user.email} — showing device data under uid ${uid}${override}.`;
    console.log("[swim] login uid:", user.uid, "| reading device uid:", uid);
    subscribeLive();
    subscribeRosterAndActive();
    refreshHistorySwimmers();
  } else {
    uid = null;
    loginSection.classList.remove("hidden");
    dashboardSection.classList.add("hidden");
  }
});

// ---------- Live session (realtime) ----------
function subscribeLive() {
  const liveRef = ref(db, `users/${uid}/live`);
  const unsub = onValue(
    liveRef,
    (snap) => {
      console.log("[swim] live update:", snap.val());
      renderLive(snap.val());
    },
    (err) => {
      console.error("[swim] live read error:", err);
      const empty = $("live-empty");
      const content = $("live-content");
      empty.classList.remove("hidden");
      content.classList.add("hidden");
      empty.textContent =
        "⚠️ Cannot read live data: " + err.message +
        ". Likely the Realtime Database security rules are denying access, or you are not signed in as the device account.";
    }
  );
  unsubs.push(unsub);
}

function renderLive(d) {
  const empty = $("live-empty");
  const content = $("live-content");
  const stateBadge = $("live-state");

  if (!d) {
    empty.classList.remove("hidden");
    content.classList.add("hidden");
    empty.textContent = "No session data yet. Start a session on the device (or wait for the simulator's first sample).";
    stateBadge.textContent = "idle";
    stateBadge.className = "badge badge-idle";
    return;
  }

  empty.classList.add("hidden");
  content.classList.remove("hidden");

  const st = d.state || "idle";
  stateBadge.textContent = st;
  stateBadge.className = "badge badge-" + (st === "running" ? "run" : st === "paused" ? "pause" : "idle");

  $("live-swimmer").textContent = d.swimmer || "Swimmer";
  $("live-style").textContent = d.style || "—";

  $("live-total").textContent = msToClock(d.totalMs);
  $("live-moving").textContent = msToClock(d.effectiveMs);
  $("live-partial").textContent = msToClock(d.partialMs);

  $("live-strokes").textContent = d.strokes ?? 0;
  $("live-distance").textContent = `${num(d.distanceM).toFixed(1)} m`;
  $("live-power").textContent = `${num(d.powerW).toFixed(1)} W`;
  $("live-pace").textContent = paceToStr(d.paceSecPer100m);
  $("live-rate").textContent = `${d.strokeRate ?? 0} spm`;
  $("live-swolf").textContent = num(d.swolf) > 0 ? num(d.swolf).toFixed(0) : "—";
  $("live-cal").textContent = `${num(d.calories).toFixed(1)} kcal`;
  $("live-force").textContent = `${num(d.peakForceN).toFixed(0)} N`;

  $("live-water").textContent = d.waterTempC !== undefined ? `${num(d.waterTempC).toFixed(1)}°C` : "—";
  $("live-air").textContent = d.airTempC !== undefined ? `${num(d.airTempC).toFixed(1)}°C` : "—";
  $("live-wind").textContent = d.windKph !== undefined ? `${num(d.windKph).toFixed(0)} km/h` : "—";
  $("live-weather").textContent = d.weatherCode !== undefined ? weatherText(d.weatherCode) : "—";
}

// ---------- Roster + active swimmer ----------
function subscribeRosterAndActive() {
  const rosterRef = ref(db, `users/${uid}/roster`);
  unsubs.push(onValue(
    rosterRef,
    (snap) => {
      rosterCache = snap.val() || {};
      renderRoster();
      refreshHistorySwimmers();
    },
    (err) => {
      console.error("[swim] roster read error:", err);
      rosterList.innerHTML = `<li class="muted">⚠️ Cannot read roster: ${err.message}</li>`;
    }
  ));

  const activeRef = ref(db, `users/${uid}/activeSwimmer`);
  unsubs.push(onValue(activeRef, (snap) => {
    activeId = snap.val()?.id || null;
    renderRoster();
  }, (err) => console.error("[swim] activeSwimmer read error:", err)));
}

rosterForm.addEventListener("submit", async (e) => {
  e.preventDefault();
  const name = rosterName.value.trim();
  if (!name) return;
  await push(ref(db, `users/${uid}/roster`), { name, createdAt: Date.now() });
  rosterName.value = "";
});

async function setActive(id, name) {
  await set(ref(db, `users/${uid}/activeSwimmer`), { id, name, updatedAt: Date.now() });
}

async function deleteSwimmer(id) {
  await remove(ref(db, `users/${uid}/roster/${id}`));
  if (activeId === id) await remove(ref(db, `users/${uid}/activeSwimmer`));
}

function renderRoster() {
  rosterList.innerHTML = "";
  const ids = Object.keys(rosterCache);
  if (ids.length === 0) {
    rosterList.innerHTML = `<li class="muted">No swimmers yet. Add one above.</li>`;
    return;
  }
  ids.forEach((id) => {
    const name = rosterCache[id].name || "(unnamed)";
    const isActive = id === activeId;
    const li = document.createElement("li");
    li.className = "roster-item" + (isActive ? " active" : "");
    li.innerHTML = `
      <span class="roster-name">${name}${isActive ? ' <span class="dot">● active</span>' : ""}</span>
      <span class="roster-actions">
        <button class="small ${isActive ? "ghost" : ""}" data-act="set">${isActive ? "Active" : "Set active"}</button>
        <button class="small danger" data-act="del">✕</button>
      </span>`;
    li.querySelector('[data-act="set"]').addEventListener("click", () => setActive(id, name));
    li.querySelector('[data-act="del"]').addEventListener("click", () => deleteSwimmer(id));
    rosterList.appendChild(li);
  });
}

// ---------- History ----------
// The dropdown lists every swimmer that EITHER is in the roster OR has recorded
// sessions under users/{uid}/swimmers (e.g. the simulator's "Sim Swimmer").
async function refreshHistorySwimmers() {
  if (!uid) return;

  const opts = {}; // id -> display name
  Object.keys(rosterCache).forEach((id) => {
    opts[id] = rosterCache[id].name || id;
  });

  try {
    const snap = await get(ref(db, `users/${uid}/swimmers`));
    if (snap.exists()) {
      snap.forEach((child) => {
        const id = child.key;
        if (!opts[id]) {
          // pull a display name from any of this swimmer's sessions
          let name = id;
          child.child("sessions").forEach((s) => {
            const n = s.child("swimmerName").val();
            if (n) name = n;
          });
          opts[id] = name;
        }
      });
    }
  } catch (e) {
    console.error("[swim] swimmers read error:", e);
  }

  const prev = historySwimmer.value;
  const ids = Object.keys(opts);
  historySwimmer.innerHTML = "";

  if (ids.length === 0) {
    historySwimmer.innerHTML = `<option value="">(no swimmers)</option>`;
    historyList.innerHTML = `<p class="muted">No swimmers and no recorded sessions yet.</p>`;
    return;
  }

  ids.forEach((id) => {
    const opt = document.createElement("option");
    opt.value = id;
    opt.textContent = opts[id];
    historySwimmer.appendChild(opt);
  });
  historySwimmer.value = ids.includes(prev) ? prev : ids[0];
  loadHistory(historySwimmer.value);
}

historySwimmer.addEventListener("change", () => loadHistory(historySwimmer.value));

async function loadHistory(swimmerId) {
  historyList.innerHTML = `<p class="muted">Loading…</p>`;
  $("hist-sessions").textContent = "0";
  $("hist-distance").textContent = "0 m";
  $("hist-power").textContent = "0 W";
  if (!swimmerId) { historyList.innerHTML = ""; return; }

  let snap;
  try {
    const q = query(ref(db, `users/${uid}/swimmers/${swimmerId}/sessions`), orderByChild("endedAt"), limitToLast(50));
    snap = await get(q);
  } catch (e) {
    console.error("[swim] history read error:", e);
    historyList.innerHTML = `<p class="muted">⚠️ Cannot read history: ${e.message}. Check the database rules / that you are signed in as the device account.</p>`;
    return;
  }
  if (!snap.exists()) {
    historyList.innerHTML = `<p class="muted">No sessions recorded yet for this swimmer.</p>`;
    return;
  }

  const sessions = [];
  snap.forEach((c) => sessions.push(c.val()));
  sessions.reverse(); // newest first

  let sumDist = 0, sumPower = 0;
  historyList.innerHTML = "";

  sessions.forEach((s) => {
    const t = s.totals || {};
    sumDist += num(t.distanceM);
    sumPower += num(t.avgPowerW);

    const when = s.endedAt ? new Date(s.endedAt).toLocaleString() : "—";
    const splits = s.styleSplits || {};
    const splitRows = Object.keys(splits).map((style) => {
      const sp = splits[style];
      return `<tr><td>${style}</td><td>${msToClock(sp.ms)}</td><td>${num(sp.distanceM).toFixed(1)} m</td><td>${sp.strokes || 0}</td></tr>`;
    }).join("");

    const cond = s.conditions || {};
    const condStr = [
      cond.waterTempC !== undefined ? `🌡️ ${num(cond.waterTempC).toFixed(1)}°C water` : "",
      cond.airTempC !== undefined ? `🌤️ ${num(cond.airTempC).toFixed(1)}°C air` : "",
      cond.weatherCode !== undefined ? weatherText(cond.weatherCode) : "",
    ].filter(Boolean).join(" · ");

    const el = document.createElement("details");
    el.className = "session";
    el.innerHTML = `
      <summary>
        <span>${when}</span>
        <span class="sum-metrics">${num(t.distanceM).toFixed(0)} m · ${msToClock(t.totalMs)} · ${num(t.calories).toFixed(0)} kcal</span>
      </summary>
      <div class="session-body">
        <div class="kv">
          <span>Moving time <b>${msToClock(t.effectiveMs)}</b></span>
          <span>Strokes <b>${t.strokes || 0}</b></span>
          <span>Avg power <b>${num(t.avgPowerW).toFixed(1)} W</b></span>
          <span>Peak force <b>${num(t.peakForceN).toFixed(0)} N</b></span>
        </div>
        ${condStr ? `<p class="cond-line">${condStr}</p>` : ""}
        ${splitRows ? `<table class="splits"><thead><tr><th>Style</th><th>Time</th><th>Dist</th><th>Strokes</th></tr></thead><tbody>${splitRows}</tbody></table>` : ""}
      </div>`;
    historyList.appendChild(el);
  });

  $("hist-sessions").textContent = String(sessions.length);
  $("hist-distance").textContent = `${sumDist.toFixed(0)} m`;
  $("hist-power").textContent = sessions.length ? `${(sumPower / sessions.length).toFixed(1)} W` : "0 W";
}
