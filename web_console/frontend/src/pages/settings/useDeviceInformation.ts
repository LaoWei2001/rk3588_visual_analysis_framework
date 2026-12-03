import { useEffect, useState } from 'react'
import { apiErrorMessage, fetchDeviceInformation } from '../../api/client'
import type { DeviceInformation } from '../../api/client'

export function useDeviceInformation(intervalMs: number) {
  const [information, setInformation] = useState<DeviceInformation | null>(null)
  const [fetching, setFetching] = useState(true)
  const [error, setError] = useState('')

  useEffect(() => {
    let alive = true
    let pending = false
    let initial = true
    const controller = new AbortController()
    const refresh = async () => {
      if (pending || document.visibilityState === 'hidden') return
      pending = true
      if (initial) setFetching(true)
      try {
        const value = await fetchDeviceInformation(controller.signal)
        if (alive) {
          setInformation(previous => previous?.performance && value.performance && previous.performance.sampled_at > value.performance.sampled_at
            ? { ...value, performance: previous.performance } : value)
          setError('')
        }
      } catch (failure) {
        if (alive) setError(apiErrorMessage(failure))
      } finally {
        pending = false
        initial = false
        if (alive) setFetching(false)
      }
    }
    void refresh()
    const timer = window.setInterval(() => { void refresh() }, intervalMs)
    const visible = () => { if (document.visibilityState === 'visible') void refresh() }
    document.addEventListener('visibilitychange', visible)
    return () => { alive = false; controller.abort(); window.clearInterval(timer); document.removeEventListener('visibilitychange', visible) }
  }, [intervalMs])

  return { information, setInformation, fetching, error }
}
