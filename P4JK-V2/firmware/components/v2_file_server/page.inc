R"TFHTML(<!doctype html>
<html lang="zh-CN"><meta charset="UTF-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>TF 卡 · 无线文件管理</title>
<style>
*{box-sizing:border-box}body{margin:0;color:#e8f2ff;background:radial-gradient(ellipse at 5% 0%,#13335a,transparent 48%),#070f20;min-height:100vh;font:15px/1.6 system-ui,"Microsoft YaHei",sans-serif}
main{max-width:1040px;margin:auto;padding:5vh 24px}header,nav,.row,.tools{display:flex;align-items:center;gap:12px;flex-wrap:wrap}
h1{font-size:26px;margin:0;letter-spacing:1px}header svg{color:#52ddff}header small{margin-left:auto;color:#6fe4bd;background:#113333;padding:3px 13px;border-radius:18px}
p,small,.size{color:#9ab0cb}p{margin:5px 0 22px}button,a{cursor:pointer;font:inherit;border:1px solid #344d70;background:#192d4b;border-radius:9px;color:#e6f3ff;padding:7px 16px;text-decoration:none}
button:hover,a:hover{color:white;border-color:#50cffb}button:disabled{opacity:.5;cursor:default}
.primary{background:#52dfff;color:#052039;font-weight:650;border-color:transparent}.primary:hover{color:#052039;background:#8deaff}
#drop{display:flex;gap:18px;align-items:center;justify-content:center;text-align:center;background:#123152aa;padding:26px;border:1px dashed #468ab6;border-radius:17px;margin-bottom:16px;flex-wrap:wrap}
#drop.over{background:#145678}#drop svg{color:#5fdbff}#status{color:#89dafb;overflow-wrap:anywhere;flex:1}
progress{width:100%;height:7px;accent-color:#49dcfe}section{margin-top:22px;border:1px solid #2b4365;background:#101e35;border-radius:16px;overflow:hidden}
nav{padding:17px;background:#182a45}#path{overflow-wrap:anywhere;flex:1;color:#80e3ff;font-weight:550}
.row{padding:15px 20px;border-top:1px solid #243955}.name{color:#e5effe;flex:1;min-width:120px;text-align:left;overflow-wrap:anywhere;white-space:pre-wrap}
.row button,.row a{padding:3px 7px;background:none;border-color:transparent;color:#71ddff}.row button:hover,.row a:hover{background:#223c5e}.row .danger{color:#ff9d9f}
.size{min-width:95px;text-align:right;font-variant-numeric:tabular-nums}.tools{gap:4px}.empty{text-align:center;padding:56px 20px;color:#9eb5d1}footer{margin-top:12px;color:#91a9c5;font-size:13px}
@media(max-width:600px){main{padding:25px 12px}.row{padding:12px}.tools{width:100%;justify-content:flex-end}#drop{padding:16px}nav{gap:6px}button{padding:6px 10px}}
</style>
<main>
<header><svg width="32" height="36" viewBox="0 0 32 36" fill="none" stroke="currentColor" stroke-width="2.5"><path d="M5 13 14 3H27V33H5Z"/><path d="M15 7v7m5-7v7m5-7v7M10 24h12"/></svg><h1>TF 卡文件管理</h1><small>●  局域网直连</small></header>
<p>同网段免密码访问。传输完成后，请在设备上关闭文件服务。</p>
<div id="drop"><svg width="36" height="36" viewBox="0 0 36 36" stroke="currentColor" stroke-width="2.6" fill="none" stroke-linecap="round"><path d="M18 24V5m-8 8 8-8 8 8M5 23v7h26v-7"/></svg>
<div><strong>拖放文件到这里</strong><br><small>支持多选，依次上传至当前目录</small></div>
<button class="primary" id="pick">选择文件</button><input id="input" type="file" multiple hidden></div>
<div class="tools"><span id="status" role="status"></span><button hidden id="cancel">取消上传</button></div><progress hidden max="100"></progress>
<section><nav><button id="up">上一级</button><span id="path"></span><button id="mkdir">新建目录</button><button id="reload">刷新</button></nav><div id="rows"></div></section>
<footer>文件仅在浏览器和设备之间传输 · 仅可删除文件或空目录</footer></main>
<script>
const $=id=>document.getElementById(id), bar=document.querySelector('progress');
let dir='',busy=false,current=null,aborted=false;
const enc=encodeURIComponent, join=n=>dir?dir+'/'+n:n, url=(a,p)=>'/tf/'+a+'?'+enc(p);
function say(s,bad=false){$('status').textContent=s;$('status').style.color=bad?'#ffa4a4':'#89dafb'}
function node(tag,txt,cls=''){const n=document.createElement(tag);n.textContent=txt;n.className=cls;return n}
async function run(fn){
 if(busy)return;busy=true;
 try{await fn()}catch(e){say(e.message||'连接中断，请确认设备上的文件服务已开启',true)}
 finally{busy=false;bar.hidden=true;$('cancel').hidden=true;current=null}
}
async function api(a,p,target){
 const r=await fetch(url(a,p)+(target===undefined?'':'&'+enc(target)),{method:a==='list'||a==='exists'?'GET':'POST',headers:{'X-TF-Request':'1'},cache:'no-store'});
 const t=await r.text();if(!r.ok)throw Error(t||'操作失败');return t
}
const size=n=>n>=1048576?(n/1048576).toFixed(2)+' MiB':n>=1024?(n/1024).toFixed(1)+' KiB':n+' B';
function nameInput(msg,old=''){
 const n=prompt(msg,old);if(n===null)return;
 if(!n.trim()||n.includes('/')||n.includes('\\')||n==='.'||n==='..')throw Error('名称无效');return n
}
function button(txt,fn,cls){const b=node('button',txt,cls);b.onclick=()=>run(fn);return b}
async function show(p=dir,note=''){
 const t=await api('list',p);if(!t.endsWith('.\n'))throw Error('目录读取中断，请重试');
 const list=t.slice(0,-2).split('\n').filter(Boolean),frag=document.createDocumentFragment();let skipped=0;
 dir=p;$('path').textContent='/'+p;$('up').disabled=!p;
 for(const line of list.sort()){
  if(line==='!'){skipped++;continue}
  const [k,bytes,n]=line.split('\t'),path=join(n),folder=k==='d',row=node('div','','row'),actions=node('div','','tools');
  row.append(folder?button('▸  '+n,()=>show(path),'name'):node('span',n,'name'),node('span',folder?'目录':size(+bytes),'size'));
  if(!folder){const a=node('a','下载');a.download=n;a.href=url('get',path);actions.append(a)}
  actions.append(button('重命名',async()=>{const v=nameInput('输入新名称',n);if(v&&v!==n){await api('rename',path,join(v));await show(dir,'已重命名')}}),
   button('删除',async()=>{if(confirm('永久删除 “'+n+'”？此操作无法撤销。')){await api('delete',path);await show(dir,'已删除')}} ,'danger'));
  row.append(actions);frag.append(row)
 }
 if(!list.length)frag.append(node('div','目录为空 · 可将文件拖入上方区域','empty'));
 $('rows').replaceChildren(frag);say((note?note+' · ':'')+(list.length-skipped)+' 项'+(skipped?' · '+skipped+' 个名称不受支持':''),!!skipped)
}
function put(f,replace,index){
 return new Promise((resolve,reject)=>{
  const x=current=new XMLHttpRequest(),begin=performance.now();
  x.open('POST',url(replace?'replace':'upload',join(f.name)));x.setRequestHeader('X-TF-Request','1');
  x.upload.onprogress=e=>{bar.value=f.size?100*e.loaded/f.size:100;say(index+' '+f.name+' · '+Math.round(bar.value)+'% · '+size(Math.round(e.loaded*1000/Math.max(1,performance.now()-begin)))+'/s')};
  x.onload=()=>x.status===200||x.status===409&&!replace?resolve(x.status):reject(Error(x.responseText||'上传失败'));
  x.onerror=()=>reject(Error('传输中断，请刷新目录检查结果'));x.onabort=()=>reject(Error('已取消上传'));x.send(f)
 })
}
function upload(files){return run(async()=>{
 if(!files.length)return;aborted=false;bar.hidden=false;$('cancel').hidden=false;let count=0;
 for(const [i,f] of files.entries()){
  if(aborted)break;if(f.size>4294967295)throw Error('单文件不能超过 4 GiB − 1 B');
  const idx=(i+1)+'/'+files.length;bar.value=0;say(idx+' '+f.name);
  const replace=(await api('exists',join(f.name)))==='exists';
  if(replace&&!confirm('“'+f.name+'” 已存在，确认覆盖？'))continue;
  if(aborted)break;
  if(await put(f,replace,idx)===409)throw Error('目录已改变，请刷新后重试');
  count++
 }
 await show(dir,'已保存 '+count+' 个文件，跳过 '+(files.length-count)+' 个')
})}
$('input').onchange=e=>{upload([...e.target.files]);e.target.value=''};
$('pick').onclick=()=>{if(!busy)$('input').click()};$('cancel').onclick=()=>{aborted=true;current?.abort()};
$('drop').ondragover=e=>{e.preventDefault();$('drop').classList.add('over')};
$('drop').ondragleave=()=>$('drop').classList.remove('over');
$('drop').ondrop=e=>{e.preventDefault();$('drop').classList.remove('over');upload([...e.dataTransfer.files])};
$('reload').onclick=()=>run(()=>show());$('up').onclick=()=>run(()=>show(dir.split('/').slice(0,-1).join('/')));
$('mkdir').onclick=()=>run(async()=>{const n=nameInput('新目录名称');if(n){await api('mkdir',join(n));await show(dir,'已创建目录')}});
run(()=>show())
</script></html>)TFHTML"
