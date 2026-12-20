// SPDX-License-Identifier: Apache-2.0
// 照片只在本机解码，预览与写入用同一份灰度像素。/ Preview exactly the pixels written to the reader.
(()=>{
  'use strict';
  const $=id=>document.getElementById(id);
  const dialog=$('wall'),canvas=$('wallPicture'),usb=window.glintUsb;
  if(!usb)return;
  const ctx=canvas.getContext('2d',{willReadFrequently:true,alpha:false});
  const {width:W,height:H}=canvas;
  const canPair=window.isSecureContext&&typeof navigator.serial?.requestPort==='function';
  const sample=document.querySelector('.prints img');
  const formats=$('wallFileName').textContent;
  const initial=canPair?'需要存储卡和微光 v0.4.0 或更高版本。选好图片后，用数据线配对。':'可在这里预览。写入时请在电脑上用谷歌浏览器或微软浏览器打开本页。';
  const pointers=new Map();
  let items=[],current=null,bitmap=null,reader=null,busy=false,reading=false;
  const full=()=>reader?.wallpaperNext===0;
  function status(message,error=false,pct=null){
    $('wallStatus').textContent=message;
    $('wallStatus').toggleAttribute('data-error',error);
    $('wallProgress').hidden=pct===null;
    if(pct!==null)$('wallProgress').value=pct;
  }
  function sync(){
    const count=items.filter(item=>!item.done).length;
    dialog.querySelectorAll('button,input').forEach(el=>el.disabled=busy);
    $('wallClose').disabled=busy&&!reading;
    $('wallClose').textContent=reading?'取消选图':'关闭';
    $('wallPair').hidden=!!reader||!canPair;
    $('wallSend').hidden=!reader;
    $('wallSend').disabled=busy||!count||full();
    $('wallSend').textContent=count&&items.length>1?'写入 '+count+' 张':'写入小纸';
    $('crop').hidden=!current;
    $('wallBatch').hidden=items.length<2;
    for(const [i,item] of items.entries()){
      item.button.setAttribute('aria-pressed',String(item===current));
      item.label.textContent='第 '+(i+1)+' 张';
      item.note.textContent=item.done?'已核对':item.error?'未核对':
        !reader?'待配对':'待添加';
    }
  }
  function ready(){
    if(!reader){status(initial);return}
    if(full()){status('小纸已连接。壁纸编号已用完，请检查存储卡中编号最大的壁纸。',true);return}
    const action=current?'确认画面后即可添加，原图会保留。':'请先选择图片。';
    status('小纸已连接。已有 '+reader.wallpaperCount+' 张自定义壁纸。'+action);
  }
  function edited(item){
    item.done=false;item.error=false;item.savedId=null;item.attempt=null;
  }
  function drawSample(){
    ctx.fillStyle='white';ctx.fillRect(0,0,W,H);
    if(sample.naturalWidth)ctx.drawImage(sample,0,0,W,H);
  }
  function paint(item,source,target){
    const {fit,zoom}=item;
    const scale=(fit?Math.min:Math.max)(W/source.width,H/source.height)*zoom/100;
    const w=Math.max(1,Math.round(source.width*scale)),h=Math.max(1,Math.round(source.height*scale));
    const dx=Math.abs(w-W)/2,dy=Math.abs(h-H)/2;
    item.x=Math.max(-dx,Math.min(dx,item.x));
    item.y=Math.max(-dy,Math.min(dy,item.y));
    const {width,height}=target.canvas;
    target.setTransform(width/W,0,0,height/H,0,0);
    target.fillStyle='white';target.fillRect(0,0,W,H);
    target.drawImage(source,Math.round((W-w)/2+item.x),Math.round((H-h)/2+item.y),w,h);
    target.resetTransform();
    const image=target.getImageData(0,0,width,height),p=image.data;
    for(let i=0;i<p.length;i+=4){
      const gray=17*Math.round((299*p[i]+587*p[i+1]+114*p[i+2])/17000);
      p[i]=p[i+1]=p[i+2]=gray;
    }
    target.putImageData(image,0,0);
    return p;
  }
  function draw(){
    const {thumb,fit,zoom}=current;
    paint(current,bitmap,ctx);
    thumb.getContext('2d').drawImage(canvas,0,0,thumb.width,thumb.height);
    $('wallZoom').value=Math.round(zoom);
    $('wallScale').value=Math.round(zoom)+'%';
    $('wallFit').setAttribute('aria-pressed',String(fit));
    $('wallCover').setAttribute('aria-pressed',String(!fit));
  }
  // 只保留正在编辑的原图，发送时复用一个画布。/ Keep one editable bitmap and reuse a transfer canvas.
  const scratch=document.createElement('canvas');
  scratch.width=W;scratch.height=H;
  const output=scratch.getContext('2d',{willReadFrequently:true,alpha:false});
  async function pack(item){
    const source=item===current?bitmap:await decode(item.file);
    try{
      const p=paint(item,source,output),bytes=new Uint8Array(W*H/2);
      // 偶数列在低四位。/ The even column occupies the low nibble.
      for(let i=0;i<bytes.length;i++)bytes[i]=(p[i*8]>>4)|(p[i*8+4]&240);
      return bytes;
    }finally{
      if(source!==bitmap)source.close();
    }
  }
  async function choose(item){
    if(current===item)return;
    const next=await decode(item.file);
    bitmap?.close();bitmap=next;
    pointers.clear();current=item;
    $('wallFileName').title=$('wallFileName').textContent=item.title;
    draw();
  }
  function clearPhotos(){
    pointers.clear();
    bitmap?.close();bitmap=null;
    items=[];current=null;
    $('wallBatch').replaceChildren();
    $('wallFile').value='';
    $('wallFileName').removeAttribute('title');
    $('wallFileName').textContent=formats;
    drawSample();
  }
  function show(){
    if(busy||$('games').open)return;
    dialog.showModal();dialog.scrollTop=0;
    clearPhotos();sync();status(initial);
  }
  $('showWall').onclick=$('personalize').onclick=show;
  sample.addEventListener('load',()=>{if(dialog.open&&!current)drawSample()});
  $('wallPick').onclick=()=>$('wallFile').click();
  async function decode(file){
    let bitmap=await createImageBitmap(file);
    const {width,height}=bitmap;
    if(width*height>64000000){bitmap.close();throw Error()}
    // 大图先缩小，限制编辑和传输时的内存。/ Bound memory for editing and transfers.
    if(width*height>16000000){
      const original=bitmap,ratio=Math.sqrt(16000000/(width*height));
      try{
        bitmap=await createImageBitmap(original,{
          resizeWidth:Math.round(width*ratio),resizeHeight:Math.round(height*ratio),resizeQuality:'high'
        });
      }
      finally{original.close()}
    }
    return bitmap;
  }
  async function addPhoto(file){
    const source=await createImageBitmap(file);
    const thumb=document.createElement('canvas'),button=document.createElement('button');
    const label=document.createElement('span'),note=document.createElement('small');
    const title=file.name+' · '+source.width+' × '+source.height+' 像素';
    const item={file,title,button,thumb,label,note,x:0,y:0,zoom:100,fit:false};
    thumb.width=72;thumb.height=128;
    try{
      if(source.width*source.height>64000000)throw Error();
      paint(item,source,thumb.getContext('2d'));
    }finally{source.close()}
    const caption=document.createElement('span');
    caption.append(label,note);
    button.type='button';button.title=title;button.append(thumb,caption);
    button.disabled=true;
    button.onclick=async()=>{
      if(busy)return;
      busy=true;sync();
      try{await choose(item)}
      catch{status('图片已无法读取，请重新选择。',true)}
      finally{busy=false;sync();if(reader&&!usb.connected)disconnected()}
    };
    items.push(item);
    $('wallBatch').append(button);
  }
  $('wallFile').onchange=async()=>{
    const files=Array.from($('wallFile').files);
    if(!files.length||busy)return;
    busy=true;reading=true;clearPhotos();sync();
    try{
      const invalid=files.findIndex(file=>!['image/jpeg','image/png','image/webp'].includes(file.type)||
        !file.size||file.size>32*1024*1024);
      if(invalid>=0){status('无法读取第 '+(invalid+1)+' 张图片。请选择 32 兆以内的 PNG、JPG 或 WebP 图片。',true);return}
      for(const file of files){
        status('正在读取第 '+(items.length+1)+' 张，共 '+files.length+' 张…');
        await addPhoto(file);
        if(!reading){clearPhotos();ready();return}
      }
      await choose(items[0]);
      if(!reading)clearPhotos();
      ready();
    }catch{
      const index=Math.min(items.length+1,files.length);
      clearPhotos();
      status('无法读取第 '+index+' 张图片。请换一张不超过 6400 万像素的普通照片。',true);
    }finally{busy=false;reading=false;sync();if(reader&&!usb.connected)disconnected()}
  };
  function update(){
    if(current.done||current.error||!$('wallProgress').hidden){
      edited(current);sync();ready();
    }
    draw();
  }
  function reset(fit){
    pointers.clear();Object.assign(current,{x:0,y:0,zoom:100,fit});update();
  }
  $('wallReset').onclick=$('wallCover').onclick=()=>reset(false);
  $('wallFit').onclick=()=>reset(true);
  const origin={x:0,y:0};
  function transform(zoom,from=origin,to=from){
    const value=Math.min(350,Math.max(100,zoom)),ratio=value/current.zoom;
    current.x=to.x+(current.x-from.x)*ratio;
    current.y=to.y+(current.y-from.y)*ratio;
    current.zoom=value;update();
  }
  $('wallZoom').oninput=()=>transform(Number($('wallZoom').value));
  function point(e){
    const rect=canvas.getBoundingClientRect();
    return {x:(e.clientX-rect.left)*W/rect.width-W/2,y:(e.clientY-rect.top)*H/rect.height-H/2};
  }
  canvas.addEventListener('wheel',e=>{
    if(!current||busy||!e.deltaY)return;
    e.preventDefault();
    const delta=e.deltaY*(e.deltaMode||e.ctrlKey?1:0.1);
    transform(current.zoom-Math.max(-20,Math.min(20,delta)),point(e));
  },{passive:false});
  canvas.onpointerdown=e=>{
    if(!current||busy||pointers.size>=2||e.button!==0)return;
    canvas.setPointerCapture(e.pointerId);pointers.set(e.pointerId,point(e));
  };
  const midpoint=(a,b)=>({x:(a.x+b.x)/2,y:(a.y+b.y)/2});
  const distance=(a,b)=>Math.max(1,Math.hypot(a.x-b.x,a.y-b.y));
  canvas.onpointermove=e=>{
    const from=pointers.get(e.pointerId);
    if(!from||busy)return;
    const to=point(e),other=Array.from(pointers.values()).find(p=>p!==from);
    pointers.set(e.pointerId,to);
    if(other)transform(current.zoom*distance(to,other)/distance(from,other),midpoint(from,other),midpoint(to,other));
    else transform(current.zoom,from,to);
  };
  canvas.onpointerup=canvas.onpointercancel=canvas.onlostpointercapture=e=>pointers.delete(e.pointerId);
  canvas.onkeydown=e=>{
    if(busy||!current)return;
    const d={ArrowLeft:[-12,0],ArrowRight:[12,0],ArrowUp:[0,-12],ArrowDown:[0,12]}[e.key];
    if(d){e.preventDefault();transform(current.zoom,origin,{x:d[0],y:d[1]})}
  };
  const guard=e=>{e.preventDefault();e.returnValue=''};
  async function run(task){
    if(busy)return;
    busy=true;sync();pointers.clear();
    window.addEventListener('beforeunload',guard);
    try{await task()}
    catch(error){
      reader=null;await usb.close();
      status(error.message||'连接中断，请重新配对小纸。',true);
    }finally{
      busy=false;sync();window.removeEventListener('beforeunload',guard);
      if(reader&&!usb.connected)disconnected();
    }
  }
  $('wallPair').onclick=()=>run(async()=>{
    status('请选择用数据线连接的小纸。');
    const state=await usb.connect();
    reader=state;
    if(full()){ready();return}
    // 清单不含存储卡标识，重连后先确认。/ The inventory has no card identifier, so confirm after reconnecting.
    for(const item of items){
      if(item.done&&(!item.savedId||!reader.wallpaperCount||item.savedId>=reader.wallpaperNext))edited(item);
    }
    const previous=items.filter(item=>item.done);
    if(previous.length){
      if(confirm('还是同一台小纸和同一张存储卡吗？\n确定会跳过上次已核对的 '+previous.length+' 张。更换过设备或卡请点取消，重新写入全部。')){
        status('小纸已连接。已保留上次核对的 '+previous.length+' 张。');
        return;
      }
      previous.forEach(edited);
    }
    ready();
  });
  $('wallSend').onclick=()=>{
    if(!reader||!current||busy||full())return;
    const pending=items.filter(item=>!item.done);
    if(!pending.length)return;
    // 回执丢失时图片可能已写入，不能静默重复添加。/ A lost reply can leave a committed file.
    const uncertain=pending.find(item=>item.attempt&&item.attempt<reader.wallpaperNext);
    if(uncertain&&!confirm('第 '+(items.indexOf(uncertain)+1)+' 张上次未能核对，可能已写入。继续可能重复添加这张图片。仍要写入吗？'))return;
    return run(async()=>{
      const previous=items.length-pending.length;
      let count=previous;
      for(const [i,item] of items.entries()){
        if(item.done)continue;
        const index=i+1;
        const slot=reader.wallpaperNext;
        try{
          const bytes=await pack(item).catch(()=>{throw Error('无法读取原图，请重新选择。')});
          item.attempt=slot;
          reader=await usb.wallpaper(slot,bytes,(pct,text)=>{
            const total=Math.floor((count*100+Math.min(99,pct))/items.length);
            status((items.length>1?'第 '+index+' 张 · ':'')+text+' '+total+'%',false,total);
          });
        }catch(error){
          item.error=true;
          throw Error('已核对 '+count+' 张，第 '+index+' 张未核对。'+error.message+' 请重新配对同一台小纸。');
        }
        item.savedId=item.attempt;item.attempt=null;
        item.done=true;item.error=false;item.note.textContent='已核对';count++;
      }
      const guide='小纸已有 '+reader.wallpaperCount+' 张自定义壁纸。在「设置 → 休眠壁纸」中可选固定、轮播或随机。';
      status((items.length>1?'本次 '+pending.length+' 张壁纸':'')+'已写入并核对。'+
        (previous?'另有 '+previous+' 张已在此前核对。':'')+guide,false,100);
    });
  };
  function disconnected(){
    if(dialog.open&&!busy&&reader){
      reader=null;sync();status('数据线已断开，请重新配对小纸。',true);
    }
  }
  window.addEventListener('glint-disconnect',disconnected);
  dialog.oncancel=e=>{e.preventDefault();$('wallClose').click()};
  $('wallClose').onclick=async()=>{
    if(reading){reading=false;return}
    if(busy)return;
    busy=true;sync();
    try{await usb.close()}finally{reader=null;clearPhotos();dialog.close();busy=false;sync()}
  };
  $('showWall').disabled=$('personalize').disabled=false;
})();
