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

// Screenshot format: see screen_layout.cpp. Returns the pixels, and for a preview where everything is.
function decodeScreenshot(buf) {
    const dv = new DataView(buf);
    if (buf.byteLength < 10 || String.fromCharCode(dv.getUint8(0), dv.getUint8(1), dv.getUint8(2), dv.getUint8(3)) !== 'V1SS') {
        throw new Error('not a screenshot');
    }
    const w = dv.getUint16(4, true), h = dv.getUint16(6, true), flags = dv.getUint8(8), swapped = flags & 1;
    const img = new ImageData(w, h);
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
    let boxes = null;
    if ((flags & 2) && o + 6 <= buf.byteLength &&
        String.fromCharCode(dv.getUint8(o), dv.getUint8(o + 1), dv.getUint8(o + 2), dv.getUint8(o + 3)) === 'BOXS') {
        const len = dv.getUint16(o + 4, true);
        boxes = JSON.parse(new TextDecoder().decode(new Uint8Array(buf, o + 6, len)));
    }
    return { img, w, h, boxes };
}

// ---- moving things on the preview ----
//
// A preview comes with where each element is: n (element), k (a series in it: bars, rows, rowArrows),
// p (the element it's inside), x and y (its current setting), s (shows), a (x1, y1, x2, y2 on the screen).
// Dragging one adds the distance to its x and y in the editor (in "elements", or "portrait" -> "elements"
// for a portrait preview) and previews the editor again. LVGL adds x and y the same way whatever the
// align, so the distance on the screen is the change in the setting.

let shot = null;      // what the canvas shows: {img, w, h, boxes, source}; source: 'editor', {layout, label} or null
let selected = null;  // boxId() of the selected element
let drag = null;      // {box, from, dx, dy}
const undoStack = []; // editor texts before each move
let previewTimer = 0;

function boxId(b) { return b.k ? b.n + '.' + b.k : b.n; }
function boxLabel(b) { return b.k ? b.n + ' ' + b.k : b.n; }
function findBox(id) { return shot && shot.boxes ? shot.boxes.find(b => boxId(b) === id) : null; }

function showShot(decoded, source, status) {
    shot = Object.assign(decoded, { source });
    const canvas = $('screen');
    canvas.width = shot.w;
    canvas.height = shot.h;
    if (shot.boxes && !findBox(selected)) selected = null;
    fillElementSelect();
    render();
    $('shotStatus').textContent = status;
}

function render() {
    if (!shot) return;
    const canvas = $('screen');
    const ctx = canvas.getContext('2d');
    ctx.putImageData(shot.img, 0, 0);
    if (!shot.boxes) return;
    const px = canvas.width / (canvas.getBoundingClientRect().width || canvas.width);  // one screen pixel
    if (drag && (drag.dx || drag.dy)) {
        const [x1, y1, x2, y2] = drag.box.a;
        ctx.putImageData(shot.img, drag.dx, drag.dy, x1, y1, x2 - x1 + 1, y2 - y1 + 1);
    }
    const accent = getComputedStyle(document.body).getPropertyValue('--accent').trim() || '#4ade80';
    const outline = (b, dx, dy) => ctx.strokeRect(b.a[0] + dx + px / 2, b.a[1] + dy + px / 2,
                                                  b.a[2] - b.a[0] + 1 - px, b.a[3] - b.a[1] + 1 - px);
    if ($('outlines').checked) {
        ctx.setLineDash([4 * px, 3 * px]);
        ctx.lineWidth = px;
        ctx.strokeStyle = 'rgba(160, 160, 160, 0.55)';
        shot.boxes.forEach(b => { if (b.s && boxId(b) !== selected) outline(b, 0, 0); });
    }
    const sel = findBox(selected);
    if (sel && sel.s) {
        const dx = drag && drag.box === sel ? drag.dx : 0, dy = drag && drag.box === sel ? drag.dy : 0;
        ctx.setLineDash([]);
        ctx.lineWidth = 2 * px;
        ctx.strokeStyle = accent;
        outline(sel, dx, dy);
        const text = `${boxLabel(sel)}  x ${sel.x + dx}, y ${sel.y + dy}`;
        ctx.font = `${Math.round(13 * px)}px sans-serif`;
        const tw = ctx.measureText(text).width + 8 * px, th = 18 * px;
        let tx = Math.min(Math.max(0, sel.a[0] + dx), canvas.width - tw);
        let ty = sel.a[1] + dy - th - 2 * px;
        if (ty < 0) ty = sel.a[3] + dy + 2 * px;
        ctx.fillStyle = accent;
        ctx.fillRect(tx, ty, tw, th);
        ctx.fillStyle = '#000';
        ctx.fillText(text, tx + 4 * px, ty + th - 5 * px);
    }
}

function fillElementSelect() {
    const select = $('elementSelect');
    select.innerHTML = '';
    select.add(new Option(shot && shot.boxes ? 'Select an element…' : 'Preview a layout to move things', ''));
    if (shot && shot.boxes) {
        shot.boxes.forEach(b => select.add(new Option(
            (b.p ? '\u2003' : '') + boxLabel(b) + (b.s ? '' : ' (not shown)'), boxId(b))));
    }
    select.value = selected || '';
    select.disabled = !(shot && shot.boxes);
    updateSelInfo();
}

function updateSelInfo() {
    const b = findBox(selected);
    $('selInfo').textContent = b
        ? `${boxLabel(b)}: x ${b.x}, y ${b.y}${b.p ? ' (inside ' + b.p + ')' : ''}. Drag it, or arrow keys (Shift: 10 px).`
        : (shot && shot.boxes ? 'Click an element to select it, then drag it.' : '');
    $('undoBtn').disabled = undoStack.length === 0;
}

function canvasPoint(ev) {
    const canvas = $('screen'), r = canvas.getBoundingClientRect();
    return { x: (ev.clientX - r.left) * canvas.width / r.width, y: (ev.clientY - r.top) * canvas.height / r.height };
}

function inside(b, p) { return b.s && p.x >= b.a[0] && p.x <= b.a[2] + 1 && p.y >= b.a[1] && p.y <= b.a[3] + 1; }

// The selected element if the point is on it (so a container can be dragged by its children too), else the
// smallest one there (a label before the container it's in).
function boxAt(p) {
    const sel = findBox(selected);
    if (sel && inside(sel, p)) return sel;
    let best = null, bestArea = Infinity;
    for (const b of shot.boxes) {
        if (!inside(b, p)) continue;
        const area = (b.a[2] - b.a[0] + 1) * (b.a[3] - b.a[1] + 1);
        if (area < bestArea) { best = b; bestArea = area; }
    }
    return best;
}

// The layout to change: the editor's, or a copy of the previewed one put in the editor.
function editableLayout() {
    const editor = $('layoutJson');
    if (shot.source === 'editor') {
        try {
            const layout = JSON.parse(editor.value || '{}');
            if (layout && typeof layout === 'object' && !Array.isArray(layout)) return layout;
            throw new Error('a layout is a JSON object');
        } catch (e) {
            showMessages($('saveMessages'), ['Can\'t move it: the editor isn\'t a valid layout (' + e.message + ').']);
            return null;
        }
    }
    const layout = JSON.parse(JSON.stringify(shot.source.layout || {}));
    showMessages($('saveMessages'), [], [], `Moving things in a copy of ${shot.source.label} in the editor. ` +
        'Save and Apply to use it as your Custom layout; Undo puts the editor back.');
    return layout;
}

function objectAt(parent, key) {
    if (!parent[key] || typeof parent[key] !== 'object' || Array.isArray(parent[key])) parent[key] = {};
    return parent[key];
}

function moveBox(b, dx, dy) {
    if (!dx && !dy) return;
    const layout = editableLayout();
    if (!layout) return;
    const portrait = shot.h > shot.w;
    const section = objectAt(portrait ? objectAt(layout, 'portrait') : layout, 'elements');
    let setting = objectAt(section, b.n);
    if (b.k) setting = objectAt(setting, b.k);
    setting.x = b.x + dx;
    setting.y = b.y + dy;

    undoStack.push($('layoutJson').value);
    if (undoStack.length > 50) undoStack.shift();
    $('layoutJson').value = JSON.stringify(layout, null, 2);
    // Until the new preview comes, show the move on this one.
    b.x += dx;
    b.y += dy;
    if (b.a) { b.a[0] += dx; b.a[2] += dx; b.a[1] += dy; b.a[3] += dy; }
    if (shot.source !== 'editor') {
        shot.source = 'editor';
        lastPreview = editorPreviewer();
    }
    updateSelInfo();
    clearTimeout(previewTimer);
    previewTimer = setTimeout(() => lastPreview && lastPreview(), 250);
}

function undoMove() {
    if (!undoStack.length) return;
    $('layoutJson').value = undoStack.pop();
    updateSelInfo();
    previewEditor();
}

function setupDragging() {
    const canvas = $('screen');
    canvas.addEventListener('pointerdown', ev => {
        if (!shot || !shot.boxes) return;
        const p = canvasPoint(ev);
        const b = boxAt(p);
        selected = b ? boxId(b) : null;
        $('elementSelect').value = selected || '';
        updateSelInfo();
        if (b) {
            drag = { box: b, from: p, dx: 0, dy: 0 };
            canvas.setPointerCapture(ev.pointerId);
            ev.preventDefault();
        }
        canvas.focus();
        render();
    });
    canvas.addEventListener('pointermove', ev => {
        if (!shot || !shot.boxes) return;
        const p = canvasPoint(ev);
        if (!drag) {
            canvas.style.cursor = boxAt(p) ? 'move' : 'default';
            return;
        }
        drag.dx = Math.round(p.x - drag.from.x);
        drag.dy = Math.round(p.y - drag.from.y);
        render();
    });
    const drop = () => {
        if (!drag) return;
        const { box, dx, dy } = drag;
        drag = null;
        moveBox(box, dx, dy);
        render();
    };
    canvas.addEventListener('pointerup', drop);
    canvas.addEventListener('pointercancel', () => { drag = null; render(); });
    canvas.addEventListener('keydown', ev => {
        if ((ev.ctrlKey || ev.metaKey) && ev.key === 'z') { ev.preventDefault(); undoMove(); return; }
        const step = ev.shiftKey ? 10 : 1;
        const d = { ArrowLeft: [-step, 0], ArrowRight: [step, 0], ArrowUp: [0, -step], ArrowDown: [0, step] }[ev.key];
        const b = findBox(selected);
        if (!d || !b || drag) return;
        ev.preventDefault();
        moveBox(b, d[0], d[1]);
        render();
    });
    $('elementSelect').addEventListener('change', () => {
        selected = $('elementSelect').value || null;
        updateSelInfo();
        render();
        canvas.focus();
    });
    $('outlines').addEventListener('change', render);
    $('undoBtn').addEventListener('click', undoMove);
    window.addEventListener('resize', render);
}

// Waits for the screenshot the display is taking (POST /api/screenshot or /api/layout-preview) and draws it.
async function fetchShot(status, source) {
    for (let i = 0; i < 30; i++) {
        await sleep(i === 0 ? 150 : 250);
        const r = await fetch('/api/screenshot', { cache: 'no-store' });
        if (r.status === 202) continue;
        if (!r.ok) throw new Error('the display answered ' + r.status);
        return { decoded: decodeScreenshot(await r.arrayBuffer()), status, source };
    }
    throw new Error('timed out');
}

let shotSeq = 0;  // a newer request wins

async function showDisplay() {
    const seq = ++shotSeq;
    $('shotStatus').textContent = 'Taking a screenshot…';
    try {
        await fetch('/api/screenshot', { method: 'POST' });
        const got = await fetchShot('The display, ' + new Date().toLocaleTimeString() + '.', null);
        if (seq === shotSeq) showShot(got.decoded, got.source, got.status);
    } catch (e) {
        if (seq === shotSeq) $('shotStatus').textContent = 'Screenshot failed: ' + e.message;
    }
}

// what: {id} or {layout}; label says what it is; source: what dragging changes ('editor' or {layout, label}).
async function preview(what, label, messagesEl, source) {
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
        if (seq !== shotSeq) return;
        const got = await fetchShot('Preview: ' + label + ', ' + orientation + '.', source);
        if (seq === shotSeq) showShot(got.decoded, got.source, got.status);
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
    const label = select.options[select.selectedIndex].text;
    const preset = state.presets.find(p => p.id === id);
    const layout = id === 'custom' ? state.custom : (preset && preset.layout);
    lastPreview = () => preview({ id }, label, null, { layout, label });
    lastPreview();
}

// Previews whatever is in the editor when it runs.
function editorPreviewer() {
    return () => {
        let layout;
        try {
            layout = JSON.parse($('layoutJson').value || '{}');
        } catch (e) {
            showMessages($('saveMessages'), ['Not valid JSON: ' + e.message]);
            return;
        }
        preview({ layout }, 'the editor (not saved)', $('saveMessages'), 'editor');
    };
}

function previewEditor() {
    lastPreview = editorPreviewer();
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

    setupDragging();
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

    // Buttons that replace the editor's text can be undone too.
    const replaceEditor = (text) => {
        if ($('layoutJson').value !== text) undoStack.push($('layoutJson').value);
        $('layoutJson').value = text;
        updateSelInfo();
    };

    $('standardBtn').addEventListener('click', () => {
        if (state && state.standard) replaceEditor(JSON.stringify(state.standard, null, 2));
    });
    $('loadBtn').addEventListener('click', () => {
        if (state && state.custom) replaceEditor(JSON.stringify(state.custom, null, 2));
        else showMessages($('saveMessages'), ['No custom layout is saved yet.']);
    });

    $('exampleBtn').addEventListener('click', () => {
        replaceEditor(JSON.stringify(EXAMPLE, null, 2));
    });
});
