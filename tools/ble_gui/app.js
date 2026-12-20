import { BTGWBluetooth, inspectFirmwareBytes } from "./ble_transport.js";
import { hexOf } from "./cbor.js";

const ble = new BTGWBluetooth();
const $ = (id) => document.getElementById(id);

let fsDir = "";
let lastFsStats = null;
let selectedOtaFile = null;
let selectedOtaBytes = null;
const consoleEntries = [];

function fmtBytes(n) {
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KB`;
  return `${(n / (1024 * 1024)).toFixed(2)} MB`;
}

function showWarn(msg) {
  const el = $("btWarn");
  if (!msg) { el.classList.remove("show"); el.textContent = ""; return; }
  el.textContent = msg;
  el.classList.add("show");
}

function appendLog(dir, text) {
  const ts = new Date().toTimeString().slice(0, 8);
  consoleEntries.push({ ts, dir, text });
  if (consoleEntries.length > 500) consoleEntries.shift();
  renderConsole();
}

function renderConsole() {
  const box = $("consoleLog");
  const flt = $("consoleFilter").value.trim().toLowerCase();
  const frag = document.createDocumentFragment();
  for (const e of consoleEntries) {
    if (flt && !e.text.toLowerCase().includes(flt) && !e.dir.includes(flt)) continue;
    const div = document.createElement("div");
    div.className = `log-line log-${e.dir}`;
    div.textContent = `[${e.ts}] ${e.dir.toUpperCase().padEnd(3)} ${e.text}`;
    frag.appendChild(div);
  }
  box.textContent = "";
  box.appendChild(frag);
  box.scrollTop = box.scrollHeight;
}

function updateUiConnected() {
  const on = ble.connected;
  const nus = on && ble.hasNus;
  const smp = on && ble.hasSmp;

  $("pillLink").textContent = on ? `Connected: ${ble.name}` : "Disconnected";
  $("pillLink").className = `pill ${on ? "ok" : ""}`;
  $("pillNus").textContent = `NUS: ${nus ? "ready" : "off"}`;
  $("pillNus").className = `pill ${nus ? "ok" : ""}`;
  $("pillSmp").textContent = `SMP: ${smp ? `ready (${ble.smpBufSize}B)` : "off"}`;
  $("pillSmp").className = `pill ${smp ? "ok" : ""}`;

  $("btnConnect").disabled = on;
  $("btnDisconnect").disabled = !on;
  $("btnRefreshAll").disabled = !on;

  for (const id of ["btnPexRefresh", "btnRpcSend", "btnCallSym", "btnCfgRefresh",
                    "btnCfgSave", "btnWifiSave", "btnWifiStatus", "btnSysInfo", "btnConsoleSend"]) {
    $(id).disabled = !nus;
  }
  for (const id of ["btnPexUpload", "btnPexFilesRefresh", "btnFsUp", "btnFsRefresh",
                    "btnFsUpload", "btnOtaRefresh", "btnOtaConfirm", "btnOtaReset"]) {
    $(id).disabled = !smp;
  }
  $("btnOtaUpload").disabled = !(smp && selectedOtaBytes);
  $("btnOtaUpgrade").disabled = !(smp && selectedOtaBytes);
}

ble.onLog = (dir, text) => appendLog(dir, text);
ble.onEvent = () => {};
ble.onServicesChanged = () => updateUiConnected();
ble.onDisconnect = () => {
  appendLog("sys", "BLE link disconnected");
  $("pillBoard").style.display = "none";
  updateStorageMeter(null);
  updateUiConnected();
};

// ---- Tabs ----
document.querySelectorAll("nav.tabs button").forEach((btn) => {
  btn.addEventListener("click", () => {
    document.querySelectorAll("nav.tabs button").forEach((b) => b.classList.remove("active"));
    document.querySelectorAll(".tab-pane").forEach((p) => p.classList.remove("active"));
    btn.classList.add("active");
    $(`tab-${btn.dataset.tab}`).classList.add("active");
  });
});

// ---- Connect / Disconnect ----
$("btnConnect").addEventListener("click", async () => {
  showWarn("");
  try {
    await ble.connect();
    updateUiConnected();
    await refreshAll();
  } catch (e) {
    appendLog("err", e.message);
    showWarn(e.message);
  }
});

$("btnDisconnect").addEventListener("click", () => ble.disconnect());
$("btnRefreshAll").addEventListener("click", () => refreshAll(true));

async function refreshAll(forceRediscover = false) {
  if (ble.connected && (forceRediscover || !ble.hasNus || !ble.hasSmp)) {
    if (await ble.rediscoverServices(forceRediscover)) {
      updateUiConnected();
    }
  }
  if (ble.hasNus) {
    await Promise.allSettled([refreshSysBanner(), refreshPexLoaded(), refreshBleCfg()]);
  }
  if (ble.hasSmp) {
    await Promise.allSettled([refreshPexFiles(), refreshFs(), refreshOtaSlots()]);
  }
}

function updateStorageMeter(fs) {
  lastFsStats = fs || null;
  const freeEl = $("fsStorageFree");
  const detEl = $("fsStorageDetail");
  const fillEl = $("fsStorageFill");
  if (!fs) {
    freeEl.textContent = "Storage: —";
    detEl.textContent = ble.connected && !ble.hasNus
      ? "NUS BLE-WS unavailable — free space stats require NUS."
      : "Connect over BLE (NUS) to inspect LittleFS usage.";
    fillEl.style.width = "0%";
    fillEl.className = "storage-fill";
    return;
  }
  if (typeof fs.size === "number" && typeof fs.used === "number") {
    const total = fs.size;
    const used = fs.used;
    const free = typeof fs.free === "number" ? fs.free : Math.max(0, total - used);
    const blk = fs.block || fs.block_size || 4096;
    const pct = total > 0 ? Math.min(100, (100 * used) / total) : 0;
    const freeBlks = typeof fs.blocks === "number" && typeof fs.used_blocks === "number"
      ? Math.max(0, fs.blocks - fs.used_blocks)
      : Math.floor(free / blk);
    const usable = Math.max(0, (freeBlks - 2) * blk);
    freeEl.textContent = `Free: ${fmtBytes(free)} (${free.toLocaleString()} B) · ~${fmtBytes(usable)} usable`;
    const blkTxt = typeof fs.blocks === "number" && typeof fs.used_blocks === "number"
      ? ` · ${fs.used_blocks}/${fs.blocks} blocks (${blk / 1024} KB ea)`
      : "";
    detEl.textContent = `${fmtBytes(used)} / ${fmtBytes(total)} used (${pct.toFixed(1)}%)${blkTxt}`;
    fillEl.style.width = `${pct.toFixed(1)}%`;
    fillEl.className = `storage-fill${pct >= 90 ? " err" : pct >= 75 ? " warn" : ""}`;
  } else if (typeof fs.kb === "number") {
    freeEl.textContent = `LittleFS: ${fs.kb} KB total`;
    detEl.textContent = fs.migration ? `migration=${fs.migration}` : "";
    fillEl.style.width = "0%";
    fillEl.className = "storage-fill";
  }
}

async function refreshSysBanner() {
  try {
    const r = await ble.rpc("sys.info");
    if (r.ok && r.result) {
      $("pillBoard").textContent = `${r.result.board || r.result.firmware} · ${r.result.hostname || ""}`;
      $("pillBoard").style.display = "";
      $("wifiOut").textContent = JSON.stringify(r.result, null, 2);
      if (r.result.fs) updateStorageMeter(r.result.fs);
    }
  } catch (e) {
    appendLog("err", `sys.info: ${e.message}`);
  }
}

// ---- PEX Modules ----
async function refreshPexLoaded() {
  const tbody = $("pexLoadedBody");
  try {
    const r = await ble.rpc("pex.list");
    if (!r.ok) throw new Error(r.error?.message || "pex.list failed");
    const res = r.result;
    if (res.pool) {
      $("pexPoolInfo").textContent = `arch=${res.arch || "?"} · pool ${fmtBytes(res.pool.free)} free / ${fmtBytes(res.pool.size)}`;
    }
    const mods = res.modules || [];
    if (mods.length === 0) {
      tbody.innerHTML = '<tr><td colspan="5" class="muted">No modules currently loaded in RAM.</td></tr>';
      return;
    }
    tbody.textContent = "";
    for (const m of mods) {
      const tr = document.createElement("tr");
      const stCls = m.state === "running" ? "ok" : m.state === "faulted" ? "err" : "warn";
      tr.innerHTML = `
        <td class="mono">${m.name}</td>
        <td class="mono">${m.version || "—"}</td>
        <td><span class="pill ${stCls}">${m.state}</span></td>
        <td class="mono">${fmtBytes((m.code || 0) + (m.rw || 0))}</td>
        <td class="row"></td>
      `;
      const act = tr.lastElementChild;
      if (m.app) {
        const bRun = mkBtn("Run", "sm primary", async () => {
          await runPexOp("pex.run", { name: m.name });
        });
        const bStop = mkBtn("Stop", "sm", async () => {
          await runPexOp("pex.stop", { name: m.name });
        });
        act.append(bRun, bStop);
      }
      const bUnload = mkBtn("Unload", "sm danger", async () => {
        await runPexOp("pex.unload", { name: m.name });
      });
      act.append(bUnload);
      tbody.appendChild(tr);
    }
  } catch (e) {
    tbody.innerHTML = `<tr><td colspan="5" class="log-err">${e.message}</td></tr>`;
  }
}

async function runPexOp(op, params) {
  try {
    const r = await ble.rpc(op, params);
    $("rpcReply").textContent = JSON.stringify(r, null, 2);
    await refreshPexLoaded();
  } catch (e) {
    appendLog("err", `${op}: ${e.message}`);
  }
}

async function refreshPexFiles() {
  const tbody = $("pexFilesBody");
  try {
    const files = await ble.fsList("pex");
    const pexs = files.filter((f) => !f.dir);
    if (pexs.length === 0) {
      tbody.innerHTML = '<tr><td colspan="3" class="muted">No files in pex/.</td></tr>';
      return;
    }
    tbody.textContent = "";
    for (const f of pexs) {
      const fullPath = `pex/${f.name}`;
      const tr = document.createElement("tr");
      tr.innerHTML = `<td class="mono">${f.name}</td><td class="mono">${fmtBytes(f.size)}</td><td class="row"></td>`;
      const act = tr.lastElementChild;
      if (f.name.endsWith(".pex") && ble.hasNus) {
        act.append(
          mkBtn("Load", "sm", () => runPexOp("pex.load", { path: fullPath })),
          mkBtn("Load+Run", "sm primary", async () => {
            try {
              const base = f.name.replace(/\.(m33|m0p|c5|c6)\.pex$/i, "").replace(/\.pex$/i, "");
              const lst = await ble.rpc("pex.list");
              const already = (lst.ok && lst.result && Array.isArray(lst.result.modules))
                ? lst.result.modules.find((m) => m.name === base)
                : null;
              if (!already) {
                const ld = await ble.rpc("pex.load", { path: fullPath });
                if (!ld.ok) throw new Error(ld.error?.message || "pex.load failed");
              }
              await runPexOp("pex.run", { name: base });
            } catch (e) {
              appendLog("err", `Load+Run: ${e.message}`);
            }
          }),
        );
      }
      act.append(
        mkBtn("Get", "sm", () => downloadToPc(fullPath, f.name)),
        mkBtn("Del", "sm danger", async () => {
          if (!confirm(`Delete ${fullPath}?`)) return;
          await ble.fsDelete(fullPath);
          await refreshPexFiles();
          if (ble.hasNus) await refreshSysBanner();
        }),
      );
      tbody.appendChild(tr);
    }
  } catch (e) {
    tbody.innerHTML = `<tr><td colspan="3" class="log-err">${e.message}</td></tr>`;
  }
}

async function uploadPexFile(file) {
  if (!file) return;
  const remote = `pex/${file.name}`;
  const bytes = new Uint8Array(await file.arrayBuffer());
  $("pexProgressWrap").style.display = "";
  $("pexProgressBar").style.width = "0%";
  $("pexUploadMsg").textContent = `Uploading ${file.name} (${fmtBytes(bytes.length)})...`;
  try {
    await ble.fsUpload(remote, bytes, (done, total, dt) => {
      const pct = total ? (100 * done) / total : 100;
      $("pexProgressBar").style.width = `${pct.toFixed(1)}%`;
      const kbps = dt > 0 ? (done / dt / 1024).toFixed(1) : "0.0";
      $("pexUploadMsg").textContent = `${file.name}: ${done}/${total} B (${pct.toFixed(0)}%) · ${kbps} KB/s`;
    });
    $("pexUploadMsg").textContent = `Uploaded ${remote} (${fmtBytes(bytes.length)})`;
    await refreshPexFiles();
    if (ble.hasNus) await refreshSysBanner();
  } catch (e) {
    $("pexUploadMsg").textContent = `Error: ${e.message}`;
    appendLog("err", e.message);
  }
}

$("btnPexRefresh").addEventListener("click", refreshPexLoaded);
$("btnPexFilesRefresh").addEventListener("click", refreshPexFiles);
$("btnPexUpload").addEventListener("click", () => $("pexFileInput").click());
$("pexFileInput").addEventListener("change", (ev) => {
  const f = ev.target.files[0];
  ev.target.value = "";
  uploadPexFile(f);
});
setupDrop($("pexDrop"), () => $("pexFileInput").click(), uploadPexFile);

// RPC & pex.call
$("opChips").addEventListener("click", (ev) => {
  const chip = ev.target.closest(".chip");
  if (!chip) return;
  $("rpcOp").value = chip.dataset.op;
  $("rpcParams").value = chip.dataset.params;
});

$("btnRpcSend").addEventListener("click", async () => {
  try {
    const op = $("rpcOp").value.trim();
    const params = JSON.parse($("rpcParams").value || "{}");
    const r = await ble.rpc(op, params);
    $("rpcReply").textContent = JSON.stringify(r, null, 2);
  } catch (e) {
    $("rpcReply").textContent = `Error: ${e.message}`;
  }
});

$("btnCallSym").addEventListener("click", async () => {
  try {
    const params = { name: $("callMod").value.trim(), fn: $("callFn").value.trim() };
    const argsRaw = $("callArgs").value.trim();
    if (argsRaw) params.args = JSON.parse(argsRaw);
    const r = await ble.rpc("pex.call", params);
    $("callReply").textContent = JSON.stringify(r, null, 2);
  } catch (e) {
    $("callReply").textContent = `Error: ${e.message}`;
  }
});

// ---- Files (BLE fs_mgmt) ----
async function refreshFs() {
  const tbody = $("fsBody");
  $("fsCwd").textContent = "/" + fsDir;
  $("fsDropDir").textContent = "/" + (fsDir ? fsDir + "/" : "");
  try {
    const files = await ble.fsList(fsDir);
    if (files.length === 0) {
      tbody.innerHTML = '<tr><td colspan="4" class="muted">Directory is empty.</td></tr>';
      return;
    }
    tbody.textContent = "";
    for (const f of files) {
      const fullPath = fsDir ? `${fsDir}/${f.name}` : f.name;
      const tr = document.createElement("tr");
      tr.innerHTML = `
        <td class="mono">${f.dir ? f.name + "/" : f.name}</td>
        <td>${f.dir ? '<span class="pill">DIR</span>' : "file"}</td>
        <td class="mono">${f.dir ? "—" : fmtBytes(f.size)}</td>
        <td class="row"></td>
      `;
      const act = tr.lastElementChild;
      if (f.dir) {
        act.append(mkBtn("Open", "sm primary", () => { fsDir = fullPath; refreshFs(); }));
      } else {
        act.append(
          mkBtn("Download", "sm primary", () => downloadToPc(fullPath, f.name)),
          mkBtn("SHA-256", "sm", async () => {
            const h = await ble.fsHash(fullPath, "sha256");
            $("fsStatus").textContent = `${fullPath}: sha256=${hexOf(h.output)} (${h.len} B)`;
          }),
        );
      }
      act.append(mkBtn("Delete", "sm danger", async () => {
        if (!confirm(`Delete ${fullPath}?`)) return;
        await ble.fsDelete(fullPath);
        await refreshFs();
        if (ble.hasNus) await refreshSysBanner();
      }));
      tbody.appendChild(tr);
    }
  } catch (e) {
    tbody.innerHTML = `<tr><td colspan="4" class="log-err">${e.message}</td></tr>`;
  }
}

async function downloadToPc(remote, filename) {
  $("fsProgressWrap").style.display = "";
  $("fsProgressBar").style.width = "0%";
  $("fsStatus").textContent = `Downloading ${remote}...`;
  try {
    const bytes = await ble.fsDownload(remote, (done, total, dt) => {
      const pct = total ? (100 * done) / total : 100;
      $("fsProgressBar").style.width = `${pct.toFixed(1)}%`;
      const kbps = dt > 0 ? (done / dt / 1024).toFixed(1) : "0.0";
      $("fsStatus").textContent = `get ${remote}: ${done}/${total} B (${pct.toFixed(0)}%) · ${kbps} KB/s`;
    });
    const blob = new Blob([bytes], { type: "application/octet-stream" });
    const url = URL.createObjectURL(blob);
    const a = document.createElement("a");
    a.href = url;
    a.download = filename;
    a.click();
    setTimeout(() => URL.revokeObjectURL(url), 5000);
    $("fsStatus").textContent = `Downloaded ${remote} (${fmtBytes(bytes.length)})`;
  } catch (e) {
    $("fsStatus").textContent = `Error: ${e.message}`;
    appendLog("err", `fsUpload(${remote}): ${e.message}`);
  }
}

async function uploadFsFile(file) {
  if (!file) return;
  const remote = fsDir ? `${fsDir}/${file.name}` : file.name;
  const bytes = new Uint8Array(await file.arrayBuffer());
  if (lastFsStats && typeof lastFsStats.free === "number" && bytes.length > lastFsStats.free) {
    const msg = `Not enough space: ${file.name} is ${fmtBytes(bytes.length)}, only ${fmtBytes(lastFsStats.free)} free on LittleFS.`;
    $("fsStatus").textContent = `Error: ${msg}`;
    appendLog("err", msg);
    return;
  }
  $("fsProgressWrap").style.display = "";
  $("fsProgressBar").style.width = "0%";
  $("fsStatus").textContent = `Uploading ${remote} (${fmtBytes(bytes.length)})...`;
  try {
    await ble.fsUpload(remote, bytes, (done, total, dt) => {
      const pct = total ? (100 * done) / total : 100;
      $("fsProgressBar").style.width = `${pct.toFixed(1)}%`;
      const kbps = dt > 0 ? (done / dt / 1024).toFixed(1) : "0.0";
      $("fsStatus").textContent = `put ${remote}: ${done}/${total} B (${pct.toFixed(0)}%) · ${kbps} KB/s`;
    });
    $("fsStatus").textContent = `Uploaded ${remote} (${fmtBytes(bytes.length)})`;
    await refreshFs();
    if (ble.hasNus) await refreshSysBanner();
  } catch (e) {
    $("fsStatus").textContent = `Error: ${e.message}`;
    appendLog("err", `fsUpload(${remote}): ${e.message}`);
    if (ble.hasNus) await refreshSysBanner();
  }
}

$("btnFsRefresh").addEventListener("click", async () => {
  await refreshFs();
  if (ble.hasNus) await refreshSysBanner();
});
$("btnFsUp").addEventListener("click", () => {
  const parts = fsDir.split("/").filter(Boolean);
  parts.pop();
  fsDir = parts.join("/");
  refreshFs();
});
$("btnFsUpload").addEventListener("click", () => $("fsUploadInput").click());
$("fsUploadInput").addEventListener("change", (ev) => {
  const f = ev.target.files[0];
  ev.target.value = "";
  uploadFsFile(f);
});
setupDrop($("fsDrop"), () => $("fsUploadInput").click(), uploadFsFile);

// ---- Firmware OTA ----
async function refreshOtaSlots() {
  const tbody = $("otaSlotsBody");
  try {
    const st = await ble.otaStateRead();
    const imgs = st.images || [];
    tbody.textContent = "";
    for (const im of imgs) {
      const flags = [];
      if (im.active) flags.push('<span class="pill ok">active</span>');
      if (im.confirmed) flags.push('<span class="pill ok">confirmed</span>');
      if (im.pending) flags.push('<span class="pill warn">pending</span>');
      if (!im.bootable) flags.push('<span class="pill err">empty</span>');
      const tr = document.createElement("tr");
      const h = im.hash instanceof Uint8Array ? hexOf(im.hash) : "";
      tr.innerHTML = `
        <td class="mono">${im.slot}</td>
        <td class="mono">v${im.version || "0.0.0"}</td>
        <td>${flags.join(" ") || "—"}</td>
        <td class="mono" title="${h}">${h ? h.slice(0, 16) + "…" : "—"}</td>
      `;
      tbody.appendChild(tr);
    }
    const di = await ble.otaDeltaInfo();
    if (di) {
      $("otaDeltaInfo").textContent = `Delta v${di.proto} supported · active base=${fmtBytes(di.len)} sha=${hexOf(di.sha).slice(0, 16)}… body=${!!di.body}`;
    } else {
      $("otaDeltaInfo").textContent = "Legacy firmware (no delta/MCUboot support — use raw .smp.bin).";
    }
  } catch (e) {
    tbody.innerHTML = `<tr><td colspan="4" class="log-err">${e.message}</td></tr>`;
  }
}

async function selectOtaFile(file) {
  if (!file) return;
  selectedOtaFile = file;
  selectedOtaBytes = new Uint8Array(await file.arrayBuffer());
  const info = inspectFirmwareBytes(selectedOtaBytes);
  $("otaFileMeta").textContent = `${file.name} · ${info.format} · v${info.version} · ${fmtBytes(info.size)}`;
  $("otaProgressBar").style.width = "0%";
  $("otaProgressText").textContent = "Ready to upload";
  updateUiConnected();
}

async function doOtaUpload(armAndReset) {
  if (!selectedOtaBytes) return;
  $("btnOtaUpload").disabled = true;
  $("btnOtaUpgrade").disabled = true;
  try {
    await ble.otaUpload(selectedOtaBytes, (done, total, dt) => {
      const pct = total ? (100 * done) / total : 100;
      $("otaProgressBar").style.width = `${pct.toFixed(1)}%`;
      const kbps = dt > 0 ? (done / dt / 1024).toFixed(1) : "0.0";
      $("otaProgressText").textContent = `${done.toLocaleString()}/${total.toLocaleString()} B (${pct.toFixed(1)}%) · ${kbps} KB/s`;
    });
    const st = await ble.otaStateRead();
    await refreshOtaSlots();
    if (armAndReset) {
      const inactive = (st.images || []).find((im) => !im.active);
      if (!inactive || !inactive.hash) throw new Error("No inactive slot hash reported");
      $("otaProgressText").textContent = `Arming slot ${inactive.slot}...`;
      await ble.otaArm(inactive.hash);
      $("otaProgressText").textContent = "Sending OS Reset — reconnect after reboot and click Confirm Active.";
      await ble.osReset();
    } else {
      $("otaProgressText").textContent = "Upload verified in inactive slot.";
    }
  } catch (e) {
    $("otaProgressText").textContent = `Error: ${e.message}`;
    appendLog("err", e.message);
  } finally {
    updateUiConnected();
  }
}

$("btnOtaRefresh").addEventListener("click", refreshOtaSlots);
$("btnOtaConfirm").addEventListener("click", async () => {
  try {
    await ble.otaConfirm();
    $("otaProgressText").textContent = "Active firmware confirmed!";
    await refreshOtaSlots();
  } catch (e) {
    $("otaProgressText").textContent = `Error: ${e.message}`;
  }
});
$("btnOtaReset").addEventListener("click", async () => {
  if (!confirm("Reboot device now?")) return;
  await ble.osReset();
});
$("btnOtaUpload").addEventListener("click", () => doOtaUpload(false));
$("btnOtaUpgrade").addEventListener("click", () => doOtaUpload(true));
$("otaFileInput").addEventListener("change", (ev) => selectOtaFile(ev.target.files[0]));
setupDrop($("otaDrop"), () => $("otaFileInput").click(), selectOtaFile);

// ---- Settings & Wi-Fi ----
async function refreshBleCfg() {
  try {
    const r = await ble.rpc("bt.discoverable");
    if (!r.ok) return;
    const c = r.result;
    $("cfgBleMode").value = c.ble_mode || "recent_boot";
    $("cfgBootS").value = c.ble_boot_timeout_s ?? 300;
    $("cfgAdvMs").value = c.ble_adv_interval_ms ?? 100;
    $("cfgBleWs").checked = c.ble_ws !== false;
    $("cfgBleSmp").checked = !!c.ble_smp;
    $("cfgRaw").textContent = JSON.stringify(c, null, 2);
  } catch (e) {
    $("cfgRaw").textContent = `Error: ${e.message}`;
  }
}

$("btnCfgRefresh").addEventListener("click", refreshBleCfg);
$("btnCfgSave").addEventListener("click", async () => {
  try {
    const r = await ble.rpc("bt.discoverable", {
      ble_mode: $("cfgBleMode").value,
      ble_boot_timeout_s: Number($("cfgBootS").value),
      ble_adv_interval_ms: Number($("cfgAdvMs").value),
      ble_ws: $("cfgBleWs").checked,
    });
    await ble.rpc("bt.smp", { enabled: $("cfgBleSmp").checked });
    $("cfgRaw").textContent = JSON.stringify(r, null, 2);
    await refreshBleCfg();
  } catch (e) {
    $("cfgRaw").textContent = `Error: ${e.message}`;
  }
});

$("btnWifiStatus").addEventListener("click", async () => {
  const r = await ble.rpc("wifi.status");
  $("wifiOut").textContent = JSON.stringify(r, null, 2);
});
$("btnSysInfo").addEventListener("click", async () => {
  const r = await ble.rpc("sys.info");
  $("wifiOut").textContent = JSON.stringify(r, null, 2);
});
$("btnWifiSave").addEventListener("click", async () => {
  const ssid = $("wifiSsid").value.trim();
  const password = $("wifiPass").value;
  if (!ssid) return;
  try {
    const r = await ble.rpc("wifi.set", { ssid, password });
    $("wifiOut").textContent = JSON.stringify(r, null, 2);
  } catch (e) {
    $("wifiOut").textContent = `Error: ${e.message}`;
  }
});

// ---- Live Console ----
$("consoleFilter").addEventListener("input", renderConsole);
$("btnConsoleClear").addEventListener("click", () => { consoleEntries.length = 0; renderConsole(); });

async function sendConsoleLine() {
  const raw = $("consoleCmd").value.trim();
  if (!raw) return;
  try {
    const obj = JSON.parse(raw);
    const op = obj.op;
    if (!op) throw new Error('JSON must contain "op"');
    $("consoleCmd").value = "";
    await ble.rpc(op, obj.params || {});
  } catch (e) {
    appendLog("err", e.message);
  }
}
$("btnConsoleSend").addEventListener("click", sendConsoleLine);
$("consoleCmd").addEventListener("keydown", (ev) => { if (ev.key === "Enter") sendConsoleLine(); });

// ---- Helpers ----
function mkBtn(label, cls, fn) {
  const b = document.createElement("button");
  b.textContent = label;
  b.className = cls;
  b.addEventListener("click", async () => {
    try { await fn(); } catch (e) { appendLog("err", e.message); }
  });
  return b;
}

function setupDrop(el, onClick, onFile) {
  el.addEventListener("click", onClick);
  el.addEventListener("dragover", (ev) => { ev.preventDefault(); el.classList.add("over"); });
  el.addEventListener("dragleave", () => el.classList.remove("over"));
  el.addEventListener("drop", (ev) => {
    ev.preventDefault();
    el.classList.remove("over");
    if (ev.dataTransfer.files.length) onFile(ev.dataTransfer.files[0]);
  });
}

// Initial Web Bluetooth capability check
if (!navigator.bluetooth) {
  showWarn("Web Bluetooth is not enabled in this browser. Open in Chrome, Brave, or Edge via http://localhost (on Linux, enable chrome://flags/#enable-experimental-web-platform-features).");
}
updateUiConnected();
