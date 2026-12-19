(()=>{'use strict';const $=id=>document.getElementById(id);let kind='bus',rows=[],after=0,meta={},busy=false,paused=false;const endpoints={bus:'/api/bus/log',serial:'/api/debug/serial'};
function receiverSummary(){
    const receiver=meta.receiver;
    if(!receiver)return '';
    let state;
    if(!receiver.taskCreated)state='Bus-Aufgabe konnte nicht gestartet werden.';
    else if(receiver.taskBusy&&receiver.taskStartedAgeMs>1000)state='Bus-Aufgabe blockiert.';
    else if(!receiver.bytes)state='Keine RS485-Bytes seit Start.';
    else if(receiver.lastByteAgeMs>3000)state='RS485-Empfang unterbrochen.';
    else state='RS485-Empfang aktiv.';
    return ' '+state+' RX: '+receiver.bytes+' · CRC: '+receiver.crcErrors+
        ' · Kurz: '+receiver.shortFrames+' · Überlänge: '+receiver.oversizedFrames+
        ' · Fremdadresse: '+receiver.foreignFrames+'.';
}
function render(){const serial=kind==='serial';$('bus-log-table').hidden=serial;$('serial-log-output').hidden=!serial;
if(serial){$('serial-log-output').textContent=rows.map(r=>'['+(r.ms/1000).toFixed(3)+' s] '+r.text+(r.truncated?' …':'')).join('\n')+(meta.pending?'\n'+meta.pending:'');}
else{const body=$('bus-log-rows');body.replaceChildren();for(const row of rows.slice(-250)){const tr=document.createElement('tr');const states=['open','opening','closed','closing','open h','opening v','venting','opening h','stopped'];const values=[(row.ms/1000).toFixed(3),row.event,row.register,row.previousRaw+' → '+row.raw,row.position+' %',row.target+' %',states[row.state]??row.state,'fc='+row.function+' flags='+row.flags+' extra='+row.extra];for(const value of values){const td=document.createElement('td');td.textContent=value;tr.append(td)}body.append(tr)}}
$('diagnostics-status').textContent=(serial?(meta.enabled?'Serielle Diagnose aktiviert.':'Serielle Diagnose deaktiviert. Unter WLAN, MQTT & Gerät aktivieren und speichern.'): 'Busprotokoll aktiv.')+' '+rows.length+' Einträge. RAM-Puffer: '+(meta.capacity||0)+'. Überschrieben: '+(meta.overwritten||0)+'.'+(serial?'':receiverSummary());}
async function refresh(){if(busy||paused||!$('diagnostics-dialog').open)return;busy=true;try{for(let page=0;page<20;++page){const controller=new AbortController(),timer=setTimeout(()=>controller.abort(),4000);let response;try{response=await fetch(endpoints[kind]+'?after='+after,{cache:'no-store',signal:controller.signal})}finally{clearTimeout(timer)}if(!response.ok)throw Error('HTTP '+response.status);const result=await response.json();if(!Array.isArray(result.entries))throw Error('Firmware 2.0.2 erforderlich.');if((result.nextSequence||0)<after){after=0;rows=[];continue}meta=result;const fresh=result.entries.filter(r=>r.sequence>after);rows=rows.concat(fresh).slice(-1000);if(fresh.length)after=fresh.at(-1).sequence;render();if(!fresh.length||after>=result.nextSequence)break}}catch(e){$('diagnostics-status').textContent='Protokoll nicht erreichbar: '+e.message}finally{busy=false}}
function open(type){kind=type;rows=[];after=0;meta={};paused=false;$('diagnostics-pause').textContent='Pause';$('diagnostics-title').textContent=type==='serial'?'Serielle Diagnose':'Busprotokoll';if(!$('diagnostics-dialog').open)$('diagnostics-dialog').showModal();render();refresh()}
function route(){if(location.hash==='#buslog')open('bus');if(location.hash==='#serial')open('serial')}
$('close-diagnostics').onclick=()=>$('diagnostics-dialog').close();$('diagnostics-dialog').addEventListener('close',()=>{if(['#buslog','#serial'].includes(location.hash))history.replaceState(null,'',location.pathname)});$('diagnostics-refresh').onclick=refresh;$('diagnostics-pause').onclick=()=>{paused=!paused;$('diagnostics-pause').textContent=paused?'Fortsetzen':'Pause';if(!paused)refresh()};$('diagnostics-download').onclick=()=>{const payload=JSON.stringify({exportedAt:new Date().toISOString(),kind,...meta,entries:rows},null,2);const url=URL.createObjectURL(new Blob([payload],{type:'application/json'}));const a=document.createElement('a');a.href=url;a.download='hcp-'+kind+'-'+new Date().toISOString().replace(/[:.]/g,'-')+'.json';a.click();setTimeout(()=>URL.revokeObjectURL(url),1000)};
window.addEventListener('hashchange',route);document.addEventListener('click',e=>{const a=e.target.closest('a');if(a&&['#buslog','#serial'].includes(a.getAttribute('href'))&&a.hash===location.hash)setTimeout(route,0)});setInterval(refresh,1000);route();
})();
