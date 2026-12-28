// Date and 24-hour time, e.g. "12/4/2026, 09:36:12" (dialogs and the CSV).
function fullDate(ts) {
    return new Date(ts * 1000).toLocaleString([], { hourCycle: 'h23' });
}

// Heading in degrees and as a compass point, e.g. "14° N"; "N/A" when there is none.
function formatCourse(degrees) {
    if (degrees == null || degrees === '' || isNaN(Number(degrees))) return 'N/A';
    const deg = Math.round(Number(degrees)) % 360;
    const points = ['N', 'NE', 'E', 'SE', 'S', 'SW', 'W', 'NW'];
    return `${deg}° ${points[Math.round(deg / 45) % 8]}`;
}

let lockoutData = [];

document.addEventListener("DOMContentLoaded", function () {
    const filterAuto = document.getElementById("filter-auto");
    const filterManual = document.getElementById("filter-manual");
    const filterX = document.getElementById("filter-x");
    const filterK = document.getElementById("filter-k");
    const filterKa = document.getElementById("filter-ka");
    const filterLaser = document.getElementById("filter-laser");
    const filterLearning = document.getElementById("filter-learning");
  
    function filterTable() {
      const rows = document.querySelectorAll('#lockoutTable tbody tr[data-lat]');
  
      rows.forEach(row => {
        const isLearning = row.classList.contains('learning');
        const isAuto = row.classList.contains('auto') && !isLearning;
        const isManual = row.classList.contains('manual');
        const kaBand = row.classList.contains('Ka');
        const kBand = row.classList.contains('K');
        const xBand = row.classList.contains('X');
        const laserBand = row.classList.contains('Laser');
  
        // Sources still being learned show only with "Show learning", whatever Auto says.
        const matchesType = (filterAuto.checked && isAuto) || (filterManual.checked && isManual) ||
                            (filterLearning.checked && isLearning);
        const matchesBand = (filterK.checked && kBand) || (filterKa.checked && kaBand) || (filterX.checked && xBand) || (filterLaser.checked && laserBand);
  
        if (matchesType && matchesBand) {
          row.style.display = ''; // Show
        } else {
          row.style.display = 'none'; // Hide
        }
      });
    }
  
    filterAuto.addEventListener('change', filterTable);
    filterManual.addEventListener('change', filterTable);
    filterX.addEventListener('change', filterTable);
    filterK.addEventListener('change', filterTable);
    filterKa.addEventListener('change', filterTable);
    filterLaser.addEventListener('change', filterTable);
    filterLearning.addEventListener('change', filterTable);
    window.applyLockoutFilters = filterTable;
  
    filterTable();
  });

document.addEventListener("DOMContentLoaded", function () {

    async function fetchLockouts() {
        try {
            const response = await fetch('/lockouts');
            const data = await response.json();
            console.log("Fetched lockouts:", data);
            
            if (data.lockouts && Array.isArray(data.lockouts)) {
                lockoutData = data.lockouts.map(entry => ({
                    ...entry,
                    band: entry.band || getBandFromFrequency(entry.freq)
                }));
                lockoutsLoaded = true;
                renderLockouts();
            } else {
                console.error("Invalid JSON structure: 'lockouts' field missing or not an array");
            }
    
        } catch (error) {
            console.error("Failed to fetch lockouts:", error);
        }
    }

    function getBandFromFrequency(freq) {
        freq = Number(freq);

        if (freq >= 10000 && freq <= 11000) return "X";
        if (freq >= 24000 && freq <= 25000) return "K";
        if (freq >= 33000 && freq <= 36000) return "Ka";

        console.warn(`Unknown frequency: ${freq}`);
        return "Unknown";
    }

    // Redrawn when the lockouts arrive and when the settings do (passes to learn and forget).
    let lockoutsLoaded = false;
    function renderLockouts() {
        if (!lockoutsLoaded) return;  // the settings arrived first
        populateLockoutTable(lockoutData);
        const learning = lockoutData.filter(isLearning).length;
        document.getElementById("learning-count").textContent = learning ? `(${learning})` : "";
        if (window.applyLockoutFilters) window.applyLockoutFilters();
    }
    window.renderLockouts = renderLockouts;

    // Auto, not active yet: a source heard on fewer passes than Passes to Learn.
    function isLearning(entry) { return !entry.type && !entry.act; }

    function typeLabel(entry) {
        const s = window.lockoutLearnSettings || {};
        if (entry.type) return "Manual";
        if (!entry.act) return s.required ? `Learning ${entry.cnt}/${s.required}` : "Learning";
        if (!entry.quiet) return "Auto";
        const note = s.forget ? `${entry.quiet} of ${s.forget} quiet passes`
                              : `${entry.quiet} quiet ${entry.quiet === 1 ? "pass" : "passes"}`;
        return `Auto<div class="cell-note">${note}</div>`;
    }

    function populateLockoutTable(lockoutData) {
        const tableBody = document.querySelector("#lockoutTable tbody");
        tableBody.innerHTML = "";

        if (!lockoutData.length) {
            const row = document.createElement("tr");
            const cell = document.createElement("td");
            cell.colSpan = document.querySelectorAll("#lockoutTable thead th").length;
            cell.style.textAlign = "center";
            cell.textContent = "No lockouts saved yet.";
            row.appendChild(cell);
            tableBody.appendChild(row);
            return;
        }
    
        lockoutData.forEach(entry => {
            const row = document.createElement("tr");
            
            row.setAttribute("data-lat", entry.lat.toFixed(6));
            row.setAttribute("data-lng", entry.lon.toFixed(6));
            row.classList.add(entry.type ? "manual" : "auto");
            if (isLearning(entry)) row.classList.add("learning");
            const canKeep = !entry.type && entry.act;
            row.classList.add(entry.band ? entry.band : "Unknown");
            
            row.innerHTML = `
                <td>${formatDate(entry.ts)}</td>
                <td>${entry.last ? formatDate(entry.last) : "N/A"}</td>
                <td>${typeLabel(entry)}</td>
                <td>${entry.lat.toFixed(5)}, ${entry.lon.toFixed(5)}</td>
                <td>${directionName(entry.dir)}</td>
                <td>${entry.band}</td>
                <td>${entry.band === "Laser" ? "-" : (entry.freq || "N/A")}</td>
                <td>${entry.spd ? `${entry.spd} mph` : "N/A"}</td>
                <td>${entry.str ? `${entry.str} bars` : "N/A"}</td>
                <td>${entry.cnt}</td>
                <td>${formatCourse(entry.course)}</td>
                <td>${entry.act ? "Active" : "Learning"}</td>
                <td class="lockout-actions">${canKeep ? `<button class="btn btn-ghost lockout-keep" title="Make it a manual lockout, which is never forgotten">Keep</button>` : ""}<button class="btn btn-ghost lockout-delete">Delete</button></td>
            `;
            if (canKeep) {
                row.querySelector('.lockout-keep').addEventListener('click', (event) => {
                    event.stopPropagation();
                    keepLockout(entry);
                });
            }
            row.querySelector('.lockout-delete').addEventListener('click', (event) => {
                event.stopPropagation(); // not a click on the row, which opens the map
                deleteLockout(entry);
            });
    
            tableBody.appendChild(row);
        });
    }
    
    // Short date over 24-hour time for the table, e.g. "12/4/26" / "09:36".
    function formatDate(ts) {
        const d = new Date(ts * 1000);
        const date = d.toLocaleDateString([], { year: '2-digit', month: 'numeric', day: 'numeric' });
        const time = d.toLocaleTimeString([], { hour: '2-digit', minute: '2-digit', hourCycle: 'h23' });
        return `<span class="nowrap">${date}</span><br><span class="nowrap">${time}</span>`;
    }

    function directionName(dir) {
        return { 1: "Front", 2: "Side", 3: "Rear" }[dir] || "N/A";
    }

    async function keepLockout(entry) {
        const what = entry.band === "Laser" ? "Laser" : `${entry.band} ${entry.freq} MHz`;
        if (!confirm(`Keep the ${what} auto lockout as a manual lockout? It will no longer be forgotten when the source is gone.`)) return;
        try {
            const response = await fetch('/lockouts/keep', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ id: entry.id, ts: entry.ts }),
            });
            const result = await response.json().catch(() => ({}));
            if (!response.ok) alert('Could not keep the lockout: ' + (result.error || `HTTP ${response.status}`));
        } catch (error) {
            alert('Could not keep the lockout');
        }
        fetchLockouts();
    }

    async function deleteLockout(entry) {
        const what = entry.band === "Laser" ? "Laser" : `${entry.band} ${entry.freq} MHz`;
        if (!confirm(`Delete the ${what} lockout from ${fullDate(entry.ts)}?`)) return;
        try {
            const response = await fetch('/lockouts/delete', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ id: entry.id, ts: entry.ts }),
            });
            const result = await response.json().catch(() => ({}));
            if (!response.ok) alert('Could not delete the lockout: ' + (result.error || `HTTP ${response.status}`));
        } catch (error) {
            alert('Could not delete the lockout');
        }
        fetchLockouts();
    }

    addRowClickHandlers();
    window.onload = fetchLockouts;

    function exportToCSV() {
        if (!lockoutData || !lockoutData.length) {
            console.error("No lockout data available to export.");
            return;
        }
    
        let csvContent = "data:text/csv;charset=utf-8,";
        csvContent += "Added,Last Heard,Latitude,Longitude,Type,Band,Frequency,Direction,Speed,Strength,Counter,Quiet Passes,Course,Status\n"; // Header row
    
        lockoutData.forEach(entry => {
            const row = [
                entry.ts ? `"${fullDate(entry.ts)}"` : "N/A",
                entry.last ? `"${fullDate(entry.last)}"` : "N/A",
                entry.lat?.toFixed(6) || "N/A",
                entry.lon?.toFixed(6) || "N/A",
                entry.type ? "Manual" : (entry.act ? "Auto" : "Learning"),
                entry.band || "N/A",
                entry.freq || "N/A",
                directionName(entry.dir),
                entry.spd ? `${entry.spd} mph` : "N/A",
                entry.str ? `${entry.str} bars` : "N/A",
                entry.cnt,
                entry.quiet || 0,
                entry.course != null ? `${entry.course}°` : "N/A",
                entry.act ? "Active" : "Learning"
            ].join(",");
            
            csvContent += row + "\n";
        });
    
        const encodedUri = encodeURI(csvContent);
        const link = document.createElement("a");
        link.setAttribute("href", encodedUri);
        link.setAttribute("download", "lockouts.csv");
        document.body.appendChild(link);
        link.click();
        document.body.removeChild(link);
    }
    

    function addRowClickHandlers() {
        const tableBody = document.querySelector('#lockoutTable tbody');
    
        tableBody.addEventListener('click', function(event) {
            const row = event.target.closest('tr');
            if (!row || !row.hasAttribute('data-lat') || row.classList.contains('map-row')) return;
    
            const lat = parseFloat(row.getAttribute('data-lat'));
            const lng = parseFloat(row.getAttribute('data-lng'));
            
            console.log("Latitude:", lat, "Longitude:", lng);
    
            let mapRow = row.nextSibling;
    
            // style.css hides .map-row unless it is also .expanded (shared with the Logs page).
            if (mapRow && mapRow.classList.contains("map-row")) {
                mapRow.classList.toggle("expanded");
                return;
            }
    
            mapRow = document.createElement("tr");
            mapRow.classList.add("map-row", "expanded");
            const mapCell = document.createElement("td");
            mapCell.colSpan = row.cells.length; // Span across all columns
    
            const mapContainer = document.createElement('div');
            mapContainer.classList.add('map-container');
            mapContainer.style.height = "300px";
            mapContainer.style.width = "100%";
            mapContainer.style.marginTop = "10px";
    
            mapCell.appendChild(mapContainer);
            mapRow.appendChild(mapCell);
            row.parentNode.insertBefore(mapRow, row.nextSibling);
            
            const map = L.map(mapContainer).setView([lat, lng], 17);
    
            L.tileLayer('https://{s}.tile.openstreetmap.org/{z}/{x}/{y}.png', {
                attribution: '&copy; <a href="https://www.openstreetmap.org/copyright">OpenStreetMap</a> contributors'
            }).addTo(map);
    
            L.marker([lat, lng]).addTo(map);

            // The area this lockout covers: the current Lockout Radius around the saved point.
            const radius = window.lockoutRadius || 800;
            const color = window.lockoutColor || '#9d4edd';
            const area = L.circle([lat, lng], {
                color: color,
                fillColor: color,
                fillOpacity: 0.15,
                radius: radius
            }).addTo(map);
            area.bindTooltip(`${radius} m`, { permanent: true, direction: "center" });
    
            setTimeout(() => {
                map.invalidateSize();
                map.fitBounds(area.getBounds());  // once the map has its real size
            }, 100);
        });
    }

    document.getElementById("exportCSV").addEventListener("click", exportToCSV);
    
});

// ---- Lockout settings form ----
// Form field id -> /lockout-settings and /updateLockoutSettings key
const LOCKOUT_SETTING_FIELDS = {
    enableLockouts:  { key: 'autoLockoutsEnabled', type: 'bool' },
    setLockoutColor: { key: 'setLockoutColor',     type: 'bool' },
    learnKa:         { key: 'learnKa',             type: 'bool' },
    minBarThreshold: { key: 'lockoutThreshold',    type: 'int' },
    learnMinutes:    { key: 'lockoutLearnMinutes', type: 'int' },
    learnKeepDays:   { key: 'learnKeepDays',       type: 'int' },
    inactiveTime:    { key: 'inactiveTime',        type: 'int' },
    forgetPasses:    { key: 'quietPassesToForget', type: 'int' },
    requiredAlerts:  { key: 'requiredAlertCount',  type: 'int' },
    radius:          { key: 'lockoutRadius',       type: 'int' },
    freqTolerance:   { key: 'lockoutFreqTolerance', type: 'int' },
};

document.addEventListener('DOMContentLoaded', () => {
    const form = document.getElementById('settingsForm');
    if (!form) return;

    const bandBoxes = [...document.querySelectorAll('#lockoutBands input[type="checkbox"]')];
    const colorInput = document.getElementById('lockoutColor');

    async function loadLockoutSettings() {
        try {
            const response = await fetch('/lockout-settings');
            if (!response.ok) throw new Error(`HTTP ${response.status}`);
            const settings = await response.json();
            if (settings.lockoutBands !== undefined) {
                bandBoxes.forEach(box => { box.checked = (settings.lockoutBands & Number(box.dataset.bit)) !== 0; });
            }
            if (colorInput && settings.lockoutColor !== undefined) {
                colorInput.value = '#' + Number(settings.lockoutColor).toString(16).padStart(6, '0');
                window.lockoutColor = colorInput.value;
            }
            if (settings.lockoutRadius !== undefined) window.lockoutRadius = Number(settings.lockoutRadius);
            window.lockoutLearnSettings = {
                required: Number(settings.requiredAlertCount) || 0,
                forget: Number(settings.quietPassesToForget) || 0,
            };
            if (window.renderLockouts) window.renderLockouts();
            for (const [id, { key }] of Object.entries(LOCKOUT_SETTING_FIELDS)) {
                const select = document.getElementById(id);
                if (!select || settings[key] === undefined) continue;
                const value = String(settings[key]);
                // A stored value the menu doesn't list (set some other way) is still shown.
                if (![...select.options].some(o => o.value === value)) {
                    select.add(new Option(`${value} (current)`, value));
                }
                select.value = value;
            }
        } catch (error) {
            console.error('Failed to load lockout settings:', error);
        }
    }

    form.addEventListener('submit', async (event) => {
        event.preventDefault();
        const body = {};
        for (const [id, { key, type }] of Object.entries(LOCKOUT_SETTING_FIELDS)) {
            const select = document.getElementById(id);
            if (!select || select.disabled) continue;
            body[key] = type === 'bool' ? select.value === 'true' : parseInt(select.value, 10);
        }
        body.lockoutBands = bandBoxes.reduce((bits, box) => box.checked ? bits | Number(box.dataset.bit) : bits, 0);
        if (colorInput) body.lockoutColor = colorInput.value;
        try {
            const response = await fetch('/updateLockoutSettings', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify(body),
            });
            const result = await response.json().catch(() => ({}));
            if (!response.ok) {
                alert('Error saving lockout settings: ' + (result.error || `HTTP ${response.status}`));
                return;
            }
            alert('Lockout settings saved');
            loadLockoutSettings();
        } catch (error) {
            console.error('Error:', error);
            alert('Error saving lockout settings');
        }
    });

    loadLockoutSettings();
});
