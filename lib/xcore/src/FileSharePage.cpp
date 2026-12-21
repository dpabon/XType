#include "xcore/FileShare.h"

namespace xcore::share {

// Plain on purpose, like the device's own screens: black on white, hairlines,
// square buttons, nothing fetched from anywhere else. What is done to a file is
// a small button with a drawing on it (and its name for a pointer that rests
// there, or a screen reader). Names are put on the page as text, never as HTML.
const char kPage[] = R"PAGE(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>XType</title>
<style>
*{box-sizing:border-box}
[hidden]{display:none!important}
html,body{margin:0;background:#fff;color:#000;font:16px/1.35 -apple-system,system-ui,"Segoe UI",Helvetica,Arial,sans-serif}
main{max-width:800px;margin:0 auto;padding:0 16px 40px}
header{display:flex;align-items:center;gap:8px;border-bottom:2px solid #000;padding:12px 0}
h1{font-size:20px;margin:0 auto 0 0}
button,a.i{font:inherit;color:#000;background:#fff;border:1px solid #000;border-radius:0;padding:6px 12px;cursor:pointer;text-decoration:none}
button.on{background:#000;color:#fff}
button:disabled{color:#777;border-color:#777;cursor:default}
button.i,a.i{padding:0;width:36px;height:36px;display:inline-flex;align-items:center;justify-content:center;flex:none}
svg{width:20px;height:20px;flex:none;fill:none;stroke:currentColor;stroke-width:1.7;stroke-linecap:round;stroke-linejoin:round}
#bar{display:flex;align-items:center;gap:8px;padding:12px 0 6px}
#where{display:flex;flex-wrap:wrap;align-items:center;gap:4px;font-weight:600;margin-right:auto}
#where button{border:0;padding:0 2px;text-decoration:underline;font-weight:600}
#mv{display:flex;flex-wrap:wrap;align-items:center;gap:8px;border:1px solid #000;padding:8px;margin:4px 0 8px}
#mvt{flex:1;min-width:12em}
#hint{margin:0 0 6px;font-size:14px}
#msg{min-height:1.4em;font-size:14px;margin-bottom:6px}
#list{list-style:none;margin:0;padding:0;border-top:1px solid #000}
#list li{display:flex;align-items:center;gap:8px;border-bottom:1px solid #000;padding:6px 0;min-height:48px}
li .n{flex:1;min-width:0;overflow-wrap:anywhere}
li button.n{border:0;padding:0;text-align:left;font-weight:600}
li button.o{font-weight:400;text-decoration:underline}
li .s{font-size:14px;white-space:nowrap}
li.e{font-size:14px}
#eb{display:flex;align-items:center;gap:8px;padding:12px 0 8px}
#en{font-weight:600;margin-right:auto;overflow-wrap:anywhere}
#et{display:flex;flex-wrap:wrap;gap:4px;padding:0 0 8px}
#et .i{font-size:14px}
#doc{border:1px solid #000;padding:8px 16px;min-height:55vh;white-space:pre-wrap;overflow-wrap:anywhere;outline:0;font:18px/1.5 Georgia,"Times New Roman",serif}
#doc p,#doc h1,#doc h2,#doc h3,#doc ul,#doc ol{margin:.4em 0}
#doc h1{font-size:1.6em}#doc h2{font-size:1.35em}#doc h3{font-size:1.15em}
#doc ul,#doc ol{padding-left:1.6em}
#doc blockquote{margin:.4em 0;padding-left:12px;border-left:3px solid #000}
#doc code{font:.88em ui-monospace,Menlo,Consolas,monospace;border:1px dotted #000;padding:0 3px}
#doc hr{border:0;border-top:1px solid #000;margin:1em 0}
#nc{padding:12px 0}
#nc p{margin:0 0 10px}
#nc label{display:block;font-weight:600;margin:10px 0 3px}
#nc input{font:inherit;width:100%;padding:7px 8px;border:1px solid #000;border-radius:0;background:#fff;color:#000}
#nc .row{display:flex;flex-wrap:wrap;gap:8px;margin-top:12px}
#nc .small{font-size:14px}
#nc .note{border-top:1px solid #000;padding-top:8px;margin-top:14px}
footer{margin-top:24px;border-top:1px solid #000;padding-top:8px;font-size:13px}
input[type=file]{display:none}
@media (max-width:520px){header{flex-wrap:wrap}h1{flex-basis:100%}#list li{flex-wrap:wrap}li .n{flex-basis:100%}li .s{margin-right:auto}li .n+.i{margin-left:auto}}
</style>
</head>
<body>
<main>
<header><h1>XType</h1><button id="tn">Notes</button><button id="tc">Books and files</button><button id="tnc">Nextcloud</button></header>
<div id="lv">
<div id="bar">
<div id="where"></div>
<button class="i" id="up" title="Upload files" aria-label="Upload files"><svg viewBox="0 0 20 20"><path d="M10 14V4M6 8l4-4 4 4M4 17h12"/></svg></button>
<button class="i" id="mk" title="New folder" aria-label="New folder"><svg viewBox="0 0 20 20"><path d="M2 5h6l2 2h8v10H2zM10 10v4M8 12h4"/></svg></button>
<input id="pick" type="file" multiple>
</div>
<div id="mv" hidden><span id="mvt"></span><button id="mvgo">Move here</button><button id="mvno">Cancel</button></div>
<p id="hint"></p>
</div>
<div id="ev" hidden>
<div id="eb"><button class="i" id="ex" title="Back to the notes" aria-label="Back to the notes"><svg viewBox="0 0 20 20"><path d="M12 4l-6 6 6 6"/></svg></button><span id="en"></span><button id="es">Save</button></div>
<div id="et"></div>
</div>
<div id="nc" hidden>
<p><strong>Nextcloud Notes</strong> backup. XType uploads to one category in your Nextcloud Notes app, over HTTPS, using an app password.</p>
<label for="nc-url">Server address</label>
<input id="nc-url" type="url" inputmode="url" autocomplete="off" spellcheck="false" placeholder="cloud.example.com">
<label for="nc-user">User name</label>
<input id="nc-user" autocomplete="off" autocapitalize="none" spellcheck="false">
<label for="nc-pass">App password</label>
<input id="nc-pass" type="password" autocomplete="new-password" spellcheck="false">
<p id="nc-pw" class="small" hidden>An app password is saved. Leave this empty to keep it.</p>
<label for="nc-cat">Category</label>
<input id="nc-cat" autocomplete="off" spellcheck="false" value="XType" placeholder="XType">
<div class="row"><button id="nc-save">Save</button><button id="nc-clear" hidden>Forget app password</button></div>
<p id="nc-state" class="small" role="status"></p>
<p class="note small">In Nextcloud, enable the Notes app, then create an app password under Settings &rarr; Security &rarr; Devices &amp; sessions. The app password is kept on this device and is never shown again. Saving this form does not contact Nextcloud or upload anything: uploads happen only when you press <strong>Sync now</strong> (or <strong>Save / Sync</strong> in a note) on the device, and Wi-Fi is turned off again when the sync finishes.</p>
</div>
<div id="msg" role="status"></div>
<ul id="list"></ul>
<div id="doc" contenteditable="true" hidden></div>
<footer>This page comes from the device itself, and is there for as long as its sharing screen is showing.</footer>
</main>
<template id="i-dl"><svg viewBox="0 0 20 20"><path d="M10 3v10M6 9l4 4 4-4M4 17h12"/></svg></template>
<template id="i-rn"><svg viewBox="0 0 20 20"><path d="M3 17l1-4L13.5 3.5l3 3L7 16l-4 1zM11.5 5.5l3 3"/></svg></template>
<template id="i-mv"><svg viewBox="0 0 20 20"><path d="M2 5h6l2 2h8v10H2z"/></svg></template>
<template id="i-rm"><svg viewBox="0 0 20 20"><path d="M3 6h14M8 6V3h4v3M5 6l1 11h8l1-11M8.5 9v5M11.5 9v5"/></svg></template>
<script>
(function(){
var NOTES='/XType/notes',tab='notes',dir=NOTES,busy=false,moving=null,note=null,dirty=false,rev=0,ping=0,doc=document.getElementById('doc');
function $(i){return document.getElementById(i)}
function say(t){$('msg').textContent=t||''}
function size(n){return n<1024?n+' B':n<1048576?Math.round(n/1024)+' KB':(n/1048576).toFixed(1)+' MB'}
function q(p){return encodeURIComponent(p)}
function join(d,n){return d==='/'?'/'+n:d+'/'+n}
function el(t,c,x){var e=document.createElement(t);if(c)e.className=c;if(x!=null)e.textContent=x;return e}
function ib(t,label,fn){
  var b=el(fn?'button':'a','i');b.title=label;b.setAttribute('aria-label',label);
  b.appendChild($(t).content.cloneNode(true));if(fn)b.onclick=fn;return b
}
function post(u){return fetch(u,{method:'POST'}).then(function(r){return r.text().then(function(t){if(!r.ok)throw new Error(t||('Error '+r.status));return t})})}
function row(t){var l=$('list');l.textContent='';l.appendChild(el('li','e',t))}
function show(){
  var isNc=tab==='nextcloud';
  $('tn').className=tab==='notes'?'on':'';
  $('tc').className=tab==='card'?'on':'';
  $('tnc').className=isNc?'on':'';
  $('lv').hidden=isNc;
  $('list').hidden=isNc;
  $('nc').hidden=!isNc;
  $('tn').disabled=!!moving;
  $('tc').disabled=!!moving;
  $('tnc').disabled=!!moving;
  if(isNc){say('');ncLoad();return}
  $('mk').hidden=tab!=='card';
  $('up').hidden=!!moving;
  $('mv').hidden=!moving;
  if(moving){
    $('mvt').textContent='Moving "'+moving.n+'". Open the folder it should go to.';
    $('mvgo').disabled=dir===moving.d||dir===moving.p||dir.indexOf(moving.p+'/')===0
  }
  $('hint').textContent=tab==='notes'
    ?'Your notes, as Rich Text (.rtf) and Markdown (.md) files. Upload .rtf, .md or .txt files to add notes.'
    :'Everything else on the card: the books and folders CrossPoint reads.';
  var w=$('where');w.textContent='';
  if(tab==='notes'){w.appendChild(el('span','','Notes'))}
  else{
    var b=el('button','','Card');b.onclick=function(){go('/')};w.appendChild(b);
    var p='';(dir==='/'?[]:dir.slice(1).split('/')).forEach(function(n){
      p+='/'+n;var here=p;w.appendChild(el('span','','/'));
      var c=el('button','',n);c.onclick=function(){go(here)};w.appendChild(c)})
  }
  row('Loading...');
  var asked=dir;
  fetch('/api/list?dir='+q(dir)).then(function(r){
    if(!r.ok)return r.text().then(function(t){throw new Error(t||'The folder could not be read.')});
    return r.json()
  }).then(function(d){
    if(asked!==dir)return;
    var es=d.entries,l=$('list');
    es.sort(function(a,b){return (b.d-a.d)||a.n.localeCompare(b.n,undefined,{numeric:true,sensitivity:'base'})});
    if(!es.length){row(tab==='notes'?'No notes yet.':'This folder is empty.');return}
    l.textContent='';
    es.forEach(function(e){
      var li=el('li'),p=join(dir,e.n);
      if(e.d){
        var f=el('button','n',e.n+' /');f.onclick=function(){go(p)};
        if(moving&&moving.p===p)f.disabled=true;
        li.appendChild(f)
      }else{
        if(tab==='notes'&&/\.(rtf|md)$/i.test(e.n)){var o=el('button','n o',e.n);o.title='Open';o.onclick=function(){edit(p,e)};li.appendChild(o)}
        else li.appendChild(el('span','n',e.n));
        li.appendChild(el('span','s',size(e.s)))
      }
      if(!moving){
        if(!e.d){var a=ib('i-dl','Download');a.href='/api/get?path='+q(p);a.setAttribute('download',e.n);li.appendChild(a)}
        li.appendChild(ib('i-rn','Rename',function(){ren(p,e)}));
        if(tab==='card')li.appendChild(ib('i-mv','Move to another folder',function(){moving={p:p,n:e.n,d:dir};say('');show()}));
        li.appendChild(ib('i-rm','Delete',function(){del(p,e)}))
      }
      l.appendChild(li)
    })
  }).catch(function(e){if(asked===dir)row(e.message)})
}
function go(d){dir=d;say('');show()}
// --- Nextcloud Notes setup ---------------------------------------------------
// Saving this form only stores the details on the device. It never contacts
// Nextcloud or starts an upload; that happens only from the device's Sync now
// (or Save / Sync in a note).
function ncShow(d){
  d=d||{};
  $('nc-url').value=d.url||'';
  $('nc-user').value=d.user||'';
  $('nc-cat').value=d.category||'XType';
  $('nc-pass').value='';
  var has=!!d.hasPassword;
  $('nc-pass').placeholder=has?'Saved - leave empty to keep':'Enter the app password';
  $('nc-pw').hidden=!has;
  var t='Not set up.';
  if(d.connected){
    t='Connected as '+d.user+'.';
    if(d.lastSync){try{t+=' Last sync: '+new Date(d.lastSync*1000).toLocaleString()+'.'}catch(e){}}
  }else if(has){
    t='The saved details are incomplete. Check them and save again.';
  }
  $('nc-state').textContent=t;
  $('nc-clear').hidden=!has;
}
function ncLoad(){
  $('nc-state').textContent='Loading...';
  fetch('/api/nextcloud').then(function(r){
    return r.json().then(function(d){if(!r.ok)throw new Error(d.error||d.message||('Error '+r.status));return d})
  }).then(ncShow).catch(function(x){$('nc-state').textContent=x.message||'Could not read the Nextcloud settings.'})
}
function ncPost(u,body){
  return fetch(u,{method:'POST',headers:body?{'Content-Type':'application/json'}:{},body:body||undefined}).then(function(r){
    return r.text().then(function(t){
      var d=null;try{d=JSON.parse(t)}catch(e){}
      if(!r.ok)throw new Error((d&&(d.error||d.message))||t||('Error '+r.status));
      return d||{}
    })
  })
}
function ncSave(){
  if(busy)return;
  var body={url:$('nc-url').value.trim(),user:$('nc-user').value.trim(),category:$('nc-cat').value.trim(),password:$('nc-pass').value};
  busy=true;$('nc-save').disabled=true;say('Saving...');
  ncPost('/api/nextcloud',JSON.stringify(body)).then(function(d){
    busy=false;$('nc-save').disabled=false;ncShow(d);
    say("Saved on the device. Nothing was uploaded. Use Sync now (or Save / Sync in a note) on the device when you're ready.");
  }).catch(function(x){busy=false;$('nc-save').disabled=false;say(x.message)})
}
function ncClear(){
  if(busy)return;
  if(!confirm('Forget the Nextcloud app password and sync records on this device? Notes already in Nextcloud stay there.'))return;
  busy=true;$('nc-clear').disabled=true;say('Forgetting...');
  ncPost('/api/nextcloud/forget').then(function(d){
    busy=false;$('nc-clear').disabled=false;ncShow(d);
    say('Nextcloud was forgotten on this device. Notes already in Nextcloud stay there.');
  }).catch(function(x){busy=false;$('nc-clear').disabled=false;say(x.message)})
}
function del(p,e){
  if(busy)return;
  if(!confirm('Delete "'+e.n+'" from the device?'+(e.d?'\n\nA folder can be deleted only when it is empty.':'')))return;
  post('/api/delete?path='+q(p)).then(function(){say('Deleted '+e.n+'.');show()}).catch(function(x){say(x.message)})
}
function ren(p,e){
  if(busy)return;
  var dot=e.n.lastIndexOf('.'),ext=tab==='notes'&&dot>0?e.n.slice(dot):'',cur=ext?e.n.slice(0,dot):e.n;
  var n=prompt('New name for "'+cur+'"',cur);
  if(!n||n===cur)return;
  post('/api/move?from='+q(p)+'&to='+q(join(dir,n+ext))).then(function(){say('Renamed '+cur+'.');show()}).catch(function(x){say(x.message)})
}
function send(files,i,ok,errs){
  if(i>=files.length){
    busy=false;$('up').disabled=false;
    say(ok+' of '+files.length+' uploaded.'+(errs.length?' '+errs.join(' '):''));show();return
  }
  var f=files[i],x=new XMLHttpRequest(),fd=new FormData();
  fd.append('f',f,f.name);
  x.open('POST','/api/upload?dir='+q(dir));
  x.upload.onprogress=function(e){if(e.lengthComputable)say('Uploading '+(i+1)+' of '+files.length+': '+f.name+', '+Math.round(100*e.loaded/e.total)+'%')};
  x.onload=function(){
    if(x.status>=200&&x.status<300)ok++;else errs.push(f.name+': '+(x.responseText||('error '+x.status)));
    send(files,i+1,ok,errs)
  };
  x.onerror=function(){errs.push(f.name+': the connection was lost.');send(files,i+1,ok,errs)};
  x.send(fd)
}
// --- A note, opened to read and to edit --------------------------------------
// The device sends a note as it holds one: text, a line to a paragraph, with
// one-byte codes in it. A paragraph's first byte may say what kind it is (1-3
// headings, 4 bullet, 5 numbered, 6 quote, 7 rule); bytes 16-31 set the style
// from there on (1 bold, 2 italic, 4 underline, 8 code), and every paragraph
// starts plain. load() makes the page's elements from that, and ser() reads
// them back into it, whatever the browser has made of them meanwhile.
function fill(b,line){
  var st=0,run='';
  function flush(){
    if(!run)return;
    var n=document.createTextNode(run);
    [[8,'code'],[4,'u'],[2,'i'],[1,'b']].forEach(function(w){if(st&w[0]){var x=document.createElement(w[1]);x.appendChild(n);n=x}});
    b.appendChild(n);run=''
  }
  for(var i=0;i<line.length;i++){
    var c=line.charCodeAt(i);
    if(c>=16&&c<=31){flush();st=c&15}else if(c>=32||c===9)run+=line.charAt(i)
  }
  flush();
  if(!b.firstChild)b.appendChild(document.createElement('br'))
}
function load(t){
  var list=null,lk=0;
  doc.textContent='';
  t.split('\n').forEach(function(line){
    var k=line.charCodeAt(0);
    if(k>=1&&k<=7)line=line.slice(1);else k=0;
    var b=document.createElement(['p','h1','h2','h3','li','li','blockquote','hr'][k]);
    if(k!==7)fill(b,line);
    if(k===4||k===5){
      if(!list||lk!==k){list=document.createElement(k===4?'ul':'ol');lk=k;doc.appendChild(list)}
      list.appendChild(b)
    }else{list=null;doc.appendChild(b)}
  })
}
var BLK={P:1,DIV:1,LI:1,PRE:1,H1:1,H2:1,H3:1,H4:1,H5:1,H6:1,BLOCKQUOTE:1},HK={H1:1,H2:2,H3:3,H4:3,H5:3,H6:3,BLOCKQUOTE:6};
function ser(root){
  var out=[],cur=null;
  function open(k){cur={k:k,s:'',st:0};out.push(cur)}
  function txt(v,k,st){
    if(!v)return;
    v.split('\n').forEach(function(p,i){
      if(i>0||!cur)open(k);
      p=p.replace(/[\x00-\x08\x0b-\x1f\x7f]/g,'');
      if(p){if(cur.st!==st){cur.s+=String.fromCharCode(16|st);cur.st=st}cur.s+=p}
    })
  }
  function kids(n,k,st){for(var i=0;i<n.childNodes.length;i++)walk(n.childNodes[i],k,st)}
  function walk(n,k,st){
    if(n.nodeType===3){txt(n.nodeValue,k,st);return}
    if(n.nodeType!==1)return;
    var t=n.nodeName,s=n.style||{};
    if(t==='BR'){if(!cur)open(k);cur=null;return}
    if(t==='HR'){open(7);cur=null;return}
    if(t==='UL'||t==='OL'){cur=null;kids(n,t==='UL'?4:5,st);cur=null;return}
    if(/^(normal|[1-5]00)$/.test(s.fontWeight))st&=~1;
    if(t==='B'||t==='STRONG'||/^(bold|[6-9]00)$/.test(s.fontWeight))st|=1;
    if(t==='I'||t==='EM'||s.fontStyle==='italic')st|=2;
    if(t==='U'||/underline/.test(s.textDecoration||s.textDecorationLine||''))st|=4;
    if(t==='CODE'||t==='TT')st|=8;
    if(BLK[t]){
      var k2=HK[t]||(t==='LI'&&k!==4&&k!==5?4:k),m=out.length;
      cur=null;kids(n,k2,st);
      if(out.length===m)open(k2);
      cur=null;return
    }
    kids(n,k,st)
  }
  kids(root,0,0);
  return out.map(function(p){return (p.k?String.fromCharCode(p.k):'')+p.s}).join('\n')
}
function view(){
  var on=!!note;
  $('lv').hidden=on;$('list').hidden=on;$('ev').hidden=!on;doc.hidden=!on;$('nc').hidden=true;
  $('tn').disabled=on||!!moving;$('tc').disabled=on||!!moving;$('tnc').disabled=on||!!moving;
  if(on){$('en').textContent=note.n.replace(/\.(rtf|md)$/i,'');$('es').className=dirty?'on':''}
}
function edit(p,e){
  if(busy)return;
  say('Opening '+e.n+'...');
  fetch('/api/note?path='+q(p)).then(function(r){return r.text().then(function(t){if(!r.ok)throw new Error(t||('Error '+r.status));return t})})
  .then(function(t){note={p:p,n:e.n};load(t);dirty=false;view();say('')}).catch(function(x){say(x.message)})
}
function save(){
  if(!note||busy)return;
  busy=true;say('Saving...');
  var at=rev,fd=new FormData();
  fd.append('f',new Blob([ser(doc)],{type:'text/plain'}),'note.txt');
  fetch('/api/note?path='+q(note.p),{method:'POST',body:fd}).then(function(r){return r.text().then(function(t){if(!r.ok)throw new Error(t||('Error '+r.status))})})
  .then(function(){busy=false;dirty=rev!==at;view();say('Saved to the device.')})
  .catch(function(x){
    busy=false;
    say((x instanceof TypeError?'The device did not answer. Is its sharing screen still showing?':x.message)+' Not saved; your text is still on this page.')
  })
}
function touched(){
  rev++;dirty=true;$('es').className='on';
  // Someone is writing here: say so now and then, so the device does not take sharing for idle.
  var now=Date.now();if(now-ping>60000){ping=now;fetch('/api/ping').catch(function(){})}
}
function inside(tag){
  var n=window.getSelection().anchorNode;n=n&&(n.nodeType===1?n:n.parentNode);
  var e=n&&n.closest(tag);return e&&doc.contains(e)?e:null
}
function ex(c,v){document.execCommand(c,false,v)}
function plain(){
  if(inside('li'))ex(inside('ol')?'insertOrderedList':'insertUnorderedList');
  if(inside('blockquote'))ex('outdent');
  ex('formatBlock','<p>')
}
function code(){
  var c=inside('code'),s=window.getSelection();
  if(c){var p=c.parentNode;while(c.firstChild)p.insertBefore(c.firstChild,c);p.removeChild(c);p.normalize();touched()}
  else if(s.rangeCount&&!s.isCollapsed){
    ex('insertHTML','<code>'+String(s).replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;')+'</code>')
  }
}
[['B','Bold',function(){ex('bold')},'fontWeight','700'],['I','Italic',function(){ex('italic')},'fontStyle','italic'],
 ['U','Underline',function(){ex('underline')},'textDecoration','underline'],['<>','Code',code],
 ['H1','Heading 1',function(){ex('formatBlock','<h1>')}],['H2','Heading 2',function(){ex('formatBlock','<h2>')}],
 ['H3','Heading 3',function(){ex('formatBlock','<h3>')}],['\u00b6','Plain paragraph',plain],
 ['\u2022','Bullet list',function(){ex('insertUnorderedList')}],['1.','Numbered list',function(){ex('insertOrderedList')}],
 ['\u201c','Quote',function(){ex('formatBlock','<blockquote>')}],['\u2014','Rule',function(){ex('insertHorizontalRule')}]
].forEach(function(d){
  var b=el('button','i',d[0]);b.title=d[1];b.setAttribute('aria-label',d[1]);if(d[3])b.style[d[3]]=d[4];
  b.onmousedown=function(e){e.preventDefault()};
  b.onclick=function(){doc.focus();d[2]()};
  $('et').appendChild(b)
});
// Serif or sans-serif, as the device's own Font setting offers: how the note is
// shown on this page, not something the note holds. The button is drawn in the
// face it changes to, and the choice is kept by the browser.
var sans=false,fb=el('button','i','Aa');
try{sans=window.localStorage.getItem('xtype-face')==='sans'}catch(e){}
function face(){
  var t='Show in '+(sans?'serif':'sans-serif');
  doc.style.fontFamily=sans?'-apple-system,system-ui,"Segoe UI",Helvetica,Arial,sans-serif':'';
  fb.style.fontFamily=sans?'Georgia,"Times New Roman",serif':'';
  fb.title=t;fb.setAttribute('aria-label',t)
}
fb.style.marginLeft='auto';
fb.onmousedown=function(e){e.preventDefault()};
fb.onclick=function(){sans=!sans;try{window.localStorage.setItem('xtype-face',sans?'sans':'serif')}catch(e){}face()};
$('et').appendChild(fb);face();
doc.addEventListener('input',touched);
doc.addEventListener('paste',function(e){
  // Text only: what a note can hold is made here, with the buttons above.
  e.preventDefault();ex('insertText',(e.clipboardData||window.clipboardData).getData('text/plain'))
});
doc.addEventListener('keydown',function(e){if((e.ctrlKey||e.metaKey)&&(e.key==='s'||e.key==='S')){e.preventDefault();save()}});
window.addEventListener('beforeunload',function(e){if(dirty){e.preventDefault();e.returnValue=''}});
$('es').onclick=save;
$('ex').onclick=function(){
  if(dirty&&!confirm('Leave "'+$('en').textContent+'" without saving your changes?'))return;
  note=null;dirty=false;view();say('');show()
};
ex('defaultParagraphSeparator','p');
function start(list){
  if(busy||moving||note||!list||!list.length)return;
  busy=true;$('up').disabled=true;
  send(Array.prototype.slice.call(list),0,0,[])
}
$('tn').onclick=function(){tab='notes';go(NOTES)};
$('tc').onclick=function(){tab='card';go('/')};
$('tnc').onclick=function(){tab='nextcloud';moving=null;say('');show()};
$('nc-save').onclick=ncSave;
$('nc-clear').onclick=ncClear;
$('up').onclick=function(){$('pick').click()};
$('pick').onchange=function(){start(this.files);this.value=''};
$('mk').onclick=function(){
  var n=prompt('Name of the new folder');if(!n)return;
  post('/api/mkdir?path='+q(join(dir,n))).then(function(){say('');show()}).catch(function(x){say(x.message)})
};
$('mvgo').onclick=function(){
  var m=moving;
  post('/api/move?from='+q(m.p)+'&to='+q(join(dir,m.n))).then(function(){moving=null;say('Moved '+m.n+'.');show()}).catch(function(x){say(x.message)})
};
$('mvno').onclick=function(){moving=null;say('');show()};
document.addEventListener('dragover',function(e){e.preventDefault()});
document.addEventListener('drop',function(e){e.preventDefault();if(e.dataTransfer)start(e.dataTransfer.files)});
if(location.hash==='#books'){tab='card';dir='/'}
show();
})();
</script>
</body>
</html>
)PAGE";

}  // namespace xcore::share
