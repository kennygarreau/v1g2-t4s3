// Uploads use plain XMLHttpRequest (no jQuery), so this page works on the
// device's own hotspot without internet access.
// confirmText: asked before uploading; onDone: called after a successful upload.
function wireUpload(formId, url, progressId, confirmText, onDone) {
    const form = document.getElementById(formId);
    const progress = document.getElementById(progressId);
    if (!form || !progress) return;

    form.addEventListener('submit', function (e) {
        e.preventDefault();
        if (confirmText && !confirm(confirmText)) return;
        const submit = form.querySelector('input[type="submit"]');
        if (submit) submit.disabled = true;
        progress.textContent = 'Starting upload...';

        const xhr = new XMLHttpRequest();
        xhr.open('POST', url);

        xhr.upload.addEventListener('progress', function (evt) {
            if (evt.lengthComputable) {
                progress.textContent = 'Progress: ' + Math.round((evt.loaded / evt.total) * 100) + '%';
            }
        });

        xhr.addEventListener('load', function () {
            if (submit) submit.disabled = false;
            if (xhr.status >= 200 && xhr.status < 300) {
                // The device reports success or failure in the response text.
                progress.textContent = xhr.responseText || 'Upload complete.';
                if (onDone) onDone(xhr, progress, submit);
            } else {
                // Show the device's explanation when it sends one.
                progress.textContent = xhr.responseText || ('Upload failed (HTTP ' + xhr.status + '). Please try again.');
            }
        });

        xhr.addEventListener('error', function () {
            if (submit) submit.disabled = false;
            progress.textContent = 'Connection lost. If the device is rebooting, wait 10 seconds and reload this page.';
        });

        xhr.send(new FormData(form));
    });
}

// The device unpacks a web bundle after the upload (202 reply): ask until it is done.
function waitForBundle(xhr, progress, submit) {
    if (xhr.status !== 202) return;
    if (submit) submit.disabled = true;
    const started = Date.now();
    const check = async function () {
        try {
            const status = await (await fetch('/api/web-bundle-status', { cache: 'no-store' })).json();
            if (status.state === 'done' || status.state === 'failed') {
                progress.textContent = status.message;
                if (submit) submit.disabled = false;
                return;
            }
            if (status.state === 'installing') {
                progress.textContent = 'Installing web files... ' + (status.progress || 0) + '%';
            }
        } catch (e) {
            // busy or briefly unreachable: ask again
        }
        if (Date.now() - started > 300000) {  // a full install has taken 2 minutes
            progress.textContent = 'No answer from the display. Reload this page to check.';
            if (submit) submit.disabled = false;
            return;
        }
        setTimeout(check, 1000);
    };
    setTimeout(check, 1000);
}

// "12 lockouts on the display now."
async function showLockoutCount() {
    const label = document.getElementById('lockout_count');
    if (!label) return;
    try {
        const data = await (await fetch('/lockouts')).json();
        const n = (data.lockouts || []).length;
        label.textContent = n === 1 ? '1 lockout on the display now.' : n + ' lockouts on the display now.';
    } catch (e) {
        label.textContent = '';
    }
}

document.addEventListener('DOMContentLoaded', function () {
    // Name the download after today's date, e.g. lockouts-2026-12-04.bin.
    const backup = document.getElementById('lockout_backup');
    if (backup) {
        const d = new Date();
        const pad = n => String(n).padStart(2, '0');
        backup.download = 'lockouts-' + d.getFullYear() + '-' + pad(d.getMonth() + 1) + '-' + pad(d.getDate()) + '.bin';
    }
    showLockoutCount();
    wireUpload('lockout_restore_form', '/api/lockouts-restore', 'lockout_prg',
        'Replace every lockout on the display with the ones in this backup?', showLockoutCount);
    wireUpload('upload_form', '/updateFirmware', 'prg');
    wireUpload('upload_bundle_form', '/uploadWebBundle', 'bundle_prg', null, waitForBundle);
    wireUpload('upload_filesystem_form', '/updateFilesystem', 'fs_prg',
        'Flash a full filesystem image? This erases saved logs and lockouts. Download a lockout backup first.');
    wireUpload('upload_file_form', '/uploadFile', 'file_prg');
});
