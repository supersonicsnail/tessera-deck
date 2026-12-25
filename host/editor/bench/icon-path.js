/* Turns a picture from the icon pack into one path. */
export function outlineOf(svg) {
  const root = new DOMParser().parseFromString(svg || '', 'image/svg+xml').documentElement;
  return [...root.querySelectorAll('path,circle,ellipse,rect,line,polyline,polygon')]
    .map((shape) => {
      const n = (name) => +shape.getAttribute(name) || 0;
      if (shape.tagName === 'path') return 'M0 0' + shape.getAttribute('d'); // so path starts on its own, not where the last one ended
      if (shape.tagName === 'line') return `M${n('x1')} ${n('y1')}L${n('x2')} ${n('y2')}`;
      if (shape.tagName === 'circle' || shape.tagName === 'ellipse') {
        const rx = n('rx') || n('r'),
          ry = n('ry') || n('r');
        return `M${n('cx') - rx} ${n('cy')}a${rx} ${ry} 0 1 0 ${2 * rx} 0a${rx} ${ry} 0 1 0 ${-2 * rx} 0`;
      }
      if (shape.tagName === 'rect') {
        const x = n('x'),
          y = n('y'),
          w = n('width'),
          h = n('height'),
          r = n('rx') || n('ry');
        return `M${x + r} ${y}h${w - 2 * r}a${r} ${r} 0 0 1 ${r} ${r}v${h - 2 * r}a${r} ${r} 0 0 1 ${-r} ${r}h${2 * r - w}a${r} ${r} 0 0 1 ${-r} ${-r}v${2 * r - h}a${r} ${r} 0 0 1 ${r} ${-r}`;
      }
      return 'M' + shape.getAttribute('points').trim().replace(/\s+/g, ' ') + (shape.tagName === 'polygon' ? 'z' : '');
    })
    .join('');
}
