/**
 * IoT Pesticide Detection - Interactive Client Application
 * Handles:
 * - Real-time polling & WebSocket/SSE-like updates
 * - Animated SVG circular and semi-circular gauges
 * - Multi-view tab navigation (Live Monitor, History, Settings, About)
 * - Chart.js historical trend lines
 * - Browser audio synthesis buzzer on UNSAFE
 * - Browser push notifications
 * - Image inspection toggle (Original vs Heatmap) & modal zoom
 * - Manual inspection upload & ESP32 simulator trigger
 * - PWA Service Worker registration
 */

// Application State
const state = {
  activeTab: "monitor",
  currentRecord: null,
  historyData: [],
  config: null,
  historyChart: null,
  activeImageView: "raw", // "raw", "heatmap", "webcam", or "esp32"
  esp32Streaming: false,
  esp32Ip: "",
  esp32Port: 81,
  esp8266Ip: "",
  esp8266Port: 80,
  autoScreenTimer: null,
  hardwareScanning: false,
  lastAlertId: null
};

// DOM Content Loaded Initializer
document.addEventListener("DOMContentLoaded", () => {
  initPWA();
  initNavigation();
  initGaugeElements();
  loadLatestScan();
  loadHardwareConfig();
  loadSettings();
  setupEventListeners();

  // Auto-refresh monitor, hardware config, and ESP8266 live sensor readout every 2s
  setInterval(() => {
    loadLatestScan();
    loadHardwareConfig();
    pollEsp8266Sensors();
  }, 2000);
});

// -----------------------------------------------------------------------------
// 1. Navigation & View Controller
// -----------------------------------------------------------------------------
function initNavigation() {
  const tabs = document.querySelectorAll(".nav-tab-btn");
  tabs.forEach(btn => {
    btn.addEventListener("click", () => {
      const target = btn.dataset.tab;
      switchTab(target);
    });
  });
}

function switchTab(tabId) {
  state.activeTab = tabId;
  document.querySelectorAll(".nav-tab-btn").forEach(btn => {
    btn.classList.toggle("active", btn.dataset.tab === tabId);
  });
  document.querySelectorAll(".tab-view").forEach(view => {
    view.classList.toggle("active", view.id === `view-${tabId}`);
  });

  if (tabId === "history") {
    loadHistory();
  } else if (tabId === "settings") {
    loadSettings();
  }
}

// -----------------------------------------------------------------------------
// 2. Audio Alert Synthesizer (Web Audio API)
// -----------------------------------------------------------------------------
function playAlertTone(type = "unsafe") {
  try {
    const ctx = new (window.AudioContext || window.webkitAudioContext)();
    const osc = ctx.createOscillator();
    const gain = ctx.createGain();

    osc.connect(gain);
    gain.connect(ctx.destination);

    if (type === "unsafe") {
      // Rapid warning high-frequency pulse
      osc.type = "sawtooth";
      osc.frequency.setValueAtTime(880, ctx.currentTime);
      osc.frequency.setValueAtTime(440, ctx.currentTime + 0.15);
      osc.frequency.setValueAtTime(880, ctx.currentTime + 0.3);
      gain.gain.setValueAtTime(0.3, ctx.currentTime);
      gain.gain.exponentialRampToValueAtTime(0.01, ctx.currentTime + 0.6);
      osc.start();
      osc.stop(ctx.currentTime + 0.6);
    } else {
      // Gentle safe chime
      osc.type = "sine";
      osc.frequency.setValueAtTime(523.25, ctx.currentTime);
      osc.frequency.setValueAtTime(659.25, ctx.currentTime + 0.12);
      gain.gain.setValueAtTime(0.15, ctx.currentTime);
      gain.gain.exponentialRampToValueAtTime(0.01, ctx.currentTime + 0.4);
      osc.start();
      osc.stop(ctx.currentTime + 0.4);
    }
  } catch (e) {
    console.warn("Audio Context playback prevented by browser policy", e);
  }
}

// -----------------------------------------------------------------------------
// 3. Browser Push Notifications
// -----------------------------------------------------------------------------
function requestNotificationPermission() {
  if ("Notification" in window && Notification.permission === "default") {
    Notification.requestPermission();
  }
}

function triggerBrowserNotification(title, body) {
  if ("Notification" in window && Notification.permission === "granted") {
    new Notification(title, {
      body: body,
      icon: "/static/icons/icon-192.png"
    });
  }
}

// -----------------------------------------------------------------------------
// 4. Live Monitor & Gauge Rendering
// -----------------------------------------------------------------------------
function initGaugeElements() {
  // Initial zero state
  updateVerdictDial(0, "SAFE");
  updateSemiGauge("mq2", 0, 500);
  updateSemiGauge("mq135", 0, 300);
}

async function loadLatestScan() {
  try {
    const res = await fetch("/api/latest");
    if (!res.ok) return;
    const data = await res.json();
    if (!data || !data.id) return;

    // Only update if new record arrived
    if (!state.currentRecord || state.currentRecord.id !== data.id) {
      const isInitial = state.currentRecord === null;
      state.currentRecord = data;
      renderMonitorData(data);

      if (!isInitial && state.webcamStream) {
        showToast("New ESP32-CAM snapshot received — click 'Inspected Photo' to view.", "info");
      }

      if (!isInitial && data.status === "UNSAFE") {
        playAlertTone("unsafe");
        triggerBrowserNotification(
          "⚠️ High Pesticide Risk Detected!",
          `${data.produce_type}: Risk score ${data.risk_score}%. Immediate washing or peeling required.`
        );
        showToast(`Alert: Heavy residue detected in ${data.produce_type}!`, "danger");
      }
    }
  } catch (err) {
    console.error("Error loading latest scan:", err);
  }
}

function renderMonitorData(record) {
  // Update Header / Produce Tag
  document.getElementById("disp-produce").textContent = record.produce_type || "Produce";
  const dateStr = record.timestamp ? new Date(record.timestamp).toLocaleTimeString() : "--:--:--";
  document.getElementById("disp-time").textContent = dateStr;

  // Update Verdict Hero Card
  const heroCard = document.getElementById("verdict-card");
  heroCard.className = `glass-panel verdict-hero-card status-${(record.status || "safe").toLowerCase()}`;

  // Update Verdict Dial
  const risk = parseFloat(record.risk_score || 0);
  updateVerdictDial(risk, record.status);

  // Verdict Badge
  const badge = document.getElementById("disp-badge");
  badge.textContent = record.status || "UNKNOWN";
  badge.className = `verdict-badge badge-${(record.status || "safe").toLowerCase()}`;

  // Action Recommendation
  document.getElementById("disp-action").textContent = record.action_recommendation || "System initialized. Ready to inspect.";

  // Confidence & Probabilities
  const confElem = document.getElementById("disp-conf");
  if (confElem) {
    confElem.textContent = `${record.confidence || 0}%`;
  }
  
  // If record has probabilities from analyze API
  if (record.probabilities) {
    document.getElementById("prob-safe-val").textContent = `${record.probabilities.SAFE || 0}%`;
    document.getElementById("prob-safe-bar").style.width = `${record.probabilities.SAFE || 0}%`;

    document.getElementById("prob-mod-val").textContent = `${record.probabilities.MODERATE || 0}%`;
    document.getElementById("prob-mod-bar").style.width = `${record.probabilities.MODERATE || 0}%`;

    document.getElementById("prob-unsafe-val").textContent = `${record.probabilities.UNSAFE || 0}%`;
    document.getElementById("prob-unsafe-bar").style.width = `${record.probabilities.UNSAFE || 0}%`;
  }

  // Update Gas Sensor Semi-Gauges
  const mq2Ppm = parseFloat(record.ppm_mq2 || 0);
  const mq135Ppm = parseFloat(record.ppm_mq135 || 0);
  updateSemiGauge("mq2", mq2Ppm, 400);
  updateSemiGauge("mq135", mq135Ppm, 250);

  // Sensor sub-metrics
  document.getElementById("mq2-volt").textContent = `${parseFloat(record.v_mq2 || 0).toFixed(2)}V`;
  document.getElementById("mq2-ratio").textContent = parseFloat(record.ratio_mq2 || 0).toFixed(2);
  document.getElementById("mq135-volt").textContent = `${parseFloat(record.v_mq135 || 0).toFixed(2)}V`;
  document.getElementById("mq135-ratio").textContent = parseFloat(record.ratio_mq135 || 0).toFixed(2);

  // Visual Metrics
  document.getElementById("disp-residue-ratio").textContent = `${parseFloat(record.total_residue_ratio || 0).toFixed(1)}%`;
  document.getElementById("disp-powder-ratio").textContent = `${parseFloat(record.powder_ratio || 0).toFixed(1)}%`;
  document.getElementById("disp-cleanliness").textContent = `${parseFloat(record.surface_cleanliness || 100).toFixed(0)}%`;

  // Update Image Previews
  updateInspectionImage(record);
}

function updateVerdictDial(riskPercent, status) {
  const dialBar = document.getElementById("verdict-dial-bar");
  const scoreNum = document.getElementById("verdict-score-num");
  scoreNum.textContent = Math.round(riskPercent);

  // Circumference = 2 * PI * r = 2 * PI * 70 = 439.8
  const circumference = 440;
  const offset = circumference - (Math.min(100, Math.max(0, riskPercent)) / 100) * circumference;
  dialBar.style.strokeDashoffset = offset;

  if (status === "SAFE") {
    dialBar.style.stroke = "var(--accent-safe)";
  } else if (status === "MODERATE") {
    dialBar.style.stroke = "var(--accent-mod)";
  } else {
    dialBar.style.stroke = "var(--accent-unsafe)";
  }
}

function updateSemiGauge(sensorId, value, maxPpm) {
  const bar = document.getElementById(`${sensorId}-bar`);
  const numElem = document.getElementById(`${sensorId}-val`);
  numElem.textContent = Math.round(value);

  // Semi-circle circumference = PI * r = PI * 58 = ~182.2 (track total 220)
  const maxArc = 220;
  const ratio = Math.min(1.0, value / maxPpm);
  const offset = maxArc - (ratio * maxArc);
  bar.style.strokeDashoffset = offset;

  if (value > (maxPpm * 0.65)) {
    bar.style.stroke = "var(--accent-unsafe)";
  } else if (value > (maxPpm * 0.35)) {
    bar.style.stroke = "var(--accent-mod)";
  } else {
    bar.style.stroke = "var(--accent-safe)";
  }
}

function updateInspectionImage(record) {
  const previewImg = document.getElementById("preview-img");
  const cacheBust = record.id ? `?v=${record.id}` : "";
  const rawUrl = record.image_url ? `${record.image_url}${cacheBust}` : "/static/icons/icon-512.png";
  const heatmapUrl = record.heatmap_url ? `${record.heatmap_url}${cacheBust}` : rawUrl;

  if (state.activeImageView === "heatmap" && record.heatmap_url) {
    previewImg.src = heatmapUrl;
  } else {
    previewImg.src = rawUrl;
  }
}

// -----------------------------------------------------------------------------
// 5. History & Chart.js Visualizer
// -----------------------------------------------------------------------------
async function loadHistory() {
  const produce = document.getElementById("filter-produce").value;
  const status = document.getElementById("filter-status").value;

  try {
    const res = await fetch(`/api/history?limit=30&produce=${encodeURIComponent(produce)}&status=${encodeURIComponent(status)}`);
    const data = await res.json();
    state.historyData = data.items || [];
    renderHistoryTable(state.historyData);
    renderHistoryChart(state.historyData);
  } catch (err) {
    console.error("Error loading history:", err);
  }
}

function renderHistoryTable(items) {
  const tbody = document.getElementById("history-tbody");
  tbody.innerHTML = "";

  if (items.length === 0) {
    tbody.innerHTML = `<tr><td colspan="7" style="text-align: center; color: var(--text-dim); padding: 2rem;">No screening records matching filter criteria.</td></tr>`;
    return;
  }

  items.forEach(item => {
    const tr = document.createElement("tr");
    const statusCls = (item.status || "safe").toLowerCase();
    const dateStr = item.timestamp ? new Date(item.timestamp).toLocaleString() : "N/A";
    const imgUrl = item.heatmap_url || item.image_url || "/static/icons/icon-192.png";

    tr.innerHTML = `
      <td>
        <img src="${imgUrl}" alt="${item.produce_type}" class="thumb-preview" onclick="openModal('${imgUrl}')" title="Click to inspect">
      </td>
      <td><strong>${item.produce_type}</strong></td>
      <td><span class="mini-badge ${statusCls}">${item.status}</span></td>
      <td><strong>${item.risk_score}%</strong></td>
      <td><span style="font-family: var(--font-mono);">${item.ppm_mq2} / ${item.ppm_mq135} ppm</span></td>
      <td>${item.total_residue_ratio || 0}%</td>
      <td style="font-size: 0.78rem; color: var(--text-dim);">${dateStr}</td>
    `;
    tbody.appendChild(tr);
  });
}

function renderHistoryChart(items) {
  const ctx = document.getElementById("history-chart").getContext("2d");
  const reversed = [...items].reverse();

  const labels = reversed.map(i => i.timestamp ? new Date(i.timestamp).toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' }) : "");
  const mq2Data = reversed.map(i => i.ppm_mq2 || 0);
  const mq135Data = reversed.map(i => i.ppm_mq135 || 0);
  const riskData = reversed.map(i => i.risk_score || 0);

  if (state.historyChart) {
    state.historyChart.destroy();
  }

  state.historyChart = new Chart(ctx, {
    type: "line",
    data: {
      labels: labels,
      datasets: [
        {
          label: "MQ-2 Solvent PPM",
          data: mq2Data,
          borderColor: "#06b6d4",
          backgroundColor: "rgba(6, 182, 212, 0.1)",
          tension: 0.35,
          borderWidth: 2,
          pointRadius: 3
        },
        {
          label: "MQ-135 Agrochemical PPM",
          data: mq135Data,
          borderColor: "#8b5cf6",
          backgroundColor: "rgba(139, 92, 246, 0.1)",
          tension: 0.35,
          borderWidth: 2,
          pointRadius: 3
        },
        {
          label: "Risk Score %",
          data: riskData,
          borderColor: "#ef4444",
          borderDash: [5, 5],
          tension: 0.35,
          borderWidth: 2,
          pointRadius: 2
        }
      ]
    },
    options: {
      responsive: true,
      maintainAspectRatio: false,
      plugins: {
        legend: {
          labels: { color: "#94a3b8", font: { family: "Inter", size: 11 } }
        }
      },
      scales: {
        x: {
          ticks: { color: "#64748b", font: { size: 10 } },
          grid: { color: "rgba(255, 255, 255, 0.04)" }
        },
        y: {
          ticks: { color: "#64748b", font: { size: 10 } },
          grid: { color: "rgba(255, 255, 255, 0.04)" }
        }
      }
    }
  });
}

function exportHistoryCSV() {
  if (!state.historyData || state.historyData.length === 0) {
    showToast("No records available to export", "warning");
    return;
  }

  const headers = ["ID", "Timestamp", "Produce", "Status", "Risk_Score", "Confidence", "MQ2_PPM", "MQ135_PPM", "Residue_Ratio", "Recommendation"];
  const rows = state.historyData.map(i => [
    i.id,
    `"${i.timestamp}"`,
    `"${i.produce_type}"`,
    i.status,
    i.risk_score,
    i.confidence,
    i.ppm_mq2,
    i.ppm_mq135,
    i.total_residue_ratio,
    `"${(i.action_recommendation || "").replace(/"/g, '""')}"`
  ]);

  const csvContent = "data:text/csv;charset=utf-8," + [headers.join(","), ...rows.map(e => e.join(","))].join("\n");
  const encodedUri = encodeURI(csvContent);
  const link = document.createElement("a");
  link.setAttribute("href", encodedUri);
  link.setAttribute("download", `pesticide_scans_${Date.now()}.csv`);
  document.body.appendChild(link);
  link.click();
  document.body.removeChild(link);
  showToast("CSV export generated successfully", "success");
}

// -----------------------------------------------------------------------------
// 6. Settings & Sensor Calibration
// -----------------------------------------------------------------------------
async function loadSettings() {
  try {
    const res = await fetch("/api/settings");
    const cfg = await res.json();
    state.config = cfg;

    // Populate sliders and inputs
    document.getElementById("slider-safe-risk").value = cfg.thresholds.safe_max_risk;
    document.getElementById("val-safe-risk").textContent = `${cfg.thresholds.safe_max_risk}%`;

    document.getElementById("slider-mod-risk").value = cfg.thresholds.moderate_max_risk;
    document.getElementById("val-mod-risk").textContent = `${cfg.thresholds.moderate_max_risk}%`;

    document.getElementById("slider-sensor-weight").value = cfg.ml.weight_sensor;
    document.getElementById("val-sensor-weight").textContent = `${Math.round(cfg.ml.weight_sensor * 100)}%`;

    // Baseline R0 values
    document.getElementById("mq2-r0-val").textContent = `${cfg.sensors.mq2_default_r0} kΩ`;
    document.getElementById("mq135-r0-val").textContent = `${cfg.sensors.mq135_default_r0} kΩ`;

    // Telegram inputs
    const tg = cfg.alerts.telegram || {};
    document.getElementById("tg-enabled").checked = !!tg.enabled;
    document.getElementById("tg-token").value = tg.bot_token || "";
    document.getElementById("tg-chatid").value = tg.chat_id || "";
  } catch (err) {
    console.error("Error loading settings:", err);
  }
}

async function saveSettings() {
  const safeRisk = parseFloat(document.getElementById("slider-safe-risk").value);
  const modRisk = parseFloat(document.getElementById("slider-mod-risk").value);
  const sensorWeight = parseFloat(document.getElementById("slider-sensor-weight").value);
  const tgEnabled = document.getElementById("tg-enabled").checked;
  const tgToken = document.getElementById("tg-token").value.trim();
  const tgChatId = document.getElementById("tg-chatid").value.trim();

  const payload = {
    safe_max_risk: safeRisk,
    moderate_max_risk: modRisk,
    weight_sensor: sensorWeight,
    telegram: {
      enabled: tgEnabled,
      bot_token: tgToken,
      chat_id: tgChatId
    }
  };

  try {
    const res = await fetch("/api/settings", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(payload)
    });
    if (res.ok) {
      showToast("Configuration saved successfully", "success");
    } else {
      showToast("Failed to save configuration", "danger");
    }
  } catch (e) {
    showToast("Error updating settings", "danger");
  }
}

async function calibrateSensors() {
  const btn = document.getElementById("btn-calibrate");
  btn.disabled = true;
  btn.innerHTML = `<span class="pulse-dot"></span> Calibrating in clean air...`;

  try {
    const res = await fetch("/api/calibrate", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ mq2_raw: 1.15, mq135_raw: 1.85 })
    });
    const data = await res.json();
    if (res.ok) {
      document.getElementById("mq2-r0-val").textContent = `${data.mq2_r0} kΩ`;
      document.getElementById("mq135-r0-val").textContent = `${data.mq135_r0} kΩ`;
      showToast("Sensors calibrated to clean-air baseline!", "success");
    } else {
      showToast(`Calibration error: ${data.error}`, "danger");
    }
  } catch (err) {
    showToast("Calibration request failed", "danger");
  } finally {
    btn.disabled = false;
    btn.innerHTML = `Start Clean-Air Calibration`;
  }
}

async function testTelegramAlert() {
  try {
    const res = await fetch("/api/test-telegram", { method: "POST" });
    const data = await res.json();
    if (data.success) {
      showToast("Test notification sent to Telegram!", "success");
    } else {
      showToast(`Telegram test failed: ${data.message}`, "warning");
    }
  } catch (err) {
    showToast("Failed to trigger Telegram alert", "danger");
  }
}

// -----------------------------------------------------------------------------
// 7. Manual Simulator & Test Scan Trigger
// -----------------------------------------------------------------------------
async function triggerSimulatedScan() {
  const produceSelect = document.getElementById("sel-produce");
  const produce = produceSelect.value;
  const sampleType = document.getElementById("sel-sample-type").value;
  const scanBtn = document.getElementById("btn-run-scan");

  scanBtn.disabled = true;
  scanBtn.innerHTML = `<span class="pulse-dot"></span> Analyzing Sample...`;

  // Simulate realistic voltages based on selection
  let mq2_v = 0.85, mq135_v = 1.95;
  if (sampleType === "MODERATE") {
    mq2_v = 1.15;
    mq135_v = 2.25;
  } else if (sampleType === "UNSAFE") {
    mq2_v = 1.55;
    mq135_v = 2.55;
  }

  // Check if manual image file chosen
  const fileInput = document.getElementById("manual-image-input");
  const formData = new FormData();
  formData.append("mq2_raw", mq2_v);
  formData.append("mq135_raw", mq135_v);
  formData.append("produce_type", produce);

  if (fileInput.files.length > 0) {
    formData.append("image", fileInput.files[0]);
  }

  try {
    const res = await fetch("/api/analyze", {
      method: "POST",
      body: formData
    });
    const result = await res.json();
    if (res.ok) {
      state.currentRecord = result;
      renderMonitorData(result);
      showToast(`Analysis complete: ${result.status} (${result.risk_score}%)`, result.status === "SAFE" ? "success" : (result.status === "MODERATE" ? "warning" : "danger"));
      if (result.status === "UNSAFE") {
        playAlertTone("unsafe");
      }
    } else {
      showToast(`Error: ${result.message || "Analysis failed"}`, "danger");
    }
  } catch (err) {
    showToast("Scan trigger failed", "danger");
  } finally {
    scanBtn.disabled = false;
    scanBtn.innerHTML = `Analyze via Upload / Simulation`;
  }
}

// -----------------------------------------------------------------------------
// 8. ESP32-CAM Live Stream & Laptop Webcam Controllers
// -----------------------------------------------------------------------------
function setActiveViewToggle(activeId) {
  ["btn-view-esp32", "btn-view-webcam", "btn-view-raw", "btn-view-heatmap"].forEach(id => {
    const el = document.getElementById(id);
    if (el) el.classList.toggle("active", id === activeId);
  });
}

function parseEsp32Endpoint(rawIp, rawPort) {
  let clean = (rawIp || "").trim();
  let port = parseInt(rawPort, 10) || 81;

  if (clean.startsWith("http://")) clean = clean.slice(7);
  if (clean.startsWith("https://")) clean = clean.slice(8);
  const slashIdx = clean.indexOf("/");
  if (slashIdx !== -1) clean = clean.slice(0, slashIdx);

  const colonIdx = clean.indexOf(":");
  if (colonIdx !== -1) {
    const parsedPort = parseInt(clean.slice(colonIdx + 1), 10);
    if (parsedPort >= 1 && parsedPort <= 65535) port = parsedPort;
    clean = clean.slice(0, colonIdx);
  }
  return { ip: clean, port };
}

function updateEsp32LinkUI(ip, port) {
  const link = document.getElementById("esp32-direct-link");
  if (!link) return;
  if (ip) {
    const url = `http://${ip}:${port}/stream`;
    link.href = url;
    link.textContent = `${ip}:${port}/stream ↗`;
    link.style.display = "inline-block";
  } else {
    link.style.display = "none";
  }
}

async function loadHardwareConfig() {
  try {
    const res = await fetch("/api/hardware/config");
    if (!res.ok) return;
    const data = await res.json();

    const esp32 = data.esp32_cam || {};
    const esp8266 = data.esp8266 || {};

    const ip32Input = document.getElementById("esp32-ip-input");
    const port32Input = document.getElementById("esp32-port-input");
    const ip8266Input = document.getElementById("esp8266-ip-input");
    const port8266Input = document.getElementById("esp8266-port-input");

    if (ip32Input && port32Input) {
      const serverIp32 = (esp32.ip || "").trim();
      const serverPort32 = esp32.stream_port || 81;
      const resolved32 = serverIp32 || localStorage.getItem("esp32_cam_ip") || "";
      if (resolved32 && document.activeElement !== ip32Input && !ip32Input.value.trim()) {
        ip32Input.value = resolved32;
      } else if (serverIp32 && document.activeElement !== ip32Input && serverIp32 !== state.esp32Ip) {
        ip32Input.value = serverIp32;
      }
      if (document.activeElement !== port32Input && serverPort32) {
        port32Input.value = serverPort32;
      }
      if (resolved32) {
        state.esp32Ip = resolved32;
        state.esp32Port = serverPort32;
        updateEsp32LinkUI(resolved32, serverPort32);
      }
    }

    if (ip8266Input && port8266Input) {
      const serverIp8266 = (esp8266.ip || "").trim();
      const serverPort8266 = esp8266.port || 80;
      const resolved8266 = serverIp8266 || localStorage.getItem("esp8266_ip") || "";
      if (resolved8266 && document.activeElement !== ip8266Input && !ip8266Input.value.trim()) {
        ip8266Input.value = resolved8266;
      } else if (serverIp8266 && document.activeElement !== ip8266Input && serverIp8266 !== state.esp8266Ip) {
        ip8266Input.value = serverIp8266;
      }
      if (document.activeElement !== port8266Input && serverPort8266) {
        port8266Input.value = serverPort8266;
      }
      if (resolved8266) {
        state.esp8266Ip = resolved8266;
        state.esp8266Port = serverPort8266;
      }
    }
  } catch (err) {
    console.error("Error fetching hardware config:", err);
  }
}

async function saveHardwareIps(silent = false) {
  const ip32Input = document.getElementById("esp32-ip-input");
  const port32Input = document.getElementById("esp32-port-input");
  const ip8266Input = document.getElementById("esp8266-ip-input");
  const port8266Input = document.getElementById("esp8266-port-input");

  const parsed32 = parseEsp32Endpoint(ip32Input ? ip32Input.value : "", port32Input ? port32Input.value : 81);
  const parsed8266 = parseEsp32Endpoint(ip8266Input ? ip8266Input.value : "", port8266Input ? port8266Input.value : 80);

  if (ip32Input) ip32Input.value = parsed32.ip;
  if (port32Input) port32Input.value = parsed32.port;
  if (ip8266Input) ip8266Input.value = parsed8266.ip;
  if (port8266Input) port8266Input.value = parsed8266.port;

  state.esp32Ip = parsed32.ip;
  state.esp32Port = parsed32.port;
  state.esp8266Ip = parsed8266.ip;
  state.esp8266Port = parsed8266.port;

  if (parsed32.ip) localStorage.setItem("esp32_cam_ip", parsed32.ip);
  if (parsed8266.ip) localStorage.setItem("esp8266_ip", parsed8266.ip);
  updateEsp32LinkUI(parsed32.ip, parsed32.port);

  try {
    const res = await fetch("/api/hardware/config", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        esp32_ip: parsed32.ip,
        esp32_port: parsed32.port,
        esp8266_ip: parsed8266.ip,
        esp8266_port: parsed8266.port
      })
    });
    if (res.ok && !silent) {
      showToast("Hardware IP addresses saved.", "success");
      pollEsp8266Sensors();
    }
  } catch (err) {
    if (!silent) showToast("Failed to save hardware IPs", "danger");
  }
}

async function pollEsp8266Sensors() {
  const ip = (document.getElementById("esp8266-ip-input")?.value || state.esp8266Ip || "").trim();
  const port = parseInt(document.getElementById("esp8266-port-input")?.value || state.esp8266Port || 80, 10);
  const dot = document.getElementById("esp8266-status-dot");
  const chip = document.getElementById("esp8266-live-mv");

  if (!ip) {
    if (dot) dot.className = "esp32-status-dot";
    if (chip) chip.textContent = "MQ2: -- | MQ135: --";
    return;
  }

  try {
    const res = await fetch(`/api/esp8266/sensors?ip=${encodeURIComponent(ip)}&port=${encodeURIComponent(port)}`);
    if (!res.ok) {
      if (dot) dot.className = "esp32-status-dot error";
      return;
    }
    const data = await res.json();
    if (dot) dot.className = "esp32-status-dot online";
    if (chip) {
      const mq2Text = data.mq2_digital
        ? `${data.mq2_alert ? "GAS" : "OK"}(${data.mq2_digital})`
        : `${Math.round(data.mq2_mv || 0)}mV`;
      chip.textContent = `MQ135: ${Math.round(data.mq135_mv || 0)}mV | MQ2: ${mq2Text}`;
    }
    if (data.button_triggered && !state.hardwareScanning) {
      triggerHardwareScan();
    }
  } catch (err) {
    if (dot) dot.className = "esp32-status-dot error";
  }
}

async function triggerHardwareScan() {
  if (state.hardwareScanning) return;
  const scanBtn = document.getElementById("btn-hardware-scan");
  const produce = document.getElementById("sel-produce").value;

  await saveHardwareIps(true);

  if (!state.esp32Ip) {
    showToast("Enter your ESP32-CAM IP address first.", "warning");
    document.getElementById("esp32-ip-input")?.focus();
    return;
  }

  state.hardwareScanning = true;
  if (scanBtn) {
    scanBtn.disabled = true;
    scanBtn.innerHTML = `<span class="pulse-dot"></span> Screening ESP32 + ESP8266...`;
  }

  try {
    const res = await fetch("/api/hardware/scan", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        produce_type: produce,
        esp32_ip: state.esp32Ip,
        esp32_port: state.esp32Port,
        esp8266_ip: state.esp8266Ip,
        esp8266_port: state.esp8266Port
      })
    });
    const result = await res.json();
    if (res.ok) {
      state.currentRecord = result;
      renderMonitorData(result);
      showToast(`Hardware scan: ${result.status} (${result.risk_score}%)`,
        result.status === "SAFE" ? "success" : (result.status === "MODERATE" ? "warning" : "danger"));
      if (result.status === "UNSAFE") {
        playAlertTone("unsafe");
      }
    } else {
      showToast(result.message || "Hardware scan failed", "danger");
    }
  } catch (err) {
    showToast("Hardware scan request failed", "danger");
  } finally {
    state.hardwareScanning = false;
    if (scanBtn) {
      scanBtn.disabled = false;
      scanBtn.innerHTML = `<svg width="18" height="18" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M5 12h14M12 5l7 7-7 7"/></svg> 📡 Screen Hardware (ESP32 + ESP8266)`;
    }
  }
}

async function startEsp32Stream() {
  const ipInput = document.getElementById("esp32-ip-input");
  const portInput = document.getElementById("esp32-port-input");
  const streamImg = document.getElementById("esp32-stream-img");
  const previewImg = document.getElementById("preview-img");
  const legend = document.getElementById("heatmap-legend");
  const liveBadge = document.getElementById("esp32-live-badge");
  const badgeText = document.getElementById("esp32-live-badge-text");
  const dot = document.getElementById("esp32-stream-dot");
  const connectBtn = document.getElementById("btn-connect-esp32");

  const { ip, port } = parseEsp32Endpoint(ipInput ? ipInput.value : "", portInput ? portInput.value : 81);
  if (!ip) {
    showToast("Enter your ESP32-CAM IP address (shown on LCD or Serial Monitor).", "warning");
    if (ipInput) ipInput.focus();
    setActiveViewToggle(state.activeImageView === "heatmap" ? "btn-view-heatmap" : "btn-view-raw");
    return;
  }

  if (ipInput) ipInput.value = ip;
  if (portInput) portInput.value = port;
  state.esp32Ip = ip;
  state.esp32Port = port;
  localStorage.setItem("esp32_cam_ip", ip);
  updateEsp32LinkUI(ip, port);

  // Persist ESP32 IP in backend config
  fetch("/api/esp32/config", {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ ip, stream_port: port })
  }).catch(() => {});

  stopWebcam();
  state.activeImageView = "esp32";
  state.esp32Streaming = true;
  setActiveViewToggle("btn-view-esp32");

  if (previewImg) previewImg.style.display = "none";
  if (legend) legend.style.display = "none";
  if (dot) dot.className = "esp32-status-dot";
  if (connectBtn) connectBtn.textContent = "⏹ Stop Stream";

  const streamUrl = `http://${ip}:${port}/stream?t=${Date.now()}`;
  streamImg.onload = () => {
    if (!state.esp32Streaming) return;
    if (dot) dot.className = "esp32-status-dot online";
    if (badgeText) badgeText.textContent = `LIVE · ${ip}:${port}`;
    if (liveBadge) liveBadge.style.display = "inline-flex";
  };
  streamImg.onerror = () => {
    if (!state.esp32Streaming) return;
    if (dot) dot.className = "esp32-status-dot error";
    if (liveBadge) liveBadge.style.display = "none";
    showToast(`Cannot reach ESP32-CAM stream at http://${ip}:${port}/stream`, "danger");
  };

  streamImg.style.display = "block";
  streamImg.src = streamUrl;
  if (badgeText) badgeText.textContent = `CONNECTING · ${ip}:${port}`;
  if (liveBadge) liveBadge.style.display = "inline-flex";
  showToast(`Connecting to ESP32-CAM stream (${ip}:${port})...`, "info");
}

function stopEsp32Stream() {
  state.esp32Streaming = false;
  const streamImg = document.getElementById("esp32-stream-img");
  const previewImg = document.getElementById("preview-img");
  const legend = document.getElementById("heatmap-legend");
  const liveBadge = document.getElementById("esp32-live-badge");
  const connectBtn = document.getElementById("btn-connect-esp32");
  const dot = document.getElementById("esp32-stream-dot");

  if (streamImg) {
    streamImg.onload = null;
    streamImg.onerror = null;
    streamImg.removeAttribute("src");
    streamImg.style.display = "none";
  }
  if (liveBadge) liveBadge.style.display = "none";
  if (previewImg) previewImg.style.display = "block";
  if (legend) legend.style.display = "flex";
  if (connectBtn) connectBtn.textContent = "▶ Start Stream";
  if (dot) dot.className = "esp32-status-dot";
}

async function startWebcam() {
  stopEsp32Stream();
  const video = document.getElementById("webcam-feed");
  const previewImg = document.getElementById("preview-img");
  const reticle = document.getElementById("webcam-reticle");
  const legend = document.getElementById("heatmap-legend");

  try {
    const stream = await navigator.mediaDevices.getUserMedia({
      video: { width: { ideal: 640 }, height: { ideal: 480 } }
    });
    state.webcamStream = stream;
    state.activeImageView = "webcam";
    video.srcObject = stream;
    video.style.display = "block";
    previewImg.style.display = "none";
    if (reticle) reticle.style.display = "block";
    if (legend) legend.style.display = "none";
    showToast("Laptop webcam active. Position produce in frame.", "info");
  } catch (err) {
    console.error("Webcam access error:", err);
    showToast("Could not access laptop webcam. Please grant camera permission.", "danger");
  }
}

function stopWebcam() {
  if (state.webcamStream) {
    state.webcamStream.getTracks().forEach(track => track.stop());
    state.webcamStream = null;
  }
  const video = document.getElementById("webcam-feed");
  const previewImg = document.getElementById("preview-img");
  const reticle = document.getElementById("webcam-reticle");
  const legend = document.getElementById("heatmap-legend");

  video.style.display = "none";
  if (!state.esp32Streaming) {
    previewImg.style.display = "block";
    if (legend) legend.style.display = "flex";
  }
  if (reticle) reticle.style.display = "none";
}

async function captureWebcamAndAnalyze() {
  const snapBtn = document.getElementById("btn-webcam-snap");
  const video = document.getElementById("webcam-feed");
  const canvas = document.getElementById("webcam-canvas");

  // If webcam is not running, activate it first
  if (!state.webcamStream) {
    await startWebcam();
    setActiveViewToggle("btn-view-webcam");
    snapBtn.innerHTML = `<span class="pulse-dot"></span> Snap Produce Now!`;
    return;
  }

  // Flash / Capture frame
  snapBtn.disabled = true;
  snapBtn.innerHTML = `<span class="pulse-dot"></span> Analyzing Snapshot...`;

  canvas.width = video.videoWidth || 640;
  canvas.height = video.videoHeight || 480;
  const ctx = canvas.getContext("2d");
  ctx.drawImage(video, 0, 0, canvas.width, canvas.height);

  canvas.toBlob(async (blob) => {
    if (!blob) {
      showToast("Failed to capture image from webcam", "danger");
      snapBtn.disabled = false;
      snapBtn.innerHTML = `📸 Snap Laptop Webcam & Analyze`;
      return;
    }

    const produce = document.getElementById("sel-produce").value;
    const sampleType = document.getElementById("sel-sample-type").value;

    let mq2_v = 0.82, mq135_v = 1.96;
    if (sampleType === "MODERATE") {
      mq2_v = 1.15;
      mq135_v = 2.25;
    } else if (sampleType === "UNSAFE") {
      mq2_v = 1.58;
      mq135_v = 2.62;
    }

    const formData = new FormData();
    formData.append("mq2_raw", mq2_v);
    formData.append("mq135_raw", mq135_v);
    formData.append("produce_type", produce);
    formData.append("image", blob, "laptop_webcam_scan.jpg");

    try {
      const res = await fetch("/api/analyze", {
        method: "POST",
        body: formData
      });
      const result = await res.json();
      if (res.ok) {
        state.currentRecord = result;
        renderMonitorData(result);

        // Switch to Inspected Photo / Heatmap view so user sees analysis
        stopWebcam();
        setActiveViewToggle("btn-view-raw");
        state.activeImageView = "raw";
        updateInspectionImage(result);

        showToast(`Scan complete: ${result.status} (Risk: ${result.risk_score}%)`, result.status === "SAFE" ? "success" : "danger");
        if (result.status === "UNSAFE") {
          playAlertTone("unsafe");
        }
      } else {
        showToast(`Analysis error: ${result.message}`, "danger");
      }
    } catch (err) {
      showToast("Webcam scan request failed", "danger");
    } finally {
      snapBtn.disabled = false;
      snapBtn.innerHTML = `📸 Snap Laptop Webcam & Analyze`;
    }
  }, "image/jpeg", 0.90);
}

// -----------------------------------------------------------------------------
// 9. Event Listeners & Lightbox Modal
// -----------------------------------------------------------------------------
function setupEventListeners() {
  // Image Toggle Buttons
  const btnEsp32 = document.getElementById("btn-view-esp32");
  const btnConnectEsp32 = document.getElementById("btn-connect-esp32");
  const esp32IpInput = document.getElementById("esp32-ip-input");
  const btnWebcam = document.getElementById("btn-view-webcam");
  const btnRaw = document.getElementById("btn-view-raw");
  const btnHeatmap = document.getElementById("btn-view-heatmap");

  if (btnEsp32) {
    btnEsp32.addEventListener("click", () => {
      startEsp32Stream();
    });
  }

  if (btnConnectEsp32) {
    btnConnectEsp32.addEventListener("click", () => {
      if (state.esp32Streaming) {
        stopEsp32Stream();
        state.activeImageView = "raw";
        setActiveViewToggle("btn-view-raw");
        if (state.currentRecord) updateInspectionImage(state.currentRecord);
      } else {
        startEsp32Stream();
      }
    });
  }

  if (esp32IpInput) {
    esp32IpInput.addEventListener("keydown", (e) => {
      if (e.key === "Enter") {
        e.preventDefault();
        startEsp32Stream();
      }
    });
  }

  const btnSaveIps = document.getElementById("btn-save-ips");
  if (btnSaveIps) {
    btnSaveIps.addEventListener("click", () => saveHardwareIps(false));
  }

  const esp8266IpInput = document.getElementById("esp8266-ip-input");
  if (esp8266IpInput) {
    esp8266IpInput.addEventListener("keydown", (e) => {
      if (e.key === "Enter") {
        e.preventDefault();
        saveHardwareIps(false);
      }
    });
  }

  const btnHardwareScan = document.getElementById("btn-hardware-scan");
  if (btnHardwareScan) {
    btnHardwareScan.addEventListener("click", triggerHardwareScan);
  }

  const chkAutoScreen = document.getElementById("chk-auto-screen");
  if (chkAutoScreen) {
    chkAutoScreen.addEventListener("change", (e) => {
      if (state.autoScreenTimer) {
        clearInterval(state.autoScreenTimer);
        state.autoScreenTimer = null;
      }
      if (e.target.checked) {
        triggerHardwareScan();
        state.autoScreenTimer = setInterval(triggerHardwareScan, 15000);
        showToast("Auto-screening enabled (every 15s).", "info");
      } else {
        showToast("Auto-screening stopped.", "info");
      }
    });
  }

  if (btnWebcam) {
    btnWebcam.addEventListener("click", () => {
      setActiveViewToggle("btn-view-webcam");
      startWebcam();
    });
  }

  btnRaw.addEventListener("click", () => {
    stopEsp32Stream();
    stopWebcam();
    state.activeImageView = "raw";
    setActiveViewToggle("btn-view-raw");
    if (state.currentRecord) updateInspectionImage(state.currentRecord);
  });

  btnHeatmap.addEventListener("click", () => {
    stopEsp32Stream();
    stopWebcam();
    state.activeImageView = "heatmap";
    setActiveViewToggle("btn-view-heatmap");
    if (state.currentRecord) updateInspectionImage(state.currentRecord);
  });

  // Webcam Snap Button
  const btnWebcamSnap = document.getElementById("btn-webcam-snap");
  if (btnWebcamSnap) {
    btnWebcamSnap.addEventListener("click", captureWebcamAndAnalyze);
  }

  // History Filter Changes
  document.getElementById("filter-produce").addEventListener("change", loadHistory);
  document.getElementById("filter-status").addEventListener("change", loadHistory);
  document.getElementById("btn-export-csv").addEventListener("click", exportHistoryCSV);

  // Settings Sliders Live Feedback
  document.getElementById("slider-safe-risk").addEventListener("input", (e) => {
    document.getElementById("val-safe-risk").textContent = `${e.target.value}%`;
  });
  document.getElementById("slider-mod-risk").addEventListener("input", (e) => {
    document.getElementById("val-mod-risk").textContent = `${e.target.value}%`;
  });
  document.getElementById("slider-sensor-weight").addEventListener("input", (e) => {
    document.getElementById("val-sensor-weight").textContent = `${Math.round(e.target.value * 100)}%`;
  });

  document.getElementById("btn-save-settings").addEventListener("click", saveSettings);
  document.getElementById("btn-calibrate").addEventListener("click", calibrateSensors);
  document.getElementById("btn-test-telegram").addEventListener("click", testTelegramAlert);

  // Trigger Scan
  document.getElementById("btn-run-scan").addEventListener("click", triggerSimulatedScan);

  // Modal Image Zoom
  document.getElementById("preview-img").addEventListener("click", () => {
    const src = document.getElementById("preview-img").src;
    openModal(src);
  });

  document.getElementById("modal-overlay").addEventListener("click", (e) => {
    if (e.target.id === "modal-overlay" || e.target.classList.contains("modal-close-btn")) {
      closeModal();
    }
  });

  // Notification Permission on user interaction
  document.body.addEventListener("click", requestNotificationPermission, { once: true });
}

function openModal(imgSrc) {
  const modal = document.getElementById("modal-overlay");
  const modalImg = document.getElementById("modal-img");
  modalImg.src = imgSrc;
  modal.classList.add("active");
}

function closeModal() {
  document.getElementById("modal-overlay").classList.remove("active");
}

function showToast(message, type = "info") {
  const container = document.getElementById("toast-container");
  const toast = document.createElement("div");
  toast.className = `toast toast-${type}`;
  toast.innerHTML = `<span>${type === "danger" ? "⚠️" : (type === "success" ? "✅" : "ℹ️")}</span> <span>${message}</span>`;
  container.appendChild(toast);
  setTimeout(() => {
    toast.style.opacity = "0";
    toast.style.transform = "translateX(100%)";
    toast.style.transition = "all 0.3s ease";
    setTimeout(() => toast.remove(), 300);
  }, 4000);
}

// -----------------------------------------------------------------------------
// 9. PWA Service Worker Registration
// -----------------------------------------------------------------------------
function initPWA() {
  if ("serviceWorker" in navigator) {
    window.addEventListener("load", () => {
      navigator.serviceWorker.register("/sw.js")
        .then(reg => console.log("[PWA] Service Worker registered:", reg.scope))
        .catch(err => console.log("[PWA] Registration failed:", err));
    });
  }
}
