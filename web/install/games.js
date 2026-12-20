// SPDX-License-Identifier: Apache-2.0
// 刷机和导入是两个独立的用户操作。/ Flashing and cartridge import have separate user gestures.
(()=>{
  'use strict';
  const $=id=>document.getElementById(id);
  const usb=window.glintUsb;
  if(!usb)return;
  const hex=bytes=>Array.from(bytes,b=>b.toString(16).padStart(2,'0')).join('');
  const byName=new Intl.Collator('zh-CN',{numeric:true});
  const dialog=$('games');
  const serialOk=window.isSecureContext&&typeof navigator.serial?.requestPort==='function';
  const maxGame=2*1024*1024;
  const validSize=n=>n>=32768&&n<=maxGame&&!(n&(n-1));

  // 与固件共用相同的大小、类型和头部校验规则。/ Mirror cartridge validation in the firmware.
  function validate(bytes){
    if(!validSize(bytes.length)||bytes[0x148]>6||bytes.length!==(32768<<bytes[0x148])||bytes[0x149]>5)
      throw Error('游戏文件大小与卡带信息不符，请选择完整文件。');
    if(bytes[0x143]===0xc0)throw Error('这款游戏只能在彩色掌机上运行。');
    if(![0,1,2,3,5,6,8,9,15,16,17,18,19,25,26,27].includes(bytes[0x147]))
      throw Error('暂不支持这种卡带类型。');
    let check=0;
    for(let i=0x134;i<=0x14c;i++)check=(check-bytes[i]-1)&255;
    if(check!==bytes[0x14d])throw Error('游戏文件校验失败，请检查文件是否完整。');
  }
  async function readGame(file){
    if(!file||!/^.+\.gbc?$/i.test(file.name))throw Error('只支持 .gb 和 .gbc 文件，压缩包请先解压。');
    if(!validSize(file.size))throw Error('游戏文件大小不符，请选择 32 千字节到 2 兆字节的完整卡带。');
    let bytes;
    try{bytes=new Uint8Array(await file.arrayBuffer())}
    catch{throw Error('无法读取文件，请重新选择游戏。')}
    if(bytes.length!==file.size)throw Error('文件读取不完整，请重新选择游戏。');
    validate(bytes);
    return {name:file.name,bytes};
  }
  let reader=null,maxGames=100,busy=false;
  let batch=[],pauseRequested=false,waitingForSpace=false;
  function status(message,percent=null,error=false){
    $('gameStatus').textContent=message;
    $('gameStatus').toggleAttribute('data-error',error);
    const meter=$('gameProgress');
    meter.hidden=percent===null;
    if(percent===-1)meter.removeAttribute('value');
    else if(percent!==null)meter.value=percent;
  }
  function lock(value){
    busy=value;
    document.querySelectorAll('#close,.game-main button,.game-main input').forEach(el=>el.disabled=value);
    $('retryBatch').disabled=value||!reader||(waitingForSpace&&reader.games.length>=maxGames);
  }
  function label(name){
    let clean=String(name).replace(/\.gbc?$/i,'').replace(/[\u0000-\u001f\u007f-\u009f\\/:*?"<>|\u202a-\u202e\u2066-\u2069]/g,' ')
      .replace(/\.{2,}/g,' ').replace(/^[.\s]+/,'');
    const encoder=new TextEncoder();
    let result='';
    for(const c of clean){if(encoder.encode(result+c).length>60)break;result+=c}
    return result.replace(/[.\s]+$/,'')||'我的卡带';
  }
  function row(game){
    const line=document.createElement('div'),name=document.createElement('span');
    line.className='game-row';name.textContent=displayName(game);line.append(name);
    const button=document.createElement('button');
    button.textContent='卸载';button.type='button';button.disabled=busy;
    button.className='plain';button.onclick=()=>run(()=>remove(game));
    line.append(button);$('installed').append(line);
  }
  function displayName(g){
    return reader.games.some(other=>other.id!==g.id&&other.name===g.name)?g.name+' · '+g.id.slice(0,8):g.name;
  }
  function render(state){
    reader=state;
    maxGames=state.gameLimit;
    $('sources').hidden=false;
    const free=maxGames-state.games.length;
    $('capacity').textContent='已装 '+state.games.length+' / '+maxGames+' 款 · '+(free?'还可装 '+free+' 款':'已满');
    $('installed').replaceChildren();
    const ordered=state.games.slice().sort((a,b)=>byName.compare(a.name,b.name)||a.id.localeCompare(b.id));
    for(const game of ordered)row(game);
    $('saved').hidden=!state.games.length;
  }
  function reset(){
    reader=null;
    $('retryBatch').disabled=true;
    $('sources').hidden=true;
    $('installed').replaceChildren();
    $('file').value='';
  }
  function guard(event){event.preventDefault();event.returnValue=''}
  async function run(task){
    if(busy)return;
    lock(true);
    window.addEventListener('beforeunload',guard);
    try{await task()}
    catch(e){
      if(!reader||e.code){
        await usb.close();
        reset();
        $('retry').hidden=false;
      }
      status(e.message||'操作中断，请重新连接小纸。',null,true);
    }finally{
      window.removeEventListener('beforeunload',guard);lock(false);
      if(reader&&!usb.connected)disconnected();
    }
  }
  function guide(){
    if(busy)return;
    if(!dialog.open)dialog.showModal();
    dialog.scrollTop=0;
    $('retry').hidden=!serialOk;
    status(serialOk?'用数据线连接小纸。':'可以先看按键图。安装时，请在连接小纸的电脑上用谷歌浏览器或微软浏览器打开本页。');
  }
  function connect(){
    if(busy)return;
    if(!serialOk)return guide();
    if(!dialog.open)dialog.showModal();
    dialog.scrollTop=0;
    $('retry').hidden=true;
    status('请选择用数据线连接的小纸…',-1);
    // 请求串口必须直接来自点击。/ Preserve the user gesture for the port picker.
    return run(async()=>{
      const state=await usb.connect();
      render(state);
      const changed=reconcileBatch();
      status('小纸已连接'+(state.firmware?' · '+state.firmware:'')+'。支持有线安装。'+
        (changed?'存储卡清单已变化，已更新待导入列表。':'')+
        (waitingForSpace?full():hasPending()?'请核对列表，点击下方按钮才会继续。':menuGuide));
    });
  }
  $('import').onclick=$('retry').onclick=connect;
  $('learnKeys').onclick=guide;
  dialog.oncancel=event=>{event.preventDefault();if(!busy)$('close').click()};
  $('close').onclick=async()=>{
    if(busy)return;
    lock(true);
    try{await usb.close()}finally{
      setBatch([]);reset();dialog.close();lock(false);
    }
  };
  function disconnected(){
    if(!busy&&dialog.open&&reader){
      reset();$('retry').hidden=false;
      status('数据线已断开，请重新连接小纸。',null,true);
    }
  }
  window.addEventListener('glint-disconnect',disconnected);
  const menuGuide='在小纸首页打开「游戏」即可。';
  const full=()=>'小纸最多可装 '+maxGames+' 款游戏，请先卸载不玩的游戏。';
  async function writeGame(name,bytes,progress,item){
    const id=hex(new Uint8Array(await crypto.subtle.digest('SHA-256',bytes)));
    if(item){item.id=id;item.size=bytes.length}
    const existing=reader.games.find(g=>g.id===id&&g.size===bytes.length);
    if(existing)return {name:displayName(existing),duplicate:true};
    if(reader.games.length>=maxGames)return null;
    // 每次写完都用小纸读回的新清单判断下一份文件。/ Use the verified card inventory for each subsequent file.
    const state=await usb.put(label(name),bytes,progress);
    const actual=state.games.find(g=>g.id===id&&g.size===bytes.length);
    if(!actual)throw Object.assign(Error('未能确认写入结果，请重新配对。'),{code:'CHECK'});
    render(state);
    return {name:displayName(actual),duplicate:false};
  }
  async function put(name,bytes){
    const game=await writeGame(name,bytes,(pct,text)=>status(text+' '+pct+'%',pct));
    if(!game)throw Error(full());
    status((game.duplicate?'小纸上已有「':'已导入「')+game.name+'」。'+menuGuide,100);
    dialog.scrollTop=0;
  }
  const unfinished=item=>item.state==='pending'||item.state==='failed';
  const hasPending=()=>batch.some(unfinished);
  function setBatch(files){
    waitingForSpace=false;
    $('gameBatch').hidden=!files.length;
    $('gameBatch').querySelector('details').open=false;
    $('batchResults').replaceChildren();
    batch=files.map(file=>{
      const line=document.createElement('li');
      line.textContent=file.name+' · 待导入';
      $('batchResults').append(line);
      return {file,line,state:'pending'};
    });
  }
  function summary(){
    const counts={done:0,skipped:0,failed:0,pending:0,removed:0};
    for(const item of batch)counts[item.state]++;
    const parts=['已导入 '+counts.done];
    if(counts.skipped)parts.push('跳过 '+counts.skipped);
    if(counts.failed)parts.push('失败 '+counts.failed);
    if(counts.pending)parts.push('待导入 '+counts.pending);
    if(counts.removed)parts.push('已卸载 '+counts.removed);
    $('batchSummary').textContent=parts.join(' · ');
    $('retryBatch').textContent=counts.pending?'继续导入':'重试失败项';
    return counts;
  }
  function mark(item,state,message){
    item.state=state;
    item.line.textContent=item.file.name+' · '+message;
    item.line.toggleAttribute('data-error',state==='failed');
    summary();
  }
  // 重新配对可能换了设备或存储卡。只对照清单，必须手动继续才写入。
  // Reconcile with the newly paired card without writing to it or undoing deliberate removals.
  function reconcileBatch(){
    if(!batch.length)return false;
    let changed=false;
    for(const item of batch){
      if(!item.id||item.state==='removed'||item.state==='failed')continue;
      const game=reader.games.find(g=>g.id===item.id&&g.size===item.size);
      if(!game){
        if(item.state!=='pending')changed=true;
        mark(item,'pending','当前卡中没有，待导入');
      }else if(item.state==='done')mark(item,'done','已导入「'+displayName(game)+'」');
      else mark(item,'skipped','小纸上已有「'+displayName(game)+'」');
    }
    waitingForSpace=reader.games.length>=maxGames&&batch.some(item=>item.state==='pending');
    $('retryBatch').hidden=!hasPending();
    return changed;
  }
  async function importBatch(){
    if(!reader||!hasPending())return;
    pauseRequested=false;
    waitingForSpace=false;
    $('stopBatch').hidden=$('stopBatch').disabled=false;
    $('stopBatch').textContent='当前游戏完成后暂停';
    $('retryBatch').hidden=true;
    dialog.scrollTop=0;
    const pending=batch.filter(unfinished);
    summary();
    try{
      for(const [index,item] of pending.entries()){
        if(pauseRequested)break;
        const progress=(pct,text)=>status((index+1)+' / '+pending.length+' · '+label(item.file.name)+' · '+text+' '+pct+'%',
          (index*100+pct)/pending.length);
        progress(0,'正在读取…');
        // 一次只读一个文件，队列里不保留卡带内容。/ Keep file handles only and decode one at a time.
        let game;
        try{game=await readGame(item.file)}
        catch(e){mark(item,'failed',e.message);continue}
        try{
          const result=await writeGame(game.name,game.bytes,progress,item);
          if(!result)mark(item,'pending','卡已满，待导入');
          else if(result.duplicate)mark(item,'skipped','小纸上已有「'+result.name+'」');
          else mark(item,'done','已导入「'+result.name+'」');
        }catch(e){
          mark(item,'pending','写入未确认，重试时将先核对');
          throw e;
        }
      }
      const counts=summary();
      if(pauseRequested&&counts.pending)status('已暂停，已装好的游戏会保留。');
      else if(counts.pending){
        waitingForSpace=true;
        status(full()+'本窗口保留剩余 '+counts.pending+' 款，腾出位置后可继续。',null,true);
      }
      else if(counts.failed)status('有 '+counts.failed+' 个文件未能导入，展开明细查看原因。',null,true);
      else status('本次已处理 '+batch.length+' 个文件。'+menuGuide,100);
    }finally{
      $('stopBatch').hidden=true;
      $('retryBatch').hidden=!hasPending();
    }
  }
  $('stopBatch').onclick=()=>{
    pauseRequested=true;
    $('stopBatch').disabled=true;
    $('stopBatch').textContent='正在完成当前游戏…';
  };
  $('retryBatch').onclick=()=>run(importBatch);
  $('pick').onclick=()=>$('file').click();
  $('file').onchange=()=>{
    const files=Array.from($('file').files);
    $('file').value='';
    if(!files.length||!reader||busy)return;
    const free=maxGames-reader.games.length;
    if(files.length>1&&files.length>free&&!confirm('小纸最多可装 '+maxGames+' 款，还能装 '+free+' 款。按顺序导入，重复会跳过，装不下的会留在本次列表中。继续吗？'))return;
    if(batch.some(item=>item.state==='pending')&&!confirm('上次还有游戏待导入。改用新选择的文件吗？已装好的游戏会保留。'))return;
    setBatch(files.length>1?files:[]);
    if(batch.length)return run(importBatch);
    run(async()=>{
      status('正在读取游戏文件…',-1);
      const game=await readGame(files[0]);
      await put(game.name,game.bytes);
    });
  };
  function confirmRemoval(name){return confirm('从小纸卸载「'+name+'」？存档会保留。')}
  async function remove(g){
    const title=displayName(g);
    if(!confirmRemoval(title))return;
    status('正在卸载…',-1);
    render(await usb.remove(g.id));
    for(const item of batch)if(item.id===g.id)mark(item,'removed','已卸载，存档已保留');
    status('已卸载「'+title+'」，存档已保留。',100);
  }
  $('import').disabled=$('learnKeys').disabled=false;
})();
