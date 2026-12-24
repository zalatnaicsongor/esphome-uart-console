"use strict";
const $=id=>document.getElementById(id);
let session="", serial=0, decoder=new TextDecoder(), sending=false;
const sleep=ms=>new Promise(r=>setTimeout(r,ms));
async function rpc(path,body,token=session) {
  const headers={"X-UART-Console":"1"};
  if(token) headers["X-UART-Session"]=token;
  const r=await fetch(path,{method:"POST",headers,body,cache:"no-store",credentials:"omit",signal:AbortSignal.timeout(6000)});
  if(!r.ok) throw Error(await r.text()||r.statusText);
  return r;
}
function status(s){$("state").textContent=s;}
function ui(active){for(const id of ["input","send","close","interrupt"]) $(id).disabled=!active; $("connect").disabled=active;}
function stop(s){session="";serial++;ui(false);status(s);}
async function poll(my,token) {
  while(serial===my&&session===token) {
    try {
      const bytes=new Uint8Array(await (await rpc("/rx",undefined,token)).arrayBuffer());
      if(serial!==my)return;
      if(bytes.length) {
        const pre=$("output"), atEnd=pre.scrollTop+pre.clientHeight>=pre.scrollHeight-4;
        pre.textContent=(pre.textContent+decoder.decode(bytes,{stream:true})).slice(-65536);
        if(atEnd)pre.scrollTop=pre.scrollHeight;
      } else await sleep(45);
    } catch(e) {if(serial===my)stop(e.message);return;}
  }
}
$("connect").onclick=async()=>{
  $("connect").disabled=true;
  try {const token=(await (await rpc("/open")).text()).trim(); if(!/^[a-f0-9]{32}$/.test(token))throw Error("Invalid session.");
    session=token;decoder=new TextDecoder();ui(true);status("Connected");$("input").focus();poll(++serial,token);
  } catch(e){stop(e.message);}
};
$("close").onclick=async()=>{const t=session;stop("Disconnecting");try{await rpc("/close",undefined,t);}catch{} if(!session)status("Disconnected");};
async function send(bytes) {
  if(!session||sending)return false;
  if(bytes.length>2048){status("Line exceeds 2048 bytes.");return false;}
  sending=true;const my=serial;
  try {await rpc("/tx",bytes);return true;}catch(e){if(serial===my)stop(e.message);return false;}finally{sending=false;}
}
$("line").onsubmit=async e=>{e.preventDefault();const inp=$("input"),original=inp.value;
 const term=({CR:"\r",LF:"\n",CRLF:"\r\n",None:""})[$("ending").value];
 if(await send(new TextEncoder().encode(original+term))&&inp.value===original)inp.value="";
};
$("interrupt").onclick=()=>send(Uint8Array.of(3));
$("clear").onclick=()=>{$("output").textContent="";};

async function refreshRate(){try {const s=await(await fetch("/status",{cache:"no-store"})).json();$("baud").textContent=(s.scanning?"Searching: ":"UART: ")+s.baud+" baud";}catch{}}
refreshRate();setInterval(refreshRate,2500);
