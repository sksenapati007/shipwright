// The embedded Wi-Fi transfer page (plan 2.10): one plain, self-contained HTML document (no external resources, ES5
// script so old phone browsers work). PIN gate, folder list for /books and /ships, upload (multipart POST, one file
// per request), download (plain link), delete (two taps). The PIN rides in the query of every request.
#include <string.h>

#include "sys/transfer_logic.h"

namespace sys {
namespace transfer {

namespace {
const char kPage[] =
    "<!doctype html><html lang=en><head><meta charset=utf-8>"
    "<meta name=viewport content=\"width=device-width,initial-scale=1\">"
    "<title>Shipwright transfer</title><style>"
    "body{font:16px/1.45 -apple-system,system-ui,sans-serif;max-width:40em;margin:0 auto;padding:1em;color:#111;background:#fff}"
    "h1{font-size:1.35em;margin:.2em 0 .6em}"
    "button,input{font:inherit;padding:.45em .8em;border:2px solid #111;border-radius:6px;background:#fff;color:#111}"
    "button{cursor:pointer}button.on{background:#111;color:#fff}"
    "#pin{width:5em;letter-spacing:.3em;text-align:center}"
    "ul{list-style:none;padding:0;margin:.8em 0}"
    "li{display:flex;gap:.6em;align-items:center;padding:.5em 0;border-bottom:1px solid #bbb}"
    "li .n{flex:1;word-break:break-all}li .s{color:#555;font-size:.85em;white-space:nowrap}"
    "li button{padding:.25em .6em}a{color:#111}"
    "#msg{min-height:1.5em;font-weight:600}"
    "progress{width:100%}"
    "</style></head><body>"
    "<h1>Shipwright transfer</h1>"
    "<div id=gate><p>Enter the 4-digit PIN shown on the reader.</p>"
    "<input id=pin inputmode=numeric pattern=\"[0-9]*\" maxlength=4 autocomplete=off> "
    "<button id=go>Unlock</button></div>"
    "<div id=app hidden>"
    "<p><button id=b1 data-d=/books>Books</button> <button id=b2 data-d=/ships>Ships</button> "
    "<span id=path></span></p>"
    "<ul id=list></ul>"
    "<p><input type=file id=file multiple> <button id=up>Upload here</button></p>"
    "<progress id=prog max=1 value=0 hidden></progress>"
    "</div><p id=msg role=status></p>"
    "<script>"
    "var pin='',dir='/books';"
    "function $(i){return document.getElementById(i)}"
    "function say(t){$('msg').textContent=t}"
    "function url(p,a){var s=p+'?pin='+encodeURIComponent(pin);for(var k in a)s+='&'+k+'='+encodeURIComponent(a[k]);return s}"
    "function fail(x){say(x.status==401?'Wrong PIN.':x.status==429?"
    "'Locked after too many wrong PINs. Stop Wi-Fi transfer on the reader and start it again.':"
    "'Error '+x.status+(x.responseText?': '+x.responseText:''))}"
    "function call(m,u,body,ok,prog){var x=new XMLHttpRequest();x.open(m,u);"
    "x.onload=function(){if(x.status==200)ok(x);else fail(x)};"
    "x.onerror=function(){say('Connection lost.')};"
    "if(prog)x.upload.onprogress=prog;x.send(body||null)}"
    "function size(n){return n<1024?n+' B':n<1048576?(n/1024).toFixed(1)+' KB':(n/1048576).toFixed(1)+' MB'}"
    "function btn(t,f){var b=document.createElement('button');b.textContent=t;b.onclick=f;return b}"
    "function row(l,e){var li=document.createElement('li'),n=document.createElement('span');n.className='n';"
    "if(e.d){n.appendChild(btn(e.n+'/',function(){dir=dir+'/'+e.n;show()}));li.appendChild(n)}"
    "else{var a=document.createElement('a');a.textContent=e.n;a.href=url('/api/get',{path:dir+'/'+e.n});"
    "n.appendChild(a);li.appendChild(n);var s=document.createElement('span');s.className='s';"
    "s.textContent=size(e.s);li.appendChild(s);"
    "var d=btn('Delete',function(){if(d.textContent=='Delete'){d.textContent='Sure?';return}"
    "call('POST',url('/api/del',{path:dir+'/'+e.n}),null,function(){say('Deleted '+e.n+'.');show()})});"
    "li.appendChild(d)}l.appendChild(li)}"
    "function show(){call('GET',url('/api/list',{dir:dir}),null,function(x){"
    "var r=JSON.parse(x.responseText),l=$('list');l.innerHTML='';"
    "$('gate').hidden=true;$('app').hidden=false;$('path').textContent=dir;"
    "$('b1').className=dir.indexOf('/books')==0?'on':'';$('b2').className=dir.indexOf('/ships')==0?'on':'';"
    "if(dir.split('/').length>2){var li=document.createElement('li'),sp=document.createElement('span');"
    "sp.className='n';sp.appendChild(btn('..',function(){dir=dir.substring(0,dir.lastIndexOf('/'));show()}));"
    "li.appendChild(sp);l.appendChild(li)}"
    "r.entries.sort(function(a,b){return a.d==b.d?(a.n<b.n?-1:1):(a.d?-1:1)});"
    "for(var i=0;i<r.entries.length;i++)row(l,r.entries[i]);"
    "if(!r.entries.length)say('This folder is empty.');"
    "if(r.more)say('Only the first '+r.entries.length+' items are shown.')})}"
    "$('go').onclick=function(){pin=$('pin').value;say('');show()};"
    "$('pin').onkeydown=function(e){if(e.keyCode==13)$('go').onclick()};"
    "$('b1').onclick=$('b2').onclick=function(){dir=this.getAttribute('data-d');say('');show()};"
    "$('up').onclick=function(){var fs=$('file').files,i=0,p=$('prog');"
    "if(!fs.length){say('Choose files first.');return}"
    "function next(){if(i>=fs.length){p.hidden=true;say('Sent '+fs.length+(fs.length==1?' file.':' files.'));$('file').value='';show();return}"
    "var f=fs[i],fd=new FormData();fd.append('f',f,f.name);say('Sending '+f.name+' ('+(i+1)+' of '+fs.length+')');"
    "p.hidden=false;p.value=0;"
    "call('POST',url('/api/up',{dir:dir}),fd,function(){i++;next()},function(e){if(e.lengthComputable)p.value=e.loaded/e.total})}"
    "next()};"
    "</script></body></html>";
}  // namespace

const char* page_html() { return kPage; }
size_t page_html_size() { return sizeof kPage - 1; }

}  // namespace transfer
}  // namespace sys
