(() => {
  const BROKER_URL = "wss://broker.hivemq.com:8884/mqtt";
  const TELEMETRY_TOPIC = "smartpot/cedt/gateway/telemetry";
  const HISTORY_KEY = "smart-chili-dashboard-history-v1";
  const HISTORY_WINDOW_MS = 12 * 60 * 60 * 1000;
  const HISTORY_INTERVAL_MS = 60 * 1000;
  const MAX_HISTORY_POINTS = 720;
  const SENSOR_STALE_MS = 30 * 1000;
  const SVG_NS = "http://www.w3.org/2000/svg";

  const el = (id) => document.getElementById(id);
  const connectionWrap = document.querySelector(".connection-wrap");
  let latest = null;
  let lastMessageAt = 0;
  let history = loadHistory();

  function isNumber(value) {
    return typeof value === "number" && Number.isFinite(value);
  }

  function usable(value, min, max) {
    return isNumber(value) && value >= min && value <= max;
  }

  function displayPercent(value) {
    return usable(value, 0, 100) ? `${value.toFixed(1)}%` : "--";
  }

  function loadHistory() {
    try {
      const saved = JSON.parse(localStorage.getItem(HISTORY_KEY) || "[]");
      if (!Array.isArray(saved)) throw new Error("Stored history is not an array");
      return saved.filter((point) =>
        point &&
        isNumber(point.at) &&
        usable(point.soil, 0, 100) &&
        (point.target === null || usable(point.target, 0, 100))
      ).filter((point) => Date.now() - point.at <= HISTORY_WINDOW_MS).slice(-MAX_HISTORY_POINTS);
    } catch (error) {
      console.warn("Could not load dashboard history:", error);
      return [];
    }
  }

  function saveHistory() {
    try {
      localStorage.setItem(HISTORY_KEY, JSON.stringify(history));
    } catch (error) {
      console.warn("Could not save dashboard history:", error);
    }
  }

  function setConnection(state, label) {
    connectionWrap.dataset.state = state;
    el("connection-status").textContent = label;
  }

  function updateReadings(data, receivedAt, record = true) {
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
    if (usable(data.total_water_ml, 0, Number.MAX_SAFE_INTEGER)) {
      const amount = data.total_water_ml;
      el("water-total").textContent = amount < 1000
        ? `${amount.toLocaleString(undefined, { maximumFractionDigits: 1 })} ml`
        : `${(amount / 1000).toLocaleString(undefined, { maximumFractionDigits: 2 })} L`;
    } else {
      el("water-total").textContent = "--";
    }

    updatePlantHealth(data);
    el("last-updated").textContent = `Last update: ${new Date(receivedAt).toLocaleTimeString()}`;
    if (record) recordHistory(data, receivedAt);
    drawChart();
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

  function recordHistory(data, at) {
    if (data.node2_online !== true || !usable(data.soil_pct, 0, 100)) return;
    const last = history[history.length - 1];
    if (last && at - last.at < HISTORY_INTERVAL_MS) return;
    history.push({
      at,
      soil: data.soil_pct,
      target: usable(data.target_soil_pct, 0, 100) ? data.target_soil_pct : null
    });
    history = history
      .filter((point) => at - point.at <= HISTORY_WINDOW_MS)
      .slice(-MAX_HISTORY_POINTS);
    saveHistory();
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
    history = history.filter((point) => now - point.at <= HISTORY_WINDOW_MS);
    if (history.length === 0) {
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
    const firstAt = Math.max(now - HISTORY_WINDOW_MS, history[0].at);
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

    const targetPoints = history.filter((point) => usable(point.target, 0, 100));
    if (targetPoints.length) {
      const target = targetPoints[targetPoints.length - 1].target;
      svg.appendChild(svgElement("line", {
        x1: left, y1: y(target), x2: width - right, y2: y(target), class: "target-line"
      }));
    }

    const path = history.map((point, index) =>
      `${index === 0 ? "M" : "L"} ${x(point.at).toFixed(1)} ${y(point.soil).toFixed(1)}`
    ).join(" ");
    svg.appendChild(svgElement("path", { d: path, class: "soil-line" }));
    history.forEach((point) => {
      svg.appendChild(svgElement("circle", {
        cx: x(point.at), cy: y(point.soil), r: 3.5, class: "soil-point"
      }));
    });

    const labelCount = Math.min(4, history.length);
    for (let index = 0; index < labelCount; index += 1) {
      const pointIndex = labelCount === 1
        ? history.length - 1
        : Math.round((index / (labelCount - 1)) * (history.length - 1));
      const point = history[pointIndex];
      svg.appendChild(svgElement("text", {
        x: x(point.at),
        y: height - 7,
        "text-anchor": pointIndex === 0 ? "start" : pointIndex === history.length - 1 ? "end" : "middle",
        class: "chart-time"
      }, new Date(point.at).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" })));
    }

    chart.replaceChildren(svg);
  }

  function handleMessage(payload) {
    let data;
    try {
      data = JSON.parse(payload.toString());
    } catch (error) {
      console.warn("Ignored invalid gateway telemetry JSON:", error);
      return;
    }
    if (!data || typeof data !== "object" || Array.isArray(data)) {
      console.warn("Ignored gateway telemetry with an unexpected shape");
      return;
    }

    latest = data;
    lastMessageAt = Date.now();
    updateReadings(data, lastMessageAt);
    if (client.connected) setConnection("online", "Online");
  }

  if (!window.mqtt) {
    setConnection("offline", "MQTT library unavailable");
    console.error("MQTT.js failed to load; check the network connection or CDN access.");
    return;
  }

  const client = window.mqtt.connect(BROKER_URL, {
    clientId: `smart-chili-dashboard-${Math.random().toString(16).slice(2, 10)}`,
    clean: true,
    connectTimeout: 8000,
    keepalive: 30,
    reconnectPeriod: 3000
  });

  client.on("connect", () => {
    setConnection("connecting", "Waiting for data");
    client.subscribe(TELEMETRY_TOPIC, { qos: 0 }, (error) => {
      if (error) {
        console.error("Could not subscribe to gateway telemetry:", error);
        setConnection("offline", "Subscribe failed");
      }
    });
  });
  client.on("message", (topic, payload) => {
    if (topic === TELEMETRY_TOPIC) handleMessage(payload);
  });
  client.on("reconnect", () => setConnection("connecting", "Reconnecting"));
  client.on("offline", () => setConnection("offline", "Offline"));
  client.on("close", () => setConnection("offline", "Disconnected"));
  client.on("error", (error) => {
    console.error("MQTT connection error:", error);
    setConnection("offline", "Connection error");
  });

  window.setInterval(() => {
    if (!lastMessageAt) return;
    if (Date.now() - lastMessageAt > SENSOR_STALE_MS) {
      setConnection("offline", "No recent data");
      if (latest) {
        updateReadings({ ...latest, node1_online: false, node2_online: false }, lastMessageAt, false);
      }
    } else if (client.connected) {
      setConnection("online", "Online");
    }
  }, 3000);

  drawChart();
})();
