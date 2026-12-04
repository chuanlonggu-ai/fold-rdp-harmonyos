export interface MonitorRect {
  x: number;
  y: number;
  w: number;
  h: number;
}

export interface ScreenSettings {
  width: number;
  height: number;
  scale: number;
}

export function parseScreenSettings(width: string, height: string, scale: string): ScreenSettings | null {
  const automatic = width === '' && height === '';
  if (!automatic && (!/^\d+$/.test(width) || !/^\d+$/.test(height))) return null;
  const w = Number(width), h = Number(height);
  if (!automatic && (w < 16 || h < 16 || w > 8192 || h > 8192 || w*h > 24*1024*1024)) return null;
  if (scale !== '' && (!/^\d+$/.test(scale) || Number(scale) < 50 || Number(scale) > 300)) return null;
  return {width:w, height:h, scale:Number(scale)};
}

// Apple Screen Sharing may negotiate a different main display at the login window.
export function suggestedMonitorLayout(dw: number, dh: number): string {
  if (dh !== 2270 || (dw !== 8448 && dw !== 8960)) return '';
  const left = dw - 6400;
  return '0,0,' + left + ',' + (left * 9 / 16) + ';' + left + ',0,2560,1600;' +
    (left + 2560) + ',110,3840,2160';
}

export function serializeMonitorRects(rects: MonitorRect[]): string {
  return rects.map((r: MonitorRect): string => [r.x, r.y, r.w, r.h].join(',')).join(';');
}

export function monitorRects(layout: string, dw: number, dh: number): MonitorRect[] {
  if (layout.length > 512) return [];
  const rows = layout.split(';');
  if (rows.length > 8) return [];
  const result: MonitorRect[] = [];
  for (const row of rows) {
    if (!/^\d+,\d+,\d+,\d+$/.test(row)) return [];
    const parts = row.split(',').map((v: string): number => Number(v));
    const rect: MonitorRect = {x: parts[0], y: parts[1], w: parts[2], h: parts[3]};
    if (rect.w <= 0 || rect.h <= 0 || rect.x + rect.w > dw || rect.y + rect.h > dh) return [];
    if (result.some((p: MonitorRect): boolean => p.x < rect.x + rect.w && rect.x < p.x + p.w &&
      p.y < rect.y + rect.h && rect.y < p.y + p.h)) return [];
    result.push(rect);
  }
  // Some Apple servers describe this known three-display canvas as one screen.
  if (result.length === 1 && result[0].w === dw && result[0].h === dh && suggestedMonitorLayout(dw, dh)) return [];
  return result;
}
