let gpsSatChart, gpsHdopChart, gpsSpeedChart;

// ---- GPS ----
function compassPoint(deg) {
    return ['N', 'NE', 'E', 'SE', 'S', 'SW', 'W', 'NW'][Math.round(deg / 45) % 8];
}

function setText(id, text, className) {
    const el = document.getElementById(id);
    if (!el) return;
    el.textContent = text;
    if (className !== undefined) el.className = className;
}

async function fetchGpsInfo() {
    let d;
    try {
        const response = await fetch('/gps-info');
        if (!response.ok) return; // 503 = GPS data busy; try again next tick
        d = await response.json();
    } catch (e) {
        return;
    }

    const status = d.status || (d.enabled === false ? 'disabled' : 'no data');
    const hasFix = status === 'fix';
    const unit = d.speedUnit || 'mph';
    const dot = document.getElementById('gps-dot');
    const charts = document.getElementById('gpsCharts');

    let statusText, dotClass, note = '';
    if (status === 'disabled') {
        statusText = 'Disabled';
        dotClass = '';
        note = 'GPS is turned off. Enable it under Configuration → GPS & Units (the device reboots).';
    } else if (status === 'no data') {
        statusText = 'No data from module';
        dotClass = 'nodata';
        note = 'Nothing is arriving from the GPS module. Check the wiring (pins 44/43) and that the module is set to 9600 baud.';
    } else if (status === 'searching') {
        statusText = 'Searching…';
        dotClass = 'searching';
        note = 'Receiving data but no position yet. Satellites in view show progress; a clear view of the sky helps.';
    } else {
        statusText = d.fixType === 3 ? '3D fix' : d.fixType === 2 ? '2D fix' : 'Fix';
        if (typeof d.fixAgeMs === 'number') statusText += ` · updated ${(d.fixAgeMs / 1000).toFixed(1)} s ago`;
        dotClass = 'fix';
    }
    if (dot) dot.className = 'gps-dot ' + dotClass;
    setText('gps-status', statusText);
    setText('gps-note', note);
    if (charts) charts.style.display = status === 'disabled' ? 'none' : '';
    const skyCard = document.getElementById('skyCard');
    if (skyCard) skyCard.style.display = status === 'disabled' ? 'none' : '';
    const scatterCard = document.getElementById('scatterCard');
    if (scatterCard) scatterCard.style.display = status === 'disabled' ? 'none' : '';
    recordScatter(d, hasFix);
    const obstCard = document.getElementById('obstCard');
    if (obstCard) obstCard.style.display = status === 'disabled' ? 'none' : '';
    gpsDisabled = status === 'disabled';

    if (status === 'disabled') {
        ['gps-sats', 'gps-hdop', 'gps-position', 'gps-speed', 'gps-altitude', 'gps-time',
         'gps-ttff', 'gps-lowspeed', 'gps-receiver'].forEach(id => setText(id, '-'));
        return;
    }

    const used = d.satelliteCount || 0;
    const inView = d.satellitesInView || 0;
    setText('gps-sats', inView > 0 ? `${used} used / ${inView} in view` : `${used} used`);
    setText('gps-hdop', hasFix ? `${d.hdop.toFixed(1)} (${d.signalQuality})` : '-');
    setText('gps-position', hasFix ? `${d.latitude.toFixed(5)}, ${d.longitude.toFixed(5)}` : '-');
    setText('gps-speed', hasFix ? `${d.speed} ${unit} · ${Math.round(d.course)}° ${compassPoint(d.course)}` : '-');
    setText('gps-altitude', hasFix ? `${Math.round(d.altitude)} ${d.altitudeUnit || 'ft'}` : '-');
    setText('gps-time', d.date && d.date !== '00/00/0000'
        ? `${d.date} ${d.time} ${d.tzName || d.timezone || ''}` : '-');
    setText('gps-ttff', d.timeToFirstFix > 0 ? `${(d.timeToFirstFix / 1000).toFixed(1)} s after boot` : 'not yet');

    const threshold = d.lowSpeedThreshold;
    if (!hasFix) {
        setText('gps-lowspeed', `Off (needs a fix; threshold ${threshold} ${unit})`);
    } else if (d.lowSpeedMuteActive) {
        setText('gps-lowspeed', `Active: ${d.speed} ≤ ${threshold} ${unit}, priority alerts are muted`);
    } else {
        setText('gps-lowspeed', `Off: ${d.speed} > ${threshold} ${unit}`);
    }

    // A few checksum errors at power-up are normal; a steady share points to wiring or baud rate.
    const passed = d.passedChecksum || 0;
    const failed = d.failedChecksum || 0;
    const errorShare = passed + failed > 0 ? failed / (passed + failed) : 0;
    setText('gps-receiver', `${passed.toLocaleString()} sentences, ${failed.toLocaleString()} checksum error${failed === 1 ? '' : 's'}`,
        'value' + (errorShare > 0.01 ? ' gps-warn' : ''));

    const timestamp = Date.now();
    if (gpsSatChart) updateChartValues(gpsSatChart, timestamp, [used, inView > 0 ? inView : null]);
    if (gpsHdopChart) updateChartValues(gpsHdopChart, timestamp, [hasFix ? d.hdop : null]);
    if (gpsSpeedChart) {
        gpsSpeedChart.data.datasets[0].label = `Speed (${unit})`;
        updateChartValues(gpsSpeedChart, timestamp, [hasFix ? d.speed : null]);
    }
}

// ---- Position accuracy (scatter of readings while parked) ----
// Readings are kept in this page only. Positions are turned into meters east/north of their
// average, which is accurate to well under a millimeter over the few meters involved.
let scatterChart = null;
let scatterRecording = false;
let scatterReadings = [];     // {lat, lon}
let scatterStartedAt = 0;
let scatterSkipped = 0;       // readings left out because the car was moving
const SCATTER_MAX = 1800;     // an hour at one reading every 2 s

function scatterPercentile(sorted, p) {
    if (!sorted.length) return 0;
    const i = Math.min(sorted.length - 1, Math.max(0, Math.ceil(p * sorted.length) - 1));
    return sorted[i];
}

function scatterStats() {
    const n = scatterReadings.length;
    if (!n) return null;
    const lat0 = scatterReadings.reduce((a, r) => a + r.lat, 0) / n;
    const lon0 = scatterReadings.reduce((a, r) => a + r.lon, 0) / n;
    const mPerDegLat = 111320;
    const mPerDegLon = 111320 * Math.cos(lat0 * Math.PI / 180);
    const points = scatterReadings.map(r => ({ x: (r.lon - lon0) * mPerDegLon, y: (r.lat - lat0) * mPerDegLat }));
    const dist = points.map(p => Math.hypot(p.x, p.y)).sort((a, b) => a - b);
    return { points, cep50: scatterPercentile(dist, 0.5), r95: scatterPercentile(dist, 0.95), max: dist[dist.length - 1] };
}

function formatMeters(m) {
    return m < 10 ? `${m.toFixed(1)} m` : `${Math.round(m)} m`;
}

function renderScatter() {
    const s = scatterStats();
    const n = scatterReadings.length;
    const statsEl = document.getElementById('scatter-stats');
    if (statsEl) {
        statsEl.innerHTML = s && n >= 2
            ? `<span>50% within <b>${formatMeters(s.cep50)}</b></span><span>95% within <b>${formatMeters(s.r95)}</b></span>` +
              `<span>Farthest <b>${formatMeters(s.max)}</b></span><span>${n} readings</span>`
            : '';
    }
    if (!scatterChart) return;
    scatterChart.data.datasets[0].data = s ? s.points : [];
    // Wide enough for the 95% circle with some margin, rounded to 1, 2, 5, 10... meters.
    const range = niceMeters(s ? Math.max(2, s.r95 * 1.4, Math.min(s.max * 1.1, s.r95 * 3)) : 5);
    scatterChart.$circles = s && n >= 2 ? [s.cep50, s.r95] : [];
    // A meter must be as long across as it is up: the plot area is not quite square (the axis
    // labels take room), so the longer side gets the wider range.
    let xRange = range, yRange = range;
    for (let pass = 0; pass < 2; pass++) {
        for (const [axis, r] of [['x', xRange], ['y', yRange]]) {
            scatterChart.options.scales[axis].min = -r;
            scatterChart.options.scales[axis].max = r;
        }
        scatterChart.update('none');
        const area = scatterChart.chartArea;
        if (!area || !area.width || !area.height) break;
        xRange = range * Math.max(1, area.width / area.height);
        yRange = range * Math.max(1, area.height / area.width);
    }
}

function niceMeters(m) {
    const p = Math.pow(10, Math.floor(Math.log10(m)));
    for (const f of [1, 2, 5, 10]) if (f * p >= m) return f * p;
    return 10 * p;
}

function updateScatterStatus(text) {
    const el = document.getElementById('scatter-status');
    if (!el) return;
    el.textContent = text;
    el.className = 'obst-status' + (scatterRecording ? ' recording' : '');
}

function scatterStatusText() {
    const minutes = Math.floor((Date.now() - scatterStartedAt) / 60000);
    const seconds = Math.floor((Date.now() - scatterStartedAt) / 1000) % 60;
    const elapsed = `${minutes}:${String(seconds).padStart(2, '0')}`;
    const skipped = scatterSkipped ? ` · ${scatterSkipped} left out while moving` : '';
    return `Recording ${elapsed}${skipped}`;
}

function recordScatter(d, hasFix) {
    if (!scatterRecording) return;
    if (!hasFix) {
        updateScatterStatus(scatterStatusText() + ' · waiting for a fix');
        return;
    }
    if (typeof d.fixAgeMs === 'number' && d.fixAgeMs > 3000) return;  // stale: no new reading
    if (d.speed >= 2) {
        scatterSkipped++;
    } else if (scatterReadings.length < SCATTER_MAX) {
        scatterReadings.push({ lat: d.latitude, lon: d.longitude });
        renderScatter();
    } else {
        toggleScatter();  // full: stop
        return;
    }
    updateScatterStatus(scatterStatusText());
}

function toggleScatter() {
    scatterRecording = !scatterRecording;
    const button = document.getElementById('scatterStart');
    if (button) button.textContent = scatterRecording ? 'Stop' : 'Start';
    if (scatterRecording) {
        if (!scatterReadings.length) { scatterStartedAt = Date.now(); scatterSkipped = 0; }
        updateScatterStatus(scatterStatusText());
    } else {
        updateScatterStatus(scatterReadings.length ? `Stopped · ${scatterReadings.length} readings` : 'Park the car, then press Start.');
    }
}

function clearScatter() {
    scatterReadings = [];
    scatterSkipped = 0;
    scatterStartedAt = Date.now();
    renderScatter();
    updateScatterStatus(scatterRecording ? scatterStatusText() : 'Park the car, then press Start.');
}

// Draws the CEP50 and 95% circles (radii in meters) around the average point.
const scatterCirclesPlugin = {
    id: 'scatterCircles',
    afterDatasetsDraw(chart) {
        const radii = chart.$circles || [];
        if (!radii.length) return;
        const { ctx, scales: { x, y } } = chart;
        const cx = x.getPixelForValue(0), cy = y.getPixelForValue(0);
        const pxX = Math.abs(x.getPixelForValue(1) - cx), pxY = Math.abs(y.getPixelForValue(1) - cy);
        const styles = [['#00c853', [], 'CEP50'], ['#ffb300', [6, 4], '95%']];
        ctx.save();
        radii.forEach((r, i) => {
            const [color, dash, label] = styles[i];
            ctx.beginPath();
            ctx.setLineDash(dash);
            ctx.strokeStyle = color;
            ctx.lineWidth = 2;
            ctx.ellipse(cx, cy, Math.max(1, r * pxX), Math.max(1, r * pxY), 0, 0, 2 * Math.PI);
            ctx.stroke();
            ctx.setLineDash([]);
            ctx.fillStyle = color;
            ctx.font = '11px sans-serif';
            ctx.fillText(label, cx + r * pxX * 0.71 + 4, cy - r * pxY * 0.71 - 4);
        });
        ctx.fillStyle = '#ffffff';
        ctx.beginPath();
        ctx.arc(cx, cy, 3, 0, 2 * Math.PI);
        ctx.fill();
        ctx.restore();
    }
};

// Like updateChart, for charts with one value per dataset (null leaves a gap).
function updateChartValues(chart, timestamp, values) {
    if (chart.data.labels.length > 150) {
        chart.data.labels.shift();
        chart.data.datasets.forEach(ds => ds.data.shift());
    }
    chart.data.labels.push(new Date(timestamp));
    values.forEach((v, i) => chart.data.datasets[i].data.push(v));
    chart.update();
}


// ---- Sky view ----
// Standard one-letter constellation codes (as in RINEX) for compact labels.
const SYSTEMS = {
    GPS:     { color: '#29b6f6', code: 'G' },
    GLONASS: { color: '#ef5350', code: 'R' },
    Galileo: { color: '#ab47bc', code: 'E' },
    BeiDou:  { color: '#ffb300', code: 'C' },
    QZSS:    { color: '#26a69a', code: 'J' },
    SBAS:    { color: '#a1887f', code: 'S' },
    NavIC:   { color: '#ec407a', code: 'I' },
    Other:   { color: '#9e9e9e', code: '?' },
};
const systemInfo = (sys) => SYSTEMS[sys] || SYSTEMS.Other;

let snrChart;
let gpsDisabled = false;
let lastSats = [];

// Sky trails: recent positions of each satellite, kept only in this page (not on the device).
const TRAIL_MS = 30 * 60 * 1000;
const TRAIL_MAX_POINTS = 240;
const trails = new Map(); // "GPS-12" -> [{ el, az, t }]
let showTrails = localStorage.getItem('skyTrails') !== 'off';

function updateTrails(sats, now) {
    sats.forEach(s => {
        if (typeof s.el !== 'number' || typeof s.az !== 'number') return;
        const key = `${s.sys}-${s.prn}`;
        let trail = trails.get(key);
        if (!trail) trails.set(key, trail = []);
        const last = trail[trail.length - 1];
        // Positions are whole degrees, so most polls repeat the last point.
        if (!last || last.el !== s.el || last.az !== s.az) trail.push({ el: s.el, az: s.az, t: now });
        else last.t = now;
        if (trail.length > TRAIL_MAX_POINTS) trail.shift();
    });
    for (const [key, trail] of trails) {
        while (trail.length && now - trail[0].t > TRAIL_MS) trail.shift();
        if (!trail.length) trails.delete(key);
    }
}

function drawTrails(ctx, toXY, now) {
    ctx.lineWidth = 2;
    ctx.lineCap = 'round';
    ctx.setLineDash([]);
    for (const [key, trail] of trails) {
        if (trail.length < 2) continue;
        ctx.strokeStyle = systemInfo(key.slice(0, key.lastIndexOf('-'))).color;
        for (let i = 1; i < trail.length; i++) {
            // Older segments fade out
            ctx.globalAlpha = 0.1 + 0.5 * Math.max(0, 1 - (now - trail[i].t) / TRAIL_MS);
            const [x0, y0] = toXY(trail[i - 1].el, trail[i - 1].az);
            const [x1, y1] = toXY(trail[i].el, trail[i].az);
            ctx.beginPath();
            ctx.moveTo(x0, y0);
            ctx.lineTo(x1, y1);
            ctx.stroke();
        }
    }
    ctx.globalAlpha = 1;
}

// Constellation mix over time, from the same /gps-sky polls.
const MIX_MAX_POINTS = 150;
const mixHistory = { labels: [], used: {}, inView: {} };
let mixChart;
let mixMode = 'used';

function recordMix(sats, now) {
    const used = {}, inView = {};
    sats.forEach(s => {
        inView[s.sys] = (inView[s.sys] || 0) + 1;
        if (s.used) used[s.sys] = (used[s.sys] || 0) + 1;
    });
    const len = mixHistory.labels.length;
    // A constellation seen for the first time starts at 0 for earlier points.
    Object.keys(inView).forEach(sys => {
        if (!mixHistory.inView[sys]) {
            mixHistory.inView[sys] = new Array(len).fill(0);
            mixHistory.used[sys] = new Array(len).fill(0);
        }
    });
    mixHistory.labels.push(new Date(now));
    Object.keys(mixHistory.inView).forEach(sys => {
        mixHistory.inView[sys].push(inView[sys] || 0);
        mixHistory.used[sys].push(used[sys] || 0);
    });
    if (mixHistory.labels.length > MIX_MAX_POINTS) {
        mixHistory.labels.shift();
        Object.keys(mixHistory.inView).forEach(sys => {
            mixHistory.inView[sys].shift();
            mixHistory.used[sys].shift();
        });
    }
    renderMix();
}

function renderMix() {
    if (!mixChart) return;
    const series = mixHistory[mixMode];
    // Same order as the legend colors; Other last.
    const systems = Object.keys(SYSTEMS).filter(sys => series[sys]);
    mixChart.data.labels = mixHistory.labels;
    mixChart.data.datasets = systems.map((sys, i) => ({
        label: sys,
        data: series[sys],
        borderColor: systemInfo(sys).color,
        backgroundColor: systemInfo(sys).color + '66',
        borderWidth: 1.5,
        pointRadius: 0,
        stepped: true,
        fill: i === 0 ? 'origin' : '-1',
    }));
    mixChart.update();
}

function drawSkyPlot(sats) {
    const canvas = document.getElementById('skyPlot');
    if (!canvas) return;
    const size = Math.max(200, Math.min(canvas.parentElement.clientWidth, 420));
    const dpr = window.devicePixelRatio || 1;
    canvas.style.width = canvas.style.height = size + 'px';
    canvas.width = canvas.height = Math.round(size * dpr);
    const ctx = canvas.getContext('2d');
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, size, size);

    const cx = size / 2, cy = size / 2, R = size / 2 - 22;
    const muted = '#888888', grid = '#2e2e2e';
    ctx.font = '11px Roboto, system-ui, sans-serif';
    ctx.textAlign = 'center';
    ctx.textBaseline = 'middle';

    // Elevation rings: horizon, 30°, 60°
    ctx.strokeStyle = grid;
    ctx.lineWidth = 1;
    [0, 30, 60].forEach(el => {
        ctx.beginPath();
        ctx.arc(cx, cy, R * (90 - el) / 90, 0, 2 * Math.PI);
        ctx.stroke();
    });
    // Azimuth spokes every 30°
    for (let az = 0; az < 360; az += 30) {
        const a = az * Math.PI / 180;
        ctx.beginPath();
        ctx.moveTo(cx, cy);
        ctx.lineTo(cx + R * Math.sin(a), cy - R * Math.cos(a));
        ctx.stroke();
    }
    ctx.fillStyle = muted;
    [['N', 0], ['E', 90], ['S', 180], ['W', 270]].forEach(([label, az]) => {
        const a = az * Math.PI / 180;
        ctx.fillText(label, cx + (R + 12) * Math.sin(a), cy - (R + 12) * Math.cos(a));
    });
    ctx.fillText('30°', cx + 4, cy - R * 60 / 90 + 8);
    ctx.fillText('60°', cx + 4, cy - R * 30 / 90 + 8);

    const toXY = (el, az) => {
        const r = R * (90 - el) / 90, a = az * Math.PI / 180;
        return [cx + r * Math.sin(a), cy - r * Math.cos(a)];
    };
    if (showTrails) drawTrails(ctx, toXY, Date.now());

    const placed = sats.filter(s => typeof s.el === 'number' && typeof s.az === 'number');
    if (placed.length === 0) {
        ctx.fillStyle = muted;
        ctx.fillText(sats.length ? 'Waiting for satellite positions…' : 'No satellites in view', cx, cy);
        return;
    }

    // Untracked first, used last, so the satellites that matter are drawn on top.
    const rank = s => s.used ? 2 : s.snr > 0 ? 1 : 0;
    placed.sort((a, b) => rank(a) - rank(b));
    const dot = size < 300 ? 9 : 11;
    ctx.font = `bold ${dot < 10 ? 8 : 9}px Roboto, system-ui, sans-serif`;
    placed.forEach(s => {
        const { color } = systemInfo(s.sys);
        const [x, y] = toXY(s.el, s.az);
        ctx.beginPath();
        ctx.arc(x, y, dot, 0, 2 * Math.PI);
        ctx.lineWidth = 2;
        if (s.used) {
            ctx.fillStyle = color;
            ctx.fill();
            ctx.fillStyle = '#0f0f0f';
        } else if (s.snr > 0) {
            ctx.fillStyle = '#1a1a1a';
            ctx.fill();
            ctx.strokeStyle = color;
            ctx.setLineDash([]);
            ctx.stroke();
            ctx.fillStyle = color;
        } else {
            ctx.globalAlpha = 0.55;
            ctx.strokeStyle = color;
            ctx.setLineDash([3, 3]);
            ctx.stroke();
            ctx.setLineDash([]);
            ctx.fillStyle = color;
        }
        ctx.fillText(String(s.prn), x, y + 0.5);
        ctx.globalAlpha = 1;
    });
}

function updateSkyLegend(sats) {
    const bySystem = {};
    sats.forEach(s => {
        const e = bySystem[s.sys] || (bySystem[s.sys] = { used: 0, inView: 0 });
        e.inView++;
        if (s.used) e.used++;
    });
    const names = Object.keys(bySystem);
    setText('sky-summary', names.length
        ? names.map(n => `${n} ${bySystem[n].used}/${bySystem[n].inView}`).join(' · ') + '  (used / in view)'
        : 'No satellites in view');

    const legend = document.getElementById('sky-legend');
    if (!legend) return;
    legend.textContent = '';
    const item = (swatchClass, color, label) => {
        const span = document.createElement('span');
        const sw = document.createElement('span');
        sw.className = 'swatch ' + swatchClass;
        if (color) sw.style.background = color;
        span.append(sw, label);
        legend.append(span);
    };
    names.forEach(n => item('', systemInfo(n).color, `${n} (${systemInfo(n).code})`));
    item('used', null, 'used in fix');
    item('tracked', null, 'tracked, not used');
    item('untracked', null, 'in view, no signal');
}

function updateSnrChart(sats) {
    if (!snrChart) return;
    const bars = sats.filter(s => s.snr > 0 || s.used);
    snrChart.data.labels = bars.map(s => systemInfo(s.sys).code + String(s.prn).padStart(2, '0'));
    const ds = snrChart.data.datasets[0];
    ds.data = bars.map(s => s.snr);
    ds.backgroundColor = bars.map(s => systemInfo(s.sys).color + (s.used ? '' : '40'));
    ds.borderColor = bars.map(s => systemInfo(s.sys).color);
    snrChart.$sats = bars;
    snrChart.update();
}

async function fetchGpsSky() {
    if (gpsDisabled) return;
    let d;
    try {
        const response = await fetch('/gps-sky');
        if (!response.ok) return;
        d = await response.json();
    } catch (e) {
        return;
    }
    if (d.enabled === false) return;
    lastSats = d.satellites || [];
    const now = Date.now();
    updateTrails(lastSats, now);
    recordMix(lastSats, now);
    drawSkyPlot(lastSats);
    updateSkyLegend(lastSats);
    updateSnrChart(lastSats);
}


// ---- Obstruction map ----
let lastObstruction = null;

// 15 dB-Hz or less is red, 45 or more is green.
function snrColor(snr, alpha) {
    const t = Math.max(0, Math.min(1, (snr - 15) / 30));
    return `hsla(${Math.round(t * 120)}, ${t > 0.5 ? 60 : 78}%, ${t > 0.5 ? 42 : 50}%, ${alpha})`;
}

function drawObstructionMap(d) {
    const canvas = document.getElementById('obstPlot');
    if (!canvas) return;
    const size = Math.max(200, Math.min(canvas.parentElement.clientWidth, 420));
    const dpr = window.devicePixelRatio || 1;
    canvas.style.width = canvas.style.height = size + 'px';
    canvas.width = canvas.height = Math.round(size * dpr);
    const ctx = canvas.getContext('2d');
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, size, size);

    const cx = size / 2, cy = size / 2, R = size / 2 - 24;
    const radiusFor = el => R * (90 - el) / 90;
    // Canvas angle for a direction relative to the car (0 = ahead = up)
    const angleFor = rel => (rel - 90) * Math.PI / 180;

    // Cells
    if (d) {
        const step = d.stepDeg;
        for (let a = 0; a < d.azBins; a++) {
            for (let e = 0; e < d.elBins; e++) {
                const i = a * d.elBins + e;
                const snr = d.snr[i], n = d.n[i];
                if (snr === null || !n) continue;
                ctx.beginPath();
                ctx.arc(cx, cy, radiusFor(e * step), angleFor(a * step), angleFor((a + 1) * step));
                ctx.arc(cx, cy, radiusFor((e + 1) * step), angleFor((a + 1) * step), angleFor(a * step), true);
                ctx.closePath();
                // Fade cells with few readings so one bad second doesn't look certain.
                ctx.fillStyle = snrColor(snr, Math.min(0.9, 0.25 + n / 30));
                ctx.fill();
            }
        }
    }

    // Grid and labels on top
    const grid = '#3a3a3a', muted = '#888888';
    ctx.strokeStyle = grid;
    ctx.lineWidth = 1;
    [0, 30, 60].forEach(el => { ctx.beginPath(); ctx.arc(cx, cy, radiusFor(el), 0, 2 * Math.PI); ctx.stroke(); });
    for (let rel = 0; rel < 360; rel += 45) {
        ctx.beginPath();
        ctx.moveTo(cx, cy);
        ctx.lineTo(cx + R * Math.cos(angleFor(rel)), cy + R * Math.sin(angleFor(rel)));
        ctx.stroke();
    }
    ctx.font = '11px Roboto, system-ui, sans-serif';
    ctx.textAlign = 'center';
    ctx.textBaseline = 'middle';
    ctx.fillStyle = muted;
    [['Front', 0], ['Right', 90], ['Rear', 180], ['Left', 270]].forEach(([label, rel]) => {
        ctx.save();
        ctx.translate(cx + (R + 13) * Math.cos(angleFor(rel)), cy + (R + 13) * Math.sin(angleFor(rel)));
        if (rel === 90) ctx.rotate(Math.PI / 2);
        if (rel === 270) ctx.rotate(-Math.PI / 2);
        ctx.fillText(label, 0, 0);
        ctx.restore();
    });

    // Car marker pointing ahead
    ctx.fillStyle = '#e0e0e0';
    ctx.beginPath();
    ctx.moveTo(cx, cy - 9);
    ctx.lineTo(cx + 6, cy + 7);
    ctx.lineTo(cx, cy + 3);
    ctx.lineTo(cx - 6, cy + 7);
    ctx.closePath();
    ctx.fill();

    if (!d || !d.samples) {
        ctx.fillStyle = muted;
        ctx.fillText('No readings yet: drive to fill in', cx, cy + 26);
    }
}

async function fetchObstruction() {
    if (gpsDisabled) return;
    let d;
    try {
        const response = await fetch('/gps-obstruction');
        if (!response.ok) return;
        d = await response.json();
    } catch (e) {
        return;
    }
    lastObstruction = d;
    drawObstructionMap(d);
    const readings = `${(d.samples || 0).toLocaleString()} readings`;
    setText('obst-status', d.recording
        ? `Recording · ${readings}`
        : `Paused (records above ${d.minSpeed} ${d.speedUnit} with a fix) · ${readings}`,
        'obst-status' + (d.recording ? ' recording' : ''));
}

async function resetObstruction() {
    if (!confirm('Clear the obstruction map?')) return;
    try {
        const response = await fetch('/gps-obstruction/reset', { method: 'POST' });
        if (!response.ok) alert('Reset failed: ' + await response.text());
    } catch (e) {
        alert('Reset failed: ' + e);
    }
    fetchObstruction();
}

document.addEventListener('DOMContentLoaded', function () {
    // GPS charts: y-axes grow with the data instead of a fixed 0-100 range.
    const gpsOptions = (suggestedMax) => ({
        responsive: true,
        spanGaps: false,
        scales: {
            x: {
                type: 'time',
                time: { unit: 'second' },
                position: 'bottom',
                ticks: { autoSkip: true, maxTicksLimit: 10 }
            },
            y: { beginAtZero: true, min: 0, suggestedMax: suggestedMax }
        }
    });

    const ctxGpsSat = document.getElementById('gpsSatChart')?.getContext('2d');
    const ctxGpsHdop = document.getElementById('gpsHdopChart')?.getContext('2d');
    const ctxGpsSpeed = document.getElementById('gpsSpeedChart')?.getContext('2d');

    if (ctxGpsSat) {
        gpsSatChart = new Chart(ctxGpsSat, {
            type: 'line',
            data: { labels: [], datasets: [
                { label: 'Satellites used', data: [], borderColor: '#00c853', borderWidth: 2,
                  fill: true, backgroundColor: 'rgba(0, 200, 83, 0.25)', stepped: true },
                { label: 'Satellites in view', data: [], borderColor: '#90a4ae', borderWidth: 2,
                  fill: false, stepped: true, borderDash: [6, 4] }
            ] },
            options: gpsOptions(16)
        });
    }

    if (ctxGpsHdop) {
        gpsHdopChart = new Chart(ctxGpsHdop, {
            type: 'line',
            data: { labels: [], datasets: [{ label: 'HDOP (lower is better)', data: [], borderColor: '#ffb300', borderWidth: 2,
                fill: true, backgroundColor: 'rgba(255, 179, 0, 0.25)' }] },
            options: gpsOptions(5)
        });
    }

    if (ctxGpsSpeed) {
        gpsSpeedChart = new Chart(ctxGpsSpeed, {
            type: 'line',
            data: { labels: [], datasets: [{ label: 'Speed', data: [], borderColor: '#29b6f6', borderWidth: 2,
                fill: true, backgroundColor: 'rgba(41, 182, 246, 0.25)' }] },
            options: gpsOptions(60)
        });
    }


    const ctxScatter = document.getElementById('scatterPlot')?.getContext('2d');
    if (ctxScatter) {
        const meterAxis = (title) => ({
            type: 'linear', min: -5, max: 5, title: { display: true, text: title },
            ticks: { maxTicksLimit: 9, callback: (v, i, ticks) => {
                // The ends of a stretched axis fall between round values: no label there.
                const end = i === 0 || i === ticks.length - 1;
                return end && Math.abs(v * 2 - Math.round(v * 2)) > 1e-6 ? '' : `${Math.round(v * 10) / 10} m`;
            } }, grid: { color: 'rgba(255,255,255,0.08)' }
        });
        scatterChart = new Chart(ctxScatter, {
            type: 'scatter',
            data: { datasets: [{ label: 'Readings', data: [], pointRadius: 3,
                backgroundColor: 'rgba(41, 182, 246, 0.6)', borderWidth: 0 }] },
            options: {
                responsive: true,
                aspectRatio: 1,
                animation: false,
                plugins: {
                    legend: { display: false },
                    tooltip: { callbacks: { label: item =>
                        `${formatMeters(Math.abs(item.parsed.x))} ${item.parsed.x >= 0 ? 'east' : 'west'}, ` +
                        `${formatMeters(Math.abs(item.parsed.y))} ${item.parsed.y >= 0 ? 'north' : 'south'} of the average` } }
                },
                scales: { x: meterAxis('East (m)'), y: meterAxis('North (m)') }
            },
            plugins: [scatterCirclesPlugin]
        });
    }
    document.getElementById('scatterStart')?.addEventListener('click', toggleScatter);
    document.getElementById('scatterClear')?.addEventListener('click', clearScatter);

    const ctxSnr = document.getElementById('snrChart')?.getContext('2d');
    if (ctxSnr) {
        snrChart = new Chart(ctxSnr, {
            type: 'bar',
            data: { labels: [], datasets: [{ label: 'SNR (dB-Hz)', data: [], borderWidth: 1.5 }] },
            options: {
                responsive: true,
                animation: false,
                plugins: {
                    legend: { display: false },
                    tooltip: {
                        callbacks: {
                            title: items => {
                                const s = snrChart.$sats?.[items[0].dataIndex];
                                return s ? `${s.sys} ${s.prn}` : '';
                            },
                            label: item => {
                                const s = snrChart.$sats?.[item.dataIndex];
                                if (!s) return '';
                                const pos = typeof s.el === 'number' ? ` · elevation ${s.el}°, azimuth ${s.az}°` : '';
                                return `${s.snr} dB-Hz${pos} · ${s.used ? 'used in fix' : 'not used'}`;
                            }
                        }
                    }
                },
                scales: {
                    x: { ticks: { autoSkip: false, maxRotation: 90, font: { size: 10 } } },
                    y: { beginAtZero: true, min: 0, suggestedMax: 50, title: { display: true, text: 'SNR (dB-Hz)' } }
                }
            }
        });
    }

    const ctxMix = document.getElementById('gpsMixChart')?.getContext('2d');
    if (ctxMix) {
        const mixOptions = gpsOptions(12);
        mixOptions.animation = false;
        mixOptions.scales.y.stacked = true;
        mixOptions.interaction = { mode: 'index', intersect: false };
        mixOptions.plugins = { tooltip: { callbacks: {
            footer: items => `Total: ${items.reduce((sum, item) => sum + item.parsed.y, 0)}`
        } } };
        mixChart = new Chart(ctxMix, { type: 'line', data: { labels: [], datasets: [] }, options: mixOptions });
    }
    const mixSelect = document.getElementById('mixMode');
    if (mixSelect) {
        mixSelect.value = mixMode = localStorage.getItem('mixMode') === 'inView' ? 'inView' : 'used';
        mixSelect.addEventListener('change', () => {
            mixMode = mixSelect.value;
            localStorage.setItem('mixMode', mixMode);
            renderMix();
        });
    }
    const trailsBox = document.getElementById('skyTrails');
    if (trailsBox) {
        trailsBox.checked = showTrails;
        trailsBox.addEventListener('change', () => {
            showTrails = trailsBox.checked;
            localStorage.setItem('skyTrails', showTrails ? 'on' : 'off');
            drawSkyPlot(lastSats);
        });
    }

    window.addEventListener('resize', () => { drawSkyPlot(lastSats); drawObstructionMap(lastObstruction); });
    drawSkyPlot([]);
    drawObstructionMap(null);
    document.getElementById('obstReset')?.addEventListener('click', resetObstruction);

    fetchGpsInfo().then(fetchGpsSky);
    setInterval(fetchGpsInfo, 2000);
    setInterval(fetchGpsSky, 2000);
    fetchObstruction();
    setInterval(fetchObstruction, 5000);
});
