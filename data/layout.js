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

async function takeScreenshot() {
    const status = $('shotStatus');
    status.textContent = 'Taking a screenshot…';
    try {
        await fetch('/api/screenshot', { method: 'POST' });
        for (let i = 0; i < 30; i++) {
            await sleep(i === 0 ? 300 : 500);
            const r = await fetch('/api/screenshot', { cache: 'no-store' });
            if (r.status === 202) continue;
            if (!r.ok) throw new Error('the display answered ' + r.status);
            const buf = await r.arrayBuffer();
            drawScreenshot(buf);
            status.textContent = 'Taken ' + new Date().toLocaleTimeString() + ' (' + Math.round(buf.byteLength / 1024) + ' KB).';
            return;
        }
        throw new Error('timed out');
    } catch (e) {
        status.textContent = 'Screenshot failed: ' + e.message;
    }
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
            await sleep(400);
            takeScreenshot();
        }
        return reply.ok;
    } catch (e) {
        showMessages(messagesEl, ['Request failed: ' + e.message]);
        return false;
    }
}

document.addEventListener('DOMContentLoaded', () => {
    loadState().then(takeScreenshot).catch(e => showMessages($('useMessages'), ['Could not load layouts: ' + e.message]));

    $('shotBtn').addEventListener('click', takeScreenshot);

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
