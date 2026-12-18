#pragma once
// Страница точки доступа (http://192.168.4.1): логи с карты и обновление прошивки

static const char PORTAL_PAGE[] = R"HTML(<!doctype html>
<html lang="ru"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>E36 Watch</title>
<style>
:root{color-scheme:dark}
body{margin:0;background:#000;color:#fff;font:15px/1.4 system-ui,-apple-system,Segoe UI,Roboto,sans-serif}
main{max-width:760px;margin:0 auto;padding:16px}
h1{font-size:20px;margin:4px 0 12px;color:#ff8a1f;letter-spacing:1px}
h2{font-size:16px;margin:22px 0 8px;color:#ff8a1f}
.card{background:#101216;border-radius:10px;padding:12px 14px;margin-bottom:10px}
.row{display:flex;gap:10px;align-items:center;justify-content:space-between;flex-wrap:wrap}
.dim{color:#7d848f}.ok{color:#19d27a}.bad{color:#e11e28}
table{width:100%;border-collapse:collapse}
td{padding:9px 6px;border-top:1px solid #1c2027;vertical-align:middle}
td.n{word-break:break-all}td.s{white-space:nowrap;text-align:right;color:#7d848f}
a.b,button{display:inline-block;background:#1c69d4;color:#fff;border:0;border-radius:8px;padding:8px 12px;
 font:inherit;text-decoration:none;cursor:pointer;white-space:nowrap}
button.del{background:#2a2e36}button:disabled{opacity:.5}
.evt{color:#ff8a1f}
progress{width:100%;height:14px}
input[type=file]{color:#7d848f;max-width:100%}
</style></head><body><main>
<h1>BMW E36 WATCH</h1>
<div class="card" id="st">Загрузка...</div>

<h2>Логи ЭБУ</h2>
<div class="card"><table id="files"><tr><td class="dim">Загрузка...</td></tr></table></div>
<p class="dim">Файлы .mlg открываются в TunerStudio (Data Logging - Open) и MegaLogViewer.
EVT_ - автоматически сохраненные события: перезагрузка ЭБУ или потеря синхронизации.</p>

<h2>Обновление прошивки</h2>
<div class="card">
<p class="dim">Файл E36_watch.ino.bin (не .merged.bin). Во время обновления не выключайте зажигание.</p>
<div class="row"><input type="file" id="fw" accept=".bin">
<button id="up" onclick="upload()">Обновить</button></div>
<progress id="pr" value="0" max="100" hidden></progress>
<div id="um"></div>
</div>
</main>
<script>
function sz(b){if(b>=1048576)return (b/1048576).toFixed(1)+' МБ';if(b>=1024)return Math.round(b/1024)+' кБ';return b+' Б'}
function esc(s){return s.replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]))}
async function status(){
 try{const r=await fetch('/api/status');const s=await r.json();
  let sd={READY:'<span class="ok">готова</span>',FULL:'<span class="bad">заполнена</span>',
   NO_CARD:'<span class="bad">нет карты</span>',ERROR:'<span class="bad">ошибка</span>',OFF:'выключена'}[s.sd]||s.sd;
  let h='<div class="row"><span>Прошивка v'+esc(s.fw)+'</span><span>Карта: '+sd+
   (s.total?' · свободно '+(s.free/1024).toFixed(1)+' из '+(s.total/1024).toFixed(1)+' ГБ':'')+'</span></div>';
  h+='<div class="row dim"><span>'+(s.rec?'<span class="bad">● Идет запись</span> '+esc(s.file)+' ('+sz(s.bytes)+')':
   (s.evt?'<span class="evt">● Сохраняется событие</span> '+esc(s.file):'Запись выключена'))+'</span>'+
   '<span>С включения: перезагрузок ЭБУ '+s.rst+', потерь синхр. '+s.sync+'</span></div>';
  document.getElementById('st').innerHTML=h;
 }catch(e){document.getElementById('st').textContent='Нет связи с дэшбордом'}
}
async function files(){
 try{const r=await fetch('/api/files');const l=await r.json();
  l.sort((a,b)=>b.t-a.t||(a.n<b.n?1:-1));
  let t=document.getElementById('files');
  if(!l.length){t.innerHTML='<tr><td class="dim">Логов пока нет</td></tr>';return}
  t.innerHTML=l.map(f=>'<tr><td class="n'+(f.n.startsWith('EVT_')?' evt':'')+'">'+esc(f.n)+
   (f.a?' <span class="bad">(пишется)</span>':'')+'</td><td class="s">'+sz(f.s)+'</td>'+
   '<td><a class="b" href="/dl?f='+encodeURIComponent(f.n)+'">Скачать</a></td>'+
   '<td><button class="del" '+(f.a?'disabled':'')+' onclick="del(\''+esc(f.n)+'\')">Удалить</button></td></tr>').join('');
 }catch(e){}
}
async function del(n){
 if(!confirm('Удалить '+n+'?'))return;
 await fetch('/del?f='+encodeURIComponent(n),{method:'POST'});files();status();
}
function upload(){
 const f=document.getElementById('fw').files[0];const m=document.getElementById('um');
 if(!f){m.textContent='Выберите файл .bin';return}
 if(f.name.indexOf('merged')>=0){m.textContent='Нужен E36_watch.ino.bin, а не .merged.bin';return}
 const fd=new FormData();fd.append('firmware',f,f.name);
 const x=new XMLHttpRequest();const p=document.getElementById('pr');p.hidden=false;
 document.getElementById('up').disabled=true;m.textContent='Загрузка...';
 x.upload.onprogress=e=>{if(e.lengthComputable)p.value=e.loaded*100/e.total};
 x.onload=()=>{if(x.status==200){p.value=100;m.innerHTML='<span class="ok">Готово. Дэшборд перезагружается, страница вернется через ~10 с.</span>';
   setTimeout(()=>location.reload(),12000)}else{m.innerHTML='<span class="bad">Ошибка: '+esc(x.responseText)+'</span>';
   document.getElementById('up').disabled=false}};
 x.onerror=()=>{m.innerHTML='<span class="bad">Связь прервалась</span>';document.getElementById('up').disabled=false};
 x.open('POST','/update');x.send(fd);
}
status();files();setInterval(status,3000);setInterval(files,10000);
</script></body></html>)HTML";
