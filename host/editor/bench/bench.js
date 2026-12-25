/* The workbench: a tray of parts, the panel, and a mat for turning a key over. One click on a part makes it a key.
   GrabModel changes the configuration, GrabWords understands the writing line, GrabBackend talks to the PC, gl.js draws. */
// ---- where things are ----
const TW=88,TH=98,TZ=30,PX=172,PY=94,PW=840,PH=514,GX=322,GY=136,CW=97,CH=112,FLOOR=5;
const slotXY=i=>[GX+CW*(i%7+.5),GY+CH*(Math.floor(i/7)+.5)];
const SX=246,SY=136,SHh=64,screenY=i=>SY+SHh*(i+.5);
const MATR=[1030,94,318,342],MATC=[1189,284],STACK=[1450,532];
const TR=[12,619,1342,143],TI=[20,626];
const CELLS={},GROUPS=[];
/* Lays the parts out in the tray, once it is known which programs this PC has. */
function fillTray(ids){let x=TI[0];for(const[k,cols]of TRAY){GROUPS.push({k,x,w:cols*75,ids:ids[k]});ids[k].forEach((id,i)=>{CELLS[id]=[x+75*(i%cols+.5),TI[1]+34+Math.floor(i/cols)*54]});x+=cols*75+10}}
const AER=[262,87],USBX=905,KNOB=[46,44],SND=[122,44];
const calm=matchMedia('(prefers-reduced-motion: reduce)');
// ---- the state that gets saved, sent and undone ----
/* `config` is the truth. `st` is the same page as tiles: which tile is in which place, and which act is on each tile.
   A key two places wide has its tile in both. */
let config,revision,page,programs=[],icons={},saving=Promise.resolve();
let nextId=1;const st={slots:Array(28).fill(0),acts:{},shown:{}},past=[],next=[];
let want=null;// what the next part is for: {use:'place'|'step'|'hold',slot}
let link='off',flash='',flashT=0;
const plain=key=>{const{id,...rest}=key;return rest};
function actOf(key){const own=plain(key),id='k'+JSON.stringify(own);ACT[id]??={id,kind:kindOf(own),name:own.label||'No name',desc:GrabModel.describe(own),icon:linesOf(icons[own.icon]||icons['lc:e11d']),key:own,span:own.span||1};return id}
/* Matches the tiles on the bench to the keys on the page, so a key that moved travels there and a changed one turns over. */
function lay(){const places=GrabModel.at(config,page),old={...st.acts},slots=st.slots,free=new Set(Object.keys(old).map(Number));
 st.slots=Array(28).fill(0);st.acts={};const todo=[];
 const take=(id,act,i)=>{free.delete(id);st.acts[id]=act;for(let n=0;n<ACT[act].span;n++)st.slots[i+n]=id};
 places.forEach((p,i)=>{if(!p||p.covered)return;const act=actOf(p.key);if(slots[i]&&free.has(slots[i])&&old[slots[i]]===act)take(slots[i],act,i);else todo.push([i,act])});
 const rest=todo.filter(([i,act])=>{const id=[...free].find(f=>old[f]===act);if(id)take(id,act,i);return !id});
 rest.forEach(([i,act])=>take(free.has(slots[i])?slots[i]:nextId++,act,i));
 for(const id in st.acts){const t=tiles[id]||mk(+id);if(t.part!==st.acts[id]){t.part=st.acts[id];if(onMat!=id&&t.act!==t.part&&!t.wait)t.turn++}}
 if(onMat&&!st.acts[onMat])onMat=0;
 for(const s of GrabModel.screens(config))st.shown[s.id]=s.shown}
const signText=()=>flash||(link==='usb'?'Connected by USB':link==='wifi'?'Connected by Wi-Fi':'Not connected. Changes are kept');
function setFlash(t){flash=t;clearTimeout(flashT);flashT=setTimeout(()=>{flash='';wake()},3200);wake()}
function show(){lay();paper();sync();wake()}
function commit(changed,note){past.push({config,page});next.length=0;config=changed;say(note);save()}
function save(){show();const mine=config;saving=saving.then(async()=>{revision=(await GrabBackend.save(mine,revision)).revision}).catch(e=>say('Not saved: '+e.message))}
function step(d){if(held)cancel();const from=d<0?past:next,to=d<0?next:past,last=from.pop();if(!last){knobV-=2;thud(300,.1);wake();return}to.push({config,page});({config,page}=last);want=null;clearTimeout(matT);onMat=0;flights=[];for(const id in tiles)tiles[id].wait=0;knobT+=d*.55;click(1);say(d<0?'Undone':'Done again');save()}
const say=t=>{document.getElementById('said').textContent=t;setFlash(t)};
// ---- sound: small wooden knocks ----
let ac=null,sound=true;
function thud(f,v=.2,len=.07){if(!sound)return;try{ac=ac||new AudioContext;const t=ac.currentTime,o=ac.createOscillator(),g=ac.createGain();o.type='triangle';o.frequency.setValueAtTime(f*1.6,t);o.frequency.exponentialRampToValueAtTime(f*.7,t+len);g.gain.setValueAtTime(v,t);g.gain.exponentialRampToValueAtTime(.0008,t+len*1.7);o.connect(g).connect(ac.destination);o.start(t);o.stop(t+len*2)}catch{}}
const knock=v=>{if(active)thud(210+Math.random()*50,Math.min(.22,v))},click=()=>active&&thud(900,.08,.025);let active=false;
// ---- moving things: every object chases its place on springs, with weight ----
const tiles={};
const body=(o)=>Object.assign({x:0,y:0,z:0,rx:0,ry:0,rz:0,s:1,vx:0,vy:0,vz:0,vrx:0,vry:0,vrz:0,vs:0},o);
function mk(id){return tiles[id]=body({id,x:STACK[0],y:STACK[1],z:FLOOR+TZ*2.5,act:st.acts[id],part:st.acts[id],turn:0,seed:id*.37,col:[...rgb(face(st.acts[id]).c)],lift:0})}
const face=a=>a?KIND[ACT[a].kind]:{c:'#dcb27a',ink:'#4a2f16'};
const spring=(o,p,t,k,c,dt)=>{const v='v'+p;o[v]+=((t-o[p])*k-o[v]*c)*dt;o[p]+=o[v]*dt;return Math.abs(t-o[p])+Math.abs(o[v])*.02};
let onMat=0,matT=0,held=null,flights=[],knobT=0,knobR=0,knobV=0,hover=null;
const carts=SCREENS.map((s,i)=>body({x:SX,y:screenY(i),z:20,id:s.id,i,no:0}));
const aer=body({s:1,rz:-1.12}),plug=body({x:USBX+50,y:44,z:14,rz:.3}),sw={x:0,v:0};
const tw=body({x:900,y:900,z:120});
function arrive(){for(const id in tiles){const t=tiles[id],i=st.slots.indexOf(+id),[x,y]=slotXY(i);t.x=x+(spanOf(id)-1)*CW/2;t.y=y;if(!calm.matches){t.z=260+i*13;t.delay=.1+i*.022;t.y=y-30;t.rx=.5}else t.z=FLOOR+TZ/2}}
const spanOf=id=>ACT[st.acts[id]]?.span||1,wide=a=>TW+CW*((ACT[a]?.span||1)-1);
const spin=t=>t.turn*Math.PI*2;
function where(id){id=+id;const i=st.slots.indexOf(id);if(i<0)return null;const[x,y]=slotXY(i);return{x:x+(spanOf(id)-1)*CW/2,y,z:FLOOR+TZ/2,rz:0}}
const over=()=>held&&held.kind!=='cart'&&held.kind!=='plug'&&held.kind!=='aerial'?held.target:null;
function stepTile(t,dt){let g=where(t.id),k=230,c=25,ry=spin(t),rx=0,s=1,zk=300,zc=20;
 if(t.delay>0){t.delay-=dt;return 9}
 if(!g&&held&&held.id===t.id)g={x:0,y:0,z:0};if(!g){g={x:STACK[0],y:STACK[1],z:TZ*2.5,rz:.05};if(Math.hypot(t.x-g.x,t.y-g.y)<6){delete tiles[t.id];return 1}}
 const o=over(),mine=held&&held.kind==='tile'&&held.id===t.id;
 if(mine){[g.x,g.y]=unproj(held.x,held.y,86);g.z=86;g.rz=0;k=620;c=42;if(held.keys){k=260;c=27}rx=Math.max(-.5,Math.min(.5,-t.vy*.0007));ry+=Math.max(-.5,Math.min(.5,t.vx*.0007))}
 else if(onMat===t.id){[g.x,g.y]=unproj(MATC[0],MATC[1],120);g.z=120;g.rz=-.03;ry+=Math.PI;s=t.part&&ACT[t.part].span>1?1.35:2.02;k=120;c=19;const h=hover&&hover.type==='mat';rx=h?-.1:0}
 else{const d=Math.hypot(t.x-g.x,t.y-g.y);
  if(d>10){g.z+=t.low?48:90+Math.min(60,d*.12);k=t.fast?300:170;c=t.fast?24:23}else t.low=t.fast=0;
  if(Math.abs(t.ry-ry)>.35)g.z+=62;
  const i=st.slots.indexOf(t.id);
  if(o&&i>=0&&st.slots[o.slot]===t.id){if(held.kind==='tile'){rx=.34;g.z+=17}else{ry-=.5;g.z+=22}}
  else if(hover&&!held&&(hover.slot===i&&i>=0||hover.loose===t.id)&&!kb){rx=.17;g.z+=9}
  if(t.nudge>0){t.nudge-=dt;ry+=1.15*Math.sin(Math.min(1,(1.1-t.nudge)/1.1)*Math.PI);g.z+=30*Math.sin((1.1-t.nudge)/1.1*Math.PI)}}
 if(Math.cos(t.ry)<0&&t.act!==t.part&&!t.wait){t.act=t.part;}
 let e=0;{const w=onMat===t.id&&o&&o.mat&&held.kind==='part'?1:0;t.pop=(t.pop||0)+(w-(t.pop||0))*Math.min(1,dt*13);e+=Math.abs(w-t.pop)*4}
 for(const[p,v]of[['x',g.x],['y',g.y]])e+=spring(t,p,v,k,c,dt);
 e+=spring(t,'z',g.z,zk,zc,dt);if(t.z<g.z&&t.vz<0&&g.z<120&&!mine&&onMat!==t.id&&Math.hypot(t.x-g.x,t.y-g.y)<12){if(t.vz<-60)knock(-t.vz/2600);t.z=g.z;t.vz*=t.vz<-60?-.3:0}
 e+=20*(spring(t,'rx',rx,190,15,dt)+spring(t,'ry',ry,70,12.5,dt)+spring(t,'rz',g.rz,140,15,dt)+spring(t,'s',s,130,20,dt));
 const cl=rgb(face(onMat===t.id&&!t.wait?t.part:t.act).c);for(let q=0;q<3;q++){const m=cl[q]-t.col[q];t.col[q]+=m*Math.min(1,dt*7);e+=Math.abs(m)*2}
 return e}
function matSocket(t){// where the part sits on the back of a turned key
 const m=tileM(t),p=[0,-13,-TZ/2-3,1];return[0,1,2].map(r=>m[r]*p[0]+m[4+r]*p[1]+m[8+r]*p[2]+m[12+r])}
const tileM=t=>mat(t.x,t.y,t.z,t.rx,t.ry,t.rz,t.s);
function fly(a,from,to,done,s0=1,s1=1){flights.push({a,from,to,done,t:0,s0,s1,d:calm.matches?.01:.34})}
let simT=0;
function sim(dt){let e=0;simT+=dt;
 for(const id in tiles)e+=stepTile(tiles[id],dt);
 for(const f of flights){f.t+=dt/f.d;e+=9;if(f.t>=1){f.dead=1;f.done&&f.done()}}flights=flights.filter(f=>!f.dead);
 for(const c of carts){const on=st.shown[c.id],h=held&&held.kind==='cart'&&held.id===c.id;let gx=on?SX:88,rz=on?0:(c.i%2?.05:-.06),z=on?20:13;
  if(h){gx=Math.max(80,Math.min(SX+(c.id==='keys'?0:4),held.sx+(held.x-held.x0)*(c.id==='keys'?.06:1)));z=24;rz=(gx<150?.03:0)}
  else if(hover&&hover.screen===c.id&&!kb&&c.id!=='keys')gx+=on?-9:9;if(c.no>0){c.no-=dt;gx+=Math.sin(c.no*34)*5}
  if(!on&&!h&&c.x>150)z=20;const px=c.x;e+=spring(c,'x',gx,h?700:240,h?48:21,dt)+spring(c,'z',z,300,20,dt)+20*spring(c,'rz',rz,150,14,dt);if(on&&px<SX&&c.x>=SX&&c.vx>40)knock(.15)}
 {const h=held&&held.kind==='aerial';const g=h?held.a:link!=='usb'?-1.12:0;e+=20*spring(aer,'rz',g,150,13,dt)+9*spring(aer,'s',h?1:link!=='usb'?.66:.4,120,17,dt)}
 {const h=held&&held.kind==='plug',o=!h&&hover&&hover.type==='plug'&&!kb;let g=link==='usb'?{x:USBX,y:73,rz:0,z:13}:{x:USBX+(o?28:44),y:46,rz:o?.12:.3,z:14};if(h){const near=Math.abs(held.x-USBX)<34&&held.y>48;const q=unproj(held.x,held.y,30);g={x:near?USBX:q[0],y:Math.min(near?62:78,q[1]),rz:near?0:Math.max(-.5,Math.min(.5,(q[0]-USBX)*.006)),z:near?13:30}}
  e+=spring(plug,'x',g.x,h?500:260,h?40:22,dt)+spring(plug,'y',g.y,h?500:260,h?40:22,dt)+spring(plug,'z',g.z,300,24,dt)+20*spring(plug,'rz',g.rz,160,15,dt)}
 knobV+=((knobT-knobR)*160-knobV*14)*dt;knobR+=knobV*dt;e+=20*(Math.abs(knobT-knobR)+Math.abs(knobV)*.02);
 sw.v+=((sound?1:0)-sw.x)*260*dt-sw.v*22*dt;sw.x+=sw.v*dt;e+=5*(Math.abs((sound?1:0)-sw.x)+Math.abs(sw.v)*.05);
 if(kb&&focusRect){const r=focusRect,z=held?100:46,q=unproj(r.x+r.w-3,r.y+r.h-5,z);e+=spring(tw,'x',q[0],230,24,dt)+spring(tw,'y',q[1],230,24,dt)+spring(tw,'z',z,200,20,dt)}
 e+=20*spring(tw,'s',held?1:0,200,20,dt);
 return e}
// ---- drawing the bench ----
const INK='#f6efdc';
function prints(){return draw('bench',DW,DH,1,(g)=>{
  words(g,'Undo',KNOB[0],87,14,INK);words(g,'Sounds',SND[0],87,14,INK);
  words(g,'Hidden screens',18,124,15,INK,{align:'left',w:600});words(g,'Click a screen to hide it or show it.',18,144,14,INK,{align:'left',max:140});
  words(g,'USB cable',880,40,14,INK,{align:'right'});
 })}
function matPrint(open){return draw('mat'+open+(want?.use||''),MATR[2],MATR[3],1,(g,w,h)=>{g.strokeStyle='#ffffff55';g.lineWidth=1.5;g.setLineDash([7,6]);g.beginPath();g.roundRect(9,9,w-18,h-18,10);g.stroke();
  if(open){words(g,want?want.use==='hold'?'Now click what holding it does':'Now click what it does next':'Click a part to swap it in',w/2,35,16,'#fff',{w:600});words(g,'or click the key to put it back',w/2,55,14,'#fff')}
  else{g.setLineDash([]);g.strokeStyle='#ffffffaa';g.lineWidth=2.5;g.beginPath();g.roundRect(w/2-62,62,124,138,17);g.stroke();icon(g,'M4 12a8 8 0 0 1 14-5.300L20 9M20 4v5h-5M20 12a8 8 0 0 1-14 5.300L4 15M4 20v-5h5',w/2,131,58,'#ffffffcc',1.700);
   words(g,want?'Now click a part for that place':'Click any part to make a key',w/2,240,17,'#fff',{w:600});words(g,want?'Or write what you want at the top.':'It goes straight on the panel. Click a key to turn it over and change it.',w/2,265,14.500,'#fff',{max:270})}})}
function trayPrint(){return draw('tray',TR[2]-16,TR[3]-14,1,(g)=>{g.translate(-TI[0],-TI[1]);for(const G of GROUPS){words(g,KIND[G.k].name,G.x+6,TI[1]+12,13.700,'#3b2413',{align:'left',w:700});for(const a of G.ids){const[x,y]=CELLS[a];fitWords(g,ACT[a].name,x,y+31.500,13.700,'#2b1a0e',71)}}})}
/* One line that never leaves its place: smaller first, then cut short. */
function fitWords(g,text,x,y,size,ink,max){let s=size;const wide=()=>{g.font=`500 ${s}px Rubik,"Segoe UI",sans-serif`;return g.measureText(text).width>max};while(wide()&&s>size-2.5)s-=.5;if(wide()){while(text.length>2&&(g.measureText(text+'…').width>max))text=text.slice(0,-1);text=text.trim()+'…'}words(g,text,x,y,s,ink,{w:500})}
function tileTop(a){const f=face(a);return draw('t'+a,wide(a),TH,1.5,(g,w)=>{if(!a)return;icon(g,ACT[a].icon,w/2,39,39,f.ink,2);fitWords(g,ACT[a].name,w/2,81,14.500,f.ink,w-8)})}
function tileBack(a){return draw('k'+a,wide(a),TH,2.6,(g,w,h)=>{const G=g.createRadialGradient(w/2-3,31,6,w/2,36,25);G.addColorStop(0,'#160c06');G.addColorStop(.8,'#4a2c15');G.addColorStop(1,'#2a1708');g.fillStyle=G;g.beginPath();g.arc(w/2,36,24.500,0,7);g.fill();g.strokeStyle='#fff6';g.lineWidth=.8;g.beginPath();g.arc(w/2,36.500,24.700,.5,2.600);g.stroke();
  const d=a?ACT[a].desc:'';words(g,d.length>44?d.slice(0,43)+'…':d,w/2,75,7.600,'#2f1a0a',{max:w-12,w:600})})}
const partTop=a=>draw('p'+a,46,46,2.6,(g)=>icon(g,ACT[a].icon,23,23,22,KIND[ACT[a].kind].ink,2.200));
function cartTop(s,on){return draw('s'+s.id+on,124,56,1,(g,w,h)=>{g.fillStyle=on?'#fff0c9':'#b9c4bb';g.beginPath();g.roundRect(20,7,w-28,h-14,5);g.fill();icon(g,s.icon,40,h/2,23,'#241a30',2);words(g,s.name,57,h/2+5,14.500,'#241a30',{align:'left',w:600});g.strokeStyle='#0007';g.lineWidth=2;for(const x of[7,12]){g.beginPath();g.moveTo(x,14);g.lineTo(x,h-14);g.stroke()}})}
let lastSign='';
function sign(){const t=signText();if(lastSign!==t){dropTex('sign');lastSign=t}return draw('sign',440,30,1.5,(g)=>words(g,t,0,20,15.500,'#26222e',{align:'left',w:600}))}
function putPart(a,M,s=1,o={}){const k=ACT[a].kind;put(partMesh(k),M,KIND[k].c,{A:partTop(a),sz:[46,46,12],seed:a.length,...o})}
function putTile(t){const wait=t.wait;const showBack=Math.cos(t.ry)<.4||t.nudge>0;const M=tileM(t);const w=wide(t.act||t.part);put(box(w,TH,TZ,14,5),M,[...t.col],{mode:4,A:tileTop(t.act),B:showBack?tileBack(wait?0:t.part):null,sz:[w,TH,TZ],seed:t.seed});
 if(showBack&&t.part&&!wait)putPart(t.part,mul(M,mat(-(t.pop||0)*27,-13+(t.pop||0)*3,-TZ/2-3-(t.pop||0)*12,0,Math.PI,(t.pop||0)*.22,1)))}
function scene(){L=[];D=[];const wood='#d8a869',shell='#e4dfd6',well='#5d5661';
 put(box(3200,2200,20,1,0),mat(683,384,-10),'#3f8a6d',{mode:2,noShadow:1,sz:[3200,2200,20]});
 decal(prints(),DW/2,DH/2,.4,DW,DH);
 // panel: a pale metal tray
 put(box(PW,PH,4,16,1),mat(PX+PW/2,PY+PH/2,2),well,{sz:[PW,PH,4]});
 const bar=(x,y,w,h,z,c=shell,o={})=>put(box(w,h,z,Math.min(5,w/2,h/2),1.6),mat(x+w/2,y+h/2,z/2),c,o);
 put(box(PW,40,27,12,3),mat(PX+PW/2,PY+20,13.5),shell);bar(PX+PW-13,PY+20,13,PH-20,27);put(box(PW,24,27,10,3),mat(PX+PW/2,PY+PH-12,13.5),shell);bar(311,PY+30,10,PH-45,27);
 for(let i=1;i<7;i++){bar(PX,SY+SHh*i-2.5,140,5,16)}
 for(let c=1;c<7;c++)bar(GX+CW*c-2.5,GY,5,CH*4,13,'#c9c3ba');for(let r=1;r<4;r++)bar(GX,GY+CH*r-3,CW*7,6,r===3?18:13,r===3?'#e0a63a':'#c9c3ba',r===3?{mode:3}:{});
 for(let i=0;i<28;i++){const id=st.slots[i],[x,y]=slotXY(i);if(!id)decal(draw('plus',40,40,1,g=>icon(g,'M12 5v14M5 12h14',20,20,34,'#fff',2.4)),x,y,4.4,40,40,{alpha:.55});else if(st.slots[i-1]!==id&&(id===onMat||held&&held.id===id))decal(draw('gone'+st.acts[id],TW,24,1.5,g=>fitWords(g,nm(id),TW/2,17,14.5,'#fff',TW)),x,y,4.4,TW,24,{alpha:.75})}
 decal(draw('foot',400,20,1.5,g=>words(g,'The bottom row stays on every page',200,14.500,14,'#26222e')),GX+CW*3.5,PY+PH-12,27.4,400,20);
 const o=over()||(want?.use==='place'?want:null);if(o&&o.slot!=null){const[x,y]=slotXY(o.slot);decal(draw('glow',CW,CH,1,(g,w,h)=>{g.fillStyle='#ffe9a8';g.beginPath();g.roundRect(3,3,w-6,h-6,10);g.fill()}),x,y,4.8,CW,CH,{emit:.75,alpha:.95})}
 // lamp and words on the panel's edge
 const l=link,lc=l==='off'?'#ff7a2e':'#35e08a';put(cyl(9,6,1),mat(PX+22,PY+20,28),'#26222e');put(ball(7),mat(PX+22,PY+20,30),lc,{emit:.9});
 decal(sign(),PX+40+220,PY+20,27.4,440,30);
 // screens
 for(const c of carts){const s=SCREENS[c.i],on=c.x>SX-22;put(box(124,56,22,7,3),mat(c.x,c.y,c.z,0,0,c.rz),c.id==='keys'?'#8a6a2a':'#33283f',{A:cartTop(s,on),sz:[124,56,22]})}
 // work mat, spare keys, parts tray
 put(box(MATR[2],MATR[3],5,16,1.5),mat(MATR[0]+MATR[2]/2,MATR[1]+MATR[3]/2,2.5),'#d5572f',{mode:5});decal(matPrint(onMat?1:0),MATR[0]+MATR[2]/2,MATR[1]+MATR[3]/2,5.4,MATR[2],MATR[3]);
 const[tx,ty,tw_,th]=TR;put(box(tw_,th,5,8,1),mat(tx+tw_/2,ty+th/2,2.5),'#edcfa0',{mode:1,seed:2});const tb=(x,y,w,h,z)=>put(box(w,h,z,3,1.5),mat(x+w/2,y+h/2,z/2),wood,{mode:1,seed:x*.01});
 tb(tx,ty-3,tw_,8,13);tb(tx,ty+th-6,tw_,7,13);tb(tx,ty,8,th,16);tb(tx+tw_-8,ty,8,th,16);for(const G of GROUPS.slice(1))tb(G.x-7,ty+4,5,th-10,11);
 decal(trayPrint(),TI[0]+(tw_-16)/2,TI[1]+(th-14)/2,5.4,tw_-16,th-14);
 for(const a in CELLS){const[x,y]=CELLS[a],h=hover&&hover.part===a&&!held&&!kb,mine=held&&held.kind==='part'&&held.a===a;if(!mine)putPart(a,mat(x,y,11+(h?9:0),h?.16:0,0,(a.charCodeAt(1)%7-3)*.02,h?1.1:.94))}
 if(held&&held.kind==='part'){held.px=held.px??held.x;held.py=held.py??held.y;const k=calm.matches?1:.3;held.px+=(held.x-held.px)*k;held.py+=(held.y-held.py)*k;const[x,y]=unproj(held.px,held.py,185);putPart(held.a,mat(x,y,185,(held.y-held.py)*-.012,(held.x-held.px)*.012,0,1.25))}
 for(const f of flights){const q=1-Math.pow(1-Math.min(1,f.t),2.2),b=typeof f.to==='function'?f.to():f.to,s=f.s0+(f.s1-f.s0)*q;putPart(f.a,mat(f.from[0]+(b[0]-f.from[0])*q,f.from[1]+(b[1]-f.from[1])*q,f.from[2]+(b[2]-f.from[2])*q+Math.sin(q*Math.PI)*60,Math.sin(q*Math.PI)*.7,0,q*.8,s))}
 for(const id in tiles)putTile(tiles[id]);
 // aerial
 {const a=aer.rz,cx=Math.cos(a),sy=Math.sin(a),e=aer.s;put(cyl(11,20,3),mat(AER[0],AER[1],10),'#26222e');[[5.5,0],[4,28*e],[2.8,56*e]].forEach(([r,o_],i)=>put(box(34,r*2,r*2,r*.9,r*.8),mat(AER[0]+cx*(17+o_),AER[1]+sy*(17+o_),17,0,0,a),i?'#d9dde2':'#b9bec6',{mode:3}));put(ball(7.5),mat(AER[0]+cx*(36+56*e),AER[1]+sy*(36+56*e),17),'#dc3f27');
  if(link==='wifi'&&!held)decal(draw('waves',60,60,1.5,g=>{g.strokeStyle=INK;g.lineCap='round';g.lineWidth=3;for(const r of[15,24]){g.beginPath();g.arc(18,42,r,-1.2,.0);g.stroke()}}),AER[0]+cx*74+18,AER[1]+sy*74-3,1,60,60,{alpha:1})}
 // cable
 {const c=Math.cos(plug.rz),s=Math.sin(plug.rz),p=(x,y)=>[plug.x+c*x-s*y,plug.y+s*x+c*y];put(box(26,32,17,6,3),mat(plug.x,plug.y,plug.z,0,0,plug.rz),'#26222e');const q=p(0,22);put(box(16,16,8,2,1),mat(q[0],q[1],plug.z,0,0,plug.rz),'#d9dde2',{mode:3});put(box(12,3,2,1,.4),mat(...p(0,2),plug.z+8.6,0,0,plug.rz),'#f2b21f',{emit:link==='usb'?.8:0});
  put(box(24,8,22,2,1),mat(USBX,PY+1,11),'#4a4450');
  const A=p(0,-14),B=p(0,-60),E=[1240,-120],C=[1130,plug.y+6],pts=[];for(let i=0;i<=40;i++){const t=i/40,u=1-t;pts.push([u*u*u*A[0]+3*u*u*t*B[0]+3*u*t*t*C[0]+t*t*t*E[0],u*u*u*A[1]+3*u*u*t*B[1]+3*u*t*t*C[1]+t*t*t*E[1],plug.z*u+5*t])}put(tube(pts,4.2),mat(0,0,0),'#f2b21f')}
 // undo knob and sound switch
 put(cyl(25,6,2),mat(KNOB[0],KNOB[1],3),'#2f2838');put(mesh('knob',()=>solid(round(a=>20+.8*Math.cos(a*18)),20,3)),mat(KNOB[0],KNOB[1],16+(hover&&hover.type==='undo'&&!kb?3:0),0,0,knobR),past.length?'#f2b21f':'#b9a87e',{A:draw('knob',44,44,1.5,g=>icon(g,'M9 14L4 9l5-5M4 9h10a6 6 0 0 1 0 12h-3',22,22,24,'#2a1a0a',2.400)),sz:[44,44,20]});
 put(box(54,28,8,13,2),mat(SND[0],SND[1],4),'#2f2838');put(cyl(11,14,3),mat(SND[0]-13+26*sw.x,SND[1],14),sound?'#35c27c':'#a9a3ab');
 // tweezers, for people using the keyboard
 if(kb&&focusRect)for(const k of[-1,1]){const len=250,g=(4+9*(1-tw.s))*k,a=.86,ca=Math.cos(a),sa=Math.sin(a),nx=-sa,ny=ca;const open_=g*.5;put(mesh('prong',()=>solid([[-125,-2,-.05,-1],[60,-7,0,-1],[125,-7,.7,-.7],[125,7,.7,.7],[60,7,0,1],[-125,2,-.05,1]],5,1.5)),mat(tw.x+ca*(len/2-4)+nx*(open_+k*3),tw.y+sa*(len/2-4)+ny*(open_+k*3),tw.z+34,0,-.26,a-g/len+k*.022),'#e8b24a',{mode:3})}
}
// ---- what can be touched ----
function rectOf(x,y,z,w,h){const p=proj(x,y,z);return{x:p[0]-w*p[2]/2,y:p[1]-h*p[2]/2,w:w*p[2],h:h*p[2]}}
const nm=id=>id&&st.acts[id]?ACT[st.acts[id]].name:'Key';
function things(){const o=[];
 for(let i=0;i<28;i++){const id=st.slots[i],[x,y]=slotXY(i),more=id?spanOf(id)-1:0;if(id&&st.slots[i-1]===id)continue;o.push({k:'slot'+i,g:'keys',slot:i,r:rectOf(x+more*CW/2,y,id?35:8,TW+more*CW,TH),name:`${id?nm(id):'Empty place'}, row ${i/7+1|0}, column ${i%7+1}${id&&onMat===id?', turned over':''}`})}
 if(onMat)o.push({k:'mat',g:'mat',type:'mat',r:{x:MATC[0]-98,y:MATC[1]-108,w:196,h:214},name:`${nm(onMat)}, turned over. Put it back`});
 for(const a in CELLS){const[x,y]=CELLS[a];o.push({k:'part'+a,g:'parts',part:a,r:rectOf(x,y+8,8,71,54),name:`${ACT[a].name} part. ${ACT[a].desc}`})}
 SCREENS.forEach((s,i)=>o.push({k:'scr'+s.id,g:'screens',screen:s.id,r:rectOf(st.shown[s.id]?SX:88,screenY(i),30,124,56),name:s.name+' screen, '+(s.id==='keys'?'always shown':st.shown[s.id]?'shown':'hidden')}));
 o.push({k:'aerial',g:'link',type:'aerial',r:link!=='usb'?{x:250,y:-2,w:66,h:92}:{x:248,y:64,w:112,h:26},name:'Wi-Fi aerial'});
 o.push({k:'plug',g:'link',type:'plug',r:link==='usb'?rectOf(USBX,72,20,40,48):rectOf(USBX+43,51,20,46,54),name:'USB cable, '+(link==='usb'?'plugged in':'unplugged')});
 o.push({k:'undo',g:'tools',type:'undo',r:rectOf(KNOB[0],KNOB[1],20,50,50),name:'Undo'});o.push({k:'sound',g:'tools',type:'sound',r:rectOf(SND[0],SND[1],12,56,34),name:'Sounds, '+(sound?'on':'off')});return o}
const hit=(x,y)=>{const a=things();for(let i=a.length;i--;){const r=a[i].r;if(x>=r.x&&x<=r.x+r.w&&y>=r.y&&y<=r.y+r.h+6)return a[i]}return null};
const slotAt=(x,y)=>{for(let i=0;i<28;i++){const[a,b]=slotXY(i),p=proj(a,b,20);if(Math.abs(x-p[0])<CW/2+2&&Math.abs(y-p[1])<CH/2+2)return i}return-1};
const inMat=(x,y)=>x>MATR[0]&&x<MATR[0]+MATR[2]&&y>MATR[1]-20&&y<MATR[1]+MATR[3];
// ---- the jobs ----
function toMat(id){clearTimeout(matT);if(onMat&&onMat!==id)putBack();want=null;onMat=id;click();paper();sync();wake()}
function putBack(){clearTimeout(matT);const t=tiles[onMat];if(t)t.wait=0;onMat=0;want=null;click();paper();sync();wake()}
const placeOf=id=>st.slots.indexOf(id)+1;// GrabModel counts places from 1
const attempt=async job=>{try{await job()}catch(e){setFlash(e.message);say(e.message);show()}};
/* Every way of choosing something ends here: a tray part, the writing line, a file, a shortcut. */
function use(key,slot=null,from=null,partId=null){const at=want;want=null;
 if(at&&slot==null&&at.use!=='place'){const id=st.slots[at.slot],old=ACT[st.acts[id]].key;
  const hold=at.use==='hold';return commit(GrabModel.edit(config,page,at.slot+1,hold?{hold_actions:key.actions}:{actions:[...(old.actions||[]),...key.actions||[]]}),(hold?'When held: ':'Then: ')+GrabModel.describe(key))}
 if(slot==null&&at)slot=at.slot;
 if(slot==null&&onMat)slot=placeOf(onMat)-1;
 if(slot==null){const there=GrabModel.find(config,key);if(there){page=there.page;show();const id=st.slots[there.id-1];tiles[id].nudge=1.1;return say(`${key.label} is already on your panel`)}
  slot=roomFor(key);
  if(slot<0){const added=GrabModel.addPage(config);past.push({config,page});config=added.config;page=added.page;const kept=past.pop();commitOn(kept,GrabModel.put(config,page,1,key),`That page was full. ${key.label} is on a new page`);return}}
 const old=st.slots[slot],was=old&&nm(old),changed=GrabModel.put(config,page,slot+1,key),src=from||(partId&&[...CELLS[partId],14]);
 const look=partId||actOf(key);if(old&&src)tiles[old].wait=1;
 commit(changed,old?`${was} is now ${key.label}`:`${key.label} is on your panel`);
 const t=tiles[st.slots[slot]];
 const land=()=>{t.wait=0;if(onMat!==t.id&&t.act!==t.part)t.turn++;t.vz+=240;thud(520,.16,.04);wake()};
 if(!old&&src){t.x=src[0];t.y=src[1];t.z=src[2]+60;t.act=t.part}
 else if(src){fly(look,src,()=>onMat===t.id?matSocket(t):[t.x,t.y,t.z+20],land,1.1,onMat===t.id?2:1);if(onMat===t.id)matT=setTimeout(()=>onMat===t.id&&!want&&putBack(),calm.matches?500:1100)}
 wake()}
function commitOn(before,changed,note){commit(changed,note);past[past.length-1]=before}
/* The first empty place where it fits; a clock or a timer is two places wide. -1 when the page is full. */
function roomFor(key){const w=key.span||1;for(let i=0;i<28;i++)if(i%7+w<=7&&!st.slots[i]&&(w<2||!st.slots[i+1]))return i;return w>1&&key.actions?.length?st.slots.indexOf(0):-1}
const keyFor=async a=>ACT[a].key||(ACT[a].key=await GrabBackend.programKey(ACT[a].program));
const usePart=(a,slot,from)=>attempt(async()=>use(await keyFor(a),slot,from,a));
function moveTo(id,slot){const from=placeOf(id)-1,other=st.slots[slot];if(from===slot||other===id)return wake();
 attempt(()=>{const changed=GrabModel.move(config,page,from+1,slot+1);commit(changed,other?`${nm(id)} and ${nm(other)} swapped places`:`${nm(id)} moved`);tiles[id].low=1})}
function takeOff(id){const name=nm(id);if(onMat===id)onMat=0;want=null;commit(GrabModel.remove(config,page,placeOf(id)),`${name} is off your panel. Undo brings it back`)}
function flip(id){const s=SCREENS.find(z=>z.id===id),c=carts.find(z=>z.id===id);if(id==='keys'){c.no=.45;thud(240,.12);say('Keys always stays');wake();return}commit(GrabModel.setScreen(config,id,!st.shown[id]),`${s.name} is ${st.shown[id]?'hidden':'on your panel'}`);click()}
const aboutLink=()=>say(link==='usb'?'Pull the cable out and it uses Wi-Fi':'Plug the cable in and it uses USB');
function act(t){// a click, or Enter
 if(t.slot!=null){const id=st.slots[t.slot];if(id){if(onMat===id)putBack();else toMat(id)}else{if(onMat)putBack();want=want?.slot===t.slot?null:{use:'place',slot:t.slot};click();paper();sync();wake()}if(kb&&(onMat||want))focusOn('part'+GROUPS[0].ids[0]);return}
 if(t.type==='mat'){const id=onMat;putBack();if(kb)homeFocus(id);return}
 if(t.part){const id=onMat;usePart(t.part);if(kb&&id)homeFocus(id);return}
 if(t.screen)return flip(t.screen);if(t.type==='aerial'||t.type==='plug')return aboutLink();if(t.type==='undo')return step(-1);if(t.type==='sound'){sound=!sound;click();sync();wake()}}
const homeFocus=id=>{const i=st.slots.indexOf(id);focusOn('slot'+Math.max(0,i))};
// ---- carrying ----
let ptr={x:0,y:0};
function grab(h,t){held={x:ptr.x,y:ptr.y,...h,back:t&&t.k};document.body.classList.toggle('carry',kb);if(kb){held.keys=1;let i=t&&t.slot!=null?t.slot:st.slots.indexOf(0);if(held.kind==='part')i=9;if(i<0)i=0;aim(i)}click();sync();wake()}
function aim(i){held.slot=i;const[x,y]=slotXY(i),p=proj(x,y,60);held.x=p[0]+(held.kind==='part'?10:6);held.y=p[1]-(held.kind==='part'?0:16);held.target={slot:i};focusOn('slot'+i)}
function cancel(){const h=held;held=null;if(!h)return;if(h.kind==='part')fly(h.a,[...unproj(h.x,h.y,185),185],[...CELLS[h.a],11],null,1.25,.94);sync();wake();if(kb&&h.back)focusOn(h.back)}
function retarget(){if(!held||!['tile','part'].includes(held.kind))return;const i=slotAt(held.x,held.y);held.target=i>=0?{slot:i}:inMat(held.x,held.y)?{mat:1}:null}
function release(vx=0,vy=0){const h=held;if(!h)return;let x=h.x+Math.max(-160,Math.min(160,vx*.11)),y=h.y+Math.max(-160,Math.min(160,vy*.11));if(h.keys||Math.hypot(vx,vy)<350){x=h.x;y=h.y}
 const i=h.keys?h.slot:slotAt(x,y);held=null;
 if(h.kind==='part'){const from=[...unproj(h.x,h.y,185),185];if(i>=0)usePart(h.a,i,from);else if(onMat&&inMat(x,y))usePart(h.a,null,from);else fly(h.a,from,[...CELLS[h.a],11],null,1.25,.94)}
 else if(h.kind==='tile'){tiles[h.id].fast=1;if(i>=0)moveTo(h.id,i);else if(inMat(x,y))toMat(h.id);else if(y>PY+PH-4||x<PX||x>PX+PW||y<PY-20)takeOff(h.id)}
 else if(h.kind==='cart'){const out=h.sx+(h.x-h.x0)<(SX+88)/2;if(h.id==='keys'||out===st.shown[h.id])flip(h.id)}
 sync();wake();if(h.keys)focusOn('slot'+h.slot)}
// ---- mouse and touch ----
let down=null,vel=[0,0],lastMove=0;const at_=e=>{ptr={x:(e.clientX-OX)/S,y:(e.clientY-OY)/S};return ptr};
cv.addEventListener('pointerdown',e=>{if(e.button)return;active=true;leaveKeys();at_(e);if(held&&held.stick){held.x=ptr.x;held.y=ptr.y;release();down=null;cursor();return}const t=hit(ptr.x,ptr.y);down={t,x:ptr.x,y:ptr.y};if(!t&&(onMat||want)&&!inMat(ptr.x,ptr.y))putBack();cv.setPointerCapture(e.pointerId)});
cv.addEventListener('pointermove',e=>{const o=ptr,now=performance.now();at_(e);const dt=Math.max(1,now-lastMove);lastMove=now;if(Math.abs(e.movementX)+Math.abs(e.movementY)>0||down)leaveKeys();vel=[vel[0]*.6+(ptr.x-o.x)/dt*400,vel[1]*.6+(ptr.y-o.y)/dt*400];
 if(down&&down.t&&!held&&Math.hypot(ptr.x-down.x,ptr.y-down.y)>5){const t=down.t;down.moved=1;
  if(t.slot!=null&&st.slots[t.slot]||t.type==='mat'){const id=t.type==='mat'?onMat:st.slots[t.slot];if(onMat===id){clearTimeout(matT);tiles[id].wait=0;onMat=0;paper()}grab({kind:'tile',id})}
  else if(t.part)grab({kind:'part',a:t.part});else if(t.screen)grab({kind:'cart',id:t.screen,sx:carts.find(c=>c.id===t.screen).x,x0:down.x});}
 if(held){held.x=ptr.x;held.y=ptr.y;if(held.kind==='aerial')held.a=Math.max(-1.35,Math.min(0,Math.atan2(ptr.y-AER[1]+12,ptr.x-AER[0])));retarget();wake()}
 else{const h=hit(ptr.x,ptr.y);if((h&&h.k)!==(hover&&hover.k)){hover=h;wake()}}cursor()});
const up=()=>{if(!down)return;const d=down;down=null;if(held&&!held.stick)release(...(performance.now()-lastMove<60?vel:[0,0]));else if(d.t&&!d.moved)act(d.t);hover=hit(ptr.x,ptr.y);cursor()};
cv.addEventListener('pointerup',up);cv.addEventListener('pointercancel',()=>{down=null;cancel()});cv.addEventListener('pointerleave',()=>{if(!down){hover=null;wake()}});
const cursor=()=>cv.style.cursor=held?'grabbing':hover?(hover.slot!=null&&st.slots[hover.slot]||hover.part||hover.screen?'grab':'pointer'):'default';
// ---- keyboard: tweezers go from object to object ----
let kb=false,focusRect=null,focusKey=null;const hands=document.getElementById('hands'),tag=document.getElementById('tag'),btn={},grp={};const lastIn={};
function leaveKeys(){if(!kb)return;if(held&&held.keys)cancel();kb=false;document.body.classList.remove('kb');document.activeElement.blur?.();wake()}
const GN={keys:'Keys on the panel',mat:'Key turned over',parts:'Parts',screens:'Screens',link:'Connection',tools:'Tools'};
for(const g in GN){const d=grp[g]=document.createElement('div');d.setAttribute('role','group');d.setAttribute('aria-label',GN[g]);hands.append(d)}
function sync(){document.body.classList.toggle('carry',!!(held&&held.keys));const a=things(),seen={};for(const t of a){seen[t.k]=1;let b=btn[t.k];if(!b){b=btn[t.k]=document.createElement('button');b.type='button';b.dataset.k=t.k;b.addEventListener('click',()=>{active=true;if(held)release();else act(b.t)});b.addEventListener('focus',()=>{focusKey=t.k;lastIn[t.g]=t.k;sync();wake()});b.addEventListener('blur',()=>{focusKey=null;focusRect=null;wake()});grp[t.g].append(b)}
  b.t=t;if(b.textContent!==t.name)b.textContent=t.name;b.style.cssText=`left:${OX+t.r.x*S}px;top:${OY+t.r.y*S}px;width:${t.r.w*S}px;height:${t.r.h*S}px`;b.tabIndex=(lastIn[t.g]&&seen!==0?lastIn[t.g]===t.k:a.find(q=>q.g===t.g)===t)?0:-1}
 for(const k in btn)if(!seen[k]){const t=btn[k].t,f=document.activeElement===btn[k];btn[k].remove();delete btn[k];if(lastIn[t.g]===k)delete lastIn[t.g];if(f&&kb)setTimeout(()=>document.activeElement===document.body&&focusOn('slot0'))}
 const f=focusKey&&btn[focusKey]?.t;focusRect=f?(held&&held.keys?{x:held.x-46,y:held.y-52,w:92,h:104}:f.r):null;tag.className=f?'on':'';if(f){tag.innerHTML=hint(f);const w=tag.offsetWidth,h=tag.offsetHeight,r=f.r;let x=OX+(r.x+r.w/2)*S-w/2,y=OY+(r.y)*S-h-14;if(held)y-=34*S;if(f.g==='parts')y-=4;if(y<4)y=OY+(r.y+r.h)*S+(r.y<20?16:16);tag.style.left=Math.max(6,Math.min(innerWidth-w-6,x))+'px';tag.style.top=y+'px'}}
function hint(t){const k=(a,b)=>`<b>${a}</b> ${b}`;if(held)return k('Arrows','move')+'   '+k('Enter',held.kind==='part'?'put it in':'drop')+'   '+k('Esc','cancel');
 if(t.slot!=null)return st.slots[t.slot]?k('Enter',onMat===st.slots[t.slot]?'put back':'turn over')+'   '+k('Space','pick up')+'   '+k('Delete','take off'):k('Enter','add a key');
if(t.part)return ACT[t.part].desc+'\n'+k('Enter',onMat?'put it in':'pick up')+(onMat?'   '+k('Esc','leave it as it was'):'');
 if(t.type==='mat')return k('Enter','put it back');if(t.screen)return t.screen==='keys'?'Keys always stays':k('Enter',st.shown[t.screen]?'pull out to hide':'push in to show');
 if(t.type==='aerial')return 'Wi-Fi';if(t.type==='plug')return 'USB';if(t.type==='undo')return k('Enter','undo')+'   '+k('Ctrl+Z','from anywhere');return k('Enter',sound?'turn sounds off':'turn sounds on')}
function focusOn(k){sync();if(btn[k]){btn[k].focus();return true}}
function go(dx,dy){const a=things(),c=a.find(t=>t.k===focusKey);if(!c){focusOn('slot0');return}if(held){const x=held.slot%7+dx,y=(held.slot/7|0)+dy;if(x>=0&&x<7&&y>=0&&y<4){aim(y*7+x);click();sync();wake()}return}
 const m=t=>[t.r.x+t.r.w/2,t.r.y+t.r.h/2],[cx,cy]=m(c);const pick=l=>{let b=null,bs=1e9;for(const t of l){if(t===c)continue;const[x,y]=m(t),al=(x-cx)*dx+(y-cy)*dy,ac=Math.abs((x-cx)*dy)+Math.abs((y-cy)*dx);if(al<8||ac>al*2.5)continue;const s=al+ac*2.4;if(s<bs){bs=s;b=t}}return b};
 const same=a.filter(t=>t.g===c.g);let n=pick(same);if(n&&c.g!=='keys'&&c.g!=='parts'&&Math.abs((m(n)[0]-cx)*dy+(m(n)[1]-cy)*dx)>120)n=null;n=n||pick(a.filter(t=>t.g!==c.g));if(n)focusOn(n.k)}
addEventListener('keydown',e=>{const k=e.key;if(e.target.closest?.('#paper')&&!((e.ctrlKey||e.metaKey)&&e.target.tagName!=='INPUT'))return;if(k.length===1&&/\S/.test(k)&&!e.ctrlKey&&!e.metaKey&&!e.altKey){line.focus();return}if(['Control','Shift','Alt','Meta'].includes(k))return;active=true;
 if(e.ctrlKey||e.metaKey){const l=k.toLowerCase();if(l==='z'){e.preventDefault();step(e.shiftKey?1:-1)}else if(l==='y'){e.preventDefault();step(1)}return}
 const arrows={ArrowLeft:[-1,0],ArrowRight:[1,0],ArrowUp:[0,-1],ArrowDown:[0,1]}[k];const was=kb;
 if(arrows||['Tab','Enter',' ','Delete','Escape'].includes(k)){if(held&&!held.keys&&k!=='Escape'){e.preventDefault();return}if(k!=='Escape'){kb=true;hover=null;document.body.classList.add('kb')}}
 const f=focusKey&&btn[focusKey]?.t;
 if(arrows){e.preventDefault();go(...arrows)}
 else if(k==='Escape'){if(held)cancel();else if(onMat){const id=onMat;putBack();if(kb)homeFocus(id)}}
 else if(k==='Tab'){if(held)e.preventDefault()}
 else if((k===' '||k==='Enter')&&e.repeat)e.preventDefault();
 else if(k===' '&&f&&!held&&f.slot!=null&&st.slots[f.slot]){e.preventDefault();spaceUsed=true;const id=st.slots[f.slot];if(onMat===id)onMat=0;grab({kind:'tile',id},f)}
 else if(k==='Delete'&&f&&f.slot!=null&&st.slots[f.slot]&&!held){const id=st.slots[f.slot];takeOff(id)}
 sync();wake()});
let spaceUsed=false;addEventListener('keyup',e=>{if(e.key===' '&&spaceUsed){e.preventDefault();spaceUsed=false}},true);
// ---- size, and drawing only while something moves ----
function size(){DPR=Math.min(devicePixelRatio||1,2.5);S=Math.min(innerWidth/DW,innerHeight/DH);OX=(innerWidth-DW*S)/2;OY=(innerHeight-DH*S)/2;VWd=innerWidth/S;VHd=innerHeight/S;document.getElementById('paper').style.transform=`translate(${OX}px,${OY}px) scale(${S})`;for(const k in tex)dropTex(k);lastSign='';setRes(1);sync();wake()}
let res=0,slow=false;function setRes(r){const w=Math.round(innerWidth*DPR*r),h=Math.round(innerHeight*DPR*r);if(cv.width!==w||cv.height!==h){cv.width=w;cv.height=h}res=r}
let raf=0,last=0,cost=0,still=0;
function wake(){still=0;delete cv.dataset.still;if(!raf){last=performance.now();raf=requestAnimationFrame(frame)}}
function frame(now){raf=0;let dt=Math.min(.3,Math.max(.001,(now-last)/1000));if(now-last>5)cost=cost*.8+(now-last)*.2;last=now;let e=0;
 if(calm.matches){for(let i=0;i<400;i++){e=sim(1/120);if(e<.2)break}e=0}else{const n=Math.max(1,Math.ceil(dt*120));for(let i=0;i<n;i++)e=sim(dt/n)}
 if(held&&held.kind==='part'&&held.px!=null)e+=Math.abs(held.x-held.px)+Math.abs(held.y-held.py);
 if(e<.6)still++;else still=0;const done=still>6;if(!slow&&cost>34)slow=true;else if(slow&&cost<20)slow=false;
 setRes(done||!slow&&!SOFT?1:SOFT?.36:.62);scene();paint(slow&&!done);if(!done||flights.length)raf=requestAnimationFrame(frame);else{cost=Math.min(cost,30);cv.dataset.still=1}}
addEventListener('resize',size);
// ---- the paper on the bench: finding, naming, pages ----
const $=q=>document.querySelector(q),line=$('#line'),list=$('#answers');let answers=[],chosen=0;
function make(tag,props={},...kids){const e=Object.assign(document.createElement(tag),props);e.append(...kids.filter(Boolean));return e}
const press=(text,onclick)=>make('button',{type:'button',textContent:text,onclick});
const chooseFile=()=>attempt(async()=>{const key=await GrabBackend.pickFile();if(key)use(key)});
function paper(){
 const all=GrabModel.pages(config);
 $('#pages').replaceChildren(...all.map((name,i)=>{const b=press(`Page ${i+1}`,()=>{page=name;onMat=0;want=null;show()});if(name===page)b.setAttribute('aria-current','page');return b}),
  press('Add a page',()=>{const added=GrabModel.addPage(config),before={config,page};page=added.page;onMat=0;want=null;commitOn(before,added.config,'New page. The bottom row stays on every page')}));
 const key=onMat&&ACT[st.acts[onMat]]?.key;$('#more').hidden=!!key;$('#tools').hidden=!key;
 $('#more').replaceChildren(make('p',{textContent:'For anything else:'}),press('Choose a file',chooseFile),press('Use a shortcut',shortcut));
 if(key)$('#tools').replaceChildren(...keyTools(key,placeOf(onMat)));
}
function keyTools(key,id){const edit=(changes,note)=>commit(GrabModel.edit(config,page,id,changes),note),steps=key.actions||[];
 const name=make('input',{className:'name',value:key.label||'',maxLength:24,ariaLabel:'Name of this key',onkeydown:e=>e.key==='Enter'&&name.blur(),onchange:()=>name.value.trim()&&edit({label:name.value.trim()},'Renamed')});
 const ask=use=>{want={use,slot:id-1};paper();wake()};
 return[name,press('Try it',()=>attempt(async()=>say((await GrabBackend.run(key)).message))),press('Take off',()=>takeOff(onMat)),
  steps.length>1?press('Remove last step',()=>edit({actions:steps.slice(0,-1)},'Step removed')):null,press('Also do…',()=>ask('step')),
  key.hold_actions?.length?press('Stop hold',()=>edit({hold_actions:undefined},'Holding it does nothing extra now')):press('When held…',()=>ask('hold')),
  key.hold_actions?.length?make('p',{textContent:'When held: '+GrabModel.describe({actions:key.hold_actions})}):null].filter(Boolean)}
/* Listens for one key combination, which then becomes a key like any other part. */
function shortcut(){const box=press('Press the keys now',()=>{}),stop=press('Cancel',()=>paper());$('#more').hidden=false;$('#tools').hidden=true;$('#more').replaceChildren(box,stop);box.focus();
 box.onkeydown=e=>{if(e.key==='Escape')return paper();const keys=GrabWords.shortcut(e);if(e.key==='Tab'&&!e.ctrlKey&&!e.altKey)return;e.preventDefault();e.stopPropagation();if(!keys)return;
  const key=GrabWords.read(typeof keys==='string'?keys:keys.keys)[0].do.key;if(key)attempt(()=>use(key))}}
const context=()=>({config,page,programs,things:[]});
function drawAnswers(){list.hidden=!answers.length;line.setAttribute('aria-expanded',!list.hidden);list.replaceChildren(...answers.map((a,i)=>{const b=press(a.title,()=>choose(a));b.setAttribute('role','option');b.setAttribute('aria-selected',i===chosen);b.onpointerdown=e=>e.preventDefault();if(a.detail)b.append(make('small',{textContent:a.detail}));return b}))}
function closeLine(){answers=[];line.value='';drawAnswers()}
line.oninput=()=>{answers=line.value.trim()?GrabWords.read(line.value,context()):[];chosen=0;drawAnswers()};
line.onblur=()=>setTimeout(()=>document.activeElement!==line&&closeLine(),150);
line.onkeydown=e=>{const d={ArrowDown:1,ArrowUp:-1}[e.key];if(d&&answers.length){e.preventDefault();chosen=(chosen+d+answers.length)%answers.length;drawAnswers()}else if(e.key==='Enter'&&answers[chosen])choose(answers[chosen]);else if(e.key==='Escape'){closeLine();line.blur()}};
function choose({do:job}){closeLine();line.blur();attempt(async()=>{
 if(job.page&&job.page!==page){page=job.page;lay()}
 if(job.kind==='add')use(job.key);
 else if(job.kind==='program')use(await GrabBackend.programKey(job.target));
 else if(job.kind==='replace')use(job.key,job.id-1);
 else if(job.kind==='file')await chooseFile();
 else if(job.kind==='shortcut')shortcut();
 else if(job.kind==='remove')takeOff(st.slots[job.id-1]);
 else if(job.kind==='rename')commit(GrabModel.edit(config,page,job.id,{label:job.label}),'Renamed');
 else if(job.kind==='move'||job.kind==='swap')moveTo(st.slots[(job.from??job.id)-1],job.to-1);
 else if(job.kind==='screen')commit(GrabModel.setScreen(config,job.id,job.shown),job.shown?'Shown':'Hidden');
 else say('That can only be done in the full editor')})}
// ---- starting ----
function trayParts(){
 const ids=Object.fromEntries(TRAY.map(([kind])=>[kind,[]])),known=GrabWords.catalogue();
 const add=(kind,name,key,program,iconId)=>{const id=(program?'program ':'')+name;ACT[id]={id,kind,name,key,program,desc:key?GrabModel.describe(key):`Opens ${name}`,icon:linesOf(icons[iconId||key.icon]||icons['lc:e11d']),span:1};ids[kind].push(id)};
 for(const kind in PARTS)for(const[label,name]of PARTS[kind]){const found=known.find(k=>k.key.label===label);if(found)add(kind,name,found.key)}
 for(const[text,name]of TIMES){const key=GrabWords.read(text,context())[0]?.do.key;if(key)add('time',name,key)}
 const rank=p=>{const i=FAVOURITES.indexOf(p.name);return i<0?99:i};
 [...programs].sort((a,b)=>rank(a)-rank(b)).slice(0,10).forEach(p=>add('open',p.name,null,p.target,PROGRAM_ICONS.find(([test])=>test.test(p.name))?.[1]||'lc:e11d'));
 return ids}
async function start(){
 const loaded=await GrabBackend.load();({config,revision,icons}=loaded);programs=loaded.programs||[];link=loaded.link;page=GrabModel.pages(config)[0];
 await Promise.race([Promise.all(['500 14px Rubik','700 14px Rubik'].map(f=>document.fonts.load(f))),new Promise(r=>setTimeout(r,1500))]);
 fillTray(trayParts());lay();arrive();paper();size();
 setInterval(async()=>{const now=await GrabBackend.status().catch(()=>'off');if(now!==link){link=now;show()}},4000)}
start().catch(e=>{const f=document.getElementById('fail');f.textContent='Tessera could not start: '+e.message;f.style.display='grid'});
