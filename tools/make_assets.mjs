// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: makes the Android app's own assets that are not in git (app/src/main/assets is git-ignored: Dolphin's cmake copies Sys/
// there). node tools/make_assets.mjs [--force]; tools/android_build.sh runs it before each build, and it does only what is missing.
//   fonts/, licenses/: copies of design/fonts/ and licenses/.
//   specimen/, skyward/, lab/: the start screen's room pictures (our own art, no game data): design/enemy/scene.html renders each room
//     in headless Edge (or PHR_BROWSER: another Chromium), as design/enemy/plates*.mjs did; the JPEGs go through design/speedtest/
//     Etc.java (ETC2) into <design>/<name>.etc, the pictures one after the other (the app's renderers read them so).
// Needs Node 22+, Edge or Chrome, Java 17 (JAVA_HOME). The pictures take a few minutes; another GPU may round a few pixels otherwise.
import fs from 'node:fs';import path from 'node:path';import {spawnSync} from 'node:child_process';import {fileURLToPath} from 'node:url';
import {edge} from '../design/enemy/cdp.mjs';

const R=path.resolve(path.dirname(fileURLToPath(import.meta.url)),'..');
const ASSETS=R+'/dolphin/Source/Android/app/src/main/assets/', WORK=R+'/dolphin/Source/Android/app/build/phr-rooms/';
const force=process.argv.includes('--force');

// ---- copies
for(const[dir,from,files]of[['fonts','design/fonts',['Oxanium.ttf','Oxanium-OFL.txt']],['licenses','licenses',['GPL-2.0.txt','LLVM-LICENSE.txt','Oxanium-OFL.txt']]]){
 fs.mkdirSync(ASSETS+dir,{recursive:true});
 for(const f of files){const a=`${R}/${from}/${f}`,b=`${ASSETS}${dir}/${f}`;if(force||!fs.existsSync(b)||!fs.readFileSync(a).equals(fs.readFileSync(b)))fs.copyFileSync(a,b)}}

// ---- the rooms. Per design: scene.html's scene, door travel (AM), the crop of the door pictures; per file its pictures in order,
// each [crop or full, door share, ring lit, lamps]. Door pictures: 800 x 800 (crop), room pictures: 1920 x 1080 (full).
const N=90,steps=k=>[...Array(k+1).keys()];
const ROOMS={
 specimen:{sc:2,AM:.92,crop:[834,124,800],q:[.9,.88],files:{
  'door-lit':steps(N).map(k=>['crop',k/N,1]),'door-dark':steps(60).map(k=>['crop',k/N,0]),
  'room-lit':steps(N).filter(k=>k%15==0).map(k=>['full',k/N,1]),'room-dark':steps(60).filter(k=>k%15==0).map(k=>['full',k/N,0])}},
 skyward:{sc:4,AM:.92,crop:[864,144,800],q:[.9,.88],files:{
  'door-lit':steps(N).map(k=>['crop',k/N,1]),'door-dark':[['crop',0,0]],
  'room-lit':steps(N).filter(k=>k%15==0).map(k=>['full',k/N,1]),'room-dark':[['full',0,0]]}},
 lab:{sc:5,AM:.72,crop:[745,115,800],q:[.9,.9],live:true,files:{
  door:steps(N).map(k=>['crop',k/N,1,1]),room:steps(N).filter(k=>k%15==0).map(k=>['full',k/N,1,1]),
  lamps:[['full',0,0,1],['full',0,0,0],['full',1,1,0]]}}};

const sizeOf=p=>(p[0]=='crop'?800*800:1920*1080)/2;   // ETC2 RGB: half a byte per pixel
const done=(d,n,list)=>{const f=`${ASSETS}${d}/${n}.etc`;return fs.existsSync(f)&&fs.statSync(f).size==list.reduce((s,p)=>s+sizeOf(p),0)};
const todo=Object.entries(ROOMS).filter(([d,r])=>force||Object.entries(r.files).some(([n,l])=>!done(d,n,l)));
if(!todo.length){console.log('assets: all there');process.exit(0)}

const java=process.env.JAVA_HOME?path.join(process.env.JAVA_HOME,'bin','java'):'C:/Program Files/Microsoft/jdk-17.0.21.102-hotspot/bin/java';
const t0=Date.now();
for(const[d,r]of todo){
 fs.rmSync(WORK,{recursive:true,force:true});fs.mkdirSync(WORK+'img',{recursive:true});fs.mkdirSync(WORK+'out',{recursive:true});
 const b=await edge(1920,1080);
 try{
  await b.go(`file:///${R}/design/enemy/scene.html#w=1920&h=1080&sc=${r.sc}&hold=1${r.live?'&live=1':''}`);
  const grab=(x,y,w,h,q)=>`(()=>{const c=document.createElement('canvas');c.width=${w};c.height=${h};c.getContext('2d').drawImage(o,${x},${y},${w},${h},0,0,${w},${h});return c.toDataURL('image/jpeg',${q})})()`;
  const names=Object.keys(r.files);
  for(const[i,n]of names.entries()){
   // (Etc.java: <design>_<set>-<number>.jpg -> <design>/<set>.etc; the set by its number here, renamed below)
   for(const[j,[kind,share,lit,lamp]]of r.files[n].entries()){
    await b.eval(`draw(${share*r.AM},${lit},false${lamp===undefined?'':','+lamp});1`);
    const url=await b.eval(kind=='crop'?grab(...r.crop,r.crop[2],r.q[0]):grab(0,0,1920,1080,r.q[1]));
    fs.writeFileSync(`${WORK}img/${d}_s${i}-${String(j).padStart(3,'0')}.jpg`,Buffer.from(url.slice(url.indexOf(',')+1),'base64'))}}
  if(b.log.length)console.log(d,b.log.join('\n'));
  if(await b.eval('document.title')!='ready')throw new Error(d+': WebGL error');   // (scene.html says so in its title)
 }finally{await b.close()}
 fs.mkdirSync(WORK+'out/'+d,{recursive:true});
 const e=spawnSync(java,[R+'/design/speedtest/Etc.java',WORK+'img',WORK+'out'],{stdio:['ignore','inherit','inherit']});
 if(e.status!==0)throw new Error(`${d}: Etc.java failed (${e.error||e.status})`);
 fs.mkdirSync(ASSETS+d,{recursive:true});
 for(const[i,n]of Object.keys(r.files).entries())fs.renameSync(`${WORK}out/${d}/s${i}.etc`,`${ASSETS}${d}/${n}.etc`);   // (whole: a file with the right size is complete)
 for(const[n,l]of Object.entries(r.files))if(!done(d,n,l))throw new Error(`${d}/${n}.etc: wrong size`);
 console.log(`assets: ${d} made, ${((Date.now()-t0)/1000).toFixed(0)} s`)}
fs.rmSync(WORK,{recursive:true,force:true});
process.exit(0)
