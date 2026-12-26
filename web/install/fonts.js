// SPDX-License-Identifier: Apache-2.0
// 预览与写入分开。仅通过已配对的小纸读回清单，不向网站上传字体。
// Keep previews local and confirm imports against the paired reader, never a remote server.
(()=>{
  'use strict';
  const $=id=>document.getElementById(id);
  const dialog=$('fonts'),usb=window.glintUsb;
  if(!usb?.font)return;
  const canPair=window.isSecureContext&&typeof navigator.serial?.requestPort==='function';
  const upgrade='当前固件不支持有线导入字体。请先升级到微光 0.4.1 或更高版本。';
  const guide=canPair?'插好存储卡，让小纸回到首页，用数据线连接电脑。':
    '可以先预览。导入时请在电脑上用谷歌浏览器或微软浏览器打开本页。';
  let reader=null,items=[],busy=false,selected=null,face=null;

  function status(text,error=false,pct=null){
    $('fontStatus').textContent=text;
    $('fontStatus').toggleAttribute('data-error',error);
    $('fontProgress').hidden=pct===null;
    if(pct!==null)$('fontProgress').value=pct;
  }
  const pending=()=>items.filter(item=>!item.note);
  function sync(){
    const jobs=pending().length;
    dialog.querySelectorAll('button,input').forEach(el=>el.disabled=busy);
    $('fontPair').hidden=!!reader||!canPair;
    $('fontSend').hidden=!reader;
    $('fontSend').disabled=busy||!reader||!jobs||jobs>reader.fontLimit-reader.fonts.length;
    $('fontSend').textContent=jobs>1?'写入 '+jobs+' 款字体':'写入小纸';
    $('fontSaved').hidden=!reader||!reader.fonts.length;
    $('fontBatch').hidden=items.length<2;
    for(const item of items){
      item.button.setAttribute('aria-pressed',String(item===selected));
      item.label.textContent=item.note||(reader?'待写入':'待配对');
      item.label.toggleAttribute('data-error',!!item.error);
    }
  }
  function inventory(state){
    reader=state;
    $('fontSummary').textContent='小纸上的自定义字体 · '+state.fonts.length+' / '+state.fontLimit;
    $('fontNames').textContent=state.fonts.map(name=>name.slice(0,-4)).join('、');
    for(const item of items){
      const exists=state.fonts.some(name=>name.toLowerCase()===item.file.name.toLowerCase());
      if(!item.error&&!item.duplicate)item.note=exists?(item.checked?'已核对':'同名跳过'):'';
    }
  }
  function ready(){
    if(selected?.error)return status(selected.error,true);
    if(!reader)return status(guide);
    const count=pending().length,free=reader.fontLimit-reader.fonts.length;
    if(count>free)return status('小纸还可导入 '+free+' 款，请少选一些或先在小纸上删除不用的字体。',true);
    if(!items.length)return status('小纸已连接，请选择字体。');
    if(!count)return status('没有待写入的字体，已有文件不会被覆盖。');
    const skipped=items.length-count;
    status('小纸已连接。'+(skipped?'跳过 '+skipped+' 款，':'')+'可写入 '+count+' 款字体。');
  }
  function clearPreview(){
    if(face)document.fonts.delete(face);
    face=null;selected=null;$('fontPreview').hidden=true;
  }
  function clearFiles(){
    clearPreview();
    items=[];
    $('fontBatch').replaceChildren();
    $('fontFile').value='';
  }
  function guard(e){e.preventDefault();e.returnValue=''}
  async function run(task){
    if(busy)return;
    busy=true;sync();window.addEventListener('beforeunload',guard);
    try{await task()}
    catch(e){
      reader=null;
      await usb.close();
      status(e.code==='VERSION'?upgrade:e.message||'连接中断，请重新配对小纸。',true);
    }finally{
      busy=false;sync();window.removeEventListener('beforeunload',guard);
      if(reader&&!usb.connected)disconnected();
    }
  }

  // 一次只读取一款。真正发送前重读并检查，避免把预览当作写入结果。
  // Read one font at a time and revalidate before sending. Preview never counts as a write.
  async function read(item){
    const file=item.file;
    if(!file.size||file.size>usb.fontMaxBytes||!/^.+\.ttf$/i.test(file.name))
      throw Error('请选择完整的 .ttf 字体文件，单个不超过 32 兆。');
    const bytes=new Uint8Array(await file.arrayBuffer().catch(()=>{throw Error('无法读取文件，请重新选择。')}));
    if(bytes.length!==file.size)throw Error('文件读取不完整，请重新选择。');
    usb.validateFont(file.name,bytes);
    try{
      const preview=await new FontFace('GlintLocalPreview',bytes).load();
      return {bytes,preview};
    }catch{throw Error('无法打开这款字体，请选择完整的 .ttf 文件。')}
  }
  async function preview(item){
    clearPreview();selected=item;
    try{
      const loaded=await read(item);
      face=loaded.preview;document.fonts.add(face);
      $('fontCaption').textContent=item.file.name;
      $('fontPreview').hidden=false;
      if(item.error){item.error=null;item.note=item.duplicate?'重名跳过':''}
    }catch(e){
      item.error=e.message;item.note='不可用';
    }
    if(reader)inventory(reader);
    ready();
  }
  function add(file,seen){
    const button=document.createElement('button'),name=document.createElement('span'),label=document.createElement('small');
    const key=file.name.toLowerCase(),duplicate=seen.has(key);
    const item={file,button,label,duplicate,note:duplicate?'重名跳过':''};
    seen.add(key);
    button.type='button';name.textContent=file.name;button.append(name,label);
    button.onclick=()=>run(()=>preview(item));
    $('fontBatch').append(button);items.push(item);
  }
  $('fontPick').onclick=()=>$('fontFile').click();
  $('fontFile').onchange=()=>{
    const files=Array.from($('fontFile').files);
    if(!files.length||busy)return;
    clearFiles();
    const seen=new Set();
    for(const file of files)add(file,seen);
    run(()=>preview(items[0]));
  };
  $('fontPair').onclick=()=>run(async()=>{
    status('请选择用数据线连接的小纸…');
    const state=await usb.connect();
    if(state.fontListError)throw Error('字体清单不完整，请检查小纸的存储卡后重新配对。');
    if(!state.fonts)throw Error(upgrade);
    // 配对后按新清单重新判断同名文件，等待用户确认再发送。
    // A new connection may mean a different card. Recheck names and wait for confirmation.
    for(const item of items)item.checked=false;
    inventory(state);ready();
  });
  $('fontSend').onclick=()=>run(async()=>{
    const queue=pending();
    if(!reader||!queue.length||queue.length>reader.fontLimit-reader.fonts.length)return;
    let written=0;
    for(const [i,item] of queue.entries()){
      const prefix=(i+1)+' / '+queue.length+' · '+item.file.name+' · ';
      const report=(pct,text)=>status(prefix+text+' '+pct+'%',false,(i*100+pct)/queue.length);
      report(0,'正在检查…');
      let loaded;
      try{loaded=await read(item)}
      catch(e){item.error=e.message;item.note='不可用';sync();continue}
      try{
        const state=await usb.font(item.file.name,loaded.bytes,report);
        item.checked=true;written++;
        inventory(state);sync();
      }catch(e){
        item.note='未核对';
        throw Error('已核对 '+written+' 款。「'+item.file.name+'」未核对。'+e.message);
      }
    }
    const invalid=items.filter(item=>item.error).length;
    const skipped=items.length-written-invalid;
    status('已写入并核对 '+written+' 款。'+(skipped?'跳过同名 '+skipped+' 款。':'')+
      (invalid?(items.length===1?items[0].error:invalid+' 款不可用，点文件名查看原因。'):''),
      !!invalid,written?100:null);
  });

  function disconnected(){
    if(dialog.open&&!busy&&reader){
      reader=null;
      status('数据线已断开，请重新配对小纸。',true);sync();
    }
  }
  window.addEventListener('glint-disconnect',disconnected);
  dialog.oncancel=e=>{e.preventDefault();$('fontClose').click()};
  $('fontClose').onclick=async()=>{
    if(busy)return;
    busy=true;sync();
    try{await usb.close()}finally{
      reader=null;clearFiles();$('fontSaved').open=false;$('fontNames').textContent='';
      dialog.close();busy=false;
    }
  };
  $('showFont').onclick=()=>{
    if(busy||document.querySelector('dialog[open]'))return;
    status(guide);sync();dialog.showModal();dialog.scrollTop=0;
  };
  $('showFont').disabled=false;
  // 直达链接仅打开字体面板，配对和写入仍需本人点击。
  // A deep link opens the picker only. Pairing and writing require separate clicks.
  function openLinkedFonts(){
    if(location.hash==='#fonts')$('showFont').click();
  }
  window.addEventListener('hashchange',openLinkedFonts);
  openLinkedFonts();
})();
