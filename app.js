'use strict';
// Bump on every site release. Shown at the bottom and used to name the offline cache.
const VERSION = '7';
const SERVICE = '7e110001-6e63-4dcb-9d38-666571120000';
const STATUS = '7e110002-6e63-4dcb-9d38-666571120000';
const LEDS = '7e110003-6e63-4dcb-9d38-666571120000';
const DEVICE_NAME = 'DCB118';
const $ = (id) => document.getElementById(id);
const states = [
  {title:'Standby',subtitle:'Both red segments are off.',red:'off',amber:'off'},
  {title:'Charging',subtitle:'Stage 1 blinks the large segment. Stage 2 keeps it solid and blinks the small segment.',red:'blink',amber:'off'},
  {title:'Fully charged',subtitle:'Both red segments are solid.',red:'on',amber:'on'},
  {title:'Temperature delay',subtitle:'Charging is paused for pack temperature. The yellow indicator is on.',red:'blink',amber:'off'},
  {title:'Fault',subtitle:'The ESP32 reported a fault.',red:'unknown',amber:'unknown'}
];
let device=null, statusCharacteristic=null, ledCharacteristic=null, statusCode=null, livePattern=null, knownDevice=null, askAgain=false, attempt=0, mode='idle', connecting=false;
function led(id,state){$(id).classList.remove('on','blink'); if(state==='on'||state==='blink')$(id).classList.add(state);}
function chargingDetail(p){
  if(p.large==='on'&&p.small==='blink')return 'Stage 2: large segment solid, small segment blinking.';
  if(p.large==='blink'&&p.small==='off')return 'Stage 1: large segment blinking, small segment off.';
  return 'Charging in progress.';
}
// pattern is the live {large, small} LED state. Without it, show the typical one.
function setStatus(n,pattern=null){
  const base=states[n];
  const s=base ? {...base} : { title:'Waiting for charger',subtitle:'Connect an ESP32 over Bluetooth Low Energy.',red:'unknown',amber:'unknown' };
  if(base&&pattern){s.red=pattern.large;s.amber=pattern.small;if(n===1)s.subtitle=chargingDetail(pattern);}
  $('state').textContent=s.title;$('state-detail').textContent=s.subtitle;
  $('battery').dataset.state=n==null?'':String(n);
  led('red-led',s.red);led('yellow-led',s.amber);
  $('red-label').textContent=({off:'Off',on:'Solid',blink:'Blinking',unknown:'Unknown'})[s.red];
  $('yellow-label').textContent=({off:'Off',on:'Solid',blink:'Blinking',unknown:'Unknown'})[s.amber];
}
function setMode(next){
  mode=next;$('connection').dataset.mode=mode;
  $('connection-label').textContent= mode==='connected'?'Connected':mode==='connecting'?'Connecting…':'Disconnected';
  $('source').textContent=mode==='connected'?'Live BLE':mode==='connecting'?'Connecting…':'Not connected';
  $('connect').textContent=mode==='connected'?'Disconnect':mode==='connecting'?'Connecting… (tap to cancel)':'Connect via Bluetooth';
}
function message(text,error=false){$('message').textContent=text;$('message').classList.toggle('error',error);}
function handleStatus(value){if(!value||value.byteLength<1){message('Empty BLE status received.',true);return;}const code=value.getUint8(0);if(code>=states.length){message('Unknown status code: '+code,true);return;}statusCode=code;setStatus(code,livePattern);message('Received status from '+(device?.name||'ESP32')+'.');}
function onStatus(event){handleStatus(event.target.value);}
function handleLeds(value){
  const m=/large=(on|off|blink) small=(on|off|blink)/.exec(value?new TextDecoder().decode(value):'');
  if(!m||(livePattern&&livePattern.large===m[1]&&livePattern.small===m[2]))return;
  livePattern={large:m[1],small:m[2]};
  if(statusCode!==null)setStatus(statusCode,livePattern);
}
function onLeds(event){handleLeds(event.target.value);}
function onDisconnect(){if(statusCharacteristic){statusCharacteristic.removeEventListener('characteristicvaluechanged',onStatus);}if(ledCharacteristic)ledCharacteristic.removeEventListener('characteristicvaluechanged',onLeds);statusCharacteristic=null;ledCharacteristic=null;statusCode=null;livePattern=null;device=null;setMode('idle');setStatus(null);message('Bluetooth disconnected.');}
function disconnect(){if(device){device.removeEventListener('gattserverdisconnected',onDisconnect);try{device.gatt.disconnect();}catch(e){/* Already closed. */}}onDisconnect();}
function withTimeout(promise,ms){
  let timer;
  return Promise.race([promise,new Promise((_,reject)=>{timer=setTimeout(()=>reject(new Error('Connection timed out')),ms);})]).finally(()=>clearTimeout(timer));
}
// Look up an already approved charger in the background. Some browsers never
// answer getDevices(), so nothing may wait for it.
function rememberCharger(){
  try{
    navigator.bluetooth?.getDevices?.().then((all)=>{
      if(!knownDevice&&!askAgain)knownDevice=all.find((d)=>d.name===DEVICE_NAME)||null;
    }).catch(()=>{});
  }catch(e){/* Not supported; the browser asks instead. */}
}
// Browsers require their own prompt the first time, and it must open directly
// from the tap. Limit it to the charger instead of every nearby device.
function findCharger(){
  if(knownDevice)return Promise.resolve(knownDevice);
  return navigator.bluetooth.requestDevice({filters:[{services:[SERVICE]},{name:DEVICE_NAME}],optionalServices:[SERVICE]});
}
function cancelConnect(){
  attempt++;connecting=false;knownDevice=null;askAgain=true;
  disconnect();message('Connection cancelled.');
}
$('connect').addEventListener('click',async()=>{
  if(connecting){cancelConnect();return;}
  if(mode==='connected'){disconnect();return;}
  if(!navigator.bluetooth){message('Web Bluetooth is unavailable here. Open this HTTPS page in Bluefy on your iPhone.',true);return;}
  const mine=++attempt;
  const check=()=>{if(mine!==attempt)throw new Error('cancelled');};
  connecting=true;setMode('connecting');message('Looking for the charger…');
  try{
    const found=await findCharger();
    check();device=found;message('Connecting to '+DEVICE_NAME+'…');
    device.addEventListener('gattserverdisconnected',onDisconnect);
    const server=await withTimeout(found.gatt.connect(),15000);
    // Release a late connection, or the charger stays hidden from other tries.
    if(mine!==attempt){found.gatt.disconnect();return;}
    const service=await withTimeout(server.getPrimaryService(SERVICE),10000);
    const status=await withTimeout(service.getCharacteristic(STATUS),10000);
    check();statusCharacteristic=status;
    statusCharacteristic.addEventListener('characteristicvaluechanged',onStatus);
    try{await withTimeout(status.startNotifications(),10000);}catch(e){check();message('Notifications unavailable; attempting initial read.');}
    try{
      const leds=await withTimeout(service.getCharacteristic(LEDS),10000);
      check();ledCharacteristic=leds;
      ledCharacteristic.addEventListener('characteristicvaluechanged',onLeds);
      await withTimeout(leds.startNotifications(),10000);
    }catch(e){/* Older firmware has no LED characteristic; status still works. */}
    check();
    const first=await withTimeout(status.readValue(),10000);
    check();
    knownDevice=found;askAgain=false;
    setMode('connected');handleStatus(first);
  }catch(e){
    if(mine!==attempt)return;
    // A remembered charger may be stale, so ask the browser again next time.
    knownDevice=null;askAgain=true;
    disconnect();
    message(e?.name==='NotFoundError'?'Charger not connected. Make sure it is powered and nearby, then try again.':'Could not connect to the charger: '+(e?.message||String(e)),true);
  }finally{if(mine===attempt)connecting=false;}
});
// GitHub Pages lets browsers reuse files for 10 minutes. Ask the server for the
// current version, refresh the saved files if it differs, and reload once.
async function updateSite(){
  if(mode!=='idle'||connecting)return;
  try{
    const code=await (await fetch('./app.js',{cache:'no-store'})).text();
    const latest=/^const VERSION = '(\d+)';/m.exec(code)?.[1];
    if(!latest||Number(latest)<=Number(VERSION)||sessionStorage.getItem('updated-to')===latest)return;
    await Promise.all([location.href,'./','./index.html','./app.js','./style.css'].map((url)=>fetch(url,{cache:'reload'})));
    if(mode!=='idle'||connecting)return;
    sessionStorage.setItem('updated-to',latest);
    location.reload();
  }catch(e){/* Offline; keep the current version. */}
}
document.addEventListener('visibilitychange',()=>{if(!document.hidden)updateSite();});
$('version').textContent='Version '+VERSION;
setMode('idle');setStatus(null);rememberCharger();
if(!navigator.bluetooth)message('Open in Bluefy to use Bluetooth.');
if('serviceWorker' in navigator && window.isSecureContext){navigator.serviceWorker.register('./sw.js?v='+VERSION).catch(()=>{});}
updateSite();
