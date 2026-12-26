"""The Workbench's keys, typed words and saving (host/editor/bench), run in node."""
import json
import random
import shutil
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'host'))
import config_check  # noqa: E402
import key_grid  # noqa: E402
from test_key_grid import random_page  # noqa: E402

HARNESS = r'''
import fs from 'node:fs';
import {pathToFileURL} from 'node:url';
const load=name=>import(pathToFileURL(`${process.argv[1]}/host/editor/bench/${name}.js`));
globalThis.location={hash:''};
const M=await load('model'),D=await load('describe'),C=await load('catalogue'),G=await load('merge'),S=await load('shortcuts'),W=await load('words'),PC=await load('pc'),X=await load('steps');
const key=(id,label,more={})=>({id,label,icon:'ok',color:'#64B5F6',actions:[{type:'open',target:label+'.exe'}],...more});
const make=(main,pinned=[key(28,'Home')],other=[])=>({default_profile:'main',profiles:{main:{match:[],pinned,pinned_grid:[7,4],grids:{main:[7,4],other:[7,4]},pages:{main,other}}}});
const labels=(config,page='main')=>Object.fromEntries(M.at(config,page).flatMap((p,i)=>p&&!p.covered?[[i+1,p.key.label]]:[]));
const fails=run=>{try{run();return '';}catch(error){return error.message;}};
const out=await eval(`(async()=>{${fs.readFileSync(0,'utf8')}})()`);
// The script has awaited its result. UI dismissal timers can outlive it by 4.5 seconds.
process.stdout.write(JSON.stringify(out??null), () => process.exit(process.exitCode ?? 0));
'''


class BenchTest(unittest.TestCase):
    def node(self, script):
        node = shutil.which('node')
        if not node:
            self.skipTest('node is not installed')
        result = subprocess.run([node, '--input-type=module', '-e', HARNESS, str(ROOT)], input=script, capture_output=True, text=True,
                                encoding='utf-8', timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        return json.loads(result.stdout)

    def test_syntax_of_every_file(self):
        self.node('')  # skips without node
        for file in sorted((ROOT / 'host/editor/bench').glob('*.js')):
            with self.subTest(file.name):
                result = subprocess.run([shutil.which('node'), '--check', str(file)], capture_output=True, text=True, timeout=30)
                self.assertEqual(result.returncode, 0, result.stderr)

    def test_swap_and_input_unchanged(self):
        got = self.node('''const c=make([key(1,'A'),key(2,'B')]),before=JSON.stringify(c);
            const swapped=M.move(c,'main',1,2),empty=M.move(c,'main',1,9);
            M.put(c,'main',3,key(1,'C'));M.remove(c,'main',1);M.edit(c,'main',1,{label:'Z'});M.addPage(c);M.setScreen(c,'mixer',false);
            return [labels(swapped),labels(empty),before===JSON.stringify(c)];''')
        self.assertEqual(got, [{'1': 'B', '2': 'A', '28': 'Home'}, {'2': 'B', '9': 'A', '28': 'Home'}, True])

    def test_wide_keys(self):
        got = self.node('''const c=make([key(1,'Wide',{span:3}),key(5,'B'),key(6,'C')]);
            const at=M.at(c,'main'),moved=M.move(c,'main',1,5),edge=M.move(c,'main',1,14);
            return [at[1].covered,at[1].id,M.firstEmpty(c,'main'),labels(moved),labels(edge),
              fails(()=>M.put(c,'main',4,{...key(0,'Live'),span:2,live:'clock'})),labels(M.remove(c,'main',2))];''')
        self.assertEqual(got[:3], [True, 1, 4])
        self.assertEqual(sorted(got[3].values()), ['B', 'C', 'Home', 'Wide'])
        self.assertEqual(got[3]['5'], 'Wide')
        self.assertEqual(got[4]['12'], 'Wide')
        self.assertIn('two places', got[5])
        self.assertNotIn('Wide', got[6].values())

    def test_pinned_row_and_full_page(self):
        got = self.node('''const c=make([key(1,'A'),key(28,'Hidden')],[key(28,'Home'),key(22,'Pin')],[key(1,'Other')]);
            const moved=M.move(c,'main',22,1),put=M.put(c,'main',28,key(0,'New'));
            const full=make(Array.from({length:27},(_,i)=>key(i+1,'K'+i)));
            return [labels(c)[28],labels(moved),labels(moved,'other'),M.at(moved,'main')[0].pinned,M.at(put,'other')[27],M.firstEmpty(full,'main')];''')
        self.assertEqual(got[0], 'Home')
        self.assertEqual(got[1], {'1': 'Pin', '22': 'A', '28': 'Home'})
        self.assertEqual(got[2], {'1': 'Pin', '22': 'Other', '28': 'Home'})
        self.assertTrue(got[3])
        self.assertEqual((got[4]['key']['label'], got[4]['pinned']), ('New', True))
        self.assertIsNone(got[5])

    def test_screens_pages_and_find(self):
        got = self.node('''const c=make([key(1,'A')]),next=M.addPage(c),s=M.setScreen(M.setScreen(c,'mixer',false),'todo',true);
            return [next.page,M.at(next.config,next.page).filter(Boolean).length,s.panel.screens,M.find(c,key(9,'A')),M.find(c,key(9,'X')),D.describe(key(1,'Chrome'))];''')
        self.assertEqual(got, ['page3', 1, ['keys', 't3', 'status', 'todo'], {'page': 'main', 'id': 1}, None, 'Opens Chrome'])

    def test_phrases(self):
        cases = {
            'lock': 'add:Lock PC', 'blender': 'program:Blender', 'open Blender': 'program:Blender', 'screenshot': 'add:Screenshot',
            'swap Steam and Discord': 'swap:1,2', 'switch steam with discord': 'swap:1,2', 'remove Steam': 'remove:1',
            'delete the Discord key': 'remove:2', 'hide the mixer': 'screen:mixer,false', 'show to-do': 'screen:todo,true',
            'show the Spotify screen': 'screen:spotify,true', '25 minute timer': 'add:25 min timer', 'timer for 10 min': 'add:10 min timer',
            '90 seconds': 'add:90 sec timer', '1 hour timer': 'add:1 hour timer', 'make Chrome open youtube.com': 'replace:3,Youtube',
            'make Chrome open Blender': 'replace:3,Blender', 'rename Chrome to Web': 'rename:3,Web', 'youtube.com': 'add:Youtube',
            'https://www.bbc.co.uk/news': 'add:Bbc', 'ctrl+shift+m': 'add:Ctrl+Shift+M', 'control + c': 'add:Ctrl+C', 'F13': 'add:F13',
            'type hello': 'add:hello', 'mute mic': 'add:Mute mic', 'volume up': 'add:Volume up', 'next track': 'add:Next track',
            'cpu': 'add:Processor', 'emoji': 'add:Emoji', 'task manager': 'add:Task Manager', 'recycle bin': 'add:Recycle Bin'}
        got = self.node('''const c=make([key(1,'Steam'),key(2,'Discord'),key(3,'Chrome')]);
            const context={config:c,page:'main',programs:[{name:'Blender',target:'C:/b/blender.exe'}]};
            const line=d=>d.kind+':'+[d.key&&d.kind==='add'?d.key.label:d.name??d.from??d.id,d.to??d.shown??d.label??(d.kind==='replace'?d.key.label:undefined)].filter(x=>x!==undefined).join();
            return ''' + json.dumps(list(cases)) + '''.map(text=>{const list=W.read(text,context);return [text,line(list[0].do),list.length<=8,list.slice(-2).map(x=>x.do.kind).join()];});''')
        for text, first, short, ending in got:
            with self.subTest(text):
                self.assertEqual((first, short, ending), (cases[text], True, 'file,shortcut'))

    def test_plain_requests(self):
        cases = {
            'lock my pc': 'Lock PC', 'lock my PC': 'Lock PC', 'lock the computer please': 'Lock PC', 'please lock my computer': 'Lock PC',
            'mute my mic': 'Mute mic', 'turn the volume up': 'Volume up', 'turn down the volume': 'Volume down',
            'take a screenshot': 'Screenshot', 'zzqx': None, 'zzqx my pc': None, 'turn it off': None, 'take the': None}
        got = self.node('return ' + json.dumps(list(cases)) + '''.map(t=>W.read(t,{programs:[{name:'Office',target:'C:/o/office.exe'}]})[0].do.key?.label??null);''')
        self.assertEqual(dict(zip(cases, got, strict=True)), cases)

    def test_punctuation_that_is_meant(self):
        got = self.node('''const c=make([key(1,'Chrome')]),read=text=>W.read(text,{config:c,page:'main'})[0].do;
            const does=text=>{const a=read(text).key.actions[0];return a.text??a.keys??a.target;};
            return [...['type Hello!','type Really?','write a. b.','make Chrome type Yes!','ctrl+.','press ctrl+.','make Chrome press ctrl+.','make Chrome open youtube.com.',
              'youtube.com.','ctrl+c.'].map(does),read('rename Chrome to Go!').label,read('rename Chrome to Web.').label,W.read('take a screenshot.')[0].do.key.label];''')
        self.assertEqual(got, ['Hello!', 'Really?', 'a. b.', 'Yes!', 'ctrl+period', 'ctrl+period', 'ctrl+period', 'https://youtube.com',
                               'https://youtube.com', 'ctrl+c', 'Go!', 'Web', 'Screenshot'])

    def test_an_address_that_can_not_exist(self):
        got = self.node("return ['localhost:99999','make A open localhost:99999','https://a.b:99999/x'].map(t=>W.read(t,{config:make([key(1,'A')]),page:'main'}).map(x=>x.do.kind));")
        self.assertEqual(got, [['file', 'shortcut']] * 3)

    def test_mute_one_program(self):
        got = self.node('''const programs=[{name:'Spotify',target:'C:\\\\s\\\\Spotify.exe'},{name:'Discord',target:'C:/d/Update.exe'},{name:'Steam',target:'C:/Steam.lnk'}];
            return ['mute my spotify please','mute discord','mute steam','mute my pc']
              .map(text=>W.read(text,{programs}).map(x=>x.do.key).filter(k=>k?.actions[0].target?.startsWith('app:')));''')
        self.assertEqual([[(key['label'], key['actions'][0]['target']) for key in keys] for keys in got],
                         [[('Mute Spotify', 'app:Spotify.exe')], [], [], []])
        config_check._check_button({**got[0][0], 'id': 1}, {'main': []}, {})

    def test_timer_labels_fit(self):
        got = self.node("return ['25 min timer','168 hours','100001 seconds'].map(t=>{const a=W.read(t)[0];return [a.title,a.do.key.label];});")
        self.assertEqual(got, [['Add a 25 min timer', '25 min timer'], ['Add a 168 hour timer', '168 hour timer'],
                               ['Add a 100001 sec timer', '100001 sec']])

    def test_nothing_fits(self):
        got = self.node("return ['','qqzzxx','swap a and','remove nothing here'].map(t=>W.read(t,{config:make([]),page:'main'}).map(x=>x.do.kind));")
        self.assertEqual(got, [['file', 'shortcut']] * 4)

    def test_shortcuts_from_events(self):
        got = self.node('''const e=(key,code,...held)=>S.pressedShortcut({key,code,ctrlKey:held.includes('c'),shiftKey:held.includes('s'),altKey:held.includes('a'),metaKey:held.includes('w')});
            return [e('M','KeyM','c','s'),e('Control','ControlLeft','c'),e('!','Digit1','s'),e('F5','F5'),e('.','Period','w'),e(' ','Space','a'),
              e('ArrowUp','ArrowUp','c'),e('7','Numpad7'),e('Dead','IntlRo')];''')
        self.assertEqual(got, ['ctrl+shift+m', None, 'shift+1', 'f5', 'win+period', 'alt+space', 'ctrl+up', 'numpad7', None])

    def test_shortcuts_from_other_keyboards(self):
        got = self.node('''const e=(key,code)=>S.pressedShortcut({key,code,ctrlKey:true});
            return [e('z','KeyY'),e('a','KeyQ'),e('m','Semicolon'),e('-','Slash'),e('+','BracketRight'),e('\u03b6','KeyZ'),e('&','Digit1'),e('-','NumpadSubtract')];''')
        self.assertEqual(got, ['ctrl+z', 'ctrl+a', 'ctrl+m', 'ctrl+minus', 'ctrl+equals', 'ctrl+z', 'ctrl+1', None])

    def test_every_catalogue_key_is_valid(self):
        items = self.node("return C.catalogue().concat(['3 min timer','type hi','a.com','ctrl+k'].map(t=>({key:W.read(t)[0].do.key})));")
        icons = {icon['id'] for icon in json.loads((ROOT / 'vendor/lucide/catalog.json').read_text(encoding='utf-8'))['icons']}
        self.assertGreaterEqual(len(items), 34)
        for item in items:
            with self.subTest(item['key']['label']):
                config_check._check_button({**item['key'], 'id': 1}, {'main': []}, {})
                self.assertTrue(item['key']['icon'] in icons)

    def test_undo_after_another_window_deleted_the_page(self):
        got = self.bench("""await start(make([key(1,'A')],undefined,[key(1,'B')]));A.showPage('other');A.setScreen('todo',true);await settle();
            const {other,...pages}=disk.profiles.main.pages,{other:_,...grids}=disk.profiles.main.grids;
            disk={...disk,profiles:{main:{...disk.profiles.main,pages,grids}}};revision++;A.setScreen('mixer',false);await settle();const seen=[bench.page];
            for(const step of [H.undo,H.undo,H.redo]){step();await settle();seen.push(bench.page);}return [seen,Object.keys(disk.profiles.main.pages),disk.panel.screens];""")
        self.assertEqual(got, [['main'] * 4, ['main'], ['keys', 't3', 'mixer', 'status', 'todo']])

    def test_a_page_for_an_older_panel(self):
        got = self.node('''const old=grid=>({default_profile:'p',profiles:{p:{match:[],pages:{main:[key(7,'Row 2',{actions:[{type:'press',id:18}]})]},...(grid&&{grids:{main:grid}})}}});
            const at=c=>{const k=M.forPanel(c).profiles.p.pages.main[0];return [k.id,k.actions[0].id];};
            return [at(old()),at(old([5,3])),at(old([7,4])),fails(()=>M.forPanel(old([8,4])))];''')
        self.assertEqual(got[:3], [[8, 20], [9, 18], [7, 18]])  # no grid means 6 x 3, as in host/key_grid.py
        self.assertIn('larger than the panel', got[3])

    def test_the_bottom_row_is_on_every_page(self):
        got = self.node('''const c=make([key(1,'A')],[]),put=M.put(c,'main',22,key(0,'B')),moved=M.move(c,'main',1,23);
            const old=make([key(1,'A')],[],[key(25,'Own')]),clash=make([key(24,'Mine',{span:2})],[],[key(25,'Own'),key(28,'Free')]);
            return [labels(put,'other'),labels(moved),labels(moved,'other'),M.isBottomRowShared(put),labels(old),labels(M.put(old,'main',22,key(0,'B')),'other'),M.isBottomRowShared(clash),labels(clash),labels(clash,'other')];''')
        self.assertEqual(got, [{'22': 'B'}, {'23': 'A'}, {'23': 'A'}, True, {'1': 'A', '25': 'Own'}, {'22': 'B', '25': 'Own'},
                               False, {'24': 'Mine', '28': 'Free'}, {'25': 'Own', '28': 'Free'}])

    def test_every_key_is_where_the_panel_shows_it(self):
        rng, profiles = random.Random(7), []
        for _ in range(250):
            grids = {name: rng.choice([key_grid.DEFAULT, key_grid.PANEL_DEFAULT]) for name in ('main', 'other', 'pinned')}
            lists = {name: random_page(rng, grid, .15 if name == 'pinned' else .5) for name, grid in grids.items()}
            for name, keys in lists.items():
                for button in keys:
                    button.update(label=f'{name}{button["id"]}', actions=[{'type': 'open', 'target': 'a.exe'}])
                    if button.pop('live', None):
                        button['live'] = 'clock'
            profile = {'match': [], 'pages': {name: lists[name] for name in ('main', 'other')}, 'pinned': lists['pinned'],
                       'grids': {name: key_grid.stamp(grids[name]) for name in ('main', 'other')}, 'pinned_grid': key_grid.stamp(grids['pinned'])}
            try:
                config_check.validate_config({'default_profile': 'p', 'profiles': {'p': profile}})
            except ValueError:
                continue  # a pinned key and a wide one on the same grid
            profiles.append(profile)
        self.assertGreater(len(profiles), 100)
        got = self.node('''return ''' + json.dumps(profiles) + '''.map(p=>{const c={default_profile:'p',profiles:{p}},all=c=>[...Object.values(c.profiles.p.pages).flat(),...c.profiles.p.pinned].map(k=>k.label).sort();
              try{const next=M.forPanel(c),id=M.firstEmpty(c,'main');
                return {next,kept:JSON.stringify(all(next))===JSON.stringify(all(c)),shown:['main','other'].map(page=>M.at(c,page).flatMap(s=>s&&!s.covered?[[s.id,s.key.span||1,s.key.label]]:[])),
                  more:id&&M.put(c,'main',id,key(0,'New')),again:JSON.stringify(M.forPanel(next))===JSON.stringify(next)};}catch(e){return {problem:e.message};}});''')
        full, moved = 0, 0
        for profile, result in zip(profiles, got, strict=True):
            if 'problem' in result:
                self.assertIn('no room for', result['problem'])
                full += 1
                continue
            self.assertTrue(result['kept'] and result['again'])
            for config in filter(None, (result['next'], result['more'])):
                config_check.validate_config({**config, 'version': 3})
            for page, shown in zip(('main', 'other'), result['shown'], strict=True):
                panel = [[b['id'], key_grid.span_of(b), b['label']]
                         for b in key_grid.place_profile_page(key_grid.shared_row(profile), page, key_grid.PANEL_DEFAULT).buttons]
                extra = [key for key in shown if key not in panel]
                self.assertEqual([key for key in shown if key not in extra], panel)
                moved += len(extra)  # the panel hides these
        self.assertGreater(moved, 0)
        self.assertLess(full, len(profiles) * .1, 'too many full pages')

    def test_a_pinned_key_keeps_working_on_the_same_keys(self):
        got = self.node('''const pin=key(28,'Pin',{actions:[{type:'press',id:1}]}),at=c=>c.profiles.main.pinned.find(k=>k.label==='Pin').actions[0].id;
            const two=make([key(1,'Files'),key(2,'Browser')],[pin],[key(1,'Copy'),key(2,'Delete')]),before=JSON.stringify(two);
            const one=make([key(1,'Files'),key(2,'Browser')],[pin]),shared=make([key(2,'Browser')],[key(1,'Shared'),pin],[key(3,'Copy')]);
            return [fails(()=>M.move(two,'main',1,2)),JSON.stringify(two)===before,at(M.move(two,'main',2,9)),at(M.move(one,'main',1,2)),at(M.move(one,'main',1,9)),
              at(M.move(shared,'main',1,2)),at(M.move(shared,'main',1,3)),fails(()=>M.move(make([key(2,'A')],[pin]),'main',2,1))];''')
        self.assertIn('Pin works on the key in this place on every page', got[0])
        self.assertEqual(got[1:7], [True, 1, 2, 9, 2, 3])
        self.assertIn('on every page', got[7])  # it pressed nothing there, and would press A now

    def test_the_host_takes_every_move_and_every_new_key(self):
        got = self.node('''const c=make([key(1,'Clock',{span:2,live:'clock',actions:[]}),key(5,'B'),key(6,'C',{span:2}),key(9,'D',{span:3}),key(14,'E')],[key(28,'Home'),key(22,'Wide',{span:2})],[key(1,'X'),key(7,'Y'),key(21,'Z')]);
            const moved=[],keys=[key(0,'N'),key(0,'N',{span:2}),key(0,'N',{span:2,live:'date',actions:[]})];
            for(let from=1;from<=28;from++)for(let to=1;to<=28;to++)try{moved.push([from,to,M.move(c,'main',from,to)]);}catch{}
            const added=[];
            for(const page of ['main','other'])for(let id=1;id<=28;id++)for(const one of keys)try{added.push(M.put(c,page,id,one));}catch{}
            return [moved,added];''')
        got, added = got
        self.assertGreater(len(got), 300)
        self.assertGreater(len(added), 120)
        for config in added:
            config_check.validate_config(config)
        for start, end, config in got:
            with self.subTest(start=start, end=end):
                config_check.validate_config(config)
                keys = config['profiles']['main']['pages']['main'] + config['profiles']['main']['pinned']
                self.assertEqual(sorted(key['label'] for key in keys), ['B', 'C', 'Clock', 'D', 'E', 'Home', 'Wide'])

    def test_saving_keeps_the_changes_of_another_window(self):
        got = self.node('''const base=M.forPanel(make([key(1,'A')])),keys=c=>labels(c)[1],shown=c=>c.panel?.screens.join();
            let disk=base,revision=1;
            globalThis.fetch=async(path,{body})=>{
              const answer=(data,status=200)=>({ok:status<400,status,json:async()=>data}),name=path.replace('/api/','');
              if(name==='config'&&body){const sent=JSON.parse(body);if(sent.revision!==revision)return answer({error:'changed'},409);disk=sent.config;revision++;}
              return answer({config:{config:disk,revision},icons:{icons:[]},programs:{programs:[]},status:{}}[name]);};
            const mine=(await PC.load()).config;
            disk=M.setScreen(disk,'todo',true);revision++;
            const saved=await PC.save(M.edit(mine,'main',1,{label:'B'}),1),both=[keys(disk),shown(disk),shown(saved.config)];
            const next=await PC.save(M.edit(saved.config,'main',1,{label:'C'}),saved.revision),after=[keys(disk),shown(disk),shown(next.config)];
            disk=M.edit(disk,'main',1,{label:'Theirs'});revision++;
            const clash=await PC.save(M.edit(next.config,'main',1,{label:'Mine'}),next.revision).catch(e=>e.message+keys(e.current.config));
            return [both,after,clash,keys(disk)];''')
        screens = 'keys,t3,mixer,status,todo'
        self.assertEqual(got[:2], [['B', screens, screens], ['C', screens, screens]])
        self.assertRegex(got[2], 'another window too.*Theirs$')
        self.assertEqual(got[3], 'Theirs')

    def test_changes_of_two_windows_go_together_key_by_key(self):
        got = self.node('''const base=M.forPanel(make([key(1,'A'),key(2,'B'),key(3,'C')],[key(28,'Home')],[key(1,'X')])),seen={};
            const edit=(id,label,page='main')=>c=>M.edit(c,page,id,{label}),put=(id,label,more={},page='main')=>c=>M.put(c,page,id,key(0,label,more));
            const move=(a,b)=>c=>M.move(c,'main',a,b),off=id=>c=>M.remove(c,'main',id),addPage=c=>M.addPage(c).config,press={actions:[{type:'press',id:1}]};
            const cases={edits:[edit(1,'Mine'),edit(2,'Theirs')],adds:[put(4,'Mine'),put(5,'Theirs')],away:[off(1),edit(2,'Theirs')],same:[off(1),off(1)],
              pages:[edit(1,'Mine'),edit(1,'Theirs','other')],pinned:[edit(28,'Mine'),put(4,'Theirs')],page:[addPage,edit(1,'Theirs')],moved:[move(1,9),edit(2,'Theirs')],
              one:[edit(1,'Mine'),edit(1,'Theirs')],place:[put(4,'Mine'),put(4,'Theirs')],gone:[edit(1,'Mine'),off(1)],twice:[move(1,9),move(1,10)],
              wide:[put(4,'Mine',{span:2}),put(5,'Theirs')],bottom:[put(23,'Mine'),put(23,'Theirs',{},'other')],presses:[put(4,'Mine',press),move(1,9)],twoPages:[c=>put(5,'P',{},'page3')(addPage(c)),addPage]};
            for(const [name,[mine,theirs]] of Object.entries(cases))for(const [side,a,b] of [['',mine,theirs],[' turned',theirs,mine]]){
              try{const c=G.merge(base,a(base),b(base));seen[name+side]=[labels(c),labels(c,'other'),c];}catch(e){seen[name+side]=e.message;}}
            return seen;''')
        rest = {'2': 'B', '3': 'C', '28': 'Home'}
        together = {
            'edits': {**rest, '1': 'Mine', '2': 'Theirs'}, 'adds': {**rest, '1': 'A', '4': 'Mine', '5': 'Theirs'}, 'away': {**rest, '2': 'Theirs'},
            'same': rest, 'pages': {**rest, '1': 'Mine'}, 'pinned': {**rest, '1': 'A', '4': 'Theirs', '28': 'Mine'}, 'page': {**rest, '1': 'Theirs'},
            'moved': {**rest, '2': 'Theirs', '9': 'A'}}
        for name, result in got.items():
            with self.subTest(name):
                if (kind := name.removesuffix(' turned')) in together:
                    self.assertEqual(result[0], together[kind])
                    self.assertEqual(result[1]['1'], 'Theirs' if kind == 'pages' else 'X')
                    config_check.validate_config(result[2])
                else:
                    self.assertIn('another window', result)

    def test_a_change_in_another_window_stays_after_undo(self):
        got = self.bench('''await start(make([key(1,'A'),key(2,'B')]));const theirs=change=>{disk=change(disk);revision++;};
            const name=label=>{A.editKey(T.tileAt[0],{label},label);return settle();},now=()=>[labels(disk),same()],same=()=>JSON.stringify(labels(disk))===JSON.stringify(labels(bench.config));
            await name('Mine');theirs(c=>M.edit(c,'main',2,{label:'Theirs'}));await name('Mine 2');const seen=[now()];
            H.undo();await settle();seen.push(now());H.undo();await settle();seen.push(now());
            theirs(c=>M.edit(c,'main',1,{label:'Theirs 1'}));await name('Lost');seen.push([...now(),said(),H.canUndo()]);
            await name('Again');seen.push(now());return seen;''')
        two = {'2': 'Theirs', '28': 'Home'}
        self.assertEqual([seen[:2] for seen in got], [[{'1': name, **two}, True] for name in ('Mine 2', 'Mine', 'A', 'Theirs 1', 'Again')])
        self.assertRegex(got[3][2], '^Not saved: .*another window')
        self.assertFalse(got[3][3])

    def test_a_conflict_only_drops_the_change_that_both_made(self):
        for wait in (0, 7):  # the later changes are made before the first save, and while it is under way
            with self.subTest(wait=wait):
                got = self.bench('''await start(make([key(1,'Files'),key(2,'Terminal'),key(3,'Chrome')]));disk=M.edit(disk,'main',1,{label:'Theirs'});revision++;
                    A.takeOff(T.tileAt[0]);await new Promise(done=>setTimeout(done,%d));A.takeOff(T.tileAt[1]);A.editKey(T.tileAt[2],{label:'Browser'},'');await settle();
                    const seen=[labels(disk),labels(bench.config),said(),bench.revision===revision];H.undo();H.undo();await settle();return [...seen,labels(disk)];''' % wait)
                self.assertEqual(got[0], {'1': 'Theirs', '3': 'Browser', '28': 'Home'})
                self.assertEqual(got[1], got[0])
                self.assertRegex(got[2], 'another window')
                self.assertTrue(got[3])
                self.assertEqual(got[4], {'1': 'Theirs', '2': 'Terminal', '3': 'Chrome', '28': 'Home'})

    def bench(self, script):
        """Runs the page's own files with a stand-in for the page and the host. `disk` is the file; `refuse` picks what is turned down."""
        return self.node('''const boxes={};
            globalThis.document={getElementById:id=>boxes[id]??={classList:{toggle(){}}}};globalThis.matchMedia=()=>({matches:true});
            globalThis.DOMParser=class{parseFromString(){return {documentElement:{children:[],querySelectorAll:()=>[]}};}};globalThis.Path2D=class{addPath(){}};
            let disk=null,revision=1,refuse=()=>false;
            globalThis.fetch=async(path,{body})=>{
              const answer=(data,status=200)=>({ok:status<400,status,json:async()=>data}),name=path.replace('/api/','');
              await new Promise(done=>setTimeout(done,5));
              if(name==='config'&&body){const sent=JSON.parse(body);if(refuse(sent.config))return answer({error:'no'},400);
                if(sent.revision!==revision)return answer({error:'changed'},409);disk=sent.config;revision++;}
              return answer({config:{config:disk,revision},icons:{icons:[]},programs:{programs:[]},status:{}}[name]);};
            const {bench}=await load('state'),T=await load('tiles'),A=await load('actions'),H=await load('history');
            bench.sound=false;
            const start=async config=>{disk=config;Object.assign(bench,await PC.load(),{page:'main'});T.matchTiles();};
            const settle=()=>new Promise(done=>setTimeout(done,80)),said=()=>boxes.message.textContent;
            const addStep=(name,place)=>{A.askFor('step',place);A.useKey(C.catalogue().find(x=>x.key.label===name).key);};
            const outside=brightness=>{disk={...disk,display:{brightness}};revision++;};''' + script)

    def test_a_step_that_needs_a_hold_keeps_it(self):
        got = self.bench('''await start(make([key(1,'Chrome'),key(2,'Held',{hold_actions:[{type:'home'}]})]));
            addStep('Sleep',0);const note=said();addStep('Sleep',1);const refused=said();await settle();
            return [M.at(disk,'main')[0].key,note,M.at(disk,'main')[1].key,refused,disk];''')
        self.assertTrue(got[0]['confirm'])
        self.assertEqual([step['type'] for step in got[0]['actions']], ['open', 'shell'])
        self.assertIn('Chrome now has to be held to run', got[1])
        self.assertEqual(len(got[2]['actions']), 1)
        self.assertIn('already has its own hold', got[3])
        config_check.validate_config(got[4])

    def test_a_refused_save_keeps_what_others_changed(self):
        got = self.bench('''await start({...make([key(1,'A')]),display:{brightness:20}});
            outside(80);refuse=c=>labels(c)[1].startsWith('Bad');
            const name=label=>A.editKey(T.tileAt[0],{label},label),now=c=>[labels(c)[1],c.display.brightness];
            name('B');await new Promise(done=>setTimeout(done,2));name('Bad');name('Bad too');await settle();
            const back=[...now(bench.config),said()];
            name('C');await settle();const next=now(disk);
            H.undo();await settle();const undone=now(disk);
            H.undo();await settle();return [back,next,undone,now(disk),H.canUndo()];''')
        self.assertEqual(got, [['B', 80, 'Not saved: no'], ['C', 80], ['B', 80], ['A', 80], False])

    def test_what_another_window_deletes_stays_deleted(self):
        got = self.bench('''await start({...make([key(1,'A')]),calendar:{url:'x'}});
            const name=label=>{A.editKey(T.tileAt[0],{label},label);return settle();},now=()=>[labels(disk)[1],'calendar' in disk];
            await name('B');const {calendar,...rest}=disk;disk=rest;revision++;
            const seen=[];for(const label of ['C','D']){await name(label);seen.push(now());}
            for(const step of [H.undo,H.undo,H.undo,H.redo]){step();await settle();seen.push(now());}return seen;''')
        self.assertEqual(got, [[name, False] for name in 'CDCBAB'])

    def test_a_key_with_states(self):
        """Every Mic, Mute and Play / pause key the app comes with: their steps and names are in their states."""
        for name in ('profiles.default.json',):
            config = json.loads((ROOT / 'host' / name).read_text(encoding='utf-8'))
            profile = config['profiles'][config['default_profile']]
            keys = [key for keys in [profile.get('pinned', []), *profile['pages'].values()] for key in keys if key.get('states')]
            self.assertGreaterEqual({key['label'] for key in keys}, {'Mic', 'Mute', 'Play / pause'})
            for toggle in {key['label']: key for key in keys}.values():
                with self.subTest(name, label=toggle['label']):
                    got = self.bench('const toggle=' + json.dumps({**toggle, 'id': 1}) + ''';await start(make([toggle]));
                        const now=()=>M.at(disk,'main')[0].key,seen=[D.describe(toggle)];
                        addStep('Lock PC',0);seen.push(said());await settle();seen.push(now(),disk);
                        A.editKey(T.tileAt[0],X.removeLastStep(now()),'');await settle();seen.push(now(),X.canRemoveLastStep(now()));
                        A.renameKey(T.tileAt[0],'Mine');await settle();return [...seen,now()];''')
                    does, note, longer, config, shorter, can_remove, renamed = got
                    self.assertRegex(does, '^(Mutes|Plays)')
                    self.assertEqual(note, 'Then: Presses Windows + L')
                    for before, after in zip(toggle['states'], longer['states'], strict=True):
                        self.assertEqual(after, {**before, 'actions': before['actions'] + [{'type': 'hotkey', 'keys': 'win+l'}]})
                    config_check.validate_config(config)
                    self.assertEqual((shorter, can_remove), ({**toggle, 'id': 1}, False))
                    self.assertEqual([renamed['label'], *(state['label'] for state in renamed['states'])], ['Mine'] * 3)

    def test_states_that_differ_or_use_the_steps_of_the_key(self):
        got = self.node('''const step=target=>({type:'open',target:target+'.exe'}),one=step('a'),two=step('b'),more=step('c');
            const differ=key(1,'K',{actions:[],states:[{label:'On',actions:[one]},{label:'Off',actions:[two]}]});
            const shared=key(1,'K',{actions:[one],states:[{label:'On'},{label:'Off',actions:[one]}]});
            const both={...differ,...X.addSteps(differ,[more])};
            return [D.describe(differ),D.describeShortly(differ,20),X.canRemoveLastStep(differ),D.describe(both),X.canRemoveLastStep(both),
              D.describe(shared),X.addSteps(shared,[more]),X.newName(key(1,'A'),'B')];''')
        one, more = {'type': 'open', 'target': 'a.exe'}, {'type': 'open', 'target': 'c.exe'}
        self.assertEqual(got, [
            'On: Opens A. Off: Opens B', 'Does something else each time', False, 'On: Opens A, then opens C. Off: Opens B, then opens C', True,
            'Opens K', {'actions': [one, more], 'states': [{'label': 'On'}, {'label': 'Off', 'actions': [one, more]}]}, {'label': 'B'}])

    def test_a_part_that_is_there_with_states_is_pointed_out(self):
        got = self.node('''const mic=C.catalogue().find(x=>x.key.label==='Mute mic').key;
            const toggle=key(4,'Mic',{actions:undefined,states:[{actions:mic.actions},{actions:mic.actions}]});
            return M.find(make([toggle]),mic);''')
        self.assertEqual(got, {'page': 'main', 'id': 4})

    def test_a_key_replaced_while_turned_goes_back_by_itself(self):
        got = self.bench('''await start(make([key(1,'Chrome')]));const use=name=>A.useKey(C.catalogue().find(x=>x.key.label===name).key);
            const later=ms=>new Promise(done=>setTimeout(done,ms)),seen=[];
            A.turnKey(T.tileAt[0]);use('Mute sound');seen.push(!!bench.turned);await later(600);seen.push(!!bench.turned);
            A.turnKey(T.tileAt[0]);use('Volume up');use('Volume down');seen.push(!!bench.turned);await settle();seen.push(labels(disk));
            A.turnKey(T.tileAt[0]);use('Lock PC');A.keepTurned();await later(600);seen.push(!!bench.turned);use('Paste');await settle();return [...seen,labels(disk)];''')
        self.assertEqual(got, [True, False, False, {'1': 'Volume up', '2': 'Volume down', '28': 'Home'}, True,
                               {'1': 'Paste', '2': 'Volume down', '28': 'Home'}])

    def test_a_short_description_keeps_the_last_step(self):
        got = self.node('''const open=name=>({type:'open',target:name+'.exe'}),sleep=C.catalogue().find(x=>x.key.label==='Sleep').key.actions[0];
            const say=(...names)=>D.describeShortly({label:'K',actions:[...names.map(open),sleep]});
            return [say('Chrome'),say('Chrome',...Array(9).fill('Calculator')),say('x'.repeat(60),'y'.repeat(60))];''')
        self.assertEqual(got[0], 'Opens Chrome, then puts this PC to sleep')
        self.assertTrue(got[1].startswith('Opens Chrome, opens Calculator'))
        for text in got:
            self.assertLessEqual(len(text), 95)
            self.assertTrue(text.endswith('then puts this PC to sleep'), text)

    def test_a_key_that_takes_a_while_to_find_goes_where_it_was_meant(self):
        got = self.bench('''await start(make([key(1,'Chrome'),key(3,'Files')]));
            const {fetch}=globalThis,seen=[];
            globalThis.fetch=async(path,options)=>{if(!path.endsWith('pick-to-open'))return fetch(path,options);
              await new Promise(done=>setTimeout(done,20));return {ok:true,json:async()=>({path:'C:/Doc.txt'})};};
            const during=async(before,meanwhile)=>{A.putBack();before();const found=A.useFile();meanwhile();await found;await settle();
              seen.push([labels(disk),said()]);H.undo();await settle();};
            const nothing=()=>{},turn=place=>()=>A.turnKey(T.tileAt[place]),choose=place=>()=>A.choosePlace(place);
            await during(nothing,turn(0));
            await during(choose(8),nothing);
            await during(turn(0),nothing);
            const before=JSON.stringify(labels(disk));
            for(const [first,then] of [[choose(8),turn(0)],[turn(0),turn(2)],[turn(0),A.putBack]]){A.putBack();first();const found=A.useFile();then();await found;await settle();
              seen.push([JSON.stringify(labels(disk))===before,said()]);}
            A.putBack();turn(0)();const late=A.useFile();A.useKey(C.catalogue().find(x=>x.key.label==='Mute sound').key);
            await late;await settle();seen.push([labels(disk)[1],said()]);H.undo();await settle();
            A.putBack();choose(8)();await Promise.all([A.useFile(),A.useFile()]);await settle();seen.push(labels(disk));return seen;''')
        self.assertEqual([labels for labels, _ in got[:3]], [
            {'1': 'Chrome', '2': 'Doc', '3': 'Files', '28': 'Home'},
            {'1': 'Chrome', '3': 'Files', '9': 'Doc', '28': 'Home'},
            {'1': 'Doc', '3': 'Files', '28': 'Home'}])
        for unchanged, message in got[3:6]:
            self.assertTrue(unchanged)
            self.assertIn('was not added', message)
        self.assertEqual(got[6][0], 'Mute sound')
        self.assertIn('Doc was not added', got[6][1])
        self.assertEqual(got[7], {'1': 'Chrome', '3': 'Files', '9': 'Doc', '28': 'Home'})

    def test_a_key_found_late_goes_on_the_page_where_it_was_chosen(self):
        got = self.bench('''await start(make([key(1,'Chrome')]));
            const {fetch}=globalThis;
            globalThis.fetch=async(path,options)=>{if(!path.endsWith('pick-to-open'))return fetch(path,options);
              await new Promise(done=>setTimeout(done,20));return {ok:true,json:async()=>({path:'C:/Doc.txt'})};};
            const found=A.useFile();A.showPage('other');await found;await settle();
            return [labels(disk),labels(disk,'other'),bench.page,said()];''')
        self.assertEqual(got, [{'1': 'Chrome', '2': 'Doc', '28': 'Home'}, {'28': 'Home'}, 'other', 'Doc is on Page 1, where you chose it'])

    def test_a_new_page_says_which_keys_it_shares(self):
        got = self.bench('''await start(make([key(1,'A')]));A.addPage();const shared=said();
            await settle();await start(make([key(1,'A'),key(22,'Own')],undefined,[key(22,'Other')]));A.addPage();return [shared,said()];''')
        self.assertEqual(got, ['New page. The bottom row stays on every page', 'New page. Keys with a pin stay on every page'])


if __name__ == '__main__':
    unittest.main()
