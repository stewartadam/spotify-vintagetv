// Offline portal interaction tests. Run with node --test tests/portal.mjs.
import {test} from 'node:test';
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import vm from 'node:vm';

const html = readFileSync(new URL('../src/setup.html', import.meta.url), 'utf8');
const script = html.split('<script>')[1].split('</script>')[0];
const url = 'https://accounts.spotify.com/authorize?state=test';
const flush = () => new Promise(resolve => setImmediate(resolve));

async function portal({setup = false, paired = true, blocked = false, available = true} = {}) {
  const nodes = {}, events = {}, calls = [], debug = [];
  let opened, destination, timer, socket;
  const el = id => nodes[id];
  for (const [,id] of html.matchAll(/id="([^"]+)"/g)) {
    nodes[id] = {
      value:'', dataset:{}, elements:{mode:{}}, reset(){}, setAttribute(){}, removeAttribute(){},
      querySelector(){return {};}, addEventListener(){}, append(){},
      submit(fields) { this.fields = fields; return this.onsubmit({preventDefault(){}}); }
    };
  }
  el("quality").value = "S";
  let data;
  class WebSocket {
    static OPEN=1;
    constructor(){socket=this; this.readyState=1;}
    send(mode){this.mode=mode;}
    close(){this.closed=true; this.onclose();}
    frame(){this.onmessage({data:new Uint8Array(this.mode==="S"?9600:38400).fill(0xf1).buffer});}
  }
  el('screen').getContext = () => ({createImageData:(w,h)=>({data:data=new Uint8ClampedArray(w*h*4)}),putImageData(){}});
  const document = {getElementById:el, addEventListener:(name,fn)=>events[name]=fn};
  vm.runInNewContext(script, {
    document, console:{log:(...args)=>debug.push(args)}, AbortController, performance,
    FormData:class {constructor(form){return Object.entries(form.fields);}},
    WebSocket,location:{host:"vintagetv.local"},window:{addEventListener(){},open(){opened=true; return blocked ? null : {location:{replace(v){destination=v;}}};}},
    setInterval(){}, setTimeout(fn){timer=fn;},clearTimeout(){timer=null;},
    async fetch(path,opts){
      calls.push({path,opts});
      if(path==='/updates/check') return {ok:true,text:()=>JSON.stringify({available,version:'ota-10',size:941000,sha256:'test'})};
      if(path==='/spotify/start') assert.ok(opened);
      return {ok:true, json:()=>({setup,paired,client_id:"demo",callback:"https://example.org/",playback:"Playing",artwork:true,heap:8192,pattern:false,fps10:300,slot:'app1'}),
        text:()=>path==='/spotify/start'?url:'OK',
        arrayBuffer:()=>new Uint8Array(38400).fill(0xf1).buffer};
    }
  });
  await flush();
  return {el, calls, debug, get data(){return data;},get socket(){return socket;}, destination:()=>destination,timer:()=>timer,
    hide(){document.hidden=true;events.visibilitychange();}};
}

for (const blocked of [true,false]) test('Spotify pop-up '+(blocked?'blocked':'allowed'),async()=>{
  const p=await portal({blocked});
  await p.el('spotify').submit({client_id:'demo'});
  assert.equal(p.destination(),blocked?undefined:url);
  assert.equal(p.debug[0][1],url);
  assert.equal(p.el('retry').href,url);
  assert.equal(p.el('finish').open,true);
  assert.equal(p.el('sign-in').open,false);
  await p.el('pair').submit({response:'{"state":"test","code":"sample"}'});
  assert.deepEqual(p.calls.slice(-2).map(c=>c.path),['/spotify/finish','/status']);
  assert.ok(p.el('retry').hidden);
});

test('setup network can join without a separate password prompt',async()=>{
  const p=await portal({setup:true,paired:false});
  assert.ok(p.el('nav').hidden);
  await p.el('wifi').submit({ssid:'test',password:''});
  assert.equal(p.calls.at(-1).path,'/wifi');
  assert.ok(!('X-VintageTV-Key' in p.calls.at(-1).opts.headers));
});

test('refresh restores pairing and settings on the LAN',async()=>{
  const p=await portal();
  assert.equal(p.el('sign-in').open,false);
  assert.equal(p.el('pairing-state').textContent,'Spotify paired');
  assert.equal(p.el('client-id').value,'demo');
  assert.equal(p.el('callback').value,'https://example.org/');
  assert.match(p.el('playback').textContent,/Playing.*Album artwork/);
  assert.equal(p.el('key'),undefined);
});

test('Status opens first, preview is bounded and stops when hidden or switching tabs', async()=>{
  const p=await portal();
  assert.equal(p.el('status').hidden,false);
  assert.ok(p.el('settings').hidden && p.el('setup').hidden);
  assert.equal(p.calls.length,1);
  p.el('toggle').onclick();
  p.socket.onopen();
  p.socket.frame();
  assert.equal(p.data.length,160*120*4);
  assert.deepEqual([...p.data.slice(0,8)],[17,17,17,255,255,255,255,255]);
  p.el('quality').value='F';
  p.el('quality').onchange();
  p.socket.onopen();
  p.socket.frame();
  assert.equal(p.data.length,320*240*4);
  assert.ok(p.timer());
  p.hide();
  assert.ok(p.socket.closed);
  assert.equal(p.timer(),null);
  p.el('settings-tab').onclick();
  assert.ok(p.el('screen').hidden && p.el('status').hidden);
});

test('manual firmware upload and separate checking and installation',async()=>{
  const p=await portal();
  p.el('setup-tab').onclick();
  assert.equal(p.el('setup').hidden,false);
  assert.match(html,/<details id="firmware">/);
  await p.el('check').onclick();
  assert.equal(p.calls.at(-1).path,'/updates/check');
  assert.equal(p.el('install').hidden,false);
  await p.el('install').onclick();
  assert.equal(p.calls.at(-1).path,'/updates/install');
  assert.equal(JSON.parse(p.calls.at(-1).opts.body).version,'ota-10');
  const q=await portal({available:false});
  await q.el('check').onclick();
  assert.ok(q.el('install').hidden);
  await q.el('update').submit({firmware:'binary'});
  assert.equal(q.calls.at(-1).path,'/update');
  assert.equal(q.calls.at(-1).opts.body,'binary');
});
