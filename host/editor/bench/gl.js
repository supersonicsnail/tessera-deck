// ---- a very small renderer: one fixed camera over the bench, one warm lamp, soft shadows ----
const card = (() => {
    const g = document.createElement('canvas').getContext('webgl2');
    if (!g) return '';
    const e = g.getExtension('WEBGL_debug_renderer_info'),
      n = e ? g.getParameter(e.UNMASKED_RENDERER_WEBGL) : '';
    g.getExtension('WEBGL_lose_context')?.loseContext();
    return n;
  })(),
  SOFT = /swiftshader|llvmpipe|software|basic render/i.test(card); // no graphics card: plainer shapes and shadows
const cv = document.getElementById('c'),
  gl = cv.getContext('webgl2', { antialias: !SOFT, alpha: false, powerPreference: 'high-performance' });
if (!gl) {
  document.getElementById('fail').style.display = 'grid';
  throw Error('no webgl2');
}
const DW = 1366,
  DH = 768,
  CAM = 1500,
  VX = 683,
  VY = 1040; // camera height and the point it hangs over: in front of the bench, like a person sitting
let S = 1,
  OX = 0,
  OY = 0,
  VWd = DW,
  VHd = DH,
  DPR = 1;
const VS = `#version 300 es
layout(location=0)in vec3 p;layout(location=1)in vec3 n;uniform mat4 M;uniform vec4 V;uniform vec4 E;uniform float shadow;out vec3 wp,wn,lp,ln;
const vec2 Z=vec2(${(() => {
  const a = (CAM - 500) / CAM,
    b = (CAM + 60) / CAM;
  return `${a},${b}`;
})()});
void main(){vec4 q=M*vec4(p,1.);wp=q.xyz;wn=mat3(M)*n;lp=p;ln=n;
 if(shadow>.5){vec2 s=q.xy+vec2(.5,.62)*q.z;gl_Position=vec4((s-V.xy)/V.zw*2.-1.,1.-2.*(q.z+60.)/560.,1.);return;}
 float w=(${CAM}.-q.z)/${CAM}.;vec2 s=(E.xy*w+(q.xy-E.xy)-V.xy*w)/V.zw*2.-w;
 float b=2.*Z.x*Z.y/(Z.x-Z.y),a=-1.-b/Z.x;gl_Position=vec4(s.x,-s.y,a*w+b,w);}`;
const FS = `#version 300 es
precision highp float;in vec3 wp,wn,lp,ln;out vec4 o;
uniform vec4 SV;uniform vec3 eye,col,sz;uniform float mode,seed,alpha,hasA,hasB,emit;uniform sampler2D A,B;uniform highp sampler2D SM;uniform float cheap;
float h(vec2 p){p=fract(p*vec2(123.34,456.21));p+=dot(p,p+45.32);return fract(p.x*p.y);}
float ns(vec2 p){vec2 i=floor(p),f=fract(p);f=f*f*(3.-2.*f);return mix(mix(h(i),h(i+vec2(1,0)),f.x),mix(h(i+vec2(0,1)),h(i+vec2(1,1)),f.x),f.y);}
#ifdef LITE
vec3 wood(vec2 p,vec3 base){return base*(.9+.16*ns((p+seed*37.)*vec2(.02,.5)));}
#else
vec3 wood(vec2 p,vec3 base){p+=seed*vec2(37.,91.);float w=ns(p*vec2(.006,.03))*9.;float r=sin((p.y+w*5.)*.55+ns(p*vec2(.02,.2))*3.)*.5+.5;float f=ns(p*vec2(.05,1.6));float fine=ns(p*vec2(.12,3.4));
 return base*(.86+.11*r+.09*f+.06*fine)*mix(vec3(1.),vec3(1.03,.98,.9),r);}
#endif
#ifdef LITE
float sh(vec3 p,vec3 n){vec3 q=p+n*2.6;vec2 uv=(q.xy+vec2(.5,.62)*q.z-SV.xy)/SV.zw;float t=q.z+2.5+(1.-n.z)*5.,l=0.;for(int i=0;i<4;i++){vec2 o=vec2(i&1,i>>1)*3.-1.5;l+=(1.-texture(SM,uv+o/SV.zw).r)*560.-60.>t?0.:.25;}return l;}
#else
float sh(vec3 p,vec3 n){vec3 q=p+n*2.6;vec2 s=q.xy+vec2(.5,.62)*q.z;vec2 uv=(s-SV.xy)/SV.zw;float z=q.z;
 float rot=h(floor(gl_FragCoord.xy))*6.283;float c=0.,k=0.;int N=cheap>.5?5:9;
 for(int i=0;i<N;i++){float a=float(i)*2.4+rot,r=sqrt((float(i)+.5)/float(N))*22.;float d=(1.-texture(SM,uv+vec2(cos(a),sin(a))*r/SV.zw).r)*560.-60.;if(d>z+1.8+(1.-n.z)*5.){c+=d-z;k+=1.;}}
 if(k<.5)return 1.;float pen=clamp(c/k*.16,1.1,26.);float l=0.;int K=cheap>.5?8:22;
 for(int i=0;i<K;i++){float a=float(i)*2.4+rot,r=sqrt((float(i)+.5)/float(K))*pen;float d=(1.-texture(SM,uv+vec2(cos(a),sin(a))*r/SV.zw).r)*560.-60.;l+=d>z+1.6+r*.45+(1.-n.z)*5.?0.:1.;}return l/float(K);}
#endif
void main(){vec3 N=normalize(wn);vec3 c=col;float gloss=.25,shin=26.;float al=1.;
 bool top=ln.z>.93,bot=ln.z<-.93;
 if(mode<.5){}
 else if(mode<1.5){c=wood(top||bot?lp.xy:vec2(lp.x+lp.y,lp.z*1.7),col);gloss=.12;}
 
#ifdef LITE
 else if(mode<2.5){c=col*1.06;gloss=.0;}
#endif
 else if(mode<2.5){float f=ns(wp.xy*1.9),g=ns(wp.xy*.35+9.),b=ns(wp.xy*.012);c=col*(.93+.07*f+.05*g+.07*b);c=mix(c,col*1.35,smoothstep(.8,.95,ns(wp.xy*.8+40.))*.25);gloss=.05;}
 else if(mode<3.5){gloss=1.3;shin=60.;c=col*(.9+.1*ns(lp.xy*vec2(.2,3.)));}
 else if(mode<4.5){if(lp.z<-sz.z*.5+9.){c=wood(bot?lp.xy:vec2(lp.x+lp.y,lp.z*1.7),vec3(.87,.69,.46));gloss=.1;}else{c=col*(.985+.03*ns(lp.xy*.5+seed));gloss=.32;}}
 else if(mode<5.5){float f=h(floor(lp.xy*1.5)),g=ns(lp.xy*.7);c=col*(.9+.1*f+.08*g);gloss=0.;}
 else if(mode<6.5){vec4 t=texture(A,lp.xy/sz.xy+.5);al=t.a;c=t.a>0.?t.rgb/t.a:t.rgb;gloss=0.;}
 if(mode<5.6){if(top&&hasA>.5){vec4 t=texture(A,lp.xy/sz.xy+.5,-.6);c=c*(1.-t.a)+t.rgb;}
 if(bot&&hasB>.5){vec4 t=texture(B,vec2(.5-lp.x/sz.x,lp.y/sz.y+.5),-.6);c=c*(1.-t.a)+t.rgb;}}
 c=pow(max(c,0.),vec3(2.2));
 vec3 L=normalize(vec3(-.5,-.62,1.));float nl=max(dot(N,L),0.);float s=nl>0.?sh(wp,N):0.;
 float pool=exp(-dot((wp.xy-vec2(560.,250.))/vec2(980.,640.),(wp.xy-vec2(560.,250.))/vec2(980.,640.)));
 vec3 key=vec3(1.,.9,.74)*(.42+.66*pool);vec3 amb=mix(vec3(.12,.12,.17),vec3(.27,.3,.35),N.z*.5+.5)*(.7+.4*pool);
 vec3 E=normalize(eye-wp),H=normalize(L+E);float sp=pow(max(dot(N,H),0.),shin)*gloss;
 float rim=mode>2.5&&mode<3.5?.35*pow(max(dot(reflect(-E,N),normalize(vec3(.3,-.9,.5))),0.),3.):0.;
 vec3 r=c*(amb+key*nl*s*1.12)+key*sp*s*(mode>2.5&&mode<3.5?c*1.6:vec3(.5))+c*rim;
 r=mix(r,c*1.15,emit);r=r/(1.+max(r-.8,0.)*.45);
 o=vec4(pow(r,vec3(1./2.2)),1.);if(mode>5.6){al*=alpha;o=vec4(o.rgb*al,al);}}`;
const sh_ = (t, s) => {
  const x = gl.createShader(t);
  gl.shaderSource(x, s);
  gl.compileShader(x);
  if (!gl.getShaderParameter(x, gl.COMPILE_STATUS)) throw Error(gl.getShaderInfoLog(x));
  return x;
};
const mkProg = (f) => {
  const p = gl.createProgram();
  gl.attachShader(p, sh_(gl.VERTEX_SHADER, VS));
  gl.attachShader(p, sh_(gl.FRAGMENT_SHADER, f));
  gl.linkProgram(p);
  if (!gl.getProgramParameter(p, gl.LINK_STATUS)) throw Error(gl.getProgramInfoLog(p));
  const u = {};
  for (let i = 0; i < gl.getProgramParameter(p, gl.ACTIVE_UNIFORMS); i++) {
    const n = gl.getActiveUniform(p, i).name;
    u[n] = gl.getUniformLocation(p, n);
  }
  return { p, u };
};
const P = mkProg(SOFT ? FS.replace('precision highp', '#define LITE 1\nprecision highp') : FS),
  PS = mkProg(`#version 300 es
precision mediump float;out vec4 o;void main(){o=vec4(1);}`);
const SMW = SOFT ? 1024 : 2048,
  SMH = SOFT ? 640 : 1280;
const smT = gl.createTexture();
gl.bindTexture(gl.TEXTURE_2D, smT);
gl.texStorage2D(gl.TEXTURE_2D, 1, gl.DEPTH_COMPONENT24, SMW, SMH);
for (const [k, v] of [
  [gl.TEXTURE_MIN_FILTER, gl.NEAREST],
  [gl.TEXTURE_MAG_FILTER, gl.NEAREST],
  [gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE],
  [gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE],
])
  gl.texParameteri(gl.TEXTURE_2D, k, v);
const smF = gl.createFramebuffer();
gl.bindFramebuffer(gl.FRAMEBUFFER, smF);
gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.DEPTH_ATTACHMENT, gl.TEXTURE_2D, smT, 0);
gl.drawBuffers([gl.NONE]);
gl.bindFramebuffer(gl.FRAMEBUFFER, null);
const white = gl.createTexture();
gl.bindTexture(gl.TEXTURE_2D, white);
gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 1, 1, 0, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array(4));
// ---- shapes ----
const meshes = {};
function upload(pos, nor, idx) {
  const vao = gl.createVertexArray();
  gl.bindVertexArray(vao);
  const b = gl.createBuffer();
  gl.bindBuffer(gl.ARRAY_BUFFER, b);
  const n = pos.length / 3,
    d = new Float32Array(n * 6);
  for (let i = 0; i < n; i++) {
    d.set(pos.slice(i * 3, i * 3 + 3), i * 6);
    d.set(nor.slice(i * 3, i * 3 + 3), i * 6 + 3);
  }
  gl.bufferData(gl.ARRAY_BUFFER, d, gl.STATIC_DRAW);
  gl.enableVertexAttribArray(0);
  gl.enableVertexAttribArray(1);
  gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 24, 0);
  gl.vertexAttribPointer(1, 3, gl.FLOAT, false, 24, 12);
  const e = gl.createBuffer();
  gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, e);
  gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, new Uint16Array(idx), gl.STATIC_DRAW);
  gl.bindVertexArray(null);
  return { vao, n: idx.length, b, e };
}
// any rounded flat shape, pushed up into a solid with soft edges
function solid(out, h, b, bt = b) {
  const pos = [],
    nor = [],
    idx = [],
    rings = [];
  const K = b > 0.5 ? (SOFT ? 1 : 4) : 1;
  for (let i = 0; i <= K; i++) {
    const a = ((i / K) * Math.PI) / 2;
    rings.push([bt * (1 - Math.sin(a)), -h / 2 + bt * (1 - Math.cos(a)), Math.sin(a), -Math.cos(a)]);
  }
  for (let i = 0; i <= K; i++) {
    const a = ((i / K) * Math.PI) / 2;
    rings.push([b * (1 - Math.cos(a)), h / 2 - b * (1 - Math.sin(a)), Math.cos(a), Math.sin(a)]);
  }
  const n = out.length;
  for (const [ins, z, nx, nz] of rings)
    for (const o of out) {
      pos.push(o[0] - o[2] * ins, o[1] - o[3] * ins, z);
      nor.push(o[2] * nx, o[3] * nx, nz);
    }
  for (let r = 0; r < rings.length - 1; r++)
    for (let i = 0; i < n; i++) {
      const a = r * n + i,
        c = r * n + ((i + 1) % n);
      idx.push(a, c, a + n, c, c + n, a + n);
    }
  for (const [r, s] of [
    [0, -1],
    [rings.length - 1, 1],
  ]) {
    const k = pos.length / 3;
    for (let i = 0; i < n; i++) {
      pos.push(...pos.slice((r * n + i) * 3, (r * n + i) * 3 + 3));
      nor.push(0, 0, s);
    }
    pos.push(0, 0, (s * h) / 2);
    nor.push(0, 0, s);
    for (let i = 0; i < n; i++) idx.push(k + n, k + i, k + ((i + 1) % n));
  }
  return upload(pos, nor, idx);
}
function rrect(w, h, r, seg = SOFT ? 3 : 6) {
  const o = [];
  for (let c = 0; c < 4; c++) {
    const cx = (c == 0 || c == 3 ? 1 : -1) * (w / 2 - r),
      cy = (c < 2 ? 1 : -1) * (h / 2 - r);
    for (let i = 0; i <= seg; i++) {
      const a = ((c + i / seg) * Math.PI) / 2;
      o.push([cx + Math.cos(a) * r, cy + Math.sin(a) * r, Math.cos(a), Math.sin(a)]);
    }
  }
  return o;
}
function round(f, n = 72) {
  if (SOFT) n = 24;
  const p = [];
  for (let i = 0; i < n; i++) {
    const a = (i / n) * Math.PI * 2,
      r = f(a);
    p.push([Math.cos(a) * r, Math.sin(a) * r]);
  }
  return p.map((q, i) => {
    const a = p[(i + n - 1) % n],
      b = p[(i + 1) % n],
      dx = b[0] - a[0],
      dy = b[1] - a[1],
      l = Math.hypot(dx, dy);
    return [q[0], q[1], dy / l, -dx / l];
  });
}
const mesh = (k, f) => meshes[k] || (meshes[k] = f());
const box = (w, h, d, r = 3, b = 1.5) => mesh(`b${w},${h},${d},${r},${b}`, () => solid(rrect(w, h, r), d, b));
const cyl = (r, d, b = 2) =>
  mesh(`c${r},${d},${b}`, () =>
    solid(
      round(() => r, 48),
      d,
      b,
    ),
  );
const poly = (r, n, k) => (a) => {
  const t = ((a + Math.PI / n) % ((2 * Math.PI) / n)) - Math.PI / n;
  const e = (r * Math.cos(Math.PI / n)) / Math.cos(t);
  return Math.pow(Math.pow(e, -k) + Math.pow(r * 0.985, -k), -1 / k) * 1.06;
};
const PART = {
  open: () => rrect(34, 34, 8),
  sound: () => round(() => 18.5),
  music: () => round(poly(20, 6, 14)),
  pc: () => rrect(42, 30, 13),
  time: () => round((a) => 18.2 + 1.1 * Math.cos(a * 12)),
  show: () => round((a) => poly(23, 4, 9)(a)),
};
const partMesh = (k) => mesh('p' + k, () => solid(PART[k](), 12, 2.6, 1));
const ball = (r) =>
  mesh('s' + r, () => {
    const pos = [],
      nor = [],
      idx = [],
      A = 20,
      B = 12;
    for (let j = 0; j <= B; j++)
      for (let i = 0; i <= A; i++) {
        const t = (j / B) * Math.PI,
          a = (i / A) * Math.PI * 2,
          v = [Math.sin(t) * Math.cos(a), Math.sin(t) * Math.sin(a), Math.cos(t)];
        pos.push(...v.map((x) => x * r));
        nor.push(...v);
      }
    for (let j = 0; j < B; j++)
      for (let i = 0; i < A; i++) {
        const a = j * (A + 1) + i;
        idx.push(a, a + 1, a + A + 1, a + 1, a + A + 2, a + A + 1);
      }
    return upload(pos, nor, idx);
  });
const flat = () =>
  mesh('flat', () =>
    upload([-0.5, -0.5, 0, 0.5, -0.5, 0, 0.5, 0.5, 0, -0.5, 0.5, 0], [0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1], [0, 1, 2, 0, 2, 3]),
  );
let cable = null;
function tube(pts, r) {
  const pos = [],
    nor = [],
    idx = [],
    K = 8;
  pts.forEach((p, i) => {
    const a = pts[Math.max(0, i - 1)],
      b = pts[Math.min(pts.length - 1, i + 1)];
    let dx = b[0] - a[0],
      dy = b[1] - a[1];
    const l = Math.hypot(dx, dy) || 1;
    for (let k = 0; k < K; k++) {
      const t = (k / K) * Math.PI * 2,
        n = [(-dy / l) * Math.cos(t), (dx / l) * Math.cos(t), Math.sin(t)];
      pos.push(p[0] + n[0] * r, p[1] + n[1] * r, p[2] + n[2] * r);
      nor.push(...n);
    }
  });
  for (let i = 0; i < pts.length - 1; i++)
    for (let k = 0; k < K; k++) {
      const a = i * K + k,
        b = i * K + ((k + 1) % K);
      idx.push(a, b, a + K, b, b + K, a + K);
    }
  if (cable) {
    gl.deleteVertexArray(cable.vao);
    gl.deleteBuffer(cable.b);
    gl.deleteBuffer(cable.e);
  }
  return (cable = upload(pos, nor, idx));
}
// ---- pictures and words, drawn once at the screen's own sharpness ----
let tex = {};
function draw(key, w, h, q, f) {
  let t = tex[key];
  if (t) return t;
  const k = S * DPR * q,
    c = document.createElement('canvas');
  c.width = Math.max(2, Math.ceil(w * k));
  c.height = Math.max(2, Math.ceil(h * k));
  const g = c.getContext('2d');
  g.scale(c.width / w, c.height / h);
  f(g, w, h);
  t = gl.createTexture();
  gl.bindTexture(gl.TEXTURE_2D, t);
  gl.pixelStorei(gl.UNPACK_PREMULTIPLY_ALPHA_WEBGL, true);
  gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, c);
  gl.generateMipmap(gl.TEXTURE_2D);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR_MIPMAP_LINEAR);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
  return (tex[key] = t);
}
const dropTex = (k) => {
  if (tex[k]) {
    gl.deleteTexture(tex[k]);
    delete tex[k];
  }
};
const F = (s, w = 500) => `${w} ${s}px Rubik,"Segoe UI",sans-serif`;
function icon(g, path, x, y, size, ink, lw = 2) {
  g.save();
  g.translate(x - size / 2, y - size / 2);
  g.scale(size / 24, size / 24);
  g.strokeStyle = ink;
  g.lineWidth = lw;
  g.lineCap = g.lineJoin = 'round';
  g.stroke(new Path2D(path));
  g.restore();
}
function words(g, s, x, y, size, ink, { w = 500, align = 'center', max = 0, lh = 1.25 } = {}) {
  g.font = F(size, w);
  g.fillStyle = ink;
  g.textAlign = align;
  g.textBaseline = 'alphabetic';
  const lines = [];
  if (max) {
    let l = '';
    for (const p of s.split(' ')) {
      const n = l ? l + ' ' + p : p;
      if (g.measureText(n).width > max && l) {
        lines.push(l);
        l = p;
      } else l = n;
    }
    lines.push(l);
  } else lines.push(s);
  lines.forEach((l, i) => g.fillText(l, x, y + i * size * lh));
  return lines.length;
}
// ---- list of things to draw this frame ----
let L = [],
  D = [];
const hex = {};
const rgb = (c) => (Array.isArray(c) ? c : hex[c] || (hex[c] = [1, 3, 5].map((i) => parseInt(c.slice(i, i + 2), 16) / 255)));
function mat(x, y, z, rx = 0, ry = 0, rz = 0, sx = 1, sy = sx, sz = sx) {
  const a = Math.cos(rx),
    b = Math.sin(rx),
    c = Math.cos(ry),
    d = Math.sin(ry),
    e = Math.cos(rz),
    f = Math.sin(rz);
  // Rz*Rx*Ry
  return [
    (e * c - f * b * d) * sx,
    (f * c + e * b * d) * sx,
    -a * d * sx,
    0,
    -f * a * sy,
    e * a * sy,
    b * sy,
    0,
    (e * d + f * b * c) * sz,
    (f * d - e * b * c) * sz,
    a * c * sz,
    0,
    x,
    y,
    z,
    1,
  ];
}
function mul(A, B) {
  const o = Array(16).fill(0);
  for (let c = 0; c < 4; c++) for (let r = 0; r < 4; r++) for (let k = 0; k < 4; k++) o[c * 4 + r] += A[k * 4 + r] * B[c * 4 + k];
  return o;
}
const put = (m, M, col, o = {}) => L.push({ m, M, col: rgb(col), ...o });
const decal = (t, x, y, z, w, h, o = {}) =>
  D.push({ m: flat(), M: mat(x, y, z, 0, 0, o.rz || 0, w, h, 1), col: [1, 1, 1], mode: 6, sz: [1, 1, 1], A: t, ...o });
const proj = (x, y, z) => {
    const w = (CAM - z) / CAM;
    return [VX + (x - VX) / w, VY + (y - VY) / w, 1 / w];
  },
  unproj = (sx, sy, z) => {
    const w = (CAM - z) / CAM;
    return [VX + (sx - VX) * w, VY + (sy - VY) * w];
  };
function paint(cheap) {
  const V = [-OX / S, -OY / S, VWd, VHd],
    SV = [V[0] - 20, V[1] - 20, VWd + 120, VHd + 120];
  gl.enable(gl.DEPTH_TEST);
  gl.disable(gl.BLEND);
  gl.bindFramebuffer(gl.FRAMEBUFFER, smF);
  gl.viewport(0, 0, SMW, SMH);
  gl.clear(gl.DEPTH_BUFFER_BIT);
  gl.useProgram(PS.p);
  gl.uniform4f(PS.u.V, ...SV);
  gl.uniform1f(PS.u.shadow, 1);
  for (const o of L) {
    if (o.noShadow) continue;
    gl.uniformMatrix4fv(PS.u.M, false, o.M);
    gl.bindVertexArray(o.m.vao);
    gl.drawElements(gl.TRIANGLES, o.m.n, gl.UNSIGNED_SHORT, 0);
  }
  gl.bindFramebuffer(gl.FRAMEBUFFER, null);
  gl.viewport(0, 0, cv.width, cv.height);
  gl.clearColor(0.2, 0.4, 0.32, 1);
  gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
  const u = P.u;
  gl.useProgram(P.p);
  gl.uniform1i(u.A, 0);
  gl.uniform1i(u.B, 1);
  gl.uniform1i(u.SM, 2);
  gl.activeTexture(gl.TEXTURE2);
  gl.bindTexture(gl.TEXTURE_2D, smT);
  gl.uniform1f(u.shadow, 0);
  gl.uniform1f(u.cheap, cheap ? 1 : 0);
  gl.uniform3f(u.eye, VX, VY, CAM);
  gl.uniform4f(u.E, VX, VY, 0, 0);
  const one = (o) => {
    gl.uniformMatrix4fv(u.M, false, o.M);
    gl.uniform3fv(u.col, o.col);
    gl.uniform1f(u.mode, o.mode || 0);
    gl.uniform1f(u.seed, o.seed || 0);
    gl.uniform1f(u.alpha, o.alpha ?? 1);
    gl.uniform1f(u.emit, o.emit || 0);
    gl.uniform3fv(u.sz, o.sz || [1, 1, 1]);
    gl.uniform1f(u.hasA, o.A ? 1 : 0);
    gl.uniform1f(u.hasB, o.B ? 1 : 0);
    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, o.A || white);
    gl.activeTexture(gl.TEXTURE1);
    gl.bindTexture(gl.TEXTURE_2D, o.B || white);
    gl.bindVertexArray(o.m.vao);
    gl.drawElements(gl.TRIANGLES, o.m.n, gl.UNSIGNED_SHORT, 0);
  };
  gl.uniform4f(u.V, ...V);
  gl.uniform4f(u.SV, ...SV);
  for (let i = L.length; i--;) one(L[i]);
  gl.enable(gl.BLEND);
  gl.blendFunc(gl.ONE, gl.ONE_MINUS_SRC_ALPHA);
  gl.depthMask(false);
  for (const o of D) one(o);
  gl.depthMask(true);
}
