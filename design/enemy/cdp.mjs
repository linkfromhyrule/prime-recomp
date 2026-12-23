// Drives a headless Edge (PHR_BROWSER: another Chromium) of its own (own profile, local port): const b=await edge(w,h); await b.go(url); await b.eval(js); await b.shot(file); b.close()
import {spawn} from 'node:child_process';import fs from 'node:fs';import os from 'node:os';import path from 'node:path';
export async function edge(w,h,scale=1){const prof=fs.mkdtempSync(path.join(os.tmpdir(),'phr-edge-'));
 const p=spawn(process.env.PHR_BROWSER||'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe',['--headless=new','--enable-gpu','--ignore-gpu-blocklist','--enable-unsafe-swiftshader','--use-angle='+(process.env.ANGLE||'d3d11'),'--remote-debugging-port=0','--user-data-dir='+prof,'--no-first-run','--hide-scrollbars','--allow-file-access-from-files',`--window-size=${w},${h}`,'about:blank'],{stdio:'ignore'});
 const pf=path.join(prof,'DevToolsActivePort');for(let i=0;i<200&&!(fs.existsSync(pf)&&fs.readFileSync(pf,'utf8').includes('\n'));i++)await new Promise(r=>setTimeout(r,100));
 const port=fs.readFileSync(pf,'utf8').split('\n')[0];let t;for(let i=0;i<50&&!t;i++){t=(await (await fetch(`http://127.0.0.1:${port}/json`)).json()).find(x=>x.type=='page');if(!t)await new Promise(r=>setTimeout(r,100))}
 const ws=new WebSocket(t.webSocketDebuggerUrl);await new Promise(r=>ws.onopen=r);let id=0;const wait=new Map,log=[];
 ws.onmessage=e=>{const m=JSON.parse(e.data);if(m.id){wait.get(m.id)(m);wait.delete(m.id)}else if(m.method=='Runtime.exceptionThrown')log.push(m.params.exceptionDetails.exception?.description||m.params.exceptionDetails.text);else if(m.method=='Runtime.consoleAPICalled')log.push(m.params.args.map(a=>a.value??a.description).join(' '))};
 const send=(method,params={})=>new Promise((r,j)=>{const i=++id;wait.set(i,m=>m.error?j(new Error(method+': '+m.error.message)):r(m.result));ws.send(JSON.stringify({id:i,method,params}))});
 await send('Page.enable');await send('Runtime.enable');await send('Emulation.setDeviceMetricsOverride',{width:w,height:h,deviceScaleFactor:scale,mobile:false});
 const ev=async s=>{const r=await send('Runtime.evaluate',{expression:s,awaitPromise:true,returnByValue:true});if(r.exceptionDetails)throw new Error(r.exceptionDetails.exception?.description||r.exceptionDetails.text);return r.result.value};
 return{log,send,eval:ev,go:async(u,ready='document.title=="ready"')=>{await send('Page.navigate',{url:u});for(let i=0;i<1200;i++){await new Promise(r=>setTimeout(r,100));try{if(await ev(ready))return}catch{}}throw new Error('not ready: '+log.join('\n'))},
  shot:async(f,q)=>{const r=await send('Page.captureScreenshot',q?{format:'jpeg',quality:q}:{format:'png'});fs.writeFileSync(f,Buffer.from(r.data,'base64'))},
  close:async()=>{try{await send('Browser.close')}catch{}p.kill()}}}
