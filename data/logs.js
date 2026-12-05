// Logs page: recent alerts (a chosen number of hours) and the saved daily log files.
// The device keeps new alerts in memory and appends them to /logs/<day>.jsonl every
// 2 minutes; <day> is days since 1970 (UTC). Recent alerts read the last two day files
// plus /api/buffer, so alerts from the last two minutes show up too.

const DIRECTIONS = { 1: 'Front', 2: 'Side', 3: 'Rear' };
const LASER_FREQ = 3012;      // the log stores laser as this frequency
const RECENT_KEY = 'logs.recentHours';

let currentLogFile = null;
const rowEntries = {};       // row id -> log entry, for the map
const activeMaps = {};       // row id -> Leaflet map

// Heading in degrees and as a compass point, e.g. "14° N"; "N/A" when there is none.
function formatCourse(degrees) {
    if (degrees == null || degrees === '' || isNaN(Number(degrees))) return 'N/A';
    const deg = Math.round(Number(degrees)) % 360;
    const points = ['N', 'NE', 'E', 'SE', 'S', 'SW', 'W', 'NW'];
    return `${deg}° ${points[Math.round(deg / 45) % 8]}`;
}

function bandTitle(freq) {
    if (freq === LASER_FREQ) return 'Laser Alert';
    if (freq >= 10000 && freq <= 11000) return 'X-Band Alert';
    if (freq >= 23000 && freq <= 25000) return 'K-Band Alert';
    if (freq >= 33000 && freq <= 37000) return 'Ka-Band Alert';
    return 'Radar Alert';
}

function describe(entry) {
    const freq = Number(entry.freq);
    return {
        date: new Date(entry.ts * 1000).toLocaleString([], { hourCycle: 'h23' }),  // 24-hour time
        lat: typeof entry.lat === 'number' ? entry.lat : 0,
        lon: typeof entry.lon === 'number' ? entry.lon : 0,
        title: bandTitle(freq),
        freq: freq === LASER_FREQ ? 'Laser' : `${entry.freq} MHz`,
        course: formatCourse(entry.crs),  // log entries store the heading as "crs"
        dir: DIRECTIONS[Number(entry.dir)] || entry.dir || 'N/A',
        speed: `${entry.spd || 0} mph`,
        strength: entry.str || 0,
    };
}

// Table rows for a list of entries: each entry row is followed by a hidden map row.
function renderRows(tbody, entries, prefix, emptyText) {
    removeMaps(prefix);
    if (!entries.length) {
        tbody.innerHTML = `<tr><td colspan="8" class="empty-state">${emptyText}</td></tr>`;
        return;
    }
    tbody.innerHTML = entries.map((entry, index) => {
        const rowId = `${prefix}-${index}`;
        rowEntries[rowId] = entry;
        const d = describe(entry);
        return `
            <tr class="clickable" data-row="${rowId}">
                <td><span class="expand-icon" id="icon-${rowId}">▶</span>${d.date}</td>
                <td>${d.lat.toFixed(6)}</td>
                <td>${d.lon.toFixed(6)}</td>
                <td>${d.speed}</td>
                <td>${d.course}</td>
                <td>${d.freq}</td>
                <td>${d.strength}</td>
                <td>${d.dir}</td>
            </tr>
            <tr class="map-row" id="map-${rowId}">
                <td colspan="8" style="padding: 0;">
                    <div class="map-wrapper"><div id="leaflet-${rowId}" class="entry-map"></div></div>
                </td>
            </tr>`;
    }).join('');
}

function removeMaps(prefix) {
    for (const rowId of Object.keys(activeMaps)) {
        if (!rowId.startsWith(prefix + '-')) continue;
        activeMaps[rowId].remove();
        delete activeMaps[rowId];
    }
    for (const rowId of Object.keys(rowEntries)) {
        if (rowId.startsWith(prefix + '-')) delete rowEntries[rowId];
    }
}

function toggleEntryMap(rowId) {
    const mapRow = document.getElementById('map-' + rowId);
    const wrapper = mapRow && mapRow.querySelector('.map-wrapper');
    const icon = document.getElementById('icon-' + rowId);
    const entry = rowEntries[rowId];
    if (!wrapper || !entry) return;

    if (wrapper.classList.contains('expanded')) {
        [mapRow, wrapper, icon].forEach(el => el.classList.remove('expanded'));
        if (activeMaps[rowId]) {
            activeMaps[rowId].remove();
            delete activeMaps[rowId];
        }
        return;
    }

    [mapRow, wrapper, icon].forEach(el => el.classList.add('expanded'));
    // Build the map once its container is visible.
    setTimeout(() => {
        const mapDiv = document.getElementById('leaflet-' + rowId);
        if (!mapDiv || activeMaps[rowId]) return;
        const d = describe(entry);
        const map = L.map(mapDiv, { center: [d.lat, d.lon], zoom: 16, zoomControl: true });
        L.tileLayer('https://{s}.tile.openstreetmap.org/{z}/{x}/{y}.png', {
            maxZoom: 19,
            attribution: '© OpenStreetMap'
        }).addTo(map);
        L.marker([d.lat, d.lon]).addTo(map).bindPopup(`
            <div style="background-color: #4CAF50; color: white; padding: 8px; border-radius: 4px;">
                <strong>${d.title}</strong><br>
                Time: ${d.date}<br>
                Location: ${d.lat.toFixed(6)}, ${d.lon.toFixed(6)}<br>
                Speed: ${d.speed}<br>
                Course: ${d.course}<br>
                Frequency: ${d.freq}<br>
                Strength: ${d.strength}<br>
                Direction: ${d.dir}
            </div>`).openPopup();
        activeMaps[rowId] = map;
        setTimeout(() => map.invalidateSize(), 100);
        setTimeout(() => map.invalidateSize(), 400);
    }, 350);
}

// One table click handler for both tables: the rows are rebuilt, the tables are not.
function handleRowClick(event) {
    const row = event.target.closest('tr[data-row]');
    if (row) toggleEntryMap(row.dataset.row);
}

function parseLines(text) {
    const entries = [];
    for (const line of text.split('\n')) {
        if (!line.trim()) continue;
        try {
            entries.push(JSON.parse(line));
        } catch (e) {
            console.error('Skipping unreadable log line:', line);
        }
    }
    return entries;
}

// ---- Recent alerts ----

async function fetchDayFile(day) {
    try {
        const res = await fetch(`/api/logs/${day}.jsonl`);
        return res.ok ? parseLines(await res.text()) : [];  // 404: no alerts that day
    } catch (e) {
        return [];
    }
}

async function fetchUnsaved() {
    try {
        const res = await fetch('/api/buffer');
        return res.ok ? (await res.json()).entries || [] : [];
    } catch (e) {
        return [];
    }
}

async function loadRecent() {
    const select = document.getElementById('recent-window');
    const hours = Number(select.value);
    const tbody = document.getElementById('recent-tbody');
    const nowSec = Math.floor(Date.now() / 1000);
    const since = nowSec - hours * 3600;
    const today = Math.floor(nowSec / 86400);

    // A 2-minute save may land between these requests; the key below drops the copy.
    const [yesterdayEntries, todayEntries, unsaved] = await Promise.all([
        fetchDayFile(today - 1), fetchDayFile(today), fetchUnsaved()
    ]);
    const seen = new Set();
    const entries = [...yesterdayEntries, ...todayEntries, ...unsaved]
        .filter(entry => entry.ts >= since)
        .filter(entry => {
            const key = `${entry.ts}/${entry.freq}`;
            if (seen.has(key)) return false;
            seen.add(key);
            return true;
        })
        .sort((a, b) => b.ts - a.ts);

    const label = select.options[select.selectedIndex].text.toLowerCase();
    renderRows(tbody, entries, 'recent', `No alerts in the ${label}.`);
}

// ---- Saved files ----

// "20791.jsonl" -> "Fri, Dec 4, 2026" (files are per UTC day)
function fileDate(name) {
    const day = parseInt(name, 10);
    if (isNaN(day)) return name;
    return new Date(day * 86400000).toLocaleDateString([], {
        weekday: 'short', month: 'short', day: 'numeric', year: 'numeric', timeZone: 'UTC'
    });
}

async function loadFileList() {
    const container = document.getElementById('file-list');
    try {
        const res = await fetch('/api/logs');
        const data = await res.json();
        if (!data.files.length) {
            container.innerHTML = '<p style="padding: 20px; color: var(--text-muted);">No log files yet</p>';
            return;
        }
        container.innerHTML = data.files
            .sort((a, b) => parseInt(b.name, 10) - parseInt(a.name, 10))
            .map(f => `
                <div class="file-item" data-file="${f.name}">
                    <div class="file-name">${fileDate(f.name)}</div>
                    <div class="file-meta">${f.name} • ${f.entries} entries • ${(f.size / 1024).toFixed(1)} KB</div>
                </div>`).join('');
    } catch (e) {
        container.innerHTML = '<p style="padding: 20px; color: var(--text-muted);">Could not load the log files</p>';
    }
}

async function loadStorage() {
    try {
        const data = await (await fetch('/api/status')).json();
        document.getElementById('fs-used').textContent =
            `Storage used: ${data.fs_used_kb} / ${data.fs_total_kb} KB`;
    } catch (e) {
        // leave it blank
    }
}

// ---- How long logs are kept ----

async function loadKeepDays() {
    const select = document.getElementById('keep-days');
    try {
        const data = await (await fetch('/api/log-settings')).json();
        select.value = String(data.keepDays);
        select.dataset.saved = select.value;
    } catch (e) {
        select.disabled = true;
    }
}

async function saveKeepDays() {
    const select = document.getElementById('keep-days');
    const days = Number(select.value);
    const saved = Number(select.dataset.saved);  // 0 = forever
    // A shorter period deletes logs right away: ask first.
    const shorter = days > 0 && (saved === 0 || days < saved);
    if (shorter && !confirm(`Delete saved logs older than ${select.options[select.selectedIndex].text}?`)) {
        select.value = select.dataset.saved;
        return;
    }
    try {
        const res = await fetch('/api/log-settings', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({ keepDays: days }),
        });
        if (!res.ok) throw new Error(`HTTP ${res.status}`);
        select.dataset.saved = select.value;
    } catch (e) {
        alert('Could not save the setting: ' + e.message);
        select.value = select.dataset.saved;
    }
    loadFileList();
    loadStorage();
}

async function viewLog(filename) {
    currentLogFile = filename;
    document.getElementById('current-file').textContent = `${fileDate(filename)} (${filename})`;
    document.getElementById('log-viewer').classList.remove('hidden');
    const tbody = document.getElementById('log-tbody');
    try {
        const res = await fetch('/api/logs/' + filename);
        renderRows(tbody, parseLines(await res.text()), 'log', 'This file has no entries.');
    } catch (err) {
        console.error('Failed to load log file:', err);
    }
}

function closeLogViewer() {
    removeMaps('log');
    document.getElementById('log-viewer').classList.add('hidden');
    currentLogFile = null;
}

async function deleteCurrentLog() {
    if (!currentLogFile || !confirm('Delete ' + currentLogFile + '?')) return;
    await fetch('/api/logs/' + currentLogFile, { method: 'DELETE' });
    closeLogViewer();
    loadFileList();
    loadStorage();
    loadRecent();
}

document.addEventListener('DOMContentLoaded', () => {
    const select = document.getElementById('recent-window');
    const saved = localStorage.getItem(RECENT_KEY);
    if (saved && [...select.options].some(o => o.value === saved)) select.value = saved;
    select.addEventListener('change', () => {
        localStorage.setItem(RECENT_KEY, select.value);
        loadRecent();
    });
    document.getElementById('recent-refresh').addEventListener('click', loadRecent);
    document.getElementById('keep-days').addEventListener('change', saveKeepDays);
    document.getElementById('recent-tbody').addEventListener('click', handleRowClick);
    document.getElementById('log-tbody').addEventListener('click', handleRowClick);
    document.getElementById('file-list').addEventListener('click', event => {
        const item = event.target.closest('[data-file]');
        if (item) viewLog(item.dataset.file);
    });

    loadRecent();
    loadFileList();
    loadStorage();
    loadKeepDays();
});
