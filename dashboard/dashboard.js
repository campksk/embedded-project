(() => {
  const params = new URLSearchParams(window.location.search);
  const rawGw = params.get("gateway") || "GW_01";
  const GATEWAY_ID = /^[A-Za-z0-9_-]{1,64}$/.test(rawGw) ? rawGw : "GW_01";
  const API_BASE = `/api/devices/${encodeURIComponent(GATEWAY_ID)}`;

  const LATEST_POLL_MS = 5000;
  const HISTORY_POLL_MS = 60000;
  const HISTORY_HOURS = 12;
  const HISTORY_WINDOW_MS = HISTORY_HOURS * 60 * 60 * 1000;
  const SENSOR_STALE_MS = 30 * 1000;
  const SVG_NS = "http://www.w3.org/2000/svg";

  const el = (id) => document.getElementById(id);
  const connectionWrap = document.querySelector(".connection-wrap");
  const configForm = el("config-form");
  const targetInput = el("config-target-input");
  const enabledInput = el("config-enabled-input");
  const saveBtn = el("config-save-btn");
  const syncBadge = el("config-sync-badge");
  const configFeedback = el("config-feedback");

  let history = [];
  let configDirty = false;
  let configInitialized = false;

  el("gateway-label").textContent = `Backend + MongoDB · ${GATEWAY_ID}`;

  function isNumber(value) {
    return typeof value === "number" && Number.isFinite(value);
  }

  function usable(value, min, max) {
    return isNumber(value) && value >= min && value <= max;
  }

  function displayPercent(value) {
    return usable(value, 0, 100) ? `${value.toFixed(1)}%` : "--";
  }

  function formatWater(amount) {
    if (!usable(amount, 0, Number.MAX_SAFE_INTEGER)) return "--";
    return amount < 1000
      ? `${amount.toLocaleString(undefined, { maximumFractionDigits: 1 })} ml`
      : `${(amount / 1000).toLocaleString(undefined, { maximumFractionDigits: 2 })} L`;
  }

  function setConnection(state, label) {
    connectionWrap.dataset.state = state;
    el("connection-status").textContent = label;
  }

  function updatePlantHealth(data) {
    const status = el("plant-status");
    const detail = el("plant-confidence");
    const disease = el("disease-result");
    const nodeOnline = data.node1_online === true;

    disease.textContent = "";
    if (!nodeOnline) {
      status.textContent = "Node offline";
      status.dataset.state = "unknown";
      detail.textContent = "No recent plant health reading";
      return;
    }

    const health = {
      0: { label: "Healthy", state: "healthy" },
      1: { label: "Dry stress", state: "warning" },
      2: { label: "Abnormal", state: "alert" }
    }[data.ai_status];

    if (!health) {
      status.textContent = "Unknown";
      status.dataset.state = "unknown";
    } else {
      status.textContent = health.label;
      status.dataset.state = health.state;
    }

    const confidence = usable(data.ai_conf, 0, 1) ? `${Math.round(data.ai_conf * 100)}%` : "--";
    detail.textContent = `Classification confidence: ${confidence}`;
    if (Number.isInteger(data.disease_class) && data.disease_class >= 0) {
      const diseaseConfidence = usable(data.disease_conf, 0, 1)
        ? ` · ${Math.round(data.disease_conf * 100)}% confidence`
        : "";
      disease.textContent = `Disease class ${data.disease_class}${diseaseConfidence}`;
    }
  }

  function updateReadings(data) {
    const node2Online = data.node2_online === true;
    const node1Online = data.node1_online === true;

    el("soil-value").textContent = node2Online ? displayPercent(data.soil_pct) : "--";
    el("temperature-value").textContent =
      node2Online && usable(data.temp_c, -40, 100) ? `${data.temp_c.toFixed(1)}°C` : "--";
    el("light-value").textContent =
      node1Online && usable(data.node1_lux, 0, 200000)
        ? `${Math.round(data.node1_lux).toLocaleString()} lx`
        : "--";
    el("tank-value").textContent = displayPercent(data.water_pct);

    el("controller-state").textContent =
      typeof data.controller_state === "string" ? data.controller_state.replaceAll("_", " ") : "--";
    el("pump-state").textContent =
      typeof data.pump_on === "boolean" ? (data.pump_on ? "ON" : "OFF") : "--";
    el("target-value").textContent = displayPercent(data.target_soil_pct);
    el("water-total").textContent = formatWater(data.lifetime_water_ml);
    el("boot-water-total").textContent = usable(data.total_water_ml, 0, Number.MAX_SAFE_INTEGER)
      ? formatWater(data.total_water_ml)
      : usable(data.estimated_total_water_ml, 0, Number.MAX_SAFE_INTEGER)
        ? `${formatWater(data.estimated_total_water_ml)} (est.)`
        : "--";

    updatePlantHealth(data);
    const updatedMs = Date.parse(data.timestamp);
    el("last-updated").textContent = Number.isFinite(updatedMs)
      ? `Last update: ${new Date(updatedMs).toLocaleTimeString()}`
      : "Last update: waiting for telemetry";
  }

  function updateConfigStatus(payload) {
    const desired = payload.desired_config;
    const telemetry = payload.telemetry;

    if (!configInitialized || !configDirty) {
      const source = desired || telemetry;
      if (source) {
        if (usable(source.target_soil_pct, 0, 100)) {
          targetInput.value = String(source.target_soil_pct);
        }
        if (typeof source.irrigation_enabled === "boolean") {
          enabledInput.checked = source.irrigation_enabled;
        }
        configInitialized = true;
      }
    }

    if (!desired && !telemetry) {
      syncBadge.dataset.state = "unknown";
      syncBadge.textContent = "Waiting";
    } else if (payload.config_synced) {
      syncBadge.dataset.state = "synced";
      syncBadge.textContent = "Synced";
    } else {
      syncBadge.dataset.state = "pending";
      syncBadge.textContent = "Pending ESP32 sync";
    }
  }

  function svgElement(tag, attributes, text) {
    const node = document.createElementNS(SVG_NS, tag);
    Object.entries(attributes).forEach(([name, value]) => node.setAttribute(name, value));
    if (text !== undefined) node.textContent = text;
    return node;
  }

  function drawChart() {
    const chart = el("chart");
    const now = Date.now();
    const visible = history.filter((point) => now - point.at <= HISTORY_WINDOW_MS);
    if (visible.length === 0) {
      chart.replaceChildren(Object.assign(document.createElement("p"), {
        className: "chart-empty",
        textContent: "Waiting for valid soil moisture readings…"
      }));
      return;
    }

    const width = 800;
    const height = 220;
    const left = 44;
    const right = 12;
    const top = 12;
    const bottom = 30;
    const plotWidth = width - left - right;
    const plotHeight = height - top - bottom;
    const firstAt = Math.max(now - HISTORY_WINDOW_MS, visible[0].at);
    const span = Math.max(1, now - firstAt);
    const x = (at) => left + ((at - firstAt) / span) * plotWidth;
    const y = (value) => top + ((100 - value) / 100) * plotHeight;
    const svg = svgElement("svg", {
      viewBox: `0 0 ${width} ${height}`,
      role: "presentation",
      "aria-hidden": "true"
    });

    [0, 25, 50, 75, 100].forEach((value) => {
      const lineY = y(value);
      svg.appendChild(svgElement("line", {
        x1: left, y1: lineY, x2: width - right, y2: lineY, class: "chart-grid"
      }));
      svg.appendChild(svgElement("text", {
        x: left - 8, y: lineY + 4, "text-anchor": "end", class: "chart-axis"
      }, `${value}%`));
    });

    const targetPoints = visible.filter((point) => usable(point.target, 0, 100));
    if (targetPoints.length) {
      const target = targetPoints[targetPoints.length - 1].target;
      svg.appendChild(svgElement("line", {
        x1: left, y1: y(target), x2: width - right, y2: y(target), class: "target-line"
      }));
    }

    const path = visible.map((point, index) =>
      `${index === 0 ? "M" : "L"} ${x(point.at).toFixed(1)} ${y(point.soil).toFixed(1)}`
    ).join(" ");
    svg.appendChild(svgElement("path", { d: path, class: "soil-line" }));
    visible.forEach((point) => {
      svg.appendChild(svgElement("circle", {
        cx: x(point.at), cy: y(point.soil), r: 3.5, class: "soil-point"
      }));
    });

    const labelCount = Math.min(4, visible.length);
    for (let index = 0; index < labelCount; index += 1) {
      const pointIndex = labelCount === 1
        ? visible.length - 1
        : Math.round((index / (labelCount - 1)) * (visible.length - 1));
      const point = visible[pointIndex];
      svg.appendChild(svgElement("text", {
        x: x(point.at),
        y: height - 7,
        "text-anchor": pointIndex === 0 ? "start" : pointIndex === visible.length - 1 ? "end" : "middle",
        class: "chart-time"
      }, new Date(point.at).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" })));
    }

    chart.replaceChildren(svg);
  }

  async function fetchLatest() {
    try {
      const res = await fetch(`${API_BASE}/latest`, { cache: "no-store" });
      if (!res.ok) throw new Error(`HTTP ${res.status}`);
      const payload = await res.json();
      updateConfigStatus(payload);

      if (!payload.telemetry) {
        setConnection("connecting", "Waiting for telemetry");
        return;
      }

      const ageMs = Date.now() - Date.parse(payload.telemetry.timestamp);
      const isStale = payload.stale || !Number.isFinite(ageMs) || ageMs > SENSOR_STALE_MS;
      if (isStale) {
        setConnection("offline", "No recent data");
        updateReadings({ ...payload.telemetry, node1_online: false, node2_online: false });
      } else {
        setConnection("online", "Online");
        updateReadings(payload.telemetry);
      }
    } catch (error) {
      console.error("Failed to fetch latest telemetry:", error);
      setConnection("offline", "Backend unreachable");
    }
  }

  async function fetchHistory() {
    try {
      const res = await fetch(`${API_BASE}/history?hours=${HISTORY_HOURS}&intervalSec=60`, {
        cache: "no-store"
      });
      if (!res.ok) throw new Error(`HTTP ${res.status}`);
      const payload = await res.json();
      history = (payload.points || [])
        .map((point) => ({
          at: Date.parse(point.timestamp),
          soil: point.soil_pct,
          target: usable(point.target_soil_pct, 0, 100) ? point.target_soil_pct : null
        }))
        .filter((point) => isNumber(point.at) && usable(point.soil, 0, 100));
      drawChart();
    } catch (error) {
      console.error("Failed to fetch telemetry history:", error);
    }
  }

  targetInput.addEventListener("input", () => {
    configDirty = true;
  });
  enabledInput.addEventListener("change", () => {
    configDirty = true;
  });

  configForm.addEventListener("submit", async (event) => {
    event.preventDefault();
    const targetSoilPct = Number(targetInput.value);
    const irrigationEnabled = enabledInput.checked;

    if (!usable(targetSoilPct, 0, 100)) {
      configFeedback.dataset.state = "error";
      configFeedback.textContent = "Target soil moisture must be between 0 and 100%.";
      return;
    }

    saveBtn.disabled = true;
    configFeedback.dataset.state = "";
    configFeedback.textContent = "Saving and publishing config…";

    try {
      const res = await fetch(`${API_BASE}/config`, {
        method: "PUT",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          target_soil_pct: targetSoilPct,
          irrigation_enabled: irrigationEnabled
        })
      });
      const result = await res.json();
      if (!res.ok) throw new Error(result.error || `HTTP ${res.status}`);

      configDirty = false;
      configFeedback.dataset.state = "ok";
      configFeedback.textContent = "Saved to MongoDB and published retained MQTT config.";
      await fetchLatest();
    } catch (error) {
      configFeedback.dataset.state = "error";
      configFeedback.textContent = `Save failed: ${error.message}`;
    } finally {
      saveBtn.disabled = false;
    }
  });

  drawChart();
  fetchLatest();
  fetchHistory();
  window.setInterval(fetchLatest, LATEST_POLL_MS);
  window.setInterval(fetchHistory, HISTORY_POLL_MS);
})();
