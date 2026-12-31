--[[
Monitor a connected USB power meter (via the usb_meter PEX module) and POST
a JSON webhook when a metric ("power", "ibus", or "vbus") stays below a
configured threshold for HOLD_SECONDS.

Start on the gateway:
  {"op":"script.start","params":{"name":"meter_threshold_alert"}}

Inspect live state while running:
  {"op":"script.eval","params":{"chunk":"return json.encode(meter_alert.last)"}}

Needs the usb_meter PEX module running. require("usb_meter") exposes:
  um.meters()                         -> connected meter descriptors + channels
  um.get(target, field)               -> zero-alloc scalar getter ("vbus", "ibus",
                                         "power", "dp", "raw.vbus", 1..N, ...)
  um.latest([target])                 -> full latest sample table + raw[]
  um.samples([target], [since_seq], [max_n])
                                      -> ring-buffered raw ADC samples, last_seq
  um.control(target, cmd [, params])  -> "start", "stop", "rate", "reset_counters"

Memory note (Fruit Jam 24 KB Lua heap):
  The steady-state polling loop uses um.get() exclusively (zero table
  allocations per poll). Tables and JSON are only built when firing an alert
  or when draining a small bounded batch of raw ADC samples via um.samples().
]]

meter_alert = {}

-- ---- User configuration -----------------------------------------------------
local TARGET            = nil      -- nil = first active meter, or dev_id / serial / model prefix
local METRIC            = "power"  -- "power" (W), "ibus" (A), "vbus" (V), or any channel id
local THRESHOLD         = 1.0      -- trigger when metric stays below this value
local RECOVER_THRESHOLD = 1.5      -- hysteresis: must rise >= this to re-arm alert
local HOLD_SECONDS      = 60       -- seconds continuously below THRESHOLD before firing
local COOLDOWN_SECONDS  = 300      -- minimum seconds between repeated alerts
local POLL_MS           = 1000     -- poll cadence (ms)
local STALE_MS          = 10000    -- ignore samples older than this (ms)
local HTTP_TIMEOUT_MS   = 10000    -- HTTP POST timeout (ms)

-- Endpoint: MQTT HTTP bridge, Home Assistant webhook, ntfy, etc.
local WEBHOOK_URL       = "http://192.168.1.10:8123/api/webhook/usb_meter_low_power"
local WEBHOOK_HEADERS   = { ["Content-Type"] = "application/json" }

-- Optional: attach a short tail of raw ADC ring samples in each alert payload
local INCLUDE_RAW_TAIL  = true
local RAW_TAIL_MAX      = 8        -- keep small (<= 16) on a 24 KB Lua heap

-- ---- State ------------------------------------------------------------------
local S = {
  started_ms  = sys.ms(),
  state       = "idle",   -- "idle" | "below_hold" | "alerted" | "no_meter" | "stale"
  metric      = METRIC,
  value       = nil,
  alerts_sent = 0,
  last_http   = nil,
  last_err    = nil,
}
meter_alert.last = S

local function get_um()
  -- Guard with pex.info so a stopped/unloaded module is not unexpectedly loaded.
  if not (pex and pex.info and pex.info("usb_meter")) then return nil end
  return require("usb_meter")
end

-- Pull recent raw ADC samples from the meter's live RAM ring without double-counting.
local function read_raw_tail(um, since_seq)
  local batch, last_seq = um.samples(TARGET, since_seq, RAW_TAIL_MAX)
  if not batch then return nil, since_seq end
  local out = {}
  for i = 1, #batch do
    local s = batch[i]
    out[i] = {
      seq   = s.seq,
      ts_us = s.ts_us,
      vbus  = s.vbus,
      ibus  = s.ibus,
      power = s.power,
      raw   = s.raw, -- exact unscaled int32 ADC channel values { [1]=v0, [2]=v1, ... }
    }
  end
  return out, last_seq
end

local function post_alert(um, val, held_s, last_seq)
  local latest = um.latest(TARGET)
  local payload = {
    event      = "usb_meter.threshold_low",
    metric     = METRIC,
    value      = val,
    threshold  = THRESHOLD,
    held_s     = held_s,
    vbus_v     = latest and latest.vbus or um.get(TARGET, "vbus"),
    ibus_a     = latest and latest.ibus or um.get(TARGET, "ibus"),
    power_w    = latest and latest.power or um.get(TARGET, "power"),
    raw_vbus   = um.get(TARGET, "raw.vbus"),
    raw_ibus   = um.get(TARGET, "raw.ibus"),
    serial     = latest and latest.serial or nil,
    model      = latest and latest.model or nil,
    energy_wh  = latest and latest.energy_wh or um.get(TARGET, "energy_wh"),
    charge_ah  = latest and latest.charge_ah or um.get(TARGET, "charge_ah"),
    uptime_ms  = sys.ms(),
  }

  local next_seq = last_seq
  if INCLUDE_RAW_TAIL then
    local tail, seq = read_raw_tail(um, last_seq)
    next_seq = seq
    if tail and #tail > 0 then
      payload.raw_samples = tail
    end
  end

  local body, jerr = json.encode(payload)
  if not body then
    S.last_err = "json.encode: " .. tostring(jerr)
    log.warn("meter_alert: " .. S.last_err)
    return false, next_seq
  end

  local id, err = http.start{
    method     = "POST",
    url        = WEBHOOK_URL,
    headers    = WEBHOOK_HEADERS,
    body       = body,
    timeout_ms = HTTP_TIMEOUT_MS,
  }
  if not id then
    S.last_err = "http.start: " .. tostring(err)
    log.warn("meter_alert: " .. S.last_err)
    return false, next_seq
  end

  local res, aerr = http.await(id, HTTP_TIMEOUT_MS)
  if not res then
    S.last_err = "http.await: " .. tostring(aerr)
    log.warn("meter_alert: " .. S.last_err)
    return false, next_seq
  end
  if res.error then
    S.last_err = tostring(res.error) .. ": " .. tostring(res.message)
    log.warn("meter_alert: POST failed: " .. S.last_err)
    return false, next_seq
  end

  S.last_http = res.status
  S.last_err = nil
  S.alerts_sent = S.alerts_sent + 1
  log.info(("meter_alert: POST %s -> HTTP %s (%s=%.3f < %.3f for %.1fs)")
           :format(WEBHOOK_URL, tostring(res.status), METRIC, val, THRESHOLD, held_s))
  return (res.status and res.status >= 200 and res.status < 300), next_seq
end

-- ---- Main monitor loop ------------------------------------------------------
log.info(("meter_alert: watching %s < %.3f (recover >= %.3f, hold %ds, cooldown %ds)")
         :format(METRIC, THRESHOLD, RECOVER_THRESHOLD, HOLD_SECONDS, COOLDOWN_SECONDS))

local below_since_ms = nil
local alerted        = false
local last_alert_ms  = nil
local last_seq       = nil

while true do
  local um = get_um()
  if not um then
    S.state = "no_meter"
    below_since_ms = nil
  else
    -- Zero-allocation scalar reads from usb_meter.pex
    local age_ms = um.get(TARGET, "age_ms")
    local val    = um.get(TARGET, METRIC)
    local cur_seq = um.get(TARGET, "seq")

    if not val or not age_ms then
      S.state = "no_meter"
      S.value = nil
      below_since_ms = nil
    elseif age_ms > STALE_MS then
      S.state = "stale"
      S.value = val
      below_since_ms = nil
    else
      S.value = val
      local now = sys.ms()

      -- Advance baseline seq while idle so raw_tail captures samples around the event
      if not last_seq and cur_seq then
        last_seq = cur_seq
      end

      if val < THRESHOLD then
        if not below_since_ms then
          below_since_ms = now
          S.state = "below_hold"
          log.info(("meter_alert: %s=%.3f dropped below %.3f"):format(METRIC, val, THRESHOLD))
        end

        local held_s = (now - below_since_ms) / 1000
        local cool_ok = (not last_alert_ms) or ((now - last_alert_ms) >= COOLDOWN_SECONDS * 1000)

        if (not alerted) and held_s >= HOLD_SECONDS and cool_ok then
          local ok, new_seq = post_alert(um, val, held_s, last_seq)
          last_seq = new_seq
          last_alert_ms = now
          alerted = true
          S.state = "alerted"
          if not ok then
            -- Allow retry after cooldown even if webhook temporarily failed
            log.warn("meter_alert: alert delivery failed; will retry after cooldown")
          end
        end
      else
        below_since_ms = nil
        if alerted and val >= RECOVER_THRESHOLD then
          alerted = false
          log.info(("meter_alert: %s=%.3f recovered (>= %.3f), re-armed")
                   :format(METRIC, val, RECOVER_THRESHOLD))
        end
        S.state = alerted and "alerted" or "idle"
        -- Periodically advance seq cursor while healthy so raw_tail stays fresh
        if cur_seq then last_seq = cur_seq end
      end
    end
  end

  sys.sleep(POLL_MS)
end
