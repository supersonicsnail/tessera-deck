/* The canvas and its WebGL 2 drawing context. */
function cardName() {
  const probe = document.createElement('canvas').getContext('webgl2');
  if (!probe) return '';
  const info = probe.getExtension('WEBGL_debug_renderer_info');
  const name = info ? probe.getParameter(info.UNMASKED_RENDERER_WEBGL) : '';
  probe.getExtension('WEBGL_lose_context')?.loseContext();
  return name;
}

/* No graphics card: plainer shapes and shadows. */
export const software = /swiftshader|llvmpipe|software|basic render/i.test(cardName());
export const canvas = document.getElementById('scene');
export const gl = canvas.getContext('webgl2', {
  antialias: !software,
  alpha: false,
  powerPreference: 'high-performance',
});
if (!gl) {
  document.getElementById('fail').hidden = false;
  throw new Error('This PC has no WebGL 2.');
}
