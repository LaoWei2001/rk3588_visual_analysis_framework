export function formatBytes(value: number, { largeDecimals = 1, smallDecimals = 0 }: { largeDecimals?: number; smallDecimals?: number } = {}): string {
  if (!Number.isFinite(value) || value <= 0) return '0 B'
  const units = ['B', 'KB', 'MB', 'GB', 'TB']
  let amount = value
  let unit = 0
  while (amount >= 1024 && unit < units.length - 1) {
    amount /= 1024
    unit += 1
  }
  const decimals = unit === 0 ? 0 : (amount >= 10 ? smallDecimals : largeDecimals)
  return `${amount.toFixed(decimals)} ${units[unit]}`
}
