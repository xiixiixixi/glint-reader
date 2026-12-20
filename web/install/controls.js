// SPDX-License-Identifier: Apache-2.0
// 在网页中标出等效按键，无需连接小纸。/ Highlight equivalent controls without a reader connection.
(()=>{
  'use strict';
  const map=document.getElementById('keyMap');
  const help=map.querySelector('.km-help');
  const buttons=map.querySelectorAll('[data-part]');
  const tips={
    intro:'按圈键暂停，再按一次继续。退出前请在游戏里存档。',
    move:'点左侧方向区的上、下、左、右，或滑向要走的方向。斜着滑可以同时按两个方向。',
    start:'点屏幕中上方，相当于按开始键，可以开始游戏或打开菜单。',
    select:'点屏幕中下方，相当于按选择键。切换选项等功能由游戏决定。',
    primary:'点屏幕右上方，或按机身上键 3，触发 A 键（确认）。',
    secondary:'点屏幕右下方，或按机身下键 1，触发 B 键（取消）。',
    pause:'按圈键暂停，再按一次继续。点左下「退出」回游戏列表，点右下「继续」返回游戏。退出前请先在游戏里存档。'
  };
  function action(key){
    if(key==='top')return 'primary';
    if(key==='bottom')return 'secondary';
    return key;
  }
  map.addEventListener('click',event=>{
    const button=event.target.closest('button');
    if(!button)return;
    const key=action(button.dataset.part);
    for(const other of buttons)other.toggleAttribute('data-active',!other.hidden&&action(other.dataset.part)===key);
    help.textContent=tips[key];
  });
  help.textContent=tips.intro;
})();
