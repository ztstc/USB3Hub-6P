import os from 'node:os'

export const PROTOCOL_VERSION = 1
export const DEFAULT_PORT = 19821
export const DEFAULT_INTERVAL_MS = 1000
export const MIN_INTERVAL_MS = 250
export const MAX_INTERVAL_MS = 4000

/**
 * Keep the plugin's optional YAML config small and safe to hand-edit.
 * The firmware currently listens on 19821; changing port here also requires
 * rebuilding the firmware with the same DSH_STATUS_UDP_PORT.
 */
export function normalizeConfig(config = {}) {
  const port = Number.isInteger(config?.port) && config.port >= 1 && config.port <= 65535
    ? config.port
    : DEFAULT_PORT
  const rawInterval = Number(config?.intervalMs)
  const intervalMs = Number.isFinite(rawInterval)
    ? Math.min(MAX_INTERVAL_MS, Math.max(MIN_INTERVAL_MS, Math.trunc(rawInterval)))
    : DEFAULT_INTERVAL_MS
  return { port, intervalMs }
}

/**
 * The public Agent shape exposes `status` as a mirrored lifecycle property.
 * A live agent counts as working while that property is `running`.
 */
export function summarizeAgents(agents) {
  let live = 0
  let active = 0
  for (const agent of agents ?? []) {
    live += 1
    let status
    try {
      status = agent?.status
    } catch {
      status = undefined
    }
    if (status === 'running') active += 1
  }
  return {
    working: active > 0,
    active: Math.min(active, 255),
    live: Math.min(live, 255),
  }
}

function asByte(value) {
  return Math.min(255, Math.max(0, Math.trunc(Number(value) || 0)))
}

/** Only coarse state and counters leave the process: no titles, prompts or tool data. */
export function encodeStatus(summary, seq) {
  return JSON.stringify({
    t: 'dsh_status',
    v: PROTOCOL_VERSION,
    working: summary?.working === true,
    active: asByte(summary?.active),
    live: asByte(summary?.live),
    seq: Number.isInteger(seq) && seq >= 0 ? seq : 0,
  })
}

export function encodeQuery() {
  return JSON.stringify({ t: 'dsh_query', v: PROTOCOL_VERSION })
}

export function isDiscoveryQuery(input) {
  try {
    const value = typeof input === 'string' ? JSON.parse(input) : JSON.parse(input.toString('utf8'))
    return value?.t === 'dsh_query' && value?.v === PROTOCOL_VERSION
  } catch {
    return false
  }
}

function ipv4ToUint(address) {
  const parts = String(address ?? '').split('.')
  if (parts.length !== 4) return null
  let value = 0
  for (const part of parts) {
    if (!/^\d+$/.test(part)) return null
    const octet = Number(part)
    if (!Number.isInteger(octet) || octet < 0 || octet > 255) return null
    value = ((value << 8) | octet) >>> 0
  }
  return value
}

function uintToIpv4(value) {
  return [24, 16, 8, 0].map(shift => (value >>> shift) & 255).join('.')
}

/** Return the directed IPv4 broadcast address for one OS interface record. */
export function broadcastFor(iface) {
  if (!iface || iface.internal || iface.family !== 'IPv4') return null
  const address = ipv4ToUint(iface.address)
  const mask = ipv4ToUint(iface.netmask)
  if (address === null || mask === null || mask === 0) return null

  // Link-local autoconfiguration is not a useful path to the HUB's Wi-Fi LAN.
  if ((address >>> 16) === 0xa9fe) return null
  const broadcast = (address | (~mask >>> 0)) >>> 0
  if (broadcast === address || broadcast === 0xffffffff) return null
  return uintToIpv4(broadcast)
}

/** Limited broadcast plus one directed broadcast per active IPv4 subnet. */
export function broadcastTargets(interfaces = os.networkInterfaces()) {
  const targets = new Set(['255.255.255.255'])
  for (const entries of Object.values(interfaces ?? {})) {
    for (const iface of entries ?? []) {
      const address = broadcastFor(iface)
      if (address) targets.add(address)
    }
  }
  return [...targets]
}
