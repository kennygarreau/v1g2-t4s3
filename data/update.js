// Uploads use plain XMLHttpRequest (no jQuery), so this page works on the
// device's own hotspot without internet access.
function wireUpload(formId, url, progressId) {
    const form = document.getElementById(formId);
    const progress = document.getElementById(progressId);
    if (!form || !progress) return;

    form.addEventListener('submit', function (e) {
        e.preventDefault();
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

document.addEventListener('DOMContentLoaded', function () {
    wireUpload('upload_form', '/updateFirmware', 'prg');
    wireUpload('upload_filesystem_form', '/updateFilesystem', 'fs_prg');
    wireUpload('upload_file_form', '/uploadFile', 'file_prg');
});
