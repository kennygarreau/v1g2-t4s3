let cpuChart, heapChart, heapFragChart, wifiChart, bleChart;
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
    setText('gps-receiver', `${passed.toLocaleString()} sentences, ${failed.toLocaleString()} checksum errors`,
        'value' + (errorShare > 0.01 ? ' gps-warn' : ''));

    const timestamp = Date.now();
    if (gpsSatChart) updateChartValues(gpsSatChart, timestamp, [used, inView > 0 ? inView : null]);
    if (gpsHdopChart) updateChartValues(gpsHdopChart, timestamp, [hasFix ? d.hdop : null]);
    if (gpsSpeedChart) {
        gpsSpeedChart.data.datasets[0].label = `Speed (${unit})`;
        updateChartValues(gpsSpeedChart, timestamp, [hasFix ? d.speed : null]);
    }
}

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

async function fetchSystemInfo() {
    const response = await fetch('/api/status');
    const data = await response.json();
    const timestamp = Date.now();

    const usedHeap = data.totalHeap - data.freeHeapInKB;
    const usedPsram = data.psram_total_kb - data.psram_free_kb;

    document.getElementById('cpu-freq').textContent = `${data.frequency} MHz`;
    document.getElementById('cpu-boardType').textContent = `${data.boardType}`;
    document.getElementById('cpu-cores').textContent = `${data.cpuCores}`;
    document.getElementById('uptime').textContent = formatUptime(data.uptime);
    document.getElementById('total-storage').textContent = `${data.fs_used_kb} / ${data.fs_total_kb} KB 
        (${((data.fs_used_kb / data.fs_total_kb) * 100).toFixed(1)}%)`;
    document.getElementById('total-heap').textContent = `${usedHeap} / ${data.totalHeap} KB
        (${((usedHeap / data.totalHeap) * 100).toFixed(1)}%)`;
    document.getElementById('total-psram').textContent = `${usedPsram} / ${data.psram_total_kb} KB
        (${((usedPsram / data.psram_total_kb) * 100).toFixed(1)}%)`;

    const heapUsage = (1 - data.freeHeapInKB / data.totalHeap) * 100;

    if (cpuChart) updateChart(cpuChart, timestamp, data.cpuBusy);
    if (heapChart) updateChart(heapChart, timestamp, heapUsage);
    if (heapFragChart) updateChart(heapFragChart, timestamp, data.heapFrag);
    if (wifiChart) updateChart(wifiChart, timestamp, data.wifiRSSI);
    if (bleChart) updateChart(bleChart, timestamp, data.bluetoothRSSI);
    if (batteryChart) updateChart(batteryChart, timestamp, data.batteryPercent);
}

function normalizeRSSI(rssi) {
    return Math.max(0, Math.min(100, (rssi + 100) * 2));
}

function updateChart(chart, timestamp, value) {

    if (chart.data.labels.length > 150) {
        chart.data.labels.shift();
        chart.data.datasets[0].data.shift();
    }
    chart.data.labels.push(new Date(timestamp));
    chart.data.datasets[0].data.push(value);
    chart.update();
}

function formatUptime(seconds) {
    const hours = Math.floor(seconds / 3600);
    const minutes = Math.floor((seconds % 3600) / 60);
    const secs = seconds % 60;

    if (hours > 0) {
        return `${hours}h ${minutes}m ${secs}s`;
    } else if (minutes > 0) {
        return `${minutes}m ${secs}s`;
    } else {
        return `${secs}s`;
    }
}

document.addEventListener('DOMContentLoaded', function () {

    const ctxCpu = document.getElementById('cpuChart')?.getContext('2d');
    const ctxHeap = document.getElementById('heapChart')?.getContext('2d');
    const ctxHeapFrag = document.getElementById('heapFragChart').getContext('2d');
    const ctxWifi = document.getElementById('wifiChart')?.getContext('2d');
    const ctxBle = document.getElementById('bleChart')?.getContext('2d');
    const ctxBattery = document.getElementById('batteryChart')?.getContext('2d');
    
    const chartOptions = {
        responsive: true,
        scales: {
            x: { 
                type: 'time', 
                time: { unit: 'second' },
                position: 'bottom', 
                ticks: { autoSkip: true, maxTicksLimit: 10 } 
            },
            y: { beginAtZero: true, min: 0, max: 100 }
        }
    };

    const rssiOptions = {
        responsive: true,
        scales: {
            x: { 
                type: 'time', 
                time: { unit: 'second' },
                position: 'bottom', 
                ticks: { autoSkip: true, maxTicksLimit: 10 } 
            },
            y: { beginAtZero: true, min: -120, max: -30 }
        }
    };
    
    if (ctxCpu) {
        cpuChart = new Chart(ctxCpu, {
            type: 'line',
            data: { labels: [], datasets: [{ label: 'CPU Usage %', data: [], borderColor: '#4caf50', borderWidth: 2, 
                fill: true, backgroundColor: 'rgba(76, 175, 80, 0.3)', }] },
            options: chartOptions
        });
    } else {
        console.error("cpuChart canvas not found.");
    }

    if (ctxHeap) {
        heapChart = new Chart(ctxHeap, {
            type: 'line',
            data: { labels: [], datasets: [{ label: 'Heap Usage %', data: [], borderColor: '#ff9800', borderWidth: 2, 
                fill: true, backgroundColor: 'rgba(255, 152, 0, 0.3)', }] },
            options: chartOptions
        });
    } else {
        console.error("heapChart canvas not found.");
    }

    if (ctxHeapFrag) {
        heapFragChart = new Chart(ctxHeapFrag, {
            type: 'line',
            data: { labels: [], datasets: [{ label: 'Heap Fragmentation %', data: [], borderColor: '#be29ec', borderWidth: 2, 
                fill: true, backgroundColor: 'rgba(190, 41, 236, 0.3)', }] },
            options: chartOptions
        });
    } else {
        console.error("heapFragChart canvas not found.");
    }

    if (ctxBle) {
        bleChart = new Chart(ctxBle, {
            type: 'line',
            data: { labels: [], datasets: [{ label: 'BLE Strength (dBm)', data: [], borderColor: '#2196f3', borderWidth: 2, 
                fill: true, backgroundColor: 'rgba(33, 150, 243, 0.3)', }] },
            options: rssiOptions
        });
    } else {
        console.error("bleChart canvas not found.");
    }

    if (ctxWifi) {
        wifiChart = new Chart(ctxWifi, {
            type: 'line',
            data: { labels: [], datasets: [{ label: 'Wi-Fi Strength (dBm)', data: [], borderColor: '#ff0000', borderWidth: 2, 
                fill: true, backgroundColor: 'rgba(255, 0, 0, 0.3)', }] },
            options: rssiOptions
        });
    } else {
        console.error("wifiChart canvas not found.");
    }

    if (ctxBattery) {
        batteryChart = new Chart(ctxBattery, {
            type: 'line',
            data: { labels: [], datasets: [{ label: 'Battery Percentage', data: [], borderColor: '#da954b', borderWidth: 2,
                fill: true, backgroundColor: 'rgba(237, 189, 16, 0.3)', }] },
            options: chartOptions
        });
    }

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

    fetchSystemInfo();
    setInterval(fetchSystemInfo, 2000);
    fetchGpsInfo();
    setInterval(fetchGpsInfo, 2000);
});