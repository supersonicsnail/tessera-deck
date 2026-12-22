// Read Markdown on stdin. No remote assets, raw HTML, navigations or script from the message.
import fs from 'node:fs'
import {fileURLToPath} from 'node:url'
import MarkdownIt from 'markdown-it'
import math from '@traptitech/markdown-it-katex'
import {codeToHtml, bundledLanguages} from 'shiki'
import {chromium} from 'playwright-core'
import {PNG} from 'pngjs'

const width = Number(process.argv[2])
const source = fs.readFileSync(0, 'utf8')
const asset = path => fileURLToPath(new URL('./node_modules/' + path, import.meta.url))
const md = new MarkdownIt({html:false, breaks:true}).use(math, {trust:false, maxExpand:300})
md.disable('image')
const tokens = md.parse(source, {})
const blocks = new Map()
for (const token of tokens) {
  if (token.type !== 'fence') continue
  const lang = token.info.trim().split(/\s/)[0]
  if (['mermaid','chart','chartjs'].includes(lang)) {
    blocks.set(token, '<pre class="' + lang + '">' + md.utils.escapeHtml(token.content) + '</pre>')
  } else if (Object.hasOwn(bundledLanguages, lang)) {
    blocks.set(token, await codeToHtml(token.content, {lang, theme:'github-dark'}))
  }
}
const fallback = md.renderer.rules.fence
md.renderer.rules.fence = (ts,i,...rest) => blocks.get(ts[i]) ?? fallback(ts,i,...rest)
const html = md.renderer.render(tokens, md.options, {})
const css = fs.readFileSync(asset('katex/dist/katex.min.css'),'utf8').replace(/url\((fonts\/[^)]+)\)/g,
  (_,name) => 'url(data:font/woff2;base64,' + fs.readFileSync(asset('katex/dist/'+name)).toString('base64') + ')')
const browser = await chromium.launch({executablePath: process.env.CHROMIUM || '/usr/bin/chromium',
  args:['--no-sandbox','--disable-dev-shm-usage','--disable-gpu']})
try {
  const page = await browser.newPage()
  await page.setViewportSize({width,height:4800})
  await page.context().setOffline(true)
  await page.setContent(`<meta http-equiv="Content-Security-Policy" content="default-src 'none'; style-src 'unsafe-inline'; font-src data:">
    <style>${css}
    body{margin:0;background:#181c24;color:#e5e9f0;font:21px/1.45 sans-serif;overflow-wrap:anywhere}
    main{display:flow-root}pre,code{font:18px/1.45 monospace;background:#10151d;white-space:pre-wrap}
    pre{padding:12px;border-radius:10px}a,strong,h1,h2,h3{color:#96ccff}
    table{border-collapse:collapse;width:100%;table-layout:fixed}td,th{padding:7px;border:1px solid #536070}
    th{background:#273445}svg,canvas{max-width:100%}svg{height:auto}blockquote{border-left:4px solid #79afff;padding-left:12px}
    </style><main>${html}</main>`)
  for (const [selector,path] of [['.mermaid','mermaid/dist/mermaid.min.js'],['.chart,.chartjs','chart.js/dist/chart.umd.js']]) {
    if (await page.$(selector)) await page.evaluate('void 0;\n' + fs.readFileSync(asset(path),'utf8') + '\n;void 0')
  }
  const height = await page.evaluate(async () => {
    if (window.mermaid) mermaid.initialize({startOnLoad:false,theme:'dark',securityLevel:'strict',suppressErrorRendering:true})
    let diagramId = 0
    for (const block of document.querySelectorAll('pre.mermaid,pre.chart,pre.chartjs')) {
      try {
        if (block.className === 'mermaid') {
          const {svg} = await mermaid.render('diagram-' + (diagramId++), block.textContent)
          block.outerHTML = svg
        } else {
          const {type,data} = JSON.parse(block.textContent)
          const canvas = document.createElement('canvas')
          canvas.width = innerWidth
          canvas.height = 320
          new Chart(canvas,{type,data,options:{animation:false,responsive:false,color:'#fff'}})
          block.replaceWith(canvas)
        }
      } catch { /* leave the original code visible */ }
    }
    await document.fonts.ready
    const main = document.querySelector('main')
    if (main.scrollWidth > innerWidth) throw Error('content too wide')
    return main.offsetHeight
  })
  if (process.argv.includes('--inspect-blocks')) {
    console.error(JSON.stringify(await page.evaluate(() => Object.fromEntries(
      ['h1','table','pre.shiki span','svg','canvas','.katex','script','img','pre.mermaid'].map(
        selector => [selector,document.querySelectorAll('main '+selector).length])))))
  }
  if (!height || height > 4800) throw Error('message outside panel limits')
  const {data} = PNG.sync.read(Buffer.from(await page.screenshot({clip:{x:0,y:0,width,height}})))
  const runs = Buffer.alloc(3*width*height)
  let n=0, last=-1
  for (let i=0;i<data.length;i+=4) {
    const color = ((data[i]>>3)<<11) | ((data[i+1]>>2)<<5) | (data[i+2]>>3)
    if (color === last && runs[n-3]<255) runs[n-3]++
    else {
      runs[n++]=1
      runs.writeUInt16BE(color,n)
      n+=2
      last=color
    }
  }
  process.stdout.write(height + ':' + runs.subarray(0,n).toString('base64'))
} finally {
  await browser.close()
}
