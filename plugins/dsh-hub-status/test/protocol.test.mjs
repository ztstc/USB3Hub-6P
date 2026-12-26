import assert from 'node:assert/strict'
import { once } from 'node:events'
import { test } from 'node:test'
import dgram from 'node:dgram'
import {
  broadcastFor,
  broadcastTargets,
  encodeQuery,
  encodeStatus,
  isDiscoveryQuery,
  normalizeConfig,
  summarizeAgents,
} from '../lib/protocol.js'
import { apply } from '../index.js'

test('normalizeConfig applies defaults and bounds', () => {
  assert.deepEqual(normalizeConfig(), { port: 19821, intervalMs: 1000 })
  assert.deepEqual(normalizeConfig({ port: 99999, intervalMs: 1 }), { port: 19821, intervalMs: 250 })
  assert.deepEqual(normalizeConfig({ port: 20000, intervalMs: 99999 }), { port: 20000, intervalMs: 4000 })
})

test('summarizeAgents counts only running agents as working', () => {
  assert.deepEqual(summarizeAgents([]), { working: false, active: 0, live: 0 })
  assert.deepEqual(summarizeAgents([{ status: 'idle' }, { status: 'running' }, { status: 'running' }]), {
    working: true,
    active: 2,
    live: 3,
  })
})

test('status payload is versioned, compact and carries no session content', () => {
  const packet = JSON.parse(encodeStatus({ working: true, active: 1, live: 2 }, 42))
  assert.deepEqual(packet, { t: 'dsh_status', v: 1, working: true, active: 1, live: 2, seq: 42 })
  assert.deepEqual(Object.keys(packet).sort(), ['active', 'live', 'seq', 't', 'v', 'working'])
  assert.deepEqual(JSON.parse(encodeStatus({ working: false, active: 0, live: 0 }, -5)), {
    t: 'dsh_status', v: 1, working: false, active: 0, live: 0, seq: 0,
  })
})

test('discovery parser accepts only v1 dsh_query packets', () => {
  assert.equal(isDiscoveryQuery(encodeQuery()), true)
  assert.equal(isDiscoveryQuery(Buffer.from('{"t":"dsh_query","v":1}')), true)
  assert.equal(isDiscoveryQuery('{"t":"dsh_status","v":1}'), false)
  assert.equal(isDiscoveryQuery('{"t":"dsh_query","v":2}'), false)
  assert.equal(isDiscoveryQuery('not-json'), false)
})

test('broadcast helpers cover IPv4 subnets and skip loopback, link-local and /32', () => {
  assert.equal(broadcastFor({ address: '192.168.31.10', netmask: '255.255.255.0', family: 'IPv4', internal: false }), '192.168.31.255')
  assert.equal(broadcastFor({ address: '10.8.9.4', netmask: '255.255.0.0', family: 'IPv4', internal: false }), '10.8.255.255')
  assert.equal(broadcastFor({ address: '127.0.0.1', netmask: '255.0.0.0', family: 'IPv4', internal: true }), null)
  assert.equal(broadcastFor({ address: '169.254.2.3', netmask: '255.255.0.0', family: 'IPv4', internal: false }), null)
  assert.equal(broadcastFor({ address: '192.168.1.2', netmask: '255.255.255.255', family: 'IPv4', internal: false }), null)
  assert.deepEqual(broadcastTargets({
    Ethernet: [{ address: '192.168.1.20', netmask: '255.255.255.0', family: 'IPv4', internal: false }],
    Loopback: [{ address: '127.0.0.1', netmask: '255.0.0.0', family: 'IPv4', internal: true }],
  }), ['255.255.255.255', '192.168.1.255'])
})

function fakeContext(agents) {
  let cleanup
  const listeners = new Map()
  const warnings = []
  return {
    agents: { list: () => agents },
    logger: () => ({
      debug() {},
      info() {},
      warn: message => warnings.push(message),
      error: message => warnings.push(message),
    }),
    effect(fn) {
      cleanup = fn()
    },
    on(name, fn) {
      const list = listeners.get(name) ?? []
      list.push(fn)
      listeners.set(name, list)
      return () => {
        listeners.set(name, (listeners.get(name) ?? []).filter(item => item !== fn))
      }
    },
    dispose() {
      cleanup?.()
    },
    warnings,
  }
}

async function freeUdpPort() {
  const probe = dgram.createSocket('udp4')
  probe.bind(0, '127.0.0.1')
  await once(probe, 'listening')
  const { port } = probe.address()
  probe.close()
  return port
}

async function queryStatus(client, port, timeoutMs = 800) {
  client.send(encodeQuery(), port, '127.0.0.1')
  const [message] = await Promise.race([
    once(client, 'message'),
    new Promise((_, reject) => setTimeout(() => reject(new Error('UDP query timed out')), timeoutMs)),
  ])
  return JSON.parse(message.toString('utf8'))
}

test('apply tracks Agent.status, answers HUB discovery and releases its socket', async () => {
  const port = await freeUdpPort()
  const agents = [{ status: 'idle' }]
  const ctx = fakeContext(agents)
  const client = dgram.createSocket('udp4')
  client.bind(0, '127.0.0.1')
  await once(client, 'listening')

  apply(ctx, { port, intervalMs: 1000 })
  try {
    let reply
    // The plugin binds asynchronously; a dropped first query is expected.
    for (let attempt = 0; attempt < 5; attempt += 1) {
      try {
        reply = await queryStatus(client, port, 150)
        break
      } catch {
        // Retry until bind() has completed.
      }
    }
    assert.deepEqual(reply && { working: reply.working, active: reply.active, live: reply.live }, {
      working: false, active: 0, live: 1,
    })

    agents[0].status = 'running'
    const busy = await queryStatus(client, port)
    assert.equal(busy.t, 'dsh_status')
    assert.equal(busy.working, true)
    assert.equal(busy.active, 1)
    assert.equal(busy.live, 1)

    agents.push({ status: 'running' })
    const two = await queryStatus(client, port)
    assert.equal(two.active, 2)
    assert.equal(two.live, 2)

    ctx.dispose()
    assert.deepEqual(ctx.warnings, [])
    const rebound = dgram.createSocket('udp4')
    rebound.bind(port, '127.0.0.1')
    await once(rebound, 'listening')
    rebound.close()
  } finally {
    ctx.dispose()
    client.close()
  }
})
