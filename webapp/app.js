import { initializeApp } from "https://www.gstatic.com/firebasejs/9.23.0/firebase-app.js";
import { getAuth, onAuthStateChanged, signInWithEmailAndPassword, signOut } from "https://www.gstatic.com/firebasejs/9.23.0/firebase-auth.js";
import { getFirestore, collection, query, orderBy, limit, getDocs } from "https://www.gstatic.com/firebasejs/9.23.0/firebase-firestore.js";

const firebaseConfig = {
  apiKey: "YOUR_FIREBASE_API_KEY",
  authDomain: "YOUR_FIREBASE_PROJECT_ID.firebaseapp.com",
  projectId: "YOUR_FIREBASE_PROJECT_ID",
  storageBucket: "YOUR_FIREBASE_PROJECT_ID.appspot.com",
  messagingSenderId: "YOUR_MESSAGING_SENDER_ID",
  appId: "YOUR_APP_ID"
};

const app = initializeApp(firebaseConfig);
const auth = getAuth(app);
const db = getFirestore(app);

const loginSection = document.getElementById("login-section");
const dashboardSection = document.getElementById("dashboard-section");
const loginForm = document.getElementById("login-form");
const emailInput = document.getElementById("email");
const passwordInput = document.getElementById("password");
const loginMessage = document.getElementById("login-message");
const signoutBtn = document.getElementById("signout-btn");
const totalSessions = document.getElementById("total-sessions");
const totalDistance = document.getElementById("total-distance");
const avgPower = document.getElementById("avg-power");
const sessionTable = document.getElementById("session-table");

loginForm.addEventListener("submit", async (event) => {
  event.preventDefault();
  loginMessage.textContent = "Signing in...";
  try {
    await signInWithEmailAndPassword(auth, emailInput.value, passwordInput.value);
    loginMessage.textContent = "";
  } catch (error) {
    loginMessage.textContent = "Sign in failed. Check your credentials.";
  }
});

signoutBtn.addEventListener("click", async () => {
  await signOut(auth);
});

onAuthStateChanged(auth, async (user) => {
  if (user) {
    loginSection.classList.add("hidden");
    dashboardSection.classList.remove("hidden");
    await loadSessions(user.uid);
  } else {
    loginSection.classList.remove("hidden");
    dashboardSection.classList.add("hidden");
  }
});

async function loadSessions(uid) {
  sessionTable.innerHTML = "";
  totalSessions.textContent = "0";
  totalDistance.textContent = "0 m";
  avgPower.textContent = "0 W";

  const sessionsRef = collection(db, "users", uid, "sessions");
  const sessionsQuery = query(sessionsRef, orderBy("timestamp", "desc"), limit(50));
  const snapshot = await getDocs(sessionsQuery);

  let sumDistance = 0;
  let sumPower = 0;
  let count = 0;

  snapshot.forEach((doc) => {
    const data = doc.data();
    const time = data.timestamp?.toDate?.() || new Date();
    const dateString = time.toLocaleString();
    const distance = data.distance || 0;
    const power = data.power || 0;
    const strokes = data.strokeCount || 0;
    const restMs = data.restMs || 0;
    const style = data.swimStyle || "-";

    sumDistance += distance;
    sumPower += power;
    count++;

    const row = document.createElement("tr");
    row.innerHTML = `
      <td>${dateString}</td>
      <td>${style}</td>
      <td>${distance.toFixed(2)} m</td>
      <td>${power.toFixed(1)} W</td>
      <td>${strokes}</td>
      <td>${Math.round(restMs / 1000)} s</td>
    `;
    sessionTable.appendChild(row);
  });

  totalSessions.textContent = String(count);
  totalDistance.textContent = `${sumDistance.toFixed(2)} m`;
  avgPower.textContent = count ? `${(sumPower / count).toFixed(1)} W` : `0 W`;
}
