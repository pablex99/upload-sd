#include <Arduino.h>
#include <SD.h>
#include <SPI.h>
#include <WebServer.h>
#include <WiFi.h>

constexpr int SD_CS_PIN = 33;
constexpr int SD_SCK_PIN = 25;
constexpr int SD_MOSI_PIN = 26;
constexpr int SD_MISO_PIN = 34;
constexpr uint32_t SD_SPI_HZ = 4000000;

#include "wifi_config.h"
constexpr uint32_t REQUIRED_SAMPLE_RATE = 44100;

WebServer uploadServer(80);
File uploadTempFile;
bool sdInitialized = false;

String uploadStatus = "Idle";
bool uploadInProgress = false;
uint32_t uploadTotalBytes = 0;
uint32_t uploadWrittenBytes = 0;
String uploadTargetPath = "/sample.wav";
String uploadTempPath = "/sample.tmp";
bool uploadRejected = false;

uint32_t readLE32(File &f) {
  uint8_t b[4] = {0, 0, 0, 0};
  if (f.read(b, 4) != 4) {
    return 0;
  }
  return static_cast<uint32_t>(b[0]) |
         (static_cast<uint32_t>(b[1]) << 8) |
         (static_cast<uint32_t>(b[2]) << 16) |
         (static_cast<uint32_t>(b[3]) << 24);
}

uint16_t readLE16(File &f) {
  uint8_t b[2] = {0, 0};
  if (f.read(b, 2) != 2) {
    return 0;
  }
  return static_cast<uint16_t>(b[0]) | (static_cast<uint16_t>(b[1]) << 8);
}

String jsonEscape(const String &in) {
  String out;
  out.reserve(in.length() + 8);
  for (size_t i = 0; i < in.length(); ++i) {
    char c = in.charAt(i);
    if (c == '\\') {
      out += "\\\\";
    } else if (c == '"') {
      out += "\\\"";
    } else if (c == '\n') {
      out += "\\n";
    } else if (c == '\r') {
      out += "\\r";
    } else {
      out += c;
    }
  }
  return out;
}

bool initSdCard() {
  SPI.begin(SD_SCK_PIN, SD_MISO_PIN, SD_MOSI_PIN, SD_CS_PIN);
  pinMode(SD_CS_PIN, OUTPUT);
  digitalWrite(SD_CS_PIN, HIGH);
  if (!SD.begin(SD_CS_PIN, SPI, SD_SPI_HZ)) {
    Serial.println("SD init failed");
    return false;
  }
  return true;
}

bool hasWavExtension(const String &name) {
  String lower = name;
  lower.toLowerCase();
  return lower.endsWith(".wav");
}

String sanitizeFilename(const String &raw) {
  String base = raw;
  int slash = base.lastIndexOf('/');
  int backslash = base.lastIndexOf('\\');
  int cut = slash > backslash ? slash : backslash;
  if (cut >= 0) {
    base = base.substring(cut + 1);
  }

  String safe;
  safe.reserve(base.length());
  for (size_t i = 0; i < base.length(); ++i) {
    char c = base.charAt(i);
    bool ok = (c >= 'a' && c <= 'z') ||
              (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') ||
              c == '_' || c == '-' || c == '.';
    if (ok) {
      safe += c;
    } else if (c == ' ') {
      safe += '_';
    }
  }

  while (safe.startsWith(".")) {
    safe.remove(0, 1);
  }

  if (safe.length() > 64) {
    safe = safe.substring(0, 64);
  }

  return safe;
}

String stripLeadingSlash(const String &path) {
  if (path.startsWith("/")) {
    return path.substring(1);
  }
  return path;
}

bool parseWavHeader(File &f, uint8_t &channels, uint32_t &rateHz, uint16_t &bitsPerSample, uint32_t &dataBytes) {
  channels = 0;
  rateHz = 0;
  bitsPerSample = 0;
  dataBytes = 0;

  char riff[4];
  if (f.read(reinterpret_cast<uint8_t *>(riff), 4) != 4 || strncmp(riff, "RIFF", 4) != 0) {
    return false;
  }

  (void)readLE32(f);

  char wave[4];
  if (f.read(reinterpret_cast<uint8_t *>(wave), 4) != 4 || strncmp(wave, "WAVE", 4) != 0) {
    return false;
  }

  bool gotFmt = false;
  bool gotData = false;
  uint16_t audioFormat = 0;

  while (f.available()) {
    char chunkId[4];
    if (f.read(reinterpret_cast<uint8_t *>(chunkId), 4) != 4) {
      break;
    }

    uint32_t chunkSize = readLE32(f);
    uint32_t dataStart = f.position();

    if (strncmp(chunkId, "fmt ", 4) == 0) {
      if (chunkSize < 16) {
        return false;
      }
      audioFormat = readLE16(f);
      channels = static_cast<uint8_t>(readLE16(f));
      rateHz = readLE32(f);
      (void)readLE32(f);
      (void)readLE16(f);
      bitsPerSample = readLE16(f);
      gotFmt = true;
    } else if (strncmp(chunkId, "data", 4) == 0) {
      dataBytes = chunkSize;
      gotData = true;
      break;
    }

    // WAV chunks are word-aligned.
    uint32_t nextPos = dataStart + chunkSize + (chunkSize & 0x01);
    f.seek(nextPos);
  }

  bool pcmClassic = (audioFormat == 1);
  bool pcmExtensible = (audioFormat == 0xFFFE);

  return gotFmt && gotData && (pcmClassic || pcmExtensible) &&
         ((channels == 1) || (channels == 2)) && (bitsPerSample == 16);
}

String getUploadPageHtml() {
  String ip = WiFi.softAPIP().toString();
  String html = R"HTML(
<!doctype html>
<html lang="es">
<head>
  <meta charset="utf-8" />
  <meta name="viewport" content="width=device-width,initial-scale=1" />
  <title>SYNTH :: Sample Uploader</title>
  <style>
    :root {
      --bg0:#05060a;
      --bg1:#0a0d16;
      --line:#19f9ff;
      --line2:#ff2aa1;
      --txt:#d7ebff;
      --ok:#31ffa5;
    }
    *{box-sizing:border-box}
    body {
      margin:0;
      min-height:100vh;
      color:var(--txt);
      font-family:"Consolas","Courier New",monospace;
      background:
        radial-gradient(circle at 15% 15%, #10253a 0%, transparent 40%),
        radial-gradient(circle at 85% 30%, #2b0f3b 0%, transparent 42%),
        linear-gradient(160deg, var(--bg0), var(--bg1));
      display:grid;
      place-items:center;
      padding:24px;
    }
    .card {
      width:min(760px, 100%);
      border:1px solid color-mix(in oklab, var(--line) 60%, transparent);
      border-radius:16px;
      background:rgba(7,10,20,.72);
      box-shadow:0 0 40px rgba(25,249,255,.16), inset 0 0 24px rgba(255,42,161,.08);
      overflow:hidden;
    }
    .head {
      padding:18px 22px;
      border-bottom:1px solid rgba(25,249,255,.25);
      background:linear-gradient(90deg, rgba(25,249,255,.10), rgba(255,42,161,.10));
      display:flex;
      justify-content:space-between;
      align-items:center;
      gap:16px;
      flex-wrap:wrap;
    }
    .title {font-size:20px;font-weight:700;letter-spacing:.06em;text-transform:uppercase}
    .ip {font-size:13px;opacity:.9}
    .body {padding:22px}
    .status {
      margin:0 0 16px;
      padding:10px 12px;
      border-left:3px solid var(--ok);
      background:rgba(49,255,165,.09);
      font-size:14px;
    }
    .hint {font-size:13px;opacity:.85;margin:0 0 14px}
    .drop {
      border:1px dashed rgba(25,249,255,.55);
      border-radius:12px;
      padding:22px;
      margin:10px 0 16px;
      background:rgba(8,14,26,.6);
    }
    .files {
      border:1px solid rgba(25,249,255,.35);
      border-radius:12px;
      padding:14px;
      background:rgba(10,18,32,.55);
      margin-top:14px;
    }
    .files h3 {
      margin:0 0 10px;
      font-size:14px;
      letter-spacing:.05em;
      color:#9ff6ff;
      text-transform:uppercase;
    }
    .file-row {
      display:grid;
      grid-template-columns:minmax(0, 1fr) auto;
      gap:12px;
      border-bottom:1px solid rgba(255,255,255,.08);
      padding:6px 0;
      font-size:13px;
      word-break:break-all;
    }
    .file-row:last-child {border-bottom:0}
    .file-main {
      font-weight:700;
      color:#e7fbff;
    }
    .file-meta {
      margin-top:4px;
      font-size:12px;
      opacity:.8;
      line-height:1.35;
    }
    .file-actions {
      display:flex;
      align-items:flex-start;
      gap:10px;
    }
    .file-size {
      font-size:12px;
      opacity:.9;
      min-width:72px;
      text-align:right;
      padding-top:2px;
    }
    .btn-delete {
      margin:0;
      padding:7px 10px;
      border-radius:8px;
      border:1px solid rgba(255,42,161,.35);
      color:#ffd7ef;
      background:rgba(255,42,161,.12);
      font-size:11px;
      letter-spacing:.05em;
      text-transform:uppercase;
      box-shadow:none;
    }
    .btn-delete:hover {
      filter:none;
      background:rgba(255,42,161,.2);
    }
    .progress-wrap {margin-top:12px}
    .progress-bar {
      width:100%;
      height:12px;
      border-radius:99px;
      background:rgba(255,255,255,.12);
      overflow:hidden;
      border:1px solid rgba(25,249,255,.25);
    }
    .progress-fill {
      width:0%;
      height:100%;
      background:linear-gradient(90deg, var(--line), var(--line2));
      box-shadow:0 0 12px rgba(25,249,255,.5);
      transition:width .15s linear;
    }
    .progress-text {
      margin-top:8px;
      font-size:12px;
      opacity:.9;
    }
    input[type=file] {
      width:100%;
      padding:10px;
      border-radius:10px;
      border:1px solid rgba(255,255,255,.15);
      background:rgba(0,0,0,.35);
      color:var(--txt);
    }
    button {
      margin-top:14px;
      border:0;
      border-radius:10px;
      padding:12px 16px;
      font-weight:700;
      letter-spacing:.04em;
      color:#041018;
      background:linear-gradient(90deg, var(--line), #93fff7);
      cursor:pointer;
      box-shadow:0 0 18px rgba(25,249,255,.3);
    }
    button:hover {filter:brightness(1.05)}
  </style>
</head>
<body>
  <div class="card">
    <div class="head">
      <div class="title">SYNTH // SD SAMPLE LOADER</div>
      <div class="ip">AP: __AP_IP__</div>
    </div>
    <div class="body">
      <p class="status" id="statusBox">Estado: __STATUS__</p>
      <p class="hint">Sube un WAV PCM 16-bit a 44.1 kHz (mono o stereo). Puedes usar cualquier nombre de archivo <code>.wav</code>.</p>
      <form id="uploadForm" method="POST" action="/upload" enctype="multipart/form-data" class="drop">
        <input id="fileInput" type="file" name="sample" accept=".wav,audio/wav" required />
        <button type="submit">Cargar Sample a SD</button>
        <div class="progress-wrap">
          <div class="progress-bar"><div class="progress-fill" id="progressFill"></div></div>
          <div class="progress-text" id="progressText">0%</div>
        </div>
      </form>
      <div class="files">
        <h3>Archivos en SD</h3>
        <div id="filesBox">Cargando lista...</div>
      </div>
    </div>
  </div>
</body>
<script>
  const statusBox = document.getElementById('statusBox');
  const progressFill = document.getElementById('progressFill');
  const progressText = document.getElementById('progressText');
  const form = document.getElementById('uploadForm');
  const fileInput = document.getElementById('fileInput');
  const filesBox = document.getElementById('filesBox');

  function setProgress(pct) {
    const safe = Math.max(0, Math.min(100, pct));
    progressFill.style.width = safe + '%';
    progressText.textContent = safe.toFixed(0) + '%';
  }

  async function pollStatus() {
    try {
      const r = await fetch('/status', { cache: 'no-store' });
      if (!r.ok) return;
      const s = await r.json();
      statusBox.textContent = 'Estado: ' + s.status;
      if (s.inProgress && s.totalBytes > 0) {
        setProgress((s.writtenBytes / s.totalBytes) * 100.0);
      }
      if (!s.inProgress && s.writtenBytes === s.totalBytes && s.totalBytes > 0) {
        setProgress(100);
      }
    } catch (_) {
    }
  }

  function formatSize(bytes) {
    if (bytes < 1024) return bytes + ' B';
    if (bytes < 1024 * 1024) return (bytes / 1024).toFixed(1) + ' KB';
    return (bytes / (1024 * 1024)).toFixed(2) + ' MB';
  }

  function formatDuration(seconds) {
    if (!Number.isFinite(seconds) || seconds < 0) {
      return '-';
    }
    if (seconds < 1) {
      return seconds.toFixed(2) + ' s';
    }
    if (seconds < 60) {
      return seconds.toFixed(1) + ' s';
    }
    const min = Math.floor(seconds / 60);
    const sec = Math.round(seconds % 60);
    return min + 'm ' + sec + 's';
  }

  function renderMeta(file) {
    const parts = [];
    parts.push('Tipo: ' + (file.kind || 'archivo'));
    if (file.kind === 'wav' && file.wav) {
      const w = file.wav;
      parts.push('Canales: ' + (w.channels || '-'));
      parts.push('Sample rate: ' + (w.sampleRate || '-') + ' Hz');
      parts.push('Bits: ' + (w.bitsPerSample || '-'));
      parts.push('Audio: ' + formatDuration(w.durationSec || 0));
    }
    return parts.join(' | ');
  }

  function escapeHtml(value) {
    return String(value)
      .replaceAll('&', '&amp;')
      .replaceAll('<', '&lt;')
      .replaceAll('>', '&gt;')
      .replaceAll('"', '&quot;')
      .replaceAll("'", '&#39;');
  }

  async function refreshFiles() {
    try {
      const r = await fetch('/files', { cache: 'no-store' });
      if (!r.ok) {
        filesBox.textContent = 'No se pudo leer la SD';
        return;
      }
      const arr = await r.json();
      if (!Array.isArray(arr) || arr.length === 0) {
        filesBox.textContent = 'Sin archivos en la raiz';
        return;
      }
      filesBox.innerHTML = arr.map(f => {
        const safeName = escapeHtml(f.name || 'sin_nombre');
        const meta = escapeHtml(renderMeta(f));
        const size = formatSize(f.size || 0);
        return '<div class="file-row">' +
          '<div><div class="file-main">' + safeName + '</div><div class="file-meta">' + meta + '</div></div>' +
          '<div class="file-actions">' +
            '<div class="file-size">' + size + '</div>' +
            '<button class="btn-delete" data-name="' + safeName + '">Borrar</button>' +
          '</div>' +
        '</div>';
      }).join('');
    } catch (_) {
      filesBox.textContent = 'Error consultando archivos';
    }
  }

  filesBox.addEventListener('click', async (ev) => {
    const btn = ev.target.closest('.btn-delete');
    if (!btn) {
      return;
    }

    const name = btn.getAttribute('data-name');
    if (!name) {
      return;
    }

    if (!confirm('Borrar "' + name + '" de la SD?')) {
      return;
    }

    try {
      const body = new URLSearchParams({ name });
      const r = await fetch('/delete', {
        method: 'POST',
        headers: { 'Content-Type': 'application/x-www-form-urlencoded' },
        body
      });

      if (!r.ok) {
        statusBox.textContent = 'Estado: No se pudo borrar ' + name;
      } else {
        const res = await r.json();
        statusBox.textContent = 'Estado: ' + (res.status || ('Archivo borrado: ' + name));
      }
    } catch (_) {
      statusBox.textContent = 'Estado: Error de red al borrar';
    }

    await refreshFiles();
  });

  setInterval(pollStatus, 350);
  setInterval(refreshFiles, 1500);
  refreshFiles();

  form.addEventListener('submit', (ev) => {
    ev.preventDefault();
    if (!fileInput.files || fileInput.files.length === 0) {
      statusBox.textContent = 'Estado: Selecciona un archivo WAV';
      return;
    }

    const data = new FormData();
    data.append('sample', fileInput.files[0]);

    const xhr = new XMLHttpRequest();
    xhr.open('POST', '/upload', true);

    setProgress(0);
    statusBox.textContent = 'Estado: Iniciando carga...';

    xhr.upload.onprogress = (e) => {
      if (e.lengthComputable && e.total > 0) {
        setProgress((e.loaded / e.total) * 100.0);
      }
    };

    xhr.onload = async () => {
      if (xhr.status >= 200 && xhr.status < 400) {
        await pollStatus();
        await refreshFiles();
      } else {
        statusBox.textContent = 'Estado: Error HTTP al cargar';
      }
    };

    xhr.onerror = () => {
      statusBox.textContent = 'Estado: Error de red durante carga';
    };

    xhr.send(data);
  });
</script>
</html>
)HTML";

  html.replace("__AP_IP__", ip);
  html.replace("__STATUS__", uploadStatus);
  return html;
}

void handleUploadRoot() {
  uploadServer.send(200, "text/html; charset=utf-8", getUploadPageHtml());
}

void handleUploadPostFinish() {
  uploadServer.send(200, "application/json", "{\"ok\":true}");
}

void handleUploadData() {
  HTTPUpload &upload = uploadServer.upload();

  if (upload.status == UPLOAD_FILE_START) {
    uploadStatus = "Iniciando carga...";
    uploadInProgress = true;
    uploadTotalBytes = upload.totalSize;
    uploadWrittenBytes = 0;
    uploadRejected = false;

    if (!sdInitialized && !initSdCard()) {
      uploadStatus = "Error: SD no inicializada";
      uploadInProgress = false;
      uploadRejected = true;
      return;
    }
    sdInitialized = true;

    String safeName = sanitizeFilename(upload.filename);
    if (safeName.length() == 0 || !hasWavExtension(safeName)) {
      uploadStatus = "Error: nombre invalido (usar .wav)";
      uploadInProgress = false;
      uploadRejected = true;
      return;
    }

    uploadTargetPath = "/" + safeName;
    uploadTempPath = uploadTargetPath + ".tmp";

    SD.remove(uploadTempPath);
    uploadTempFile = SD.open(uploadTempPath, FILE_WRITE);
    if (!uploadTempFile) {
      uploadStatus = "Error: no se pudo crear archivo temporal";
      uploadInProgress = false;
      uploadRejected = true;
    }
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (uploadRejected) {
      return;
    }
    if (uploadTempFile) {
      size_t written = uploadTempFile.write(upload.buf, upload.currentSize);
      if (written != upload.currentSize) {
        uploadStatus = "Error: escritura incompleta en SD";
        uploadInProgress = false;
        uploadRejected = true;
      } else {
        if (uploadWrittenBytes <= UINT32_MAX - static_cast<uint32_t>(written)) {
          uploadWrittenBytes += static_cast<uint32_t>(written);
        }
        uploadStatus = "Cargando datos...";
      }
    }
  } else if (upload.status == UPLOAD_FILE_END) {
    if (uploadRejected) {
      if (uploadTempFile) {
        uploadTempFile.close();
      }
      if (uploadTempPath.length() > 0) {
        SD.remove(uploadTempPath);
      }
      return;
    }

    if (uploadTempFile) {
      uploadTempFile.close();
    }

    File verifyFile = SD.open(uploadTempPath, FILE_READ);
    uint8_t channels = 0;
    uint32_t rateHz = 0;
    uint16_t bits = 0;
    uint32_t dataBytes = 0;
    bool valid = verifyFile && parseWavHeader(verifyFile, channels, rateHz, bits, dataBytes) &&
                 (rateHz == REQUIRED_SAMPLE_RATE);
    if (verifyFile) {
      verifyFile.close();
    }

    if (!valid) {
      SD.remove(uploadTempPath);
      uploadStatus = "Error: WAV invalido (usar PCM16 44.1k mono/stereo)";
      uploadInProgress = false;
      return;
    }

    SD.remove(uploadTargetPath);
    if (!SD.rename(uploadTempPath, uploadTargetPath)) {
      uploadStatus = "Error: no se pudo guardar archivo final";
      uploadInProgress = false;
      return;
    }

    uploadWrittenBytes = uploadTotalBytes;
    uploadInProgress = false;
    uploadStatus = "Carga OK: " + uploadTargetPath;
  } else if (upload.status == UPLOAD_FILE_ABORTED) {
    if (uploadTempFile) {
      uploadTempFile.close();
    }
    if (uploadTempPath.length() > 0) {
      SD.remove(uploadTempPath);
    }
    uploadInProgress = false;
    uploadStatus = "Carga cancelada";
    uploadRejected = true;
  }
}

void configureUploadServer() {
  uploadServer.on("/", HTTP_GET, handleUploadRoot);
  uploadServer.on("/upload", HTTP_POST, handleUploadPostFinish, handleUploadData);
  uploadServer.on("/health", HTTP_GET, []() {
    uploadServer.send(200, "application/json", "{\"ok\":true}");
  });
  uploadServer.on("/status", HTTP_GET, []() {
    String json = "{\"status\":\"" + jsonEscape(uploadStatus) +
                  "\",\"inProgress\":" + String(uploadInProgress ? "true" : "false") +
                  ",\"writtenBytes\":" + String(uploadWrittenBytes) +
                  ",\"totalBytes\":" + String(uploadTotalBytes) + "}";
    uploadServer.send(200, "application/json", json);
  });
  uploadServer.on("/files", HTTP_GET, []() {
    if (!sdInitialized && !initSdCard()) {
      uploadServer.send(500, "application/json", "[]");
      return;
    }
    sdInitialized = true;

    File root = SD.open("/");
    if (!root || !root.isDirectory()) {
      uploadServer.send(500, "application/json", "[]");
      return;
    }

    String json = "[";
    bool first = true;
    while (true) {
      File entry = root.openNextFile();
      if (!entry) {
        break;
      }
      if (!entry.isDirectory()) {
        String fullName = String(entry.name());
        String name = stripLeadingSlash(fullName);
        uint32_t fileSize = static_cast<uint32_t>(entry.size());

        String kind = "bin";
        if (hasWavExtension(name)) {
          kind = "wav";
        }

        String wavJson = "null";
        if (kind == "wav") {
          uint8_t channels = 0;
          uint32_t rateHz = 0;
          uint16_t bits = 0;
          uint32_t dataBytes = 0;
          bool valid = parseWavHeader(entry, channels, rateHz, bits, dataBytes);
          float durationSec = 0.0f;
          if (valid && channels > 0 && bits > 0 && rateHz > 0) {
            uint32_t bytesPerSample = static_cast<uint32_t>(channels) * (static_cast<uint32_t>(bits) / 8U);
            if (bytesPerSample > 0) {
              durationSec = static_cast<float>(dataBytes) / static_cast<float>(bytesPerSample * rateHz);
            }
          }

          if (valid) {
            wavJson = "{\"channels\":" + String(channels) +
                      ",\"sampleRate\":" + String(rateHz) +
                      ",\"bitsPerSample\":" + String(bits) +
                      ",\"dataBytes\":" + String(dataBytes) +
                      ",\"durationSec\":" + String(durationSec, 2) + "}";
          }
        }

        if (!first) {
          json += ",";
        }
        first = false;
        json += "{\"name\":\"" + jsonEscape(name) +
                "\",\"size\":" + String(fileSize) +
                ",\"kind\":\"" + kind +
                "\",\"wav\":" + wavJson + "}";
      }
      entry.close();
    }
    root.close();
    json += "]";
    uploadServer.send(200, "application/json", json);
  });
  uploadServer.on("/delete", HTTP_POST, []() {
    if (!sdInitialized && !initSdCard()) {
      uploadServer.send(500, "application/json", "{\"ok\":false,\"status\":\"SD no inicializada\"}");
      return;
    }
    sdInitialized = true;

    String reqName = uploadServer.arg("name");
    String safeName = sanitizeFilename(reqName);
    if (safeName.length() == 0) {
      uploadServer.send(400, "application/json", "{\"ok\":false,\"status\":\"Nombre invalido\"}");
      return;
    }

    String path = "/" + safeName;
    if (!SD.exists(path)) {
      uploadServer.send(404, "application/json", "{\"ok\":false,\"status\":\"Archivo no encontrado\"}");
      return;
    }

    if (!SD.remove(path)) {
      uploadServer.send(500, "application/json", "{\"ok\":false,\"status\":\"No se pudo borrar\"}");
      return;
    }

    uploadStatus = "Archivo borrado: " + path;
    String json = "{\"ok\":true,\"status\":\"" + jsonEscape(uploadStatus) + "\"}";
    uploadServer.send(200, "application/json", json);
  });
  uploadServer.begin();
}

void setup() {
  Serial.begin(115200);
  delay(150);

  sdInitialized = initSdCard();
  if (!sdInitialized) {
    uploadStatus = "Advertencia: SD no montada";
  }

  WiFi.mode(WIFI_AP);
  WiFi.softAP(WIFI_UPLOAD_SSID, WIFI_UPLOAD_PASS);
  configureUploadServer();

  Serial.print("AP: ");
  Serial.println(WIFI_UPLOAD_SSID);
  Serial.print("IP: ");
  Serial.println(WiFi.softAPIP());
}

void loop() {
  uploadServer.handleClient();
  delay(2);
}
