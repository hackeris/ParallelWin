// SPDX-License-Identifier: GPL-3.0-or-later
// Use the same normalized center for a collapsed and expanded panel.
export function dockOffset(center: number, extent: number, size: number): number {
  const gap = Math.min(10, Math.max(0, (extent - size) / 2));
  return Math.max(gap, Math.min(extent - size - gap, center * extent - size / 2));
}

export function movedCenter(origin: number, delta: number, extent: number, size: number): number {
  if (extent <= size) return 0.5;
  return (dockOffset((origin + delta) / extent, extent, size) + size / 2) / extent;
}
