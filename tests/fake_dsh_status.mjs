#!/usr/bin/env node
/**
 * Local protocol peer for visually testing the HUB's DSH status states without
 * touching a real DSH session. Disable the real dsh-hub-status plugin first
 * because both instances bind UDP 19821.
 *
 *   node tests/fake_dsh_status.mjs --idle --duration 30
 *   node tests/fake_dsh_status.mjs --working --active 2 --duration 30
 */
import dgram from 'node:dgram'
import {
  broadcastTargets,
  encodeStatus,
  isDiscoveryQuery,
} from '../plugins/dsh-hub-status/lib/protocol.js'

const args = process.argv.slice(2)
const has = name => args.includes(name)
const value = (name, fallback) => {
  const at = args.indexOf(name)
  return at >= 0 && args[at + 1] !== undefined ? Number(args[at + 1]) : fallback
}
const port = value('--port', 19821)
const durationSec = value('--duration', 30)
const active = has('--idle') ? 0 : value('--active', 1)
const live = Math.max(active, value('--live', Math.max(1, active)))
let seq = 0

const socket = dgram.createSocket({ type: 'udp4', reuseAddr: true })
function status() {
  return encodeStatus({ working: active > 0, active, live }, ++seq)
}
function reply(port, address) {
  socket.send(status(), port, address)
}
socket.on('message', (message, remote) => {
  if (isDiscoveryQuery(message)) {
    console.log(`query from ${remote.address}:${remote.port} -> ${active > 0 ? 'working' : 'idle'}`)
    reply(remote.port, remote.address)
  }
})
socket.bind(port, '0.0.0.0', () => {
  socket.setBroadcast(true)
  const publish = () => {
    for (const address of broadcastTargets()) socket.send(status(), port, address)
  }
  publish()
  console.log(`fake DSH status on UDP ${port}: active=${active}, live=${live}, for ${durationSec}s`)
  const timer = setInterval(publish, 1000)
  setTimeout(() => {
    clearInterval(timer)
    socket.close()
  }, durationSec * 1000)
})
