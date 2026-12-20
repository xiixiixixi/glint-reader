// SPDX-License-Identifier: Apache-2.0
// 只通过运行中的微光读写游戏和壁纸，不操作复位脚或固件分区。
// Talk to the running firmware only. Never toggle boot signals or access flash partitions.
(()=>{
  'use strict';
  const encoder=new TextEncoder();
  const maxWallpaperId=999999999;
  const hex=bytes=>Array.from(bytes,b=>b.toString(16).padStart(2,'0')).join('');
  const nonce=()=>hex(crypto.getRandomValues(new Uint8Array(8)));
  const validId=id=>typeof id==='string'&&/^[0-9a-f]{64}$/.test(id);
  const validSize=n=>Number.isInteger(n)&&n>=32768&&n<=2097152&&!(n&(n-1));
  const validName=name=>typeof name==='string'&&name.length>0&&encoder.encode(name).length<=60&&
    !/[\x00-\x1f\x7f/\\:*?"<>|\u202a-\u202e\u2066-\u2069]|\.\.|^[. ]|[. ]$/.test(name);
  const messages={
    NO_CARD:'小纸没有识别到存储卡。请插好存储卡，重启小纸后再连接。',
    BUSY:'小纸正忙。请回到小纸首页，松开屏幕后再点「配对小纸」。',
    INVALID:'文件或游戏名称无效，请重新选择。',
    FULL:'卡内空间不足或可用位置已满，请先腾出空间。',
    IO:'无法读写小纸的存储卡，请检查存储卡和剩余空间。',
    VERIFY:'小纸写入后校验未通过，请检查存储卡。',
    TIMEOUT:'传输超时。请保持小纸开机，重新连接后检查结果。',
    CONFLICT:'小纸上已有异常的同名文件，原文件已保留。',
    UNSUPPORTED:'暂不支持这份卡带，请使用兼容黑白掌机的游戏文件。',
    NO_REPLY:'小纸未响应。请确认已开机，回到首页后重试。旧固件若不支持有线导入，需先在本站更新一次。',
    VERSION:'请先将小纸更新到微光 v0.4.0 或更高版本。',
    WALL_INVALID:'请使用宽 684、高 1216 像素的灰度壁纸。',
    WALL_VERIFY:'未能核对小纸上的壁纸。请先在小纸上查看是否已保存，再决定是否重试。',
    WALL_CHANGED:'壁纸库有变化，已停止写入，原图已保留。',
    NO_SERIAL:'请用电脑上的谷歌浏览器或微软浏览器打开本页。',
    CANCELLED:'没有选择小纸，已取消连接。',
    OPEN:'无法打开小纸。请关闭其他占用小纸的网页或程序，再重新连接。',
    DISCONNECTED:'数据线连接已断开，请重新连接小纸并查看结果。',
    LIST:'小纸返回的清单不完整，请重新连接。',
    CHECK:'没能从小纸的存储卡确认结果，请重新连接并检查游戏清单。',
    PROTOCOL:'小纸的回应与本次操作不符，已停止传输。请重新连接。',
  };
  const error=code=>Object.assign(Error(messages[code]||messages.PROTOCOL),{code});
  function bounded(task,ms,code='TIMEOUT'){
    let timer;
    const expired=new Promise((_,reject)=>{timer=setTimeout(()=>reject(error(code)),ms)});
    return Promise.race([task,expired]).finally(()=>clearTimeout(timer));
  }

  let current=null,running=false,releasing=null;
  async function shutdown(connection){
    const {reader,writer,port}=connection;
    connection.pending?.reject(error('DISCONNECTED'));
    const stop=async stream=>{
      if(!stream)return;
      try{await bounded(stream===reader?stream.cancel():stream.abort(),1500)}catch{}
      try{stream.releaseLock()}catch{}
    };
    await Promise.all([stop(reader),stop(writer)]);
    if(port)try{await bounded(port.close(),2000)}catch{}
  }
  function close(){
    if(!current)return releasing||Promise.resolve();
    const connection=current;
    current=null;
    releasing=shutdown(connection).finally(()=>{releasing=null});
    return releasing;
  }

  // 串口同时输出日志。只认当前请求的一整行，跨字节拆开的中文保留到下次解码。
  // The console also carries logs. Only complete matching lines count, including split UTF-8.
  async function receive(connection){
    const decoder=new TextDecoder();
    let buffer='';
    try{
      while(current===connection){
        const {value,done}=await connection.reader.read();
        if(done)break;
        buffer+=decoder.decode(value,{stream:true});
        let end;
        while((end=buffer.indexOf('\n'))!==-1){
          const line=buffer.slice(0,end).replace(/\r$/,'');
          buffer=buffer.slice(end+1);
          const pending=connection.pending;
          if(pending&&line.startsWith(pending.prefix)){
            connection.pending=null;
            pending.resolve(line.slice(pending.prefix.length));
          }
        }
        if(buffer.length>32768)break;
      }
    }catch{/* 拔线与流结束统一清理。/ Handle stream errors like unplugging. */}
    if(current===connection)disconnected();
  }
  function disconnected(){
    void close();
    window.dispatchEvent?.(new Event('glint-disconnect'));
  }
  navigator.serial?.addEventListener?.('disconnect',event=>{
    if(current?.port&&event.target===current.port)disconnected();
  });
  async function exchange(connection,id,bytes,timeout=12000){
    if(!connection||current!==connection)throw error('DISCONNECTED');
    const prefix='GLINT1 '+id+' ';
    const pending={prefix};
    const answer=new Promise((resolve,reject)=>Object.assign(pending,{resolve,reject}));
    connection.pending=pending;
    try{
      const [,reply]=await bounded(Promise.all([connection.writer.write(bytes),answer]),timeout);
      if(current!==connection)throw error('DISCONNECTED');
      if(reply.startsWith('ERROR ')){
        const code=reply.slice(6);
        throw error(Object.hasOwn(messages,code)?code:'PROTOCOL');
      }
      return reply;
    }finally{if(connection.pending===pending)connection.pending=null}
  }
  function command(connection,body,timeout,id=nonce()){
    return exchange(connection,id,encoder.encode('\nGLINT1 '+id+' '+body+'\n'),timeout);
  }
  async function open(){
    if(!navigator.serial?.requestPort||!isSecureContext)throw error('NO_SERIAL');
    const connection={};
    current=connection;
    let port;
    try{
      port=await navigator.serial.requestPort({filters:[{usbVendorId:0x303a,usbProductId:0x1001}]});
    }catch(e){throw error(e.name==='NotFoundError'?'CANCELLED':'OPEN')}
    if(current!==connection)throw error('CANCELLED');
    try{
      const opening=port.open({baudRate:115200,bufferSize:32768});
      await bounded(opening,10000).catch(e=>{
        opening.then(()=>port.close()).catch(()=>{});
        throw e;
      });
      if(current!==connection){await port.close();throw error('CANCELLED')}
      connection.port=port;
      connection.reader=port.readable.getReader();
      connection.writer=port.writable.getWriter();
    }catch{throw error('OPEN')}
    void receive(connection);
    for(let attempt=0;attempt<2;attempt++){
      try{
        const reply=await command(connection,'HELLO',2500);
        if(reply!=='READY')throw error('PROTOCOL');
        return connection;
      }catch(e){
        if(e.code!=='TIMEOUT')throw e;
      }
    }
    throw error('NO_REPLY');
  }
  // 只接受明确支持当前传输协议的正式固件。/ Require a stable release with the transfer capabilities.
  async function inventory(connection){
    const reply=await command(connection,'LIST',20000);
    if(!reply.startsWith('LIST '))throw error('LIST');
    let data;
    try{data=JSON.parse(reply.slice(5))}catch{throw error('LIST')}
    const {firmware,features,games,wallpaperNext:next,wallpaperCount:count}=data??{};
    const version=typeof firmware==='string'&&firmware.length<=31&&/^v(\d+)\.(\d+)\.(\d+)$/.exec(firmware);
    if(!version||(+version[1]===0&&+version[2]<4)||features?.games!==1||features.wallpaper!==1||
       features.wallpaperLibrary!==1||features.gameLimit!==100)throw error('VERSION');
    if(!Number.isInteger(next)||next<0||next>maxWallpaperId||!Number.isInteger(count)||count<0||
       count>maxWallpaperId||(next>0&&count>=next))throw error('LIST');
    if(!Array.isArray(games)||games.length>features.gameLimit||
       !games.every(g=>validId(g?.id)&&validName(g.name)&&validSize(g.size))||
       new Set(games.map(g=>g.id)).size!==games.length)throw error('LIST');
    connection.wallpaperNext=next;
    connection.wallpaperCount=count;
    return {firmware,gameLimit:features.gameLimit,wallpaperNext:next,wallpaperCount:count,
      games:games.map(({id,name,size})=>({id,name,size}))};
  }

  // 写命令成功之后必须重新读卡核实。/ Always fetch the card inventory again after the final acknowledgment.
  async function verify(connection,reply,check){
    if(reply!=='OK')throw error('PROTOCOL');
    const state=await inventory(connection).catch(()=>{throw error('CHECK')});
    if(!check(state))throw error('CHECK');
    return state;
  }
  function progress(report){
    return (pct,text)=>{try{report?.(pct,text)}catch{}};
  }
  async function transfer(connection,header,bytes,show){
    const token=nonce();
    let reply=await command(connection,header,15000,token);
    for(let offset=0;offset<bytes.length;offset+=8192){
      if(reply!=='SEND '+offset)throw error('PROTOCOL');
      const chunk=bytes.subarray(offset,offset+8192),last=offset+chunk.length===bytes.length;
      show(Math.floor(90*offset/bytes.length),'正在通过数据线写入小纸…');
      reply=await exchange(connection,token,chunk,last?60000:12000);
    }
    return reply;
  }
  async function wallpaper(connection,slot,bytes,report){
    const {wallpaperNext:next,wallpaperCount:count}=connection;
    if(next===0)throw error('FULL');
    if(!Number.isInteger(slot)||slot<1||slot!==next||
       !(bytes instanceof Uint8Array)||bytes.length!==684*1216/2)throw error('WALL_INVALID');
    const show=progress(report);
    show(0,'正在核对壁纸…');
    const id=hex(new Uint8Array(await crypto.subtle.digest('SHA-256',bytes)));
    let reply;
    try{
      reply=await transfer(connection,'WALL '+slot+' 0 '+id,bytes,show);
    }catch(e){
      if(e.code==='CONFLICT')throw error('WALL_CHANGED');
      if(e.code==='VERIFY')throw error('WALL_VERIFY');
      throw e;
    }
    show(95,'正在核对小纸存储卡上的壁纸…');
    if(reply!=='OK '+id)throw error('WALL_VERIFY');
    const state=await inventory(connection).catch(()=>{throw error('WALL_VERIFY')});
    if(state.wallpaperCount!==count+1||state.wallpaperNext!==(slot===maxWallpaperId?0:slot+1))
      throw error('WALL_VERIFY');
    show(100,'壁纸已写入并核对。');
    return state;
  }
  async function put(connection,name,bytes,report){
    if(!validName(name)||!(bytes instanceof Uint8Array)||!validSize(bytes.length))throw error('INVALID');
    const show=progress(report);
    show(0,'正在核对游戏文件…');
    const id=hex(new Uint8Array(await crypto.subtle.digest('SHA-256',bytes)));
    const reply=await transfer(connection,'PUT '+id+' '+bytes.length+' '+hex(encoder.encode(name)),bytes,show);
    show(95,'正在核对小纸存储卡上的游戏…');
    const state=await verify(connection,reply,s=>s.games.some(g=>g.id===id&&g.size===bytes.length));
    show(100,'小纸已确认安装。');
    return {...state,id};
  }
  async function remove(connection,id){
    if(!validId(id))throw error('INVALID');
    const reply=await command(connection,'REMOVE '+id);
    return verify(connection,reply,s=>!s.games.some(g=>g.id===id));
  }
  function action(fn){
    return async(...args)=>{
      if(running||releasing)throw error('BUSY');
      running=true;
      try{
        if(!current&&fn!==connect)throw error('DISCONNECTED');
        return await fn(current,...args);
      }catch(e){
        await close();
        if(Object.hasOwn(messages,e?.code))throw e;
        throw error('DISCONNECTED');
      }finally{running=false}
    };
  }
  async function connect(connection){return inventory(connection||await open())}
  window.glintUsb={get connected(){return !!current?.port},connect:action(connect),close,
    put:action(put),wallpaper:action(wallpaper),remove:action(remove)};
})();
