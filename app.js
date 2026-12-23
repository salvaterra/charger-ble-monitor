'use strict';
const SERVICE = '7e110001-6e63-4dcb-9d38-666571120000';
const STATUS = '7e110002-6e63-4dcb-9d38-666571120000';
const $ = (id) => document.getElementById(id);
const states = [
  {title:'Standby',subtitle:'Both red segments are off.',red:'off',amber:'off'},
  {title:'Charging',subtitle:'Stage 1 blinks the large segment. Stage 2 keeps it solid and blinks the small segment.',red:'blink',amber:'off'},
  {title:'Fully charged',subtitle:'Both red segments are solid.',red:'on',amber:'on'},
  {title:'Temperature delay',subtitle:'Charging is paused for pack temperature.',red:'blink',amber:'delay'},
  {title:'Fault',subtitle:'The ESP32 reported a fault.',red:'unknown',amber:'unknown'}
];
let device=null, statusCharacteristic=null, mode='idle', connecting=false;
function led(id,state){$(id).classList.remove('on','blink','amber'); if(state==='on'||state==='blink')$(id).classList.add(state); if(state==='delay')$(id).classList.add('amber','on');}
function setStatus(n){
  const s=states[n] || { title:'Waiting for charger',subtitle:'Connect an ESP32 over Bluetooth Low Energy.',red:'unknown',amber:'unknown' };
  $('state').textContent=s.title;$('state-detail').textContent=s.subtitle;
  $('battery').dataset.state=n==null?'':String(n);
  led('red-led',s.red);led('yellow-led',s.amber);
  $('red-label').textContent=({off:'Off',on:'Solid',blink:'Blinking',unknown:'Unknown'})[s.red];
  $('yellow-label').textContent=({off:'Off',on:'Solid',blink:'Blinking',delay:'Solid yellow',unknown:'Unknown'})[s.amber];
}
function setMode(next){
  mode=next;$('connection').dataset.mode=mode;
  $('connection-label').textContent= mode==='connected'?'Connected':mode==='demo'?'Demo mode':'Disconnected';
  $('source').textContent=mode==='connected'?'Live BLE':mode==='demo'?'Simulated':'Not connected';
  $('connect').textContent=mode==='connected'?'Disconnect':'Connect via Bluetooth';
  $('demo').textContent=mode==='demo'?'Exit demo':'Try demo';
  $('demo-picker').hidden=mode!=='demo';
}
function message(text,error=false){$('message').textContent=text;$('message').classList.toggle('error',error);}
function handleStatus(value){if(!value||value.byteLength<1){message('Empty BLE status received.',true);return;}const code=value.getUint8(0);if(code>=states.length){message('Unknown status code: '+code,true);return;}setStatus(code);message('Received status from '+(device?.name||'ESP32')+'.');}
function onStatus(event){handleStatus(event.target.value);}
function onDisconnect(){if(statusCharacteristic){statusCharacteristic.removeEventListener('characteristicvaluechanged',onStatus);}statusCharacteristic=null;device=null;setMode('idle');setStatus(null);message('Bluetooth disconnected.');}
function disconnect(){if(device){device.removeEventListener('gattserverdisconnected',onDisconnect);if(device.gatt.connected)device.gatt.disconnect();}onDisconnect();}
$('connect').addEventListener('click',async()=>{
  if(connecting)return;
  if(mode==='connected'){disconnect();return;}
  if(!navigator.bluetooth){message('Web Bluetooth is unavailable here. Open this HTTPS page in Bluefy on your iPhone.',true);return;}
  if(mode==='demo'){setMode('idle');setStatus(null);}
  connecting=true;$('connect').disabled=true;$('demo').disabled=true;message('Looking for nearby BLE devices…');
  try{
    device=await navigator.bluetooth.requestDevice({acceptAllDevices:true,optionalServices:[SERVICE]});
    device.addEventListener('gattserverdisconnected',onDisconnect);
    message('Connecting to '+(device.name||'BLE device')+'…');
    const server=await device.gatt.connect();
    const service=await server.getPrimaryService(SERVICE);
    statusCharacteristic=await service.getCharacteristic(STATUS);
    statusCharacteristic.addEventListener('characteristicvaluechanged',onStatus);
    try{await statusCharacteristic.startNotifications();}catch(e){message('Notifications unavailable; attempting initial read.');}
    setMode('connected');handleStatus(await statusCharacteristic.readValue());
  }catch(e){
    const name=device?.name||'device';disconnect();
    const m=e?.name==='NotFoundError'?'No device selected.': 'Could not read charger status from '+name+': '+(e?.message||String(e));
    message(m,true);
  }finally{connecting=false;$('connect').disabled=false;$('demo').disabled=false;}
});
$('demo').addEventListener('click',()=>{
  if(mode==='connected')disconnect();
  if(mode==='demo'){setMode('idle');setStatus(null);message('');return;}
  setMode('demo');setStatus(Number($('demo-state').value));message('Demo only. No hardware connected.');
});
$('demo-state').addEventListener('change',()=>setStatus(Number($('demo-state').value)));
setMode('idle');setStatus(null);
if(!navigator.bluetooth)message('Open in Bluefy to use Bluetooth, or try the demo.');
if('serviceWorker' in navigator && window.isSecureContext){navigator.serviceWorker.register('./sw.js').catch(()=>{});}
