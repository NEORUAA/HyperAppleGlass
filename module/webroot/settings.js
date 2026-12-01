"use strict";

const moduleId = "hyperappleglass";
const configPath = `/data/adb/modules/${moduleId}/scope.conf`;
const clarityPath = `/data/adb/modules/${moduleId}/clarity.conf`;
const pendingUpdateStatus = 78;
const pendingUpdateMessage = "模块有待生效的更新，重启设备后再保存。";
const defaultClarity = 50;
const maxBytes = 16 * 1024;
const maxBackupBytes = maxBytes + "clarity=100\n".length;
const downloadName = "HyperAppleGlass-config.conf";
const packageName = /^(?:android|[A-Za-z][A-Za-z0-9_]*(?:\.[A-Za-z][A-Za-z0-9_]*)+)$/;
const ruleNames = ["system", "xiaomi", "miui"];
const modeNames = { exclude: "黑名单", include: "白名单" };

const configCommand = (path = configPath) => `
set -e
config='${path}'
test ! -L "$config"
test ! -e "$config" || test -f "$config"
`;

const configWriteCommand = path => `${configCommand(path)}
if [ -d '/data/adb/modules_update/${moduleId}' ]; then
  exit ${pendingUpdateStatus}
fi
`;

let callbackCount = 0;

function exec(command) {
  return new Promise((resolve, reject) => {
    const bridge = window.ksu;
    if (typeof bridge?.exec !== "function") {
      reject(new Error("KernelSU WebUI bridge is unavailable"));
      return;
    }
    const callbackName = `hagExec_${Date.now()}_${callbackCount++}`;
    const timeout = setTimeout(() => {
      delete window[callbackName];
      reject(new Error("KernelSU command timed out"));
    }, 10000);
    const cleanup = () => {
      clearTimeout(timeout);
      delete window[callbackName];
    };
    // KernelSU invokes the named global callback with the command exit status and output.
    window[callbackName] = (code, stdout, stderr) => {
      cleanup();
      if (Number(code) === 0) {
        resolve(stdout ?? "");
      } else {
        const error = new Error(stderr || `KernelSU command exited with status ${code}`);
        error.exitCode = Number(code);
        reject(error);
      }
    };
    try {
      bridge.exec(command, "{}", callbackName);
    } catch (error) {
      cleanup();
      reject(error);
    }
  });
}

function normalizePackages(input, mode) {
  const packages = new Set();
  const lines = input.split("\n");
  for (let index = 0; index < lines.length; index++) {
    const name = lines[index].trim();
    if (!name) continue;
    if (!packageName.test(name)) {
      throw new Error(`${modeNames[mode]}第 ${index + 1} 行的包名无效。`);
    }
    packages.add(name);
  }
  return Array.from(packages);
}

function parseConfig(content, allowClarity = false) {
  const config = { mode: "include", rules: [...ruleNames], exclude: [], include: [] };
  for (const row of content.split("\n")) {
    const line = row.trim();
    if (!line || line.startsWith("#")) continue;
    const separator = line.indexOf("=");
    const key = line.slice(0, separator);
    const value = line.slice(separator + 1);
    if (key === "mode" && (value === "exclude" || value === "include")) {
      config.mode = value;
    } else if (key === "rules") {
      const rules = value === "" ? [] : value.split(",");
      if (rules.some(rule => !ruleNames.includes(rule))) throw new Error("Invalid preset rule");
      config.rules = ruleNames.filter(rule => rules.includes(rule));
    } else if ((key === "exclude" || key === "include") && packageName.test(value)) {
      config[key].push(value);
    } else if (allowClarity && key === "clarity") {
      const clarity = Number(value);
      if (config.clarity !== undefined || value.length > 16 ||
          !/^(?:100(?:\.0+)?|(?:\d|[1-9]\d)(?:\.\d+)?)$/.test(value) ||
          !Number.isFinite(clarity) || clarity > 100) {
        throw new Error("Invalid material setting");
      }
      config.clarity = materialClarity(clarity);
    } else {
      throw new Error("Invalid scope configuration");
    }
  }
  for (const mode of ["exclude", "include"]) {
    config[mode] = [...new Set(config[mode])];
  }
  return config;
}

function serializeConfig(config) {
  return [
    `mode=${config.mode}`,
    `rules=${config.rules.join(",")}`,
    ...config.exclude.map(name => `exclude=${name}`),
    ...config.include.map(name => `include=${name}`),
    "",
  ].join("\n");
}

const byId = id => document.getElementById(id);
const form = byId("settings");
const modeControls = byId("mode-controls");
const ruleControls = byId("rule-controls");
const includeMode = byId("include-mode");
const excludeMode = byId("exclude-mode");
const editors = { exclude: byId("exclude"), include: byId("include") };
const rules = Object.fromEntries(ruleNames.map(rule => [rule, byId(`rule-${rule}`)]));
const status = byId("status");
const save = byId("save");
const importButton = byId("import-config");
const exportButton = byId("export-config");
const selectApps = byId("select-apps");
const transfer = byId("transfer");
const transferContent = byId("transfer-content");
const transferFile = byId("transfer-file");
const chooseFile = byId("choose-file");
const readConfig = byId("read-config");
const copyConfig = byId("copy-config");
const downloadConfig = byId("download-config");
let savedState = "";
let busy = true;
let importedClarity = false;

function currentState() {
  return {
    mode: includeMode.checked ? "include" : "exclude",
    rules: ruleNames.filter(rule => rules[rule].checked),
    exclude: editors.exclude.value,
    include: editors.include.value,
  };
}

function applyState(config) {
  includeMode.checked = config.mode === "include";
  excludeMode.checked = !includeMode.checked;
  for (const rule of ruleNames) {
    rules[rule].checked = config.rules.includes(rule);
  }
  for (const mode of ["exclude", "include"]) {
    editors[mode].value = config[mode].join("\n");
  }
}

function showStatus(message, isError = false) {
  status.textContent = message;
  status.dataset.error = String(isError);
}

function pendingImportedClarity() {
  if (!importedClarity) return null;
  const value = materialClarity(glassClarity.valueAsNumber);
  return !clarityLoaded || value !== savedClarity ? value : null;
}

function updateSaveControls(scopeChanged = JSON.stringify(currentState()) !== savedState) {
  const clarity = pendingImportedClarity();
  save.disabled = busy || (clarity !== null ? clarityBusy : !scopeChanged);
  exportButton.disabled = busy || clarityBusy;
}

function updateControls() {
  const state = currentState();
  byId("exclude-panel").hidden = state.mode === "include";
  byId("include-panel").hidden = state.mode === "exclude";
  modeControls.disabled = busy;
  ruleControls.hidden = state.mode === "exclude";
  ruleControls.disabled = busy;
  byId("mode-help").textContent = state.mode === "include"
    ? "只有符合规则或手动选中的应用启用模块。"
    : "名单内的应用保留系统玻璃材质，其余应用启用 Glasmio 玻璃材质。";
  const selected = new Set(state[state.mode].split("\n").map(name => name.trim()).filter(Boolean));
  byId("application-count").textContent = `${selected.size} 个应用`;
  selectApps.disabled = busy;
  editors.exclude.disabled = busy;
  editors.include.disabled = busy;
  updateSaveControls(JSON.stringify(state) !== savedState);
  importButton.disabled = busy;
}

form.addEventListener("input", () => {
  editors.exclude.removeAttribute("aria-invalid");
  editors.include.removeAttribute("aria-invalid");
  showStatus("");
  updateControls();
});

function readDraft() {
  const config = currentState();
  for (const mode of ["exclude", "include"]) {
    try {
      config[mode] = normalizePackages(config[mode], mode);
    } catch (error) {
      includeMode.checked = mode === "include";
      excludeMode.checked = !includeMode.checked;
      byId("manual-editor").open = true;
      updateControls();
      editors[mode].setAttribute("aria-invalid", "true");
      editors[mode].focus();
      showStatus(error.message, true);
      return;
    }
  }

  const content = serializeConfig(config);
  if (content.length > maxBytes) {
    showStatus("配置不得超过 16 KiB。", true);
    return;
  }
  return { config, content };
}

form.addEventListener("submit", async event => {
  event.preventDefault();
  if (save.disabled) return;

  const draft = readDraft();
  if (!draft) return;
  const { config, content } = draft;
  const saveScope = JSON.stringify(currentState()) !== savedState;
  const clarity = pendingImportedClarity();
  const savedRevision = clarityRevision;
  busy = true;
  if (clarity !== null) {
    clarityBusy = true;
    updateGlassPreview();
  }
  updateControls();
  showStatus("正在保存…");
  let scopeSaved = false;
  try {
    if (saveScope) {
      // Only validated application IDs and fixed configuration tokens reach the shell.
      const prepareSystemRule = config.mode === "include" && config.rules.includes("system")
        ? 'sh "${config%/*}/service.sh" --once || test -s "${config%/*}/system-packages.list"'
        : "";
      await exec(`${configWriteCommand()}
${prepareSystemRule}
umask 077
temp=$(mktemp "$config.XXXXXX")
trap 'rm -f "$temp"' EXIT
printf '%s' '${content}' > "$temp"
mv -fT "$temp" "$config"
`);
      applyState(config);
      savedState = JSON.stringify(currentState());
      scopeSaved = true;
    }
    if (clarity !== null) {
      await writeClarity(clarity, savedRevision);
    }
    if (scopeSaved && clarity !== null) {
      showStatus("应用范围和通透度已保存。通透度将在下一次重绘生效，应用范围需重启设备后全部生效。");
    } else if (scopeSaved) {
      showStatus("已保存。普通应用在进程重启后生效，HyOS 应用需重启设备。");
    } else {
      showStatus("通透度已保存，将在下一次重绘生效。");
    }
  } catch (error) {
    console.error(error);
    const message = error.exitCode === pendingUpdateStatus ? pendingUpdateMessage
      : scopeSaved ? "通透度保存失败，请重试。" : "保存失败，请重试。";
    showStatus(scopeSaved ? `应用范围已保存。${message}` : message, true);
  } finally {
    if (clarity !== null) {
      clarityBusy = false;
      updateGlassPreview();
    }
    busy = false;
    updateControls();
  }
});

async function load() {
  showStatus("正在读取…");
  let content;
  try {
    content = await exec(`${configCommand()}
if [ -f "$config" ]; then
  head -c ${maxBytes + 1} "$config"
fi
`);
  } catch (error) {
    console.error(error);
    showStatus("读取失败，请通过支持 WebUI 的模块管理器重新打开。", true);
    return;
  }

  try {
    if (new TextEncoder().encode(content).length > maxBytes) throw new Error("Scope configuration exceeds 16 KiB");
    applyState(parseConfig(content));
  } catch (error) {
    console.error(error);
    importButton.disabled = false;
    showStatus("现有配置无效，导入有效配置后即可修复。", true);
    return;
  }

  savedState = JSON.stringify(currentState());
  busy = false;
  showStatus("");
  updateControls();
}

function showTransferStatus(message, isError = false) {
  const output = byId("transfer-status");
  output.textContent = message;
  output.dataset.error = String(isError);
}

function openTransfer(kind, content = "") {
  const importing = kind === "import";
  const supportsDownload = typeof window.ksu_download?.save === "function" && window.ksu_download_enabled;
  byId("transfer-title").textContent = importing ? "导入配置" : "导出配置";
  transferContent.value = content;
  transferContent.readOnly = !importing;
  transferContent.placeholder = importing ? "粘贴配置文本" : "";
  transferFile.value = "";
  chooseFile.hidden = !importing;
  readConfig.hidden = !importing;
  copyConfig.hidden = importing;
  downloadConfig.hidden = importing || !supportsDownload;
  showTransferStatus(importing
    ? "载入后，点击设置首页的保存以应用。"
    : clarityLoaded || importedClarity ? "" : "通透度读取失败，此次导出仅包含应用范围。");
  transfer.showModal();
}

importButton.addEventListener("click", () => openTransfer("import"));
exportButton.addEventListener("click", () => {
  const draft = readDraft();
  if (!draft) return;
  const clarity = clarityLoaded || importedClarity ? `clarity=${materialClarity(glassClarity.valueAsNumber)}\n` : "";
  openTransfer("export", draft.content + clarity);
});
byId("close-transfer").addEventListener("click", () => transfer.close());
chooseFile.addEventListener("click", () => transferFile.click());

transferFile.addEventListener("change", async () => {
  const file = transferFile.files[0];
  if (!file) return;
  if (file.size > maxBackupBytes) {
    showTransferStatus("备份文件过大。", true);
    return;
  }
  try {
    const content = await file.text();
    if (transfer.open && transferFile.files[0] === file) {
      transferContent.value = content;
      showTransferStatus("已读取文件，点击载入编辑区预览。");
    }
  } catch (error) {
    console.error(error);
    if (transfer.open && transferFile.files[0] === file) {
      showTransferStatus("读取文件失败，可粘贴配置文本。", true);
    }
  }
});

readConfig.addEventListener("click", () => {
  const content = transferContent.value;
  if (!content.split("\n").some(line => line.trim() && !line.trimStart().startsWith("#"))) {
    showTransferStatus("配置为空。", true);
    return;
  }
  if (new TextEncoder().encode(content).length > maxBackupBytes) {
    showTransferStatus("备份文件过大。", true);
    return;
  }

  let config;
  try {
    config = parseConfig(content, true);
  } catch {
    showTransferStatus("配置格式无效。", true);
    return;
  }
  if (serializeConfig(config).length > maxBytes) {
    showTransferStatus("配置不得超过 16 KiB。", true);
    return;
  }
  applyState(config);
  importedClarity = config.clarity !== undefined;
  if (importedClarity) {
    clarityRevision++;
    glassClarity.value = config.clarity;
    showGlassStatus("");
    updateGlassPreview();
  }
  busy = false;
  editors.exclude.removeAttribute("aria-invalid");
  editors.include.removeAttribute("aria-invalid");
  transfer.close();
  updateControls();
  if (save.disabled && pendingImportedClarity() === null) {
    showStatus("导入内容与当前设置一致。");
  } else {
    const loaded = importedClarity ? `应用范围和通透度 ${config.clarity}%` : "应用范围";
    showStatus(`已载入${loaded}，点击保存以应用。`);
  }
});

copyConfig.addEventListener("click", async () => {
  try {
    await navigator.clipboard.writeText(transferContent.value);
    showTransferStatus("已复制配置。");
  } catch {
    transferContent.focus();
    transferContent.select();
    showTransferStatus("已选中文本，可长按复制。");
  }
});

downloadConfig.addEventListener("click", () => {
  const blob = new Blob([transferContent.value], { type: "text/plain;charset=utf-8" });
  const url = URL.createObjectURL(blob);
  const link = document.createElement("a");
  link.href = url;
  link.download = downloadName;
  link.click();
  // Give the manager's download handler time to read the Blob.
  setTimeout(() => URL.revokeObjectURL(url), 10000);
  showTransferStatus("已提交下载，请查看下载内容。");
});

window.createAppPicker(
  selectApps,
  () => includeMode.checked ? editors.include : editors.exclude,
  () => ({
    mode: includeMode.checked ? "include" : "exclude",
    rules: ruleNames.filter(rule => rules[rule].checked),
  }),
);

const settingsHome = byId("settings-home");
const glassPage = byId("glass-page");
const openGlassPage = byId("open-glass-page");
const glassClarity = byId("glass-clarity");
const glassPreview = byId("glass-preview");
const glassScroller = byId("glass-preview-scroller");
const glassControls = glassPreview.querySelector(".glass-preview-controls");
const firstGlassDetail = byId("glass-preview-first-detail");
const glassPrimaryBlur = byId("glass-primary-blur");
const glassFillBlend = byId("glass-fill-blend");
const glassBlendWeights = byId("glass-blend-weights");
const glassFillWeight = byId("glass-fill-weight");
const glassLightTone = byId("glass-light-tone");
const glassDarkGain = byId("glass-dark-gain");
const glassDarkOffset = byId("glass-dark-offset");
const glassDarkTone = byId("glass-dark-tone");
const glassEdgeTone = byId("glass-edge-tone");
const glassSummary = byId("glass-clarity-summary");
const glassSave = byId("glass-save");
const glassStatus = byId("glass-status");
const glassRoute = "#glass";
const glassDarkScheme = matchMedia("(prefers-color-scheme: dark)");
const webglGlassPreview = typeof window.createWebGLGlassPreview === "function"
  ? window.createWebGLGlassPreview({
      preview: glassPreview,
      scroller: glassScroller,
      controls: glassControls,
      darkQuery: glassDarkScheme,
    })
  : null;
let savedClarity = defaultClarity;
let clarityLoaded = false;
let clarityBusy = false;
let clarityRevision = 0;
let previewClarity;
let previewPositioned = false;
let homeScroll = 0;

const clarityDetentThreshold = 2;

function materialClarity(value) {
  return Math.round(Math.min(100, Math.max(0, value)) * 100) / 100;
}

function snapClarityDetent(value) {
  return Math.abs(value - defaultClarity) < clarityDetentThreshold ? defaultClarity : value;
}

function showGlassStatus(message, isError = false) {
  glassStatus.textContent = message;
  glassStatus.dataset.error = String(isError);
}

function glassColorMatrix(saturation, luminanceScale, bias) {
  const luma = [0.2126, 0.7152, 0.0722];
  const rows = luma.map((_, row) => [
    ...luma.map((weight, column) =>
      weight * (luminanceScale - saturation) + (row === column ? saturation : 0)),
    0, bias,
  ]);
  return [...rows, [0, 0, 0, 1, 0]].flat().join(" ");
}

function updateGlassFilters(value) {
  const regular = Math.min(value, 50) / 50;
  const tinted = Math.max(value - 50, 0) / 50;
  const lightCoat = 0.2 * regular + 0.3 * tinted;
  const darkCoat = 0.5 * tinted;

  // Screen-aligned fill uses Glasmio's Regular diffusion pass followed by a normal blend.
  const soften = 0.5 * regular + 0.5 * tinted;
  const minMax = 0.9 * (0.75 + 0.25 * regular);
  glassPrimaryBlur.setAttribute("stdDeviation", 5);
  glassBlendWeights.setAttribute("k2", (1 - minMax) * (1 - soften));
  glassBlendWeights.setAttribute("k3", minMax * (1 - soften));
  glassFillWeight.setAttribute("k3", soften);

  // Glasmio's Regular Navigation Glass face.
  glassLightTone.setAttribute("values", glassColorMatrix(
    1.2 * (1 - lightCoat),
    0.63 * (1 - lightCoat),
    0.4 * (1 - lightCoat) + lightCoat,
  ));

  // The dark face is RGB * gain(Y) + offset(Y), with Glasmio's highlight roll-off.
  // Encode both curves in [0, 1] so intermediate SVG primitives retain negative offsets.
  const gains = [];
  const offsets = [];
  for (let step = 0; step <= 16; step++) {
    const luma = step / 16;
    const compression = 0.4 * luma;
    const gain = 1 - compression;
    const chroma = 1.3 * (1 + 0.3 * compression);
    gains.push((gain * chroma / 1.3).toFixed(6));
    offsets.push((0.375 + gain * (1 - chroma) * luma).toFixed(6));
  }
  glassDarkGain.setAttribute("tableValues", gains.join(" "));
  glassDarkOffset.setAttribute("tableValues", offsets.join(" "));
  glassDarkTone.setAttribute("k2", 1.3 * (1 - darkCoat));
  glassDarkTone.setAttribute("k3", 1 - darkCoat);
  glassDarkTone.setAttribute("k4", -0.25 * (1 - darkCoat) + 0.125 * darkCoat);

  // Navigation Glass's vibrant highlight matrix.
  glassEdgeTone.setAttribute("values", glassColorMatrix(1.1765, 0.9118, 0.1471));
  glassPage.style.setProperty("--glass-preview-blur", "5px");
  glassPage.style.setProperty("--glass-preview-fill", lightCoat);
  glassPage.style.setProperty("--glass-preview-dark-fill", darkCoat);
  glassPage.style.setProperty("--glass-preview-inner-shadow", 0.06);
  glassPage.style.setProperty("--glass-preview-outer-shadow", 0.04);
}

function updateGlassPreview() {
  const value = glassClarity.valueAsNumber;
  if (previewClarity !== value) {
    previewClarity = value;
    glassPage.style.setProperty("--clarity", `${value}%`);
    webglGlassPreview?.setClarity(value);
    updateGlassFilters(value);
    glassClarity.setAttribute("aria-valuetext",
      value === 0 ? "最通透" : value === 100 ? "最浓色" : `${materialClarity(value)}% 增色`);
  }
  glassSave.disabled = !clarityLoaded || clarityBusy || materialClarity(value) === savedClarity;
}

async function loadClarity() {
  if (clarityLoaded || clarityBusy) return;
  clarityBusy = true;
  updateGlassPreview();
  updateSaveControls();
  const initialRevision = clarityRevision;
  try {
    const raw = await exec(`${configCommand(clarityPath)}
if [ -f "$config" ]; then
  printf 'value:'
  head -c 17 "$config"
fi
`);
    const text = raw.slice("value:".length);
    const valid = raw.startsWith("value:") && text.length <= 16 &&
      /^[ \t\r\n]*\d+(?:\.\d+)?[ \t\r\n]*$/.test(text) && Number(text) <= 100;
    savedClarity = raw === "" ? defaultClarity : valid ? materialClarity(Number(text)) : null;
    if (clarityRevision === initialRevision) glassClarity.value = savedClarity ?? defaultClarity;
    glassSummary.textContent = savedClarity === null ? "" : `${savedClarity}%`;
    clarityLoaded = true;
    showGlassStatus(savedClarity === null ? "已显示默认预览，保存后可修复材质设置。" : "",
      savedClarity === null);
  } catch (error) {
    console.error(error);
    showGlassStatus("无法读取材质设置，请通过支持 WebUI 的模块管理器打开。", true);
  } finally {
    clarityBusy = false;
    updateGlassPreview();
    updateSaveControls();
  }
}

function showGlassRoute() {
  const open = location.hash === glassRoute;
  if (open === !glassPage.hidden) return;
  if (open) homeScroll = window.scrollY;
  settingsHome.hidden = open;
  glassPage.hidden = !open;
  window.scrollTo(0, open ? 0 : homeScroll);
  if (open) {
    byId("glass-page-title").focus({ preventScroll: true });
    if (!previewPositioned) {
      previewPositioned = true;
      // Start with the floating controls over the first article photo.
      const scroller = glassScroller.getBoundingClientRect();
      const detail = firstGlassDetail.getBoundingClientRect();
      const controls = glassPage.querySelector(".glass-preview-controls").getBoundingClientRect();
      glassScroller.scrollTop += detail.top - controls.top + Math.min(70, scroller.height * 0.2);
    }
    webglGlassPreview?.refresh();
    loadClarity();
  } else {
    openGlassPage.focus({ preventScroll: true });
  }
}

openGlassPage.addEventListener("click", () => {
  history.pushState({ glassPage: true }, "", glassRoute);
  showGlassRoute();
});
byId("back-to-settings").addEventListener("click", () => {
  if (history.state?.glassPage) {
    history.back();
    return;
  }
  history.replaceState(null, "", location.pathname + location.search);
  showGlassRoute();
});
window.addEventListener("hashchange", showGlassRoute);
window.addEventListener("popstate", showGlassRoute);

glassClarity.addEventListener("input", () => {
  const raw = glassClarity.valueAsNumber;
  if (Number.isFinite(raw)) {
    const snapped = snapClarityDetent(raw);
    if (snapped !== raw) glassClarity.value = snapped;
  }
  clarityRevision++;
  if (!clarityBusy && clarityLoaded) showGlassStatus("");
  updateGlassPreview();
  if (importedClarity) updateSaveControls();
});

glassClarity.addEventListener("keydown", event => {
  const stepBy = {
    ArrowLeft: -5,
    ArrowDown: -5,
    ArrowRight: 5,
    ArrowUp: 5,
    PageDown: -10,
    PageUp: 10,
  }[event.key];
  let next;
  if (stepBy !== undefined) {
    next = materialClarity(glassClarity.valueAsNumber + stepBy);
  } else if (event.key === "Home") {
    next = 0;
  } else if (event.key === "End") {
    next = 100;
  } else {
    return;
  }
  event.preventDefault();
  if (next === glassClarity.valueAsNumber) return;
  glassClarity.value = next;
  glassClarity.dispatchEvent(new Event("input", { bubbles: true }));
});

async function writeClarity(value, savedRevision) {
  await exec(`${configWriteCommand(clarityPath)}
umask 077
temp=$(mktemp "$config.XXXXXX")
trap 'rm -f "$temp"' EXIT
printf '%s\\n' '${value}' > "$temp"
mv -fT "$temp" "$config"
"\${config%/*}/clarity-shm" "\${config%/*}" '${value}'
`);
  savedClarity = value;
  clarityLoaded = true;
  if (clarityRevision === savedRevision) {
    glassClarity.value = value;
    importedClarity = false;
  }
  glassSummary.textContent = `${value}%`;
  showGlassStatus(`已保存 ${value}%，将在下一次重绘生效。`);
}

glassSave.addEventListener("click", async () => {
  const draft = glassClarity.valueAsNumber;
  if (glassSave.disabled || !Number.isFinite(draft) || draft < 0 || draft > 100) return;
  const value = materialClarity(draft);
  const savedRevision = clarityRevision;
  clarityBusy = true;
  updateGlassPreview();
  updateSaveControls();
  showGlassStatus("正在保存…");
  try {
    await writeClarity(value, savedRevision);
  } catch (error) {
    console.error(error);
    showGlassStatus(error.exitCode === pendingUpdateStatus ? pendingUpdateMessage : "保存失败，请重试。", true);
  } finally {
    clarityBusy = false;
    updateGlassPreview();
    updateSaveControls();
  }
});

function updateGlassFillAppearance() {
  glassFillBlend.setAttribute("mode", glassDarkScheme.matches ? "darken" : "lighten");
}

function enableEdgeToEdge() {
  const bridge = window.ksu;
  try {
    if (typeof bridge?.enableEdgeToEdge === "function") {
      bridge.enableEdgeToEdge(true);
    } else if (typeof bridge?.enableInsets === "function") {
      bridge.enableInsets(true);
    }
  } catch (error) {
    console.warn("Failed to enable edge-to-edge mode:", error);
  }
}

glassDarkScheme.addEventListener("change", updateGlassFillAppearance);
enableEdgeToEdge();
updateGlassFillAppearance();
updateGlassPreview();
showGlassRoute();
loadClarity();
load();
