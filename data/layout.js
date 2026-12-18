// Layout page: choose a screen layout, edit the custom one, preview the display. API in web.cpp,
// format in screen_layout.cpp.

const ELEMENTS = {
    frequency:     { what: 'Priority alert frequency (or LASER)', inside: 'screen' },
    statusIcons:   { what: 'Bluetooth, Wi-Fi, GPS and mute icons, a row from right to left', inside: 'screen', extra: 'gap (space between icons, negative overlaps), iconScale' },
    photoType:     { what: 'Photo radar type', inside: 'screen' },
    photoIcon:     { what: 'Camera icon for photo radar', inside: 'screen' },
    modeName:      { what: 'V1 mode name', inside: 'screen' },
    modeLetter:    { what: 'V1 mode letter (Use Default V1 Mode Display on)', inside: 'screen' },
    customFreqDot: { what: 'Dot after the mode letter: custom sweeps on', inside: 'screen' },
    alertTable:    { what: 'Alert table: the other alerts', inside: 'screen', extra: 'rows (font, x, y, dx, dy), rowArrows (scale, x, y, dx, dy)' },
    signalBars:    { what: 'Signal strength bars', inside: 'screen', extra: 'bars (w, h, x, y, dx, dy); bar 0 is the weakest' },
    arrows:        { what: 'Direction arrows', inside: 'screen' },
    arrowFront:    { what: 'Front arrow', inside: 'arrows' },
    arrowSide:     { what: 'Side arrow', inside: 'arrows' },
    arrowRear:     { what: 'Rear arrow', inside: 'arrows' },
    bandInfo:      { what: 'Bogey counter and band labels', inside: 'screen' },
    bogeyCount:    { what: 'Bogey counter', inside: 'bandInfo' },
    bandKa:        { what: 'KA label', inside: 'bandInfo' },
    bandK:         { what: 'K label', inside: 'bandInfo' },
    bandX:         { what: 'X label', inside: 'bandInfo' },
};

const EXAMPLE = {
    version: 1,
    name: 'Example',
    elements: {
        frequency: { font: 'alarmclock_96', y: 356 },
        alertTable: { visible: false },
        signalBars: { x: 430, y: 100, w: 150, bars: { w: 120 } },
    },
};

let state = null;

function $(id) { return document.getElementById(id); }
function sleep(ms) { return new Promise(r => setTimeout(r, ms)); }

function showMessages(el, errors, warnings, ok) {
    el.innerHTML = '';
    const add = (text, cls) => {
        const d = document.createElement('div');
        d.className = cls;
        d.textContent = text;
        el.appendChild(d);
    };
    (errors || []).forEach(e => add(e, 'msg-error'));
    if (warnings && warnings.length) {
        add('Skipped:', 'msg-warn');
        warnings.forEach(w => add('• ' + w, 'msg-warn'));
    }
    if (ok) add(ok, 'msg-ok');
}

async function loadState() {
    const r = await fetch('/api/layout', { cache: 'no-store' });
    state = await r.json();

    const select = $('layoutSelect');
    select.innerHTML = '';
    state.presets.forEach(p => select.add(new Option(p.name, p.id)));
    select.add(new Option(state.custom ? 'Custom' : 'Custom (none saved yet)', 'custom'));
    select.value = state.active;
    if (!loadState.done) {
        $('orientation').value = state.orientation === 'portrait' ? 'portrait' : 'landscape';
        loadState.done = true;
    }
    updateOrientationNote();

    if (!$('layoutJson').value.trim()) {
        $('layoutJson').value = state.custom ? JSON.stringify(state.custom, null, 2) : '';
    }

    const std = (state.standard && state.standard.elements) || {};
    const rows = $('elementRows');
    rows.innerHTML = '';
    Object.keys(ELEMENTS).forEach(name => {
        const info = ELEMENTS[name];
        const tr = document.createElement('tr');
        const values = std[name] ? Object.keys(std[name])
            .filter(k => typeof std[name][k] !== 'object')
            .map(k => `${k} ${std[name][k]}`).join(', ') : '';
        const cells = [name, info.what, info.inside, values + (info.extra ? '; ' + info.extra : '')];
        cells.forEach((text, i) => {
            const td = document.createElement('td');
            if (i === 0) { const c = document.createElement('code'); c.textContent = text; td.appendChild(c); }
            else td.textContent = text;
            tr.appendChild(td);
        });
        rows.appendChild(tr);
    });

    const fonts = $('fontRows');
    fonts.innerHTML = '';
    state.fonts.forEach(f => {
        const tr = document.createElement('tr');
        [f.name, f.lineHeight + ' px', f.fullAscii ? 'All' : 'Digits, A-Z, . / : only (the big numbers)'].forEach((text, i) => {
            const td = document.createElement('td');
            if (i === 0) { const c = document.createElement('code'); c.textContent = text; td.appendChild(c); }
            else td.textContent = text;
            tr.appendChild(td);
        });
        fonts.appendChild(tr);
    });
}

// Screenshot format: see screen_layout.cpp.
function drawScreenshot(buf) {
    const dv = new DataView(buf);
    if (buf.byteLength < 10 || String.fromCharCode(dv.getUint8(0), dv.getUint8(1), dv.getUint8(2), dv.getUint8(3)) !== 'V1SS') {
        throw new Error('not a screenshot');
    }
    const w = dv.getUint16(4, true), h = dv.getUint16(6, true), swapped = dv.getUint8(8) & 1;
    const canvas = $('screen');
    canvas.width = w;
    canvas.height = h;
    const ctx = canvas.getContext('2d');
    const img = ctx.createImageData(w, h);
    const out = img.data;
    let o = 10, p = 0;
    const put = (v) => {
        if (swapped) v = ((v & 0xff) << 8) | (v >> 8);
        out[p++] = (((v >> 11) & 0x1f) * 527 + 23) >> 6;
        out[p++] = (((v >> 5) & 0x3f) * 259 + 33) >> 6;
        out[p++] = ((v & 0x1f) * 527 + 23) >> 6;
        out[p++] = 255;
    };
    while (o < buf.byteLength && p < out.length) {
        const c = dv.getUint8(o++);
        if (c & 0x80) {
            const v = dv.getUint16(o, true); o += 2;
            for (let n = (c & 0x7f) + 2; n > 0 && p < out.length; n--) put(v);
        } else {
            for (let n = c + 1; n > 0 && p < out.length; n--) { put(dv.getUint16(o, true)); o += 2; }
        }
    }
    ctx.putImageData(img, 0, 0);
}

// Waits for the screenshot the display is taking (POST /api/screenshot or /api/layout-preview) and draws it.
async function fetchShot(what) {
    const status = $('shotStatus');
    for (let i = 0; i < 30; i++) {
        await sleep(i === 0 ? 250 : 400);
        const r = await fetch('/api/screenshot', { cache: 'no-store' });
        if (r.status === 202) continue;
        if (!r.ok) throw new Error('the display answered ' + r.status);
        drawScreenshot(await r.arrayBuffer());
        status.textContent = what;
        return;
    }
    throw new Error('timed out');
}

let shotSeq = 0;  // a newer request wins

async function showDisplay() {
    const seq = ++shotSeq;
    $('shotStatus').textContent = 'Taking a screenshot…';
    try {
        await fetch('/api/screenshot', { method: 'POST' });
        if (seq === shotSeq) await fetchShot('The display, ' + new Date().toLocaleTimeString() + '.');
    } catch (e) {
        if (seq === shotSeq) $('shotStatus').textContent = 'Screenshot failed: ' + e.message;
    }
}

// what: {id} or {layout}; label says what it is.
async function preview(what, label, messagesEl) {
    const seq = ++shotSeq;
    const orientation = $('orientation').value;
    $('shotStatus').textContent = 'Drawing the preview…';
    try {
        const r = await fetch('/api/layout-preview', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify(Object.assign({ orientation }, what)),
        });
        const reply = await r.json();
        if (messagesEl) showMessages(messagesEl, reply.errors, reply.warnings);
        if (!reply.ok) throw new Error((reply.errors || []).join('; '));
        if (seq === shotSeq) await fetchShot('Preview: ' + label + ', ' + orientation + '.');
    } catch (e) {
        if (seq === shotSeq) $('shotStatus').textContent = 'Preview failed: ' + e.message;
    }
}

let lastPreview = null;  // redrawn when the orientation changes

// Screen Orientation values (Configuration page): 0 landscape, plug at the bottom; 1 portrait, plug on the
// left; 2 landscape, plug on top; 3 portrait, plug on the right. Rotating keeps the same pair.
const ROTATED = { 0: 1, 1: 0, 2: 3, 3: 2 };
const PLUG = { 0: 'plug at the bottom', 1: 'plug on the left', 2: 'plug on top', 3: 'plug on the right' };

// The preview can show either orientation, but the display uses the one its Screen Orientation is set to.
function updateOrientationNote() {
    const want = $('orientation').value, have = state && state.orientation;
    const note = $('orientNote');
    note.hidden = !have || want === have;
    if (note.hidden) return;
    const target = ROTATED[state.displayOrientation] ?? (want === 'portrait' ? 1 : 0);
    $('orientText').textContent = `The display is in ${have}, so Use This Layout changes its ${have} ` +
        `arrangement. To see the ${want} one on the display, rotate it: the display restarts, about 15 seconds.`;
    $('rotateBtn').textContent = `Rotate Display to ${want === 'portrait' ? 'Portrait' : 'Landscape'} (${PLUG[target]})`;
    $('rotateBtn').dataset.target = target;
}

async function rotateDisplay() {
    const want = $('orientation').value;
    const target = Number($('rotateBtn').dataset.target);
    if (!confirm(`Rotate the display to ${want} (${PLUG[target]})? It restarts.`)) return;
    $('rotateBtn').disabled = true;
    $('orientText').textContent = 'Rotating: the display is restarting…';
    try {
        const r = await fetch('/updateSettings', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({ displayOrientation: target }),
        });
        if (!r.ok) throw new Error('the display answered ' + r.status);
        await sleep(5000);
        for (let i = 0; i < 40; i++) {
            try {
                const s = await (await fetch('/api/layout', { cache: 'no-store' })).json();
                if (s.orientation === want) {
                    await loadState();
                    showMessages($('useMessages'), [], [], `The display is in ${want} now.`);
                    lastPreview = null;
                    showDisplay();
                    return;
                }
            } catch (e) { /* still restarting */ }
            await sleep(1500);
        }
        throw new Error('it did not come back in ' + want + ' within a minute');
    } catch (e) {
        $('orientText').textContent = 'Rotating failed: ' + e.message;
    } finally {
        $('rotateBtn').disabled = false;
    }
}

function previewSelected() {
    const select = $('layoutSelect');
    const id = select.value;
    if (id === 'custom' && !state.custom) {
        $('shotStatus').textContent = 'No custom layout is saved yet.';
        return;
    }
    lastPreview = () => preview({ id }, select.options[select.selectedIndex].text, null);
    lastPreview();
}

function previewEditor() {
    let layout;
    try {
        layout = JSON.parse($('layoutJson').value || '{}');
    } catch (e) {
        showMessages($('saveMessages'), ['Not valid JSON: ' + e.message]);
        return;
    }
    lastPreview = () => preview({ layout }, 'the editor (not saved)', $('saveMessages'));
    lastPreview();
}

async function postLayout(body, messagesEl, okText) {
    try {
        const r = await fetch('/api/layout', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify(body),
        });
        const reply = await r.json();
        showMessages(messagesEl, reply.errors, reply.warnings, reply.ok ? okText : '');
        if (reply.ok) {
            await loadState();
            previewSelected();
        }
        return reply.ok;
    } catch (e) {
        showMessages(messagesEl, ['Request failed: ' + e.message]);
        return false;
    }
}

document.addEventListener('DOMContentLoaded', () => {
    loadState().then(previewSelected).catch(e => showMessages($('useMessages'), ['Could not load layouts: ' + e.message]));

    $('shotBtn').addEventListener('click', () => { lastPreview = null; showDisplay(); });
    $('layoutSelect').addEventListener('change', previewSelected);
    $('orientation').addEventListener('change', () => {
        updateOrientationNote();
        if (lastPreview) lastPreview(); else showDisplay();
    });
    $('rotateBtn').addEventListener('click', rotateDisplay);
    $('previewBtn').addEventListener('click', previewEditor);

    $('useBtn').addEventListener('click', () => {
        const id = $('layoutSelect').value;
        postLayout({ active: id }, $('useMessages'), 'Applied.');
    });

    $('saveBtn').addEventListener('click', () => {
        let layout;
        try {
            layout = JSON.parse($('layoutJson').value || '{}');
        } catch (e) {
            showMessages($('saveMessages'), ['Not valid JSON: ' + e.message]);
            return;
        }
        postLayout({ active: 'custom', layout }, $('saveMessages'), 'Saved and applied.');
    });

    $('standardBtn').addEventListener('click', () => {
        if (state && state.standard) $('layoutJson').value = JSON.stringify(state.standard, null, 2);
    });

    $('loadBtn').addEventListener('click', () => {
        $('layoutJson').value = state && state.custom ? JSON.stringify(state.custom, null, 2) : '';
        if (!state || !state.custom) showMessages($('saveMessages'), ['No custom layout is saved yet.']);
    });

    $('exampleBtn').addEventListener('click', () => {
        $('layoutJson').value = JSON.stringify(EXAMPLE, null, 2);
    });
});
