import dgram from 'node:dgram'
import os from 'node:os'
import {
  broadcastTargets,
  encodeStatus,
  isDiscoveryQuery,
  normalizeConfig,
  summarizeAgents,
} from './lib/protocol.js'

export const name = 'dsh-hub-status'
export const inject = ['agents']

/**
 * Host-only DSH plugin. It publishes a tiny UDP heartbeat and answers HUB
 * discovery queries; no browser code or Host HTTP route is involved.
 */
export function apply(ctx, config = {}) {
  const options = normalizeConfig(config)
  const logger = ctx.logger('dsh-hub-status')
  let sequence = 0
  let ready = false
  let disposed = false

  ctx.effect(() => {
    const socket = dgram.createSocket({ type: 'udp4', reuseAddr: true })

    const snapshot = () => summarizeAgents(ctx.agents.list())
    const nextStatus = () => encodeStatus(snapshot(), ++sequence)

    const send = (packet, port, address) => {
      socket.send(packet, port, address, error => {
        if (error && !disposed) {
          logger.debug('UDP send to ' + address + ':' + port + ' failed: ' + error.message)
        }
      })
    }

    const publish = () => {
      if (!ready || disposed) return
      for (const address of broadcastTargets(os.networkInterfaces())) {
        send(nextStatus(), options.port, address)
      }
    }

    socket.on('message', (message, remote) => {
      if (!ready || disposed || !isDiscoveryQuery(message)) return
      send(nextStatus(), remote.port, remote.address)
    })

    socket.on('error', error => {
      if (!disposed) logger.warn('UDP socket error: ' + error.message)
    })

    socket.bind(options.port, '0.0.0.0', () => {
      if (disposed) return
      ready = true
      try {
        socket.setBroadcast(true)
      } catch (error) {
        logger.warn('Could not enable UDP broadcast: ' + error.message)
      }
      logger.info('DSH work status broadcasting on UDP ' + options.port
        + ' every ' + options.intervalMs + ' ms')
      publish()
    })

    const timer = setInterval(publish, options.intervalMs)
    const stops = [
      ctx.on('agent/status', publish),
      ctx.on('agent/created', publish),
      ctx.on('agent/disposed', publish),
    ]

    return () => {
      disposed = true
      ready = false
      clearInterval(timer)
      for (const stop of stops) {
        try {
          stop?.()
        } catch {
          // The owning context may already have disposed this listener.
        }
      }
      try {
        socket.removeAllListeners('message')
        socket.close()
      } catch {
        // Closing an unbound or already-closed dgram socket is harmless.
      }
    }
  })
}
